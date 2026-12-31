// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_external_loader.hpp"

#include "data_generation_scale.hpp"
#include "data_generation_unique.hpp"
#include "generation_rules.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace quesail {

namespace {

QString sanitizeFileStem(const QString &raw) {
    QString out = raw.trimmed();
    out.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    while (out.contains(QStringLiteral("..")))
        out.replace(QStringLiteral(".."), QStringLiteral("_"));
    if (out.isEmpty())
        out = QStringLiteral("export_table");
    return out;
}

QString shellQuote(const QString &arg) {
    QString escaped = arg;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString safeHost(const ConnectionProfile &p) {
    return p.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : p.host.trimmed();
}

QString safeUser(const ConnectionProfile &p) {
    return p.user.trimmed().isEmpty() ? QStringLiteral("<USER>") : p.user.trimmed();
}

qint64 parseRequestedRowCount(const GenerationRequest &req) {
    if (req.sizeMode == GenerationSizeMode::Capacity) {
        bool ok = false;
        const double num = req.size.trimmed().left(req.size.trimmed().size() - 2).toDouble(&ok);
        if (ok && num > 0) return qBound<qint64>(1, qint64(num * 1024), maximumGenerationRows);
    }
    bool ok = false;
    const qint64 rows = req.size.trimmed().toLongLong(&ok);
    if (!ok || rows <= 0)
        return 1000;
    return std::min<qint64>(rows, maximumGenerationRows);
}

QString joinQualifiedUnquoted(const TableDefinition &table, DatabaseKind kind) {
    const QString tbl = table.node.object;
    const QString schema = table.node.schema.trimmed();
    if (schema.isEmpty() || kind == DatabaseKind::SQLite)
        return tbl;
    return schema + QLatin1Char('.') + tbl;
}

} // namespace

ExternalLoaderSpec buildExternalBulkLoaderSpec(const ConnectionProfile &profile,
                                               const TableDefinition &table,
                                               const QStringList &columns,
                                               const QString &outputDir,
                                               const QString &baseName) {
    ExternalLoaderSpec spec;
    const QString stem = sanitizeFileStem(baseName.isEmpty() ? table.node.object : baseName);
    const QDir dir(outputDir);
    spec.dataFileName = stem + QStringLiteral(".csv");
    const QString dataPath = dir.filePath(spec.dataFileName);
    const DatabaseKind kind = profile.driver;
    const QString host = safeHost(profile);
    const int port = profile.port > 0 ? profile.port : 0;
    const QString user = safeUser(profile);
    const QString dbName = profile.database.trimmed().isEmpty() ? QStringLiteral("<DB>") : profile.database.trimmed();
    const QString tableUnquoted = joinQualifiedUnquoted(table, kind);
    const QString tableQuoted = generation::quoteBulkQualifiedTable(table, kind);
    QStringList quotedCols;
    quotedCols.reserve(int(columns.size()));
    for (int i = 0; i < int(columns.size()); ++i)
        quotedCols.append(generation::quoteBulkIdentifier(columns.at(i), kind));

    // NOTE: Never emit real database passwords into generated scripts or control files.
    if (kind == DatabaseKind::Dameng) {
        spec.supported = true;
        spec.toolName = QStringLiteral("dmfldr");
        spec.toolLabel = QStringLiteral("达梦 DM8 dmfldr 高速装载");
        spec.controlFileName = stem + QStringLiteral(".ctl");
        const QString ctlPath = dir.filePath(spec.controlFileName);
        spec.controlFileContent = QStringLiteral(
            "OPTIONS (\n"
            "  DIRECT = TRUE\n"
            "  ROWS = 50000\n"
            "  ERRORS = 50\n"
            "  CHARACTER_CODE = 'UTF-8'\n"
            ")\n"
            "LOAD DATA\n"
            "INFILE '%1'\n"
            "BADFILE '%2.bad'\n"
            "INTO TABLE %3\n"
            "FIELDS ',' OPTIONALLY ENCLOSED BY '\"'\n"
            "(\n  %4\n)\n")
            .arg(dataPath, dir.filePath(stem), tableQuoted, quotedCols.join(QStringLiteral(",\n  ")));
        spec.commandTemplate = QStringLiteral("dmfldr USERID=\"%1/<PASSWORD>@%2:%3\" CONTROL=%4 DIRECT=TRUE")
                                   .arg(user, host)
                                   .arg(port > 0 ? port : 5236)
                                   .arg(shellQuote(ctlPath));
        spec.notes.append(QStringLiteral("出于安全考虑，命令中使用 <PASSWORD> 占位符，请替换为真实密码后执行。"));
        spec.notes.append(QStringLiteral("DIRECT=TRUE 绕过 SQL 层直接写数据页，适合千万级离线初始化。"));
        return spec;
    }

    if (usesOracleSql(kind) || kind == DatabaseKind::OceanBaseOracle || kind == DatabaseKind::YashanDb) {
        spec.supported = true;
        spec.toolName = QStringLiteral("sqlldr");
        spec.toolLabel = QStringLiteral("Oracle SQL*Loader (sqlldr)");
        spec.controlFileName = stem + QStringLiteral(".ctl");
        const QString ctlPath = dir.filePath(spec.controlFileName);
        spec.controlFileContent = QStringLiteral(
            "OPTIONS (DIRECT=TRUE, ROWS=50000, BINDSIZE=20971520, READSIZE=20971520)\n"
            "LOAD DATA\n"
            "CHARACTERSET AL32UTF8\n"
            "INFILE '%1'\n"
            "BADFILE '%2.bad'\n"
            "APPEND\n"
            "INTO TABLE %3\n"
            "FIELDS TERMINATED BY ',' OPTIONALLY ENCLOSED BY '\"'\n"
            "TRAILING NULLCOLS\n"
            "(\n  %4\n)\n")
            .arg(dataPath, dir.filePath(stem), tableQuoted, quotedCols.join(QStringLiteral(",\n  ")));
        spec.commandTemplate = QStringLiteral("sqlldr userid=%1/<PASSWORD>@%2:%3/%4 control=%5 direct=true parallel=true")
                                   .arg(user, host)
                                   .arg(port > 0 ? port : 1521)
                                   .arg(dbName, shellQuote(ctlPath));
        spec.notes.append(QStringLiteral("出于安全考虑，命令中使用 <PASSWORD> 占位符，请替换为真实密码后执行。"));
        spec.notes.append(QStringLiteral("direct=true 启用 Direct Path Load，吞吐通常比逐行 INSERT 高 20–50 倍。"));
        return spec;
    }

    if (kind == DatabaseKind::SQLServer) {
        spec.supported = true;
        spec.toolName = QStringLiteral("bcp");
        spec.toolLabel = QStringLiteral("SQL Server bcp 大容量导入");
        spec.controlFileName = stem + QStringLiteral(".load.txt");
        spec.controlFileContent = QStringLiteral(
            "# SQL Server bcp import reference\n"
            "# Target: %1.%2\n"
            "# Data file: %3\n"
            "# Columns: %4\n")
            .arg(dbName, tableUnquoted, dataPath, columns.join(QStringLiteral(", ")));
        spec.commandTemplate = QStringLiteral("bcp %1 in %2 -c -t \",\" -S %3 -U %4 -P \"<PASSWORD>\" -b 50000 -h \"TABLOCK\"")
                                   .arg(shellQuote(dbName + QLatin1Char('.') + tableUnquoted),
                                        shellQuote(dataPath),
                                        shellQuote(port > 0 ? QStringLiteral("%1,%2").arg(host).arg(port) : host),
                                        shellQuote(user));
        spec.notes.append(QStringLiteral("出于安全考虑，命令中使用 <PASSWORD> 占位符，请替换为真实密码或改用 -T 集成认证。"));
        spec.notes.append(QStringLiteral("TABLOCK 启用最小日志批量装载模式，显著降低事务日志开销。"));
        return spec;
    }

    if (kind == DatabaseKind::Db2) {
        spec.supported = true;
        spec.toolName = QStringLiteral("db2 LOAD");
        spec.toolLabel = QStringLiteral("IBM DB2 LOAD");
        spec.controlFileName = stem + QStringLiteral(".sql");
        spec.controlFileContent = QStringLiteral(
            "CONNECT TO %1 USER %2;\n"
            "LOAD FROM '%3' OF DEL MODIFIED BY COLDEL, CODEPAGE=1208 INSERT INTO %4 (%5) NONRECOVERABLE;\n"
            "CONNECT RESET;\n")
            .arg(dbName, user, dataPath, tableQuoted, quotedCols.join(QStringLiteral(", ")));
        spec.commandTemplate = QStringLiteral("db2 \"LOAD FROM %1 OF DEL MODIFIED BY COLDEL, CODEPAGE=1208 INSERT INTO %2 NONRECOVERABLE\"")
                                   .arg(shellQuote(dataPath), tableQuoted);
        spec.notes.append(QStringLiteral("DB2 LOAD 需在已登录的 db2 会话中执行（密码不会写入脚本）。"));
        return spec;
    }

    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL ||
        kind == DatabaseKind::CockroachDb || kind == DatabaseKind::YugabyteDb) {
        const bool isOpenGauss = (kind == DatabaseKind::OpenGauss || kind == DatabaseKind::GaussDb ||
                                  kind == DatabaseKind::MogDb || kind == DatabaseKind::Vastbase ||
                                  kind == DatabaseKind::GBase8c);
        spec.supported = true;
        spec.toolName = isOpenGauss ? QStringLiteral("gsql") : QStringLiteral("psql");
        spec.toolLabel = isOpenGauss ? QStringLiteral("openGauss gsql \\copy") : QStringLiteral("PostgreSQL psql \\copy");
        spec.controlFileName = stem + QStringLiteral(".sql");
        const QString copyStmt = QStringLiteral("\\copy %1 (%2) FROM '%3' WITH (FORMAT csv, NULL '\\N');\n")
                                     .arg(tableQuoted, quotedCols.join(QStringLiteral(", ")), dataPath);
        spec.controlFileContent = copyStmt;
        spec.commandTemplate = QStringLiteral("%1 -h %2 -p %3 -U %4 -d %5 -f %6")
                                   .arg(spec.toolName,
                                        shellQuote(host),
                                        QString::number(port > 0 ? port : 5432),
                                        shellQuote(user),
                                        shellQuote(dbName),
                                        shellQuote(dir.filePath(spec.controlFileName)));
        spec.notes.append(QStringLiteral("运行后由命令行提示输入密码（或通过 PGPASSWORD / ~/.pgpass 传入），脚本不含密码。"));
        return spec;
    }

