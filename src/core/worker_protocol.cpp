#include "quesail/worker_protocol.hpp"
#include "quesail/worker_migration_hooks.hpp"
#include "worker_web_sync_rpc.hpp"
#include "worker_protocol_ext.hpp"
#include "worker_sql_outline.hpp"
#include "worker_table_child_batch_rpc.hpp"
#include "worker_diagnose_unused.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/health_inspection.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_context.hpp"
#include "quesail/result_export.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/server_tools.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"
#include "quesail/table_ddl_comments.hpp"
#include "quesail/version.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

namespace quesail {
namespace {

constexpr int kMaxQueryRowsLimit = QueryLimits::kMaxRows;
constexpr qint64 kMaxQueryBytesLimit = 16 * 1024 * 1024;
constexpr int kMaxQueryCellBytesLimit = QueryLimits::kMaxCellBytes;
constexpr int kMaxScriptStatements = 200;
constexpr int kMaxSchemaNamespaces = 50;
constexpr int kMaxSchemaTables = 200;
constexpr int kMaxSlowSqlLimit = 500;
constexpr int kMaxConcurrentClients = 128;
constexpr int kMaxMetadataCacheEntries = 128;
constexpr int kMaxCatalogCacheEntries = 256;
constexpr int kMaxWarmTablesPayload = 400;

QJsonObject makeRpcErrorObject(const QJsonValue &id,
                               int code,
                               const QString &message,
                               const QJsonValue &data = QJsonValue()) {
    QJsonObject errObj{
        {QStringLiteral("code"), code},
        {QStringLiteral("message"), message},
    };
    if (!data.isUndefined() && !data.isNull())
        errObj.insert(QStringLiteral("data"), data);
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id.isUndefined() ? QJsonValue::Null : id},
        {QStringLiteral("error"), errObj},
    };
}

QJsonObject makeRpcSuccessObject(const QJsonValue &id, const QJsonValue &result) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id.isUndefined() ? QJsonValue::Null : id},
        {QStringLiteral("result"), result},
    };
}

bool isValidRpcId(const QJsonValue &id) {
    if (id.isString())
        return !id.toString().isEmpty();
    if (id.isDouble())
        return std::isfinite(id.toDouble());
    return false;
}

QJsonValue cellToJson(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::Bool:
        return QJsonValue(value.toBool());
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
        return QJsonValue(static_cast<qint64>(value.toLongLong()));
    case QMetaType::ULongLong: {
        const qulonglong raw = value.toULongLong();
        if (raw <= static_cast<qulonglong>(std::numeric_limits<qint64>::max()))
            return QJsonValue(static_cast<qint64>(raw));
        return QJsonValue(value.toString());
    }
    case QMetaType::Double:
    case QMetaType::Float: {
        const double number = value.toDouble();
        return std::isfinite(number) ? QJsonValue(number) : QJsonValue(value.toString());
    }
    case QMetaType::QByteArray:
        return QJsonValue(QString::fromLatin1(value.toByteArray().toBase64()));
    default:
        return QJsonValue::fromVariant(value);
    }
}

bool supportsSessionSchemaSwitch(DatabaseKind driver) {
    return driver == DatabaseKind::BigQuery ||
           driver == DatabaseKind::Iris ||
           isStreamingSql(driver) ||
           usesNativePostgres(driver) ||
           driver == DatabaseKind::DuckDb ||
           driver == DatabaseKind::Ignite2 ||
           driver == DatabaseKind::Ignite3 ||
           isCqlFamily(driver) ||
           driver == DatabaseKind::Dremio ||
           isTrinoFamily(driver) ||
           driver == DatabaseKind::Snowflake ||
           driver == DatabaseKind::DatabricksSql ||
           usesSparkObjectDialect(driver) ||
           isHiveThrift(driver) ||
           usesTranswarpWarehouse(driver) ||
           driver == DatabaseKind::Impala ||
           driver == DatabaseKind::Phoenix ||
           driver == DatabaseKind::Exasol ||
           driver == DatabaseKind::Vertica ||
           driver == DatabaseKind::Oscar ||
           usesPostgresCompatibleSql(driver) ||
           driver == DatabaseKind::Redshift ||
           usesJdbcCatalog(driver) ||
           driver == DatabaseKind::Dameng ||
           driver == DatabaseKind::SunDb ||
           driver == DatabaseKind::XuguDb ||
           usesOracleSql(driver) ||
           driver == DatabaseKind::YashanDb;
}

bool isReadOnlySqlStatement(const QString &sql, sql::Dialect dialect) {
    const QByteArray bytes = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), dialect);
    if (!lexed.diagnostics.empty())
        return false;

    static const QSet<QString> readHeads{
        QStringLiteral("SELECT"),   QStringLiteral("WITH"),   QStringLiteral("SHOW"),
        QStringLiteral("DESCRIBE"), QStringLiteral("DESC"),   QStringLiteral("EXPLAIN"),
        QStringLiteral("VALUES"),   QStringLiteral("TABLE"),
    };
    static const QSet<QString> forbiddenKeywords{
        QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),   QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),    QStringLiteral("UPSERT"),   QStringLiteral("REPLACE"),
        QStringLiteral("CREATE"),   QStringLiteral("ALTER"),    QStringLiteral("DROP"),
        QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"),   QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"),   QStringLiteral("CALL"),     QStringLiteral("EXEC"),
        QStringLiteral("EXECUTE"),  QStringLiteral("COPY"),     QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),   QStringLiteral("VACUUM"),   QStringLiteral("LOAD"),
        QStringLiteral("IMPORT"),   QStringLiteral("RESET"),    QStringLiteral("PURGE"),
        QStringLiteral("DISCARD"),  QStringLiteral("INTO"),     QStringLiteral("OUTFILE"),
        QStringLiteral("DUMPFILE"),
    };

    QString firstWord;
    bool hasEquals = false;
    for (const auto &token : lexed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(bytes.constData() + token.begin,
                                               static_cast<int>(token.end - token.begin));
        if (token.kind == sql::TokenKind::Symbol && text.contains(QLatin1Char('='))) {
            hasEquals = true;
            continue;
        }
        if (token.kind != sql::TokenKind::Word)
            continue;
        const QString upper = text.toUpper();
        if (firstWord.isEmpty())
            firstWord = upper;
        if (forbiddenKeywords.contains(upper))
            return false;
    }

    if (firstWord.isEmpty())
        return false;
    if (firstWord == QLatin1String("PRAGMA"))
        return !hasEquals;
    return readHeads.contains(firstWord);
}

QString inspectionCategoryKey(InspectionCategory category) {
    switch (category) {
    case InspectionCategory::Configuration:
        return QStringLiteral("configuration");
    case InspectionCategory::Performance:
        return QStringLiteral("performance");
    case InspectionCategory::LocksAndSessions:
        return QStringLiteral("locks_and_sessions");
    case InspectionCategory::StorageAndBloat:
        return QStringLiteral("storage_and_bloat");
    case InspectionCategory::SecurityCompliance:
        return QStringLiteral("security_compliance");
    }
    return QStringLiteral("configuration");
}

QString inspectionSeverityKey(InspectionSeverity severity) {
    switch (severity) {
    case InspectionSeverity::Pass:
        return QStringLiteral("pass");
    case InspectionSeverity::Info:
        return QStringLiteral("info");
    case InspectionSeverity::Warning:
        return QStringLiteral("warning");
    case InspectionSeverity::Critical:
        return QStringLiteral("critical");
    }
    return QStringLiteral("info");
}

QJsonObject serializeBlockingNode(const DbBlockingNode &node) {
    QJsonArray children;
    for (const auto &child : node.children)
        children.append(serializeBlockingNode(child));
    return QJsonObject{
        {QStringLiteral("sessionId"), node.sessionId},
        {QStringLiteral("waitResource"), node.waitResource},
        {QStringLiteral("waitType"), node.waitType},
        {QStringLiteral("waitMs"), static_cast<qint64>(node.waitMs)},
        {QStringLiteral("sqlText"), node.sqlText},
        {QStringLiteral("cycleDetected"), node.cycleDetected},
        {QStringLiteral("children"), children},
    };
}

bool isFastLaneMethod(const QString &method) {
    return method == QLatin1String("worker.ping") || method == QLatin1String("worker.schema") ||
           method == QLatin1String("worker.catalog") || method == QLatin1String("worker.table_detail") ||
           method == QLatin1String("worker.statement_template") || method == QLatin1String("worker.table_action_sql") ||
           method == QLatin1String("worker.table_ddl_preview") || method == QLatin1String("worker.object_source") ||
           method == QLatin1String("worker.diagnose_sql") || method == QLatin1String("worker.complete_sql") ||
           method == QLatin1String("worker.symbol_info") || method == QLatin1String("worker.optimize_sql") ||
           method == QLatin1String("worker.convert_sql") || method == QLatin1String("worker.warm_metadata") ||
           method == QLatin1String("worker.invalidate_metadata") || method == QLatin1String("worker.policy_check") ||
           method == QLatin1String("worker.rollback_plan") || method == QLatin1String("worker.format_sql") ||
           method == QLatin1String("worker.outline_sql") ||
           method == QLatin1String("worker.export_result") || method == QLatin1String("worker.server_ops_parse") ||
           method == QLatin1String("worker.cancel") || (workerMigrationRpcHook().isFastLane && workerMigrationRpcHook().isFastLane(method)) || isWebSyncFastLaneMethod(method);
}

bool isQueryLaneMethod(const QString &method) {
    return method == QLatin1String("worker.query") || method == QLatin1String("worker.table_data") ||
           method == QLatin1String("worker.data_commit") || method == QLatin1String("worker.explain") ||
           method == QLatin1String("worker.schema_compare") || method == QLatin1String("worker.data_compare") ||
           method == QLatin1String("worker.object_dependencies") || method == QLatin1String("worker.health_inspect") ||
           method == QLatin1String("worker.slow_sql") || method == QLatin1String("worker.db_monitor") ||
           method == QLatin1String("worker.kill_session") || method == QLatin1String("worker.table_child_batch") || (workerMigrationRpcHook().isQueryLane && workerMigrationRpcHook().isQueryLane(method)) || isWebSyncQueryLaneMethod(method);
}

QString catalogObjectHealthKey(CatalogObjectHealth health) {
    switch (health) {
    case CatalogObjectHealth::Normal:
        return QStringLiteral("normal");
    case CatalogObjectHealth::Warning:
        return QStringLiteral("warning");
    case CatalogObjectHealth::Invalid:
        return QStringLiteral("invalid");
    }
    return QStringLiteral("normal");
}

CatalogNode catalogNodeFromJson(const QJsonObject &obj,
                                const QString &defaultKind = QStringLiteral("connection")) {
    CatalogNode node;
    const QString kind = obj.value(QStringLiteral("kind")).toString().trimmed();
    node.kind = kind.isEmpty() ? defaultKind : kind;
    node.name = obj.value(QStringLiteral("name")).toString();
    node.database = obj.value(QStringLiteral("database")).toString();
    node.schema = obj.value(QStringLiteral("schema")).toString();
    node.object = obj.value(QStringLiteral("object")).toString();
    node.key = obj.value(QStringLiteral("key")).toString();
    node.detail = obj.value(QStringLiteral("detail")).toString();
    node.comment = obj.value(QStringLiteral("comment")).toString();
    node.expandable = obj.value(QStringLiteral("expandable")).toBool(true);
    if (obj.value(QStringLiteral("tableProperties")).isObject()) {
        node.tableProperties = obj.value(QStringLiteral("tableProperties")).toObject().toVariantMap();
    }
    return node;
}

QJsonObject catalogNodeToJson(const CatalogNode &n) {
    return QJsonObject{
        {QStringLiteral("kind"), n.kind},
        {QStringLiteral("name"), n.name},
        {QStringLiteral("database"), n.database},
        {QStringLiteral("schema"), n.schema},
        {QStringLiteral("object"), n.object},
        {QStringLiteral("key"), n.key},
        {QStringLiteral("detail"), n.detail},
        {QStringLiteral("comment"), n.comment},
        {QStringLiteral("expandable"), n.expandable},
        {QStringLiteral("health"), catalogObjectHealthKey(catalogObjectHealth(n))},
        {QStringLiteral("tableProperties"), QJsonObject::fromVariantMap(n.tableProperties)},
    };
}

QJsonArray tablePartitionsToJson(const QVector<TablePartitionInfo> &partitions) {
    QJsonArray arr;
    for (const auto &p : partitions) {
        arr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("partitioningType"), p.partitioningType},
            {QStringLiteral("subpartitioningType"), p.subpartitioningType},
            {QStringLiteral("highValue"), p.highValue},
            {QStringLiteral("tablespace"), p.tablespace},
            {QStringLiteral("numRows"), static_cast<qint64>(p.numRows)},
            {QStringLiteral("position"), p.position},
        });
    }
    return arr;
}

TableDefinition parseWorkerTableDefinition(const QJsonObject &obj,
                                           const ConnectionProfile &profile,
                                           const QJsonObject &fallbackParams,
                                           bool isBefore) {
    TableDefinition def = tableDefinitionFromJson(obj);
    if (obj.value(QStringLiteral("columns")).isArray()) {
        const QJsonArray rawCols = obj.value(QStringLiteral("columns")).toArray();
        int nextPkOrdinal = 0;
        for (int i = 0; i < def.columns.size() && i < rawCols.size(); ++i) {
            const QJsonObject co = rawCols.at(i).toObject();
            const int pkOrder = co.value(QStringLiteral("primaryKeyOrder")).toInt(0);
            if (pkOrder > 0) {
                def.columns[i].primaryKey = pkOrder;
                nextPkOrdinal = std::max(nextPkOrdinal, pkOrder);
            } else if (co.value(QStringLiteral("primaryKey")).isBool() &&
                       co.value(QStringLiteral("primaryKey")).toBool() &&
                       def.columns[i].primaryKey == 0) {
                def.columns[i].primaryKey = ++nextPkOrdinal;
            } else if (def.columns[i].primaryKey > 0) {
                nextPkOrdinal = std::max(nextPkOrdinal, def.columns[i].primaryKey);
            }
            if (def.columns[i].defaultExpression.isEmpty() && co.contains(QStringLiteral("defaultValue"))) {
                def.columns[i].defaultExpression = co.value(QStringLiteral("defaultValue")).toString();
            }
        }
    }
    if (def.objects.isEmpty()) {
        if (obj.value(QStringLiteral("indexes")).isArray()) {
            for (const auto &iv : obj.value(QStringLiteral("indexes")).toArray()) {
                const QJsonObject io = iv.toObject();
                TableObject to;
                to.kind = TableObjectKind::Index;
                to.name = io.value(QStringLiteral("name")).toString();
                to.originalName = io.value(QStringLiteral("originalName")).toString();
                to.unique = io.value(QStringLiteral("unique")).toBool(false);
                to.method = io.value(QStringLiteral("method")).toString();
                to.predicate = io.value(QStringLiteral("predicate")).toString();
                to.comment = io.value(QStringLiteral("comment")).toString();
                for (const auto &cv : io.value(QStringLiteral("columns")).toArray()) {
                    const QString cname = cv.toString().trimmed();
                    if (!cname.isEmpty())
                        to.columns.append(cname);
                }
                if (!to.name.isEmpty() || !to.columns.isEmpty())
                    def.objects.append(to);
            }
        }
        if (obj.value(QStringLiteral("foreignKeys")).isArray()) {
            for (const auto &fv : obj.value(QStringLiteral("foreignKeys")).toArray()) {
                const QJsonObject fo = fv.toObject();
                TableObject to;
                to.kind = TableObjectKind::ForeignKey;
                to.name = fo.value(QStringLiteral("name")).toString();
                to.referenceSchema = fo.value(QStringLiteral("refSchema")).toString();
                to.referenceTable = fo.value(QStringLiteral("refTable")).toString();
                to.onDelete = fo.value(QStringLiteral("onDelete")).toString();
                if (to.onDelete.isEmpty())
                    to.onDelete = QStringLiteral("NO ACTION");
                to.onUpdate = fo.value(QStringLiteral("onUpdate")).toString();
                if (to.onUpdate.isEmpty())
                    to.onUpdate = QStringLiteral("NO ACTION");
                for (const auto &cv : fo.value(QStringLiteral("columns")).toArray()) {
                    const QString cname = cv.toString().trimmed();
                    if (!cname.isEmpty())
                        to.columns.append(cname);
                }
                for (const auto &cv : fo.value(QStringLiteral("refColumns")).toArray()) {
                    const QString cname = cv.toString().trimmed();
                    if (!cname.isEmpty())
                        to.referenceColumns.append(cname);
                }
                if (!to.referenceTable.isEmpty())
                    def.objects.append(to);
            }
        }
        if (obj.value(QStringLiteral("constraints")).isArray()) {
            for (const auto &cv : obj.value(QStringLiteral("constraints")).toArray()) {
                const QJsonObject co = cv.toObject();
                const QString kindStr = co.value(QStringLiteral("kind")).toString().trimmed().toUpper();
                if (kindStr.contains(QStringLiteral("PRIMARY")))
                    continue;
                const QString expr = co.value(QStringLiteral("definition")).toString().trimmed();
                if (expr.isEmpty())
                    continue;
                TableObject to;
                to.kind = TableObjectKind::Check;
                to.name = co.value(QStringLiteral("name")).toString();
                to.expression = expr;
                to.enabled = co.value(QStringLiteral("enabled")).toBool(true);
                def.objects.append(to);
            }
        }
    }
    if (obj.contains(QStringLiteral("exists"))) {
        def.exists = obj.value(QStringLiteral("exists")).toBool();
    } else if (isBefore) {
        def.exists = !def.columns.isEmpty();
    }

    if (obj.value(QStringLiteral("node")).isObject()) {
        def.node = catalogNodeFromJson(obj.value(QStringLiteral("node")).toObject(), QStringLiteral("table"));
    }

    if (def.node.kind.isEmpty())
        def.node.kind = QStringLiteral("table");
    if (obj.contains(QStringLiteral("kind")) && !obj.value(QStringLiteral("kind")).toString().trimmed().isEmpty()) {
        def.node.kind = obj.value(QStringLiteral("kind")).toString().trimmed();
    } else if (def.node.kind == QLatin1String("table") &&
               !fallbackParams.value(QStringLiteral("kind")).toString().trimmed().isEmpty()) {
        def.node.kind = fallbackParams.value(QStringLiteral("kind")).toString().trimmed();
    }

    if (def.node.database.isEmpty()) {
        def.node.database = obj.value(QStringLiteral("database")).toString();
        if (def.node.database.isEmpty())
            def.node.database = fallbackParams.value(QStringLiteral("database")).toString();
        if (def.node.database.isEmpty())
            def.node.database = profile.database;
    }
    if (def.node.schema.isEmpty()) {
        def.node.schema = obj.value(QStringLiteral("schema")).toString().trimmed();
        if (def.node.schema.isEmpty())
            def.node.schema = fallbackParams.value(QStringLiteral("schema")).toString().trimmed();
    }
    if (def.node.object.isEmpty()) {
        def.node.object = obj.value(QStringLiteral("object")).toString().trimmed();
        if (def.node.object.isEmpty())
            def.node.object = obj.value(QStringLiteral("table")).toString().trimmed();
        if (def.node.object.isEmpty())
            def.node.object = obj.value(QStringLiteral("name")).toString().trimmed();
        if (def.node.object.isEmpty())
            def.node.object = fallbackParams.value(QStringLiteral("table")).toString().trimmed();
    }
    if (def.node.name.isEmpty())
        def.node.name = def.node.object;
    if (def.node.object.isEmpty())
        def.node.object = def.node.name;

    if (obj.value(QStringLiteral("partitions")).isArray()) {
        for (const auto &pv : obj.value(QStringLiteral("partitions")).toArray()) {
            const QJsonObject po = pv.toObject();
            TablePartitionInfo pi;
            pi.name = po.value(QStringLiteral("name")).toString();
            pi.partitioningType = po.value(QStringLiteral("partitioningType")).toString();
            pi.subpartitioningType = po.value(QStringLiteral("subpartitioningType")).toString();
            pi.highValue = po.value(QStringLiteral("highValue")).toString();
            pi.tablespace = po.value(QStringLiteral("tablespace")).toString();
            pi.numRows = static_cast<qint64>(po.value(QStringLiteral("numRows")).toDouble(-1.0));
            pi.position = po.value(QStringLiteral("position")).toInt(0);
            def.partitions.append(pi);
        }
    }
    return def;
}

QPair<QStringList, QString> formatSqlStatementsAndPreview(const QStringList &rawStatements) {
    QStringList cleaned;
    QStringList previewParts;
    for (const QString &raw : rawStatements) {
        QString s = raw.trimmed();
        if (s.isEmpty())
            continue;
        cleaned.append(s);
        while (s.endsWith(QLatin1Char(';')))
            s.chop(1);
        s = s.trimmed();
        if (!s.isEmpty())
            previewParts.append(s + QLatin1Char(';'));
    }
    return {cleaned, previewParts.join(QLatin1Char('\n'))};
}

void serializeQueryRowsAndTypes(const QueryResult &res, QStringList &alignedTypesOut, QJsonArray &jsonRowsOut) {
    alignedTypesOut = res.columnTypes;
    while (alignedTypesOut.size() < res.columns.size())
        alignedTypesOut.append(QString());

    jsonRowsOut = QJsonArray();
    for (const auto &row : res.rows) {
        QJsonArray cells;
        for (const auto &cell : row)
            cells.append(cellToJson(cell));
        jsonRowsOut.append(cells);
    }
}

struct Utf8LineIndex {
    QByteArray bytes;
    std::vector<std::size_t> lineStarts{0};

    explicit Utf8LineIndex(QByteArray utf8) : bytes(std::move(utf8)) {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (bytes.at(static_cast<int>(i)) == '\r') {
                if (i + 1 < n && bytes.at(static_cast<int>(i + 1)) == '\n')
                    ++i;
                lineStarts.push_back(i + 1);
            } else if (bytes.at(static_cast<int>(i)) == '\n') {
                lineStarts.push_back(i + 1);
            }
        }
    }

    QPair<int, int> lineAndColumn(std::size_t offset) const {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        offset = std::min(offset, n);
        const auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
        const int line = static_cast<int>(it - lineStarts.begin());
        const std::size_t lineStart = lineStarts[static_cast<std::size_t>(line - 1)];
        const int utf16Col = 1 + QString::fromUtf8(
            bytes.constData() + lineStart,
            static_cast<int>(offset - lineStart)).size();
        return {line, utf16Col};
    }
};

int utf8OffsetToUtf16(const QByteArray &utf8, std::size_t offset) {
    const std::size_t clamped = std::min<std::size_t>(offset, static_cast<std::size_t>(utf8.size()));
    return static_cast<int>(
        QString::fromUtf8(utf8.constData(), static_cast<int>(clamped)).size());
}

bool containsDdlKeyword(const QString &sqlText) {
    const QString up = QLatin1Char(' ') + sqlText.simplified().toUpper() + QLatin1Char(' ');
    return up.contains(QLatin1String(" CREATE ")) ||
           up.contains(QLatin1String(" ALTER ")) ||
           up.contains(QLatin1String(" DROP ")) ||
           up.contains(QLatin1String(" TRUNCATE ")) ||
           up.contains(QLatin1String(" RENAME "));
}

QJsonObject buildMetadataTablesSummary(const MetadataSnapshot &snapshot,
                                       int *tableCountOut = nullptr,
                                       int *routineCountOut = nullptr,
                                       const QString &preferredSchema = {}) {
    QJsonObject tablesJson;
    QSet<QString> preferredUnqualified;
    const QString prefSch = preferredSchema.trimmed();
    int tables = 0, routines = 0;
    for (const auto &obj : snapshot.objects) {
        const QString kind = obj.kind.trimmed().toLower();
        if (kind == QLatin1String("function") || kind == QLatin1String("procedure") || kind == QLatin1String("package")) {
            ++routines;
            continue;
        }
        if (kind != QLatin1String("table") && kind != QLatin1String("view") &&
            kind != QLatin1String("materializedview") && kind != QLatin1String("materialized_view")) continue;
        ++tables;
        if (tables > kMaxWarmTablesPayload || obj.name.isEmpty()) continue;
        QJsonArray colsJson;
        for (const auto &col : obj.columns) { if (!col.name.isEmpty()) colsJson.append(col.name); }
        const bool isPreferred = !prefSch.isEmpty() && obj.schema.compare(prefSch, Qt::CaseInsensitive) == 0;
        if (!obj.schema.isEmpty()) tablesJson.insert(obj.schema + QLatin1Char('.') + obj.name, colsJson);
        const bool hadUnq = tablesJson.contains(obj.name);
        if (isPreferred || (!preferredUnqualified.contains(obj.name) && (!hadUnq || colsJson.size() > tablesJson.value(obj.name).toArray().size()))) {
            tablesJson.insert(obj.name, colsJson);
            if (isPreferred) preferredUnqualified.insert(obj.name);
        }
    }
    if (tableCountOut) *tableCountOut = tables;
    if (routineCountOut) *routineCountOut = routines;
    return tablesJson;
}

QString compilerDiagnosticCodeKey(sql::compiler::DiagnosticCode code) {
    using DC = sql::compiler::DiagnosticCode;
    switch (code) {
    case DC::InvalidEncoding: return QStringLiteral("invalid_encoding");
    case DC::LexicalError: return QStringLiteral("lexical_error");
    case DC::ExpectedToken: return QStringLiteral("expected_token");
    case DC::UnsupportedSyntax: return QStringLiteral("unsupported_syntax");
    case DC::ResourceLimit: return QStringLiteral("resource_limit");
    case DC::DuplicateAlias: return QStringLiteral("duplicate_alias");
    case DC::UnknownTable: return QStringLiteral("unknown_table");
    case DC::UnknownColumn: return QStringLiteral("unknown_column");
    case DC::AmbiguousColumn: return QStringLiteral("ambiguous_column");
    case DC::InvalidQueryShape: return QStringLiteral("invalid_query_shape");
    case DC::Stopped: return QStringLiteral("stopped");
    case DC::UnknownRoutine: return QStringLiteral("unknown_routine");
    case DC::RoutineArgumentCount: return QStringLiteral("routine_argument_count");
    case DC::RoutineArgumentName: return QStringLiteral("routine_argument_name");
    case DC::CursorRuntime: return QStringLiteral("cursor_runtime");
    case DC::PreparedRuntime: return QStringLiteral("prepared_runtime");
    case DC::UnsupportedVersion: return QStringLiteral("unsupported_version");
    case DC::DynamicSqlRuntime: return QStringLiteral("dynamic_sql_runtime");
    case DC::UnknownParameter: return QStringLiteral("unknown_parameter");
    }
    return QStringLiteral("diagnostic");
}

