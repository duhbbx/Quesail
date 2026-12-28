// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_toolbar_extensions.hpp"

#include "components.hpp"
#include "query_pane_cql_bar.hpp"
#include "query_pane_dialect_bar.hpp"
#include "query_pane_ts_bar.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/search_index.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QTabWidget>
#include <QToolButton>
#include <QWidget>

namespace quesail {

void setQueryButtonLabel(QToolButton *button, const QString &sourceKey) {
    if (!button)
        return;
    const QString label = quesail::trText(sourceKey);
    if (button->property("_qI18nKey").toString() != sourceKey || button->text() != label) {
        button->setProperty("_qI18nKey", sourceKey);
        button->setProperty("_qI18nOut", label);
        button->setProperty("_qI18nTouched", true);
        button->setText(label);
    }
}

void rebuildQueryEngineCommandMenu(
    QMenu *menu,
    DatabaseKind driver,
    const std::function<void(const QJsonObject &)> &insertJson,
    const std::function<void(const QString &)> &insertText) {
    if (!menu)
        return;
    menu->clear();

    using Icon = ui::QuickActionIcon;
    const auto addJsonTemplate = [&](Icon icon, const QString &label, const QJsonObject &command) {
        ui::addIconAction(*menu, icon, label, menu, [insertJson, command] {
            if (insertJson)
                insertJson(command);
        });
    };
    const auto addTextTemplate = [&](Icon icon, const QString &label, const QString &text) {
        ui::addIconAction(*menu, icon, label, menu, [insertText, text] {
            if (insertText)
                insertText(text);
        });
    };

    const auto spec = querySurfaceSpec(driver, false, false, hasQuerySurfaceCompiler(driver));
    switch (spec.templateFamily) {
    case QueryTemplateFamily::Search: {
        const bool isSolr = driver == DatabaseKind::Solr;
        const bool isMeili = driver == DatabaseKind::Meilisearch;
        const bool isSearch = isSearchService(driver);

        addJsonTemplate(Icon::Info, QStringLiteral("查看服务信息"), QJsonObject{{"operation", "info"}});
        addJsonTemplate(Icon::Tables, QStringLiteral("列出索引"), QJsonObject{{"operation", "indices"}});
        if (!isMeili)
            addJsonTemplate(Icon::Link, QStringLiteral("列出别名"), QJsonObject{{"operation", "aliases"}});
        addJsonTemplate(Icon::Columns, QStringLiteral("查看字段映射"),
                        QJsonObject{{"operation", "mapping"}, {"index", "my_index"}});

        QJsonObject searchBody;
        if (isSolr) {
            searchBody = QJsonObject{{"query", "*:*"}, {"limit", 20}};
        } else if (isMeili) {
            searchBody = QJsonObject{{"q", ""}, {"limit", 20}};
        } else {
            searchBody = QJsonObject{{"query", QJsonObject{{"match_all", QJsonObject{}}}}, {"size", 20}};
        }
        addJsonTemplate(Icon::Search, QStringLiteral("搜索文档"),
                        QJsonObject{{"operation", "search"}, {"index", "my_index"}, {"body", searchBody}});

        if (isSearch) {
            addJsonTemplate(Icon::Filter, QStringLiteral("条件过滤搜索"),
                            QJsonObject{{"operation", "search"},
                                        {"index", "my_index"},
                                        {"body", QJsonObject{{"query", QJsonObject{{"bool", QJsonObject{
                                            {"filter", QJsonArray{QJsonObject{{"term", QJsonObject{{"status", "active"}}}}}}}}}},
                                            {"size", 20}}}});
            addJsonTemplate(Icon::Bi, QStringLiteral("聚合统计搜索"),
                            QJsonObject{{"operation", "search"},
                                        {"index", "my_index"},
                                        {"body", QJsonObject{{"size", 0},
                                            {"aggs", QJsonObject{{"by_status", QJsonObject{
                                                {"terms", QJsonObject{{"field", "status"}, {"size", 10}}}}}}}}}});
        }

        menu->addSeparator();

        QJsonObject createBody;
        if (isSolr) {
            createBody = QJsonObject{{"configSet", "_default"}, {"numShards", 1}, {"replicationFactor", 1}};
        } else if (isMeili) {
            createBody = QJsonObject{{"primaryKey", "id"}};
        } else {
            createBody = QJsonObject{
                {"settings", QJsonObject{{"number_of_shards", 1}}},
                {"mappings", QJsonObject{{"properties", QJsonObject{{"title", QJsonObject{{"type", "text"}}}}}}}};
        }
        addJsonTemplate(Icon::Add, QStringLiteral("新建索引"),
                        QJsonObject{{"operation", "createIndex"}, {"index", "my_index"}, {"body", createBody}});

        QJsonObject settingsBody;
        if (isSolr)
            settingsBody = QJsonObject{{"readOnly", false}};
        else if (isMeili)
            settingsBody = QJsonObject{{"searchableAttributes", QJsonArray{"title"}}};
        else
            settingsBody = QJsonObject{{"index", QJsonObject{{"refresh_interval", "1s"}}}};
        addJsonTemplate(Icon::Settings, QStringLiteral("更新索引设置"),
                        QJsonObject{{"operation", "updateIndexSettings"},
                                    {"index", "my_index"},
                                    {"uuid", ""},
                                    {"body", settingsBody}});

        if (!isSolr) {
            const QJsonObject mappingBody = isMeili
                ? QJsonObject{{"primaryKey", "id"}}
                : QJsonObject{{"properties", QJsonObject{{"title", QJsonObject{{"type", "text"}}}}}};
            addJsonTemplate(Icon::Edit, QStringLiteral("更新字段映射"),
                            QJsonObject{{"operation", "updateIndexMapping"},
                                        {"index", "my_index"},
                                        {"uuid", ""},
                                        {"body", mappingBody}});
        }

        addJsonTemplate(Icon::Remove, QStringLiteral("删除索引"),
                        QJsonObject{{"operation", "deleteIndex"},
                                    {"index", "my_index"},
                                    {"uuid", ""},
                                    {"confirm", "my_index"}});

        if (isSearch) {
            menu->addSeparator();
            addJsonTemplate(Icon::Info, QStringLiteral("集群健康检查"), QJsonObject{{"operation", "clusterHealth"}});
            addJsonTemplate(Icon::Network, QStringLiteral("查看集群节点"), QJsonObject{{"operation", "nodes"}});
            addJsonTemplate(Icon::Tables, QStringLiteral("查看分片分布"), QJsonObject{{"operation", "shards"}});
            addJsonTemplate(Icon::Document, QStringLiteral("列出索引模板"), QJsonObject{{"operation", "indexTemplates"}});
            addJsonTemplate(Icon::Add, QStringLiteral("写入/更新单条文档"),
                            QJsonObject{{"operation", "indexDocument"},
                                        {"index", "my_index"},
                                        {"id", "doc-1"},
                                        {"body", QJsonObject{{"title", "示例"}, {"status", "active"}}}});
            addJsonTemplate(Icon::Edit, QStringLiteral("局部更新文档"),
                            QJsonObject{{"operation", "updateDocument"},
                                        {"index", "my_index"},
                                        {"id", "doc-1"},
                                        {"body", QJsonObject{{"doc", QJsonObject{{"status", "published"}}}}}});
            addJsonTemplate(Icon::Remove, QStringLiteral("删除单条文档"),
                            QJsonObject{{"operation", "deleteDocument"},
                                        {"index", "my_index"},
                                        {"id", "doc-1"}});
            addJsonTemplate(Icon::Import, QStringLiteral("Bulk 批量操作"),
                            QJsonObject{{"operation", "bulk"},
                                        {"index", "my_index"},
                                        {"actions", QJsonArray{
                                            QJsonObject{{"action", "index"}, {"id", "1"}, {"doc", QJsonObject{{"title", "Item 1"}}}}
                                        }}});
            addJsonTemplate(Icon::Link, QStringLiteral("更新别名 (updateAliases)"),
                            QJsonObject{{"operation", "updateAliases"},
                                        {"body", QJsonObject{{"actions", QJsonArray{
                                            QJsonObject{{"add", QJsonObject{{"index", "my_index"}, {"alias", "my_alias"}}}}
                                        }}}}});
            addJsonTemplate(Icon::Terminal, QStringLiteral("自由 REST 请求"),
                            QJsonObject{{"operation", "rest"},
                                        {"method", "GET"},
                                        {"path", "/_cluster/health"}});
        }

        if (isMeili) {
            addJsonTemplate(Icon::Refresh, QStringLiteral("查看异步任务"),
                            QJsonObject{{"operation", "task"}, {"taskUid", 0}});
        }
        break;
    }
    case QueryTemplateFamily::Vector:
        addJsonTemplate(Icon::Info, QStringLiteral("查看服务信息"), QJsonObject{{"operation", "info"}});
        addJsonTemplate(Icon::Tables, QStringLiteral("列出集合"), QJsonObject{{"operation", "collections"}});
        addJsonTemplate(Icon::Search, QStringLiteral("向量相似度检索"),
                        QJsonObject{{"operation", "search"},
                                    {"collection", "my_collection"},
                                    {"vector", QJsonArray{0.1, 0.2, 0.3}},
                                    {"limit", 10}});
        break;
    case QueryTemplateFamily::Document:
        if (isMongoFamily(driver)) {
            addJsonTemplate(Icon::Search, QStringLiteral("查询文档"),
                            QJsonObject{{"find", "my_collection"},
                                        {"filter", QJsonObject{}},
                                        {"limit", 20}});
            addJsonTemplate(Icon::Bi, QStringLiteral("聚合管道"),
                            QJsonObject{{"aggregate", "my_collection"},
                                        {"pipeline", QJsonArray{
                                            QJsonObject{{"$limit", 20}}
                                        }},
                                        {"cursor", QJsonObject{}}});
            addJsonTemplate(Icon::Filter, QStringLiteral("统计文档数量"),
                            QJsonObject{{"count", "my_collection"},
                                        {"query", QJsonObject{}}});
            addJsonTemplate(Icon::Tables, QStringLiteral("列出集合"),
                            QJsonObject{{"listCollections", 1}});
        } else {
            addJsonTemplate(Icon::Info, QStringLiteral("查看服务信息"), QJsonObject{{"operation", "info"}});
            addJsonTemplate(Icon::Tables, QStringLiteral("列出集合/表"), QJsonObject{{"operation", "list"}});
        }
        break;
    case QueryTemplateFamily::Graph:
        if (driver == DatabaseKind::NebulaGraph) {
            addTextTemplate(Icon::Tables, QStringLiteral("列出图空间"), QStringLiteral("SHOW SPACES;"));
            addTextTemplate(Icon::Columns, QStringLiteral("列出标签"), QStringLiteral("SHOW TAGS;"));
            addTextTemplate(Icon::Network, QStringLiteral("采样节点"), QStringLiteral("MATCH (v) RETURN v LIMIT 25;"));
        } else {
            addTextTemplate(Icon::Network, QStringLiteral("采样节点"), QStringLiteral("MATCH (n) RETURN n LIMIT 25"));
            addTextTemplate(Icon::Columns, QStringLiteral("列出节点标签"), QStringLiteral("CALL db.labels()"));
            addTextTemplate(Icon::Filter, QStringLiteral("查看索引"), QStringLiteral("SHOW INDEXES"));
        }
        break;
    case QueryTemplateFamily::TimeSeries:
        if (driver == DatabaseKind::VictoriaMetrics) {
            addTextTemplate(Icon::Bi, QStringLiteral("实例存活指标"), QStringLiteral("up"));
            addTextTemplate(Icon::Bi, QStringLiteral("请求速率"), QStringLiteral("rate(http_requests_total[5m])"));
        } else {
            addTextTemplate(Icon::Tables, QStringLiteral("列出测量值"), QStringLiteral("SHOW MEASUREMENTS"));
            addTextTemplate(Icon::Bi, QStringLiteral("Flux 最近 1 小时"),
                            QStringLiteral("from(bucket: \"my_bucket\")\n  |> range(start: -1h)\n  |> limit(n: 50)"));
        }
        break;
    case QueryTemplateFamily::Cql:
        addTextTemplate(Icon::Tables, QStringLiteral("分区与聚簇建表"),
                        QStringLiteral("CREATE TABLE IF NOT EXISTS events (\n    tenant text,\n    bucket int,\n    ts timestamp,\n    payload text,\n    PRIMARY KEY ((tenant, bucket), ts)\n) WITH CLUSTERING ORDER BY (ts DESC);"));
        addTextTemplate(Icon::Add, QStringLiteral("向量表与 SAI 索引"),
                        QStringLiteral("CREATE TABLE IF NOT EXISTS docs (\n    id uuid PRIMARY KEY,\n    title text,\n    embedding vector<float, 3>\n);\nCREATE INDEX IF NOT EXISTS idx_docs_emb ON docs (embedding) USING 'sai' WITH OPTIONS = { 'similarity_function': 'COSINE' };"));
        addTextTemplate(Icon::Search, QStringLiteral("ANN 向量相似度查询"),
                        QStringLiteral("SELECT id, title FROM docs ORDER BY embedding ANN OF [0.1, 0.2, 0.3] LIMIT 5;"));
        addTextTemplate(Icon::Edit, QStringLiteral("LWT 条件写入（含 TTL）"),
                        QStringLiteral("INSERT INTO users (id, name) VALUES (uuid(), 'Alice') IF NOT EXISTS USING TTL 86400;"));
        addTextTemplate(Icon::Import, QStringLiteral("UNLOGGED BATCH 写入"),
                        QStringLiteral("BEGIN UNLOGGED BATCH\n    INSERT INTO events (tenant, bucket, ts, payload) VALUES ('t1', 1, toTimestamp(now()), 'a');\n    INSERT INTO events (tenant, bucket, ts, payload) VALUES ('t1', 1, toTimestamp(now()), 'b');\nAPPLY BATCH;"));
        addTextTemplate(Icon::Filter, QStringLiteral("查看单元格 TTL 与 WRITETIME"),
                        QStringLiteral("SELECT id, name, TTL(name), WRITETIME(name) FROM users LIMIT 10;"));
        addTextTemplate(Icon::Terminal, QStringLiteral("会话一致性与追踪指令"),
                        QStringLiteral("CONSISTENCY LOCAL_QUORUM;\nTRACING ON;\nSELECT * FROM users LIMIT 10;\nTRACING OFF;"));
        break;
    case QueryTemplateFamily::None:
        break;
    }
}

void applyQueryToolbarSurface(QWidget *pane,
                              ui::OverflowStrip *viewToolbar,
                              const QuerySurfaceSpec &spec,
                              DatabaseKind driver,
                              bool isQueryTab,
                              bool visualInteractive,
                              bool sourceAvailable,
                              bool editorWritable,
                              bool hasProfile,
                              const QString &cqlProfileDefault,
                              QToolButton *openScriptBtn,
                              QToolButton *saveScriptBtn,
                              QToolButton *runStatement,
                              QToolButton *formatBtn,
                              QToolButton *parseAstBtn,
                              QToolButton *conversionBtn,
                              QToolButton *optimizeBtn,
                              QToolButton *explainBtn,
                              QToolButton *outlineToggleBtn,
                              QToolButton *searchCommandsBtn,
                              QToolButton *engineWorkbenchBtn,
                              QWidget *transactionTools,
                              QTabWidget *resultTabs,
                              QWidget *planView) {
    if (isQueryTab) {
        if (transactionTools && transactionTools->isHidden() == spec.showTransactionBar)
            transactionTools->setVisible(spec.showTransactionBar);
        if (runStatement && runStatement->isHidden() == spec.supportsRunStatement)
            runStatement->setVisible(spec.supportsRunStatement);

        if (viewToolbar) {
            viewToolbar->setButtonExcluded(parseAstBtn, !spec.supportsAst);
            viewToolbar->setButtonExcluded(conversionBtn, !spec.supportsConversion);
            viewToolbar->setButtonExcluded(optimizeBtn, !spec.supportsOptimize);
            viewToolbar->setButtonExcluded(explainBtn, spec.diagnostic == QueryDiagnosticMode::None);
            viewToolbar->setButtonExcluded(outlineToggleBtn, !spec.supportsOutline);
            viewToolbar->setStatusExcluded(!spec.supportsSqlResultTabs);
        }
        setQueryButtonLabel(openScriptBtn, spec.openScriptActionKey);
        setQueryButtonLabel(saveScriptBtn, spec.saveScriptActionKey);
        setQueryButtonLabel(formatBtn, spec.formatActionKey);
        setQueryButtonLabel(optimizeBtn, spec.optimizeActionKey);
        if (explainBtn && spec.diagnostic != QueryDiagnosticMode::None) {
            setQueryButtonLabel(explainBtn, spec.diagnosticActionKey);
            explainBtn->setToolTip(quesail::trText(spec.diagnosticTooltipKey));
        }
    }

    if (searchCommandsBtn) {
        const bool visible = isQueryTab && spec.templateFamily != QueryTemplateFamily::None;
        if (viewToolbar)
            viewToolbar->setButtonExcluded(searchCommandsBtn, !visible);
        searchCommandsBtn->setEnabled(visible && editorWritable);
    }

    if (engineWorkbenchBtn) {
        const bool visible = isQueryTab && spec.workbenchKind != QueryWorkbenchKind::None;
        if (visible) {
            engineWorkbenchBtn->setObjectName(spec.workbenchObjectName);
            setQueryButtonLabel(engineWorkbenchBtn, spec.workbenchActionKey);
            using Icon = ui::QuickActionIcon;
            const Icon wbIcon =
                spec.workbenchKind == QueryWorkbenchKind::Mq ? Icon::Message
                : spec.workbenchKind == QueryWorkbenchKind::Graph ? Icon::Network
                : spec.workbenchKind == QueryWorkbenchKind::Kv ? Icon::Key
                : Icon::Bi;
            ui::setButtonIcon(engineWorkbenchBtn, wbIcon);
        } else {
            engineWorkbenchBtn->setObjectName(QStringLiteral("openEngineWorkbench"));
        }
        if (viewToolbar)
            viewToolbar->setButtonExcluded(engineWorkbenchBtn, !visible);
        else {
            engineWorkbenchBtn->setProperty("overflowExcluded", !visible);
            engineWorkbenchBtn->setVisible(visible);
        }
        engineWorkbenchBtn->setEnabled(visible && hasProfile);
    }

    if (parseAstBtn)
        parseAstBtn->setEnabled(visualInteractive && sourceAvailable && spec.supportsAst);
    if (explainBtn)
        explainBtn->setEnabled(visualInteractive && sourceAvailable &&
                               spec.diagnostic != QueryDiagnosticMode::None);
    if (formatBtn)
        formatBtn->setEnabled(sourceAvailable && spec.formatSupported);
    if (conversionBtn)
        conversionBtn->setEnabled(sourceAvailable && spec.supportsConversion);
    if (optimizeBtn)
        optimizeBtn->setEnabled(sourceAvailable && spec.supportsOptimize);

    if (resultTabs && planView) {
        const int planIdx = resultTabs->indexOf(planView);
        if (planIdx >= 0) {
            const QString title = quesail::trText(spec.planTabTitleKey);
            if (resultTabs->tabText(planIdx) != title)
                resultTabs->setTabText(planIdx, title);
        }
    }

    syncCqlConsistencyControl(pane, driver, cqlProfileDefault);
    syncTimeSeriesToolbarControl(pane, driver, isQueryTab && spec.supportsTimeSeriesBar);
    if (!isQueryTab || !spec.supportsDialectSelector)
        hideQueryDialectControl(pane);
}

} // namespace quesail