    if (isMySqlFamily(kind) || isAnalyticalMySql(kind)) {
        spec.supported = true;
        spec.toolName = QStringLiteral("mysql");
        spec.toolLabel = QStringLiteral("MySQL LOAD DATA LOCAL INFILE");
        spec.controlFileName = stem + QStringLiteral(".sql");
        spec.controlFileContent = QStringLiteral(
            "LOAD DATA LOCAL INFILE '%1'\n"
            "INTO TABLE %2\n"
            "CHARACTER SET utf8mb4\n"
            "FIELDS TERMINATED BY ',' OPTIONALLY ENCLOSED BY '\"' ESCAPED BY '\\\\'\n"
            "LINES TERMINATED BY '\\n'\n"
            "(%3);\n")
            .arg(dataPath, tableQuoted, quotedCols.join(QStringLiteral(", ")));
        spec.commandTemplate = QStringLiteral("mysql --local-infile=1 -h %1 -P %2 -u %3 -p %4 < %5")
                                   .arg(shellQuote(host),
                                        QString::number(port > 0 ? port : 3306),
                                        shellQuote(user),
                                        shellQuote(dbName),
                                        shellQuote(dir.filePath(spec.controlFileName)));
        spec.notes.append(QStringLiteral("命令使用 -p 交互式输入密码，脚本中不含任何真实密码。"));
        return spec;
    }

