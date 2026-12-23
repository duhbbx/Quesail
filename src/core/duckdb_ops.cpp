// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/duckdb_ops.hpp"

#include "duckdb_catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_export_tools.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxOutputRows = 500;
constexpr int kMaxCellBytes = 64 * 1024;
constexpr qint64 kMaxResultBytes = 8 * 1024 * 1024;

QString quoteIdent(QString ident) {
    return QLatin1Char('"') + ident.replace(QLatin1Char('"'), QStringLiteral("\"\"")) + QLatin1Char('"');
}

QString quoteLit(QString value) {
    return QLatin1Char('\'') + value.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}

QString qualifiedTable(const QString &schema, const QString &table) {
    const QString s = schema.trimmed();
    const QString t = table.trimmed();
    if (t.isEmpty() || t.contains(QChar(0)))
        throw std::invalid_argument(quesail::trText(QStringLiteral("请选择表名。")).toStdString());
    if (s.contains(QChar(0)))
        throw std::invalid_argument(quesail::trText(QStringLiteral("Schema 名称无效。")).toStdString());
    return s.isEmpty() ? quoteIdent(t) : (quoteIdent(s) + QLatin1Char('.') + quoteIdent(t));
}

bool isValidIdentifier(const QString &name) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    return re.match(name).hasMatch();
}

bool isValidMemoryLimit(const QString &limit) {
    static const QRegularExpression re(
        QStringLiteral("^\\d+(?:\\.\\d+)?\\s*(?:B|KB|KiB|MB|MiB|GB|GiB|TB|TiB)$"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(limit).hasMatch();
}

QString normalizeCompression(const QString &compression) {
    const QString up = compression.trimmed().toUpper();
    if (up == QLatin1String("ZSTD") || up == QLatin1String("SNAPPY") ||
        up == QLatin1String("GZIP") || up == QLatin1String("UNCOMPRESSED")) {
        return up;
    }
    return QStringLiteral("ZSTD");
}

void ensureCleanPath(const QString &path, const QString &label) {
    if (path.trimmed().isEmpty() || path.contains(QChar(0)) ||
        path.contains(QLatin1Char('\r')) || path.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("%1路径为空或包含无效字符。")).arg(label).toStdString());
    }
}

void ensureDuckDbProfile(const ConnectionProfile &profile) {
    if (profile.driver != DatabaseKind::DuckDb)
        throw std::runtime_error(quesail::trText(QStringLiteral("当前连接不是 DuckDB 数据库。")).toStdString());
}