QString compilerDiagnosticSeverityKey(sql::compiler::DiagnosticCode code) {
    using DC = sql::compiler::DiagnosticCode;
    switch (code) {
    case DC::UnsupportedSyntax:
    case DC::ResourceLimit:
    case DC::Stopped:
    case DC::CursorRuntime:
    case DC::PreparedRuntime:
    case DC::DynamicSqlRuntime:
        return QStringLiteral("warning");
    default:
        return QStringLiteral("error");
    }
}

QJsonArray mapCompilerDiagnosticsJson(const Utf8LineIndex &lineIndex,
                                      const std::vector<sql::compiler::Diagnostic> &diags,
                                      std::size_t baseOffset = 0) {
    QJsonArray arr;
    for (const auto &diag : diags) {
        const std::size_t startOff = baseOffset + diag.range.begin;
        const std::size_t endOff = baseOffset + std::max(diag.range.begin, diag.range.end);
        const auto [startLine, startCol] = lineIndex.lineAndColumn(startOff);
        const auto [endLine, endCol] = lineIndex.lineAndColumn(endOff);
        arr.append(QJsonObject{
            {QStringLiteral("severity"), compilerDiagnosticSeverityKey(diag.code)},
            {QStringLiteral("line"), startLine},
            {QStringLiteral("column"), startCol},
            {QStringLiteral("endLine"), endLine},
            {QStringLiteral("endColumn"), endCol},
            {QStringLiteral("message"), QString::fromStdString(diag.message)},
            {QStringLiteral("code"), compilerDiagnosticCodeKey(diag.code)},
        });
    }
    return arr;
}

struct SymbolLexToken {
    sql::TokenKind kind = sql::TokenKind::Word;
    std::size_t begin = 0;
    std::size_t end = 0;
    QString raw;
    QString text;
};

QString unquoteSqlIdentifierToken(const QString &raw) {
    if (raw.size() >= 2) {
        if (raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (raw.startsWith(QLatin1Char('`')) && raw.endsWith(QLatin1Char('`'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (raw.startsWith(QLatin1Char('[')) && raw.endsWith(QLatin1Char(']'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return raw;
}

bool isSymbolIdentToken(const SymbolLexToken &tok) {
    return tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier;
}

bool isSymbolDotToken(const SymbolLexToken &tok) {
    return tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(".");
}

std::vector<SymbolLexToken> tokenizeSqlForSymbols(const QByteArray &sqlBytes, sql::Dialect dialect) {
    std::vector<SymbolLexToken> out;
    const std::string_view src(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const sql::LexResult lexed = sql::lex(src, dialect);
    out.reserve(lexed.tokens.size());
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.begin > tok.end || tok.end > src.size())
            continue;
        const QString raw = QString::fromUtf8(
            sqlBytes.constData() + tok.begin,
            static_cast<int>(tok.end - tok.begin));
        QString text = (tok.kind == sql::TokenKind::Identifier)
            ? unquoteSqlIdentifierToken(raw)
            : raw;
        out.push_back(SymbolLexToken{tok.kind, tok.begin, tok.end, raw, std::move(text)});
    }
    return out;
}

QStringList extractSymbolChainAtCursor(const std::vector<SymbolLexToken> &tokens,
                                       std::size_t utf8Cursor,
                                       const QByteArray &sqlBytes,
                                       int &fromUtf16Out,
                                       int &toUtf16Out) {
    std::size_t hit = tokens.size();
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (!isSymbolIdentToken(tokens[i]))
            continue;
        if (tokens[i].begin <= utf8Cursor && utf8Cursor <= tokens[i].end) {
            hit = i;
            if (utf8Cursor > tokens[i].begin && utf8Cursor < tokens[i].end)
                break;
        }
    }
    if (hit >= tokens.size())
        return {};

    std::size_t first = hit;
    std::size_t last = hit;
    while (first >= 2 && isSymbolDotToken(tokens[first - 1]) && isSymbolIdentToken(tokens[first - 2]))
        first -= 2;
    while (last + 2 < tokens.size() && isSymbolDotToken(tokens[last + 1]) && isSymbolIdentToken(tokens[last + 2]))
        last += 2;

    QStringList parts;
    for (std::size_t k = first; k <= last; k += 2) {
        if (!tokens[k].text.isEmpty())
            parts.append(tokens[k].text);
    }
    if (parts.isEmpty())
        return {};

    fromUtf16Out = utf8OffsetToUtf16(sqlBytes, tokens[first].begin);
    toUtf16Out = utf8OffsetToUtf16(sqlBytes, tokens[last].end);
    return parts;
}

bool isSqlAliasStopKeyword(const QString &upperWord) {
    static const QSet<QString> kStopKeywords{
        QStringLiteral("AS"), QStringLiteral("ON"), QStringLiteral("USING"),
        QStringLiteral("WHERE"), QStringLiteral("GROUP"), QStringLiteral("ORDER"),
        QStringLiteral("HAVING"), QStringLiteral("LIMIT"), QStringLiteral("OFFSET"),
        QStringLiteral("FETCH"), QStringLiteral("FOR"), QStringLiteral("LOCK"),
        QStringLiteral("UNION"), QStringLiteral("INTERSECT"), QStringLiteral("EXCEPT"),
        QStringLiteral("MINUS"), QStringLiteral("JOIN"), QStringLiteral("INNER"),
        QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("FULL"),
        QStringLiteral("CROSS"), QStringLiteral("NATURAL"), QStringLiteral("OUTER"),
        QStringLiteral("APPLY"), QStringLiteral("SET"), QStringLiteral("VALUES"),
        QStringLiteral("SELECT"), QStringLiteral("FROM"), QStringLiteral("INTO"),
        QStringLiteral("RETURNING"), QStringLiteral("WINDOW"), QStringLiteral("QUALIFY"),
        QStringLiteral("PREWHERE"), QStringLiteral("CONNECT"), QStringLiteral("START"),
        QStringLiteral("WITH"), QStringLiteral("PIVOT"), QStringLiteral("UNPIVOT"),
        QStringLiteral("TABLESAMPLE"), QStringLiteral("WHEN"), QStringLiteral("THEN"),
        QStringLiteral("ELSE"), QStringLiteral("END"), QStringLiteral("AND"),
        QStringLiteral("OR"), QStringLiteral("NOT"), QStringLiteral("IS"),
        QStringLiteral("NULL"), QStringLiteral("IN"), QStringLiteral("EXISTS"),
        QStringLiteral("BETWEEN"), QStringLiteral("LIKE"), QStringLiteral("ILIKE"),
    };
    return kStopKeywords.contains(upperWord);
}

void extractSqlTableBindings(const std::vector<SymbolLexToken> &allTokens,
                             const std::vector<sql::StatementSpan> &spans,
                             std::size_t utf8Cursor,
                             QVector<QPair<QString, QString>> &referencedTablesOut,
                             QHash<QString, QPair<QString, QString>> &explicitAliasesOut,
                             QHash<QString, QPair<QString, QString>> &tableNamesOut) {
    std::size_t stmtBegin = 0;
    std::size_t stmtEnd = std::numeric_limits<std::size_t>::max();
    for (const auto &span : spans) {
        if (utf8Cursor >= span.begin && utf8Cursor <= span.end) {
            stmtBegin = span.begin;
            stmtEnd = span.end;
            break;
        }
    }

    std::vector<const SymbolLexToken *> tokens;
    tokens.reserve(allTokens.size());
    for (const auto &tok : allTokens) {
        if (tok.begin >= stmtBegin && tok.end <= stmtEnd)
            tokens.push_back(&tok);
    }

    const auto parseTableAndAlias = [&](std::size_t &idx) {
        if (idx >= tokens.size() || !isSymbolIdentToken(*tokens[idx]))
            return;

        QStringList nameParts;
        nameParts.append(tokens[idx]->text);
        ++idx;
        while (idx + 1 < tokens.size() &&
               isSymbolDotToken(*tokens[idx]) &&
               isSymbolIdentToken(*tokens[idx + 1]) &&
               nameParts.size() < 3) {
            nameParts.append(tokens[idx + 1]->text);
            idx += 2;
        }

        QString sch;
        QString tbl;
        if (nameParts.size() == 1) {
            tbl = nameParts[0];
        } else if (nameParts.size() == 2) {
            sch = nameParts[0];
            tbl = nameParts[1];
        } else {
            sch = nameParts[1];
            tbl = nameParts[2];
        }

        const QPair<QString, QString> ref{sch, tbl};
        referencedTablesOut.append(ref);
        const QString tblKey = tbl.toLower();
        if (!tableNamesOut.contains(tblKey))
            tableNamesOut.insert(tblKey, ref);

        if (idx < tokens.size() &&
            tokens[idx]->kind == sql::TokenKind::Word &&
            tokens[idx]->text.compare(QLatin1String("AS"), Qt::CaseInsensitive) == 0) {
            if (idx + 1 < tokens.size() && isSymbolIdentToken(*tokens[idx + 1])) {
                explicitAliasesOut.insert(tokens[idx + 1]->text.toLower(), ref);
                idx += 2;
            }
        } else if (idx < tokens.size() && isSymbolIdentToken(*tokens[idx])) {
            const bool isKw = (tokens[idx]->kind == sql::TokenKind::Word) &&
                isSqlAliasStopKeyword(tokens[idx]->text.toUpper());
            if (!isKw) {
                explicitAliasesOut.insert(tokens[idx]->text.toLower(), ref);
                ++idx;
            }
        }
    };

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i]->kind != sql::TokenKind::Word)
            continue;
        const QString kw = tokens[i]->text.toUpper();
        const bool isFrom = (kw == QLatin1String("FROM"));
        const bool isTableIntro = isFrom ||
            kw == QLatin1String("JOIN") ||
            kw == QLatin1String("UPDATE") ||
            kw == QLatin1String("INTO");
        if (!isTableIntro)
            continue;

        std::size_t j = i + 1;
        parseTableAndAlias(j);
        while (isFrom && j < tokens.size() &&
               tokens[j]->kind == sql::TokenKind::Symbol &&
               tokens[j]->raw == QLatin1String(",")) {
            ++j;
            parseTableAndAlias(j);
        }
        if (j > i + 1)
            i = j - 1;
    }
}

QString normalizeSymbolRelationKind(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    if (k == QLatin1String("table"))
        return QStringLiteral("table");
    if (k == QLatin1String("view"))
        return QStringLiteral("view");
    if (k == QLatin1String("materializedview") || k == QLatin1String("materialized_view"))
        return QStringLiteral("materializedView");
    return {};
}

bool isSymbolRoutineKind(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    return k == QLatin1String("function") ||
           k == QLatin1String("procedure") ||
           k == QLatin1String("package") ||
           k == QLatin1String("package_function") ||
           k == QLatin1String("package_procedure");
}

QJsonObject makeNotFoundSymbolInfoJson(int cursorUtf16) {
    return QJsonObject{
        {QStringLiteral("found"), false},
        {QStringLiteral("kind"), QString()},
        {QStringLiteral("schema"), QString()},
        {QStringLiteral("name"), QString()},
        {QStringLiteral("tableName"), QString()},
        {QStringLiteral("detail"), QString()},
        {QStringLiteral("comment"), QString()},
        {QStringLiteral("columns"), QJsonArray{}},
        {QStringLiteral("signature"), QString()},
        {QStringLiteral("targetKind"), QString()},
        {QStringLiteral("from"), cursorUtf16},
        {QStringLiteral("to"), cursorUtf16},
    };
}

bool parseDataFilterOp(const QString &raw, DataFilter &out) {
    const QString key = raw.trimmed().toLower();
    if (key == QLatin1String("=") || key == QLatin1String("eq") ||
        key == QLatin1String("equal") || key == QLatin1String("equals")) {
        out = DataFilter::Equal;
        return true;
    }
    if (key == QLatin1String("<>") || key == QLatin1String("!=") ||
        key == QLatin1String("ne") || key == QLatin1String("neq") ||
        key == QLatin1String("not_equal") || key == QLatin1String("notequal")) {
        out = DataFilter::NotEqual;
        return true;
    }
    if (key == QLatin1String("contains") || key == QLatin1String("like")) {
        out = DataFilter::Contains;
        return true;
    }
    if (key == QLatin1String("starts_with") || key == QLatin1String("startswith")) {
        out = DataFilter::StartsWith;
        return true;
    }
    if (key == QLatin1String("<") || key == QLatin1String("lt") || key == QLatin1String("less")) {
        out = DataFilter::Less;
        return true;
    }
    if (key == QLatin1String(">") || key == QLatin1String("gt") || key == QLatin1String("greater")) {
        out = DataFilter::Greater;
        return true;
    }
    if (key == QLatin1String("<=") || key == QLatin1String("le") || key == QLatin1String("lte") ||
        key == QLatin1String("at_most") || key == QLatin1String("atmost")) {
        out = DataFilter::AtMost;
        return true;
    }
    if (key == QLatin1String(">=") || key == QLatin1String("ge") || key == QLatin1String("gte") ||
        key == QLatin1String("at_least") || key == QLatin1String("atleast")) {
        out = DataFilter::AtLeast;
        return true;
    }
    if (key == QLatin1String("is_null") || key == QLatin1String("isnull") || key == QLatin1String("null")) {
        out = DataFilter::IsNull;
        return true;
    }
    if (key == QLatin1String("is_not_null") || key == QLatin1String("isnotnull") ||
        key == QLatin1String("not_null") || key == QLatin1String("notnull")) {
        out = DataFilter::IsNotNull;
        return true;
    }
    return false;
}

int resolveTableColumnIndex(const TableDefinition &def, const QString &name) {
    for (int i = 0; i < def.columns.size(); ++i) {
        if (def.columns.at(i).name == name)
            return i;
    }
    for (int i = 0; i < def.columns.size(); ++i) {
        if (def.columns.at(i).name.compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QString formatCellLiteralSql(DatabaseKind kind, const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray)
        return formatBinarySqlLiteral(value.toByteArray(), kind);
    return formatDataEditCellRhsSql(kind, CellEditValueSpec{value, false});
}

QString buildPreviewWhereClause(const ConnectionProfile &profile,
                                const TableDefinition &tableDef,
                                const QVector<QVariant> &original) {
    const DatabaseKind kind = profile.driver;
    QVector<int> keyIndices = primaryKeyColumns(tableDef);
    if (keyIndices.isEmpty()) {
        for (int i = 0; i < tableDef.columns.size(); ++i)
            keyIndices.append(i);
    }
    QStringList predicates;
    for (int idx : keyIndices) {
        if (idx < 0 || idx >= tableDef.columns.size())
            continue;
        const QString colSql = quoteIdentifier(tableDef.columns.at(idx).name, kind);
        const QVariant val = idx < original.size() ? original.at(idx) : QVariant();
        if (!val.isValid() || val.isNull()) {
            predicates.append(colSql + QStringLiteral(" IS NULL"));
        } else {
            predicates.append(colSql + QStringLiteral(" = ") + formatCellLiteralSql(kind, val));
        }
    }
    return predicates.join(QStringLiteral(" AND "));
}

QStringList buildDataCommitPreviewStatements(const ConnectionProfile &profile,
                                             const TableDefinition &tableDef,
                                             const QVector<DataRowChange> &changes) {
    const DatabaseKind kind = profile.driver;
    const QString qualifiedTable = tableQualifiedName(profile, tableDef.node);
    QStringList out;

    for (const auto &change : changes) {
        if (change.state == DataRowState::Clean)
            continue;

        QList<int> touched = change.touched.values();
        std::sort(touched.begin(), touched.end());

        if (change.state == DataRowState::Inserted) {
            QStringList cols;
            QStringList vals;
            for (int idx : touched) {
                if (idx < 0 || idx >= tableDef.columns.size())
                    continue;
                cols.append(quoteIdentifier(tableDef.columns.at(idx).name, kind));
                const QVariant val = idx < change.values.size() ? change.values.at(idx) : QVariant();
                vals.append(formatCellLiteralSql(kind, val));
            }
            if (cols.isEmpty()) {
                out.append(QStringLiteral("INSERT INTO ") + qualifiedTable +
                           (isMySqlFamily(kind) ? QStringLiteral(" () VALUES ()") : QStringLiteral(" DEFAULT VALUES")));
            } else {
                out.append(QStringLiteral("INSERT INTO ") + qualifiedTable + QStringLiteral(" (") +
                           cols.join(QStringLiteral(", ")) + QStringLiteral(") VALUES (") +
                           vals.join(QStringLiteral(", ")) + QStringLiteral(")"));
            }
        } else if (change.state == DataRowState::Modified) {
            QStringList assignments;
            for (int idx : touched) {
                if (idx < 0 || idx >= tableDef.columns.size())
                    continue;
                const QString colSql = quoteIdentifier(tableDef.columns.at(idx).name, kind);
                if (change.defaulted.contains(idx)) {
                    assignments.append(colSql + QStringLiteral(" = DEFAULT"));
                } else {
                    const QVariant val = idx < change.values.size() ? change.values.at(idx) : QVariant();
                    assignments.append(colSql + QStringLiteral(" = ") + formatCellLiteralSql(kind, val));
                }
            }
            if (assignments.isEmpty())
                continue;
            const QString whereSql = buildPreviewWhereClause(profile, tableDef, change.original);
            QString stmt = QStringLiteral("UPDATE ") + qualifiedTable + QStringLiteral(" SET ") +
                           assignments.join(QStringLiteral(", "));
            if (!whereSql.isEmpty())
                stmt += QStringLiteral(" WHERE ") + whereSql;
            out.append(stmt);
        } else if (change.state == DataRowState::Deleted) {
            const QString whereSql = buildPreviewWhereClause(profile, tableDef, change.original);
            QString stmt = QStringLiteral("DELETE FROM ") + qualifiedTable;
            if (!whereSql.isEmpty())
                stmt += QStringLiteral(" WHERE ") + whereSql;
            out.append(stmt);
        }
    }
    return out;
}

QByteArray computeProfileFingerprint(const ConnectionProfile &profile) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto addStr = [&hash](const QString &s) {
        const QByteArray utf8 = s.toUtf8();
        const quint32 len = static_cast<quint32>(utf8.size());
        hash.addData(QByteArray::fromRawData(reinterpret_cast<const char *>(&len), sizeof(len)));
        hash.addData(utf8);
    };
    addStr(databaseKindKey(profile.driver));
    addStr(profile.host);
    addStr(QString::number(profile.port));
    addStr(profile.database);
    addStr(profile.user);
    addStr(profile.password);
    addStr(profile.tls ? QStringLiteral("1") : QStringLiteral("0"));
    addStr(QString::number(static_cast<int>(profile.ssl.verification)));
    addStr(profile.readOnly ? QStringLiteral("1") : QStringLiteral("0"));
    addStr(QJsonDocument(connectionOptionsJson(profile)).toJson(QJsonDocument::Compact));
    return hash.result();
}

struct SessionPoolKey {
    QString tenantUserId;
    QString connectionId;
    QString database;
    bool readOnly = false;
    QString schema;

    bool operator==(const SessionPoolKey &other) const {
        return tenantUserId == other.tenantUserId &&
               connectionId == other.connectionId &&
               database == other.database &&
               readOnly == other.readOnly &&
               schema == other.schema;
    }
};

struct PooledSessionEntry {
    SessionPoolKey key;
    QByteArray fingerprint;
    std::unique_ptr<Database> db;
    qint64 lastUsedMs = 0;
    bool inUse = false;
};

class DatabaseSessionPool {
public:
    DatabaseSessionPool(int maxConnections, qint64 idleTimeoutMs)
        : maxConnections_(std::max(1, maxConnections)),
          idleTimeoutMs_(std::max<qint64>(1000, idleTimeoutMs)) {}

    ~DatabaseSessionPool() {
        clear();
    }

    class Lease {
    public:
        Lease() = default;
        Lease(DatabaseSessionPool *pool, std::shared_ptr<PooledSessionEntry> entry)
            : pool_(pool), entry_(std::move(entry)) {}
        explicit Lease(std::unique_ptr<Database> transient)
            : transient_(std::move(transient)) {}

        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : pool_(other.pool_),
              entry_(std::move(other.entry_)),
              transient_(std::move(other.transient_)),
              invalidated_(other.invalidated_) {
            other.pool_ = nullptr;
        }
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                pool_ = other.pool_;
                entry_ = std::move(other.entry_);
                transient_ = std::move(other.transient_);
                invalidated_ = other.invalidated_;
                other.pool_ = nullptr;
            }
            return *this;
        }

        ~Lease() {
            release();
        }

        Database *get() const {
            if (transient_)
                return transient_.get();
            return entry_ ? entry_->db.get() : nullptr;
        }

        Database *operator->() const { return get(); }
        Database &operator*() const { return *get(); }

        void invalidate() { invalidated_ = true; }

        void release() {
            if (transient_) {
                transient_.reset();
                return;
            }
            if (pool_ && entry_) {
                pool_->releaseEntry(entry_, invalidated_);
                entry_.reset();
                pool_ = nullptr;
            }
        }

    private:
        DatabaseSessionPool *pool_ = nullptr;
        std::shared_ptr<PooledSessionEntry> entry_;
        std::unique_ptr<Database> transient_;
        bool invalidated_ = false;
    };

    Lease acquire(const SessionPoolKey &key,
                  const ConnectionProfile &profile,
                  bool ticketExec) {
        if (ticketExec) {
            return Lease(connectDatabase(profile));
        }

        const QByteArray fingerprint = computeProfileFingerprint(profile);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        std::shared_ptr<PooledSessionEntry> candidate;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, idleTimeoutMs_, evicted);

            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                const auto &entry = *it;
                if (!entry->inUse && entry->key == key) {
                    if (entry->fingerprint == fingerprint && entry->db && entry->db->healthy()) {
                        entry->inUse = true;
                        entry->lastUsedMs = nowMs;
                        candidate = entry;
                        break;
                    }
                    evicted.push_back(entry);
                    entries_.erase(it);
                    break;
                }
            }
        }
        evicted.clear();

        if (candidate)
            return Lease(this, std::move(candidate));

        // Connect outside the pool mutex so slow network handshakes do not stall other tenants.
        auto db = connectDatabase(profile);

        std::vector<std::shared_ptr<PooledSessionEntry>> displaced;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return Lease(std::move(db));

            if (static_cast<int>(entries_.size()) >= maxConnections_) {
                int oldestIdx = -1;
                qint64 oldestMs = std::numeric_limits<qint64>::max();
                for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
                    if (!entries_[static_cast<std::size_t>(i)]->inUse &&
                        entries_[static_cast<std::size_t>(i)]->lastUsedMs < oldestMs) {
                        oldestMs = entries_[static_cast<std::size_t>(i)]->lastUsedMs;
                        oldestIdx = i;
                    }
                }
                if (oldestIdx >= 0) {
                    displaced.push_back(entries_[static_cast<std::size_t>(oldestIdx)]);
                    entries_.erase(entries_.begin() + oldestIdx);
                } else {
                    // All pool slots are actively in use; fall back to a short-lived lease.
                    return Lease(std::move(db));
                }
            }

            auto entry = std::make_shared<PooledSessionEntry>();
            entry->key = key;
            entry->fingerprint = fingerprint;
            entry->db = std::move(db);
            entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            entry->inUse = true;
            entries_.push_back(entry);
            return Lease(this, std::move(entry));
        }
    }

    int count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int>(entries_.size());
    }

    int evictIdle(qint64 overrideMaxIdleMs = -1) {
        const qint64 maxIdle = overrideMaxIdleMs >= 0 ? overrideMaxIdleMs : idleTimeoutMs_;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, maxIdle, evicted);
        }
        const int removed = static_cast<int>(evicted.size());
        evicted.clear();
        return removed;
    }

    void clear() {
        std::vector<std::shared_ptr<PooledSessionEntry>> all;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            all.swap(entries_);
        }
        all.clear();
    }

private:
    void releaseEntry(const std::shared_ptr<PooledSessionEntry> &entry, bool invalidated) {
        std::shared_ptr<PooledSessionEntry> toDestroy;
        const bool keep = !invalidated && entry->db && entry->db->healthy();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !keep) {
                for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                    if (*it == entry) {
                        toDestroy = *it;
                        entries_.erase(it);
                        break;
                    }
                }
                entry->inUse = false;
            } else {
                entry->inUse = false;
                entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            }
        }
        toDestroy.reset();
    }

    void evictExpiredLocked(qint64 nowMs,
                            qint64 maxIdleMs,
                            std::vector<std::shared_ptr<PooledSessionEntry>> &evictedOut) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            const auto &entry = *it;
            if (!entry->inUse && (nowMs - entry->lastUsedMs) >= maxIdleMs) {
                evictedOut.push_back(entry);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }

    int maxConnections_ = 64;
    qint64 idleTimeoutMs_ = 300000;
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<PooledSessionEntry>> entries_;
    bool stopping_ = false;
};

class LanePool {
public:
    LanePool(int threadCount, int maxQueueDepth)
        : maxQueueDepth_(std::max(1, maxQueueDepth)) {
        const int count = std::max(1, threadCount);
        workers_.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            workers_.emplace_back([this] { workerLoop(); });
    }

    ~LanePool() {
        stop();
    }

    bool tryEnqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || static_cast<int>(queue_.size()) >= maxQueueDepth_)
                return false;
            queue_.push_back(std::move(task));
        }
        cv_.notify_one();
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto &t : workers_) {
            if (t.joinable())
                t.join();
        }
        workers_.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }

private:
    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty())
                    return;
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            if (task)
                task();
        }
    }

    int maxQueueDepth_ = 64;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

struct ClientConnectionState {
    QByteArray buffer;
    bool failed = false;
    std::mutex cancelMutex;
    QVector<Cancellation> activeCancellations;

    void addCancellation(const Cancellation &token) {
        if (!token)
            return;
        std::lock_guard<std::mutex> lock(cancelMutex);
        activeCancellations.append(token);
    }

    void removeCancellation(const Cancellation &token) {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (int i = activeCancellations.size() - 1; i >= 0; --i) {
            if (activeCancellations.at(i) == token)
                activeCancellations.removeAt(i);
        }
    }

    void cancelAll() {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (const auto &token : std::as_const(activeCancellations)) {
            if (token)
                token->store(true);
        }
    }
};

} // namespace

QByteArray encodeWorkerRpcFrame(const QByteArray &jsonPayload, QString *error) {
    if (error)
        error->clear();
    if (jsonPayload.size() < static_cast<qsizetype>(kMinWorkerRpcFrameBytes) ||
        jsonPayload.size() > static_cast<qsizetype>(kMaxWorkerRpcFrameBytes)) {
        if (error)
            *error = QStringLiteral("frame payload size %1 out of bounds [2, %2]")
                         .arg(jsonPayload.size())
                         .arg(kMaxWorkerRpcFrameBytes);
        return {};
    }
    QByteArray frame;
    frame.resize(4 + jsonPayload.size());
    qToBigEndian<quint32>(static_cast<quint32>(jsonPayload.size()),
                          reinterpret_cast<uchar *>(frame.data()));
    std::memcpy(frame.data() + 4, jsonPayload.constData(), static_cast<std::size_t>(jsonPayload.size()));
    return frame;
}