    spec.supported = true;
    spec.toolName = QStringLiteral("csv");
    spec.toolLabel = QStringLiteral("通用高速 CSV 数据包");
    spec.controlFileName = stem + QStringLiteral(".sql");
    spec.controlFileContent = QStringLiteral("-- Data file: %1\n-- Target table: %2\n-- Columns: %3\n")
                                  .arg(dataPath, tableQuoted, columns.join(QStringLiteral(", ")));
    spec.commandTemplate = QStringLiteral("# Use your database bulk loader to import %1 into %2")
                               .arg(shellQuote(dataPath), tableUnquoted);
    spec.notes.append(QStringLiteral("已生成标准 RFC-4180 UTF-8 CSV 文件（NULL 标记为 \\N），可用于外部工具高速导入。"));
    return spec;
}

ExternalLoaderExportResult exportExternalLoaderBundle(const ConnectionProfile &profile,
                                                      const TableDefinition &table,
                                                      const QJsonObject &rules,
                                                      const GenerationRequest &request,
                                                      const QString &outputDir,
                                                      const Cancellation &cancel,
                                                      const GenerationProgress &progress) {
    ExternalLoaderExportResult result;
    if (outputDir.trimmed().isEmpty()) {
        result.error = QStringLiteral("请先选择输出目录。");
        return result;
    }
    QDir dir(outputDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        result.error = QStringLiteral("无法创建输出目录。");
        return result;
    }

    const qint64 rowCount = parseRequestedRowCount(request);
    QStringList insertCols;
    QVector<generation::Rule> compiledRules;
    QVector<generation::FieldType> fieldTypes;
    for (int i = 0; i < int(table.columns.size()); ++i) {
        const TableColumn &col = table.columns.at(i);
        if (generation::readOnlyColumn(col))
            continue;
        const QJsonObject obj = rules.value(col.name).toObject();
        if (obj.value(QStringLiteral("kind")).toString() == QStringLiteral("default"))
            continue;
        const generation::FieldType ft = generation::fieldType(col, profile.driver);
        const generation::IntegerBounds ib = generation::checkBounds(table, col.name, generation::integerBounds(ft, profile.driver), ft.domainCheckExpression);
        try {
            compiledRules.append(generation::prepareRule(col, ft, profile.driver, ib, obj));
            insertCols.append(col.name);
            fieldTypes.append(ft);
        } catch (const std::exception &ex) {
            result.error = QString::fromUtf8(ex.what());
            return result;
        }
    }
    if (insertCols.isEmpty()) {
        result.error = QStringLiteral("没有可导出的目标列。");
        return result;
    }

    const QString stem = sanitizeFileStem(table.node.object);
    const ExternalLoaderSpec spec = buildExternalBulkLoaderSpec(profile, table, insertCols, outputDir, stem);
    result.dataFilePath = dir.filePath(spec.dataFileName);
    result.controlFilePath = dir.filePath(spec.controlFileName);
    result.scriptFilePath = dir.filePath(stem + QStringLiteral("_load.sh"));
    result.commandPreview = spec.commandTemplate;

    QFile dataFile(result.dataFilePath);
    if (!dataFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        result.error = quesail::trText(QStringLiteral("无法写入数据文件：%1")).arg(dataFile.errorString());
        return result;
    }

    constexpr int kBufferFlushBytes = 512 * 1024;
    QByteArray buffer;
    buffer.reserve(kBufferFlushBytes + 8192);
    generation::Random rng(request.seed);
    QVector<QVariant> rowValues;
    rowValues.reserve(int(compiledRules.size()));
    qint64 written = 0;

    for (qint64 r = 0; r < rowCount; ++r) {
        if (cancel && cancel->load()) {
            dataFile.close();
            dataFile.remove();
            result.error = QStringLiteral("已取消导出。");
            return result;
        }
        rowValues.clear();
        for (int c = 0; c < int(compiledRules.size()); ++c) {
            rowValues.append(compiledRules.at(c).generate(r, rng));
        }
        generation::appendCsvRowUtf8(buffer, rowValues, "\\N");
        ++written;
        if (int(buffer.size()) >= kBufferFlushBytes) {
            if (dataFile.write(buffer) != buffer.size()) {
                result.error = quesail::trText(QStringLiteral("写入数据文件失败：%1")).arg(dataFile.errorString());
                dataFile.close();
                return result;
            }
            buffer.clear();
            if (progress)
                progress(written, rowCount);
        }
    }
    if (!buffer.isEmpty()) {
        if (dataFile.write(buffer) != buffer.size()) {
            result.error = quesail::trText(QStringLiteral("写入数据文件失败：%1")).arg(dataFile.errorString());
            dataFile.close();
            return result;
        }
    }
    dataFile.close();

    QSaveFile ctlFile(result.controlFilePath);
    if (!ctlFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        result.error = quesail::trText(QStringLiteral("无法写入控制文件：%1")).arg(ctlFile.errorString());
        return result;
    }
    ctlFile.write(spec.controlFileContent.toUtf8());
    if (!ctlFile.commit()) {
        result.error = QStringLiteral("提交控制文件失败。");
        return result;
    }

    QString scriptContent = QStringLiteral("#!/usr/bin/env bash\nset -euo pipefail\n\n");
    scriptContent += QStringLiteral("# %1\n").arg(spec.toolLabel);
    for (int i = 0; i < int(spec.notes.size()); ++i)
        scriptContent += QStringLiteral("# %1\n").arg(spec.notes.at(i));
    scriptContent += QStringLiteral("\n%1\n").arg(spec.commandTemplate);

    QSaveFile scriptFile(result.scriptFilePath);
    if (scriptFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        scriptFile.write(scriptContent.toUtf8());
        scriptFile.commit();
        QFile::setPermissions(result.scriptFilePath,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                              QFileDevice::ReadGroup | QFileDevice::ReadOther);
    }

    result.ok = true;
    result.rowsWritten = written;
    if (progress)
        progress(written, rowCount);
    return result;
}

} // namespace quesail
