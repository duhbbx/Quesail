// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/lakehouse_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultLakehouseMaxRows = 200;
constexpr qint64 kDefaultLakehouseMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultLakehouseMaxCellBytes = 32768;
constexpr int kMaxIdentifierLength = 128;
constexpr int kMaxTableParts = 3;
constexpr int kMinRetainHours = 0;
constexpr int kMaxRetainHours = 87600; // 10 years
constexpr int kMinRetainSnapshots = 1;
constexpr int kMaxRetainSnapshots = 10000;

QueryLimits defaultLakehouseLimits() {
    return QueryLimits{kDefaultLakehouseMaxRows, kDefaultLakehouseMaxBytes, kDefaultLakehouseMaxCellBytes};
}

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

void ensureSingleLineValue(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

void ensureSupportedLakehouseKind(DatabaseKind kind) {
    if (!isLakehouseDbaKind(kind)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的数据湖引擎类型：%1"))
                .arg(databaseKindName(kind))
                .toStdString());
    }
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QStringList splitTablePathParts(const QString &rawPath) {
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("表名不能为空")).toStdString());
    }
    if (containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("表名包含非法控制字符")).toStdString());
    }

    QStringList parts;
    QString current;
    bool inBacktick = false;
    const int len = int(trimmed.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = trimmed.at(i);
        const QChar next = (i + 1 < len) ? trimmed.at(i + 1) : QChar();
        if (inBacktick) {
            if (ch == QLatin1Char('`')) {
                if (next == QLatin1Char('`')) {
                    current.append(QLatin1Char('`'));
                    ++i;
                } else {
                    inBacktick = false;
                }
            } else {
                current.append(ch);
            }
            continue;
        }
        if (ch == QLatin1Char('`')) {
            inBacktick = true;
        } else if (ch == QLatin1Char('.')) {
            parts.append(current.trimmed());
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (inBacktick) {
        throw std::runtime_error(
            trText(QStringLiteral("表名反引号未闭合")).toStdString());
    }
    parts.append(current.trimmed());

    if (int(parts.size()) > kMaxTableParts) {
        throw std::runtime_error(
            trText(QStringLiteral("表名最多支持 catalog.schema.table 三段式")).toStdString());
    }
    for (int i = 0; i < int(parts.size()); ++i) {
        if (parts.at(i).isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("表名路径中包含空段")).toStdString());
        }
    }
    return parts;
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("1") || s == QLatin1String("on");
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runBoundedLakehouseQuery(const ConnectionProfile &profile,
                                     const QString &sql,
                                     const Cancellation &cancel,
                                     QueryLimits limits,
                                     QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建数据湖数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行数据湖 DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

void validateTimestampLiteral(const QString &timestamp) {
    const QString trimmed = timestamp.trimmed();
    ensureSingleLineValue(trimmed, trText(QStringLiteral("过期时间")), true);
    static const QRegularExpression re(
        QStringLiteral(R"re(^\d{4}-\d{2}-\d{2}(?:[ T]\d{2}:\d{2}:\d{2}(?:\.\d{1,6})?)?(?:Z|[+-]\d{2}:\d{2})?$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("过期时间格式无效，请使用 YYYY-MM-DD HH:MM:SS")).toStdString());
    }
}

void validateQueryId(const QString &queryId) {
    const QString trimmed = queryId.trimmed();
    ensureSingleLineValue(trimmed, trText(QStringLiteral("查询 ID")), true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9._:/-]+$)re"));
    if (int(trimmed.size()) > 160 || !re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 ID 包含非法字符或超出长度限制")).toStdString());
    }
}

QString validateConfFilter(const QString &filterKey) {
    const QString trimmed = filterKey.trimmed();
    if (trimmed.isEmpty())
        return {};
    ensureSingleLineValue(trimmed, trText(QStringLiteral("配置项前缀")), true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9._*-]+$)re"));
    if (int(trimmed.size()) > 128 || !re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("配置项名称只允许字母、数字、点、下划线和连字符")).toStdString());
    }
    return trimmed;
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Family & Identifier Validation / Quoting
// ---------------------------------------------------------------------------