WorkerFrameDecodeStatus tryDecodeWorkerRpcFrame(QByteArray &buffer,
                                                QByteArray &payloadOut,
                                                QString *error) {
    if (error)
        error->clear();
    payloadOut.clear();

    if (buffer.size() < 4)
        return WorkerFrameDecodeStatus::Incomplete;

    const quint32 len = qFromBigEndian<quint32>(
        reinterpret_cast<const uchar *>(buffer.constData()));
    if (len < kMinWorkerRpcFrameBytes || len > kMaxWorkerRpcFrameBytes) {
        if (error)
            *error = QStringLiteral("invalid RPC frame length: %1").arg(len);
        return WorkerFrameDecodeStatus::Invalid;
    }

    const qsizetype totalBytes = 4 + static_cast<qsizetype>(len);
    if (buffer.size() < totalBytes)
        return WorkerFrameDecodeStatus::Incomplete;

    payloadOut = buffer.mid(4, static_cast<int>(len));
    buffer.remove(0, static_cast<int>(totalBytes));
    return WorkerFrameDecodeStatus::Ok;
}

QByteArray encodeWorkerRpcSuccessFrame(const QJsonValue &id, const QJsonValue &result) {
    const QByteArray json = QJsonDocument(makeRpcSuccessObject(id, result)).toJson(QJsonDocument::Compact);
    return encodeWorkerRpcFrame(json);
}

QByteArray encodeWorkerRpcErrorFrame(const QJsonValue &id,
                                     int code,
                                     const QString &message,
                                     const QJsonValue &data) {
    const QByteArray json = QJsonDocument(makeRpcErrorObject(id, code, message, data)).toJson(QJsonDocument::Compact);
    return encodeWorkerRpcFrame(json);
}

DatabaseKind parseWorkerDriverKind(const QString &driverKey) {
    const QString key = driverKey.trimmed().toLower();
    if (key.isEmpty())
        return DatabaseKind::Unknown;

    const DatabaseKind direct = databaseKindFromKey(key);
    if (direct != DatabaseKind::Unknown)
        return direct;

    if (key == QLatin1String("postgresql") || key == QLatin1String("pg"))
        return DatabaseKind::PostgreSQL;
    if (key == QLatin1String("sqlite3"))
        return DatabaseKind::SQLite;
    if (key == QLatin1String("mssql") || key == QLatin1String("sql_server"))
        return DatabaseKind::SQLServer;
    if (key == QLatin1String("mongo"))
        return DatabaseKind::MongoDb;
    if (key == QLatin1String("oceanbase_oracle"))
        return DatabaseKind::OceanBaseOracle;
    if (key == QLatin1String("polardb_mysql"))
        return DatabaseKind::PolarDbMySql;
    if (key == QLatin1String("polardb_postgres"))
        return DatabaseKind::PolarDbPostgres;
    return DatabaseKind::Unknown;
}

bool parseWorkerConnectionProfile(const QJsonObject &obj,
                                  const QString &databaseOverride,
                                  ConnectionProfile &profileOut,
                                  QString *error) {
    if (error)
        error->clear();

    const QString driverStr = obj.value(QStringLiteral("driver")).toString();
    const DatabaseKind kind = parseWorkerDriverKind(driverStr);
    if (kind == DatabaseKind::Unknown) {
        if (error)
            *error = QStringLiteral("unsupported or missing profile driver");
        return false;
    }

    ConnectionProfile profile;
    profile.id = obj.value(QStringLiteral("connectionId")).toString().trimmed();
    if (profile.id.isEmpty())
        profile.id = obj.value(QStringLiteral("id")).toString().trimmed();
    profile.name = obj.value(QStringLiteral("name")).toString().trimmed();
    profile.driver = kind;
    profile.host = obj.value(QStringLiteral("host")).toString().trimmed();
    profile.port = obj.value(QStringLiteral("port")).toInt(0);
    profile.database = obj.value(QStringLiteral("database")).toString();
    profile.user = obj.value(QStringLiteral("user")).toString();
    profile.password = obj.value(QStringLiteral("password")).toString();
    profile.savePassword = false;
    profile.secretsLoaded = true;
    profile.credentialSource = profile.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    profile.environment = connectionEnvironmentFromKey(obj.value(QStringLiteral("environment")).toString());
    profile.readOnly = obj.value(QStringLiteral("readOnly")).toBool(kind == DatabaseKind::Access);
    profile.tls = obj.value(QStringLiteral("tlsEnabled")).toBool(
        obj.value(QStringLiteral("tls")).toBool(false));

    const QString sslMode = obj.value(QStringLiteral("sslMode")).toString().trimmed().toLower();
    if (sslMode == QLatin1String("disable")) {
        profile.tls = false;
    } else if (sslMode == QLatin1String("require")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::Encryption;
    } else if (sslMode == QLatin1String("verify-ca")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::CertificateAuthority;
    } else if (sslMode == QLatin1String("verify-full")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::Identity;
    } else if (sslMode == QLatin1String("prefer")) {
        profile.ssl.verification = SslVerification::Encryption;
    }

    if (obj.value(QStringLiteral("options")).isObject()) {
        const QJsonObject optsObj = obj.value(QStringLiteral("options")).toObject();
        readConnectionOptions(profile, optsObj);
        if (optsObj.contains(QStringLiteral("connectTimeout")) && !optsObj.value(QStringLiteral("advanced")).isObject()) {
            const QJsonValue ctVal = optsObj.value(QStringLiteral("connectTimeout"));
            if (ctVal.isDouble()) {
                profile.advanced.connectTimeout = qBound(1, ctVal.toInt(5), 600);
            } else {
                bool ok = false;
                const int ct = ctVal.toString().toInt(&ok);
                if (ok)
                    profile.advanced.connectTimeout = qBound(1, ct, 600);
            }
        }
        if (optsObj.contains(QStringLiteral("readTimeout")) && !optsObj.value(QStringLiteral("advanced")).isObject()) {
            const QJsonValue rtVal = optsObj.value(QStringLiteral("readTimeout"));
            if (rtVal.isDouble()) {
                profile.advanced.readTimeout = qBound(0, rtVal.toInt(0), 86400);
            } else {
                bool ok = false;
                const int rt = rtVal.toString().toInt(&ok);
                if (ok)
                    profile.advanced.readTimeout = qBound(0, rt, 86400);
            }
        }
        if (optsObj.contains(QStringLiteral("extraOptions")) && profile.advanced.extraOptions.isEmpty())
            profile.advanced.extraOptions = optsObj.value(QStringLiteral("extraOptions")).toString();
        if (optsObj.contains(QStringLiteral("charset")) && profile.advanced.charset.isEmpty())
            profile.advanced.charset = optsObj.value(QStringLiteral("charset")).toString();
        if (optsObj.contains(QStringLiteral("applicationName")) &&
            optsObj.value(QStringLiteral("advanced")).toObject().value(QStringLiteral("applicationName")).isUndefined())
            profile.advanced.applicationName = optsObj.value(QStringLiteral("applicationName")).toString();
    }

    const QString dbOverride = databaseOverride.trimmed();
    if (!dbOverride.isEmpty()) {
        if (isFileDatabase(profile.driver)) {
            const QString fileName = QFileInfo(profile.database).fileName();
            if (dbOverride != QLatin1String("main") &&
                dbOverride != profile.database &&
                dbOverride != fileName) {
                if (error)
                    *error = QStringLiteral("cannot override file database path");
                return false;
            }
        } else {
            profile.database = dbOverride;
        }
    }

    profileOut = std::move(profile);
    return true;
}

QString scrubWorkerSecret(const QString &text, const QString &password) {
    if (text.isEmpty() || password.size() < 3)
        return text;
    QString sanitized = text;
    sanitized.replace(password, QStringLiteral("[REDACTED]"));
    return sanitized;
}

struct CachedMetadataEntry {
    QString tenantUserId;
    QString connectionId;
    QString database;
    QString schema;
    MetadataSnapshotPtr snapshot;
    qint64 storedMs = 0;
};

struct CachedJsonEntry {
    QString tenantUserId;
    QString connectionId;
    QString database;
    QJsonObject payload;
    qint64 storedMs = 0;
};

template <typename MapT>
void trimOldestCacheEntry(MapT &cache, int maxEntries) {
    while (cache.size() >= maxEntries && !cache.isEmpty()) {
        auto oldestIt = cache.begin();
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it.value().storedMs < oldestIt.value().storedMs)
                oldestIt = it;
        }
        cache.erase(oldestIt);
    }
}

struct WorkerRpcServer::Impl {
    WorkerRpcServer *owner = nullptr;
    WorkerServerConfig config;
    QLocalServer *localServer = nullptr;
    QTimer *evictionTimer = nullptr;
    std::unique_ptr<LanePool> fastPool;
    std::unique_ptr<LanePool> queryPool;
    std::unique_ptr<DatabaseSessionPool> sessionPool;

    std::mutex metadataCacheMutex;
    QHash<QString, CachedMetadataEntry> metadataCache;
    QHash<QString, CachedJsonEntry> schemaResultCache;
    QHash<QString, CachedJsonEntry> catalogResultCache;

    MetadataSnapshotPtr lookupCachedMetadata(const QString &tenantUserId, const QString &connectionId,
                                             const QString &database, const QString &schema = {}) {
        const QString connId = connectionId.trimmed(), reqSch = schema.trimmed();
        if (connId.isEmpty()) return {};
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        const auto coversSchema = [&](const MetadataSnapshotPtr &snap) {
            if (!snap) return false;
            if (reqSch.isEmpty() || snap->schema.compare(reqSch, Qt::CaseInsensitive) == 0) return true;
            const bool multi = usesNativePostgres(snap->driver) || isMySqlFamily(snap->driver) ||
                snap->driver == DatabaseKind::SQLServer || snap->driver == DatabaseKind::SQLite ||
                usesRemoteSqliteDialect(snap->driver);
            if (multi && snap->schema.isEmpty()) return true;
            return snap->searchPath.size() == 1 && snap->searchPath.first().compare(reqSch, Qt::CaseInsensitive) == 0;
        };
        const auto makeKey = [&](const QString &db, const QString &sch) {
            return tenantUserId.trimmed() + QLatin1Char('\n') + connId + QLatin1Char('\n') + db + QLatin1Char('\n') + sch;
        };
        const auto tryKey = [&](const QString &key) -> MetadataSnapshotPtr {
            const auto it = metadataCache.find(key);
            if (it == metadataCache.end()) return {};
            if (it->snapshot && it->snapshot->usable(now)) return it->snapshot;
            metadataCache.erase(it);
            return {};
        };
        if (auto exact = tryKey(makeKey(database, reqSch))) return exact;
        if (!reqSch.isEmpty()) {
            if (auto dbWide = tryKey(makeKey(database, QString())); coversSchema(dbWide)) return dbWide;
        }
        // Handle file databases where callers might pass "" or "main" instead of file path.
        MetadataSnapshotPtr bestFallback;
        for (auto it = metadataCache.begin(); it != metadataCache.end();) {
            if (!it->snapshot || !it->snapshot->usable(now)) { it = metadataCache.erase(it); continue; }
            const bool sameConn = it->tenantUserId == tenantUserId.trimmed() && it->connectionId == connId;
            if (sameConn && coversSchema(it->snapshot) &&
                (database.isEmpty() || (database == QLatin1String("main") && isFileDatabase(it->snapshot->driver)) || it->database == database)) {
                if (!bestFallback || it->snapshot->refreshedMs > bestFallback->refreshedMs) bestFallback = it->snapshot;
            }
            ++it;
        }
        return bestFallback;
    }

    MetadataSnapshotPtr ensureMetadataSnapshot(const QString &tenantUserId,
                                               const ConnectionProfile &profileIn,
                                               const QString &schema,
                                               const Cancellation &cancel,
                                               bool forceRefresh,
                                               bool *fromCacheOut,
                                               QString *errorOut,
                                               bool *connectionErrOut) {
        if (fromCacheOut)
            *fromCacheOut = false;
        if (errorOut)
            errorOut->clear();
        if (connectionErrOut)
            *connectionErrOut = false;

        ConnectionProfile profile = profileIn;
        const QString canonicalDb = metadataDatabase(profile, profile.database);
        profile.database = canonicalDb;

        if (!forceRefresh) {
            if (auto cached = lookupCachedMetadata(tenantUserId, profile.id, canonicalDb, schema)) {
                if (fromCacheOut)
                    *fromCacheOut = true;
                return cached;
            }
        }

        if (cancel && cancel->load()) {
            if (errorOut)
                *errorOut = QStringLiteral("request cancelled");
            return {};
        }

        const QString trimmedTenant = tenantUserId.trimmed();
        const SessionPoolKey poolKey{
            trimmedTenant,
            profile.id,
            profile.database,
            profile.readOnly,
        };

        DatabaseSessionPool::Lease lease;
        try {
            lease = sessionPool->acquire(poolKey, profile, false);
        } catch (const std::exception &ex) {
            if (connectionErrOut)
                *connectionErrOut = true;
            if (errorOut)
                *errorOut = scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password);
            return {};
        }