QueryResult runChecked(Database &db, const QString &sql, const Cancellation &cancel,
                       const QueryLimits &limits = {kMaxOutputRows, kMaxResultBytes, kMaxCellBytes}) {
    if (cancel && cancel->load())
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
    const auto res = db.execute(sql, limits, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return res;
}

QString formatRowsTable(const QueryResult &res) {
    if (res.rows.isEmpty())
        return quesail::trText(QStringLiteral("（无）"));
    QStringList lines;
    if (!res.columns.isEmpty())
        lines << res.columns.join(QStringLiteral(" | "));
    for (int r = 0; r < int(res.rows.size()); ++r) {
        QStringList cells;
        for (int c = 0; c < int(res.rows.at(r).size()); ++c)
            cells << res.rows.at(r).at(c).toString();
        lines << cells.join(QStringLiteral(" | "));
    }
    if (res.truncated || res.cellTruncated)
        lines << quesail::trText(QStringLiteral("...（结果已截断）"));
    return lines.join(QLatin1Char('\n'));
}

QString formatBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("0 B");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024)
        return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
    return QStringLiteral("%1 GiB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString buildS3SecretSqlWithOptionalKeys(const DuckDbS3SecretRequest &req) {
    if (req.accessKeyId.trimmed().isEmpty() && req.secretAccessKey.isEmpty() && req.spec.useCredentialChain) {
        QString base = buildDuckDbS3SecretSql(req.spec);
        if (req.persistent && base.startsWith(QLatin1String("CREATE OR REPLACE SECRET "))) {
            base.replace(0, 25, QStringLiteral("CREATE OR REPLACE PERSISTENT SECRET "));
        }
        return base;
    }
    const QString name = req.spec.secretName.trimmed();
    if (!isValidIdentifier(name))
        throw std::invalid_argument(quesail::trText(QStringLiteral("Secret 名称无效。")).toStdString());
    QString endpoint = req.spec.endpoint.trimmed();
    if (endpoint.startsWith(QLatin1String("https://"), Qt::CaseInsensitive))
        endpoint = endpoint.mid(8);
    else if (endpoint.startsWith(QLatin1String("http://"), Qt::CaseInsensitive))
        endpoint = endpoint.mid(7);
    while (endpoint.endsWith(QLatin1Char('/')))
        endpoint.chop(1);
    if (endpoint.isEmpty() || endpoint.contains(QChar(0)) || endpoint.contains(QLatin1Char('\'')) ||
        endpoint.contains(QLatin1Char('\r')) || endpoint.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument(quesail::trText(QStringLiteral("S3 Endpoint 无效。")).toStdString());
    }
    QStringList parts;
    parts << QStringLiteral("TYPE S3");
    if (!req.accessKeyId.trimmed().isEmpty())
        parts << QStringLiteral("KEY_ID %1").arg(quoteLit(req.accessKeyId.trimmed()));
    if (!req.secretAccessKey.isEmpty())
        parts << QStringLiteral("SECRET %1").arg(quoteLit(req.secretAccessKey));
    parts << QStringLiteral("ENDPOINT %1").arg(quoteLit(endpoint));
    if (!req.spec.region.trimmed().isEmpty())
        parts << QStringLiteral("REGION %1").arg(quoteLit(req.spec.region.trimmed()));
    parts << QStringLiteral("USE_SSL %1").arg(req.spec.useSsl ? QStringLiteral("true") : QStringLiteral("false"));
    parts << QStringLiteral("URL_STYLE %1").arg(req.spec.pathStyle ? QStringLiteral("'path'") : QStringLiteral("'vhost'"));
    return QStringLiteral("CREATE OR REPLACE %1SECRET %2 (%3);")
        .arg(req.persistent ? QStringLiteral("PERSISTENT ") : QString(),
             quoteIdent(name),
             parts.join(QStringLiteral(", ")));
}

} // namespace

QStringList buildDuckDbRuntimeSettingsSql(const DuckDbRuntimeSettings &settings) {
    QStringList out;
    const QString mem = settings.memoryLimit.trimmed();
    if (!mem.isEmpty()) {
        if (!isValidMemoryLimit(mem))
            throw std::invalid_argument(quesail::trText(QStringLiteral("DuckDB 内存上限格式无效，例如 4GB、512MiB")).toStdString());
        out << QStringLiteral("SET memory_limit = %1;").arg(quoteLit(mem));
    }
    if (settings.threads > 0) {
        if (settings.threads > 256)
            throw std::invalid_argument(quesail::trText(QStringLiteral("DuckDB 线程数须在 0（自动）至 256 之间")).toStdString());
        out << QStringLiteral("SET threads = %1;").arg(settings.threads);
    }
    const QString tmp = settings.tempDirectory.trimmed();
    if (!tmp.isEmpty()) {
        ensureCleanPath(tmp, quesail::trText(QStringLiteral("临时目录")));
        out << QStringLiteral("SET temp_directory = %1;").arg(quoteLit(tmp));
    }
    out << QStringLiteral("SET preserve_insertion_order = %1;")
               .arg(settings.preserveInsertionOrder ? QStringLiteral("true") : QStringLiteral("false"));
    return out;
}