namespace {

struct LakehouseEngineSpec {
    DatabaseKind kind;
    LakehouseDbaEngineFamily family;
    const char *label;
    QString (*buildCancelPreview)(const QString &cleanId);
};

QString cancelHivePreview(const QString &cleanId) {
    return trText(QStringLiteral("-- HiveServer2 终止查询（需要管理员权限）\nKILL QUERY %1;"))
        .arg(quoteLakehouseDbaStringLiteral(cleanId, trText(QStringLiteral("查询 ID"))));
}

QString cancelDatabricksPreview(const QString &cleanId) {
    return trText(QStringLiteral(
                      "-- Databricks SQL Statement Execution API 取消预览（请勿在命令行明文写入令牌）\n"
                      "export DATABRICKS_TOKEN=\"<PASSWORD>\"\n"
                      "curl -sS -X POST \"https://<WORKSPACE_HOST>/api/2.0/sql/statements/%1/cancel\" \\\n"
                      "  -H \"Authorization: Bearer ${DATABRICKS_TOKEN}\""))
        .arg(cleanId);
}

QString cancelImpalaPreview(const QString &cleanId) {
    return trText(QStringLiteral(
                      "-- Impala Daemon 查询取消预览（请替换为实际 Coordinator 地址）\n"
                      "curl -sS -X POST \"http://<IMPALAD_HOST>:25000/cancel_query?query_id=%1\""))
        .arg(cleanId);
}

QString cancelKyuubiPreview(const QString &cleanId) {
    return trText(QStringLiteral(
                      "-- Kyuubi REST API 取消语句预览（请勿在命令行明文写入凭据）\n"
                      "curl -sS -X PUT \"http://<KYUUBI_HOST>:10099/api/v1/operations/%1\" \\\n"
                      "  -H \"Content-Type: application/json\" \\\n"
                      "  -d '{\"action\":\"cancel\"}'"))
        .arg(cleanId);
}

QString cancelSparkPreview(const QString &cleanId) {
    return trText(QStringLiteral(
                      "-- Spark ThriftServer / UI 取消查询预览（按 Statement/Job ID 终止）\n"
                      "curl -sS \"http://<SPARK_UI_HOST>:4040/jobs/job/kill/?id=%1\""))
        .arg(cleanId);
}

constexpr LakehouseEngineSpec kLakehouseEngineSpecs[] = {
    {DatabaseKind::DatabricksSql, LakehouseDbaEngineFamily::Databricks, "Databricks SQL", &cancelDatabricksPreview},
    {DatabaseKind::SparkSql, LakehouseDbaEngineFamily::Spark, "Spark SQL", &cancelSparkPreview},
    {DatabaseKind::Hive, LakehouseDbaEngineFamily::Hive, "Hive", &cancelHivePreview},
    {DatabaseKind::Kyuubi, LakehouseDbaEngineFamily::Kyuubi, "Kyuubi", &cancelKyuubiPreview},
    {DatabaseKind::Impala, LakehouseDbaEngineFamily::Impala, "Impala", &cancelImpalaPreview},
};

const LakehouseEngineSpec *findLakehouseEngineSpec(DatabaseKind kind) {
    for (const auto &spec : kLakehouseEngineSpecs) {
        if (spec.kind == kind)
            return &spec;
    }
    return nullptr;
}

} // namespace

LakehouseDbaEngineFamily lakehouseDbaEngineFamily(DatabaseKind kind) {
    const auto *spec = findLakehouseEngineSpec(kind);
    return spec ? spec->family : LakehouseDbaEngineFamily::Unknown;
}

bool isLakehouseDbaKind(DatabaseKind kind) {
    return findLakehouseEngineSpec(kind) != nullptr;
}

QString lakehouseDbaEngineLabel(DatabaseKind kind) {
    const auto *spec = findLakehouseEngineSpec(kind);
    return spec ? QString::fromLatin1(spec->label) : databaseKindName(kind);
}

QString quoteLakehouseDbaIdentifier(const QString &identifier,
                                    DatabaseKind kind,
                                    const QString &label) {
    const QString effLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureSingleLineValue(trimmed, effLabel, true);
    if (int(trimmed.size()) > kMaxIdentifierLength) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 %2 个字符"))
                .arg(effLabel)
                .arg(kMaxIdentifierLength)
                .toStdString());
    }
    // Impala does not support escaped double backticks inside identifiers.
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
        if (trimmed.contains(QLatin1Char('`'))) {
            throw std::runtime_error(
                trText(QStringLiteral("Impala %1不允许包含反引号")).arg(effLabel).toStdString());
        }
        return QLatin1Char('`') + trimmed + QLatin1Char('`');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + escaped + QLatin1Char('`');
}

QString quoteLakehouseDbaQualifiedTable(const QString &tablePath, DatabaseKind kind) {
    const QStringList parts = splitTablePathParts(tablePath);
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala &&
        int(parts.size()) > 2) {
        throw std::runtime_error(
            trText(QStringLiteral("Impala 仅支持 db.table 两段式表名")).toStdString());
    }
    QStringList quoted;
    quoted.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        quoted.append(quoteLakehouseDbaIdentifier(
            parts.at(i), kind, trText(QStringLiteral("表名段"))));
    }
    return quoted.join(QLatin1Char('.'));
}