        try {
            MetadataSnapshot collected = collectMetadata(*lease, profile, schema, cancel);
            if (cancel && cancel->load()) {
                lease.invalidate();
                if (errorOut)
                    *errorOut = QStringLiteral("request cancelled");
                return {};
            }
            if (collected.refreshedMs <= 0)
                collected.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            if (!collected.invalidated)
                collected.verified = true;
            collected.profileId = profile.id;
            if (collected.database.isEmpty())
                collected.database = canonicalDb;

            auto snapshotPtr = std::make_shared<const MetadataSnapshot>(std::move(collected));
            if (!profile.id.trimmed().isEmpty()) {
                const QString cacheKey = trimmedTenant + QLatin1Char('\n') + profile.id.trimmed() +
                                         QLatin1Char('\n') + snapshotPtr->database +
                                         QLatin1Char('\n') + schema.trimmed();
                std::lock_guard<std::mutex> lock(metadataCacheMutex);
                trimOldestCacheEntry(metadataCache, kMaxMetadataCacheEntries);
                metadataCache.insert(cacheKey, CachedMetadataEntry{
                    trimmedTenant,
                    profile.id.trimmed(),
                    snapshotPtr->database,
                    schema.trimmed(),
                    snapshotPtr,
                    QDateTime::currentMSecsSinceEpoch(),
                });
            }
            return snapshotPtr;
        } catch (const std::exception &ex) {
            const QString msg = QString::fromUtf8(ex.what());
            if (isTransientDisconnectError(msg) || requiresSessionReconnectBeforeRetry(msg))
                lease.invalidate();
            if (errorOut)
                *errorOut = scrubWorkerSecret(msg, profile.password);
            return {};
        }
    }

    int invalidateMetadataCaches(const QString &tenantUserId,
                                 const QString &connectionId,
                                 const QString &database = {}) {
        const QString connId = connectionId.trimmed();
        if (connId.isEmpty())
            return 0;
        const QString trimmedTenant = tenantUserId.trimmed();
        const QString trimmedDb = database.trimmed();
        int removed = 0;

        auto eraseMatching = [&](auto &cache) {
            for (auto it = cache.begin(); it != cache.end();) {
                const bool matchTenant = trimmedTenant.isEmpty() || it->tenantUserId == trimmedTenant;
                const bool matchConn = it->connectionId == connId;
                const bool matchDb = trimmedDb.isEmpty() ||
                                     it->database.isEmpty() ||
                                     it->database == trimmedDb ||
                                     trimmedDb == QLatin1String("main");
                if (matchTenant && matchConn && matchDb) {
                    it = cache.erase(it);
                    ++removed;
                } else {
                    ++it;
                }
            }
        };

        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        eraseMatching(metadataCache);
        eraseMatching(schemaResultCache);
        eraseMatching(catalogResultCache);
        return removed;
    }

    QSet<QLocalSocket *> openSockets;
    std::mutex cancelMapMutex;
    QHash<QString, Cancellation> activeRequests;
    bool stopping = false;

    void onNewConnection();
    void handleReadyRead(QLocalSocket *socket, const std::shared_ptr<ClientConnectionState> &client);
    void dispatchEnvelope(QLocalSocket *socket,
                          const std::shared_ptr<ClientConnectionState> &client,
                          const QByteArray &payload);
    void sendFrameOnSocketThread(const QPointer<QLocalSocket> &socketPtr,
                                 const std::shared_ptr<ClientConnectionState> &client,
                                 const QByteArray &frame,
                                 bool closeAfter = false);

    QString registerCancellation(const QString &requestId, const Cancellation &cancel);
    void unregisterCancellation(const QString &requestId, const Cancellation &cancel);
    bool triggerCancel(const QString &requestId);

    QJsonObject executeMethod(const QString &method,
                              const QJsonValue &id,
                              const QJsonObject &params,
                              const Cancellation &cancel);

    QJsonObject handlePing(const QJsonValue &id);
    QJsonObject handleQuery(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSchema(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleCatalog(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableDetail(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleStatementTemplate(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableActionSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableDdlPreview(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleSchemaCompare(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDataCompare(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleObjectDependencies(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleExportResult(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleObjectSource(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDiagnoseSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleCompleteSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSymbolInfo(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleOptimizeSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleConvertSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleWarmMetadata(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleInvalidateMetadata(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleTableData(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDataCommit(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleExplain(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handlePolicyCheck(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleRollbackPlan(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleFormatSql(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleHealthInspect(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDbMonitor(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSlowSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleKillSession(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleServerOpsParse(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleCancel(const QJsonValue &id, const QJsonObject &params);
};

WorkerRpcServer::WorkerRpcServer(WorkerServerConfig config, QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    impl_->owner = this;
    if (config.fastWorkers <= 0)
        config.fastWorkers = 8;
    if (config.queryWorkers <= 0)
        config.queryWorkers = 32;
    if (config.poolIdleSeconds <= 0)
        config.poolIdleSeconds = 300;
    if (config.maxPoolConnections <= 0)
        config.maxPoolConnections = 64;
    if (config.maxPendingFastTasks <= 0)
        config.maxPendingFastTasks = std::max(config.fastWorkers * 8, 64);
    if (config.maxPendingQueryTasks <= 0)
        config.maxPendingQueryTasks = std::max(config.queryWorkers * 4, 64);

    impl_->config = std::move(config);
    impl_->localServer = new QLocalServer(this);
    impl_->localServer->setSocketOptions(QLocalServer::UserAccessOption);
    connect(impl_->localServer, &QLocalServer::newConnection, this, [this] {
        impl_->onNewConnection();
    });

    impl_->sessionPool = std::make_unique<DatabaseSessionPool>(
        impl_->config.maxPoolConnections,
        static_cast<qint64>(impl_->config.poolIdleSeconds) * 1000);

    impl_->evictionTimer = new QTimer(this);
    const int intervalMs = qBound(1000, impl_->config.poolIdleSeconds * 500, 60000);
    impl_->evictionTimer->setInterval(intervalMs);
    connect(impl_->evictionTimer, &QTimer::timeout, this, [this] {
        if (impl_->sessionPool)
            impl_->sessionPool->evictIdle();
    });
}

WorkerRpcServer::~WorkerRpcServer() {
    stop();
}

bool WorkerRpcServer::start(QString *error) {
    if (error)
        error->clear();

    if (impl_->localServer->isListening())
        return true;

    const QString sockPath = impl_->config.socketPath.trimmed();
    if (sockPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("socketPath must not be empty");
        return false;
    }

    const QFileInfo fi(sockPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (error)
            *error = QStringLiteral("failed to create socket parent directory");
        return false;
    }

    QLocalServer::removeServer(sockPath);
    if (QFileInfo::exists(sockPath))
        QFile::remove(sockPath);

    {
        std::lock_guard<std::mutex> lock(impl_->cancelMapMutex);
        impl_->stopping = false;
    }

    if (!impl_->fastPool)
        impl_->fastPool = std::make_unique<LanePool>(impl_->config.fastWorkers, impl_->config.maxPendingFastTasks);
    if (!impl_->queryPool)
        impl_->queryPool = std::make_unique<LanePool>(impl_->config.queryWorkers, impl_->config.maxPendingQueryTasks);

    if (!impl_->localServer->listen(sockPath)) {
        if (error)
            *error = impl_->localServer->errorString();
        impl_->fastPool.reset();
        impl_->queryPool.reset();
        return false;
    }

#ifndef Q_OS_WIN
    const QByteArray nativePath = QFile::encodeName(sockPath);
    ::chmod(nativePath.constData(), S_IRUSR | S_IWUSR);
#endif
    QFile::setPermissions(sockPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    impl_->evictionTimer->start();
    return true;
}

void WorkerRpcServer::stop() {
    if (!impl_)
        return;

    if (impl_->evictionTimer)
        impl_->evictionTimer->stop();

    const bool wasListening = impl_->localServer && impl_->localServer->isListening();
    if (wasListening)
        impl_->localServer->close();

    {
        std::lock_guard<std::mutex> lock(impl_->cancelMapMutex);
        impl_->stopping = true;
        for (auto it = impl_->activeRequests.cbegin(); it != impl_->activeRequests.cend(); ++it) {
            if (it.value())
                it.value()->store(true);
        }
        impl_->activeRequests.clear();
    }

    const auto sockets = impl_->openSockets.values();
    for (QLocalSocket *socket : sockets) {
        if (socket) {
            socket->abort();
            socket->deleteLater();
        }
    }
    impl_->openSockets.clear();

    if (impl_->fastPool) {
        impl_->fastPool->stop();
        impl_->fastPool.reset();
    }
    if (impl_->queryPool) {
        impl_->queryPool->stop();
        impl_->queryPool.reset();
    }
    if (impl_->sessionPool)
        impl_->sessionPool->clear();

    if (wasListening && !impl_->config.socketPath.trimmed().isEmpty()) {
        QLocalServer::removeServer(impl_->config.socketPath.trimmed());
    }
}

bool WorkerRpcServer::isListening() const {
    return impl_->localServer && impl_->localServer->isListening();
}

QString WorkerRpcServer::socketPath() const {
    return impl_->config.socketPath;
}

int WorkerRpcServer::pooledConnectionCount() const {
    return impl_->sessionPool ? impl_->sessionPool->count() : 0;
}

int WorkerRpcServer::evictIdleConnections(qint64 maxIdleMs) {
    return impl_->sessionPool ? impl_->sessionPool->evictIdle(maxIdleMs) : 0;
}

QJsonObject WorkerRpcServer::handleRpcRequestForTest(const QJsonObject &request, const Cancellation &cancel) {
    if (request.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        return makeRpcErrorObject(QJsonValue::Null,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
                                  QStringLiteral("invalid jsonrpc version"));
    }
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QString method = request.value(QStringLiteral("method")).toString();
    if (!isValidRpcId(id) || method.isEmpty()) {
        return makeRpcErrorObject(isValidRpcId(id) ? id : QJsonValue::Null,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
                                  QStringLiteral("missing or invalid method/id"));
    }
    const QJsonValue paramsVal = request.value(QStringLiteral("params"));
    if (!paramsVal.isUndefined() && !paramsVal.isNull() && !paramsVal.isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("params must be an object"));
    }
    const QJsonObject params = paramsVal.toObject();
    return impl_->executeMethod(method, id, params, cancel ? cancel : cancellation());
}

void WorkerRpcServer::Impl::onNewConnection() {
    while (localServer->hasPendingConnections()) {
        QLocalSocket *socket = localServer->nextPendingConnection();
        if (!socket)
            continue;

        if (openSockets.size() >= kMaxConcurrentClients) {
            const QByteArray busyFrame = encodeWorkerRpcErrorFrame(
                QJsonValue::Null,
                static_cast<int>(WorkerRpcErrorCode::WorkerBusy),
                QStringLiteral("too many concurrent clients"));
            socket->write(busyFrame);
            socket->flush();
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }

        openSockets.insert(socket);
        socket->setReadBufferSize(static_cast<qint64>(kMaxWorkerRpcFrameBytes) + 64 * 1024);
        const auto client = std::make_shared<ClientConnectionState>();

        QObject::connect(socket, &QLocalSocket::disconnected, owner, [this, socket, client] {
            client->cancelAll();
            openSockets.remove(socket);
            socket->deleteLater();
        });
        QObject::connect(socket, &QLocalSocket::readyRead, owner, [this, socket, client] {
            handleReadyRead(socket, client);
        });

        if (socket->bytesAvailable() > 0)
            handleReadyRead(socket, client);
    }
}

void WorkerRpcServer::Impl::handleReadyRead(QLocalSocket *socket,
                                            const std::shared_ptr<ClientConnectionState> &client) {
    if (client->failed) {
        socket->readAll();
        return;
    }

    client->buffer += socket->readAll();
    for (;;) {
        QByteArray payload;
        QString frameError;
        const WorkerFrameDecodeStatus status = tryDecodeWorkerRpcFrame(client->buffer, payload, &frameError);
        if (status == WorkerFrameDecodeStatus::Incomplete)
            break;
        if (status == WorkerFrameDecodeStatus::Invalid) {
            client->failed = true;
            client->buffer.clear();
            const QByteArray errFrame = encodeWorkerRpcErrorFrame(
                QJsonValue::Null,
                static_cast<int>(WorkerRpcErrorCode::ParseError),
                frameError);
            sendFrameOnSocketThread(QPointer<QLocalSocket>(socket), client, errFrame, true);
            return;
        }
        dispatchEnvelope(socket, client, payload);
        if (client->failed)
            return;
    }
}

void WorkerRpcServer::Impl::sendFrameOnSocketThread(const QPointer<QLocalSocket> &socketPtr,
                                                    const std::shared_ptr<ClientConnectionState> &client,
                                                    const QByteArray &frame,
                                                    bool closeAfter) {
    Q_UNUSED(client);
    if (!socketPtr || socketPtr->state() != QLocalSocket::ConnectedState)
        return;
    if (!frame.isEmpty()) {
        socketPtr->write(frame);
        socketPtr->flush();
    }
    if (closeAfter)
        socketPtr->disconnectFromServer();
}

QString WorkerRpcServer::Impl::registerCancellation(const QString &requestId, const Cancellation &cancel) {
    const QString key = requestId.trimmed();
    if (key.isEmpty() || !cancel)
        return {};
    std::lock_guard<std::mutex> lock(cancelMapMutex);
    if (stopping)
        cancel->store(true);
    activeRequests.insert(key, cancel);
    return key;
}

void WorkerRpcServer::Impl::unregisterCancellation(const QString &requestId, const Cancellation &cancel) {
    if (requestId.isEmpty())
        return;
    std::lock_guard<std::mutex> lock(cancelMapMutex);
    const auto it = activeRequests.constFind(requestId);
    if (it != activeRequests.cend() && it.value() == cancel)
        activeRequests.erase(it);
}

bool WorkerRpcServer::Impl::triggerCancel(const QString &requestId) {
    const QString key = requestId.trimmed();
    if (key.isEmpty())
        return false;
    Cancellation token;
    {
        std::lock_guard<std::mutex> lock(cancelMapMutex);
        token = activeRequests.value(key);
    }
    if (!token)
        return false;
    token->store(true);
    return true;
}

void WorkerRpcServer::Impl::dispatchEnvelope(QLocalSocket *socket,
                                             const std::shared_ptr<ClientConnectionState> &client,
                                             const QByteArray &payload) {
    const QPointer<QLocalSocket> socketPtr(socket);
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::ParseError),
            QStringLiteral("malformed JSON-RPC payload"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonObject req = doc.object();
    if (req.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        const QJsonValue idVal = req.value(QStringLiteral("id"));
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            isValidRpcId(idVal) ? idVal : QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
            QStringLiteral("jsonrpc must be '2.0'"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonValue id = req.value(QStringLiteral("id"));
    const QString method = req.value(QStringLiteral("method")).toString();
    if (!isValidRpcId(id) || method.isEmpty()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            isValidRpcId(id) ? id : QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
            QStringLiteral("missing or invalid method/id"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonValue paramsVal = req.value(QStringLiteral("params"));
    if (!paramsVal.isUndefined() && !paramsVal.isNull() && !paramsVal.isObject()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::InvalidParams),
            QStringLiteral("params must be an object"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }
    const QJsonObject params = paramsVal.toObject();

    LanePool *targetPool = nullptr;
    if (isFastLaneMethod(method))
        targetPool = fastPool.get();
    else if (isQueryLaneMethod(method))
        targetPool = queryPool.get();

    if (!targetPool) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::MethodNotFound),
            QStringLiteral("method not found: %1").arg(method));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const Cancellation cancel = cancellation();
    const QString requestKey = (method == QLatin1String("worker.cancel"))
        ? QString()
        : registerCancellation(params.value(QStringLiteral("requestId")).toString(), cancel);
    client->addCancellation(cancel);

    const bool enqueued = targetPool->tryEnqueue([this, socketPtr, client, method, id, params, cancel, requestKey] {
        QJsonObject responseObj;
        try {
            responseObj = executeMethod(method, id, params, cancel);
        } catch (const std::exception &ex) {
            responseObj = makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                QString::fromUtf8(ex.what()));
        }

        unregisterCancellation(requestKey, cancel);
        client->removeCancellation(cancel);

        const QByteArray responseBytes = QJsonDocument(responseObj).toJson(QJsonDocument::Compact);
        QByteArray responseFrame = encodeWorkerRpcFrame(responseBytes);
        if (responseFrame.isEmpty()) {
            responseFrame = encodeWorkerRpcErrorFrame(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                QStringLiteral("response exceeds 16 MiB frame cap"));
        }

        QMetaObject::invokeMethod(
            owner,
            [this, socketPtr, client, responseFrame] {
                sendFrameOnSocketThread(socketPtr, client, responseFrame);
            },
            Qt::QueuedConnection);
    });

    if (!enqueued) {
        unregisterCancellation(requestKey, cancel);
        client->removeCancellation(cancel);
        const QByteArray busyFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::WorkerBusy),
            QStringLiteral("worker lane saturated"));
        sendFrameOnSocketThread(socketPtr, client, busyFrame);
    }
}

QJsonObject WorkerRpcServer::Impl::executeMethod(const QString &method,
                                                 const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (method == QLatin1String("worker.ping"))
        return handlePing(id);
    if (method == QLatin1String("worker.query"))
        return handleQuery(id, params, cancel);
    if (method == QLatin1String("worker.schema"))
        return handleSchema(id, params, cancel);
    if (method == QLatin1String("worker.catalog"))
        return handleCatalog(id, params, cancel);
    if (method == QLatin1String("worker.table_detail"))
        return handleTableDetail(id, params, cancel);
    if (method == QLatin1String("worker.statement_template"))
        return handleStatementTemplate(id, params, cancel);
    if (method == QLatin1String("worker.table_action_sql"))
        return handleTableActionSql(id, params, cancel);
    if (method == QLatin1String("worker.table_ddl_preview"))
        return handleTableDdlPreview(id, params);
    if (method == QLatin1String("worker.schema_compare"))
        return handleSchemaCompare(id, params, cancel);
    if (method == QLatin1String("worker.data_compare"))
        return handleDataCompare(id, params, cancel);
    if (method == QLatin1String("worker.object_dependencies"))
        return handleObjectDependencies(id, params, cancel);
    if (method == QLatin1String("worker.export_result"))
        return handleExportResult(id, params, cancel);
    if (method == QLatin1String("worker.object_source"))
        return handleObjectSource(id, params, cancel);
    if (method == QLatin1String("worker.diagnose_sql"))
        return handleDiagnoseSql(id, params, cancel);
    if (method == QLatin1String("worker.complete_sql"))
        return handleCompleteSql(id, params, cancel);
    if (method == QLatin1String("worker.symbol_info"))
        return handleSymbolInfo(id, params, cancel);
    if (method == QLatin1String("worker.optimize_sql"))
        return handleOptimizeSql(id, params, cancel);
    if (method == QLatin1String("worker.convert_sql"))
        return handleConvertSql(id, params, cancel);
    if (method == QLatin1String("worker.warm_metadata"))
        return handleWarmMetadata(id, params, cancel);
    if (method == QLatin1String("worker.invalidate_metadata"))
        return handleInvalidateMetadata(id, params);
    if (method == QLatin1String("worker.table_data"))
        return handleTableData(id, params, cancel);
    if (method == QLatin1String("worker.data_commit"))
        return handleDataCommit(id, params, cancel);
    if (method == QLatin1String("worker.explain"))
        return handleExplain(id, params, cancel);
    if (method == QLatin1String("worker.policy_check"))
        return handlePolicyCheck(id, params);
    if (method == QLatin1String("worker.rollback_plan"))
        return handleRollbackPlan(id, params);
    if (method == QLatin1String("worker.format_sql"))
        return handleFormatSql(id, params);
    if (method == QLatin1String("worker.outline_sql")) return handleWorkerOutlineSql(id, params, &parseWorkerDriverKind, &makeRpcSuccessObject, [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); });
    if (method == QLatin1String("worker.table_child_batch")) return handleWorkerTableChildBatch(id, params, cancel, {&parseWorkerConnectionProfile, &makeRpcSuccessObject, [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); }});
    if (method == QLatin1String("worker.health_inspect"))
        return handleHealthInspect(id, params, cancel);
    if (method == QLatin1String("worker.db_monitor"))
        return handleDbMonitor(id, params, cancel);
    if (method == QLatin1String("worker.slow_sql"))
        return handleSlowSql(id, params, cancel);
    if (method == QLatin1String("worker.kill_session"))
        return handleKillSession(id, params, cancel);
    if (method == QLatin1String("worker.server_ops_parse"))
        return handleServerOpsParse(id, params);
    if (method == QLatin1String("worker.cancel"))
        return handleCancel(id, params);

    if (const auto migHook = workerMigrationRpcHook(); migHook.dispatch)
        if (auto mig = migHook.dispatch(method, id, params, cancel, {&parseWorkerDriverKind, &parseWorkerConnectionProfile, &makeRpcSuccessObject, [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); }}))
            return *mig;
    if (auto ws = dispatchWebSyncWorkerRpc(method, id, params, cancel,
            {&parseWorkerDriverKind, &parseWorkerConnectionProfile,
             [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
             &makeRpcSuccessObject, [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); }}))
        return *ws;
    return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::MethodNotFound), QStringLiteral("method not found: %1").arg(method));
}
QJsonObject WorkerRpcServer::Impl::handlePing(const QJsonValue &id) {
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("version"), versionString()},
            {QStringLiteral("fastWorkers"), config.fastWorkers},
            {QStringLiteral("queryWorkers"), config.queryWorkers},
            {QStringLiteral("pooledConnections"), sessionPool ? sessionPool->count() : 0},
        });
}

QJsonObject WorkerRpcServer::Impl::handleQuery(const QJsonValue &id,
                                               const QJsonObject &params,
                                               const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    QueryLimits limits;
    limits.maxRows = 1000;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 65536;
    limits.collectServerOutput = true;
    if (params.contains(QStringLiteral("limits"))) {
        if (!params.value(QStringLiteral("limits")).isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("limits must be an object"));
        }
        const QJsonObject limObj = params.value(QStringLiteral("limits")).toObject();
        if (limObj.contains(QStringLiteral("maxRows"))) {
            const int mr = limObj.value(QStringLiteral("maxRows")).toInt(-1);
            if (mr <= 0) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxRows"));
            }
            limits.maxRows = std::clamp(mr, 1, kMaxQueryRowsLimit);
        }
        if (limObj.contains(QStringLiteral("maxBytes"))) {
            const qint64 mb = static_cast<qint64>(limObj.value(QStringLiteral("maxBytes")).toDouble(-1.0));
            if (mb < 128) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxBytes"));
            }
            limits.maxBytes = std::clamp<qint64>(mb, 128, kMaxQueryBytesLimit);
        }
        if (limObj.contains(QStringLiteral("maxCellBytes"))) {
            const int mc = limObj.value(QStringLiteral("maxCellBytes")).toInt(-1);
            if (mc <= 0) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxCellBytes"));
            }
            limits.maxCellBytes = std::clamp(mc, 64, kMaxQueryCellBytesLimit);
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QVector<QPair<QString, bool>> statements;
    if (!isCommandDatabase(profile.driver)) {
        const auto dialect = connectionScriptDialect(profile);
        const QByteArray sqlBytes = sql.toUtf8();
        const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
        const auto spans = sql::splitStatements(
            source,
            dialect,
            {static_cast<std::size_t>(kMaxQueryBytesLimit), static_cast<std::size_t>(kMaxScriptStatements)});

        statements.reserve(static_cast<int>(spans.size()));
        for (const auto &span : spans) {
            const auto part = sql::statementSource(source, span, dialect);
            const QString text = QString::fromUtf8(part.data(), static_cast<int>(part.size())).trimmed();
            if (text.isEmpty())
                continue;
            const auto stmtDialect = sql::statementLexicalDialect(dialect, span);
            if (profile.readOnly && !isReadOnlySqlStatement(text, stmtDialect)) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation),
                                          QStringLiteral("read-only mode rejects non-read SQL statements"));
            }
            statements.append({text, span.compound});
        }
        if (statements.isEmpty()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("empty sql statement"));
        }
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const bool ticketExec = params.value(QStringLiteral("ticketExec")).toBool(false);
    QString reqSchema = params.value(QStringLiteral("schema")).toString().trimmed();
    if (!supportsSessionSchemaSwitch(profile.driver) || profile.http.enabled) {
        reqSchema.clear();
    }
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
        reqSchema,
    };

    QElapsedTimer timer;
    timer.start();

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, ticketExec);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (cancel && cancel->load()) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!reqSchema.isEmpty()) {
        try {
            applyQuerySchema(*lease, profile, reqSchema, cancel);
        } catch (const std::exception &ex) {
            lease.invalidate();
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
        }
    }

    QueryResult lastResult, lastGoodResult;
    bool hasGoodResult = false, leaseBroken = false;
    WorkerScriptErrorCollector scriptErrors; scriptErrors.enabled = params.value(QStringLiteral("continueOnError")).toBool(false);
    qint64 totalAffectedRows = 0; QJsonArray resultSetsJson;

    const auto appendResultSet = [&](int stmtIndex,
                                     const QString &stmtText,
                                     const QueryResult &stmtResult,
                                     qint64 stmtElapsedMs) {
        QStringList stmtTypes;
        QJsonArray stmtRows;
        serializeQueryRowsAndTypes(stmtResult, stmtTypes, stmtRows);
        resultSetsJson.append(QJsonObject{
            {QStringLiteral("statementIndex"), stmtIndex},
            {QStringLiteral("statementPreview"), stmtText.simplified().left(160)},
            {QStringLiteral("columns"), QJsonArray::fromStringList(stmtResult.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(stmtTypes)},
            {QStringLiteral("rows"), stmtRows},
            {QStringLiteral("affectedRows"), static_cast<qint64>(stmtResult.affectedRows)},
            {QStringLiteral("elapsedMs"), stmtElapsedMs},
            {QStringLiteral("truncated"), stmtResult.truncated},
            {QStringLiteral("cellTruncated"), stmtResult.cellTruncated},
            {QStringLiteral("error"), scrubWorkerSecret(stmtResult.error, profile.password)},
        });
    };

    try {
        if (isCommandDatabase(profile.driver)) {
            QElapsedTimer stmtTimer;
            stmtTimer.start();
            try {
                lastResult = lease->execute(sql, limits, cancel);
            } catch (const std::exception &ex) {
                lastResult.error = QString::fromUtf8(ex.what());
                lease.invalidate();
            }
            totalAffectedRows = lastResult.affectedRows;
            if (!lastResult.cancelled)
                appendResultSet(0, sql, lastResult, static_cast<qint64>(stmtTimer.elapsed()));
        } else {
            for (int i = 0; i < statements.size(); ++i) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                const auto &entry = statements.at(i);
                QElapsedTimer stmtTimer;
                stmtTimer.start();
                try {
                    lastResult = entry.second
                        ? lease->executeDefinition(entry.first, limits, cancel)
                        : lease->execute(entry.first, limits, cancel);
                } catch (const std::exception &ex) {
                    lastResult = QueryResult{}; lastResult.error = QString::fromUtf8(ex.what()); lastResult.cancelled = cancel && cancel->load();
                    if (!scriptErrors.enabled || lastResult.cancelled || !lease.get() || !lease->healthy() || isTransientDisconnectError(lastResult.error) || requiresSessionReconnectBeforeRetry(lastResult.error)) { leaseBroken = true; lease.invalidate(); }
                }
                const qint64 stmtElapsedMs = static_cast<qint64>(stmtTimer.elapsed());
                totalAffectedRows += lastResult.affectedRows;
                if (!lastResult.cancelled) appendResultSet(i, entry.first, lastResult, stmtElapsedMs);
                if (!lastResult.error.isEmpty() || lastResult.cancelled) {
                    if (scriptErrors.enabled && !lastResult.cancelled && !(cancel && cancel->load()) && !leaseBroken && lease.get() && lease->healthy() && !isTransientDisconnectError(lastResult.error) && !requiresSessionReconnectBeforeRetry(lastResult.error)) {
                        scriptErrors.recordFailure(i, scrubWorkerSecret(lastResult.error, profile.password)); lastResult.error.clear(); continue;
                    }
                    break;
                }
                lastGoodResult = lastResult; hasGoodResult = true;
            }
        }
    } catch (const std::exception &ex) {
        lease.invalidate();
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password),
            QJsonObject{{QStringLiteral("resultSets"), resultSetsJson}});
    }

    if (lastResult.cancelled || (cancel && cancel->load())) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!lastResult.error.isEmpty()) {
        if (isTransientDisconnectError(lastResult.error) ||
            requiresSessionReconnectBeforeRetry(lastResult.error)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(lastResult.error, profile.password),
            QJsonObject{{QStringLiteral("resultSets"), resultSetsJson}});
    }

    if (!profile.readOnly && containsDdlKeyword(sql) && !profile.id.trimmed().isEmpty()) {
        invalidateMetadataCaches(tenantUserId, profile.id, profile.database);
    }

    const QueryResult &primary = (scriptErrors.failedStatements > 0 && hasGoodResult) ? lastGoodResult : (scriptErrors.failedStatements > 0 ? QueryResult{} : lastResult);
    QStringList alignedTypes; QJsonArray jsonRows;
    serializeQueryRowsAndTypes(primary, alignedTypes, jsonRows);
    QJsonObject qOut{{QStringLiteral("columns"), QJsonArray::fromStringList(primary.columns)}, {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)}, {QStringLiteral("rows"), jsonRows}, {QStringLiteral("resultSets"), resultSetsJson}, {QStringLiteral("affectedRows"), static_cast<qint64>(totalAffectedRows)}, {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())}, {QStringLiteral("truncated"), primary.truncated}, {QStringLiteral("cellTruncated"), primary.cellTruncated}, {QStringLiteral("failedStatements"), scriptErrors.failedStatements}, {QStringLiteral("error"), scriptErrors.summary()}};
    appendQueryServerOutputJson(primary, qOut);
    return makeRpcSuccessObject(id, qOut);
}

QJsonObject WorkerRpcServer::Impl::handleSchema(const QJsonValue &id,
                                                const QJsonObject &params,
                                                const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const bool forceRefresh = params.value(QStringLiteral("forceRefresh")).toBool(false);
    const QString schemaCacheKey = tenantUserId + QLatin1Char('\n') + profile.id.trimmed() +
                                   QLatin1Char('\n') + profile.database;
    if (!forceRefresh && !profile.id.trimmed().isEmpty()) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        const auto it = schemaResultCache.find(schemaCacheKey);
        if (it != schemaResultCache.end()) {
            if (now - it->storedMs < MetadataSnapshot::ttlMs) {
                QJsonObject cachedObj = it->payload;
                cachedObj.insert(QStringLiteral("cached"), true);
                return makeRpcSuccessObject(id, cachedObj);
            }
            schemaResultCache.erase(it);
        }
    }

    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    QStringList databases;
    QStringList schemas;
    QJsonArray tablesJson;

    try {
        CatalogNode root;
        root.kind = QStringLiteral("connection");
        const CatalogResult rootCatalog = loadCatalog(*lease, profile, root, cancel);
        if (rootCatalog.cancelled || (cancel && cancel->load())) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (!rootCatalog.error.isEmpty()) {
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(rootCatalog.error, profile.password));
        }

        QVector<CatalogNode> databaseNodes;
        QVector<CatalogNode> topSchemaNodes;
        for (const auto &node : rootCatalog.nodes) {
            if (node.kind == QLatin1String("database")) {
                if (!node.name.isEmpty() && !databases.contains(node.name))
                    databases.append(node.name);
                databaseNodes.append(node);
            } else if (node.kind == QLatin1String("schema")) {
                if (!node.name.isEmpty() && !schemas.contains(node.name))
                    schemas.append(node.name);
                topSchemaNodes.append(node);
            }
        }

        const auto appendRelation = [&](const CatalogNode &relNode, const QString &fallbackSchema) {
            if (tablesJson.size() >= kMaxSchemaTables)
                return;

            QJsonArray colsJson;
            QString tableComment = relNode.comment;
            try {
                const TableDefinition def = readTableDefinition(*lease, profile, relNode, cancel, false);
                if (!def.comment.isEmpty())
                    tableComment = def.comment;
                for (const auto &col : def.columns) {
                    colsJson.append(QJsonObject{
                        {QStringLiteral("name"), col.name},
                        {QStringLiteral("type"), col.type},
                        {QStringLiteral("nullable"), col.nullable},
                        {QStringLiteral("primaryKey"), col.primaryKey > 0},
                    });
                }
            } catch (const std::exception &) {
                // Fall back to column catalog folder when full table definition is unavailable.
            }

            if (colsJson.isEmpty()) {
                CatalogNode colsFolder = relNode;
                colsFolder.kind = QStringLiteral("columns");
                const CatalogResult colsCat = loadCatalog(*lease, profile, colsFolder, cancel);
                if (colsCat.error.isEmpty() && !colsCat.cancelled) {
                    for (const auto &colNode : colsCat.nodes) {
                        if (colNode.kind != QLatin1String("column"))
                            continue;
                        colsJson.append(QJsonObject{
                            {QStringLiteral("name"), colNode.name},
                            {QStringLiteral("type"), colNode.detail},
                            {QStringLiteral("nullable"), !colNode.detail.contains(QStringLiteral("NOT NULL"), Qt::CaseInsensitive)},
                            {QStringLiteral("primaryKey"),
                             colNode.tableProperties.value(QStringLiteral("primaryKeyColumn")).toBool() ||
                             colNode.detail.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive)},
                        });
                    }
                }
            }

            const QString effectiveSchema = !relNode.schema.isEmpty() ? relNode.schema : fallbackSchema;
            tablesJson.append(QJsonObject{
                {QStringLiteral("schema"), effectiveSchema},
                {QStringLiteral("name"), relNode.name},
                {QStringLiteral("kind"), relNode.kind},
                {QStringLiteral("comment"), tableComment},
                {QStringLiteral("columns"), colsJson},
            });
        };

        const auto inspectFolderHost = [&](const CatalogNode &hostNode, const QString &fallbackSchema) {
            const CatalogResult hostCat = loadCatalog(*lease, profile, hostNode, cancel);
            if (hostCat.cancelled || !hostCat.error.isEmpty())
                return;
            for (const auto &child : hostCat.nodes) {
                if (tablesJson.size() >= kMaxSchemaTables || (cancel && cancel->load()))
                    break;
                if (child.kind == QLatin1String("tables") || child.kind == QLatin1String("views")) {
                    const CatalogResult items = loadCatalog(*lease, profile, child, cancel);
                    if (items.cancelled || !items.error.isEmpty())
                        continue;
                    for (const auto &rel : items.nodes) {
                        if (tablesJson.size() >= kMaxSchemaTables || (cancel && cancel->load()))
                            break;
                        if (rel.kind == QLatin1String("table") || rel.kind == QLatin1String("view"))
                            appendRelation(rel, fallbackSchema);
                    }
                } else if (child.kind == QLatin1String("table") || child.kind == QLatin1String("view")) {
                    appendRelation(child, fallbackSchema);
                }
            }
        };

        if (!databaseNodes.isEmpty()) {
            CatalogNode targetDb = databaseNodes.first();
            if (!profile.database.isEmpty() && !isFileDatabase(profile.driver)) {
                bool found = false;
                for (const auto &dn : databaseNodes) {
                    if (dn.name == profile.database) {
                        targetDb = dn;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    targetDb = CatalogNode{};
                    targetDb.kind = QStringLiteral("database");
                    targetDb.name = profile.database;
                    targetDb.database = profile.database;
                    databases.prepend(profile.database);
                }
            }

            const CatalogResult dbCat = loadCatalog(*lease, profile, targetDb, cancel);
            if (dbCat.cancelled || (cancel && cancel->load())) {
                lease.invalidate();
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                          QStringLiteral("request cancelled"));
            }

            QVector<CatalogNode> innerSchemas;
            bool hasDirectRelations = false;
            for (const auto &node : dbCat.nodes) {
                if (node.kind == QLatin1String("schema")) {
                    innerSchemas.append(node);
                    if (!node.name.isEmpty() && !schemas.contains(node.name))
                        schemas.append(node.name);
                } else if (node.kind == QLatin1String("tables") || node.kind == QLatin1String("views")) {
                    hasDirectRelations = true;
                }
            }

            if (!innerSchemas.isEmpty()) {
                int visitedSchemas = 0;
                for (const auto &schemaNode : innerSchemas) {
                    if (visitedSchemas >= kMaxSchemaNamespaces || tablesJson.size() >= kMaxSchemaTables)
                        break;
                    if (isSystemCatalogNode(profile.driver, schemaNode))
                        continue;
                    ++visitedSchemas;
                    inspectFolderHost(schemaNode, schemaNode.name);
                }
            } else if (hasDirectRelations) {
                const QString fallbackSchema = !targetDb.schema.isEmpty() ? targetDb.schema : targetDb.name;
                if (!fallbackSchema.isEmpty() && !schemas.contains(fallbackSchema))
                    schemas.append(fallbackSchema);
                inspectFolderHost(targetDb, fallbackSchema);
            }
        } else if (!topSchemaNodes.isEmpty()) {
            int visitedSchemas = 0;
            for (const auto &schemaNode : topSchemaNodes) {
                if (visitedSchemas >= kMaxSchemaNamespaces || tablesJson.size() >= kMaxSchemaTables)
                    break;
                if (isSystemCatalogNode(profile.driver, schemaNode))
                    continue;
                ++visitedSchemas;
                inspectFolderHost(schemaNode, schemaNode.name);
            }
        }
    } catch (const std::exception &ex) {
        lease.invalidate();
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (cancel && cancel->load()) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QJsonObject schemaPayload{
        {QStringLiteral("databases"), QJsonArray::fromStringList(databases)},
        {QStringLiteral("schemas"), QJsonArray::fromStringList(schemas)},
        {QStringLiteral("tables"), tablesJson},
        {QStringLiteral("cached"), false},
    };
    if (!profile.id.trimmed().isEmpty()) {
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        trimOldestCacheEntry(schemaResultCache, kMaxMetadataCacheEntries);
        schemaResultCache.insert(schemaCacheKey, CachedJsonEntry{
            tenantUserId,
            profile.id.trimmed(),
            profile.database,
            schemaPayload,
            QDateTime::currentMSecsSinceEpoch(),
        });
    }

    return makeRpcSuccessObject(id, schemaPayload);
}

QJsonObject WorkerRpcServer::Impl::handlePolicyCheck(const QJsonValue &id, const QJsonObject &params) {
    const DatabaseKind kind = parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString());
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    const ConnectionEnvironment env = connectionEnvironmentFromKey(
        params.value(QStringLiteral("environment")).toString());

    SqlPolicyRuleSet ruleSet = defaultEnterpriseSqlPolicyRuleSet();
    if (params.contains(QStringLiteral("ruleSet")) && !params.value(QStringLiteral("ruleSet")).isNull()) {
        if (!params.value(QStringLiteral("ruleSet")).isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("ruleSet must be an object"));
        }
        const QJsonObject rsObj = params.value(QStringLiteral("ruleSet")).toObject();
        const QJsonArray rulesArr = rsObj.value(QStringLiteral("rules")).toArray();
        if (rsObj.contains(QStringLiteral("rules")) && !rsObj.value(QStringLiteral("rules")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("ruleSet.rules must be an array"));
        }
        if (!rulesArr.isEmpty()) {
            QString parseErr;
            ruleSet = parseSqlPolicyRuleSet(rsObj, &parseErr);
            if (!parseErr.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          parseErr);
            }
        } else if (rsObj.contains(QStringLiteral("maxWriteStatementsPerRun"))) {
            const int maxWrites = rsObj.value(QStringLiteral("maxWriteStatementsPerRun")).toInt(-1);
            if (maxWrites <= 0 || maxWrites > 10000) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid maxWriteStatementsPerRun"));
            }
            ruleSet.maxWriteStatementsPerRun = maxWrites;
        }
    }

    const SqlPolicyEvaluation eval = evaluateSqlPolicy(kind, env, sql, ruleSet);

    QJsonArray violationsJson;
    for (const auto &v : eval.violations) {
        violationsJson.append(QJsonObject{
            {QStringLiteral("statementIndex"), v.statementIndex},
            {QStringLiteral("line"), v.line},
            {QStringLiteral("ruleId"), v.ruleId},
            {QStringLiteral("statementPreview"), v.statementPreview},
            {QStringLiteral("reason"), v.reason},
            {QStringLiteral("action"), sqlPolicyActionKey(v.action)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("allowed"), eval.allowed},
            {QStringLiteral("requiresRollbackPlan"), eval.requiresRollbackPlan},
            {QStringLiteral("effectiveAction"), sqlPolicyActionKey(eval.effectiveAction)},
            {QStringLiteral("summary"), eval.summary},
            {QStringLiteral("violations"), violationsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleRollbackPlan(const QJsonValue &id, const QJsonObject &params) {
    const DatabaseKind kind = parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString());
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const PreChangeRollbackPlan plan = buildPreChangeRollbackPlan(kind, schema, sql);

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("supported"), plan.supported},
            {QStringLiteral("reversible"), plan.reversible},
            {QStringLiteral("operation"), plan.operation},
            {QStringLiteral("targetTable"), plan.targetTable},
            {QStringLiteral("snapshotBackupSql"), plan.snapshotBackupSql},
            {QStringLiteral("affectedPreviewSql"), plan.affectedPreviewSql},
            {QStringLiteral("rollbackSql"), plan.rollbackSql},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(plan.warnings)},
        });
}