QString buildDuckDbExportDatabaseSql(const QString &targetDir, DuckDbExportFormat format,
                                     const QString &compression) {
    ensureCleanPath(targetDir, quesail::trText(QStringLiteral("导出目录")));
    if (format == DuckDbExportFormat::Parquet) {
        return QStringLiteral("EXPORT DATABASE %1 (FORMAT PARQUET, COMPRESSION %2);")
            .arg(quoteLit(targetDir.trimmed()), normalizeCompression(compression));
    }
    return QStringLiteral("EXPORT DATABASE %1 (FORMAT CSV, DELIMITER ',');")
        .arg(quoteLit(targetDir.trimmed()));
}

QString buildDuckDbImportDatabaseSql(const QString &sourceDir) {
    ensureCleanPath(sourceDir, quesail::trText(QStringLiteral("导入目录")));
    return QStringLiteral("IMPORT DATABASE %1;").arg(quoteLit(sourceDir.trimmed()));
}

QStringList buildDuckDbCompactDatabaseSql(const QString &destinationFile, const QString &alias,
                                          const QString &sourceCatalog) {
    ensureCleanPath(destinationFile, quesail::trText(QStringLiteral("目标数据库文件")));
    if (!isValidIdentifier(alias))
        throw std::invalid_argument(quesail::trText(QStringLiteral("临时别名无效。")).toStdString());
    const QString src = sourceCatalog.trimmed().isEmpty() ? QStringLiteral("main") : sourceCatalog.trimmed();
    if (src.contains(QChar(0)) || src.contains(QLatin1Char('\r')) || src.contains(QLatin1Char('\n')))
        throw std::invalid_argument(quesail::trText(QStringLiteral("源数据库名称无效。")).toStdString());
    const QString qAlias = quoteIdent(alias);
    return QStringList{
        QStringLiteral("ATTACH %1 AS %2;").arg(quoteLit(destinationFile.trimmed()), qAlias),
        QStringLiteral("COPY FROM DATABASE %1 TO %2;").arg(quoteIdent(src), qAlias),
        QStringLiteral("DETACH %1;").arg(qAlias),
    };
}

QString buildDuckDbTableToParquetSql(const QString &schema, const QString &table,
                                     const QString &destinationFile, const QString &compression) {
    ensureCleanPath(destinationFile, quesail::trText(QStringLiteral("目标 Parquet 文件")));
    return QStringLiteral("COPY (SELECT * FROM %1) TO %2 (FORMAT PARQUET, COMPRESSION %3);")
        .arg(qualifiedTable(schema, table),
             quoteLit(destinationFile.trimmed()),
             normalizeCompression(compression));
}

QString buildDuckDbImportFileToTableSql(const QString &schema, const QString &table,
                                        const QString &sourceFile, bool replaceExisting) {
    ensureCleanPath(sourceFile, quesail::trText(QStringLiteral("源文件")));
    const QString qTable = qualifiedTable(schema, table);
    const QString src = sourceFile.trimmed();
    const QString low = src.toLower();
    QString readerExpr;
    if (low.endsWith(QLatin1String(".parquet")) || low.endsWith(QLatin1String(".pq")))
        readerExpr = QStringLiteral("read_parquet(%1)").arg(quoteLit(src));
    else if (low.endsWith(QLatin1String(".json")) || low.endsWith(QLatin1String(".jsonl")) ||
             low.endsWith(QLatin1String(".ndjson")))
        readerExpr = QStringLiteral("read_json_auto(%1)").arg(quoteLit(src));
    else if (low.endsWith(QLatin1String(".csv")) || low.endsWith(QLatin1String(".tsv")))
        readerExpr = QStringLiteral("read_csv_auto(%1)").arg(quoteLit(src));
    else
        throw std::invalid_argument(quesail::trText(QStringLiteral("不支持的数据文件格式（仅支持 Parquet / CSV / TSV / JSON）。")).toStdString());
    if (replaceExisting)
        return QStringLiteral("CREATE OR REPLACE TABLE %1 AS SELECT * FROM %2;").arg(qTable, readerExpr);
    return QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2;").arg(qTable, readerExpr);
}