QString quoteLakehouseDbaQualifiedTable(const QString &catalog,
                                        const QString &schema,
                                        const QString &table,
                                        DatabaseKind kind) {
    const QString c = catalog.trimmed();
    const QString s = schema.trimmed();
    const QString t = table.trimmed();
    if (t.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("表名不能为空")).toStdString());
    }
    QStringList parts;
    if (!c.isEmpty()) {
        if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
            throw std::runtime_error(
                trText(QStringLiteral("Impala 不支持 catalog 前缀")).toStdString());
        }
        parts.append(quoteLakehouseDbaIdentifier(c, kind, trText(QStringLiteral("Catalog"))));
    }
    if (!s.isEmpty()) {
        parts.append(quoteLakehouseDbaIdentifier(s, kind, trText(QStringLiteral("Schema"))));
    }
    parts.append(quoteLakehouseDbaIdentifier(t, kind, trText(QStringLiteral("表名"))));
    return parts.join(QLatin1Char('.'));
}

QString quoteLakehouseDbaStringLiteral(const QString &value, const QString &label) {
    const QString effLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(effLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool isLakehouseDbaSensitiveKey(const QString &key) {
    static const QRegularExpression sensitiveKeyRe(
        QStringLiteral(R"re((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|token|apikey|api_key|access_key|secret_key|private_key|bearer|credential|sas_token)(?:$|[^A-Za-z0-9]))re"),
        QRegularExpression::CaseInsensitiveOption);
    return sensitiveKeyRe.match(key).hasMatch();
}

QString redactLakehouseDbaSecrets(const QString &text) {
    if (text.isEmpty())
        return text;
    static const QRegularExpression kvSecretRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|token|apikey|api_key|access_key|secret_key|private_key|bearer|sas_token)\s*[:=]\s*)(?:'[^']*'|"[^"]*"|\S+))re"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bearerRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])Bearer\s+)[^\s"']+)re"),
        QRegularExpression::CaseInsensitiveOption);
    QString out = text;
    out.replace(kvSecretRe, QStringLiteral("\\1<REDACTED>"));
    out.replace(bearerRe, QStringLiteral("\\1<REDACTED>"));
    return out;
}

// ---------------------------------------------------------------------------
// 1. Catalog & External Tables
// ---------------------------------------------------------------------------

QString buildLakehouseDbaShowCatalogsSql(DatabaseKind kind) {
    ensureSupportedLakehouseKind(kind);
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
        throw std::runtime_error(
            trText(QStringLiteral("Impala 不支持 SHOW CATALOGS，请使用 SHOW SCHEMAS 或 SHOW DATABASES"))
                .toStdString());
    }
    return QStringLiteral("SHOW CATALOGS;");
}

QString buildLakehouseDbaShowSchemasSql(DatabaseKind kind, const QString &catalog) {
    ensureSupportedLakehouseKind(kind);
    const QString cat = catalog.trimmed();
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala) {
        if (!cat.isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("Impala 不支持按 Catalog 过滤 Schema")).toStdString());
        }
        return QStringLiteral("SHOW DATABASES;");
    }
    if (cat.isEmpty()) {
        return family == LakehouseDbaEngineFamily::Hive
                   ? QStringLiteral("SHOW DATABASES;")
                   : QStringLiteral("SHOW SCHEMAS;");
    }
    const QString qCat = quoteLakehouseDbaIdentifier(cat, kind, trText(QStringLiteral("Catalog")));
    return family == LakehouseDbaEngineFamily::Hive
               ? QStringLiteral("SHOW DATABASES IN %1;").arg(qCat)
               : QStringLiteral("SHOW SCHEMAS IN %1;").arg(qCat);
}

QString buildLakehouseDbaShowTablesSql(DatabaseKind kind,
                                       const QString &schema,
                                       const QString &catalog) {
    ensureSupportedLakehouseKind(kind);
    const QString sch = schema.trimmed();
    const QString cat = catalog.trimmed();
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);

    if (family == LakehouseDbaEngineFamily::Impala && !cat.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("Impala 不支持按 Catalog 查询表列表")).toStdString());
    }
    if (sch.isEmpty() && !cat.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("指定 Catalog 时请同时填写 Schema")).toStdString());
    }
    if (sch.isEmpty()) {
        return QStringLiteral("SHOW TABLES;");
    }
    QString target;
    if (!cat.isEmpty()) {
        target = quoteLakehouseDbaIdentifier(cat, kind, trText(QStringLiteral("Catalog"))) +
                 QLatin1Char('.') +
                 quoteLakehouseDbaIdentifier(sch, kind, trText(QStringLiteral("Schema")));
    } else {
        target = quoteLakehouseDbaIdentifier(sch, kind, trText(QStringLiteral("Schema")));
    }
    return QStringLiteral("SHOW TABLES IN %1;").arg(target);
}

QString buildLakehouseDbaDescribeExtendedSql(DatabaseKind kind, const QString &tablePath) {
    ensureSupportedLakehouseKind(kind);
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    return QStringLiteral("DESCRIBE EXTENDED %1;").arg(qTable);
}

