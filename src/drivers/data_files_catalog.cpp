// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_files_catalog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {

#ifdef QUESAIL_HAS_DUCKDB
std::unique_ptr<Database> connectDuckDb(const ConnectionProfile &profile);
#else
std::unique_ptr<Database> connectDuckDbWorker(const ConnectionProfile &profile);
#endif

namespace {

bool isDeltaDirectory(const QDir &dir) {
    return QFileInfo(dir.filePath(QStringLiteral("_delta_log"))).isDir();
}

bool isIcebergDirectory(const QDir &dir) {
    const QDir metaDir(dir.filePath(QStringLiteral("metadata")));
    if (!metaDir.exists()) return false;
    const QStringList entries = metaDir.entryList(
        QStringList{QStringLiteral("*.metadata.json"), QStringLiteral("version-hint.text")},
        QDir::Files);
    return !entries.isEmpty();
}

std::optional<DataFileFormat> detectFileFormat(const QString &filePath) {
    const QString lower = QFileInfo(filePath).fileName().toLower();
    if (lower.endsWith(QStringLiteral(".parquet")) || lower.endsWith(QStringLiteral(".pq")))
        return DataFileFormat::Parquet;
    if (lower.endsWith(QStringLiteral(".csv"))) return DataFileFormat::Csv;
    if (lower.endsWith(QStringLiteral(".tsv"))) return DataFileFormat::Tsv;
    if (lower.endsWith(QStringLiteral(".jsonl")) || lower.endsWith(QStringLiteral(".ndjson")))
        return DataFileFormat::JsonLines;
    if (lower.endsWith(QStringLiteral(".json"))) return DataFileFormat::Json;
    if (lower.endsWith(QStringLiteral(".arrow")) || lower.endsWith(QStringLiteral(".ipc")) ||
        lower.endsWith(QStringLiteral(".feather")))
        return DataFileFormat::ArrowIpc;
    return std::nullopt;
}

qint64 directorySizeBounded(const QString &dirPath, int maxFiles = 200) {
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

QString quoteIdent(const QString &ident) {
    QString escaped = ident;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString resolveRootPath(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    if (!db.isEmpty()) return db;
    return profile.host.trimmed();
}

class DataFilesMetadataOnlyDatabase final : public Database {
public:
    explicit DataFilesMetadataOnlyDatabase(const ConnectionProfile &profile)
        : rootPath_(resolveRootPath(profile)) {
        const auto scanned = scanDataFileDatasets(rootPath_, 200);
        if (!scanned.error.isEmpty())
            throw std::runtime_error(scanned.error.toStdString());
        datasets_ = scanned.datasets;
        truncated_ = scanned.truncated;
    }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        Q_UNUSED(cancel);
        QueryResult r;
        const QString trimmed = sql.trimmed();
        if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("SHOW TABLES"), Qt::CaseInsensitive) == 0 ||
            trimmed.startsWith(QStringLiteral("SELECT"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("view_name"), QStringLiteral("format"),
                                    QStringLiteral("size_bytes"), QStringLiteral("path")};
            r.columnTypes = QStringList{QStringLiteral("VARCHAR"), QStringLiteral("VARCHAR"),
                                        QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
            const int cap = std::min(int(datasets_.size()), std::max(1, limits.maxRows));
            for (int i = 0; i < cap; ++i) {
                const auto &ds = datasets_.at(i);
                r.rows.append(QVector<QVariant>{ds.viewName, dataFileFormatName(ds.format), ds.sizeBytes, ds.path});
            }
            r.truncated = truncated_ || int(datasets_.size()) > cap;
            r.title = quesail::trText(QStringLiteral("当前构建未启用 DuckDB 组件，仅展示数据文件目录清单（共 %1 项）"))
                          .arg(int(datasets_.size()));
            return r;
        }
        r.error = quesail::trText(QStringLiteral("数据文件 SQL 查询需要启用 DuckDB 组件"));
        return r;
    }

    QStringList tables() override {
        QStringList out;
        for (const auto &ds : datasets_) out << ds.viewName;
        return out;
    }

    QString serverVersion() override {
        return QStringLiteral("DataFiles Catalog (metadata-only)");
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        Q_UNUSED(cancel);
        CatalogResult out;
        if (parent.kind == QLatin1String("connection")) {
            CatalogNode tablesNode = parent;
            tablesNode.kind = QStringLiteral("tables");
            tablesNode.name = quesail::trText(QStringLiteral("数据文件视图"));
            tablesNode.expandable = true;
            out.nodes.append(std::move(tablesNode));
        } else if (parent.kind == QLatin1String("tables")) {
            for (const auto &ds : datasets_) {
                CatalogNode node = parent;
                node.kind = QStringLiteral("table");
                node.schema = QStringLiteral("main");
                node.object = node.name = ds.viewName;
                node.detail = dataFileFormatName(ds.format);
                node.expandable = false;
                out.nodes.append(std::move(node));
            }
            out.truncated = truncated_;
        }
        return out;
    }

private:
    QString rootPath_;
    QVector<DataFileDataset> datasets_;
    bool truncated_ = false;
};

class DataFilesDuckDbDatabase final : public Database {
public:
    DataFilesDuckDbDatabase(std::unique_ptr<Database> inner,
                            const QString &rootPath,
                            const QVector<DataFileDataset> &datasets,
                            bool truncated)
        : inner_(std::move(inner)), rootPath_(rootPath), datasets_(datasets), truncated_(truncated) {}

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return inner_->execute(sql, limits, cancel);
    }

    QueryResult executeBound(const QString &sql, const QVector<QVariant> &vals, QueryLimits limits,
                             const Cancellation &cancel) override {
        return inner_->executeBound(sql, vals, limits, cancel);
    }

    QStringList tables() override {
        QStringList out;
        for (const auto &ds : datasets_) out << ds.viewName;
        return out;
    }

    QString serverVersion() override {
        return QStringLiteral("DuckDB DataFiles (%1)").arg(inner_->serverVersion());
    }

    bool healthy() const override { return inner_->healthy(); }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        return inner_->nativeCatalog(parent, cancel);
    }

private:
    std::unique_ptr<Database> inner_;
    QString rootPath_;
    QVector<DataFileDataset> datasets_;
    bool truncated_ = false;
};

} // namespace

