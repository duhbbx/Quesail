// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_protocol_internal.hpp"

namespace quesail {

QJsonObject makeRpcErrorObject(const QJsonValue &id,
                               int code,
                               const QString &message,
                               const QJsonValue &data) {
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
           method == QLatin1String("worker.outline_sql") || method == QLatin1String(rpc::kMethodVerifyChangePlan) || method == QLatin1String("engine.health") || method == QLatin1String("engine.impact") || method == QLatin1String("engine.rag_context") || method == QLatin1String("engine.graph_stats") || method == QLatin1String("engine.summarize_entity") || method == QLatin1String("engine.ingest_script") || method == QLatin1String("engine.remove_script") || method == QLatin1String("engine.column_lineage") ||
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
                                const QString &defaultKind) {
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
        return handleWorkerDiagnoseSql(id, params, cancel, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
    if (method == QLatin1String("worker.complete_sql"))
        return handleWorkerCompleteSql(id, params, cancel, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
    if (method == QLatin1String("worker.symbol_info"))
        return handleWorkerSymbolInfo(id, params, cancel, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
    if (method == QLatin1String("worker.optimize_sql"))
        return handleWorkerOptimizeSql(id, params, cancel, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
    if (method == QLatin1String("worker.convert_sql"))
        return handleWorkerConvertSql(id, params, cancel, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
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
        return handleWorkerFormatSql(id, params, WorkerSqlRpcDeps{
        &parseWorkerDriverKind,
        &parseWorkerConnectionProfile,
        &makeRpcSuccessObject,
        [](const QJsonValue &i, int c, const QString &m) { return makeRpcErrorObject(i, c, m); },
        [this](const QString &t, const QString &cid, const QString &db, const QString &sc) { return lookupCachedMetadata(t, cid, db, sc); },
        [this](const QString &t, const ConnectionProfile &p, const QString &sc, const Cancellation &c, bool force, bool *fc, QString *e, bool *ce) { return ensureMetadataSnapshot(t, p, sc, c, force, fc, e, ce); }
    });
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
    if (method == QLatin1String(rpc::kMethodVerifyChangePlan) || method == QLatin1String("engine.health") || method == QLatin1String("engine.impact") || method == QLatin1String("engine.rag_context") || method == QLatin1String("engine.graph_stats") || method == QLatin1String("engine.summarize_entity") || method == QLatin1String("engine.ingest_script") || method == QLatin1String("engine.remove_script") || method == QLatin1String("engine.column_lineage"))
        return engine_.dispatchJsonRpc(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id}, {QStringLiteral("method"), method}, {QStringLiteral("params"), params}});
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
    QString err; const QJsonObject res = rpc::dispatchPolicyCheckJsonRpc(params, &parseWorkerDriverKind, &err);
    return err.isEmpty() ? makeRpcSuccessObject(id, res) : makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
}
QJsonObject WorkerRpcServer::Impl::handleRollbackPlan(const QJsonValue &id, const QJsonObject &params) {
    QString err; const QJsonObject res = rpc::dispatchRollbackPlanJsonRpc(params, &parseWorkerDriverKind, &err);
    return err.isEmpty() ? makeRpcSuccessObject(id, res) : makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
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


} // namespace quesail