QString buildLakehouseDbaShowPartitionsSql(DatabaseKind kind, const QString &tablePath) {
    ensureSupportedLakehouseKind(kind);
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    return QStringLiteral("SHOW PARTITIONS %1;").arg(qTable);
}

QVector<LakehouseDbaCatalogEntry> parseLakehouseDbaCatalogList(const QueryResult &result,
                                                               const QString &kindTag) {
    const QString effKind = kindTag.trimmed().isEmpty() ? QStringLiteral("OBJECT") : kindTag.trimmed();
    const int nsIdx = findColumnIndex(result, QStringList{
        QStringLiteral("namespace"), QStringLiteral("database"), QStringLiteral("schema"),
        QStringLiteral("databaseName"), QStringLiteral("db_name")
    });
    const int nameIdx = findColumnIndex(result, QStringList{
        QStringLiteral("tableName"), QStringLiteral("catalog"), QStringLiteral("databaseName"),
        QStringLiteral("name"), QStringLiteral("tab_name"), QStringLiteral("database_name")
    });
    const int tempIdx = findColumnIndex(result, QStringList{
        QStringLiteral("isTemporary"), QStringLiteral("temporary")
    });
    const int commentIdx = findColumnIndex(result, QStringList{
        QStringLiteral("comment"), QStringLiteral("description"), QStringLiteral("type")
    });

    QVector<LakehouseDbaCatalogEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaCatalogEntry entry;
        entry.kind = effKind;
        entry.namespaceName = (nsIdx >= 0) ? stringCell(row, nsIdx) : QString{};
        if (nameIdx >= 0) {
            entry.name = stringCell(row, nameIdx);
        } else if (!row.isEmpty()) {
            entry.name = stringCell(row, 0);
        }
        if (entry.namespaceName == entry.name && nsIdx != nameIdx) {
            entry.namespaceName.clear();
        }
        entry.isTemporary = (tempIdx >= 0) && boolCell(row, tempIdx);
        entry.extra = (commentIdx >= 0) ? stringCell(row, commentIdx) : QString{};
        entries.append(entry);
    }
    return entries;
}

QVector<LakehouseDbaTableDescribeRow> parseLakehouseDbaDescribeExtended(const QueryResult &result) {
    const int colIdx = findColumnIndex(result, QStringList{
        QStringLiteral("col_name"), QStringLiteral("name"), QStringLiteral("column_name")
    });
    const int typeIdx = findColumnIndex(result, QStringList{
        QStringLiteral("data_type"), QStringLiteral("type")
    });
    const int commentIdx = findColumnIndex(result, QStringList{
        QStringLiteral("comment")
    });

    QVector<LakehouseDbaTableDescribeRow> rows;
    rows.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaTableDescribeRow entry;
        entry.colName = (colIdx >= 0) ? stringCell(row, colIdx) : stringCell(row, 0);
        entry.dataType = (typeIdx >= 0) ? stringCell(row, typeIdx) : stringCell(row, 1);
        entry.comment = (commentIdx >= 0) ? stringCell(row, commentIdx) : stringCell(row, 2);
        rows.append(entry);
    }
    return rows;
}

QVector<LakehouseDbaPartitionEntry> parseLakehouseDbaPartitions(const QueryResult &result) {
    const int partIdx = findColumnIndex(result, QStringList{
        QStringLiteral("partition"), QStringLiteral("part_name"), QStringLiteral("partition_spec")
    });
    QVector<LakehouseDbaPartitionEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaPartitionEntry entry;
        const int mainIdx = (partIdx >= 0) ? partIdx : 0;
        entry.partition = stringCell(row, mainIdx);
        QStringList extras;
        for (int c = 0; c < int(row.size()); ++c) {
            if (c == mainIdx)
                continue;
            const QString header = (c < int(result.columns.size())) ? result.columns.at(c) : QString{};
            const QString val = stringCell(row, c);
            if (!val.isEmpty()) {
                extras.append(header.isEmpty() ? val : QStringLiteral("%1=%2").arg(header, val));
            }
        }
        entry.detail = extras.join(QStringLiteral(", "));
        entries.append(entry);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 2. Delta / Iceberg Snapshots & Optimization
// ---------------------------------------------------------------------------

QString buildLakehouseDbaDeltaHistorySql(DatabaseKind kind,
                                         const QString &tablePath,
                                         int limit) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala || family == LakehouseDbaEngineFamily::Hive) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 Delta DESCRIBE HISTORY，请使用 Databricks SQL、Spark SQL 或 Kyuubi"))
                .arg(lakehouseDbaEngineLabel(kind))
                .toStdString());
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral("DESCRIBE HISTORY %1 LIMIT %2;").arg(qTable).arg(bounded);
}

