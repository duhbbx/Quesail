// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/data_folder_workbench.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStack>

#include <algorithm>
#include <exception>
#include <optional>

namespace quesail {

namespace {

constexpr int kMaxVisitedEntries = 20000;
constexpr int kMaxDirectorySizeFiles = 200;

bool isJunkDirectoryName(const QString &name) {
    if (name.isEmpty())
        return true;
    if (name.startsWith(QLatin1Char('.')))
        return true;
    const QString lower = name.toLower();
    return lower == QLatin1String("node_modules") ||
           lower == QLatin1String("__pycache__") ||
           lower == QLatin1String(".git") ||
           lower == QLatin1String(".svn") ||
           lower == QLatin1String(".hg") ||
           lower == QLatin1String(".venv") ||
           lower == QLatin1String("venv") ||
           lower == QLatin1String(".cache");
}

bool isDeltaLakeDirectory(const QDir &dir) {
    return QFileInfo(dir.filePath(QStringLiteral("_delta_log"))).isDir();
}

bool isIcebergDirectory(const QDir &dir) {
    const QDir metaDir(dir.filePath(QStringLiteral("metadata")));
    if (!metaDir.exists())
        return false;
    const QStringList entries = metaDir.entryList(
        QStringList{QStringLiteral("*.metadata.json"), QStringLiteral("version-hint.text")},
        QDir::Files);
    return !entries.isEmpty();
}

std::optional<DataFolderFileKind> detectDataFolderFormat(const QString &fileName) {
    const QString lower = fileName.toLower();
    if (lower.endsWith(QStringLiteral(".parquet")) || lower.endsWith(QStringLiteral(".pq")))
        return DataFolderFileKind::Parquet;
    if (lower.endsWith(QStringLiteral(".csv")))
        return DataFolderFileKind::Csv;
    if (lower.endsWith(QStringLiteral(".tsv")))
        return DataFolderFileKind::Tsv;
    if (lower.endsWith(QStringLiteral(".jsonl")) || lower.endsWith(QStringLiteral(".ndjson")))
        return DataFolderFileKind::JsonLines;
    if (lower.endsWith(QStringLiteral(".json")))
        return DataFolderFileKind::Json;
    if (lower.endsWith(QStringLiteral(".arrow")) || lower.endsWith(QStringLiteral(".ipc")) ||
        lower.endsWith(QStringLiteral(".feather"))) {
        return DataFolderFileKind::ArrowIpc;
    }
    return std::nullopt;
}

qint64 computeDirectorySizeBounded(const QString &dirPath, int maxFiles = kMaxDirectorySizeFiles) {
    qint64 total = 0;
    int seen = 0;
    QDirIterator it(dirPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext() && seen < maxFiles) {
        it.next();
        total += it.fileInfo().size();
        ++seen;
    }
    return total;
}

QString quoteDuckDbIdentifier(const QString &rawIdent) {
    QString ident = rawIdent.trimmed();
    if (ident.isEmpty())
        ident = QStringLiteral("id");
    ident.remove(QChar('\0'));
    ident.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + ident + QLatin1Char('"');
}

QString normalizeJoinType(const QString &rawJoinType) {
    const QString upper = rawJoinType.trimmed().toUpper();
    if (upper == QLatin1String("LEFT JOIN") || upper == QLatin1String("LEFT"))
        return QStringLiteral("LEFT JOIN");
    if (upper == QLatin1String("RIGHT JOIN") || upper == QLatin1String("RIGHT"))
        return QStringLiteral("RIGHT JOIN");
    if (upper == QLatin1String("FULL OUTER JOIN") || upper == QLatin1String("FULL JOIN") ||
        upper == QLatin1String("FULL")) {
        return QStringLiteral("FULL OUTER JOIN");
    }
    if (upper == QLatin1String("CROSS JOIN") || upper == QLatin1String("CROSS"))
        return QStringLiteral("CROSS JOIN");
    return QStringLiteral("INNER JOIN");
}

QString normalizeParquetCompression(const QString &rawCompression) {
    const QString upper = rawCompression.trimmed().toUpper();
    if (upper == QLatin1String("ZSTD") || upper == QLatin1String("SNAPPY") ||
        upper == QLatin1String("GZIP") || upper == QLatin1String("LZ4") ||
        upper == QLatin1String("UNCOMPRESSED")) {
        return upper;
    }
    return QStringLiteral("ZSTD");
}

QString stripTrailingSemicolons(const QString &sql) {
    QString out = sql.trimmed();
    while (out.endsWith(QLatin1Char(';'))) {
        out.chop(1);
        out = out.trimmed();
    }
    return out;
}

QString resolveDataFolderRoot(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    if (!db.isEmpty())
        return db;
    return profile.host.trimmed();
}

} // namespace

QString dataFolderFormatLabel(DataFolderFileKind kind) {
    switch (kind) {
    case DataFolderFileKind::Parquet: return QStringLiteral("Parquet");
    case DataFolderFileKind::Csv: return QStringLiteral("CSV");
    case DataFolderFileKind::Tsv: return QStringLiteral("TSV");
    case DataFolderFileKind::JsonLines: return QStringLiteral("JSONL");
    case DataFolderFileKind::Json: return QStringLiteral("JSON");
    case DataFolderFileKind::ArrowIpc: return QStringLiteral("Arrow IPC");
    case DataFolderFileKind::DeltaLake: return QStringLiteral("Delta Lake");
    case DataFolderFileKind::Iceberg: return QStringLiteral("Apache Iceberg");
    }
    return QStringLiteral("File");
}

QString sanitizeDataFolderViewName(const QString &rawName) {
    QString out = rawName.trimmed();
    out.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]+")), QStringLiteral("_"));
    while (out.startsWith(QLatin1Char('_')))
        out.remove(0, 1);
    while (out.endsWith(QLatin1Char('_')))
        out.chop(1);
    if (out.isEmpty())
        out = QStringLiteral("dataset");
    if (out.at(0).isDigit())
        out.prepend(QLatin1Char('t'));
    if (int(out.size()) > 64)
        out.truncate(64);
    return out.toLower();
}