QJsonObject WorkerRpcServer::Impl::handleFormatSql(const QJsonValue &id, const QJsonObject &params) {
    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    DatabaseKind kind = DatabaseKind::SQLite;
    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    if (!driverStr.isEmpty()) { kind = parseWorkerDriverKind(driverStr); if (kind == DatabaseKind::Unknown) return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), QStringLiteral("unsupported driver")); }
    kind = resolveWorkerDialectOverride(params, kind, parseWorkerDriverKind);

    const QByteArray utf8 = sql.toUtf8();
    const auto frontend = compilerProfileFor(kind, {});
    if (frontend) {
        sql::compiler::FormatStyle style;
        style.blankLinesBetweenStatements = 1;
        style.maxEmptyLines = 1; applyWorkerFormatStyleOptions(params, style);
        sql::compiler::FormatOptions options;
        options.allowIncompleteParentheses = true;
        options.language.extension = frontend->extension;
        if (kind == DatabaseKind::SQLite)
            configureSqliteCompiler(options.language);
        options.language.limits.sourceBytes = 1024 * 1024;
        options.maxOutputBytes = 4 * 1024 * 1024;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        options.shouldStop = [deadline] {
            return std::chrono::steady_clock::now() >= deadline;
        };
        try {
            const sql::compiler::FormatResult formattedResult = sql::cst::formatSqlPreferred(
                frontend->dialect,
                utf8.toStdString(),
                style,
                options);
            if (formattedResult.ok() && !formattedResult.sql.empty()) {
                return makeRpcSuccessObject(
                    id,
                    QJsonObject{
                        {QStringLiteral("formattedSql"),
                         QString::fromUtf8(formattedResult.sql.data(), static_cast<int>(formattedResult.sql.size()))},
                    });
            }
        } catch (...) {
            // Fall back to lexical formatter below on unexpected compiler errors.
        }
    }

    try {
        const sql::Dialect dialect = scriptDialect(kind);
        const std::string formatted = sql::format(
            std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
            dialect);

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("formattedSql"), QString::fromUtf8(formatted.data(), static_cast<int>(formatted.size()))},
            });
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            QString::fromUtf8(ex.what()));
    }
}

QJsonObject WorkerRpcServer::Impl::handleHealthInspect(const QJsonValue &id,
                                                       const QJsonObject &params,
                                                       const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const HealthInspectionReport report = runDatabaseHealthInspection(profile, cancel);
    if (report.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!report.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(report.error, profile.password));
    }

    QJsonArray findingsJson;
    for (const auto &f : report.findings) {
        findingsJson.append(QJsonObject{
            {QStringLiteral("category"), inspectionCategoryKey(f.category)},
            {QStringLiteral("severity"), inspectionSeverityKey(f.severity)},
            {QStringLiteral("title"), f.title},
            {QStringLiteral("detail"), scrubWorkerSecret(f.detail, profile.password)},
            {QStringLiteral("recommendation"), f.recommendation},
            {QStringLiteral("metricValue"), f.metricValue},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("connectionId"), report.connectionId},
            {QStringLiteral("connectionName"), report.connectionName},
            {QStringLiteral("driver"), databaseKindKey(report.driver)},
            {QStringLiteral("capturedAtUtcIso"), report.capturedAtUtcIso},
            {QStringLiteral("score"), report.score},
            {QStringLiteral("summary"), scrubWorkerSecret(report.summary, profile.password)},
            {QStringLiteral("findings"), findingsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleDbMonitor(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QJsonObject metricsJson{
        {QStringLiteral("activeConnections"), static_cast<qint64>(snapshot.metrics.activeConnections)},
        {QStringLiteral("activeQueries"), static_cast<qint64>(snapshot.metrics.activeQueries)},
        {QStringLiteral("qpsEstimate"), snapshot.metrics.qpsEstimate},
        {QStringLiteral("bufferHitRatio"), snapshot.metrics.bufferHitRatio},
        {QStringLiteral("blockedSessions"), static_cast<qint64>(snapshot.metrics.blockedSessions)},
        {QStringLiteral("capturedAtUtcMs"), static_cast<qint64>(snapshot.metrics.capturedAtUtcMs)},
    };

    QJsonArray sessionsJson;
    for (const auto &s : snapshot.sessions) {
        sessionsJson.append(QJsonObject{
            {QStringLiteral("sessionId"), s.sessionId},
            {QStringLiteral("user"), s.user},
            {QStringLiteral("host"), s.host},
            {QStringLiteral("database"), s.database},
            {QStringLiteral("command"), s.command},
            {QStringLiteral("state"), s.state},
            {QStringLiteral("durationMs"), static_cast<qint64>(s.durationMs)},
            {QStringLiteral("waitEvent"), s.waitEvent},
            {QStringLiteral("blockingSessionId"), s.blockingSessionId},
            {QStringLiteral("sqlText"), s.sqlText},
        });
    }

    QJsonArray locksJson;
    for (const auto &l : snapshot.locks) {
        locksJson.append(QJsonObject{
            {QStringLiteral("blockedSessionId"), l.blockedSessionId},
            {QStringLiteral("blockingSessionId"), l.blockingSessionId},
            {QStringLiteral("waitResource"), l.waitResource},
            {QStringLiteral("waitType"), l.waitType},
            {QStringLiteral("waitMs"), static_cast<qint64>(l.waitMs)},
            {QStringLiteral("blockedSql"), l.blockedSql},
            {QStringLiteral("blockingSql"), l.blockingSql},
        });
    }

    QJsonArray treeJson;
    for (const auto &node : snapshot.blockingTree)
        treeJson.append(serializeBlockingNode(node));

    QJsonArray slowJson;
    for (const auto &q : snapshot.slowQueries) {
        slowJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("metrics"), metricsJson},
            {QStringLiteral("sessions"), sessionsJson},
            {QStringLiteral("lockEdges"), locksJson},
            {QStringLiteral("blockingTree"), treeJson},
            {QStringLiteral("slowQueries"), slowJson},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(snapshot.warnings)},
        });
}

QJsonObject WorkerRpcServer::Impl::handleSlowSql(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    int limit = 50;
    if (params.contains(QStringLiteral("limit"))) {
        limit = params.value(QStringLiteral("limit")).toInt(-1);
        if (limit <= 0) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid limit"));
        }
        limit = std::clamp(limit, 1, kMaxSlowSqlLimit);
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QJsonArray entriesJson;
    const int count = std::min<int>(limit, snapshot.slowQueries.size());
    for (int i = 0; i < count; ++i) {
        const auto &q = snapshot.slowQueries.at(i);
        entriesJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(id, QJsonObject{{QStringLiteral("entries"), entriesJson}});
}

QJsonObject WorkerRpcServer::Impl::handleKillSession(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sessionId = params.value(QStringLiteral("sessionId")).toString().trimmed();
    if (sessionId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sessionId"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const bool queryOnly = params.value(QStringLiteral("queryOnly")).toBool(true);
    try {
        const QString err = terminateDbSession(profile, sessionId, queryOnly, cancel);
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (!err.isEmpty()) {
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(err, profile.password));
        }
    } catch (const std::invalid_argument &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::InvalidParams),
            QString::fromUtf8(ex.what()));
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("killed"), true},
            {QStringLiteral("message"), QStringLiteral("session terminated")},
        });
}

QJsonObject WorkerRpcServer::Impl::handleServerOpsParse(const QJsonValue &id, const QJsonObject &params) {
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed().toLower();
    if (kind.isEmpty() || !params.value(QStringLiteral("rawOutput")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("kind and rawOutput are required"));
    }

    const QString rawOutput = params.value(QStringLiteral("rawOutput")).toString();
    QJsonObject summary;
    QJsonArray items;
    QJsonArray diagnostics;

    const auto appendDiagnostics = [&diagnostics](const QVector<ConfigDiagnostic> &list) {
        for (const auto &d : list) {
            diagnostics.append(QJsonObject{
                {QStringLiteral("line"), d.line},
                {QStringLiteral("severity"), d.severity},
                {QStringLiteral("message"), d.message},
            });
        }
    };

    if (kind == QLatin1String("processes")) {
        const auto rows = parsePsAuxOutput(rawOutput);
        summary.insert(QStringLiteral("count"), rows.size());
        for (const auto &r : rows) {
            items.append(QJsonObject{
                {QStringLiteral("user"), r.user},
                {QStringLiteral("pid"), r.pid},
                {QStringLiteral("cpu"), r.cpu},
                {QStringLiteral("mem"), r.mem},
                {QStringLiteral("stat"), r.stat},
                {QStringLiteral("command"), r.command},
            });
        }
    } else if (kind == QLatin1String("systemd") ||
               kind == QLatin1String("systemd_unit") ||
               kind == QLatin1String("systemd_units")) {
        const bool looksLikeUnitFile =
            kind == QLatin1String("systemd_unit") ||
            (kind != QLatin1String("systemd_units") &&
             (rawOutput.contains(QStringLiteral("[Unit]")) ||
              rawOutput.contains(QStringLiteral("[Service]")) ||
              rawOutput.contains(QStringLiteral("ExecStart="))));
        if (looksLikeUnitFile) {
            const SystemdUnitSummary unit = parseSystemdUnit(rawOutput);
            summary.insert(QStringLiteral("sections"), QJsonArray::fromStringList(unit.sections));
            summary.insert(QStringLiteral("description"), unit.description);
            summary.insert(QStringLiteral("execStart"), unit.execStart);
            summary.insert(QStringLiteral("serviceType"), unit.serviceType);
            appendDiagnostics(unit.diagnostics);
        } else {
            const auto units = parseSystemdUnitsOutput(rawOutput);
            summary.insert(QStringLiteral("count"), units.size());
            for (const auto &u : units) {
                items.append(QJsonObject{
                    {QStringLiteral("unit"), u.unit},
                    {QStringLiteral("load"), u.load},
                    {QStringLiteral("active"), u.active},
                    {QStringLiteral("sub"), u.sub},
                    {QStringLiteral("description"), u.description},
                });
            }
        }
    } else if (kind == QLatin1String("docker")) {
        const auto containers = parseDockerPsOutput(rawOutput);
        summary.insert(QStringLiteral("count"), containers.size());
        for (const auto &c : containers) {
            items.append(QJsonObject{
                {QStringLiteral("id"), c.id},
                {QStringLiteral("name"), c.name},
                {QStringLiteral("image"), c.image},
                {QStringLiteral("status"), c.status},
                {QStringLiteral("ports"), c.ports},
            });
        }
    } else if (kind == QLatin1String("nginx")) {
        const NginxConfigSummary cfg = parseNginxConfig(rawOutput);
        summary.insert(QStringLiteral("servers"), QJsonArray::fromStringList(cfg.servers));
        summary.insert(QStringLiteral("upstreams"), QJsonArray::fromStringList(cfg.upstreams));
        summary.insert(QStringLiteral("listens"), QJsonArray::fromStringList(cfg.listens));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("frp")) {
        const FrpConfigSummary cfg = parseFrpConfig(rawOutput);
        summary.insert(QStringLiteral("format"), cfg.format);
        summary.insert(QStringLiteral("serverAddr"), cfg.serverAddr);
        summary.insert(QStringLiteral("bindOrServerPort"), cfg.bindOrServerPort);
        summary.insert(QStringLiteral("proxies"), QJsonArray::fromStringList(cfg.proxies));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("dns")) {
        const auto entries = parseDnsInspectOutput(rawOutput);
        summary.insert(QStringLiteral("count"), entries.size());
        for (const auto &e : entries) {
            items.append(QJsonObject{
                {QStringLiteral("source"), e.source},
                {QStringLiteral("directive"), e.directive},
                {QStringLiteral("value"), e.value},
                {QStringLiteral("detail"), e.detail},
            });
        }
    } else if (kind == QLatin1String("firewall")) {
        const FirewallInspectResult fw = parseFirewallInspectOutput(rawOutput);
        summary.insert(QStringLiteral("backend"), fw.backend);
        summary.insert(QStringLiteral("status"), fw.status);
        summary.insert(QStringLiteral("requiresPrivilege"), fw.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), fw.privilegeHint);
        for (const auto &r : fw.rules) {
            items.append(QJsonObject{
                {QStringLiteral("backend"), r.backend},
                {QStringLiteral("scope"), r.scope},
                {QStringLiteral("target"), r.target},
                {QStringLiteral("action"), r.action},
                {QStringLiteral("source"), r.source},
                {QStringLiteral("detail"), r.detail},
            });
        }
    } else if (kind == QLatin1String("python")) {
        const PythonInspectResult py = parsePythonInspectOutput(rawOutput);
        summary.insert(QStringLiteral("environmentCount"), py.environments.size());
        summary.insert(QStringLiteral("packageCount"), py.packages.size());
        for (const auto &env : py.environments) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("environment")},
                {QStringLiteral("name"), env.name},
                {QStringLiteral("kind"), env.kind},
                {QStringLiteral("version"), env.version},
                {QStringLiteral("path"), env.path},
                {QStringLiteral("active"), env.active},
            });
        }
        for (const auto &pkg : py.packages) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("package")},
                {QStringLiteral("name"), pkg.name},
                {QStringLiteral("version"), pkg.version},
            });
        }
    } else if (kind == QLatin1String("updates")) {
        const SystemUpdatesInspectResult upd = parseSystemUpdatesOutput(rawOutput);
        summary.insert(QStringLiteral("distro"), upd.distro);
        summary.insert(QStringLiteral("manager"), upd.manager);
        summary.insert(QStringLiteral("requiresPrivilege"), upd.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), upd.privilegeHint);
        for (const auto &u : upd.updates) {
            items.append(QJsonObject{
                {QStringLiteral("package"), u.package},
                {QStringLiteral("currentVersion"), u.currentVersion},
                {QStringLiteral("candidateVersion"), u.candidateVersion},
                {QStringLiteral("source"), u.source},
                {QStringLiteral("manager"), u.manager},
            });
        }
    } else if (kind == QLatin1String("files")) {
        const auto files = parseServerFileSearchOutput(rawOutput);
        summary.insert(QStringLiteral("count"), files.size());
        for (const auto &f : files) {
            items.append(QJsonObject{
                {QStringLiteral("path"), f.path},
                {QStringLiteral("directory"), f.directory},
                {QStringLiteral("fileName"), f.fileName},
            });
        }
    } else {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported server_ops_parse kind: %1").arg(kind));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("summary"), summary},
            {QStringLiteral("items"), items},
            {QStringLiteral("diagnostics"), diagnostics},
        });
}

QJsonObject WorkerRpcServer::Impl::handleCancel(const QJsonValue &id, const QJsonObject &params) {
    const QString requestId = params.value(QStringLiteral("requestId")).toString().trimmed();
    if (requestId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("requestId is required"));
    }

    const bool cancelled = triggerCancel(requestId);
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("cancelled"), cancelled},
        });
}

QJsonObject WorkerRpcServer::Impl::handleCatalog(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (params.contains(QStringLiteral("node")) &&
        !params.value(QStringLiteral("node")).isNull() &&
        !params.value(QStringLiteral("node")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("node must be an object"));
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const CatalogNode parentNode = params.value(QStringLiteral("node")).isObject()
        ? catalogNodeFromJson(params.value(QStringLiteral("node")).toObject(), QStringLiteral("connection"))
        : CatalogNode{};

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const bool forceRefresh = params.value(QStringLiteral("forceRefresh")).toBool(false);
    const QString catalogCacheKey = tenantUserId + QLatin1Char('\n') + profile.id.trimmed() +
                                    QLatin1Char('\n') + profile.database + QLatin1Char('\n') +
                                    parentNode.kind + QLatin1Char('\n') + parentNode.key + QLatin1Char('\n') +
                                    parentNode.name + QLatin1Char('\n') + parentNode.database + QLatin1Char('\n') +
                                    parentNode.schema + QLatin1Char('\n') + parentNode.object;
    if (!forceRefresh && !profile.id.trimmed().isEmpty()) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        const auto it = catalogResultCache.find(catalogCacheKey);
        if (it != catalogResultCache.end()) {
            if (now - it->storedMs < MetadataSnapshot::ttlMs) {
                QJsonObject cachedObj = it->payload;
                cachedObj.insert(QStringLiteral("cached"), true);
                return makeRpcSuccessObject(id, cachedObj);
            }
            catalogResultCache.erase(it);
        }
    }

    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    CatalogResult cat;
    try {
        cat = loadCatalog(*lease, profile, parentNode, cancel);
    } catch (const std::exception &ex) {
        lease.invalidate();
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (cat.cancelled || (cancel && cancel->load())) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!cat.error.isEmpty()) {
        if (isTransientDisconnectError(cat.error) ||
            requiresSessionReconnectBeforeRetry(cat.error)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(cat.error, profile.password));
    }

    QJsonArray nodesJson;
    for (const auto &n : std::as_const(cat.nodes))
        nodesJson.append(catalogNodeToJson(n));

    QJsonObject catalogPayload{
        {QStringLiteral("serverVersion"), cat.serverVersion},
        {QStringLiteral("truncated"), cat.truncated},
        {QStringLiteral("nodes"), nodesJson},
        {QStringLiteral("cached"), false},
    };
    if (!profile.id.trimmed().isEmpty() && !cat.truncated) {
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        trimOldestCacheEntry(catalogResultCache, kMaxCatalogCacheEntries);
        catalogResultCache.insert(catalogCacheKey, CachedJsonEntry{
            tenantUserId,
            profile.id.trimmed(),
            profile.database,
            catalogPayload,
            QDateTime::currentMSecsSinceEpoch(),
        });
    }

    return makeRpcSuccessObject(id, catalogPayload);
}

QJsonObject WorkerRpcServer::Impl::handleTableDetail(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();

    CatalogNode node;
    node.kind = kind.isEmpty() ? QStringLiteral("table") : kind;
    node.name = table;
    node.database = profile.database;
    node.schema = schema;
    node.object = table;

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    TableDefinition def;
    QString ddl;
    try {
        def = readTableDefinition(*lease, profile, node, cancel, true);
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (def.exists)
            ddl = composeTableStructureDdl(profile, def);
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        const QString errMsg = QString::fromUtf8(ex.what());
        if (isTransientDisconnectError(errMsg) ||
            requiresSessionReconnectBeforeRetry(errMsg)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(errMsg, profile.password));
    }

    QJsonObject defJson = tableDefinitionJson(def);
    const QJsonArray partitionsJson = tablePartitionsToJson(def.partitions);
    defJson.insert(QStringLiteral("partitions"), partitionsJson);
    defJson.insert(QStringLiteral("exists"), def.exists);
    defJson.insert(QStringLiteral("node"), catalogNodeToJson(def.node));

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("definition"), defJson},
            {QStringLiteral("ddl"), ddl},
            {QStringLiteral("columns"), defJson.value(QStringLiteral("columns")).toArray()},
            {QStringLiteral("objects"), defJson.value(QStringLiteral("objects")).toArray()},
            {QStringLiteral("partitions"), partitionsJson},
            {QStringLiteral("comment"), def.comment},
            {QStringLiteral("engine"), def.engine},
            {QStringLiteral("charset"), def.charset},
            {QStringLiteral("collation"), def.collation},
            {QStringLiteral("tablespace"), def.tablespace},
            {QStringLiteral("primaryKeyName"), def.primaryKeyName},
            {QStringLiteral("exists"), def.exists},
        });
}