QString buildLakehouseDbaOptimizeSql(DatabaseKind kind,
                                     const QString &tablePath,
                                     const QStringList &zorderColumns) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala || family == LakehouseDbaEngineFamily::Hive) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 Delta OPTIMIZE，请使用 Databricks SQL、Spark SQL 或 Kyuubi"))
                .arg(lakehouseDbaEngineLabel(kind))
                .toStdString());
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    QStringList cleanCols;
    for (int i = 0; i < int(zorderColumns.size()); ++i) {
        const QString col = zorderColumns.at(i).trimmed();
        if (col.isEmpty())
            continue;
        cleanCols.append(quoteLakehouseDbaIdentifier(col, kind, trText(QStringLiteral("ZORDER 列名"))));
    }
    if (cleanCols.isEmpty()) {
        return QStringLiteral("OPTIMIZE %1;").arg(qTable);
    }
    return QStringLiteral("OPTIMIZE %1 ZORDER BY (%2);")
        .arg(qTable, cleanCols.join(QStringLiteral(", ")));
}

QString buildLakehouseDbaVacuumSql(DatabaseKind kind,
                                   const QString &tablePath,
                                   int retainHours) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala || family == LakehouseDbaEngineFamily::Hive) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 Delta VACUUM，请使用 Databricks SQL、Spark SQL 或 Kyuubi"))
                .arg(lakehouseDbaEngineLabel(kind))
                .toStdString());
    }
    if (retainHours < kMinRetainHours || retainHours > kMaxRetainHours) {
        throw std::runtime_error(
            trText(QStringLiteral("VACUUM 保留小时数必须在 %1 到 %2 之间"))
                .arg(kMinRetainHours)
                .arg(kMaxRetainHours)
                .toStdString());
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    return QStringLiteral("VACUUM %1 RETAIN %2 HOURS;").arg(qTable).arg(retainHours);
}

QString buildLakehouseDbaIcebergSnapshotsSql(DatabaseKind kind,
                                             const QString &tablePath,
                                             int limit) {
    ensureSupportedLakehouseKind(kind);
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
        throw std::runtime_error(
            trText(QStringLiteral("Impala 请使用 DESCRIBE HISTORY 查看 Iceberg 表快照")).toStdString());
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral("SELECT * FROM %1.snapshots ORDER BY committed_at DESC LIMIT %2;")
        .arg(qTable)
        .arg(bounded);
}

QString buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind kind,
                                                   const QString &tablePath,
                                                   const QString &olderThanTimestamp,
                                                   int retainLast) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala) {
        throw std::runtime_error(
            trText(QStringLiteral("Impala 不支持执行 Iceberg expire_snapshots 维护过程")).toStdString());
    }
    validateTimestampLiteral(olderThanTimestamp);
    if (retainLast < kMinRetainSnapshots || retainLast > kMaxRetainSnapshots) {
        throw std::runtime_error(
            trText(QStringLiteral("保留快照数量必须在 %1 到 %2 之间"))
                .arg(kMinRetainSnapshots)
                .arg(kMaxRetainSnapshots)
                .toStdString());
    }
    const QString cleanTs = olderThanTimestamp.trimmed();
    if (family == LakehouseDbaEngineFamily::Hive) {
        const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
        return QStringLiteral("ALTER TABLE %1 EXECUTE expire_snapshots(%2);")
            .arg(qTable, quoteLakehouseDbaStringLiteral(cleanTs, trText(QStringLiteral("过期时间"))));
    }
    const QStringList parts = splitTablePathParts(tablePath);
    const QString unquotedPath = parts.join(QLatin1Char('.'));
    return QStringLiteral(
               "CALL system.expire_snapshots(table => %1, older_than => TIMESTAMP %2, retain_last => %3);")
        .arg(quoteLakehouseDbaStringLiteral(unquotedPath, trText(QStringLiteral("表名"))),
             quoteLakehouseDbaStringLiteral(cleanTs, trText(QStringLiteral("过期时间"))))
        .arg(retainLast);
}

QVector<LakehouseDbaDeltaHistoryEntry> parseLakehouseDbaDeltaHistory(const QueryResult &result) {
    const int verIdx = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int tsIdx = findColumnIndex(result, QStringList{QStringLiteral("timestamp")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("userName"), QStringLiteral("user_name")});
    const int opIdx = findColumnIndex(result, QStringList{QStringLiteral("operation")});
    const int paramsIdx = findColumnIndex(result, QStringList{QStringLiteral("operationParameters"), QStringLiteral("operation_parameters")});
    const int readVerIdx = findColumnIndex(result, QStringList{QStringLiteral("readVersion"), QStringLiteral("read_version")});
    const int isoIdx = findColumnIndex(result, QStringList{QStringLiteral("isolationLevel"), QStringLiteral("isolation_level")});
    const int blindIdx = findColumnIndex(result, QStringList{QStringLiteral("isBlindAppend"), QStringLiteral("is_blind_append")});

    QVector<LakehouseDbaDeltaHistoryEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaDeltaHistoryEntry e;
        e.version = int64Cell(row, verIdx, -1);
        e.timestamp = stringCell(row, tsIdx);
        e.userName = stringCell(row, userIdx);
        e.operation = stringCell(row, opIdx);
        e.operationParameters = redactLakehouseDbaSecrets(stringCell(row, paramsIdx));
        e.readVersion = stringCell(row, readVerIdx);
        e.isolationLevel = stringCell(row, isoIdx);
        e.isBlindAppend = stringCell(row, blindIdx);
        entries.append(e);
    }
    return entries;
}