QString escapeDuckDbPathLiteral(const QString &path) {
    QString escaped = path;
    escaped.remove(QChar('\0'));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

DataFolderScanSummary scanDataFolder(const QString &rootPath, int maxFiles) {
    DataFolderScanSummary summary;
    const QString cleaned = rootPath.trimmed();
    summary.rootPath = cleaned;
    if (cleaned.isEmpty()) {
        summary.error = trText(QStringLiteral("请指定本地数据文件或目录路径"));
        return summary;
    }

    const QFileInfo rootInfo(cleaned);
    if (!rootInfo.exists()) {
        summary.error = trText(QStringLiteral("路径不存在：%1")).arg(cleaned);
        return summary;
    }

    summary.rootPath = QDir::toNativeSeparators(rootInfo.absoluteFilePath());
    const int limit = std::clamp(maxFiles, 1, 10000);
    QSet<QString> usedViewNames;

    auto registerEntry = [&](const QString &rawViewBase,
                             const QString &absPath,
                             const QString &relPath,
                             DataFolderFileKind kind,
                             qint64 sizeBytes,
                             const QDateTime &modifiedAt,
                             bool isDir) {
        if (int(summary.entries.size()) >= limit) {
            summary.truncated = true;
            return;
        }
        const QString base = sanitizeDataFolderViewName(rawViewBase);
        QString unique = base;
        int suffix = 2;
        while (usedViewNames.contains(unique)) {
            unique = QStringLiteral("%1_%2").arg(base).arg(suffix++);
        }
        usedViewNames.insert(unique);

        DataFolderFileEntry entry;
        entry.relativePath = relPath;
        entry.fullPath = QDir::toNativeSeparators(absPath);
        entry.viewName = unique;
        entry.format = kind;
        entry.sizeBytes = sizeBytes < 0 ? 0 : sizeBytes;
        entry.modifiedAt = modifiedAt;
        entry.isDirectory = isDir;

        const QString fmtLabel = dataFolderFormatLabel(kind);
        summary.formatCounts[fmtLabel] = summary.formatCounts.value(fmtLabel, 0) + 1;
        summary.totalBytes += entry.sizeBytes;
        summary.entries.append(std::move(entry));
    };

    if (rootInfo.isFile()) {
        const auto fmt = detectDataFolderFormat(rootInfo.fileName());
        if (!fmt) {
            summary.error = trText(QStringLiteral("不支持的数据文件格式：%1")).arg(rootInfo.fileName());
            return summary;
        }
        registerEntry(rootInfo.completeBaseName(),
                      rootInfo.absoluteFilePath(),
                      rootInfo.fileName(),
                      *fmt,
                      rootInfo.size(),
                      rootInfo.lastModified(),
                      false);
        return summary;
    }

    const QDir rootDir(rootInfo.absoluteFilePath());
    if (isDeltaLakeDirectory(rootDir)) {
        registerEntry(rootInfo.fileName(),
                      rootInfo.absoluteFilePath(),
                      QStringLiteral("."),
                      DataFolderFileKind::DeltaLake,
                      computeDirectorySizeBounded(rootInfo.absoluteFilePath()),
                      rootInfo.lastModified(),
                      true);
        return summary;
    }
    if (isIcebergDirectory(rootDir)) {
        registerEntry(rootInfo.fileName(),
                      rootInfo.absoluteFilePath(),
                      QStringLiteral("."),
                      DataFolderFileKind::Iceberg,
                      computeDirectorySizeBounded(rootInfo.absoluteFilePath()),
                      rootInfo.lastModified(),
                      true);
        return summary;
    }

    // Explicit DFS stack avoids descending into hidden/junk directories or lakehouse internals.
    QStack<QString> dirStack;
    dirStack.push(rootDir.absolutePath());
    int visited = 0;

    while (!dirStack.isEmpty() && !summary.truncated) {
        const QString currentPath = dirStack.pop();
        const QDir currentDir(currentPath);
        const QFileInfoList children = currentDir.entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
            QDir::Name | QDir::IgnoreCase);

        QStringList subDirsToPush;
        for (int i = 0; i < int(children.size()); ++i) {
            if (++visited > kMaxVisitedEntries) {
                summary.truncated = true;
                break;
            }
            const QFileInfo &fi = children.at(i);
            const QString fileName = fi.fileName();
            const QString absPath = fi.absoluteFilePath();

            if (fi.isDir()) {
                if (isJunkDirectoryName(fileName))
                    continue;
                const QDir subDir(absPath);
                if (isDeltaLakeDirectory(subDir)) {
                    registerEntry(fileName,
                                  absPath,
                                  rootDir.relativeFilePath(absPath),
                                  DataFolderFileKind::DeltaLake,
                                  computeDirectorySizeBounded(absPath),
                                  fi.lastModified(),
                                  true);
                    if (summary.truncated)
                        break;
                    continue;
                }
                if (isIcebergDirectory(subDir)) {
                    registerEntry(fileName,
                                  absPath,
                                  rootDir.relativeFilePath(absPath),
                                  DataFolderFileKind::Iceberg,
                                  computeDirectorySizeBounded(absPath),
                                  fi.lastModified(),
                                  true);
                    if (summary.truncated)
                        break;
                    continue;
                }
                subDirsToPush.append(absPath);
                continue;
            }

            if (fileName.startsWith(QLatin1Char('.')))
                continue;
            const auto fmt = detectDataFolderFormat(fileName);
            if (!fmt)
                continue;

            const QString relPath = rootDir.relativeFilePath(absPath);
            QString viewBase = fi.completeBaseName();
            if (relPath.contains(QLatin1Char('/'))) {
                QString relNoExt = relPath;
                const int lastDot = relNoExt.lastIndexOf(QLatin1Char('.'));
                const int lastSlash = relNoExt.lastIndexOf(QLatin1Char('/'));
                if (lastDot > lastSlash)
                    relNoExt.truncate(lastDot);
                viewBase = relNoExt;
            }
            registerEntry(viewBase,
                          absPath,
                          relPath,
                          *fmt,
                          fi.size(),
                          fi.lastModified(),
                          false);
            if (summary.truncated)
                break;
        }

        // Push in reverse order so DFS traverses alphabetically.
        for (int i = int(subDirsToPush.size()) - 1; i >= 0; --i) {
            dirStack.push(subDirsToPush.at(i));
        }
    }

    std::sort(summary.entries.begin(), summary.entries.end(),
              [](const DataFolderFileEntry &a, const DataFolderFileEntry &b) {
                  const int cmp = a.relativePath.compare(b.relativePath, Qt::CaseInsensitive);
                  if (cmp != 0)
                      return cmp < 0;
                  return a.relativePath < b.relativePath;
              });

    return summary;
}

