// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_config.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto kDumpTemplatesKey = "dump-config-templates";
constexpr int kMaxTargetWarnThreshold = 50;

QString cleanWhere(QString clause) {
    clause = clause.trimmed();
    static const QRegularExpression kLeadingWhere(QStringLiteral("^WHERE\\s+"),
                                                  QRegularExpression::CaseInsensitiveOption);
    clause.remove(kLeadingWhere);
    return clause.trimmed();
}

QString sanitizeCliToken(QString value) {
    value.replace(QLatin1Char('\r'), QLatin1Char(' '));
    value.replace(QLatin1Char('\n'), QLatin1Char(' '));
    value.remove(QChar::Null);
    return value.trimmed();
}

QString shellQuote(const QString& raw) {
    if (raw.isEmpty())
        return QStringLiteral("\"\"");
    static const QRegularExpression kSafe(QStringLiteral("^[A-Za-z0-9_./:@%+=,-]+$"));
    if (kSafe.match(raw).hasMatch())
        return raw;
    QString escaped = raw;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QStringList uniqueSchemas(const DumpConfig& config) {
    QStringList out;
    QSet<QString> seen;
    for (const auto& t : config.targets) {
        const QString sc = t.schema.trimmed();
        if (!sc.isEmpty() && !seen.contains(sc)) {
            seen.insert(sc);
            out << sc;
        }
    }
    return out;
}

QStringList uniqueDatabases(const DumpConfig& config, const ConnectionProfile& profile) {
    QStringList out;
    QSet<QString> seen;
    for (const auto& t : config.targets) {
        const QString db = t.database.trimmed();
        if (!db.isEmpty() && !seen.contains(db)) {
            seen.insert(db);
            out << db;
        }
    }
    if (out.isEmpty() && !profile.database.trimmed().isEmpty())
        out << profile.database.trimmed();
    return out;
}

QStringList uniqueTables(const DumpConfig& config) {
    QStringList out;
    QSet<QString> seen;
    for (const auto& t : config.targets) {
        if (t.table.trimmed().isEmpty())
            continue;
        const QString full = t.schema.isEmpty() ? t.table : (t.schema + QLatin1Char('.') + t.table);
        if (!seen.contains(full)) {
            seen.insert(full);
            out << full;
        }
    }
    return out;
}

QString sqlLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString inListSql(const QStringList& values) {
    QStringList quoted;
    quoted.reserve(values.size());
    for (const auto& v : values)
        quoted << sqlLit(v);
    return quoted.join(QStringLiteral(", "));
}

QueryResult runBestEffort(Database& db, const QString& sql, const Cancellation& cancel, int maxRows = 5000) {
    if (cancel && cancel->load())
        return {};
    try {
        auto res = db.execute(sql, {maxRows, 8 * 1024 * 1024, 1024 * 1024}, cancel);
        if (res.cancelled || !res.error.isEmpty())
            return {};
        return res;
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace

QString DumpTargetItem::targetKey() const {
    if (!table.isEmpty())
        return database + QLatin1Char('/') + schema + QLatin1Char('.') + table;
    if (!schema.isEmpty())
        return database + QLatin1Char('/') + schema;
    return database;
}

QString DumpTargetItem::label() const {
    if (!displayName.trimmed().isEmpty())
        return displayName.trimmed();
    if (!table.isEmpty())
        return schema.isEmpty() ? table : (schema + QLatin1Char('.') + table);
    if (!schema.isEmpty())
        return database.isEmpty() ? schema : (database + QLatin1Char('.') + schema);
    return database;
}

QString DumpTargetItem::summaryStatusLabel(bool structureEnabled) const {
    if (!structureEnabled && !includeData)
        return quesail::trText(QStringLiteral("未包含内容"));
    if (!includeData)
        return quesail::trText(QStringLiteral("仅结构"));
    if (!structureEnabled)
        return quesail::trText(QStringLiteral("仅数据"));
    return quesail::trText(QStringLiteral("待导出"));
}

QString DumpCrossDependency::summary() const {
    const QString src = sourceSchema.isEmpty() ? sourceObject : (sourceSchema + QLatin1Char('.') + sourceObject);
    const QString dst = targetSchema.isEmpty() ? targetObject : (targetSchema + QLatin1Char('.') + targetObject);
    if (dependencyKind == QLatin1String("FOREIGN_KEY")) {
        return quesail::trText(QStringLiteral("%1 的外键指向 %2")).arg(src, dst);
    }
    if (dependencyKind == QLatin1String("SYNONYM")) {
        return quesail::trText(QStringLiteral("%1 同义词指向 %2")).arg(src, dst);
    }
    return quesail::trText(QStringLiteral("%1 引用了 %2")).arg(src, dst);
}

bool supportsConfigurableDump(DatabaseKind kind) {
    return kind == DatabaseKind::Dameng || kind == DatabaseKind::Oracle ||
           isMySqlFamily(kind) || kind == DatabaseKind::SQLite ||
           kind == DatabaseKind::SQLServer || kind == DatabaseKind::CockroachDb ||
           kind == DatabaseKind::TimescaleDb || kind == DatabaseKind::PostgreSQL ||
           kind == DatabaseKind::CustomPostgres || usesPostgresDatabaseCatalogJdbc(kind) ||
           usesTypedPgwireValues(kind) || kind == DatabaseKind::DuckDb ||
           kind == DatabaseKind::Firebird || kind == DatabaseKind::Db2 ||
           kind == DatabaseKind::Dolt || kind == DatabaseKind::ClickHouse ||
           isCqlFamily(kind) || kind == DatabaseKind::IoTDb;
}

DumpCapabilities dumpCapabilitiesFor(DatabaseKind kind) {
    DumpCapabilities cap;
    const QString commonNote = quesail::trText(
        QStringLiteral("跨库恢复需注意字符集、大小写敏感设置与版本兼容性，低版本导入工具通常无法读取高版本转储文件。"));
    switch (kind) {
    case DatabaseKind::Dameng:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = true;
        cap.supportsTableParallel = true;
        cap.supportsNativeQueryFilter = true;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip"), QStringLiteral("default")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = true;
        cap.nativeCliTool = QStringLiteral("dexp");
        cap.compatibilityNote = quesail::trText(
            QStringLiteral("达梦要求源端与目标端初始化参数一致（如字符集、大小写敏感、VARCHAR 长度单位等）。"));
        return cap;
    case DatabaseKind::Oracle:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = true;
        cap.supportsTableParallel = false;
        cap.supportsNativeQueryFilter = true;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("BASIC"), QStringLiteral("LOW"), QStringLiteral("MEDIUM"),
                                     QStringLiteral("HIGH"), QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = true;
        cap.nativeCliTool = QStringLiteral("expdp");
        cap.compatibilityNote = commonNote;
        return cap;
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::IvorySql:
    case DatabaseKind::HighGo:
    case DatabaseKind::Doltgres:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = true;
        cap.supportsNativeQueryFilter = false;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip"), QStringLiteral("lz4"), QStringLiteral("zstd")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = false;
        cap.nativeCliTool = QStringLiteral("pg_dump");
        cap.compatibilityNote = quesail::trText(
            QStringLiteral("PostgreSQL 并行导出 (-j) 仅适用于目录格式；PG16+ 支持 lz4/zstd 压缩。无原生行级过滤与加密参数。")) +
            QLatin1Char(' ') + commonNote;
        return cap;
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::OceanBase:
    case DatabaseKind::TiDB:
    case DatabaseKind::TdSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::Dolt:
        cap.supportsSchemaLevel = false;
        cap.supportsParallel = true;
        cap.supportsTableParallel = true;
        cap.supportsNativeQueryFilter = true;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = false;
        cap.nativeCliTool = (kind == DatabaseKind::MariaDB) ? QStringLiteral("mariadb-dump") : QStringLiteral("mysqldump");
        cap.compatibilityNote = quesail::trText(
            QStringLiteral("MySQL 系列数据库默认使用 Quesail 原生并行 SQL 转储引擎（支持多表并行、WHERE 过滤与 SSH 隧道）；压缩、按对象拆分和按大小切分将由 Quesail 后处理完成。")) +
            QLatin1Char(' ') + commonNote;
        return cap;
    case DatabaseKind::SQLServer:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = true;
        cap.supportsNativeQueryFilter = false;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = false;
        cap.nativeCliTool = QStringLiteral("sqlpackage / Quesail");
        cap.compatibilityNote = commonNote;
        return cap;
    case DatabaseKind::SQLite:
        cap.supportsSchemaLevel = false;
        cap.supportsParallel = false;
        cap.supportsNativeQueryFilter = false;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = false;
        cap.nativeCliTool = QStringLiteral("sqlite3");
        cap.compatibilityNote = commonNote;
        return cap;
    case DatabaseKind::Cassandra:
    case DatabaseKind::ScyllaDb:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = true;
        cap.supportsTableParallel = false;
        cap.supportsNativeQueryFilter = true;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.supportsNativeEncryption = false;
        cap.nativeCliTool = QStringLiteral("Quesail CQL");
        cap.compatibilityNote = quesail::trText(
            QStringLiteral("Cassandra / ScyllaDB 使用 CQL 结构导出与 INSERT JSON 数据导出；计数器表不支持 INSERT，将自动跳过数据并写入注释；WHERE 条件导出会自动附加 ALLOW FILTERING。")) +
            QLatin1Char(' ') + commonNote;
        return cap;
    default:
        cap.supportsSchemaLevel = true;
        cap.supportsParallel = false;
        cap.supportsNativeCompression = true;
        cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};
        cap.supportsNativeFileSplit = true;
        cap.nativeCliTool = QStringLiteral("Quesail");
        cap.compatibilityNote = commonNote;
        return cap;
    }
}

QString dumpLevelDisplayName(DumpLevel level) {
    switch (level) {
    case DumpLevel::FullDatabase: return quesail::trText(QStringLiteral("整库"));
    case DumpLevel::MultiSchema: return quesail::trText(QStringLiteral("多模式"));
    case DumpLevel::Tables: return quesail::trText(QStringLiteral("指定表"));
    }
    return {};
}

QString dumpPresetDisplayName(DumpPreset preset) {
    switch (preset) {
    case DumpPreset::FullMigration: return quesail::trText(QStringLiteral("整库迁移"));
    case DumpPreset::SchemaBackup: return quesail::trText(QStringLiteral("模式级备份"));
    case DumpPreset::StructureOnlySync: return quesail::trText(QStringLiteral("仅结构同步"));
    case DumpPreset::FilteredExtract: return quesail::trText(QStringLiteral("条件数据抽取"));
    case DumpPreset::LargeTableBoost: return quesail::trText(QStringLiteral("大表加速"));
    }
    return {};
}

void syncBatchDefaultsToTargets(DumpConfig& config) {
    for (auto& target : config.targets) {
        target.includeData = config.content.includeData;
        target.includeIndexes = config.content.includeIndexes;
        target.includeConstraints = config.content.includeConstraints;
        target.includeTriggers = config.content.includeTriggers;
        target.compress = config.compress;
    }
}

void applyDumpPreset(DumpConfig& config, DumpPreset preset, DatabaseKind kind) {
    const auto cap = dumpCapabilitiesFor(kind);
    switch (preset) {
    case DumpPreset::FullMigration:
        config.level = DumpLevel::FullDatabase;
        config.outputMode = DumpOutputMode::PerTargetFile;
        config.content.includeStructure = true;
        config.content.includeData = true;
        config.content.includeIndexes = true;
        config.content.includeConstraints = true;
        config.content.includeTriggers = true;
        config.content.includeViews = true;
        config.content.includeRoutines = true;
        config.content.includeGrants = true;
        config.content.cycleFreeOrder = true;
        config.parallelism = cap.supportsParallel ? 4 : 1;
        config.compress = true;
        config.compressionAlgorithm = cap.compressionAlgorithms.contains(QStringLiteral("zstd"))
            ? QStringLiteral("zstd")
            : QStringLiteral("gzip");
        break;
    case DumpPreset::SchemaBackup:
        config.level = cap.supportsSchemaLevel ? DumpLevel::MultiSchema : DumpLevel::FullDatabase;
        config.outputMode = DumpOutputMode::PerTargetFile;
        config.content.includeStructure = true;
        config.content.includeData = true;
        config.content.includeIndexes = true;
        config.content.includeConstraints = true;
        config.content.includeTriggers = true;
        config.content.includeViews = true;
        config.content.includeRoutines = true;
        config.content.includeGrants = false;
        config.content.cycleFreeOrder = true;
        config.compress = false;
        break;
    case DumpPreset::StructureOnlySync:
        config.content.includeStructure = true;
        config.content.includeData = false;
        config.content.includeIndexes = true;
        config.content.includeConstraints = true;
        config.content.includeTriggers = true;
        config.content.includeViews = true;
        config.content.includeRoutines = true;
        config.content.cycleFreeOrder = true;
        config.compress = false;
        break;
    case DumpPreset::FilteredExtract:
        config.level = DumpLevel::Tables;
        config.content.includeStructure = true;
        config.content.includeData = true;
        config.content.includeIndexes = false;
        config.content.includeConstraints = false;
        config.content.includeTriggers = false;
        config.content.includeViews = false;
        config.content.includeRoutines = false;
        config.content.includeGrants = false;
        break;
    case DumpPreset::LargeTableBoost:
        config.parallelism = 4;
        config.tableParallelism = 4;
        config.tablePool = 6;
        config.compress = true;
        config.compressionLevel = 3;
        if (config.splitFileSizeMb <= 0)
            config.splitFileSizeMb = 512;
        config.content.cycleFreeOrder = true;
        break;
    }
    syncBatchDefaultsToTargets(config);
}

QVector<DumpPreset> toggleDumpPresetSelection(const QVector<DumpPreset>& current, DumpPreset clicked) {
    QVector<DumpPreset> next = current;
    if (next.contains(clicked)) {
        next.removeAll(clicked);
    } else {
        auto removeIf = [&](DumpPreset p) { next.removeAll(p); };
        switch (clicked) {
        case DumpPreset::FullMigration:
            removeIf(DumpPreset::SchemaBackup);
            removeIf(DumpPreset::FilteredExtract);
            break;
        case DumpPreset::SchemaBackup:
            removeIf(DumpPreset::FullMigration);
            removeIf(DumpPreset::FilteredExtract);
            break;
        case DumpPreset::FilteredExtract:
            removeIf(DumpPreset::FullMigration);
            removeIf(DumpPreset::SchemaBackup);
            removeIf(DumpPreset::StructureOnlySync);
            break;
        case DumpPreset::StructureOnlySync:
            removeIf(DumpPreset::FilteredExtract);
            removeIf(DumpPreset::LargeTableBoost);
            break;
        case DumpPreset::LargeTableBoost:
            removeIf(DumpPreset::StructureOnlySync);
            break;
        }
        next.append(clicked);
    }
    static const QVector<DumpPreset> kCanonicalOrder = {
        DumpPreset::FullMigration,
        DumpPreset::SchemaBackup,
        DumpPreset::FilteredExtract,
        DumpPreset::StructureOnlySync,
        DumpPreset::LargeTableBoost,
    };
    QVector<DumpPreset> ordered;
    for (auto p : kCanonicalOrder) {
        if (next.contains(p))
            ordered.append(p);
    }
    return ordered;
}

void applyDumpPresets(DumpConfig& config, const QVector<DumpPreset>& presets, DatabaseKind kind) {
    static const QVector<DumpPreset> kCanonicalOrder = {
        DumpPreset::FullMigration,
        DumpPreset::SchemaBackup,
        DumpPreset::FilteredExtract,
        DumpPreset::StructureOnlySync,
        DumpPreset::LargeTableBoost,
    };
    for (auto p : kCanonicalOrder) {
        if (presets.contains(p))
            applyDumpPreset(config, p, kind);
    }
    syncBatchDefaultsToTargets(config);
}

DumpValidationResult validateDumpConfig(const DumpConfig& config, DatabaseKind kind) {
    DumpValidationResult result;
    if (config.targets.isEmpty())
        result.errors << quesail::trText(QStringLiteral("请至少选择一个导出目标。"));
    if (config.outputPath.trimmed().isEmpty())
        result.errors << quesail::trText(QStringLiteral("请选择输出文件或目录路径。"));
    if (!config.content.includeStructure && !config.content.includeData)
        result.errors << quesail::trText(QStringLiteral("表结构和数据行至少需要保留一项。"));
    if (config.parallelism < 1 || config.parallelism > 64)
        result.errors << quesail::trText(QStringLiteral("并行度必须在 1 到 64 之间。"));
    if (config.tableParallelism < 1 || config.tableParallelism > 32)
        result.errors << quesail::trText(QStringLiteral("单表并行度必须在 1 到 32 之间。"));
    if (config.tablePool < 1 || config.tablePool > 64)
        result.errors << quesail::trText(QStringLiteral("表缓冲池大小必须在 1 到 64 之间。"));
    if (config.compressionLevel < 0 || config.compressionLevel > 9)
        result.errors << quesail::trText(QStringLiteral("压缩级别必须在 0 到 9 之间。"));
    if (config.splitFileSizeMb < 0)
        result.errors << quesail::trText(QStringLiteral("文件分割大小不能为负数。"));
    if (config.encrypt && config.encryptPassword.isEmpty())
        result.errors << quesail::trText(QStringLiteral("启用加密时必须填写加密密码（仅用于本次转储，不会保存）。"));

    if (config.targets.size() > kMaxTargetWarnThreshold) {
        result.warnings << quesail::trText(
            QStringLiteral("当前已选择 %1 个目标，超过 %2 个可能影响导出性能，建议提高并行度或分批导出。"))
                               .arg(config.targets.size())
                               .arg(kMaxTargetWarnThreshold);
    }
    if (kind == DatabaseKind::Dameng && config.tableParallelism > 1 && config.tablePool <= config.tableParallelism) {
        result.warnings << quesail::trText(
            QStringLiteral("达梦建议将 TABLE_POOL 设置为略大于 TABLE_PARALLEL（例如 TABLE_PARALLEL=4、TABLE_POOL=6）。"));
    }
    result.valid = result.errors.isEmpty();
    return result;
}

bool matchDumpWildcard(const QString& pattern, const QString& text) {
    const QString trimmed = pattern.trimmed();
    if (trimmed.isEmpty())
        return false;
    QString regex = QStringLiteral("^");
    for (const QChar ch : trimmed) {
        if (ch == QLatin1Char('*'))
            regex += QStringLiteral(".*");
        else if (ch == QLatin1Char('?'))
            regex += QLatin1Char('.');
        else
            regex += QRegularExpression::escape(QString(ch));
    }
    regex += QLatin1Char('$');
    return QRegularExpression(regex, QRegularExpression::CaseInsensitiveOption).match(text).hasMatch();
}

QStringList parseDumpPatternList(const QString& raw) {
    static const QRegularExpression kSep(QStringLiteral("[,;\\r\\n]+"));
    QStringList out;
    for (const QString& part : raw.split(kSep, Qt::SkipEmptyParts)) {
        const QString clean = part.trimmed();
        if (!clean.isEmpty() && !out.contains(clean))
            out << clean;
    }
    return out;
}

QJsonObject dumpConfigToJson(const DumpConfig& config) {
    QJsonObject content;
    content.insert(QStringLiteral("includeStructure"), config.content.includeStructure);
    content.insert(QStringLiteral("includeData"), config.content.includeData);
    content.insert(QStringLiteral("includeIndexes"), config.content.includeIndexes);
    content.insert(QStringLiteral("includeConstraints"), config.content.includeConstraints);
    content.insert(QStringLiteral("includeTriggers"), config.content.includeTriggers);
    content.insert(QStringLiteral("includeViews"), config.content.includeViews);
    content.insert(QStringLiteral("includeRoutines"), config.content.includeRoutines);
    content.insert(QStringLiteral("includeGrants"), config.content.includeGrants);
    content.insert(QStringLiteral("includePartitions"), config.content.includePartitions);
    content.insert(QStringLiteral("cycleFreeOrder"), config.content.cycleFreeOrder);
    content.insert(QStringLiteral("addDropStatements"), config.content.addDropStatements);
    content.insert(QStringLiteral("omitSchemaQualifier"), config.content.omitSchemaQualifier);

    QJsonObject whereMap;
    for (auto it = config.tableWhereClauses.cbegin(); it != config.tableWhereClauses.cend(); ++it)
        whereMap.insert(it.key(), it.value());

    QJsonObject obj;
    obj.insert(QStringLiteral("level"), int(config.level));
    obj.insert(QStringLiteral("outputMode"), int(config.outputMode));
    obj.insert(QStringLiteral("outputPath"), config.outputPath);
    obj.insert(QStringLiteral("overwriteExisting"), config.overwriteExisting);
    obj.insert(QStringLiteral("content"), content);
    obj.insert(QStringLiteral("tableFilterPattern"), config.tableFilterPattern);
    obj.insert(QStringLiteral("excludeObjectTypes"), QJsonArray::fromStringList(config.excludeObjectTypes));
    obj.insert(QStringLiteral("excludeTablePatterns"), QJsonArray::fromStringList(config.excludeTablePatterns));
    obj.insert(QStringLiteral("globalWhereClause"), config.globalWhereClause);
    obj.insert(QStringLiteral("tableWhereClauses"), whereMap);
    obj.insert(QStringLiteral("parallelism"), config.parallelism);
    obj.insert(QStringLiteral("tableParallelism"), config.tableParallelism);
    obj.insert(QStringLiteral("tablePool"), config.tablePool);
    obj.insert(QStringLiteral("compress"), config.compress);
    obj.insert(QStringLiteral("compressionAlgorithm"), config.compressionAlgorithm);
    obj.insert(QStringLiteral("compressionLevel"), config.compressionLevel);
    obj.insert(QStringLiteral("splitFileSizeMb"), double(config.splitFileSizeMb));
    obj.insert(QStringLiteral("encrypt"), config.encrypt);
    obj.insert(QStringLiteral("encryptAlgorithm"), config.encryptAlgorithm);
    // Explicitly NEVER persist encryptPassword.
    return obj;
}

DumpConfig dumpConfigFromJson(const QJsonObject& json) {
    DumpConfig cfg;
    const int lvl = json.value(QStringLiteral("level")).toInt(int(DumpLevel::MultiSchema));
    if (lvl >= int(DumpLevel::FullDatabase) && lvl <= int(DumpLevel::Tables))
        cfg.level = DumpLevel(lvl);
    const int mode = json.value(QStringLiteral("outputMode")).toInt(int(DumpOutputMode::PerTargetFile));
    if (mode >= int(DumpOutputMode::SingleFile) && mode <= int(DumpOutputMode::SplitByObject))
        cfg.outputMode = DumpOutputMode(mode);
    cfg.outputPath = json.value(QStringLiteral("outputPath")).toString();
    cfg.overwriteExisting = json.value(QStringLiteral("overwriteExisting")).toBool(false);

    const QJsonObject c = json.value(QStringLiteral("content")).toObject();
    if (!c.isEmpty()) {
        cfg.content.includeStructure = c.value(QStringLiteral("includeStructure")).toBool(true);
        cfg.content.includeData = c.value(QStringLiteral("includeData")).toBool(true);
        cfg.content.includeIndexes = c.value(QStringLiteral("includeIndexes")).toBool(true);
        cfg.content.includeConstraints = c.value(QStringLiteral("includeConstraints")).toBool(true);
        cfg.content.includeTriggers = c.value(QStringLiteral("includeTriggers")).toBool(true);
        cfg.content.includeViews = c.value(QStringLiteral("includeViews")).toBool(true);
        cfg.content.includeRoutines = c.value(QStringLiteral("includeRoutines")).toBool(true);
        cfg.content.includeGrants = c.value(QStringLiteral("includeGrants")).toBool(false);
        cfg.content.includePartitions = c.value(QStringLiteral("includePartitions")).toBool(true);
        cfg.content.cycleFreeOrder = c.value(QStringLiteral("cycleFreeOrder")).toBool(true);
        cfg.content.addDropStatements = c.value(QStringLiteral("addDropStatements")).toBool(false);
        cfg.content.omitSchemaQualifier = c.value(QStringLiteral("omitSchemaQualifier")).toBool(true);
    }

    cfg.tableFilterPattern = json.value(QStringLiteral("tableFilterPattern")).toString();
    for (const auto& v : json.value(QStringLiteral("excludeObjectTypes")).toArray())
        if (!v.toString().isEmpty()) cfg.excludeObjectTypes << v.toString();
    for (const auto& v : json.value(QStringLiteral("excludeTablePatterns")).toArray())
        if (!v.toString().isEmpty()) cfg.excludeTablePatterns << v.toString();
    cfg.globalWhereClause = json.value(QStringLiteral("globalWhereClause")).toString();
    const QJsonObject whereMap = json.value(QStringLiteral("tableWhereClauses")).toObject();
    for (auto it = whereMap.constBegin(); it != whereMap.constEnd(); ++it)
        cfg.tableWhereClauses.insert(it.key(), it.value().toString());

    cfg.parallelism = std::clamp(json.value(QStringLiteral("parallelism")).toInt(4), 1, 64);
    cfg.tableParallelism = std::clamp(json.value(QStringLiteral("tableParallelism")).toInt(2), 1, 32);
    cfg.tablePool = std::clamp(json.value(QStringLiteral("tablePool")).toInt(4), 1, 64);
    cfg.compress = json.value(QStringLiteral("compress")).toBool(false);
    cfg.compressionAlgorithm = json.value(QStringLiteral("compressionAlgorithm")).toString(QStringLiteral("gzip"));
    cfg.compressionLevel = std::clamp(json.value(QStringLiteral("compressionLevel")).toInt(6), 0, 9);
    cfg.splitFileSizeMb = qMax<qint64>(0, qint64(json.value(QStringLiteral("splitFileSizeMb")).toDouble(0)));
    cfg.encrypt = json.value(QStringLiteral("encrypt")).toBool(false);
    cfg.encryptAlgorithm = json.value(QStringLiteral("encryptAlgorithm")).toString(QStringLiteral("AES256"));
    cfg.encryptPassword.clear();
    return cfg;
}

QJsonObject dumpTaskSnapshotToJson(const DumpTaskSnapshot& snapshot) {
    QJsonObject obj;
    obj.insert(QStringLiteral("profileId"), snapshot.profileId);
    obj.insert(QStringLiteral("hasStartedRun"), snapshot.hasStartedRun);
    obj.insert(QStringLiteral("config"), dumpConfigToJson(snapshot.config));

    QJsonArray targets;
    for (const auto& t : snapshot.config.targets) {
        QJsonObject o;
        o.insert(QStringLiteral("database"), t.database);
        o.insert(QStringLiteral("schema"), t.schema);
        o.insert(QStringLiteral("table"), t.table);
        o.insert(QStringLiteral("displayName"), t.displayName);
        o.insert(QStringLiteral("isSchema"), t.isSchema);
        o.insert(QStringLiteral("includeData"), t.includeData);
        o.insert(QStringLiteral("includeIndexes"), t.includeIndexes);
        o.insert(QStringLiteral("includeConstraints"), t.includeConstraints);
        o.insert(QStringLiteral("includeTriggers"), t.includeTriggers);
        o.insert(QStringLiteral("compress"), t.compress);
        targets.append(o);
    }
    obj.insert(QStringLiteral("targets"), targets);

    QJsonArray results;
    for (const auto& r : snapshot.targetResults) {
        QJsonObject o;
        o.insert(QStringLiteral("targetIndex"), r.targetIndex);
        o.insert(QStringLiteral("targetLabel"), r.targetLabel);
        o.insert(QStringLiteral("state"), int(r.state));
        o.insert(QStringLiteral("phase"), r.phase);
        o.insert(QStringLiteral("percent"), r.percent);
        o.insert(QStringLiteral("bytesWritten"), double(r.bytesWritten));
        o.insert(QStringLiteral("elapsedMs"), double(r.elapsedMs));
        o.insert(QStringLiteral("outputFiles"), QJsonArray::fromStringList(r.outputFiles));
        o.insert(QStringLiteral("error"), r.error);
        results.append(o);
    }
    obj.insert(QStringLiteral("targetResults"), results);
    return obj;
}

std::optional<DumpTaskSnapshot> dumpTaskSnapshotFromJson(const QJsonObject& json) {
    if (json.isEmpty())
        return std::nullopt;
    const bool hasConfig = json.value(QStringLiteral("config")).isObject();
    const bool hasTargets = json.value(QStringLiteral("targets")).isArray();
    if (!hasConfig && !hasTargets)
        return std::nullopt;

    DumpTaskSnapshot snap;
    snap.profileId = json.value(QStringLiteral("profileId")).toString();
    snap.hasStartedRun = json.value(QStringLiteral("hasStartedRun")).toBool(false);
    if (hasConfig)
        snap.config = dumpConfigFromJson(json.value(QStringLiteral("config")).toObject());
    snap.config.encryptPassword.clear();

    if (hasTargets) {
        for (const auto& v : json.value(QStringLiteral("targets")).toArray()) {
            const QJsonObject o = v.toObject();
            DumpTargetItem t;
            t.database = o.value(QStringLiteral("database")).toString();
            t.schema = o.value(QStringLiteral("schema")).toString();
            t.table = o.value(QStringLiteral("table")).toString();
            t.displayName = o.value(QStringLiteral("displayName")).toString();
            t.isSchema = o.value(QStringLiteral("isSchema")).toBool(false);
            t.includeData = o.value(QStringLiteral("includeData")).toBool(true);
            t.includeIndexes = o.value(QStringLiteral("includeIndexes")).toBool(true);
            t.includeConstraints = o.value(QStringLiteral("includeConstraints")).toBool(true);
            t.includeTriggers = o.value(QStringLiteral("includeTriggers")).toBool(true);
            t.compress = o.value(QStringLiteral("compress")).toBool(false);
            snap.config.targets.append(t);
        }
    }

    if (json.value(QStringLiteral("targetResults")).isArray()) {
        for (const auto& v : json.value(QStringLiteral("targetResults")).toArray()) {
            const QJsonObject o = v.toObject();
            DumpTargetProgress r;
            r.targetIndex = o.value(QStringLiteral("targetIndex")).toInt(0);
            r.targetLabel = o.value(QStringLiteral("targetLabel")).toString();
            const int rawState = o.value(QStringLiteral("state")).toInt(int(DumpTargetRunState::Pending));
            if (rawState >= int(DumpTargetRunState::Pending) && rawState <= int(DumpTargetRunState::Cancelled))
                r.state = DumpTargetRunState(rawState);
            r.phase = o.value(QStringLiteral("phase")).toString();
            r.percent = std::clamp(o.value(QStringLiteral("percent")).toInt(0), 0, 100);
            r.bytesWritten = qMax<qint64>(0, qint64(o.value(QStringLiteral("bytesWritten")).toDouble(0)));
            r.elapsedMs = qMax<qint64>(0, qint64(o.value(QStringLiteral("elapsedMs")).toDouble(0)));
            for (const auto& f : o.value(QStringLiteral("outputFiles")).toArray()) {
                const QString s = f.toString();
                if (!s.isEmpty()) r.outputFiles << s;
            }
            r.error = o.value(QStringLiteral("error")).toString();
            snap.targetResults.append(r);
        }
    }
    return snap;
}

QVector<DumpNamedTemplate> loadDumpTemplates(const QString& storePath) {
    QVector<DumpNamedTemplate> out;
    if (storePath.isEmpty())
        return out;
    try {
        LocalStore store(storePath);
        const auto raw = store.document(QString::fromLatin1(kDumpTemplatesKey));
        if (!raw)
            return out;
        const auto arr = QJsonDocument::fromJson(*raw).array();
        for (const auto& entry : arr) {
            const auto obj = entry.toObject();
            const QString name = obj.value(QStringLiteral("name")).toString().trimmed();
            if (name.isEmpty())
                continue;
            DumpNamedTemplate tpl;
            tpl.name = name;
            tpl.driverKey = obj.value(QStringLiteral("driverKey")).toString();
            tpl.updatedAt = QDateTime::fromString(obj.value(QStringLiteral("updatedAt")).toString(), Qt::ISODate);
            tpl.config = dumpConfigFromJson(obj.value(QStringLiteral("config")).toObject());
            out.append(std::move(tpl));
        }
    } catch (const std::exception&) {
    }
    return out;
}

static void persistDumpTemplates(const QString& storePath, const QVector<DumpNamedTemplate>& list) {
    QJsonArray arr;
    for (const auto& tpl : list) {
        QJsonObject obj;
        obj.insert(QStringLiteral("name"), tpl.name);
        obj.insert(QStringLiteral("driverKey"), tpl.driverKey);
        obj.insert(QStringLiteral("updatedAt"), (tpl.updatedAt.isValid() ? tpl.updatedAt : QDateTime::currentDateTimeUtc()).toString(Qt::ISODate));
        obj.insert(QStringLiteral("config"), dumpConfigToJson(tpl.config));
        arr.append(obj);
    }
    LocalStore store(storePath);
    store.putDocument(QString::fromLatin1(kDumpTemplatesKey), QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void saveDumpTemplate(const QString& storePath, const DumpNamedTemplate& tpl) {
    const QString name = tpl.name.trimmed();
    if (storePath.isEmpty() || name.isEmpty())
        return;
    auto list = loadDumpTemplates(storePath);
    DumpNamedTemplate sanitized = tpl;
    sanitized.name = name;
    sanitized.config.encryptPassword.clear();
    sanitized.updatedAt = QDateTime::currentDateTimeUtc();
    bool replaced = false;
    for (auto& existing : list) {
        if (existing.name == name) {
            existing = sanitized;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        list.append(sanitized);
    persistDumpTemplates(storePath, list);
}

void deleteDumpTemplate(const QString& storePath, const QString& name) {
    if (storePath.isEmpty() || name.trimmed().isEmpty())
        return;
    auto list = loadDumpTemplates(storePath);
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const DumpNamedTemplate& t) { return t.name == name.trimmed(); }),
               list.end());
    persistDumpTemplates(storePath, list);
}

QString buildDumpCliPreview(const ConnectionProfile& profile, const DumpConfig& config) {
    const QString user = sanitizeCliToken(profile.user.isEmpty() ? QStringLiteral("<user>") : profile.user);
    const QString host = sanitizeCliToken(profile.host.isEmpty() ? QStringLiteral("localhost") : profile.host);
    const int port = profile.port > 0 ? profile.port : 0;
    const QStringList schemas = uniqueSchemas(config);
    const QStringList dbs = uniqueDatabases(config, profile);
    const QStringList tables = uniqueTables(config);
    const auto yn = [](bool b) { return b ? QStringLiteral("Y") : QStringLiteral("N"); };
    const QString where = cleanWhere(config.globalWhereClause);

    if (profile.driver == DatabaseKind::Dameng) {
        QStringList args;
        args << QStringLiteral("dexp");
        args << QStringLiteral("USERID=%1/******@%2:%3").arg(user, host).arg(port > 0 ? port : 5236);
        if (config.level == DumpLevel::FullDatabase)
            args << QStringLiteral("FULL=Y");
        else if (config.level == DumpLevel::Tables && !tables.isEmpty())
            args << (QStringLiteral("TABLES=(") + tables.join(QLatin1Char(',')) + QLatin1Char(')'));
        else if (!schemas.isEmpty())
            args << (QStringLiteral("SCHEMAS=(") + schemas.join(QLatin1Char(',')) + QLatin1Char(')'));
        const QString file = config.outputPath.trimmed().isEmpty() ? QStringLiteral("export.dmp") : config.outputPath.trimmed();
        args << (QStringLiteral("FILE=") + shellQuote(config.splitFileSizeMb > 0 ? file + QStringLiteral("_%U") : file));
        args << (QStringLiteral("ROWS=") + yn(config.content.includeData));
        args << (QStringLiteral("INDEXES=") + yn(config.content.includeIndexes));
        args << (QStringLiteral("CONSTRAINTS=") + yn(config.content.includeConstraints));
        args << (QStringLiteral("GRANTS=") + yn(config.content.includeGrants));
        args << (QStringLiteral("TRIGGERS=") + yn(config.content.includeTriggers));
        if (config.parallelism > 1)
            args << QStringLiteral("PARALLEL=%1").arg(config.parallelism);
        if (config.tableParallelism > 1)
            args << QStringLiteral("TABLE_PARALLEL=%1").arg(config.tableParallelism);
        if (config.tablePool > 0)
            args << QStringLiteral("TABLE_POOL=%1").arg(config.tablePool);
        if (config.compress) {
            args << QStringLiteral("COMPRESS=Y");
            args << QStringLiteral("COMPRESS_LEVEL=%1").arg(config.compressionLevel);
        }
        if (config.splitFileSizeMb > 0) {
            args << QStringLiteral("FILESIZE=%1M").arg(config.splitFileSizeMb);
            args << QStringLiteral("FILENUM=99");
        }
        if (!config.excludeObjectTypes.isEmpty() || !config.excludeTablePatterns.isEmpty()) {
            QStringList ex;
            ex << config.excludeObjectTypes;
            if (!config.excludeTablePatterns.isEmpty())
                ex << (QStringLiteral("TABLES:") + config.excludeTablePatterns.join(QLatin1Char(',')));
            args << (QStringLiteral("EXCLUDE=(") + ex.join(QLatin1Char(',')) + QLatin1Char(')'));
        }
        if (!where.isEmpty())
            args << (QStringLiteral("QUERY=") + shellQuote(QStringLiteral("WHERE ") + where));
        if (config.encrypt) {
            args << QStringLiteral("ENCRYPT=Y");
            args << QStringLiteral("ENCRYPT_PASSWORD=******");
        }
        return args.join(QLatin1Char(' '));
    }

    if (profile.driver == DatabaseKind::Oracle) {
        const QString svc = sanitizeCliToken(profile.database.isEmpty() ? QStringLiteral("ORCL") : profile.database);
        QStringList args;
        args << QStringLiteral("expdp");
        args << QStringLiteral("%1/******@%2:%3/%4").arg(user, host).arg(port > 0 ? port : 1521).arg(svc);
        if (config.level == DumpLevel::FullDatabase)
            args << QStringLiteral("FULL=Y");
        else if (config.level == DumpLevel::Tables && !tables.isEmpty())
            args << (QStringLiteral("TABLES=") + tables.join(QLatin1Char(',')));
        else if (!schemas.isEmpty())
            args << (QStringLiteral("SCHEMAS=") + schemas.join(QLatin1Char(',')));
        const QString content = (config.content.includeStructure && config.content.includeData) ? QStringLiteral("ALL")
            : config.content.includeData ? QStringLiteral("DATA_ONLY")
            : QStringLiteral("METADATA_ONLY");
        args << (QStringLiteral("CONTENT=") + content);
        if (!config.content.includeIndexes) args << QStringLiteral("EXCLUDE=INDEX");
        if (!config.content.includeConstraints) args << QStringLiteral("EXCLUDE=CONSTRAINT");
        if (!config.content.includeTriggers) args << QStringLiteral("EXCLUDE=TRIGGER");
        if (!config.content.includeGrants) args << QStringLiteral("EXCLUDE=GRANT");
        if (!config.excludeTablePatterns.isEmpty())
            args << (QStringLiteral("EXCLUDE=") + shellQuote(QStringLiteral("TABLE:\"IN (%1)\"").arg(inListSql(config.excludeTablePatterns))));
        if (!where.isEmpty())
            args << (QStringLiteral("QUERY=") + shellQuote(QStringLiteral("WHERE ") + where));
        if (config.parallelism > 1)
            args << QStringLiteral("PARALLEL=%1").arg(config.parallelism);
        if (config.compress)
            args << (QStringLiteral("COMPRESSION=ALL"));
        if (config.splitFileSizeMb > 0)
            args << QStringLiteral("FILESIZE=%1M").arg(config.splitFileSizeMb);
        if (config.encrypt) {
            args << QStringLiteral("ENCRYPTION=ALL");
            args << (QStringLiteral("ENCRYPTION_ALGORITHM=") + config.encryptAlgorithm);
            args << QStringLiteral("ENCRYPTION_PASSWORD=******");
        }
        return args.join(QLatin1Char(' '));
    }

    const auto cap = dumpCapabilitiesFor(profile.driver);
    if (cap.nativeCliTool == QLatin1String("pg_dump")) {
        QStringList args;
        args << QStringLiteral("pg_dump");
        args << QStringLiteral("-h") << shellQuote(host);
        args << QStringLiteral("-p") << QString::number(port > 0 ? port : 5432);
        args << QStringLiteral("-U") << shellQuote(user);
        args << QStringLiteral("-d") << shellQuote(dbs.value(0, QStringLiteral("postgres")));
        if (config.level == DumpLevel::MultiSchema) {
            for (const QString& sc : schemas)
                args << QStringLiteral("-n") << shellQuote(sc);
        } else if (config.level == DumpLevel::Tables) {
            for (const QString& tbl : tables)
                args << QStringLiteral("-t") << shellQuote(tbl);
        }
        if (config.content.includeStructure && !config.content.includeData)
            args << QStringLiteral("--schema-only");
        else if (!config.content.includeStructure && config.content.includeData)
            args << QStringLiteral("--data-only");
        if (!config.content.includeGrants)
            args << QStringLiteral("--no-privileges");
        for (const QString& ex : config.excludeTablePatterns)
            args << QStringLiteral("-T") << shellQuote(ex);
        if (config.outputMode == DumpOutputMode::SplitByObject || config.parallelism > 1) {
            args << QStringLiteral("-F") << QStringLiteral("d");
            if (config.parallelism > 1)
                args << QStringLiteral("-j") << QString::number(config.parallelism);
        } else {
            args << QStringLiteral("-F") << QStringLiteral("p");
        }
        if (config.compress) {
            const QString alg = config.compressionAlgorithm.isEmpty() ? QStringLiteral("gzip") : config.compressionAlgorithm;
            args << QStringLiteral("--compress=%1:%2").arg(alg).arg(config.compressionLevel);
        }
        if (!config.outputPath.trimmed().isEmpty())
            args << QStringLiteral("-f") << shellQuote(config.outputPath.trimmed());
        if (!where.isEmpty())
            args << quesail::trText(QStringLiteral("# 注意：pg_dump 无原生 WHERE 参数，由 Quesail 数据过滤处理"));
        return args.join(QLatin1Char(' '));
    }

    if (cap.nativeCliTool == QLatin1String("mysqldump") || cap.nativeCliTool == QLatin1String("mariadb-dump")) {
        QStringList args;
        args << cap.nativeCliTool;
        args << QStringLiteral("-h") << shellQuote(host);
        args << QStringLiteral("-P") << QString::number(port > 0 ? port : 3306);
        args << QStringLiteral("-u") << shellQuote(user);
        args << QStringLiteral("-p");
        args << QStringLiteral("--single-transaction") << QStringLiteral("--quick");
        if (cap.nativeCliTool == QLatin1String("mysqldump"))
            args << QStringLiteral("--column-statistics=0");
        if (config.content.includeStructure && !config.content.includeData)
            args << QStringLiteral("--no-data");
        else if (!config.content.includeStructure && config.content.includeData)
            args << QStringLiteral("--no-create-info");
        args << (config.content.includeTriggers ? QStringLiteral("--triggers") : QStringLiteral("--skip-triggers"));
        if (config.content.includeRoutines)
            args << QStringLiteral("--routines");
        if (config.content.addDropStatements)
            args << QStringLiteral("--add-drop-table");
        const QString dbName = dbs.value(0);
        for (const QString& ex : config.excludeTablePatterns) {
            const QString qual = ex.contains(QLatin1Char('.')) || dbName.isEmpty() ? ex : (dbName + QLatin1Char('.') + ex);
            args << (QStringLiteral("--ignore-table=") + shellQuote(qual));
        }
        if (!dbs.isEmpty()) {
            args << QStringLiteral("--databases");
            for (const QString& db : dbs)
                args << shellQuote(db);
        }
        QString cmd = args.join(QLatin1Char(' '));
        if (config.compress) {
            const QString out = config.outputPath.trimmed().isEmpty() ? QStringLiteral("dump.sql.gz") : config.outputPath.trimmed();
            cmd += QStringLiteral(" | gzip -%1 -c > %2").arg(std::clamp(config.compressionLevel, 1, 9)).arg(shellQuote(out));
        } else if (!config.outputPath.trimmed().isEmpty()) {
            cmd += QStringLiteral(" > ") + shellQuote(config.outputPath.trimmed());
        }
        return cmd;
    }

    if (profile.driver == DatabaseKind::SQLite) {
        const QString mode = config.content.includeData ? QStringLiteral(".dump") : QStringLiteral(".schema");
        return QStringLiteral("sqlite3 %1 \"%2\" > %3")
            .arg(shellQuote(profile.database), mode,
                 shellQuote(config.outputPath.trimmed().isEmpty() ? QStringLiteral("dump.sql") : config.outputPath.trimmed()));
    }

    if (isCqlFamily(profile.driver)) {
        const QString mode = (config.content.includeStructure && config.content.includeData)
            ? QStringLiteral("schema+data(INSERT JSON)")
            : (config.content.includeData ? QStringLiteral("data(INSERT JSON)") : QStringLiteral("schema-only"));
        QStringList parts;
        parts << QStringLiteral("# Quesail CQL Dump")
              << QStringLiteral("--host=%1:%2").arg(shellQuote(host)).arg(port > 0 ? port : 9042)
              << QStringLiteral("--mode=%1").arg(mode);
        if (!schemas.isEmpty())
            parts << QStringLiteral("--keyspaces=%1").arg(shellQuote(schemas.join(QLatin1Char(','))));
        if (!tables.isEmpty())
            parts << QStringLiteral("--tables=%1").arg(shellQuote(tables.join(QLatin1Char(','))));
        if (!where.isEmpty())
            parts << QStringLiteral("--where=%1").arg(shellQuote(where));
        if (config.compress)
            parts << QStringLiteral("--compress=gzip:%1").arg(config.compressionLevel);
        if (!config.outputPath.trimmed().isEmpty())
            parts << QStringLiteral("--output=%1").arg(shellQuote(config.outputPath.trimmed()));
        return parts.join(QLatin1Char(' '));
    }

    return quesail::trText(QStringLiteral("# 由 Quesail 原生导出引擎执行（目标：%1 个，并行度：%2，无循环依赖：%3）"))
        .arg(config.targets.size())
        .arg(config.parallelism)
        .arg(config.content.cycleFreeOrder ? QStringLiteral("Y") : QStringLiteral("N"));
}

QVector<DumpCrossDependency> filterExternalCrossDependencies(
    const QVector<DumpCrossDependency>& allDependencies,
    const QVector<DumpTargetItem>& targets) {
    QSet<QString> selectedSchemas;
    QSet<QString> selectedTables;
    for (const auto& t : targets) {
        if (!t.table.isEmpty()) {
            selectedTables.insert((t.schema + QLatin1Char('.') + t.table).toUpper());
        } else if (!t.schema.isEmpty()) {
            selectedSchemas.insert(t.schema.toUpper());
        }
    }
    QVector<DumpCrossDependency> external;
    QSet<QString> seen;
    for (const auto& dep : allDependencies) {
        const QString srcSc = dep.sourceSchema.toUpper();
        const QString dstSc = dep.targetSchema.toUpper();
        if (dstSc.isEmpty() || srcSc == dstSc)
            continue;
        if (selectedSchemas.contains(dstSc))
            continue;
        const QString dstTbl = (dep.targetSchema + QLatin1Char('.') + dep.targetObject).toUpper();
        if (!selectedTables.isEmpty() && selectedTables.contains(dstTbl))
            continue;
        const QString dedup = dep.sourceSchema + QLatin1Char('.') + dep.sourceObject + QStringLiteral("->") +
                              dep.targetSchema + QLatin1Char('.') + dep.targetObject + QLatin1Char(':') + dep.dependencyKind;
        if (seen.contains(dedup))
            continue;
        seen.insert(dedup);
        external.append(dep);
    }
    return external;
}

QVector<DumpCrossDependency> detectCrossSchemaDependencies(
    Database& db, DatabaseKind kind, const QVector<DumpTargetItem>& targets,
    const Cancellation& cancel) {
    QStringList schemas;
    QSet<QString> seen;
    for (const auto& t : targets) {
        if (!t.schema.trimmed().isEmpty() && !seen.contains(t.schema.trimmed())) {
            seen.insert(t.schema.trimmed());
            schemas << t.schema.trimmed();
        }
    }
    if (schemas.isEmpty() || (cancel && cancel->load()))
        return {};

    const QString inSchemas = inListSql(schemas);
    QVector<DumpCrossDependency> all;

    if (kind == DatabaseKind::Dameng || kind == DatabaseKind::Oracle) {
        const QString prefix = (kind == DatabaseKind::Dameng) ? QStringLiteral("SYS.") : QString();
        // View / object dependencies
        const auto deps = runBestEffort(
            db,
            QStringLiteral("SELECT OWNER, NAME, TYPE, REFERENCED_OWNER, REFERENCED_NAME "
                           "FROM %1ALL_DEPENDENCIES "
                           "WHERE OWNER IN (%2) AND REFERENCED_OWNER NOT IN (%2) "
                           "AND REFERENCED_OWNER NOT IN ('SYS','SYSTEM','PUBLIC','SYSDBA','SYSSSO','SYSAUDITOR') "
                           "AND TYPE IN ('VIEW','TRIGGER','PROCEDURE','FUNCTION','PACKAGE BODY')")
                .arg(prefix, inSchemas),
            cancel);
        for (const auto& r : deps.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), r.value(2).toString(),
                           r.value(3).toString(), r.value(4).toString(), QStringLiteral("REFERENCE")});
        }
        // Foreign keys
        const auto fks = runBestEffort(
            db,
            QStringLiteral("SELECT c.OWNER, c.TABLE_NAME, r.OWNER, r.TABLE_NAME "
                           "FROM %1ALL_CONSTRAINTS c "
                           "JOIN %1ALL_CONSTRAINTS r ON r.OWNER = c.R_OWNER AND r.CONSTRAINT_NAME = c.R_CONSTRAINT_NAME "
                           "WHERE c.OWNER IN (%2) AND r.OWNER NOT IN (%2) AND c.CONSTRAINT_TYPE = 'R'")
                .arg(prefix, inSchemas),
            cancel);
        for (const auto& r : fks.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), QStringLiteral("TABLE"),
                           r.value(2).toString(), r.value(3).toString(), QStringLiteral("FOREIGN_KEY")});
        }
        // Synonyms
        const auto syns = runBestEffort(
            db,
            QStringLiteral("SELECT OWNER, SYNONYM_NAME, TABLE_OWNER, TABLE_NAME "
                           "FROM %1ALL_SYNONYMS "
                           "WHERE OWNER IN (%2) AND TABLE_OWNER NOT IN (%2) "
                           "AND TABLE_OWNER NOT IN ('SYS','SYSTEM','PUBLIC')")
                .arg(prefix, inSchemas),
            cancel);
        for (const auto& r : syns.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), QStringLiteral("SYNONYM"),
                           r.value(2).toString(), r.value(3).toString(), QStringLiteral("SYNONYM")});
        }
    } else if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::CustomPostgres ||
               kind == DatabaseKind::TimescaleDb || kind == DatabaseKind::CockroachDb ||
               kind == DatabaseKind::YugabyteDb || kind == DatabaseKind::PolarDbPostgres ||
               kind == DatabaseKind::IvorySql || kind == DatabaseKind::HighGo) {
        const auto fks = runBestEffort(
            db,
            QStringLiteral("SELECT ns1.nspname, c1.relname, ns2.nspname, c2.relname "
                           "FROM pg_constraint con "
                           "JOIN pg_class c1 ON c1.oid = con.conrelid "
                           "JOIN pg_namespace ns1 ON ns1.oid = c1.relnamespace "
                           "JOIN pg_class c2 ON c2.oid = con.confrelid "
                           "JOIN pg_namespace ns2 ON ns2.oid = c2.relnamespace "
                           "WHERE con.contype = 'f' AND ns1.nspname IN (%1) AND ns2.nspname NOT IN (%1)")
                .arg(inSchemas),
            cancel);
        for (const auto& r : fks.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), QStringLiteral("TABLE"),
                           r.value(2).toString(), r.value(3).toString(), QStringLiteral("FOREIGN_KEY")});
        }
    } else if (isMySqlFamily(kind)) {
        const auto fks = runBestEffort(
            db,
            QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, REFERENCED_TABLE_SCHEMA, REFERENCED_TABLE_NAME "
                           "FROM information_schema.KEY_COLUMN_USAGE "
                           "WHERE TABLE_SCHEMA IN (%1) AND REFERENCED_TABLE_SCHEMA IS NOT NULL "
                           "AND REFERENCED_TABLE_SCHEMA NOT IN (%1)")
                .arg(inSchemas),
            cancel);
        for (const auto& r : fks.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), QStringLiteral("TABLE"),
                           r.value(2).toString(), r.value(3).toString(), QStringLiteral("FOREIGN_KEY")});
        }
    } else if (kind == DatabaseKind::SQLServer) {
        const auto fks = runBestEffort(
            db,
            QStringLiteral("SELECT s1.name, t1.name, s2.name, t2.name "
                           "FROM sys.foreign_keys fk "
                           "JOIN sys.tables t1 ON t1.object_id = fk.parent_object_id "
                           "JOIN sys.schemas s1 ON s1.schema_id = t1.schema_id "
                           "JOIN sys.tables t2 ON t2.object_id = fk.referenced_object_id "
                           "JOIN sys.schemas s2 ON s2.schema_id = t2.schema_id "
                           "WHERE s1.name IN (%1) AND s2.name NOT IN (%1)")
                .arg(inSchemas),
            cancel);
        for (const auto& r : fks.rows) {
            all.push_back({r.value(0).toString(), r.value(1).toString(), QStringLiteral("TABLE"),
                           r.value(2).toString(), r.value(3).toString(), QStringLiteral("FOREIGN_KEY")});
        }
    }

    return filterExternalCrossDependencies(all, targets);
}

} // namespace quesail
