// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/catalog.hpp"
#include "quesail/search_index.hpp"
#include "search_index_mapping_builder.hpp"
#include "search_tree_actions.hpp"

#include <QAction>
#include <QJsonDocument>
#include <QMenu>
#include <QWidget>

using namespace quesail;
using namespace quesail::searchui;

class SearchIndexUxTest final : public QObject {
    Q_OBJECT

private slots:
    void clearIndexRequestValidation() {
        QVERIFY(isSearchManagementOperation(QStringLiteral("clearIndex")));

        const QJsonObject validCmd{
            {QStringLiteral("operation"), QStringLiteral("clearIndex")},
            {QStringLiteral("index"), QStringLiteral("orders-2026")},
            {QStringLiteral("uuid"), QStringLiteral("abcDEF123456")},
            {QStringLiteral("confirm"), QStringLiteral("orders-2026")}
        };

        for (const auto driver : {DatabaseKind::Elasticsearch, DatabaseKind::OpenSearch, DatabaseKind::Easysearch}) {
            const auto req = searchManagementRequest(driver, false, validCmd);
            QCOMPARE(req.method, QByteArray("POST"));
            QCOMPARE(req.path, QByteArray("/orders-2026/_delete_by_query?conflicts=proceed&refresh=true"));
            QCOMPARE(req.contentType, QByteArray("application/json"));
            QCOMPARE(req.body, QByteArray(R"({"query":{"match_all":{}}})"));
            QCOMPARE(req.target, QStringLiteral("orders-2026"));
            QCOMPARE(req.expectedUuid, QStringLiteral("abcDEF123456"));
            QVERIFY(req.writes);
        }

        // Reject read-only connection.
        QVERIFY_EXCEPTION_THROWN(searchManagementRequest(DatabaseKind::Elasticsearch, true, validCmd), std::runtime_error);

        // Reject missing or invalid UUID.
        auto badUuid = validCmd;
        badUuid.remove(QStringLiteral("uuid"));
        QVERIFY_EXCEPTION_THROWN(searchManagementRequest(DatabaseKind::Elasticsearch, false, badUuid), std::runtime_error);

        badUuid[QStringLiteral("uuid")] = QStringLiteral("short");
        QVERIFY_EXCEPTION_THROWN(searchManagementRequest(DatabaseKind::Elasticsearch, false, badUuid), std::runtime_error);

        // Reject mismatched confirm.
        auto badConfirm = validCmd;
        badConfirm[QStringLiteral("confirm")] = QStringLiteral("other-index");
        QVERIFY_EXCEPTION_THROWN(searchManagementRequest(DatabaseKind::Elasticsearch, false, badConfirm), std::runtime_error);

        // Reject system index and _all.
        for (const auto &badName : {QStringLiteral(".kibana"), QStringLiteral("_all")}) {
            auto badIndex = validCmd;
            badIndex[QStringLiteral("index")] = badName;
            badIndex[QStringLiteral("confirm")] = badName;
            QVERIFY_EXCEPTION_THROWN(searchManagementRequest(DatabaseKind::Elasticsearch, false, badIndex), std::runtime_error);
        }
    }