QVector<LakehouseDbaIcebergSnapshot> parseLakehouseDbaIcebergSnapshots(const QueryResult &result) {
    const int tsIdx = findColumnIndex(result, QStringList{QStringLiteral("committed_at"), QStringLiteral("committedAt")});
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("snapshot_id"), QStringLiteral("snapshotId")});
    const int parentIdx = findColumnIndex(result, QStringList{QStringLiteral("parent_id"), QStringLiteral("parentId")});
    const int opIdx = findColumnIndex(result, QStringList{QStringLiteral("operation")});
    const int manifestIdx = findColumnIndex(result, QStringList{QStringLiteral("manifest_list"), QStringLiteral("manifestList")});
    const int summaryIdx = findColumnIndex(result, QStringList{QStringLiteral("summary")});

    QVector<LakehouseDbaIcebergSnapshot> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaIcebergSnapshot s;
        s.committedAt = stringCell(row, tsIdx);
        s.snapshotId = stringCell(row, idIdx);
        s.parentId = stringCell(row, parentIdx);
        s.operation = stringCell(row, opIdx);
        s.manifestList = stringCell(row, manifestIdx);
        s.summary = redactLakehouseDbaSecrets(stringCell(row, summaryIdx));
        entries.append(s);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 3. Partition Repair, Statistics & Impala Metadata Sync
// ---------------------------------------------------------------------------

QString buildLakehouseDbaMsckRepairSql(DatabaseKind kind,
                                       const QString &tablePath,
                                       bool syncPartitions) {
    ensureSupportedLakehouseKind(kind);
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala) {
        return QStringLiteral("ALTER TABLE %1 RECOVER PARTITIONS;").arg(qTable);
    }
    if (syncPartitions && family == LakehouseDbaEngineFamily::Databricks) {
        return QStringLiteral("REPAIR TABLE %1 SYNC METADATA;").arg(qTable);
    }
    if (syncPartitions && family == LakehouseDbaEngineFamily::Hive) {
        return QStringLiteral("MSCK REPAIR TABLE %1 SYNC PARTITIONS;").arg(qTable);
    }
    return QStringLiteral("MSCK REPAIR TABLE %1;").arg(qTable);
}

QString buildLakehouseDbaAnalyzeTableSql(DatabaseKind kind,
                                         const QString &tablePath,
                                         bool forAllColumns) {
    ensureSupportedLakehouseKind(kind);
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, kind);
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
        return QStringLiteral("COMPUTE STATS %1;").arg(qTable);
    }
    if (forAllColumns) {
        return QStringLiteral("ANALYZE TABLE %1 COMPUTE STATISTICS FOR ALL COLUMNS;").arg(qTable);
    }
    return QStringLiteral("ANALYZE TABLE %1 COMPUTE STATISTICS;").arg(qTable);
}

QString buildLakehouseDbaImpalaInvalidateMetadataSql(const QString &tablePath) {
    const QString trimmed = tablePath.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("INVALIDATE METADATA;");
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(trimmed, DatabaseKind::Impala);
    return QStringLiteral("INVALIDATE METADATA %1;").arg(qTable);
}

QString buildLakehouseDbaImpalaRefreshTableSql(const QString &tablePath) {
    const QString qTable = quoteLakehouseDbaQualifiedTable(tablePath, DatabaseKind::Impala);
    return QStringLiteral("REFRESH %1;").arg(qTable);
}

// ---------------------------------------------------------------------------
// 4. Session Configuration, Compactions, Locks & Query Cancel Preview
// ---------------------------------------------------------------------------

QString buildLakehouseDbaShowConfSql(DatabaseKind kind, const QString &filterKey) {
    ensureSupportedLakehouseKind(kind);
    const QString cleanKey = validateConfFilter(filterKey);
    if (lakehouseDbaEngineFamily(kind) == LakehouseDbaEngineFamily::Impala) {
        return QStringLiteral("SET;");
    }
    if (cleanKey.isEmpty()) {
        return QStringLiteral("SET -v;");
    }
    return QStringLiteral("SET %1;").arg(cleanKey);
}