QJsonObject WorkerRpcServer::Impl::handleStatementTemplate(const QJsonValue &id,
                                                           const QJsonObject &params,
                                                           const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    const QString templateKind = params.value(QStringLiteral("template")).toString().trimmed().toLower();
    if (templateKind != QLatin1String("select") &&
        templateKind != QLatin1String("count") &&
        templateKind != QLatin1String("insert") &&
        templateKind != QLatin1String("update") &&
        templateKind != QLatin1String("delete")) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported statement template: %1").arg(templateKind));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    if (kind == QLatin1String("materialized_view")) {
        kind = QStringLiteral("materializedView");
    } else if (kind.isEmpty()) {
        kind = QStringLiteral("table");
    }

    CatalogNode node;
    node.kind = kind;
    node.name = table;
    node.database = profile.database;
    node.schema = params.value(QStringLiteral("schema")).toString().trimmed();
    node.object = table;
    node.key = params.value(QStringLiteral("key")).toString().trimmed();

    const auto makeResult = [&](const QString &sqlText) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("sql"), sqlText},
                {QStringLiteral("template"), templateKind},
                {QStringLiteral("table"), table},
                {QStringLiteral("schema"), node.schema},
                {QStringLiteral("database"), profile.database},
            });
    };

    if (templateKind == QLatin1String("count")) {
        QString sql;
        if (node.kind == QLatin1String("table")) {
            try {
                TableTask task;
                task.node = node;
                task.action = TableAction::CountRows;
                sql = tableTaskSql(profile, task).trimmed();
            } catch (...) {
                sql.clear();
            }
        }
        if (sql.isEmpty()) {
            sql = QStringLiteral("SELECT COUNT(*) AS total_rows\nFROM %1")
                      .arg(tableQualifiedName(profile, node));
        }
        if (!sql.endsWith(QLatin1Char(';'))) {
            sql += QLatin1Char(';');
        }
        return makeResult(sql + QLatin1Char('\n'));
    }

    if (profile.driver == DatabaseKind::IoTDb &&
        node.kind == QLatin1String("view") &&
        templateKind == QLatin1String("select")) {
        QString sql = previewSql(profile, node).trimmed();
        if (!sql.isEmpty() && !sql.endsWith(QLatin1Char(';'))) {
            sql += QLatin1Char(';');
        }
        return makeResult(sql + QLatin1Char('\n'));
    }

    StatementTemplate stmtKind = StatementTemplate::Select;
    if (templateKind == QLatin1String("insert")) {
        stmtKind = StatementTemplate::Insert;
    } else if (templateKind == QLatin1String("update")) {
        stmtKind = StatementTemplate::Update;
    } else if (templateKind == QLatin1String("delete")) {
        stmtKind = StatementTemplate::Delete;
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    try {
        const TableDefinition def = readTableDefinition(*lease, profile, node, cancel, false);
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        QString sql;
        if (stmtKind == StatementTemplate::Select &&
            def.columns.isEmpty() &&
            node.kind != QLatin1String("table")) {
            sql = previewSql(profile, node).trimmed();
            if (!sql.isEmpty() && !sql.endsWith(QLatin1Char(';'))) {
                sql += QLatin1Char(';');
            }
            if (!sql.isEmpty()) {
                sql += QLatin1Char('\n');
            }
        } else {
            sql = statementTemplate(profile, def, stmtKind);
        }
        return makeResult(sql);
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        const QString errMsg = QString::fromUtf8(ex.what());
        if (isTransientDisconnectError(errMsg) ||
            requiresSessionReconnectBeforeRetry(errMsg)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(errMsg, profile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleTableDdlPreview(const QJsonValue &id, const QJsonObject &params) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }
    if (!params.value(QStringLiteral("after")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing after table definition"));
    }
    if (params.contains(QStringLiteral("before")) &&
        !params.value(QStringLiteral("before")).isNull() &&
        !params.value(QStringLiteral("before")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("before must be an object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const TableDefinition beforeDef = params.value(QStringLiteral("before")).isObject()
        ? parseWorkerTableDefinition(params.value(QStringLiteral("before")).toObject(), profile, params, true)
        : TableDefinition{};
    const TableDefinition afterDef = parseWorkerTableDefinition(
        params.value(QStringLiteral("after")).toObject(), profile, params, false);

    if (afterDef.node.object.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name in after definition"));
    }

    QStringList rawStatements;
    try {
        rawStatements = beforeDef.exists
            ? tableChangeSql(profile, beforeDef, afterDef)
            : QStringList{createTableSql(profile, afterDef)};
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    const auto [statements, previewSql] = formatSqlStatementsAndPreview(rawStatements);
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("statements"), QJsonArray::fromStringList(statements)},
            {QStringLiteral("previewSql"), previewSql},
        });
}

QJsonObject WorkerRpcServer::Impl::handleObjectSource(const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }
    if (!params.value(QStringLiteral("node")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing node object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    CatalogNode node = catalogNodeFromJson(params.value(QStringLiteral("node")).toObject(), QStringLiteral("view"));
    if (node.object.isEmpty())
        node.object = node.name;
    if (node.name.isEmpty())
        node.name = node.object;
    if (node.database.isEmpty())
        node.database = profile.database;
    if (node.object.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing object name in node"));
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    try {
        if (node.kind == QLatin1String("table")) {
            const TableDefinition def = readTableDefinition(*lease, profile, node, cancel, true);
            if (cancel && cancel->load()) {
                lease.invalidate();
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                          QStringLiteral("request cancelled"));
            }
            const QString ddl = def.exists ? composeTableStructureDdl(profile, def) : QString{};
            return makeRpcSuccessObject(
                id,
                QJsonObject{
                    {QStringLiteral("exists"), def.exists},
                    {QStringLiteral("kind"), def.node.kind.isEmpty() ? node.kind : def.node.kind},
                    {QStringLiteral("name"), def.node.name.isEmpty() ? node.name : def.node.name},
                    {QStringLiteral("schema"), def.node.schema.isEmpty() ? node.schema : def.node.schema},
                    {QStringLiteral("database"), def.node.database.isEmpty() ? node.database : def.node.database},
                    {QStringLiteral("sql"), ddl},
                    {QStringLiteral("sqlMode"), def.sqlMode},
                    {QStringLiteral("parameters"), QJsonArray{}},
                });
        }

        const SourceDefinition src = readSourceDefinition(*lease, profile, node, cancel);
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        QJsonArray paramsJson;
        for (const auto &p : src.parameters) {
            paramsJson.append(QJsonObject{
                {QStringLiteral("name"), p.name},
                {QStringLiteral("detail"), p.detail},
            });
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("exists"), src.exists},
                {QStringLiteral("kind"), src.node.kind.isEmpty() ? node.kind : src.node.kind},
                {QStringLiteral("name"), src.node.name.isEmpty() ? node.name : src.node.name},
                {QStringLiteral("schema"), src.node.schema.isEmpty() ? node.schema : src.node.schema},
                {QStringLiteral("database"), src.node.database.isEmpty() ? node.database : src.node.database},
                {QStringLiteral("sql"), src.sql},
                {QStringLiteral("sqlMode"), src.sqlMode},
                {QStringLiteral("parameters"), paramsJson},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        const QString errMsg = QString::fromUtf8(ex.what());
        if (isTransientDisconnectError(errMsg) ||
            requiresSessionReconnectBeforeRetry(errMsg)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(errMsg, profile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleDiagnoseSql(const QJsonValue &id,
                                                       const QJsonObject &params,
                                                       const Cancellation &cancel) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString()), parseWorkerDriverKind);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    if (sqlText.trimmed().isEmpty()) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxDiagnoseTotalBytes = 2 * 1024 * 1024;
    constexpr std::size_t kMaxDiagnoseStatementBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxDiagnoseTotalBytes) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 2 MiB diagnostic limit"));
    }

    const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const sql::Dialect splitDialect = scriptDialect(kind);
    const auto spans = sql::splitStatements(
        source,
        splitDialect,
        {kMaxDiagnoseTotalBytes, static_cast<std::size_t>(kMaxScriptStatements)});

    const auto dialect = frontend->dialect;
    std::unique_ptr<MetadataCatalog> catalog;
    if (hasCatalog)
        catalog = std::make_unique<MetadataCatalog>(snapshot);

    const auto makeNames = [&] {
        sql::compiler::NameResolutionContext ctx;
        ctx.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        QString resolvedSchema = schema;
        if (resolvedSchema.isEmpty() && hasCatalog) {
            resolvedSchema = !snapshot->schema.isEmpty()
                ? snapshot->schema
                : (!snapshot->searchPath.isEmpty() ? snapshot->searchPath.first() : QString());
        }
        ctx.schema = resolvedSchema.toStdString();
        ctx.dialect = dialect;
        ctx.sqlServerScalarsComplete = (dialect == sql::compiler::Dialect::SQLServer);
        return ctx;
    };
    std::unique_ptr<sql::compiler::ScriptContext> declarations;
    try {
        declarations = std::make_unique<sql::compiler::ScriptContext>(
            dialect, catalog.get(), makeNames());
    } catch (const std::exception &) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    QElapsedTimer timer;
    timer.start();

    QJsonArray diagnosticsJson;
    QJsonArray statementsJson;

    const auto appendDiagnostic = [&](const sql::compiler::Diagnostic &diag, std::size_t baseOffset) {
        const std::size_t startOff = baseOffset + diag.range.begin, endOff = baseOffset + std::max(diag.range.begin, diag.range.end);
        const auto [startLine, startCol] = lineIndex.lineAndColumn(startOff);
        const auto [endLine, endCol] = lineIndex.lineAndColumn(endOff);
        QJsonObject obj{{QStringLiteral("severity"), compilerDiagnosticSeverityKey(diag.code)}, {QStringLiteral("line"), startLine}, {QStringLiteral("column"), startCol}, {QStringLiteral("endLine"), endLine}, {QStringLiteral("endColumn"), endCol}, {QStringLiteral("message"), QString::fromStdString(diag.message)}, {QStringLiteral("code"), compilerDiagnosticCodeKey(diag.code)}};
        appendDiagnosticQuickFixesJson(diag, baseOffset, obj);
        diagnosticsJson.append(obj);
    };

    for (std::size_t i = 0; i < spans.size(); ++i) {
        if (i >= 64 || timer.elapsed() >= 250)
            break;

        const auto span = spans[i];
        if (span.begin > span.end || span.end > source.size())
            break;

        std::size_t stmtOffset = span.begin;
        while (stmtOffset < span.end) {
            const char ch = source[stmtOffset];
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
                break;
            ++stmtOffset;
        }
        const auto [stmtLine, stmtCol] = lineIndex.lineAndColumn(stmtOffset);
        Q_UNUSED(stmtCol);

        QString stmtKind;
        QString stmtState = QStringLiteral("not_covered");
        QStringList stmtObjects;

        if (span.end - span.begin > kMaxDiagnoseStatementBytes) {
            stmtState = QStringLiteral("limit_reached");
            statementsJson.append(QJsonObject{
                {QStringLiteral("index"), static_cast<int>(i)},
                {QStringLiteral("line"), stmtLine},
                {QStringLiteral("kind"), QStringLiteral("SQL")},
                {QStringLiteral("state"), stmtState},
                {QStringLiteral("objects"), QJsonArray{}},
            });
            continue;
        }

        try {
            sql::compiler::LanguageOptions options;
            options.extension = frontend->extension;
            if (dialect == sql::compiler::Dialect::SQLServer)
                options.sqlServerResultAnalysis = sql::compiler::SqlServerResultAnalysis::EmbeddedBatches;
            if (kind == DatabaseKind::SQLite)
                configureSqliteCompiler(options);
            options.setServerVersions(versions);
            options.limits.sourceBytes = kMaxDiagnoseStatementBytes;
            options.limits.tokens = 40000;
            options.limits.nodes = 20000;
            options.limits.nesting = 64;
            options.limits.diagnostics = 20; options.unreferencedOutputLimit = 256;
            options.shouldStop = [deadline] {
                return std::chrono::steady_clock::now() >= deadline;
            };

            sql::compiler::NameResolutionContext names = makeNames();
            if (dialect == sql::compiler::Dialect::SQLServer || sql::compiler::isMySqlDialect(dialect)) {
                names = declarations->namesAtStatement(std::move(names));
                declarations->applyLanguageOptions(options);
            }

            const auto original = sql::statementSource(source, span, splitDialect);
            const bool mysqlTrigger = span.compound && isMySqlFamily(kind) &&
                sql::isCreateTrigger(original, sql::Dialect::MySQL);
            const bool nativeMySqlTrigger = mysqlTrigger && dialect == sql::compiler::Dialect::MySQL &&
                options.extension == sql::compiler::SqlExtension::None;
            const bool postgresTrigger = span.compound && dialect == sql::compiler::Dialect::PostgreSQL &&
                sql::isCreateTrigger(original, sql::Dialect::PostgreSQL);
            const bool oraclePackage = span.compound && (usesOracleSql(kind) || kind == DatabaseKind::HighGo) &&
                sql::isPackageSpecification(original, sql::Dialect::Oracle);

            if (span.compound && kind != DatabaseKind::SQLite &&
                (!mysqlTrigger || nativeMySqlTrigger) && !postgresTrigger && !oraclePackage) {
                const bool sqlServerControl = dialect == sql::compiler::Dialect::SQLServer &&
                    !sql::isCompoundDefinition(original, sql::Dialect::SQLServer);
                auto routine = sqlServerControl
                    ? sql::compiler::compileSqlServerBatch(std::string(original), options, declarations.get(), names)
                    : sql::compiler::compileRoutine(dialect, std::string(original), options, declarations.get(), names);
                stmtKind = QString::fromLatin1(sql::compiler::routineKindLabel(
                    routine, sqlServerControl, dialect == sql::compiler::Dialect::PostgreSQL));
                const auto summary = sql::compiler::inspectRoutineSummary(routine);

                if (routine.ok() && !sqlServerControl) {
                    if (auto error = declarations->observe(routine))
                        routine.diagnostics.push_back(*error);
                }

                if (routine.ok()) {
                    stmtState = QStringLiteral("parsed");
                    QStringList routineName;
                    for (const auto &part : summary.name)
                        routineName << QString::fromStdString(part);
                    if (!routineName.isEmpty())
                        stmtObjects << routineName.join(QLatin1Char('.')).left(256);
                    for (const auto &node : routine.model.nodes) {
                        for (const auto &query : node.code.queries) {
                            for (const auto &table : query.tables) {
                                if (!table.query && !table.pseudo && !table.name.empty() && stmtObjects.size() < 32) {
                                    QStringList parts;
                                    for (const auto &part : table.name)
                                        parts << QString::fromStdString(part);
                                    const QString name = parts.join(QLatin1Char('.')).left(256);
                                    if (!stmtObjects.contains(name))
                                        stmtObjects << name;
                                }
                            }
                        }
                    }
                } else {
                    stmtState = QStringLiteral("not_covered");
                    for (const auto &diag : routine.diagnostics) {
                        if (diag.code == sql::compiler::DiagnosticCode::ResourceLimit ||
                            diag.code == sql::compiler::DiagnosticCode::Stopped) {
                            stmtState = QStringLiteral("limit_reached");
                        }
                        appendDiagnostic(diag, span.begin);
                    }
                }
            } else {
                auto result = sql::compiler::compile(
                    dialect, std::string(original), options, declarations.get(), std::move(names));
                if (result->ok()) {
                    for (auto root : result->model.roots) {
                        if (auto error = declarations->observe(result->model, root))
                            result->diagnostics.push_back(*error);
                    }
                }
                if (!result->ok()) {
                    for (const auto &token : result->tokens) {
                        if (token.kind == sql::compiler::TokenKind::Word) {
                            const QString word = QString::fromStdString(token.value).toUpper();
                            if (QStringList{QStringLiteral("SET"), QStringLiteral("USE"), QStringLiteral("BEGIN"),
                                            QStringLiteral("START"), QStringLiteral("COMMIT"), QStringLiteral("ROLLBACK"),
                                            QStringLiteral("DISCARD"), QStringLiteral("DO")}.contains(word)) {
                                declarations->invalidate();
                            }
                            break;
                        }
                    }
                }
                for (const auto &token : result->tokens) {
                    if (token.kind == sql::compiler::TokenKind::Word) {
                        stmtKind = QString::fromStdString(token.value).toUpper();
                        break;
                    }
                }

                if (result->ok()) {
                    stmtState = QStringLiteral("parsed");
                    const auto &statement = result->model[result->model.roots.front() - 1];
                    stmtKind = QString::fromLatin1(statement.ext().sqliteMaintenance
                        ? sql::compiler::sqliteMaintenanceName(statement.ext().sqliteMaintenance->action)
                        : statement.ext().sqlServerExecute ? "EXEC"
                        : statement.ext().sqlServerBulkInsert ? "BULK INSERT"
                        : statement.ext().tiDbRecovery ? sql::compiler::tiDbRecoveryName(statement.ext().tiDbRecovery->action)
                        : sql::compiler::statementKindName(statement.kind));

                    for (const auto &query : result->model) {
                        if (query.ddl && stmtObjects.size() < 32) {
                            QStringList parts;
                            for (const auto &name : query.ddl->name)
                                parts << QString::fromStdString(name);
                            const QString joined = parts.join(QLatin1Char('.')).left(256);
                            if (!joined.isEmpty() && !stmtObjects.contains(joined))
                                stmtObjects << joined;
                        }
                        for (const auto &table : query.tables) {
                            if (!table.query && !table.pseudo && !table.name.empty() && stmtObjects.size() < 32) {
                                QStringList parts;
                                for (const auto &name : table.name)
                                    parts << QString::fromStdString(name);
                                const QString joined = parts.join(QLatin1Char('.')).left(256);
                                if (!stmtObjects.contains(joined))
                                    stmtObjects << joined;
                            }
                        }
                    }
                } else {
                    stmtState = QStringLiteral("not_covered");
                    for (const auto &diag : result->diagnostics) {
                        if (diag.code == sql::compiler::DiagnosticCode::ResourceLimit ||
                            diag.code == sql::compiler::DiagnosticCode::Stopped) {
                            stmtState = QStringLiteral("limit_reached");
                        }
                        appendDiagnostic(diag, span.begin);
                    }
                }
                if (result && result->syntaxValid) detail::appendWorkerUnreferencedOutputs(*result, span.begin, lineIndex, diagnosticsJson);
            }
        } catch (const std::exception &ex) {
            stmtState = QStringLiteral("not_covered");
            diagnosticsJson.append(QJsonObject{
                {QStringLiteral("severity"), QStringLiteral("warning")},
                {QStringLiteral("line"), stmtLine},
                {QStringLiteral("column"), 1},
                {QStringLiteral("endLine"), stmtLine},
                {QStringLiteral("endColumn"), 1},
                {QStringLiteral("message"), QString::fromUtf8(ex.what())},
                {QStringLiteral("code"), QStringLiteral("internal_error")},
            });
        }

        statementsJson.append(QJsonObject{
            {QStringLiteral("index"), static_cast<int>(i)},
            {QStringLiteral("line"), stmtLine},
            {QStringLiteral("kind"), stmtKind.isEmpty() ? QStringLiteral("SQL") : stmtKind},
            {QStringLiteral("state"), stmtState},
            {QStringLiteral("objects"), QJsonArray::fromStringList(stmtObjects)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("diagnostics"), diagnosticsJson},
            {QStringLiteral("statements"), statementsJson},
            {QStringLiteral("metadataFresh"), hasCatalog},
            {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
        });
}

QJsonObject WorkerRpcServer::Impl::handleWarmMetadata(const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const bool forceRefresh = params.value(QStringLiteral("forceRefresh")).toBool(false);

    if (forceRefresh && !profile.id.trimmed().isEmpty()) {
        invalidateMetadataCaches(tenantUserId, profile.id, profile.database);
    }

    bool fromCache = false;
    QString metaErr;
    bool connErr = false;
    const MetadataSnapshotPtr snapshot = ensureMetadataSnapshot(
        tenantUserId, profile, schema, cancel, forceRefresh, &fromCache, &metaErr, &connErr);

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!snapshot) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(connErr ? WorkerRpcErrorCode::ConnectionFailed : WorkerRpcErrorCode::ExecutionError),
            metaErr.isEmpty() ? QStringLiteral("failed to collect metadata") : metaErr);
    }

    int tableCount = 0;
    int routineCount = 0;
    const QJsonObject tablesJson = buildMetadataTablesSummary(*snapshot, &tableCount, &routineCount, schema);

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("ready"), true},
            {QStringLiteral("fromCache"), fromCache},
            {QStringLiteral("database"), snapshot->database},
            {QStringLiteral("schema"), snapshot->schema},
            {QStringLiteral("serverVersion"), snapshot->serverVersion},
            {QStringLiteral("objectCount"), snapshot->objects.size()},
            {QStringLiteral("tableCount"), tableCount},
            {QStringLiteral("routineCount"), routineCount},
            {QStringLiteral("refreshedAtMs"), static_cast<qint64>(snapshot->refreshedMs)},
            {QStringLiteral("tables"), tablesJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleInvalidateMetadata(const QJsonValue &id,
                                                            const QJsonObject &params) {
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    const QString database = params.value(QStringLiteral("database")).toString().trimmed();
    if (connectionId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing connectionId"));
    }
    const int invalidated = invalidateMetadataCaches(tenantUserId, connectionId, database);
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("invalidated"), invalidated},
        });
}

QJsonObject WorkerRpcServer::Impl::handleCompleteSql(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString()), parseWorkerDriverKind);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const int cursorUtf16 = std::clamp(params.value(QStringLiteral("cursor")).toInt(sqlText.size()), 0, static_cast<int>(sqlText.size()));
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("from"), cursorUtf16},
                {QStringLiteral("to"), cursorUtf16},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("parsedScope"), false},
                {QStringLiteral("suppressed"), false},
                {QStringLiteral("truncated"), false},
                {QStringLiteral("items"), QJsonArray{}},
            });
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxCompleteSqlBytes = 512 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxCompleteSqlBytes) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 512 KiB completion limit"));
    }

    const std::size_t utf8Cursor = static_cast<std::size_t>(sqlText.left(cursorUtf16).toUtf8().size());

    std::size_t recentIdentBytes = 0;
    while (recentIdentBytes < utf8Cursor) {
        const unsigned char ch = static_cast<unsigned char>(
            sqlBytes.at(static_cast<int>(utf8Cursor - recentIdentBytes - 1)));
        const bool isIdent = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                             (ch >= '0' && ch <= '9') || ch == '_' || ch == '$';
        if (!isIdent)
            break;
        ++recentIdentBytes;
    }

    sql::compiler::CompletionOptions options;
    options.language.extension = frontend->extension;
    if (kind == DatabaseKind::SQLite)
        configureSqliteCompiler(options.language);
    options.language.setServerVersions(versions);
    options.language.limits.sourceBytes = kMaxCompleteSqlBytes;
    options.language.limits.tokens = 40000;
    options.language.limits.nodes = 20000;
    options.language.limits.nesting = 64;
    options.language.limits.diagnostics = 20;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    options.language.shouldStop = [deadline, &cancel] {
        return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
    };
    options.maxItems = static_cast<std::size_t>(std::clamp(params.value(QStringLiteral("maxItems")).toInt(128), 16, 160));
    options.recentInputBytes = recentIdentBytes;
    options.qualifyColumnsWithAlias = params.value(QStringLiteral("qualifyColumnsWithAlias")).toBool(false);
    options.automatic = params.value(QStringLiteral("automatic")).toBool(false);
    options.snippets = true;
    options.suggestSequenceNames = true;

    std::unique_ptr<MetadataCatalog> catalog;
    if (hasCatalog)
        catalog = std::make_unique<MetadataCatalog>(snapshot);

    sql::compiler::NameResolutionContext names;
    names.database = (hasCatalog && !snapshot->database.isEmpty())
        ? snapshot->database.toStdString()
        : lookupDb.toStdString();
    QString resolvedSchema = schema;
    if (resolvedSchema.isEmpty() && hasCatalog) {
        resolvedSchema = !snapshot->schema.isEmpty()
            ? snapshot->schema
            : (snapshot->searchPath.size() == 1 ? snapshot->searchPath.first() : QString());
    }
    names.schema = resolvedSchema.toStdString();
    names.dialect = frontend->dialect;
    names.sqlServerScalarsComplete = (frontend->dialect == sql::compiler::Dialect::SQLServer);

    sql::compiler::CompletionResult completed = sql::compiler::completeSql(
        frontend->dialect,
        sqlBytes.toStdString(),
        utf8Cursor,
        catalog.get(),
        std::move(names),
        std::move(options));

    QJsonArray itemsJson;
    for (const auto &item : completed.items) {
        const int itemFrom = utf8OffsetToUtf16(sqlBytes, item.replacement.begin);
        const int itemTo = utf8OffsetToUtf16(sqlBytes, item.replacement.end);
        const QByteArray insertBytes = QByteArray::fromStdString(item.insertText);
        const int itemCursorUtf16 = utf8OffsetToUtf16(insertBytes, item.cursor);
        const int itemSelEndUtf16 = utf8OffsetToUtf16(insertBytes, item.cursor + item.selection);
        const int itemSelectionUtf16 = std::max(0, itemSelEndUtf16 - itemCursorUtf16);
        itemsJson.append(QJsonObject{
            {QStringLiteral("label"), QString::fromStdString(item.label)},
            {QStringLiteral("insertText"), QString::fromUtf8(insertBytes)},
            {QStringLiteral("detail"), QString::fromStdString(item.detail)},
            {QStringLiteral("kind"), QString::fromLatin1(sql::compiler::completionKindName(item.kind))},
            {QStringLiteral("comment"), QString::fromStdString(item.comment)},
            {QStringLiteral("priority"), item.priority},
            {QStringLiteral("from"), itemFrom},
            {QStringLiteral("to"), itemTo},
            {QStringLiteral("cursor"), itemCursorUtf16},
            {QStringLiteral("selection"), itemSelectionUtf16},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("from"), utf8OffsetToUtf16(sqlBytes, completed.replacement.begin)},
            {QStringLiteral("to"), utf8OffsetToUtf16(sqlBytes, completed.replacement.end)},
            {QStringLiteral("metadataFresh"), hasCatalog || completed.metadataFresh},
            {QStringLiteral("parsedScope"), completed.parsedScope},
            {QStringLiteral("suppressed"), completed.suppressed},
            {QStringLiteral("truncated"), completed.truncated},
            {QStringLiteral("items"), itemsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleSymbolInfo(const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel) {
    if (!params.value(QStringLiteral("sql")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    DatabaseKind kind = parseWorkerDriverKind(driverStr);
    if (kind == DatabaseKind::Unknown && hasParsedProfile)
        kind = profile.driver;
    if (!driverStr.isEmpty() && kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported driver"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const int cursorUtf16 = std::clamp(
        params.value(QStringLiteral("cursor")).toInt(0),
        0,
        static_cast<int>(sqlText.size()));
    const QString explicitSymbol = params.value(QStringLiteral("symbol")).toString().trimmed();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    if (!snapshot || !snapshot->usable()) {
        return makeRpcSuccessObject(id, makeNotFoundSymbolInfoJson(cursorUtf16));
    }
    if (kind == DatabaseKind::Unknown)
        kind = snapshot->driver;

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxSymbolInfoSqlBytes = 512 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxSymbolInfoSqlBytes) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 512 KiB symbol_info limit"));
    }

    const sql::Dialect splitDialect = (kind != DatabaseKind::Unknown)
        ? scriptDialect(kind)
        : sql::Dialect::PostgreSQL;
    const std::vector<SymbolLexToken> tokens = tokenizeSqlForSymbols(sqlBytes, splitDialect);
    const std::size_t utf8Cursor = static_cast<std::size_t>(sqlText.left(cursorUtf16).toUtf8().size());

    int fromUtf16 = cursorUtf16;
    int toUtf16 = cursorUtf16;
    QStringList parts = extractSymbolChainAtCursor(tokens, utf8Cursor, sqlBytes, fromUtf16, toUtf16);
    if (!explicitSymbol.isEmpty()) {
        const std::vector<SymbolLexToken> symTokens = tokenizeSqlForSymbols(explicitSymbol.toUtf8(), splitDialect);
        QStringList explicitParts;
        for (const auto &tok : symTokens) {
            if (isSymbolIdentToken(tok) && !tok.text.isEmpty())
                explicitParts.append(tok.text);
        }
        if (explicitParts.isEmpty()) {
            const QStringList splitParts = explicitSymbol.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            for (const QString &p : splitParts)
                explicitParts.append(unquoteSqlIdentifierToken(p.trimmed()));
        }
        if (!explicitParts.isEmpty()) {
            if (parts.join(QLatin1Char('.')).compare(explicitParts.join(QLatin1Char('.')), Qt::CaseInsensitive) != 0) {
                fromUtf16 = cursorUtf16;
                toUtf16 = cursorUtf16;
            }
            parts = explicitParts;
        }
    }

    if (parts.isEmpty()) {
        return makeRpcSuccessObject(id, makeNotFoundSymbolInfoJson(cursorUtf16));
    }

    const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const auto spans = sql::splitStatements(source, splitDialect, {kMaxSymbolInfoSqlBytes, 64});
    QVector<QPair<QString, QString>> referencedTables;
    QHash<QString, QPair<QString, QString>> explicitAliases;
    QHash<QString, QPair<QString, QString>> tableNames;
    extractSqlTableBindings(tokens, spans, utf8Cursor, referencedTables, explicitAliases, tableNames);

    const QString preferredSchema = !schema.isEmpty() ? schema : snapshot->schema;
    const auto findRoutine = [&](const QString &sch, const QString &name) -> const MetadataObject * {
        const MetadataObject *fallback = nullptr;
        for (const auto &obj : snapshot->objects) {
            if (!isSymbolRoutineKind(obj.kind))
                continue;
            if (obj.name.compare(name, Qt::CaseInsensitive) != 0)
                continue;
            if (!sch.isEmpty()) {
                if (obj.schema.compare(sch, Qt::CaseInsensitive) == 0)
                    return &obj;
                continue;
            }
            if (!preferredSchema.isEmpty() && obj.schema.compare(preferredSchema, Qt::CaseInsensitive) == 0)
                return &obj;
            if (!fallback)
                fallback = &obj;
        }
        return fallback;
    };

    const auto findRelation = [&](const QString &sch, const QString &name) -> const MetadataObject * {
        const MetadataObject *fallback = nullptr;
        for (const auto &obj : snapshot->objects) {
            if (normalizeSymbolRelationKind(obj.kind).isEmpty())
                continue;
            if (obj.name.compare(name, Qt::CaseInsensitive) != 0)
                continue;
            if (!sch.isEmpty()) {
                if (obj.schema.compare(sch, Qt::CaseInsensitive) == 0)
                    return &obj;
                continue;
            }
            if (!preferredSchema.isEmpty() && obj.schema.compare(preferredSchema, Qt::CaseInsensitive) == 0)
                return &obj;
            if (!fallback)
                fallback = &obj;
        }
        return fallback;
    };

    const auto findColumn = [&](const MetadataObject &rel, const QString &colName) -> const MetadataColumn * {
        for (const auto &col : rel.columns) {
            if (col.name.compare(colName, Qt::CaseInsensitive) == 0)
                return &col;
        }
        return nullptr;
    };

    const MetadataObject *matchedRoutine = nullptr;
    const MetadataObject *matchedRelation = nullptr;
    const MetadataObject *matchedColumnRelation = nullptr;
    const MetadataColumn *matchedColumn = nullptr;

    if (parts.size() == 1) {
        const QString &target = parts[0];
        matchedRoutine = findRoutine(QString(), target);
        if (!matchedRoutine)
            matchedRelation = findRelation(QString(), target);
        if (!matchedRelation) {
            for (const auto &ref : referencedTables) {
                if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                        break;
                    }
                }
            }
        }
    } else if (parts.size() == 2) {
        const QString &qual = parts[0];
        const QString &target = parts[1];
        const QString qualKey = qual.toLower();
        if (explicitAliases.contains(qualKey)) {
            const auto ref = explicitAliases.value(qualKey);
            if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                if (const MetadataColumn *col = findColumn(*rel, target)) {
                    matchedColumnRelation = rel;
                    matchedColumn = col;
                }
            }
        }
        if (!matchedColumn)
            matchedRoutine = findRoutine(qual, target);
        if (!matchedColumn && !matchedRoutine)
            matchedRelation = findRelation(qual, target);
        if (!matchedColumn && !matchedRoutine && !matchedRelation) {
            if (tableNames.contains(qualKey)) {
                const auto ref = tableNames.value(qualKey);
                if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                    }
                }
            }
            if (!matchedColumn) {
                if (const MetadataObject *rel = findRelation(QString(), qual)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                    }
                }
            }
        }
    } else {
        const QString &p0 = parts[parts.size() - 3];
        const QString &p1 = parts[parts.size() - 2];
        const QString &p2 = parts[parts.size() - 1];
        if (const MetadataObject *rel = findRelation(p0, p1)) {
            if (const MetadataColumn *col = findColumn(*rel, p2)) {
                matchedColumnRelation = rel;
                matchedColumn = col;
            }
        }
        if (!matchedColumn)
            matchedRoutine = findRoutine(p1, p2);
        if (!matchedColumn && !matchedRoutine)
            matchedRelation = findRelation(p1, p2);
    }

    if (matchedRoutine) {
        QStringList paramParts;
        for (const auto &col : matchedRoutine->columns) {
            QString param = col.name;
            if (!col.type.isEmpty())
                param += (param.isEmpty() ? col.type : QLatin1Char(' ') + col.type);
            if (!param.isEmpty())
                paramParts.append(param);
        }
        const QString rKind = matchedRoutine->kind.trimmed().toLower();
        QString sig = matchedRoutine->name + QLatin1Char('(') + paramParts.join(QStringLiteral(", ")) + QLatin1Char(')');
        if (!matchedRoutine->type.isEmpty())
            sig += QStringLiteral(" -> ") + matchedRoutine->type;
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), rKind},
                {QStringLiteral("schema"), matchedRoutine->schema},
                {QStringLiteral("name"), matchedRoutine->name},
                {QStringLiteral("tableName"), QString()},
                {QStringLiteral("detail"), matchedRoutine->type.isEmpty() ? rKind : matchedRoutine->type},
                {QStringLiteral("comment"), matchedRoutine->comments},
                {QStringLiteral("columns"), QJsonArray{}},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), rKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    if (matchedRelation) {
        const QString relKind = normalizeSymbolRelationKind(matchedRelation->kind);
        QJsonArray colsJson;
        for (const auto &col : matchedRelation->columns) {
            colsJson.append(QJsonObject{
                {QStringLiteral("name"), col.name},
                {QStringLiteral("type"), col.type},
                {QStringLiteral("primaryKey"), matchedRelation->primaryKey.contains(col.name, Qt::CaseInsensitive)},
                {QStringLiteral("comment"), col.comments},
            });
        }
        const QString sig = matchedRelation->schema.isEmpty()
            ? matchedRelation->name
            : (matchedRelation->schema + QLatin1Char('.') + matchedRelation->name);
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), relKind},
                {QStringLiteral("schema"), matchedRelation->schema},
                {QStringLiteral("name"), matchedRelation->name},
                {QStringLiteral("tableName"), matchedRelation->name},
                {QStringLiteral("detail"), matchedRelation->type.isEmpty() ? relKind : matchedRelation->type},
                {QStringLiteral("comment"), matchedRelation->comments},
                {QStringLiteral("columns"), colsJson},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), relKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    if (matchedColumn && matchedColumnRelation) {
        const QString relKind = normalizeSymbolRelationKind(matchedColumnRelation->kind);
        const QString sig = matchedColumn->type.isEmpty()
            ? (matchedColumnRelation->name + QLatin1Char('.') + matchedColumn->name)
            : (matchedColumnRelation->name + QLatin1Char('.') + matchedColumn->name + QLatin1Char(' ') + matchedColumn->type);
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), QStringLiteral("column")},
                {QStringLiteral("schema"), matchedColumnRelation->schema},
                {QStringLiteral("name"), matchedColumn->name},
                {QStringLiteral("tableName"), matchedColumnRelation->name},
                {QStringLiteral("detail"), matchedColumn->type},
                {QStringLiteral("comment"), matchedColumn->comments},
                {QStringLiteral("columns"), QJsonArray{}},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), relKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    return makeRpcSuccessObject(id, makeNotFoundSymbolInfoJson(cursorUtf16));
}