    void mappingBuilderHandlesNestedKeywordAndAttributes() {
        QVector<SearchMappingFieldRow> rows;

        SearchMappingFieldRow title;
        title.name = QStringLiteral("title");
        title.type = QStringLiteral("text");
        title.analyzer = QStringLiteral("ik_max_word");
        title.searchAnalyzer = QStringLiteral("ik_smart");
        title.addKeywordSubfield = true;
        title.ignoreAbove = 512;
        rows.append(title);

        SearchMappingFieldRow userName;
        userName.name = QStringLiteral("user.name");
        userName.type = QStringLiteral("keyword");
        userName.ignoreAbove = 128;
        userName.nullValue = QStringLiteral("anonymous");
        rows.append(userName);

        SearchMappingFieldRow userAge;
        userAge.name = QStringLiteral("user.age");
        userAge.type = QStringLiteral("integer");
        userAge.docValues = false;
        rows.append(userAge);

        SearchMappingFieldRow created;
        created.name = QStringLiteral("created_at");
        created.type = QStringLiteral("date");
        created.dateFormat = QStringLiteral("yyyy-MM-dd HH:mm:ss||epoch_millis");
        rows.append(created);

        SearchMappingFieldRow emb;
        emb.name = QStringLiteral("embedding");
        emb.type = QStringLiteral("dense_vector");
        emb.vectorDims = 768;
        emb.vectorSimilarity = QStringLiteral("cosine");
        rows.append(emb);

        SearchMappingFieldRow raw;
        raw.name = QStringLiteral("raw_payload");
        raw.type = QStringLiteral("keyword");
        raw.indexed = false;
        rows.append(raw);

        QString err;
        const QJsonObject props = buildSearchMappingProperties(rows, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const auto titleObj = props.value(QStringLiteral("title")).toObject();
        QCOMPARE(titleObj.value(QStringLiteral("type")).toString(), QStringLiteral("text"));
        QCOMPARE(titleObj.value(QStringLiteral("analyzer")).toString(), QStringLiteral("ik_max_word"));
        QCOMPARE(titleObj.value(QStringLiteral("search_analyzer")).toString(), QStringLiteral("ik_smart"));
        const auto kwSub = titleObj.value(QStringLiteral("fields")).toObject()
                               .value(QStringLiteral("keyword")).toObject();
        QCOMPARE(kwSub.value(QStringLiteral("type")).toString(), QStringLiteral("keyword"));
        QCOMPARE(kwSub.value(QStringLiteral("ignore_above")).toInt(), 512);

        const auto userProps = props.value(QStringLiteral("user")).toObject()
                                   .value(QStringLiteral("properties")).toObject();
        QCOMPARE(userProps.value(QStringLiteral("name")).toObject().value(QStringLiteral("ignore_above")).toInt(), 128);
        QCOMPARE(userProps.value(QStringLiteral("name")).toObject().value(QStringLiteral("null_value")).toString(), QStringLiteral("anonymous"));
        QCOMPARE(userProps.value(QStringLiteral("age")).toObject().value(QStringLiteral("doc_values")).toBool(true), false);

        QCOMPARE(props.value(QStringLiteral("created_at")).toObject().value(QStringLiteral("format")).toString(),
                 QStringLiteral("yyyy-MM-dd HH:mm:ss||epoch_millis"));
        const auto embObj = props.value(QStringLiteral("embedding")).toObject();
        QCOMPARE(embObj.value(QStringLiteral("dims")).toInt(), 768);
        QCOMPARE(embObj.value(QStringLiteral("similarity")).toString(), QStringLiteral("cosine"));
        QCOMPARE(props.value(QStringLiteral("raw_payload")).toObject().value(QStringLiteral("index")).toBool(true), false);

        // Duplicate leaf path must fail.
        QString dupErr;
        buildSearchMappingProperties({userName, userName}, &dupErr);
        QVERIFY(!dupErr.isEmpty());

        // Empty segment must fail.
        SearchMappingFieldRow badPath;
        badPath.name = QStringLiteral("user..name");
        QString segErr;
        buildSearchMappingProperties({badPath}, &segErr);
        QVERIFY(!segErr.isEmpty());

        // Leaf vs nested object conflict must fail.
        SearchMappingFieldRow conflictParent;
        conflictParent.name = QStringLiteral("user");
        conflictParent.type = QStringLiteral("keyword");
        QString conflictErr;
        buildSearchMappingProperties({conflictParent, userName}, &conflictErr);
        QVERIFY(!conflictErr.isEmpty());
    }

    void createIndexBodyAndPresets() {
        SearchCreateIndexSpec spec;
        spec.indexName = QStringLiteral("orders-2026");
        spec.shards = 3;
        spec.replicas = 2;
        spec.refreshInterval = QStringLiteral("5s");
        spec.dynamicPolicy = QStringLiteral("strict");
        spec.aliases = QStringList{QStringLiteral("orders-active"), QStringLiteral("orders-read")};
        spec.fields = searchIndexPresetFields(QStringLiteral("cn_search"));

        QString err;
        const QJsonObject body = buildSearchCreateIndexBody(spec, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(body.value(QStringLiteral("settings")).toObject().value(QStringLiteral("number_of_shards")).toInt(), 3);
        QCOMPARE(body.value(QStringLiteral("settings")).toObject().value(QStringLiteral("number_of_replicas")).toInt(), 2);
        QCOMPARE(body.value(QStringLiteral("mappings")).toObject().value(QStringLiteral("dynamic")).toString(), QStringLiteral("strict"));
        QVERIFY(body.value(QStringLiteral("aliases")).toObject().contains(QStringLiteral("orders-active")));

        const QJsonObject candidate{
            {QStringLiteral("operation"), QStringLiteral("createIndex")},
            {QStringLiteral("index"), spec.indexName},
            {QStringLiteral("body"), body}
        };
        const auto change = searchIndexChange(DatabaseKind::Elasticsearch, false, candidate);
        QCOMPARE(change.method, QByteArray("PUT"));

        // Verify all 3 presets build valid createIndex definitions.
        for (const auto &preset : {QStringLiteral("general"), QStringLiteral("logs"), QStringLiteral("cn_search")}) {
            SearchCreateIndexSpec pSpec;
            pSpec.indexName = QStringLiteral("idx-") + preset.toLower().replace(QLatin1Char('_'), QLatin1Char('-'));
            pSpec.fields = searchIndexPresetFields(preset);
            QString pErr;
            const auto pBody = buildSearchCreateIndexBody(pSpec, &pErr);
            QVERIFY2(pErr.isEmpty(), qPrintable(pErr));
            QVERIFY(!pBody.value(QStringLiteral("mappings")).toObject().value(QStringLiteral("properties")).toObject().isEmpty());
        }
    }

    void dynamicSettingsBuilder() {
        SearchDynamicSettingsSpec spec;
        spec.applyReplicas = true;
        spec.replicas = 2;
        spec.refreshInterval = QStringLiteral("30s");
        spec.maxResultWindow = QStringLiteral("50000");
        spec.readOnlyAllowDelete = QStringLiteral("false");

        QString err;
        const auto body = buildSearchDynamicSettingsBody(spec, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        const auto idx = body.value(QStringLiteral("index")).toObject();
        QCOMPARE(idx.value(QStringLiteral("number_of_replicas")).toInt(), 2);
        QCOMPARE(idx.value(QStringLiteral("refresh_interval")).toString(), QStringLiteral("30s"));
        QCOMPARE(idx.value(QStringLiteral("max_result_window")).toInt(), 50000);
        QCOMPARE(idx.value(QStringLiteral("blocks")).toObject().value(QStringLiteral("read_only_allow_delete")).toBool(true), false);

        // Reject empty spec.
        QString emptyErr;
        buildSearchDynamicSettingsBody({}, &emptyErr);
        QVERIFY(!emptyErr.isEmpty());

        // Reject invalid max_result_window.
        SearchDynamicSettingsSpec badWin;
        badWin.maxResultWindow = QStringLiteral("-10");
        QString badErr;
        buildSearchDynamicSettingsBody(badWin, &badErr);
        QVERIFY(!badErr.isEmpty());
    }

    void treeContextMenuActionsAndEnablement() {
        QWidget parent;
        quesail::ui::SearchTreeActionCallbacks cbs;
        cbs.openQueryDraft = [](const QString &) {};

        // Folder node: only Create Index.
        {
            QMenu menu;
            CatalogNode folder;
            folder.kind = QStringLiteral("searchIndexes");
            quesail::ui::appendSearchIndexTreeActions(menu, &parent, DatabaseKind::Elasticsearch, folder, true, cbs);
            auto *create = menu.findChild<QAction *>(QStringLiteral("contextSearchCreateIndex"));
            QVERIFY(create && create->isEnabled());
            QVERIFY(!menu.findChild<QAction *>(QStringLiteral("contextSearchDeleteIndex")));
        }

        // Normal user index with UUID: all quick actions enabled.
        {
            QMenu menu;
            CatalogNode idx;
            idx.kind = QStringLiteral("searchIndex");
            idx.object = QStringLiteral("orders-2026");
            idx.key = QStringLiteral("abcDEF123456");
            quesail::ui::appendSearchIndexTreeActions(menu, &parent, DatabaseKind::Elasticsearch, idx, true, cbs);
            for (const auto &name : {
                     QStringLiteral("contextSearchCreateIndex"),
                     QStringLiteral("contextSearchEditSettings"),
                     QStringLiteral("contextSearchEditMapping"),
                     QStringLiteral("contextSearchRefreshIndex"),
                     QStringLiteral("contextSearchClearIndex"),
                     QStringLiteral("contextSearchDeleteIndex")}) {
                auto *act = menu.findChild<QAction *>(name);
                QVERIFY2(act && act->isEnabled(), qPrintable(name));
            }
            QVERIFY(menu.findChild<QMenu *>(QStringLiteral("contextSearchIndexOpsMenu")));
        }

        // System index: edit/refresh/clear/delete disabled, create still enabled.
        {
            QMenu menu;
            CatalogNode sys;
            sys.kind = QStringLiteral("searchIndex");
            sys.object = QStringLiteral(".kibana");
            sys.key = QStringLiteral("abcDEF123456");
            quesail::ui::appendSearchIndexTreeActions(menu, &parent, DatabaseKind::OpenSearch, sys, true, cbs);
            QVERIFY(menu.findChild<QAction *>(QStringLiteral("contextSearchCreateIndex"))->isEnabled());
            for (const auto &name : {
                     QStringLiteral("contextSearchEditSettings"),
                     QStringLiteral("contextSearchEditMapping"),
                     QStringLiteral("contextSearchRefreshIndex"),
                     QStringLiteral("contextSearchClearIndex"),
                     QStringLiteral("contextSearchDeleteIndex")}) {
                auto *act = menu.findChild<QAction *>(name);
                QVERIFY2(act && !act->isEnabled(), qPrintable(name));
            }
        }

        // Read-only (enabled=false): all actions disabled.
        {
            QMenu menu;
            CatalogNode idx;
            idx.kind = QStringLiteral("searchIndex");
            idx.object = QStringLiteral("orders-2026");
            idx.key = QStringLiteral("abcDEF123456");
            quesail::ui::appendSearchIndexTreeActions(menu, &parent, DatabaseKind::Easysearch, idx, false, cbs);
            for (const auto &name : {
                     QStringLiteral("contextSearchCreateIndex"),
                     QStringLiteral("contextSearchEditSettings"),
                     QStringLiteral("contextSearchEditMapping"),
                     QStringLiteral("contextSearchRefreshIndex"),
                     QStringLiteral("contextSearchClearIndex"),
                     QStringLiteral("contextSearchDeleteIndex")}) {
                auto *act = menu.findChild<QAction *>(name);
                QVERIFY2(act && !act->isEnabled(), qPrintable(name));
            }
        }
    }
};

QTEST_MAIN(SearchIndexUxTest)
#include "search_index_ux_test.moc"