QString buildLakehouseDbaShowCompactionsSql(DatabaseKind kind, const QString &dbName) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala ||
        family == LakehouseDbaEngineFamily::Databricks) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 SHOW COMPACTIONS"))
                .arg(lakehouseDbaEngineLabel(kind))
                .toStdString());
    }
    const QString db = dbName.trimmed();
    if (db.isEmpty()) {
        return QStringLiteral("SHOW COMPACTIONS;");
    }
    return QStringLiteral("SHOW COMPACTIONS IN %1;")
        .arg(quoteLakehouseDbaIdentifier(db, kind, trText(QStringLiteral("数据库名"))));
}

QString buildLakehouseDbaShowLocksSql(DatabaseKind kind,
                                      const QString &tablePath,
                                      bool extended) {
    ensureSupportedLakehouseKind(kind);
    const LakehouseDbaEngineFamily family = lakehouseDbaEngineFamily(kind);
    if (family == LakehouseDbaEngineFamily::Impala ||
        family == LakehouseDbaEngineFamily::Databricks) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 SHOW LOCKS"))
                .arg(lakehouseDbaEngineLabel(kind))
                .toStdString());
    }
    const QString trimmed = tablePath.trimmed();
    if (trimmed.isEmpty()) {
        return extended ? QStringLiteral("SHOW LOCKS EXTENDED;") : QStringLiteral("SHOW LOCKS;");
    }
    const QString qTable = quoteLakehouseDbaQualifiedTable(trimmed, kind);
    return extended
               ? QStringLiteral("SHOW LOCKS %1 EXTENDED;").arg(qTable)
               : QStringLiteral("SHOW LOCKS %1;").arg(qTable);
}

QString buildLakehouseDbaCancelQueryPreview(DatabaseKind kind,
                                            const QString &queryId) {
    ensureSupportedLakehouseKind(kind);
    validateQueryId(queryId);
    const auto *spec = findLakehouseEngineSpec(kind);
    return spec && spec->buildCancelPreview ? spec->buildCancelPreview(queryId.trimmed()) : QString{};
}

QVector<LakehouseDbaConfEntry> parseLakehouseDbaConf(const QueryResult &result) {
    const int keyIdx = findColumnIndex(result, QStringList{
        QStringLiteral("key"), QStringLiteral("option"), QStringLiteral("set"), QStringLiteral("property")
    });
    const int valIdx = findColumnIndex(result, QStringList{
        QStringLiteral("value"), QStringLiteral("val")
    });
    const int meanIdx = findColumnIndex(result, QStringList{
        QStringLiteral("meaning"), QStringLiteral("description"), QStringLiteral("level")
    });

    QVector<LakehouseDbaConfEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaConfEntry e;
        if (keyIdx >= 0 && valIdx >= 0) {
            e.key = stringCell(row, keyIdx);
            e.value = stringCell(row, valIdx);
            e.meaning = (meanIdx >= 0) ? stringCell(row, meanIdx) : QString{};
        } else {
            const QString raw = stringCell(row, 0);
            const int eq = raw.indexOf(QLatin1Char('='));
            if (eq > 0) {
                e.key = raw.left(eq).trimmed();
                e.value = raw.mid(eq + 1);
            } else {
                e.key = raw;
                e.value = (int(row.size()) > 1) ? stringCell(row, 1) : QString{};
            }
            if (meanIdx >= 0)
                e.meaning = stringCell(row, meanIdx);
        }
        if (isLakehouseDbaSensitiveKey(e.key)) {
            e.value = QStringLiteral("<REDACTED>");
            e.redacted = true;
        } else {
            const QString masked = redactLakehouseDbaSecrets(e.value);
            if (masked != e.value) {
                e.value = masked;
                e.redacted = true;
            }
        }
        entries.append(e);
    }
    return entries;
}

QVector<LakehouseDbaCompactionEntry> parseLakehouseDbaCompactions(const QueryResult &result) {
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("compactionId"), QStringLiteral("id")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("dbname"), QStringLiteral("database")});
    const int tabIdx = findColumnIndex(result, QStringList{QStringLiteral("tabname"), QStringLiteral("table")});
    const int partIdx = findColumnIndex(result, QStringList{QStringLiteral("partname"), QStringLiteral("partition")});
    const int typeIdx = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int workerIdx = findColumnIndex(result, QStringList{QStringLiteral("workerid"), QStringLiteral("worker_id")});
    const int startIdx = findColumnIndex(result, QStringList{QStringLiteral("starttime"), QStringLiteral("start_time")});
    const int durIdx = findColumnIndex(result, QStringList{QStringLiteral("duration")});

    QVector<LakehouseDbaCompactionEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaCompactionEntry e;
        e.compactionId = stringCell(row, idIdx);
        e.dbname = stringCell(row, dbIdx);
        e.tabname = stringCell(row, tabIdx);
        e.partname = stringCell(row, partIdx);
        e.type = stringCell(row, typeIdx);
        e.state = stringCell(row, stateIdx);
        e.workerId = stringCell(row, workerIdx);
        e.startTime = stringCell(row, startIdx);
        e.duration = stringCell(row, durIdx);
        entries.append(e);
    }
    return entries;
}