QString buildDuckDbDropSecretSql(const QString &secretName, bool persistent) {
    const QString name = secretName.trimmed();
    if (!isValidIdentifier(name))
        throw std::invalid_argument(quesail::trText(QStringLiteral("Secret 名称无效。")).toStdString());
    return QStringLiteral("DROP %1SECRET IF EXISTS %2;")
        .arg(persistent ? QStringLiteral("PERSISTENT ") : QString(), quoteIdent(name));
}

DuckDbRuntimeSettings readDuckDbRuntimeSettings(const ConnectionProfile &profile,
                                                const Cancellation &cancel,
                                                QString *errorOut) {
    DuckDbRuntimeSettings out;
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        out.duckdbVersion = db->serverVersion();
        const auto rows = runChecked(
            *db,
            QStringLiteral("SELECT name, value FROM duckdb_settings() "
                           "WHERE name IN ('memory_limit','threads','temp_directory',"
                           "'preserve_insertion_order','access_mode','extension_directory')"),
            cancel);
        for (int i = 0; i < int(rows.rows.size()); ++i) {
            const QString key = rows.rows.at(i).value(0).toString();
            const QString val = rows.rows.at(i).value(1).toString();
            if (key == QLatin1String("memory_limit")) out.memoryLimit = val;
            else if (key == QLatin1String("threads")) out.threads = val.toInt();
            else if (key == QLatin1String("temp_directory")) out.tempDirectory = val;
            else if (key == QLatin1String("preserve_insertion_order"))
                out.preserveInsertionOrder = val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
            else if (key == QLatin1String("access_mode")) out.accessMode = val;
            else if (key == QLatin1String("extension_directory")) out.extensionDirectory = val;
        }
        try {
            const auto sz = db->execute(
                QStringLiteral("SELECT total_blocks * block_size FROM pragma_database_size() LIMIT 1"),
                {4, 4096, 256}, cancel);
            if (sz.error.isEmpty() && !sz.rows.isEmpty())
                out.databaseSizeBytes = qint64(sz.rows.at(0).value(0).toDouble());
        } catch (const std::exception &) {}
        try {
            const auto mem = db->execute(
                QStringLiteral("SELECT COALESCE(SUM(memory_usage_bytes), 0) FROM duckdb_memory()"),
                {4, 4096, 256}, cancel);
            if (mem.error.isEmpty() && !mem.rows.isEmpty())
                out.memoryUsageBytes = qint64(mem.rows.at(0).value(0).toDouble());
        } catch (const std::exception &) {}
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
    }
    return out;
}