QString buildDataFolderReadExpr(const DataFolderFileEntry &entry) {
    const QString pathExpr = entry.fullPath.isEmpty() ? entry.relativePath : entry.fullPath;
    const QString lit = escapeDuckDbPathLiteral(pathExpr);
    switch (entry.format) {
    case DataFolderFileKind::Parquet:
        return QStringLiteral("read_parquet(%1)").arg(lit);
    case DataFolderFileKind::Csv:
        return QStringLiteral("read_csv_auto(%1)").arg(lit);
    case DataFolderFileKind::Tsv:
        return QStringLiteral("read_csv_auto(%1, delim='\\t')").arg(lit);
    case DataFolderFileKind::JsonLines:
        return QStringLiteral("read_json_auto(%1, format='newline_delimited')").arg(lit);
    case DataFolderFileKind::Json:
        return QStringLiteral("read_json_auto(%1)").arg(lit);
    case DataFolderFileKind::ArrowIpc:
        return QStringLiteral("read_ipc(%1)").arg(lit);
    case DataFolderFileKind::DeltaLake:
        return QStringLiteral("delta_scan(%1)").arg(lit);
    case DataFolderFileKind::Iceberg:
        return QStringLiteral("iceberg_scan(%1)").arg(lit);
    }
    return QStringLiteral("read_parquet(%1)").arg(lit);
}