QJsonObject WorkerRpcServer::Impl::handleOptimizeSql(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString()), parseWorkerDriverKind);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (!params.value(QStringLiteral("sql")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();
    if (kind == DatabaseKind::Unknown && hasCatalog)
        kind = snapshot->driver;
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxOptimizeSqlBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxOptimizeSqlBytes) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 1 MiB optimization limit"));
    }

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported compiler dialect"));
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    const auto makeFailedOptResult = [&](const QJsonArray &diags) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("elapsedMs"), 0.0},
                {QStringLiteral("baselineCost"), 0.0},
                {QStringLiteral("bestCost"), 0.0},
                {QStringLiteral("rulesApplied"), QJsonArray{}},
                {QStringLiteral("advice"), QJsonArray{}},
                {QStringLiteral("planReport"), QString()},
                {QStringLiteral("diagnostics"), diags},
            });
    };

    try {
        std::unique_ptr<MetadataCatalog> catalog;
        if (hasCatalog)
            catalog = std::make_unique<MetadataCatalog>(snapshot);

        sql::compiler::LanguageOptions langOpts;
        langOpts.extension = frontend->extension;
        if (kind == DatabaseKind::SQLite)
            configureSqliteCompiler(langOpts);
        langOpts.setServerVersions(versions);
        langOpts.limits.sourceBytes = kMaxOptimizeSqlBytes;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        langOpts.shouldStop = [deadline, &cancel] {
            return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
        };

        sql::compiler::NameResolutionContext names;
        names.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        names.schema = (!schema.isEmpty() ? schema : (hasCatalog ? snapshot->schema : QString())).toStdString();
        names.dialect = frontend->dialect;
        names.sqlServerScalarsComplete = (frontend->dialect == sql::compiler::Dialect::SQLServer);

        auto compiled = sql::compiler::compile(
            frontend->dialect,
            sqlBytes.toStdString(),
            langOpts,
            catalog.get(),
            std::move(names));
        if (!compiled || !compiled->ok()) {
            return makeFailedOptResult(compiled
                ? mapCompilerDiagnosticsJson(lineIndex, compiled->diagnostics)
                : QJsonArray{});
        }

        sql::optimizer::PlannerOptions plannerOpts;
        plannerOpts.maxTimeMs = 1000;
        plannerOpts.shouldStop = langOpts.shouldStop;

        const sql::optimizer::OptimizationResult opt =
            sql::optimizer::optimize(compiled->model, nullptr, plannerOpts);

        const double baselineCost =
            opt.baseline.root < opt.baseline.nodes.size()
                ? opt.baseline.nodes[opt.baseline.root].total.score(opt.weights)
                : 0.0;
        const double bestCost =
            opt.best.root < opt.best.nodes.size()
                ? opt.best.nodes[opt.best.root].total.score(opt.weights)
                : 0.0;

        QJsonArray rulesAppliedJson;
        QSet<QString> seenRules;
        for (const auto &ruleEvent : opt.rules) {
            const QString label = QString::fromStdString(ruleEvent.rule).trimmed();
            if (!label.isEmpty() && !seenRules.contains(label)) {
                seenRules.insert(label);
                rulesAppliedJson.append(label);
            }
        }

        QJsonArray adviceJson;
        for (const auto &adv : opt.advice) {
            const auto [advLine, advCol] = lineIndex.lineAndColumn(adv.origin.begin);
            Q_UNUSED(advCol);
            adviceJson.append(QJsonObject{
                {QStringLiteral("title"), QString::fromStdString(adv.title)},
                {QStringLiteral("detail"), QString::fromStdString(adv.detail)},
                {QStringLiteral("line"), advLine},
            });
        }

        QString planReport;
        if (opt.ok()) {
            try {
                planReport = QString::fromStdString(sql::optimizer::dumpOptimization(opt, 65536));
            } catch (const std::exception &) {
                planReport = QString();
            }
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("ok"), opt.ok()},
                {QStringLiteral("elapsedMs"), opt.elapsedMs},
                {QStringLiteral("baselineCost"), baselineCost},
                {QStringLiteral("bestCost"), bestCost},
                {QStringLiteral("rulesApplied"), rulesAppliedJson},
                {QStringLiteral("advice"), adviceJson},
                {QStringLiteral("planReport"), planReport},
                {QStringLiteral("diagnostics"), mapCompilerDiagnosticsJson(lineIndex, opt.diagnostics)},
            });
    } catch (const std::exception &ex) {
        return makeFailedOptResult(QJsonArray{QJsonObject{
            {QStringLiteral("severity"), QStringLiteral("error")},
            {QStringLiteral("line"), 1},
            {QStringLiteral("column"), 1},
            {QStringLiteral("endLine"), 1},
            {QStringLiteral("endColumn"), 1},
            {QStringLiteral("message"), QString::fromUtf8(ex.what())},
            {QStringLiteral("code"), QStringLiteral("internal_error")},
        }});
    }
}

QJsonObject WorkerRpcServer::Impl::handleConvertSql(const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    QString sourceDriverStr = params.value(QStringLiteral("sourceDriver")).toString().trimmed();
    if (sourceDriverStr.isEmpty())
        sourceDriverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    DatabaseKind srcKind = parseWorkerDriverKind(sourceDriverStr);
    if (srcKind == DatabaseKind::Unknown && hasParsedProfile) {
        srcKind = profile.driver;
        if (sourceDriverStr.isEmpty())
            sourceDriverStr = databaseKindKey(srcKind);
    }

    const QString targetDriverStr = params.value(QStringLiteral("targetDriver")).toString().trimmed();
    const DatabaseKind tgtKind = parseWorkerDriverKind(targetDriverStr);

    if (srcKind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing sourceDriver"));
    }
    if (tgtKind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing targetDriver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }
    if (sourceDriverStr.isEmpty())
        sourceDriverStr = databaseKindKey(srcKind);

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = srcKind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxConvertSqlBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxConvertSqlBytes) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 1 MiB conversion limit"));
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    auto versions = compilerServerVersions(profile);
    if (hasCatalog && snapshot->driver == srcKind)
        versions = compilerVersionsWithMetadata(versions, srcKind, lookupDb, snapshot);

    const auto srcProfile = compilerProfileFor(srcKind, versions);
    const auto tgtProfile = compilerProfileFor(tgtKind);
    if (!srcProfile || !tgtProfile) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported compiler dialect for conversion"));
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    try {
        sql::compiler::ConversionOptions opts;
        opts.language.extension = srcProfile->extension;
        if (srcKind == DatabaseKind::SQLite)
            configureSqliteCompiler(opts.language);
        opts.language.setServerVersions(versions);
        opts.language.limits.sourceBytes = kMaxConvertSqlBytes;

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        opts.language.shouldStop = [deadline, &cancel] {
            return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
        };

        opts.targetLanguage.emplace();
        opts.targetLanguage->extension = tgtProfile->extension;
        if (tgtKind == DatabaseKind::SQLite)
            configureSqliteCompiler(*opts.targetLanguage);
        opts.targetLanguage->limits.sourceBytes = opts.generation.maxBytes;
        opts.generation.shouldStop = opts.language.shouldStop;

        std::unique_ptr<MetadataCatalog> catalog;
        if (hasCatalog &&
            compilerDialectFor(snapshot->driver) == srcProfile->dialect &&
            compilerExtensionFor(snapshot->driver) == srcProfile->extension) {
            catalog = std::make_unique<MetadataCatalog>(snapshot);
            opts.catalog = catalog.get();
        }

        opts.names.dialect = srcProfile->dialect;
        opts.names.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        opts.names.schema = (!schema.isEmpty() ? schema : (hasCatalog ? snapshot->schema : QString())).toStdString();
        opts.names.sqlServerScalarsComplete = (srcProfile->dialect == sql::compiler::Dialect::SQLServer);
        opts.maxModelBytes = 0;

        const sql::compiler::ConversionResult conv = sql::compiler::convertSql(
            srcProfile->dialect,
            tgtProfile->dialect,
            sqlBytes.toStdString(),
            opts);

        QJsonArray notesJson;
        for (const auto &n : conv.notes)
            notesJson.append(QString::fromStdString(n));

        QJsonArray changesJson;
        for (const auto &c : conv.changes) {
            changesJson.append(QJsonObject{
                {QStringLiteral("statement"), static_cast<int>(c.statement)},
                {QStringLiteral("before"), QString::fromStdString(c.before)},
                {QStringLiteral("after"), QString::fromStdString(c.after)},
            });
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("ok"), conv.ok()},
                {QStringLiteral("targetValidated"), conv.targetValidated},
                {QStringLiteral("sourceDialect"), sourceDriverStr},
                {QStringLiteral("targetDialect"), targetDriverStr},
                {QStringLiteral("convertedSql"), QString::fromStdString(conv.sql)},
                {QStringLiteral("notes"), notesJson},
                {QStringLiteral("changes"), changesJson},
                {QStringLiteral("diagnostics"), mapCompilerDiagnosticsJson(lineIndex, conv.diagnostics)},
            });
    } catch (const std::exception &ex) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("targetValidated"), false},
                {QStringLiteral("sourceDialect"), sourceDriverStr},
                {QStringLiteral("targetDialect"), targetDriverStr},
                {QStringLiteral("convertedSql"), QString()},
                {QStringLiteral("notes"), QJsonArray{}},
                {QStringLiteral("changes"), QJsonArray{}},
                {QStringLiteral("diagnostics"), QJsonArray{QJsonObject{
                    {QStringLiteral("severity"), QStringLiteral("error")},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("column"), 1},
                    {QStringLiteral("endLine"), 1},
                    {QStringLiteral("endColumn"), 1},
                    {QStringLiteral("message"), QString::fromUtf8(ex.what())},
                    {QStringLiteral("code"), QStringLiteral("internal_error")},
                }}},
            });
    }
}

QJsonObject WorkerRpcServer::Impl::handleTableData(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DataPageRequest req;
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    req.node.kind = kind.isEmpty() ? QStringLiteral("table") : kind;
    req.node.name = table;
    req.node.object = table;
    req.node.schema = schema;
    req.node.database = profile.database;

    req.pageSize = 100;
    if (params.contains(QStringLiteral("pageSize")) && !params.value(QStringLiteral("pageSize")).isNull()) {
        const int ps = params.value(QStringLiteral("pageSize")).toInt(-1);
        if (ps <= 0) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid pageSize"));
        }
        req.pageSize = std::clamp(ps, 1, 500);
    }

    req.offset = 0;
    if (params.contains(QStringLiteral("offset")) && !params.value(QStringLiteral("offset")).isNull()) {
        const qint64 off = static_cast<qint64>(params.value(QStringLiteral("offset")).toDouble(-1.0));
        if (off < 0 || off > 1000000000) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid offset"));
        }
        req.offset = off;
    }

    req.filterExpression = params.value(QStringLiteral("filterExpression")).toString().trimmed();
    req.matchAny = params.value(QStringLiteral("matchAny")).toBool(false);

    if (params.contains(QStringLiteral("filters")) && !params.value(QStringLiteral("filters")).isNull()) {
        if (!params.value(QStringLiteral("filters")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("filters must be an array"));
        }
        const QJsonArray arr = params.value(QStringLiteral("filters")).toArray();
        if (arr.size() > maxDataFilterTerms) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("too many filter terms"));
        }
        for (const auto &v : arr) {
            if (!v.isObject()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("filter term must be an object"));
            }
            const QJsonObject fo = v.toObject();
            const QString col = fo.value(QStringLiteral("column")).toString().trimmed();
            if (col.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("filter term missing column"));
            }
            const QString opRaw = fo.contains(QStringLiteral("operation"))
                ? fo.value(QStringLiteral("operation")).toString()
                : fo.value(QStringLiteral("op")).toString();
            DataFilter op = DataFilter::Equal;
            if (!parseDataFilterOp(opRaw, op)) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("unsupported filter operation: %1").arg(opRaw));
            }
            req.filters.append(DataFilterTerm{col, op, fo.value(QStringLiteral("value")).toVariant()});
        }
    }

    if (params.contains(QStringLiteral("order")) && !params.value(QStringLiteral("order")).isNull()) {
        if (!params.value(QStringLiteral("order")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("order must be an array"));
        }
        const QJsonArray arr = params.value(QStringLiteral("order")).toArray();
        if (arr.size() > maxDataSortTerms) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("too many sort terms"));
        }
        for (const auto &v : arr) {
            if (!v.isObject()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("sort term must be an object"));
            }
            const QJsonObject so = v.toObject();
            const QString col = so.value(QStringLiteral("column")).toString().trimmed();
            if (col.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("sort term missing column"));
            }
            bool descending = so.value(QStringLiteral("descending")).toBool(
                so.value(QStringLiteral("desc")).toBool(false));
            if (so.contains(QStringLiteral("direction"))) {
                descending = so.value(QStringLiteral("direction")).toString().trimmed().compare(
                    QStringLiteral("desc"), Qt::CaseInsensitive) == 0;
            }
            req.order.append(DataSortTerm{col, descending});
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QElapsedTimer timer;
    timer.start();

    DataPageResult res;
    try {
        res = readDataPage(profile, req, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (res.cancelled || res.result.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString pageErr = !res.error.isEmpty() ? res.error : res.result.error;
    if (!pageErr.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(pageErr, profile.password));
    }

    QStringList alignedTypes;
    QJsonArray jsonRows;
    serializeQueryRowsAndTypes(res.result, alignedTypes, jsonRows);

    QStringList pkNames;
    const QVector<int> pkIndices = primaryKeyColumns(res.schema);
    pkNames.reserve(pkIndices.size());
    for (int idx : pkIndices) {
        if (idx >= 0 && idx < res.schema.columns.size())
            pkNames.append(res.schema.columns.at(idx).name);
    }

    QJsonObject protectedCols;
    QJsonArray autoIncCols;
    for (const auto &col : res.schema.columns) {
        if (!col.protectedReason.isEmpty() || !col.generatedExpression.isEmpty()) {
            const QString reason = !col.protectedReason.isEmpty()
                                       ? col.protectedReason
                                       : QStringLiteral("生成字段由数据库自动计算");
            protectedCols.insert(col.name, reason);
        }
        if (col.autoIncrement) {
            autoIncCols.append(col.name);
        }
    }

    QJsonArray versionsJson;
    for (const auto &v : res.versions) {
        versionsJson.append(v);
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("columns"), QJsonArray::fromStringList(res.result.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)},
            {QStringLiteral("rows"), jsonRows},
            {QStringLiteral("hasMore"), res.hasMore},
            {QStringLiteral("editable"), res.editable},
            {QStringLiteral("readOnlyReason"), res.readOnlyReason},
            {QStringLiteral("primaryKeyColumns"), QJsonArray::fromStringList(pkNames)},
            {QStringLiteral("protectedColumns"), protectedCols},
            {QStringLiteral("autoIncrementColumns"), autoIncCols},
            {QStringLiteral("versions"), versionsJson},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
            {QStringLiteral("truncated"), res.result.truncated},
            {QStringLiteral("cellTruncated"), res.result.cellTruncated},
            {QStringLiteral("error"), QString()},
        });
}

QJsonObject WorkerRpcServer::Impl::handleDataCommit(const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }
    if (!params.value(QStringLiteral("changes")).isArray()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("changes must be an array"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const bool previewOnly = params.value(QStringLiteral("previewOnly")).toBool(false);
    if (!previewOnly && profile.readOnly) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation),
                                  QStringLiteral("read-only mode rejects data modifications"));
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QJsonArray changesArr = params.value(QStringLiteral("changes")).toArray();
    if (changesArr.isEmpty()) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("inserted"), 0},
                {QStringLiteral("updated"), 0},
                {QStringLiteral("deleted"), 0},
                {QStringLiteral("rolledBack"), false},
                {QStringLiteral("previewSql"), QString()},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("error"), QString()},
            });
    }
    if (changesArr.size() > 1000) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("changes exceeds maximum of 1000 rows"));
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();

    CatalogNode node;
    node.kind = kind.isEmpty() ? QStringLiteral("table") : kind;
    node.name = table;
    node.object = table;
    node.schema = schema;
    node.database = profile.database;

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    TableDefinition tableDef;
    {
        DatabaseSessionPool::Lease lease;
        try {
            lease = sessionPool->acquire(poolKey, profile, false);
            tableDef = readTableDefinition(*lease, profile, node, cancel, false);
        } catch (const std::exception &ex) {
            if (cancel && cancel->load()) {
                lease.invalidate();
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                          QStringLiteral("request cancelled"));
            }
            const QString errMsg = QString::fromUtf8(ex.what());
            if (isTransientDisconnectError(errMsg) ||
                requiresSessionReconnectBeforeRetry(errMsg)) {
                lease.invalidate();
            }
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(errMsg, profile.password));
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (tableDef.columns.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                                  QStringLiteral("target table not found or has no columns"));
    }

    QVector<DataRowChange> rowChanges;
    rowChanges.reserve(changesArr.size());

    for (const auto &v : changesArr) {
        if (!v.isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("change entry must be an object"));
        }
        const QJsonObject co = v.toObject();
        DataRowChange change;

        if (co.value(QStringLiteral("state")).isDouble()) {
            const int st = co.value(QStringLiteral("state")).toInt(-1);
            if (st == static_cast<int>(DataRowState::Clean)) change.state = DataRowState::Clean;
            else if (st == static_cast<int>(DataRowState::Inserted)) change.state = DataRowState::Inserted;
            else if (st == static_cast<int>(DataRowState::Modified)) change.state = DataRowState::Modified;
            else if (st == static_cast<int>(DataRowState::Deleted)) change.state = DataRowState::Deleted;
            else {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid change state"));
            }
        } else {
            const QString st = co.value(QStringLiteral("state")).toString().trimmed().toLower();
            if (st == QLatin1String("clean")) change.state = DataRowState::Clean;
            else if (st == QLatin1String("inserted") || st == QLatin1String("insert")) change.state = DataRowState::Inserted;
            else if (st == QLatin1String("modified") || st == QLatin1String("updated") || st == QLatin1String("update")) change.state = DataRowState::Modified;
            else if (st == QLatin1String("deleted") || st == QLatin1String("delete")) change.state = DataRowState::Deleted;
            else {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid change state: %1").arg(st));
            }
        }

        if (co.value(QStringLiteral("original")).isArray()) {
            for (const auto &ov : co.value(QStringLiteral("original")).toArray())
                change.original.append(ov.toVariant());
        } else if (co.value(QStringLiteral("original")).isObject()) {
            change.original.resize(tableDef.columns.size());
            const QJsonObject origObj = co.value(QStringLiteral("original")).toObject();
            for (auto it = origObj.constBegin(); it != origObj.constEnd(); ++it) {
                const int idx = resolveTableColumnIndex(tableDef, it.key());
                if (idx >= 0)
                    change.original[idx] = it.value().toVariant();
            }
        }

        const bool valuesWereObject = co.value(QStringLiteral("values")).isObject();
        if (co.value(QStringLiteral("values")).isArray()) {
            for (const auto &vv : co.value(QStringLiteral("values")).toArray())
                change.values.append(vv.toVariant());
        } else if (valuesWereObject) {
            change.values = change.original;
            change.values.resize(tableDef.columns.size());
            const QJsonObject valsObj = co.value(QStringLiteral("values")).toObject();
            for (auto it = valsObj.constBegin(); it != valsObj.constEnd(); ++it) {
                const int idx = resolveTableColumnIndex(tableDef, it.key());
                if (idx >= 0) {
                    const auto &colDef = tableDef.columns.at(idx);
                    const bool isProtectedCol = !colDef.protectedReason.isEmpty() || !colDef.generatedExpression.isEmpty();
                    const QVariant val = it.value().toVariant();
                    if (change.state == DataRowState::Inserted && isProtectedCol && (!val.isValid() || val.isNull())) {
                        continue;
                    }
                    if (change.state == DataRowState::Modified && isProtectedCol && val == change.values.at(idx)) {
                        continue;
                    }
                    change.values[idx] = val;
                    change.touched.insert(idx);
                }
            }
        } else if (change.state == DataRowState::Deleted && !change.original.isEmpty()) {
            change.values = change.original;
        }

        if (change.values.size() < tableDef.columns.size() &&
            (change.state == DataRowState::Inserted || change.state == DataRowState::Deleted)) {
            change.values.resize(tableDef.columns.size());
        }

        if (co.contains(QStringLiteral("touched"))) {
            if (!co.value(QStringLiteral("touched")).isArray()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("touched must be an array"));
            }
            change.touched.clear();
            for (const auto &tv : co.value(QStringLiteral("touched")).toArray()) {
                if (tv.isDouble()) {
                    const int idx = tv.toInt(-1);
                    if (idx < 0 || idx >= tableDef.columns.size()) {
                        return makeRpcErrorObject(id,
                                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                                  QStringLiteral("touched index out of range"));
                    }
                    change.touched.insert(idx);
                } else if (tv.isString()) {
                    const int idx = resolveTableColumnIndex(tableDef, tv.toString());
                    if (idx < 0) {
                        return makeRpcErrorObject(id,
                                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                                  QStringLiteral("unknown touched column: %1").arg(tv.toString()));
                    }
                    change.touched.insert(idx);
                } else {
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                              QStringLiteral("invalid touched entry"));
                }
            }
        } else if (!valuesWereObject) {
            if (change.state == DataRowState::Inserted) {
                for (int i = 0; i < change.values.size() && i < tableDef.columns.size(); ++i) {
                    if (change.values.at(i).isValid() && !change.values.at(i).isNull())
                        change.touched.insert(i);
                }
            } else if (change.state == DataRowState::Modified) {
                const int n = std::min<int>(change.values.size(), change.original.size());
                for (int i = 0; i < n; ++i) {
                    if (change.values.at(i) != change.original.at(i))
                        change.touched.insert(i);
                }
            }
        }

        if (co.value(QStringLiteral("defaulted")).isArray()) {
            for (const auto &dv : co.value(QStringLiteral("defaulted")).toArray()) {
                if (dv.isDouble()) {
                    const int idx = dv.toInt(-1);
                    if (idx >= 0 && idx < tableDef.columns.size())
                        change.defaulted.insert(idx);
                } else if (dv.isString()) {
                    const int idx = resolveTableColumnIndex(tableDef, dv.toString());
                    if (idx >= 0)
                        change.defaulted.insert(idx);
                }
            }
        }

        change.version = co.value(QStringLiteral("version")).toString();
        rowChanges.append(std::move(change));
    }

    QStringList rawStatements;
    try {
        rawStatements = buildDataCommitPreviewStatements(profile, tableDef, rowChanges);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
    const auto [statements, previewSql] = formatSqlStatementsAndPreview(rawStatements);

    if (previewOnly) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("inserted"), 0},
                {QStringLiteral("updated"), 0},
                {QStringLiteral("deleted"), 0},
                {QStringLiteral("rolledBack"), false},
                {QStringLiteral("previewSql"), previewSql},
                {QStringLiteral("statements"), QJsonArray::fromStringList(statements)},
                {QStringLiteral("error"), QString()},
            });
    }

    const DataCommitResult res = commitDataChanges(profile, tableDef, rowChanges, cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!res.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(res.error, profile.password));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("inserted"), res.inserted},
            {QStringLiteral("updated"), res.updated},
            {QStringLiteral("deleted"), res.deleted},
            {QStringLiteral("rolledBack"), res.rolledBack},
            {QStringLiteral("previewSql"), previewSql},
            {QStringLiteral("statements"), QJsonArray::fromStringList(statements)},
            {QStringLiteral("error"), QString()},
        });
}

