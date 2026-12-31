// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_protocol_internal.hpp"

namespace quesail {

namespace {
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

    engine_.ingestMetadataSnapshot(*snapshot);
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
    const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, true, QString{}};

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
        if (!res.cancelled && res.error.isEmpty()) engine_.ingestCatalogDependencies(profile.id, profile.driver, res);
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


} // namespace quesail