QString dataFileFormatName(DataFileFormat format) {
    switch (format) {
    case DataFileFormat::Parquet: return QStringLiteral("Parquet");
    case DataFileFormat::Csv: return QStringLiteral("CSV");
    case DataFileFormat::Tsv: return QStringLiteral("TSV");
    case DataFileFormat::JsonLines: return QStringLiteral("JSONL");
    case DataFileFormat::Json: return QStringLiteral("JSON");
    case DataFileFormat::ArrowIpc: return QStringLiteral("Arrow IPC");
    case DataFileFormat::DeltaLake: return QStringLiteral("Delta Lake");
    case DataFileFormat::Iceberg: return QStringLiteral("Apache Iceberg");
    }
    return QStringLiteral("File");
}

QString sanitizeDataFileViewName(const QString &rawName) {
    QString out = rawName.trimmed();
    out.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]+")), QStringLiteral("_"));
    while (out.startsWith(QLatin1Char('_'))) out.remove(0, 1);
    while (out.endsWith(QLatin1Char('_'))) out.chop(1);
    if (out.isEmpty()) out = QStringLiteral("dataset");
    if (out.at(0).isDigit()) out.prepend(QLatin1Char('t'));
    if (out.size() > 64) out.truncate(64);
    return out.toLower();
}