DuckDbOpResult applyDuckDbRuntimeSettings(const ConnectionProfile &profile,
                                          const DuckDbRuntimeSettings &settings,
                                          const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QStringList stmts = buildDuckDbRuntimeSettingsSql(settings);
        auto db = connectDatabase(profile);
        for (int i = 0; i < int(stmts.size()); ++i)
            runChecked(*db, stmts.at(i), cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已应用 DuckDB 运行时配置：\n%1")).arg(stmts.join(QLatin1Char('\n')));
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult runDuckDbMaintenance(const ConnectionProfile &profile, DuckDbMaintenanceOp op,
                                    const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        if (profile.readOnly && op != DuckDbMaintenanceOp::InvalidObjectsCheck)
            throw std::runtime_error(quesail::trText(QStringLiteral("只读模式下无法执行 DuckDB 写入维护操作。")).toStdString());
        auto db = connectDatabase(profile);
        switch (op) {
        case DuckDbMaintenanceOp::Checkpoint:
            runChecked(*db, QStringLiteral("CHECKPOINT;"), cancel);
            result.summary = quesail::trText(QStringLiteral("CHECKPOINT 完成。"));
            break;
        case DuckDbMaintenanceOp::ForceCheckpoint:
            runChecked(*db, QStringLiteral("FORCE CHECKPOINT;"), cancel);
            result.summary = quesail::trText(QStringLiteral("FORCE CHECKPOINT 完成。"));
            break;
        case DuckDbMaintenanceOp::Vacuum:
            runChecked(*db, QStringLiteral("VACUUM;"), cancel);
            result.summary = quesail::trText(QStringLiteral("VACUUM 完成。"));
            break;
        case DuckDbMaintenanceOp::Analyze:
            runChecked(*db, QStringLiteral("ANALYZE;"), cancel);
            result.summary = quesail::trText(QStringLiteral("ANALYZE 完成。"));
            break;
        case DuckDbMaintenanceOp::InvalidObjectsCheck: {
            const auto invalid = listDuckDbInvalidViews(*db, QString(), cancel);
            if (invalid.isEmpty()) {
                result.summary = quesail::trText(QStringLiteral("未发现无效视图。"));
            } else {
                QStringList lines;
                lines << quesail::trText(QStringLiteral("发现 %1 个无效视图：")).arg(int(invalid.size()));
                for (int i = 0; i < int(invalid.size()); ++i)
                    lines << QStringLiteral("- %1: %2").arg(invalid.at(i).first, invalid.at(i).second);
                result.summary = lines.join(QLatin1Char('\n'));
            }
            break;
        }
        }
        result.ok = true;
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

QVector<DuckDbExtensionInfo> listDuckDbExtensions(const ConnectionProfile &profile,
                                                  const Cancellation &cancel,
                                                  QString *errorOut) {
    QVector<DuckDbExtensionInfo> out;
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        const auto res = runChecked(
            *db,
            QStringLiteral("SELECT extension_name, loaded, installed, COALESCE(extension_version, ''), "
                           "COALESCE(install_mode, ''), COALESCE(installed_from, ''), COALESCE(description, '') "
                           "FROM duckdb_extensions() ORDER BY loaded DESC, installed DESC, extension_name"),
            cancel);
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const auto &r = res.rows.at(i);
            DuckDbExtensionInfo info;
            info.name = r.value(0).toString();
            info.loaded = r.value(1).toBool();
            info.installed = r.value(2).toBool();
            info.version = r.value(3).toString();
            info.installMode = r.value(4).toString();
            info.installedFrom = r.value(5).toString();
            info.description = r.value(6).toString();
            out.push_back(std::move(info));
        }
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
    }
    return out;
}

DuckDbOpResult manageDuckDbExtension(const ConnectionProfile &profile, const QString &extensionName,
                                     DuckDbExtensionAction action, const QString &repository,
                                     const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        QStringList stmts;
        if (action == DuckDbExtensionAction::UpdateAll) {
            stmts << QStringLiteral("UPDATE EXTENSIONS;");
        } else {
            const QString ext = extensionName.trimmed();
            const QString repo = repository.trimmed();
            const bool doInstall = (action == DuckDbExtensionAction::Install || action == DuckDbExtensionAction::InstallAndLoad);
            const bool doLoad = (action == DuckDbExtensionAction::Load || action == DuckDbExtensionAction::InstallAndLoad);
            if (doInstall && doLoad) {
                stmts = buildDuckDbExtensionSql(ext, false, repo);
            } else {
                const QStringList both = buildDuckDbExtensionSql(ext, false, repo);
                if (doInstall && !both.isEmpty()) stmts << both.at(0);
                if (doLoad && int(both.size()) >= 2) stmts << both.at(1);
            }
        }
        for (int i = 0; i < int(stmts.size()); ++i)
            runChecked(*db, stmts.at(i), cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("扩展操作已完成：\n%1")).arg(stmts.join(QLatin1Char('\n')));
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

QVector<DuckDbSecretInfo> listDuckDbSecrets(const ConnectionProfile &profile,
                                            const Cancellation &cancel,
                                            QString *errorOut) {
    QVector<DuckDbSecretInfo> out;
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        // Never select secret_string / raw credentials.
        const auto res = runChecked(
            *db,
            QStringLiteral("SELECT name, type, provider, persistent, CAST(scope AS VARCHAR) "
                           "FROM duckdb_secrets() ORDER BY name"),
            cancel);
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const auto &r = res.rows.at(i);
            DuckDbSecretInfo info;
            info.name = r.value(0).toString();
            info.type = r.value(1).toString();
            info.provider = r.value(2).toString();
            info.persistent = r.value(3).toBool();
            info.scope = r.value(4).toString();
            out.push_back(std::move(info));
        }
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
    }
    return out;
}

