// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_surface_spec.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/query_cursor_paging.hpp"
#include "quesail/search_index.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "quesail/vector_service.hpp"

#include <QCheckBox>
#include <QLabel>
#include <QToolButton>

namespace quesail {
namespace {

bool isTimeSeriesNoSql(DatabaseKind driver) {
    return driver == DatabaseKind::InfluxDb || driver == DatabaseKind::VictoriaMetrics ||
           driver == DatabaseKind::Prometheus || driver == DatabaseKind::GrafanaLoki ||
           driver == DatabaseKind::VictoriaLogs;
}

bool isTimeSeriesFamily(DatabaseKind driver) {
    return isTimeSeriesNoSql(driver) || driver == DatabaseKind::InfluxDb3;
}

bool isJsonCommandLike(DatabaseKind driver) {
    return supportsSearchIndexManagement(driver) ||
           isMongoFamily(driver) ||
           supportsVectorService(driver) ||
           isHttpDocumentDatabase(driver) ||
           supportsMqWorkbench(driver) ||
           isEtcd(driver) ||
           driver == DatabaseKind::ZooKeeper ||
           driver == DatabaseKind::Consul ||
           driver == DatabaseKind::Nacos ||
           driver == DatabaseKind::Apollo ||
           driver == DatabaseKind::HashiCorpVault ||
           driver == DatabaseKind::Memcached ||
           isLocalKvDatabase(driver) ||
           driver == DatabaseKind::Mqtt ||
           driver == DatabaseKind::Nats ||
           (isHttpMetadataService(driver) &&
            !usesRemoteSqliteDialect(driver) &&
            !isTimeSeriesFamily(driver));
}

} // namespace

bool isHttpDocumentDatabase(DatabaseKind driver) {
    return driver == DatabaseKind::CouchDb ||
           driver == DatabaseKind::Couchbase ||
           driver == DatabaseKind::DynamoDb ||
           driver == DatabaseKind::Firestore ||
           driver == DatabaseKind::CosmosDb ||
           driver == DatabaseKind::RavenDb;
}

bool hasQuerySurfaceCompiler(DatabaseKind driver) {
    const bool command = isCommandDatabase(driver);
    const bool cql = isCqlFamily(driver);
    const bool influxSql = driver == DatabaseKind::InfluxDb3;
    return (!command || influxSql) && (!cql || compilerProfileFor(driver).has_value());
}

QuerySurfaceSpec querySurfaceSpec(DatabaseKind driver,
                                  bool httpEnabled,
                                  bool transactionsSupported,
                                  bool hasCompiler) {
    QuerySurfaceSpec spec;
    const bool cql = isCqlFamily(driver);
    const bool mongo = isMongoFamily(driver);
    const bool search = supportsSearchIndexManagement(driver);
    const bool vector = supportsVectorService(driver);
    const bool httpDoc = isHttpDocumentDatabase(driver);
    const bool graph = isGraphDatabase(driver);
    const bool command = isCommandDatabase(driver);
    const bool influxSql = driver == DatabaseKind::InfluxDb3;
    const bool jsonCommandLike = isJsonCommandLike(driver);

    spec.jsonFormatSupported = search || mongo || vector || httpDoc;
    spec.formatSupported = hasCompiler || spec.jsonFormatSupported;

    if (cql) {
        spec.languageName = QStringLiteral("CQL");
        spec.openScriptActionKey = QStringLiteral("打开 CQL");
        spec.saveScriptActionKey = QStringLiteral("保存 CQL");
        spec.formatActionKey = QStringLiteral("格式化 CQL");
        spec.optimizeActionKey = QStringLiteral("CQL 体检");
        spec.editorPlaceholder = QStringLiteral("输入 CQL 查询");
    } else if (driver == DatabaseKind::Neo4j || driver == DatabaseKind::Memgraph) {
        spec.languageName = QStringLiteral("Cypher");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 Cypher 查询");
    } else if (driver == DatabaseKind::HugeGraph) {
        spec.languageName = QStringLiteral("Gremlin");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 Gremlin 查询，例如 graph.traversal().V().limit(20)");
    } else if (driver == DatabaseKind::Prometheus) {
        spec.languageName = QStringLiteral("PromQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 PromQL 查询，例如 up");
    } else if (driver == DatabaseKind::GrafanaLoki) {
        spec.languageName = QStringLiteral("LogQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 LogQL 查询，例如 {job=\"varlogs\"}");
    } else if (driver == DatabaseKind::VictoriaLogs) {
        spec.languageName = QStringLiteral("LogsQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 LogsQL 查询，例如 error");
    } else if (driver == DatabaseKind::SurrealDb) {
        spec.languageName = QStringLiteral("SurrealQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 SurrealQL 查询，例如 INFO FOR DB;");
    } else if (driver == DatabaseKind::ArangoDb) {
        spec.languageName = QStringLiteral("AQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 AQL 查询，例如 FOR d IN _queues LIMIT 20 RETURN d");
    } else if (driver == DatabaseKind::FlinkSql || driver == DatabaseKind::KsqlDb) {
        spec.languageName = QStringLiteral("Streaming SQL");
        spec.openScriptActionKey = QStringLiteral("打开 SQL");
        spec.saveScriptActionKey = QStringLiteral("保存 SQL");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入流式 SQL 查询");
    } else if (driver == DatabaseKind::IcebergRest) {
        spec.languageName = QStringLiteral("Iceberg Catalog");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 SHOW NAMESPACES / TABLES <ns> / DESCRIBE <ns>.<table>");
    } else if (isLocalKvDatabase(driver)) {
        spec.languageName = databaseKindName(driver);
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 STATS / BUCKETS / KEYS <prefix>");
    } else if (driver == DatabaseKind::Memcached) {
        spec.languageName = QStringLiteral("Memcached");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 Memcached 命令，例如 STATS / KEYS / GET mykey");
    } else if (driver == DatabaseKind::NebulaGraph) {
        spec.languageName = QStringLiteral("nGQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 nGQL 查询");
    } else if (driver == DatabaseKind::InfluxDb) {
        spec.languageName = QStringLiteral("InfluxQL / Flux");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入查询 · InfluxQL（1.x）或 Flux（2.x）");
    } else if (driver == DatabaseKind::InfluxDb3) {
        spec.languageName = QStringLiteral("SQL");
        spec.openScriptActionKey = QStringLiteral("打开 SQL");
        spec.saveScriptActionKey = QStringLiteral("保存 SQL");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 SQL 查询");
    } else if (driver == DatabaseKind::VictoriaMetrics) {
        spec.languageName = QStringLiteral("MetricsQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 MetricsQL 查询，例如 up");
    } else if (search) {
        spec.languageName = QStringLiteral("JSON");
        spec.openScriptActionKey = QStringLiteral("打开 JSON");
        spec.saveScriptActionKey = QStringLiteral("保存 JSON");
        spec.formatActionKey = QStringLiteral("格式化 JSON");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral(R"({"operation":"search","index":"my_index","body":{"query":{"match_all":{}}}})");
    } else if (vector) {
        spec.languageName = QStringLiteral("JSON");
        spec.openScriptActionKey = QStringLiteral("打开 JSON");
        spec.saveScriptActionKey = QStringLiteral("保存 JSON");
        spec.formatActionKey = QStringLiteral("格式化 JSON");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = vectorServiceCommandText({{QStringLiteral("operation"), QStringLiteral("collections")}});
    } else if (spec.jsonFormatSupported) {
        spec.languageName = QStringLiteral("JSON");
        spec.openScriptActionKey = QStringLiteral("打开 JSON");
        spec.saveScriptActionKey = QStringLiteral("保存 JSON");
        spec.formatActionKey = QStringLiteral("格式化 JSON");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral(R"({"operation":"info"})");
    } else if ((isHttpMetadataService(driver) && !usesRemoteSqliteDialect(driver)) ||
               driver == DatabaseKind::Mqtt || driver == DatabaseKind::Nats) {
        spec.languageName = QStringLiteral("JSON");
        spec.openScriptActionKey = QStringLiteral("打开 JSON");
        spec.saveScriptActionKey = QStringLiteral("保存 JSON");
        spec.formatActionKey = QStringLiteral("格式化 JSON");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral(R"({"operation":"info"})");
    } else {
        spec.languageName = QStringLiteral("SQL");
        spec.openScriptActionKey = QStringLiteral("打开 SQL");
        spec.saveScriptActionKey = QStringLiteral("保存 SQL");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
    }

    // Scope labels & visibility
    if (driver == DatabaseKind::SparkSql || driver == DatabaseKind::Kyuubi) {
        spec.primaryScopePlaceholder = QStringLiteral("默认 Catalog");
    } else if (driver == DatabaseKind::Nacos) {
        spec.primaryScopePlaceholder = QStringLiteral("默认命名空间");
    } else if (driver == DatabaseKind::Apollo) {
        spec.primaryScopePlaceholder = QStringLiteral("默认 AppId");
    } else if (driver == DatabaseKind::HugeGraph) {
        spec.languageName = QStringLiteral("Gremlin");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 Gremlin 查询，例如 graph.traversal().V().limit(20)");
    } else if (driver == DatabaseKind::Prometheus) {
        spec.languageName = QStringLiteral("PromQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 PromQL 查询，例如 up");
    } else if (driver == DatabaseKind::GrafanaLoki) {
        spec.languageName = QStringLiteral("LogQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 LogQL 查询，例如 {job=\"varlogs\"}");
    } else if (driver == DatabaseKind::VictoriaLogs) {
        spec.languageName = QStringLiteral("LogsQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 LogsQL 查询，例如 error");
    } else if (driver == DatabaseKind::SurrealDb) {
        spec.languageName = QStringLiteral("SurrealQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 SurrealQL 查询，例如 INFO FOR DB;");
    } else if (driver == DatabaseKind::ArangoDb) {
        spec.languageName = QStringLiteral("AQL");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 AQL 查询，例如 FOR d IN _queues LIMIT 20 RETURN d");
    } else if (driver == DatabaseKind::FlinkSql || driver == DatabaseKind::KsqlDb) {
        spec.languageName = QStringLiteral("Streaming SQL");
        spec.openScriptActionKey = QStringLiteral("打开 SQL");
        spec.saveScriptActionKey = QStringLiteral("保存 SQL");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入流式 SQL 查询");
    } else if (driver == DatabaseKind::IcebergRest) {
        spec.languageName = QStringLiteral("Iceberg Catalog");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 SHOW NAMESPACES / TABLES <ns> / DESCRIBE <ns>.<table>");
    } else if (isLocalKvDatabase(driver)) {
        spec.languageName = databaseKindName(driver);
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 STATS / BUCKETS / KEYS <prefix>");
    } else if (driver == DatabaseKind::Memcached) {
        spec.languageName = QStringLiteral("Memcached");
        spec.openScriptActionKey = QStringLiteral("打开脚本");
        spec.saveScriptActionKey = QStringLiteral("保存脚本");
        spec.formatActionKey = QStringLiteral("格式化 SQL");
        spec.optimizeActionKey = QStringLiteral("本地优化");
        spec.editorPlaceholder = QStringLiteral("输入 Memcached 命令，例如 STATS / KEYS / GET mykey");
    } else if (driver == DatabaseKind::NebulaGraph) {
        spec.primaryScopePlaceholder = QStringLiteral("默认图空间");
    } else {
        spec.primaryScopePlaceholder = QStringLiteral("默认数据库");
    }

    if (cql) {
        spec.secondaryScopePlaceholder = QStringLiteral("默认 Keyspace");
        spec.secondaryScopeSearchPlaceholder = QStringLiteral("搜索 Keyspace…");
        spec.secondaryScopeTooltip = QStringLiteral("默认 Keyspace；展开读取列表，也可以输入名称。切换会重建本标签会话。");
    } else if (driver == DatabaseKind::BigQuery) {
        spec.secondaryScopePlaceholder = QStringLiteral("默认数据集");
        spec.secondaryScopeSearchPlaceholder = QStringLiteral("搜索 Schema…");
        spec.secondaryScopeTooltip = QStringLiteral("默认 Schema；展开读取列表，也可以输入名称。切换会重建本标签会话，并核对未提交事务。");
    } else {
        spec.secondaryScopePlaceholder = QStringLiteral("默认 Schema");
        spec.secondaryScopeSearchPlaceholder = QStringLiteral("搜索 Schema…");
        spec.secondaryScopeTooltip = QStringLiteral("默认 Schema；展开读取列表，也可以输入名称。切换会重建本标签会话，并核对未提交事务。");
    }

    spec.hidePrimaryScopeWhenUnselectable =
        cql ||
        search ||
        supportsMqWorkbench(driver) ||
        (vector && !vectorUsesDatabaseNamespace(driver)) ||
        isEtcd(driver) ||
        driver == DatabaseKind::ZooKeeper ||
        driver == DatabaseKind::Consul ||
        driver == DatabaseKind::VictoriaMetrics ||
        isHttpMessageBrowser(driver);
    spec.supportsDialectSelector = supportsUserDialectSelection(driver);

    // Session & transaction bar
    if (cql) {
        spec.sessionControl = QuerySessionControlMode::CqlConsistency;
    } else if (transactionsSupported) {
        spec.sessionControl = QuerySessionControlMode::Transactions;
    } else {
        spec.sessionControl = QuerySessionControlMode::None;
    }

    spec.showAcidTransactionControls = transactionsSupported;
    spec.showTransactionBar = transactionsSupported ||
                              (!jsonCommandLike && !search && !mongo && !vector);

    if (httpEnabled) {
        spec.nonTransactionalStatusKey = QStringLiteral("HTTP 无状态会话");
    } else if (cql) {
        spec.nonTransactionalStatusKey = QStringLiteral("CQL 原生会话 · 无多语句事务");
    } else if (graph) {
        spec.nonTransactionalStatusKey = QStringLiteral("图查询会话");
    } else if (isTimeSeriesFamily(driver)) {
        spec.nonTransactionalStatusKey = QStringLiteral("时序查询会话");
    } else {
        spec.nonTransactionalStatusKey = QStringLiteral("无事务会话");
    }

    // Toolbar & bottom panel capabilities
    spec.supportsRunStatement = !jsonCommandLike;
    spec.supportsAst = hasCompiler;
    spec.supportsConversion = hasCompiler;
    spec.supportsOutline = hasCompiler;
    spec.supportsSqlResultTabs = hasCompiler;
    spec.supportsOptimize = (!command || influxSql) || cql;

    if (cql) {
        spec.diagnostic = QueryDiagnosticMode::CqlTrace;
        spec.diagnosticActionKey = QStringLiteral("查询追踪");
        spec.diagnosticTooltipKey = QStringLiteral("连接当前集群并启用 CQL Tracing 执行语句，查看协调节点、副本路由与微秒级阶段耗时。");
        spec.planTabTitleKey = QStringLiteral("查询追踪视图");
        spec.explainedResultTabTitleKey = QStringLiteral("查询追踪");
        spec.supportsPlanTab = true;
    } else if (mongo) {
        spec.diagnostic = QueryDiagnosticMode::MongoExplain;
        spec.diagnosticActionKey = QStringLiteral("解释");
        spec.diagnosticTooltipKey = QStringLiteral("连接当前数据库并发送 explain(queryPlanner)，查看 MongoDB 查询计划。");
        spec.planTabTitleKey = QStringLiteral("执行计划视图");
        spec.explainedResultTabTitleKey = QStringLiteral("执行计划");
        spec.supportsPlanTab = true;
    } else if (!command) {
        spec.diagnostic = QueryDiagnosticMode::SqlExplain;
        spec.diagnosticActionKey = QStringLiteral("解释");
        spec.diagnosticTooltipKey = QStringLiteral("连接当前数据库并发送 EXPLAIN / SHOWPLAN，读取服务端估计计划，不执行原语句。使用独立会话，无法查看本页的临时表或未提交结构。");
        spec.planTabTitleKey = QStringLiteral("执行计划视图");
        spec.explainedResultTabTitleKey = QStringLiteral("执行计划");
        spec.supportsPlanTab = true;
    } else {
        spec.diagnostic = QueryDiagnosticMode::None;
        spec.planTabTitleKey = QStringLiteral("执行计划视图");
        spec.explainedResultTabTitleKey = QStringLiteral("执行计划");
        spec.supportsPlanTab = false;
    }

    // Multi-mode result surface
    spec.supportsJsonResultView = mongo || search || vector || httpDoc || graph;
    spec.prefersChartTab = isTimeSeriesNoSql(driver);
    if (mongo) {
        spec.resultSurface = QueryResultSurfaceMode::DocumentJson;
        spec.defaultJsonResultViewMode = QStringLiteral("document");
    } else if (search || vector || httpDoc) {
        spec.resultSurface = QueryResultSurfaceMode::DocumentJson;
        spec.defaultJsonResultViewMode = QStringLiteral("json");
    } else if (graph) {
        spec.resultSurface = QueryResultSurfaceMode::Graph;
        spec.defaultJsonResultViewMode = QStringLiteral("table");
    } else if (spec.prefersChartTab) {
        spec.resultSurface = QueryResultSurfaceMode::TimeSeriesChart;
        spec.defaultJsonResultViewMode = QStringLiteral("table");
    } else {
        spec.resultSurface = QueryResultSurfaceMode::Table;
        spec.defaultJsonResultViewMode = QStringLiteral("table");
    }

    // Engine command templates
    if (cql) {
        spec.templateFamily = QueryTemplateFamily::Cql;
    } else if (search) {
        spec.templateFamily = QueryTemplateFamily::Search;
    } else if (vector) {
        spec.templateFamily = QueryTemplateFamily::Vector;
    } else if (mongo || httpDoc) {
        spec.templateFamily = QueryTemplateFamily::Document;
    } else if (graph) {
        spec.templateFamily = QueryTemplateFamily::Graph;
    } else if (isTimeSeriesNoSql(driver)) {
        spec.templateFamily = QueryTemplateFamily::TimeSeries;
    } else {
        spec.templateFamily = QueryTemplateFamily::None;
    }

    // Dedicated workbench slot
    if (isSearchService(driver)) {
        spec.workbenchKind = QueryWorkbenchKind::Search;
        spec.workbenchActionKey = QStringLiteral("搜索工作台");
        spec.workbenchObjectName = QStringLiteral("openSearchWorkbench");
    } else if (mongo) {
        spec.workbenchKind = QueryWorkbenchKind::Mongo;
        spec.workbenchActionKey = QStringLiteral("MongoDB 工作台");
        spec.workbenchObjectName = QStringLiteral("openMongoWorkbench");
    } else if (supportsMqWorkbench(driver)) {
        spec.workbenchKind = QueryWorkbenchKind::Mq;
        spec.workbenchActionKey = QStringLiteral("消息队列工作台");
        spec.workbenchObjectName = QStringLiteral("openMqWorkbench");
    } else if (supportsGraphWorkbench(driver)) {
        spec.workbenchKind = QueryWorkbenchKind::Graph;
        spec.workbenchActionKey = QStringLiteral("图谱工作台");
        spec.workbenchObjectName = QStringLiteral("openGraphWorkbench");
    } else if (supportsOlapTsWorkbench(driver)) {
        spec.workbenchKind = QueryWorkbenchKind::OlapTs;
        spec.workbenchActionKey = QStringLiteral("OLAP/时序工作台");
        spec.workbenchObjectName = QStringLiteral("openOlapTsWorkbench");
    } else if (isEtcd(driver) || driver == DatabaseKind::ZooKeeper ||
               driver == DatabaseKind::Consul || driver == DatabaseKind::Nacos ||
               driver == DatabaseKind::Apollo || driver == DatabaseKind::HashiCorpVault ||
               driver == DatabaseKind::Memcached || isLocalKvDatabase(driver)) {
        spec.workbenchKind = QueryWorkbenchKind::Kv;
        spec.workbenchActionKey = QStringLiteral("KV 浏览器");
        spec.workbenchObjectName = QStringLiteral("openKvBrowser");
    }

    spec.supportsTimeSeriesBar = isTimeSeriesFamily(driver) ||
                                 driver == DatabaseKind::Tdengine ||
                                 driver == DatabaseKind::IoTDb ||
                                 driver == DatabaseKind::QuestDb ||
                                 driver == DatabaseKind::CnosDb ||
                                 driver == DatabaseKind::TimescaleDb;
    spec.supportsPagingCursor = supportsQueryCursorPaging(driver);
    spec.supportsFlatTableProjection = mongo;
    spec.supportsGraphCanvasTab = graph;

    return spec;
}

QString querySessionStatusText(DatabaseKind driver,
                               bool httpEnabled,
                               bool transactionsSupported) {
    if (transactionsSupported)
        return quesail::trText(QStringLiteral("无活动事务"));
    if (!httpEnabled && isRedisFamily(driver))
        return databaseKindName(driver) + quesail::trText(QStringLiteral(" 命令会话"));
    const auto spec = querySurfaceSpec(driver, httpEnabled, false, false);
    return quesail::trText(spec.nonTransactionalStatusKey);
}

void updateQueryTransactionBar(const QuerySurfaceSpec &spec,
                               DatabaseKind driver,
                               bool httpEnabled,
                               bool transactionsSupported,
                               bool busy,
                               TransactionState transactionState,
                               QCheckBox *autoCommit,
                               QToolButton *beginTransaction,
                               QToolButton *commitTransaction,
                               QToolButton *rollbackTransaction,
                               QCheckBox *continueOnError,
                               QLabel *transactionStatus) {
    const bool showAcid = spec.showAcidTransactionControls && transactionsSupported;
    const bool active = transactionState == TransactionState::Active ||
                        transactionState == TransactionState::Failed;
    if (autoCommit) {
        autoCommit->setVisible(showAcid);
        autoCommit->setEnabled(!busy && showAcid);
    }
    if (beginTransaction) {
        beginTransaction->setVisible(showAcid);
        beginTransaction->setEnabled(!busy && showAcid && !active);
    }
    if (commitTransaction) {
        commitTransaction->setVisible(showAcid);
        commitTransaction->setEnabled(!busy && showAcid && transactionState == TransactionState::Active);
    }
    if (rollbackTransaction) {
        rollbackTransaction->setVisible(showAcid);
        rollbackTransaction->setEnabled(!busy && showAcid && active);
    }
    if (continueOnError) {
        continueOnError->setEnabled(!busy);
    }
    if (transactionStatus) {
        QString statusText;
        if (!transactionsSupported) {
            statusText = querySessionStatusText(driver, httpEnabled, false);
        } else if (transactionState == TransactionState::Failed) {
            statusText = quesail::trText(QStringLiteral("事务已失败 · 请回滚"));
        } else if (active) {
            statusText = quesail::trText(QStringLiteral("事务进行中 · 尚未提交"));
        } else if (autoCommit && autoCommit->isChecked()) {
            statusText = quesail::trText(QStringLiteral("无活动事务"));
        } else {
            statusText = quesail::trText(QStringLiteral("手动提交 · 等待执行"));
        }
        if (transactionStatus->text() != statusText)
            transactionStatus->setText(statusText);
    }
}

} // namespace quesail