QString escapeSqlStringLiteral(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString buildDataFileReadExpression(const DataFileDataset &dataset) {
    const QString lit = escapeSqlStringLiteral(dataset.path);
    switch (dataset.format) {
    case DataFileFormat::Parquet:
        return QStringLiteral("read_parquet(%1)").arg(lit);
    case DataFileFormat::Csv:
        return QStringLiteral("read_csv_auto(%1)").arg(lit);
    case DataFileFormat::Tsv:
        return QStringLiteral("read_csv_auto(%1, delim='\\t')").arg(lit);
    case DataFileFormat::JsonLines:
        return QStringLiteral("read_json_auto(%1, format='newline_delimited')").arg(lit);
    case DataFileFormat::Json:
        return QStringLiteral("read_json_auto(%1)").arg(lit);
    case DataFileFormat::ArrowIpc:
        return QStringLiteral("read_parquet(%1)").arg(lit);
    case DataFileFormat::DeltaLake:
        return QStringLiteral("delta_scan(%1)").arg(lit);
    case DataFileFormat::Iceberg:
        return QStringLiteral("iceberg_scan(%1)").arg(lit);
    }
    return QStringLiteral("read_parquet(%1)").arg(lit);
}

QString buildDataFileCreateViewSql(const DataFileDataset &dataset) {
    return QStringLiteral("CREATE OR REPLACE VIEW %1 AS SELECT * FROM %2")
        .arg(quoteIdent(dataset.viewName), buildDataFileReadExpression(dataset));
}

bool isQueryableObjectStorageFile(const QString &objectKey) {
    const QString lower = objectKey.trimmed().toLower();
    return lower.endsWith(QStringLiteral(".parquet")) ||
           lower.endsWith(QStringLiteral(".pq")) ||
           lower.endsWith(QStringLiteral(".csv")) ||
           lower.endsWith(QStringLiteral(".tsv")) ||
           lower.endsWith(QStringLiteral(".jsonl")) ||
           lower.endsWith(QStringLiteral(".ndjson")) ||
           lower.endsWith(QStringLiteral(".json"));
}

QString buildDuckDbQueryForObjectPath(const QString &uriOrPath, const QString &bucket, const QString &key) {
    DataFileDataset ds;
    ds.path = uriOrPath;
    if (ds.path.isEmpty() && !bucket.isEmpty())
        ds.path = QStringLiteral("s3://%1/%2").arg(bucket, key);
    const QString targetName = key.isEmpty() ? uriOrPath : key;
    ds.format = detectFileFormat(targetName).value_or(DataFileFormat::Parquet);
    return QStringLiteral("SELECT *\nFROM %1\nLIMIT 200;").arg(buildDataFileReadExpression(ds));
}

DataFileScanResult scanDataFileDatasets(const QString &rootPath, int maxDatasets) {
    DataFileScanResult res;
    const QString cleaned = rootPath.trimmed();
    if (cleaned.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("请填写本地数据文件或目录路径"));
        return res;
    }
    const QFileInfo rootInfo(cleaned);
    if (!rootInfo.exists()) {
        res.error = quesail::trText(QStringLiteral("路径不存在：%1")).arg(cleaned);
        return res;
    }

    const int limit = std::clamp(maxDatasets, 1, 500);
    QSet<QString> usedNames;
    auto registerDataset = [&](const QString &baseName, const QString &absPath,
                               const QString &relPath, DataFileFormat fmt,
                               qint64 sizeBytes, bool isDir) {
        if (int(res.datasets.size()) >= limit) {
            res.truncated = true;
            return;
        }
        QString name = sanitizeDataFileViewName(baseName);
        QString unique = name;
        int suffix = 2;
        while (usedNames.contains(unique)) {
            unique = QStringLiteral("%1_%2").arg(name).arg(suffix++);
        }
        usedNames.insert(unique);
        DataFileDataset ds;
        ds.viewName = unique;
        ds.path = QDir::toNativeSeparators(absPath);
        ds.relativePath = relPath;
        ds.format = fmt;
        ds.sizeBytes = sizeBytes;
        ds.isDirectory = isDir;
        res.datasets.append(std::move(ds));
    };

    if (rootInfo.isFile()) {
        const auto fmt = detectFileFormat(rootInfo.absoluteFilePath());
        if (!fmt) {
            res.error = quesail::trText(QStringLiteral("不支持的数据文件格式：%1")).arg(rootInfo.fileName());
            return res;
        }
        registerDataset(rootInfo.completeBaseName(), rootInfo.absoluteFilePath(),
                        rootInfo.fileName(), *fmt, rootInfo.size(), false);
        return res;
    }

    const QDir rootDir(rootInfo.absoluteFilePath());
    if (isDeltaDirectory(rootDir)) {
        registerDataset(rootInfo.fileName(), rootInfo.absoluteFilePath(),
                        QStringLiteral("."), DataFileFormat::DeltaLake,
                        directorySizeBounded(rootInfo.absoluteFilePath()), true);
        return res;
    }
    if (isIcebergDirectory(rootDir)) {
        registerDataset(rootInfo.fileName(), rootInfo.absoluteFilePath(),
                        QStringLiteral("."), DataFileFormat::Iceberg,
                        directorySizeBounded(rootInfo.absoluteFilePath()), true);
        return res;
    }

    QStringList skipDirs;
    QDirIterator it(rootInfo.absoluteFilePath(), QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    int visited = 0;
    while (it.hasNext() && visited < 5000) {
        it.next();
        ++visited;
        const QFileInfo fi = it.fileInfo();
        const QString abs = fi.absoluteFilePath();
        bool skipped = false;
        for (const QString &prefix : skipDirs) {
            if (abs.startsWith(prefix)) {
                skipped = true;
                break;
            }
        }
        if (skipped) continue;
        if (fi.isDir()) {
            const QDir sub(abs);
            if (isDeltaDirectory(sub)) {
                registerDataset(fi.fileName(), abs, rootDir.relativeFilePath(abs),
                                DataFileFormat::DeltaLake, directorySizeBounded(abs), true);
                skipDirs.append(abs + QLatin1Char('/'));
            } else if (isIcebergDirectory(sub)) {
                registerDataset(fi.fileName(), abs, rootDir.relativeFilePath(abs),
                                DataFileFormat::Iceberg, directorySizeBounded(abs), true);
                skipDirs.append(abs + QLatin1Char('/'));
            }
            continue;
        }
        const auto fmt = detectFileFormat(abs);
        if (!fmt) continue;
        const QString rel = rootDir.relativeFilePath(abs);
        QString base = fi.completeBaseName();
        if (rel.contains(QLatin1Char('/'))) {
            QString relNoExt = rel;
            const int dot = relNoExt.lastIndexOf(QLatin1Char('.'));
            if (dot > relNoExt.lastIndexOf(QLatin1Char('/'))) relNoExt.truncate(dot);
            base = relNoExt;
        }
        registerDataset(base, abs, rel, *fmt, fi.size(), false);
        if (res.truncated) break;
    }

    std::sort(res.datasets.begin(), res.datasets.end(), [](const DataFileDataset &a, const DataFileDataset &b) {
        return a.viewName < b.viewName;
    });
    return res;
}

std::unique_ptr<Database> connectDataFiles(const ConnectionProfile &profile) {
    const QString rootPath = resolveRootPath(profile);
    const auto scanned = scanDataFileDatasets(rootPath, 200);
    if (!scanned.error.isEmpty())
        throw std::runtime_error(scanned.error.toStdString());

#ifdef QUESAIL_HAS_DUCKDB
    ConnectionProfile duckProfile = profile;
    duckProfile.driver = DatabaseKind::DuckDb;
    duckProfile.database = QStringLiteral(":memory:");
    auto inner = connectDuckDb(duckProfile);
#else
    if (workerExecutablePath(DriverPackage::DuckDbWorker).isEmpty())
        return std::make_unique<DataFilesMetadataOnlyDatabase>(profile);
    ConnectionProfile duckProfile = profile;
    duckProfile.driver = DatabaseKind::DuckDb;
    duckProfile.database = QStringLiteral(":memory:");
    auto inner = connectDuckDbWorker(duckProfile);
#endif
    const Cancellation cancel = std::make_shared<std::atomic_bool>(false);
    const QueryLimits ddlLimits{10, 1024 * 1024, 4096};
    for (const auto &ds : scanned.datasets) {
        if (ds.format == DataFileFormat::ArrowIpc) continue;
        const auto res = inner->execute(buildDataFileCreateViewSql(ds), ddlLimits, cancel);
        if (!res.error.isEmpty()) {
            // Non-fatal per-file warning: skip unreadable datasets cleanly so valid files remain queryable.
            continue;
        }
    }
    return std::make_unique<DataFilesDuckDbDatabase>(std::move(inner), rootPath, scanned.datasets, scanned.truncated);
}

} // namespace quesail