QString buildDataFolderPreviewSql(const DataFolderFileEntry &entry, int limit) {
    const int safeLimit = std::clamp(limit, 1, 100000);
    return QStringLiteral("SELECT *\nFROM %1\nLIMIT %2;")
        .arg(buildDataFolderReadExpr(entry))
        .arg(safeLimit);
}

QString buildDataFolderSchemaSql(const DataFolderFileEntry &entry) {
    return QStringLiteral("DESCRIBE SELECT * FROM %1;")
        .arg(buildDataFolderReadExpr(entry));
}

QString buildDataFolderCountSql(const DataFolderFileEntry &entry) {
    return QStringLiteral("SELECT COUNT(*) AS row_count FROM %1;")
        .arg(buildDataFolderReadExpr(entry));
}

QString buildDataFolderJoinSql(const QVector<DataFolderFileEntry> &entries,
                               const QString &joinType,
                               const QString &joinKey) {
    if (entries.isEmpty())
        return {};
    if (int(entries.size()) == 1)
        return buildDataFolderPreviewSql(entries.at(0), 200);

    const QString normalizedJoin = normalizeJoinType(joinType);
    const QString quotedKey = quoteDuckDbIdentifier(joinKey);
    const bool isCross = (normalizedJoin == QLatin1String("CROSS JOIN"));

    QStringList lines;
    lines.append(QStringLiteral("SELECT *"));
    lines.append(QStringLiteral("FROM %1 AS t1").arg(buildDataFolderReadExpr(entries.at(0))));
    for (int i = 1; i < int(entries.size()); ++i) {
        const QString alias = QStringLiteral("t%1").arg(i + 1);
        const QString expr = buildDataFolderReadExpr(entries.at(i));
        if (isCross) {
            lines.append(QStringLiteral("%1 %2 AS %3").arg(normalizedJoin, expr, alias));
        } else {
            lines.append(QStringLiteral("%1 %2 AS %3 ON t1.%4 = %3.%4")
                             .arg(normalizedJoin, expr, alias, quotedKey));
        }
    }
    lines.append(QStringLiteral("LIMIT 200;"));
    return lines.join(QLatin1Char('\n'));
}

QString buildDataFolderExportParquetSql(const QString &querySql,
                                        const QString &outputPath,
                                        const QString &compression) {
    const QString body = stripTrailingSemicolons(querySql);
    const QString cleanedOut = outputPath.trimmed();
    if (body.isEmpty() || cleanedOut.isEmpty())
        return {};
    const QString comp = normalizeParquetCompression(compression);
    return QStringLiteral("COPY (\n%1\n) TO %2 (FORMAT PARQUET, COMPRESSION %3);")
        .arg(body, escapeDuckDbPathLiteral(cleanedOut), comp);
}

QueryResult executeDataFolderSql(const ConnectionProfile &profile,
                                 const QString &sql,
                                 QueryLimits limits,
                                 const Cancellation &cancel) {
    QueryResult out;
    QElapsedTimer timer;
    timer.start();

    const QString trimmedSql = sql.trimmed();
    if (trimmedSql.isEmpty()) {
        out.error = trText(QStringLiteral("请输入要执行的 SQL 语句"));
        return out;
    }

    if (cancel && cancel->load()) {
        out.cancelled = true;
        out.error = trText(QStringLiteral("查询已取消"));
        return out;
    }

    const QString rootPath = resolveDataFolderRoot(profile);
    if (rootPath.isEmpty()) {
        out.error = trText(QStringLiteral("未配置数据文件目录路径"));
        return out;
    }

    const QueryLimits safeLimits = limits.clamped();
    ConnectionProfile dataProfile = profile;
    dataProfile.driver = DatabaseKind::DataFiles;
    dataProfile.database = rootPath;

    try {
        auto db = connectDatabase(dataProfile);
        if (!db) {
            out.error = trText(QStringLiteral("无法初始化数据文件查询引擎"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
        if (cancel && cancel->load()) {
            out.cancelled = true;
            out.error = trText(QStringLiteral("查询已取消"));
            out.elapsedMs = timer.elapsed();
            return out;
        }
        out = db->execute(trimmedSql, safeLimits, cancel);
        if (out.elapsedMs <= 0)
            out.elapsedMs = timer.elapsed();
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.elapsedMs = timer.elapsed();
    } catch (...) {
        out.error = trText(QStringLiteral("执行数据文件 SQL 时发生未知异常"));
        out.elapsedMs = timer.elapsed();
    }

    return out;
}

} // namespace quesail