QJsonObject WorkerRpcServer::Impl::handleExplain(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    if ((profile.driver == DatabaseKind::SQLite || usesRemoteSqliteDialect(profile.driver)) &&
        schema.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0) {
        schema.clear();
    } else if (isMySqlFamily(profile.driver) && !schema.isEmpty() && schema == profile.database) {
        schema.clear();
    }
    QueryLimits limits;
    limits.maxRows = 1000;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 1024 * 1024;

    QElapsedTimer timer;
    timer.start();

    QueryResult res;
    try {
        res = readQueryPlan(profile, sql, limits, cancel, {}, schema);
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (res.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!res.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(res.error, profile.password));
    }

    QStringList alignedTypes;
    QJsonArray jsonRows;
    serializeQueryRowsAndTypes(res, alignedTypes, jsonRows);

    QStringList planLines;
    if (res.columns.size() == 1) {
        for (const auto &row : std::as_const(res.rows)) {
            if (!row.isEmpty())
                planLines.append(row.at(0).toString());
        }
    } else if (!res.rows.isEmpty()) {
        if (!res.columns.isEmpty())
            planLines.append(res.columns.join(QStringLiteral(" | ")));
        for (const auto &row : std::as_const(res.rows)) {
            QStringList cells;
            cells.reserve(row.size());
            for (const auto &cell : row) {
                cells.append((!cell.isValid() || cell.isNull()) ? QStringLiteral("NULL") : cell.toString());
            }
            planLines.append(cells.join(QStringLiteral(" | ")));
        }
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("columns"), QJsonArray::fromStringList(res.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)},
            {QStringLiteral("rows"), jsonRows},
            {QStringLiteral("planText"), planLines.join(QLatin1Char('\n'))},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
            {QStringLiteral("error"), QString()},
        });
}

namespace {

QVariant jsonValueToVariantCell(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return QVariant();
    if (val.isBool())
        return QVariant(val.toBool());
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::trunc(d) == d &&
            d >= static_cast<double>(std::numeric_limits<qint64>::min() / 2) &&
            d <= static_cast<double>(std::numeric_limits<qint64>::max() / 2)) {
            return QVariant(static_cast<qint64>(d));
        }
        return QVariant(d);
    }
    return QVariant(val.toString());
}

QString scrubTwoWorkerSecrets(QString msg, const QString &secret1, const QString &secret2) {
    msg = scrubWorkerSecret(std::move(msg), secret1);
    return scrubWorkerSecret(std::move(msg), secret2);
}

QString joinFormattedSqlStatements(const QStringList &rawStatements) {
    return formatSqlStatementsAndPreview(rawStatements).second;
}

QString schemaDiffKindKey(SchemaDiffKind kind) {
    switch (kind) {
    case SchemaDiffKind::Identical:
        return QStringLiteral("identical");
    case SchemaDiffKind::OnlyInSource:
        return QStringLiteral("only_source");
    case SchemaDiffKind::OnlyInTarget:
        return QStringLiteral("only_target");
    case SchemaDiffKind::Modified:
        return QStringLiteral("modified");
    }
    return QStringLiteral("identical");
}

QString dataDiffKindKey(DataRowDiffKind kind) {
    switch (kind) {
    case DataRowDiffKind::Identical:
        return QStringLiteral("identical");
    case DataRowDiffKind::OnlyInSource:
        return QStringLiteral("only_source");
    case DataRowDiffKind::OnlyInTarget:
        return QStringLiteral("only_target");
    case DataRowDiffKind::Different:
        return QStringLiteral("modified");
    }
    return QStringLiteral("identical");
}

QJsonArray serializeTableColumnsForCompare(const std::optional<TableDefinition> &tableOpt) {
    QJsonArray cols;
    if (!tableOpt)
        return cols;
    for (const auto &col : tableOpt->columns) {
        cols.append(QJsonObject{
            {QStringLiteral("name"), col.name},
            {QStringLiteral("type"), col.type},
            {QStringLiteral("nullable"), col.nullable},
            {QStringLiteral("primaryKey"), col.primaryKey > 0},
            {QStringLiteral("primaryKeyOrder"), col.primaryKey},
            {QStringLiteral("autoIncrement"), col.autoIncrement},
            {QStringLiteral("defaultValue"), col.defaultExpression},
            {QStringLiteral("comment"), col.comment},
        });
    }
    return cols;
}

QJsonObject serializeDependencyObject(const CatalogDependencyObject &obj) {
    return QJsonObject{
        {QStringLiteral("kind"), obj.kind},
        {QStringLiteral("database"), obj.database},
        {QStringLiteral("schema"), obj.schema},
        {QStringLiteral("object"), obj.object},
        {QStringLiteral("container"), obj.container},
        {QStringLiteral("detail"), obj.detail},
    };
}

} // namespace

QJsonObject WorkerRpcServer::Impl::handleTableActionSql(const QJsonValue &id,
                                                        const QJsonObject &params,
                                                        const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action != QLatin1String("rename") &&
        action != QLatin1String("copy_structure") &&
        action != QLatin1String("copy_data") &&
        action != QLatin1String("truncate") &&
        action != QLatin1String("drop") &&
        action != QLatin1String("drop_cascade") &&
        action != QLatin1String("refresh_mv") &&
        action != QLatin1String("call")) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported table action: %1").arg(action));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    if (kind == QLatin1String("materialized_view")) {
        kind = QStringLiteral("materializedView");
    } else if (kind.isEmpty()) {
        kind = QStringLiteral("table");
    }

    CatalogNode node;
    node.kind = kind;
    node.name = table;
    node.database = profile.database;
    node.schema = params.value(QStringLiteral("schema")).toString().trimmed();
    node.object = table;
    node.key = params.value(QStringLiteral("key")).toString().trimmed();

    const QString targetName = params.value(QStringLiteral("targetName")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();

    try {
        QString sql;

        if (action == QLatin1String("call")) {
            const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, profile.readOnly};
            DatabaseSessionPool::Lease lease = sessionPool->acquire(poolKey, profile, false);
            try {
                const SourceDefinition src = readSourceDefinition(*lease, profile, node, cancel);
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                sql = usesOracleSql(profile.driver)
                    ? oracleRoutineCallSql(profile, src, {})
                    : sourceCallSql(profile, src);
            } catch (const std::exception &ex) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                const QString errMsg = QString::fromUtf8(ex.what());
                if (isTransientDisconnectError(errMsg) || requiresSessionReconnectBeforeRetry(errMsg)) {
                    lease.invalidate();
                }
                throw;
            }
        } else if (action == QLatin1String("refresh_mv")) {
            sql = catalogObjectChangeSql(profile, node, CatalogObjectChange::RefreshMaterializedView);
        } else if (action == QLatin1String("drop") || action == QLatin1String("drop_cascade")) {
            const bool cascade = (action == QLatin1String("drop_cascade"));
            if (node.kind == QLatin1String("table")) {
                TableTask task;
                task.node = node;
                task.action = TableAction::Drop;
                task.cascade = cascade;
                sql = tableTaskSql(profile, task);
            } else {
                sql = catalogObjectChangeSql(
                    profile,
                    node,
                    cascade ? CatalogObjectChange::DropCascade : CatalogObjectChange::Drop);
                if (sql.trimmed().isEmpty()) {
                    sql = sourceDropSql(profile, node);
                }
            }
        } else if (action == QLatin1String("truncate")) {
            TableTask task;
            task.node = node;
            task.action = TableAction::Truncate;
            sql = tableTaskSql(profile, task);
        } else if (action == QLatin1String("rename")) {
            if (targetName.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("missing targetName for rename"));
            }
            if (node.kind == QLatin1String("table")) {
                TableTask task;
                task.node = node;
                task.action = TableAction::Rename;
                task.targetName = targetName;
                sql = tableTaskSql(profile, task);
            } else {
                sql = catalogObjectChangeSql(profile, node, CatalogObjectChange::Rename, targetName);
            }
        } else if (action == QLatin1String("copy_structure") || action == QLatin1String("copy_data")) {
            if (targetName.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("missing targetName for copy"));
            }
            const bool withData = (action == QLatin1String("copy_data"));
            TableTask validateTask;
            validateTask.node = node;
            validateTask.action = withData ? TableAction::CopyData : TableAction::CopyStructure;
            validateTask.targetName = targetName;
            validateTask.withData = withData;
            (void)tableTaskSql(profile, validateTask);

            CatalogNode destNode = node;
            destNode.name = targetName;
            destNode.object = targetName;
            destNode.key.clear();

            QStringList statements;
            const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, true};
            DatabaseSessionPool::Lease lease = sessionPool->acquire(poolKey, profile, false);
            try {
                const TableDefinition srcDef = readTableDefinition(*lease, profile, node, cancel, true);
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                if (!srcDef.columns.isEmpty()) {
                    TableDefinition dstDef = srcDef;
                    dstDef.exists = false;
                    dstDef.node = destNode;
                    for (auto &obj : dstDef.objects) {
                        obj.originalName.clear();
                        if (!obj.name.isEmpty()) {
                            obj.name = targetName + QLatin1Char('_') + obj.name;
                        }
                    }
                    statements << createTableSql(profile, dstDef);
                    statements << tableObjectCreates(profile, {}, dstDef);

                    if (withData) {
                        QStringList writableCols;
                        for (const auto &col : srcDef.columns) {
                            if (col.protectedReason.isEmpty() && col.generatedExpression.isEmpty()) {
                                writableCols.append(quoteIdentifier(col.name, profile.driver));
                            }
                        }
                        if (!writableCols.isEmpty()) {
                            const QString colList = writableCols.join(QStringLiteral(", "));
                            statements << QStringLiteral("INSERT INTO %1 (%2)\nSELECT %2\nFROM %3")
                                              .arg(tableQualifiedName(profile, destNode),
                                                   colList,
                                                   tableQualifiedName(profile, node));
                        }
                    }
                } else {
                    const QString srcFull = tableQualifiedName(profile, node);
                    const QString dstFull = tableQualifiedName(profile, destNode);
                    if (isMySqlFamily(profile.driver)) {
                        statements << QStringLiteral("CREATE TABLE %1 LIKE %2").arg(dstFull, srcFull);
                        if (withData) {
                            statements << QStringLiteral("INSERT INTO %1 SELECT * FROM %2").arg(dstFull, srcFull);
                        }
                    } else if (profile.driver == DatabaseKind::SQLServer) {
                        statements << (withData
                                           ? QStringLiteral("SELECT * INTO %1 FROM %2").arg(dstFull, srcFull)
                                           : QStringLiteral("SELECT * INTO %1 FROM %2 WHERE 1 = 0").arg(dstFull, srcFull));
                    } else {
                        statements << (withData
                                           ? QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2").arg(dstFull, srcFull)
                                           : QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2 WHERE 1 = 0")
                                                 .arg(dstFull, srcFull));
                    }
                }
            } catch (const std::exception &ex) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                const QString errMsg = QString::fromUtf8(ex.what());
                if (isTransientDisconnectError(errMsg) || requiresSessionReconnectBeforeRetry(errMsg)) {
                    lease.invalidate();
                }
                throw;
            }
            sql = joinFormattedSqlStatements(statements);
        }

        sql = sql.trimmed();
        if (!sql.isEmpty() && !sql.endsWith(QLatin1Char(';')) && !sql.startsWith(QStringLiteral("--"))) {
            sql += QLatin1Char(';');
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("sql"), sql},
                {QStringLiteral("action"), action},
                {QStringLiteral("table"), table},
                {QStringLiteral("schema"), node.schema},
                {QStringLiteral("database"), profile.database},
            });
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleSchemaCompare(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("sourceProfile")).isObject() ||
        !params.value(QStringLiteral("targetProfile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceProfile or targetProfile object"));
    }

    ConnectionProfile sourceProfile;
    ConnectionProfile targetProfile;
    QString err;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("sourceProfile")).toObject(),
                                      params.value(QStringLiteral("sourceDatabase")).toString(),
                                      sourceProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("targetProfile")).toObject(),
                                      params.value(QStringLiteral("targetDatabase")).toString(),
                                      targetProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    sourceProfile.readOnly = true;
    targetProfile.readOnly = true;

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString sourceSchema = params.value(QStringLiteral("sourceSchema")).toString().trimmed();
    const QString targetSchema = params.value(QStringLiteral("targetSchema")).toString().trimmed();

    SchemaCompareOptions opts;
    if (params.value(QStringLiteral("options")).isObject()) {
        const QJsonObject oo = params.value(QStringLiteral("options")).toObject();
        opts.ignoreComments = oo.value(QStringLiteral("ignoreComments")).toBool(opts.ignoreComments);
        opts.ignoreTableOptions = oo.value(QStringLiteral("ignoreTableOptions")).toBool(opts.ignoreTableOptions);
        opts.ignoreAutoIncrement = oo.value(QStringLiteral("ignoreAutoIncrement")).toBool(opts.ignoreAutoIncrement);
        opts.caseInsensitiveNames = oo.value(QStringLiteral("caseInsensitiveNames")).toBool(opts.caseInsensitiveNames);
        opts.detectRenames = oo.value(QStringLiteral("detectRenames")).toBool(opts.detectRenames);
        opts.includeTables = oo.value(QStringLiteral("includeTables")).toBool(opts.includeTables);
        opts.includeViews = oo.value(QStringLiteral("includeViews")).toBool(opts.includeViews);
        opts.nameFilter = oo.value(QStringLiteral("nameFilter")).toString().trimmed();
    }

    try {
        const SchemaCompareResult res = compareSchemas(
            sourceProfile, sourceSchema, targetProfile, targetSchema, opts, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        QJsonArray diffArr;
        QStringList allNonIdenticalObjects;
        for (const auto &diff : res.diffs) {
            QString itemSyncSql;
            if (diff.kind != SchemaDiffKind::Identical) {
                allNonIdenticalObjects.append(diff.objectName);
                const QStringList stmts = generateSchemaSyncSql(
                    targetProfile, res, QStringList{diff.objectName}, false);
                itemSyncSql = joinFormattedSqlStatements(stmts);
            }

            QJsonArray propArr;
            for (const auto &prop : diff.properties) {
                propArr.append(QJsonObject{
                    {QStringLiteral("property"), prop.property},
                    {QStringLiteral("sourceValue"), prop.sourceValue},
                    {QStringLiteral("targetValue"), prop.targetValue},
                });
            }

            diffArr.append(QJsonObject{
                {QStringLiteral("objectKind"), diff.objectKind},
                {QStringLiteral("objectName"), diff.objectName},
                {QStringLiteral("sourceSchema"), diff.sourceSchema},
                {QStringLiteral("targetSchema"), diff.targetSchema},
                {QStringLiteral("sourceMatchedName"), diff.sourceMatchedName},
                {QStringLiteral("kind"), schemaDiffKindKey(diff.kind)},
                {QStringLiteral("properties"), propArr},
                {QStringLiteral("sourceColumns"), serializeTableColumnsForCompare(diff.sourceTable)},
                {QStringLiteral("targetColumns"), serializeTableColumnsForCompare(diff.targetTable)},
                {QStringLiteral("syncSql"), itemSyncSql},
            });
        }

        const QString allSyncSql = allNonIdenticalObjects.isEmpty()
            ? QString()
            : joinFormattedSqlStatements(
                  generateSchemaSyncSql(targetProfile, res, allNonIdenticalObjects, false));

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("sourceSchema"), res.sourceSchema},
                {QStringLiteral("targetSchema"), res.targetSchema},
                {QStringLiteral("identicalCount"), res.identicalCount},
                {QStringLiteral("onlyInSourceCount"), res.onlyInSourceCount},
                {QStringLiteral("onlyInTargetCount"), res.onlyInTargetCount},
                {QStringLiteral("modifiedCount"), res.modifiedCount},
                {QStringLiteral("warnings"), QJsonArray::fromStringList(res.warnings)},
                {QStringLiteral("diffs"), diffArr},
                {QStringLiteral("allSyncSql"), allSyncSql},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubTwoWorkerSecrets(QString::fromUtf8(ex.what()), sourceProfile.password, targetProfile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleDataCompare(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("sourceProfile")).isObject() ||
        !params.value(QStringLiteral("targetProfile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceProfile or targetProfile object"));
    }

    const QString sourceTable = params.value(QStringLiteral("sourceTable")).toString().trimmed();
    const QString targetTable = params.value(QStringLiteral("targetTable")).toString().trimmed();
    if (sourceTable.isEmpty() || targetTable.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceTable or targetTable"));
    }

    ConnectionProfile sourceProfile;
    ConnectionProfile targetProfile;
    QString err;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("sourceProfile")).toObject(),
                                      params.value(QStringLiteral("sourceDatabase")).toString(),
                                      sourceProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("targetProfile")).toObject(),
                                      params.value(QStringLiteral("targetDatabase")).toString(),
                                      targetProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    sourceProfile.readOnly = true;
    targetProfile.readOnly = true;

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    CatalogNode srcNode;
    srcNode.kind = QStringLiteral("table");
    srcNode.database = sourceProfile.database;
    srcNode.schema = params.value(QStringLiteral("sourceSchema")).toString().trimmed();
    srcNode.name = sourceTable;
    srcNode.object = sourceTable;

    CatalogNode tgtNode;
    tgtNode.kind = QStringLiteral("table");
    tgtNode.database = targetProfile.database;
    tgtNode.schema = params.value(QStringLiteral("targetSchema")).toString().trimmed();
    tgtNode.name = targetTable;
    tgtNode.object = targetTable;

    DataCompareOptions opts;
    opts.maxRows = 5000;
    if (params.value(QStringLiteral("options")).isObject()) {
        const QJsonObject oo = params.value(QStringLiteral("options")).toObject();
        for (const auto &kv : oo.value(QStringLiteral("keyColumns")).toArray()) {
            const QString kname = kv.toString().trimmed();
            if (!kname.isEmpty())
                opts.keyColumns.append(kname);
        }
        if (oo.contains(QStringLiteral("maxRows"))) {
            opts.maxRows = std::clamp(oo.value(QStringLiteral("maxRows")).toInt(5000), 1, 50000);
        }
        opts.floatEpsilon = oo.value(QStringLiteral("floatEpsilon")).toDouble(opts.floatEpsilon);
        opts.trimStrings = oo.value(QStringLiteral("trimStrings")).toBool(opts.trimStrings);
        opts.nullEqualsEmpty = oo.value(QStringLiteral("nullEqualsEmpty")).toBool(opts.nullEqualsEmpty);
        opts.caseInsensitiveStrings =
            oo.value(QStringLiteral("caseInsensitiveStrings")).toBool(opts.caseInsensitiveStrings);
    }

    try {
        const DataCompareResult res = compareTableData(
            sourceProfile, srcNode, targetProfile, tgtNode, opts, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        constexpr int kMaxSerializedDiffs = 2000;
        const int emitCount = std::min<int>(res.diffs.size(), kMaxSerializedDiffs);
        const bool truncated = res.truncated || (res.diffs.size() > kMaxSerializedDiffs);

        QJsonArray diffArr;
        QVector<int> nonIdenticalIndices;
        for (int i = 0; i < emitCount; ++i) {
            const auto &diff = res.diffs.at(i);
            QString rowSyncSql;
            if (diff.kind != DataRowDiffKind::Identical) {
                nonIdenticalIndices.append(i);
                const QStringList stmts = generateDataSyncSql(
                    targetProfile, tgtNode, res, QVector<int>{i}, false);
                rowSyncSql = joinFormattedSqlStatements(stmts);
            }

            QJsonArray keyVals;
            for (const auto &v : diff.keyValues)
                keyVals.append(cellToJson(v));
            QJsonArray srcVals;
            for (const auto &v : diff.sourceValues)
                srcVals.append(cellToJson(v));
            QJsonArray tgtVals;
            for (const auto &v : diff.targetValues)
                tgtVals.append(cellToJson(v));
            QJsonArray changedCols;
            for (int colIdx : diff.changedColumns)
                changedCols.append(colIdx);

            diffArr.append(QJsonObject{
                {QStringLiteral("kind"), dataDiffKindKey(diff.kind)},
                {QStringLiteral("keyValues"), keyVals},
                {QStringLiteral("sourceValues"), srcVals},
                {QStringLiteral("targetValues"), tgtVals},
                {QStringLiteral("changedColumns"), changedCols},
                {QStringLiteral("syncSql"), rowSyncSql},
            });
        }

        const QString allSyncSql = nonIdenticalIndices.isEmpty()
            ? QString()
            : joinFormattedSqlStatements(
                  generateDataSyncSql(targetProfile, tgtNode, res, nonIdenticalIndices, false));

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("columns"), QJsonArray::fromStringList(res.columns)},
                {QStringLiteral("keyColumns"), QJsonArray::fromStringList(res.keyColumns)},
                {QStringLiteral("identicalCount"), res.identicalCount},
                {QStringLiteral("onlyInSourceCount"), res.onlyInSourceCount},
                {QStringLiteral("onlyInTargetCount"), res.onlyInTargetCount},
                {QStringLiteral("differentCount"), res.differentCount},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("warnings"), QJsonArray::fromStringList(res.warnings)},
                {QStringLiteral("diffs"), diffArr},
                {QStringLiteral("allSyncSql"), allSyncSql},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubTwoWorkerSecrets(QString::fromUtf8(ex.what()), sourceProfile.password, targetProfile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleObjectDependencies(const QJsonValue &id,
                                                            const QJsonObject &params,
                                                            const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }
    profile.readOnly = true;

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    CatalogNode node;
    if (params.value(QStringLiteral("node")).isObject()) {
        node = catalogNodeFromJson(params.value(QStringLiteral("node")).toObject(), QStringLiteral("database"));
    } else {
        node.kind = QStringLiteral("database");
        node.database = profile.database;
        node.name = profile.database;
    }
    if (node.database.isEmpty())
        node.database = profile.database;

    const bool completeGraph = params.value(QStringLiteral("completeGraph")).toBool(true);
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, true};

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    try {
        const CatalogDependencyResult res = readCatalogDependencies(
            *lease, profile, node, completeGraph, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        QJsonArray edgeArr;
        for (const auto &edge : res.edges) {
            edgeArr.append(QJsonObject{
                {QStringLiteral("dependent"), serializeDependencyObject(edge.dependent)},
                {QStringLiteral("referenced"), serializeDependencyObject(edge.referenced)},
            });
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("edges"), edgeArr},
                {QStringLiteral("metadata"), res.metadata},
                {QStringLiteral("truncated"), res.truncated},
                {QStringLiteral("warning"), res.warning},
                {QStringLiteral("error"), res.error},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        const QString errMsg = QString::fromUtf8(ex.what());
        if (isTransientDisconnectError(errMsg) || requiresSessionReconnectBeforeRetry(errMsg)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(errMsg, profile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleExportResult(const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString format = params.value(QStringLiteral("format")).toString().trimmed().toLower();
    if (format != QLatin1String("sql") &&
        format != QLatin1String("csv") &&
        format != QLatin1String("json") &&
        format != QLatin1String("markdown") &&
        format != QLatin1String("html") &&
        format != QLatin1String("ndjson") &&
        format != QLatin1String("xlsx")) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported export format: %1").arg(format));
    }

    if (!params.value(QStringLiteral("columns")).isArray() ||
        !params.value(QStringLiteral("rows")).isArray()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing columns or rows array"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const QJsonArray rawCols = params.value(QStringLiteral("columns")).toArray();
    const QJsonArray rawColTypes = params.value(QStringLiteral("columnTypes")).toArray();
    const QJsonArray rawRows = params.value(QStringLiteral("rows")).toArray();
    if (rawCols.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("columns array is empty"));
    }
    if (rawRows.size() > kMaxQueryRowsLimit) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("row count exceeds limit"));
    }

    QueryResult qr;
    for (const auto &cv : rawCols) {
        qr.columns.append(cv.toString());
    }
    for (int i = 0; i < qr.columns.size(); ++i) {
        qr.columnTypes.append(i < rawColTypes.size() ? rawColTypes.at(i).toString() : QString());
    }
    qr.rows.reserve(rawRows.size());
    for (const auto &rv : rawRows) {
        const QJsonArray cells = rv.toArray();
        QVector<QVariant> row;
        row.reserve(qr.columns.size());
        for (int i = 0; i < qr.columns.size(); ++i) {
            row.append(i < cells.size() ? jsonValueToVariantCell(cells.at(i)) : QVariant());
        }
        qr.rows.append(std::move(row));
    }

    const ExportOptions opts = parseWorkerExportOptions(params);
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tableName = params.value(QStringLiteral("tableName")).toString().trimmed();
    const QString targetName = resolveWorkerExportTargetName(params, format);

    try {
        QByteArray outBytes;
        QString mimeType;
        QString encoding = QStringLiteral("utf8");

        if (format == QLatin1String("sql")) {
            const QString targetTable = tableName.isEmpty() ? QStringLiteral("exported_table") : tableName;
            outBytes = exportInsertRows(
                qr,
                profile.driver,
                schema,
                targetTable,
                cancel,
                false,
                profile.database,
                opts);
            mimeType = QStringLiteral("text/sql;charset=utf-8");
        } else {
            ResultExportFormat fmt = ResultExportFormat::Csv;
            if (format == QLatin1String("json")) {
                fmt = ResultExportFormat::Json;
                mimeType = QStringLiteral("application/json;charset=utf-8");
            } else if (format == QLatin1String("markdown")) {
                fmt = ResultExportFormat::Markdown;
                mimeType = QStringLiteral("text/markdown;charset=utf-8");
            } else if (format == QLatin1String("html")) {
                fmt = ResultExportFormat::Html;
                mimeType = QStringLiteral("text/html;charset=utf-8");
            } else if (format == QLatin1String("ndjson")) {
                fmt = ResultExportFormat::Ndjson;
                mimeType = QStringLiteral("application/x-ndjson;charset=utf-8");
            } else if (format == QLatin1String("xlsx")) {
                fmt = ResultExportFormat::Xlsx;
                mimeType = QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet");
                encoding = QStringLiteral("base64");
            } else {
                fmt = ResultExportFormat::Csv;
                mimeType = QStringLiteral("text/csv;charset=utf-8");
            }
            outBytes = exportResult(qr, fmt, profile.driver, targetName, opts);
        }

        const QString content = (encoding == QLatin1String("base64"))
            ? QString::fromLatin1(outBytes.toBase64())
            : QString::fromUtf8(outBytes);

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("content"), content},
                {QStringLiteral("encoding"), encoding},
                {QStringLiteral("mimeType"), mimeType},
                {QStringLiteral("rowCount"), static_cast<qint64>(qr.rows.size())},
            });
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
}

} // namespace quesail