DuckDbOpResult createDuckDbS3Secret(const ConnectionProfile &profile,
                                    const DuckDbS3SecretRequest &request,
                                    const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildS3SecretSqlWithOptionalKeys(request);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已创建 S3 Secret：%1（密钥未写入日志或配置文件）"))
                             .arg(request.spec.secretName.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult dropDuckDbSecret(const ConnectionProfile &profile, const QString &secretName,
                                bool persistent, const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbDropSecretSql(secretName, persistent);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已删除 Secret：%1")).arg(secretName.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult exportDuckDbDatabase(const ConnectionProfile &profile, const QString &targetDir,
                                    DuckDbExportFormat format, const QString &compression,
                                    const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbExportDatabaseSql(targetDir, format, compression);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已通过 EXPORT DATABASE 导出到：%1")).arg(targetDir.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult importDuckDbDatabase(const ConnectionProfile &profile, const QString &sourceDir,
                                    const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        if (profile.readOnly)
            throw std::runtime_error(quesail::trText(QStringLiteral("只读模式下无法执行 IMPORT DATABASE。")).toStdString());
        if (!QDir(sourceDir.trimmed()).exists())
            throw std::invalid_argument(quesail::trText(QStringLiteral("导入目录不存在。")).toStdString());
        const QString sql = buildDuckDbImportDatabaseSql(sourceDir);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已从目录导入数据库：%1")).arg(sourceDir.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult compactDuckDbDatabaseTo(const ConnectionProfile &profile, const QString &destinationFile,
                                       const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        if (QFileInfo::exists(destinationFile.trimmed()))
            throw std::invalid_argument(quesail::trText(QStringLiteral("目标文件已存在，请选择一个新文件名。")).toStdString());
        auto db = connectDatabase(profile);
        QString srcCatalog = QStringLiteral("main");
        const auto cur = runChecked(*db, QStringLiteral("SELECT current_database()"), cancel, {4, 4096, 256});
        if (!cur.rows.isEmpty() && !cur.rows.at(0).value(0).toString().trimmed().isEmpty())
            srcCatalog = cur.rows.at(0).value(0).toString().trimmed();
        const QStringList stmts = buildDuckDbCompactDatabaseSql(destinationFile, QStringLiteral("quesail_compact_dst"), srcCatalog);
        for (int i = 0; i < int(stmts.size()); ++i)
            runChecked(*db, stmts.at(i), cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已通过 COPY FROM DATABASE 生成紧凑副本：%1")).arg(destinationFile.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

QString listDuckDbMemoryAndStorage(const ConnectionProfile &profile, const Cancellation &cancel,
                                   QString *errorOut) {
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        QStringList sections;
        const auto sz = db->execute(QStringLiteral("PRAGMA database_size"), {16, 65536, 4096}, cancel);
        if (sz.error.isEmpty())
            sections << quesail::trText(QStringLiteral("[数据库体积]\n%1")).arg(formatRowsTable(sz));

        const auto mem = db->execute(
            QStringLiteral("SELECT tag, memory_usage_bytes, temporary_storage_bytes "
                           "FROM duckdb_memory() ORDER BY memory_usage_bytes DESC"),
            {64, 65536, 4096}, cancel);
        if (mem.error.isEmpty()) {
            qint64 totalMem = 0;
            for (int i = 0; i < int(mem.rows.size()); ++i)
                totalMem += qint64(mem.rows.at(i).value(1).toDouble());
            sections << quesail::trText(QStringLiteral("[内存占用 · 合计 %1]\n%2"))
                            .arg(formatBytes(totalMem), formatRowsTable(mem));
        }

        const auto tables = db->execute(
            QStringLiteral("SELECT schema_name, table_name, estimated_size, column_count, index_count, has_primary_key "
                           "FROM duckdb_tables() WHERE NOT internal ORDER BY estimated_size DESC LIMIT 100"),
            {100, 1024 * 1024, 4096}, cancel);
        if (tables.error.isEmpty())
            sections << quesail::trText(QStringLiteral("[用户表统计]\n%1")).arg(formatRowsTable(tables));

        const auto tmp = db->execute(
            QStringLiteral("SELECT path, size, block_size, block_count, used_blocks FROM duckdb_temporary_files()"),
            {32, 65536, 4096}, cancel);
        if (tmp.error.isEmpty())
            sections << quesail::trText(QStringLiteral("[临时溢出文件]\n%1")).arg(formatRowsTable(tmp));

        return sections.join(QStringLiteral("\n\n"));
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QString listDuckDbAttachedDatabases(const ConnectionProfile &profile, const Cancellation &cancel,
                                    QString *errorOut) {
    try {
        ensureDuckDbProfile(profile);
        auto db = connectDatabase(profile);
        const auto res = runChecked(
            *db,
            QStringLiteral("SELECT database_name, type, COALESCE(path, ''), readonly, internal "
                           "FROM duckdb_databases() ORDER BY internal, database_name"),
            cancel);
        return formatRowsTable(res);
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

DuckDbOpResult exportDuckDbTableToParquet(const ConnectionProfile &profile, const QString &schema,
                                          const QString &table, const QString &destinationFile,
                                          const QString &compression, const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbTableToParquetSql(schema, table, destinationFile, compression);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已导出 Parquet 文件：%1")).arg(destinationFile.trimmed());
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult importFileIntoDuckDbTable(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, const QString &sourceFile,
                                         bool replaceExisting, const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        if (profile.readOnly)
            throw std::runtime_error(quesail::trText(QStringLiteral("只读模式下无法导入数据。")).toStdString());
        if (!QFileInfo(sourceFile.trimmed()).isFile())
            throw std::invalid_argument(quesail::trText(QStringLiteral("源文件不存在。")).toStdString());
        const QString sql = buildDuckDbImportFileToTableSql(schema, table, sourceFile, replaceExisting);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已将文件导入到表 %1")).arg(qualifiedTable(schema, table));
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

QString explainDuckDbAnalyze(const ConnectionProfile &profile, const QString &sql,
                             bool jsonFormat, const Cancellation &cancel,
                             QString *errorOut) {
    try {
        ensureDuckDbProfile(profile);
        const QString trimmed = sql.trimmed();
        if (trimmed.isEmpty())
            throw std::invalid_argument(quesail::trText(QStringLiteral("请输入需要执行分析的 SQL。")).toStdString());
        const QString stmt = (jsonFormat ? QStringLiteral("EXPLAIN (ANALYZE, FORMAT JSON) ")
                                         : QStringLiteral("EXPLAIN ANALYZE ")) + trimmed;
        auto db = connectDatabase(profile);
        const auto res = runChecked(*db, stmt, cancel, {200, 8 * 1024 * 1024, 1024 * 1024});
        if (res.rows.isEmpty())
            return quesail::trText(QStringLiteral("（无执行计划输出）"));
        QStringList out;
        for (int r = 0; r < int(res.rows.size()); ++r) {
            const auto &row = res.rows.at(r);
            if (int(row.size()) >= 2)
                out << (QStringLiteral("[%1]\n%2").arg(row.at(0).toString(), row.at(1).toString()));
            else if (!row.isEmpty())
                out << row.at(0).toString();
        }
        return out.join(QStringLiteral("\n\n"));
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

} // namespace quesail