QVector<LakehouseDbaLockEntry> parseLakehouseDbaLocks(const QueryResult &result) {
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("Lock ID"), QStringLiteral("lockid"), QStringLiteral("lock_id")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("Database"), QStringLiteral("database"), QStringLiteral("dbname")});
    const int tabIdx = findColumnIndex(result, QStringList{QStringLiteral("Table"), QStringLiteral("table"), QStringLiteral("tabname")});
    const int partIdx = findColumnIndex(result, QStringList{QStringLiteral("Partition"), QStringLiteral("partition"), QStringLiteral("partname")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("State"), QStringLiteral("state"), QStringLiteral("lock_state")});
    const int typeIdx = findColumnIndex(result, QStringList{QStringLiteral("Type"), QStringLiteral("type"), QStringLiteral("lock_type")});
    const int txnIdx = findColumnIndex(result, QStringList{QStringLiteral("Transaction ID"), QStringLiteral("txnid"), QStringLiteral("transaction_id")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("User"), QStringLiteral("user")});
    const int hostIdx = findColumnIndex(result, QStringList{QStringLiteral("Hostname"), QStringLiteral("host")});

    QVector<LakehouseDbaLockEntry> entries;
    entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        LakehouseDbaLockEntry e;
        if (idIdx < 0 && tabIdx < 0 && int(row.size()) >= 2) {
            e.table = stringCell(row, 0);
            e.lockType = stringCell(row, 1);
        } else {
            e.lockId = stringCell(row, idIdx);
            e.database = stringCell(row, dbIdx);
            e.table = stringCell(row, tabIdx);
            e.partition = stringCell(row, partIdx);
            e.lockState = stringCell(row, stateIdx);
            e.lockType = stringCell(row, typeIdx);
            e.transactionId = stringCell(row, txnIdx);
            e.user = stringCell(row, userIdx);
            e.host = stringCell(row, hostIdx);
        }
        entries.append(e);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeLakehouseDbaSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel,
                                   QueryLimits limits) {
    const QueryLimits bounded{
        clampLimit(limits.maxRows, 1, 500),
        std::max<qint64>(1024, std::min<qint64>(limits.maxBytes, 16 * 1024 * 1024)),
        clampLimit(limits.maxCellBytes, 256, 65536)
    };
    return runBoundedLakehouseQuery(profile, sql, cancel, bounded, nullptr);
}

QVector<LakehouseDbaCatalogEntry> fetchLakehouseDbaCatalogList(const ConnectionProfile &profile,
                                                               const QString &sql,
                                                               const QString &kindTag,
                                                               const Cancellation &cancel,
                                                               QString *errorOut) {
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaCatalogList(res, kindTag);
}

QVector<LakehouseDbaTableDescribeRow> fetchLakehouseDbaDescribeExtended(
    const ConnectionProfile &profile,
    const QString &tablePath,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaDescribeExtendedSql(profile.driver, tablePath);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaDescribeExtended(res);
}

QVector<LakehouseDbaPartitionEntry> fetchLakehouseDbaPartitions(
    const ConnectionProfile &profile,
    const QString &tablePath,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaShowPartitionsSql(profile.driver, tablePath);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaPartitions(res);
}

QVector<LakehouseDbaDeltaHistoryEntry> fetchLakehouseDbaDeltaHistory(
    const ConnectionProfile &profile,
    const QString &tablePath,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaDeltaHistorySql(profile.driver, tablePath, limit);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaDeltaHistory(res);
}

QVector<LakehouseDbaIcebergSnapshot> fetchLakehouseDbaIcebergSnapshots(
    const ConnectionProfile &profile,
    const QString &tablePath,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaIcebergSnapshotsSql(profile.driver, tablePath, limit);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaIcebergSnapshots(res);
}

QVector<LakehouseDbaConfEntry> fetchLakehouseDbaConf(
    const ConnectionProfile &profile,
    const QString &filterKey,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaShowConfSql(profile.driver, filterKey);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaConf(res);
}

QVector<LakehouseDbaCompactionEntry> fetchLakehouseDbaCompactions(
    const ConnectionProfile &profile,
    const QString &dbName,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaShowCompactionsSql(profile.driver, dbName);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaCompactions(res);
}

QVector<LakehouseDbaLockEntry> fetchLakehouseDbaLocks(
    const ConnectionProfile &profile,
    const QString &tablePath,
    bool extended,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildLakehouseDbaShowLocksSql(profile.driver, tablePath, extended);
    const QueryResult res = runBoundedLakehouseQuery(
        profile, sql, cancel, defaultLakehouseLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseLakehouseDbaLocks(res);
}

} // namespace quesail
