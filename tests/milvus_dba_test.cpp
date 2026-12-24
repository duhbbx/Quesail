// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "milvus_tools_dialog.hpp"
#include "quesail/milvus_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

namespace {

QJsonObject parseObj(const QString &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    return doc.object();
}

} // namespace

class MilvusDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void collectionAndSchemaBuilders() {
        const QJsonObject listDb = parseObj(buildMilvusListDatabasesCommand());
        QCOMPARE(listDb.value(QStringLiteral("operation")).toString(), QStringLiteral("databases"));

        const QJsonObject createDb = parseObj(buildMilvusCreateDatabaseCommand(
            QStringLiteral("analytics"),
            QJsonObject{{QStringLiteral("database.replica.number"), 2}}));
        QCOMPARE(createDb.value(QStringLiteral("operation")).toString(), QStringLiteral("createDatabase"));
        QCOMPARE(createDb.value(QStringLiteral("dbName")).toString(), QStringLiteral("analytics"));
        QCOMPARE(createDb.value(QStringLiteral("properties")).toObject()
                     .value(QStringLiteral("database.replica.number")).toInt(), 2);

        const QJsonObject dropDb = parseObj(buildMilvusDropDatabaseCommand(QStringLiteral("analytics")));
        QCOMPARE(dropDb.value(QStringLiteral("confirm")).toString(), QStringLiteral("analytics"));

        MilvusCollectionCreateOptions collOpts;
        collOpts.dbName = QStringLiteral("analytics");
        collOpts.collectionName = QStringLiteral("docs");
        collOpts.dimension = 768;
        collOpts.idType = QStringLiteral("VarChar");
        collOpts.autoId = false;
        collOpts.primaryFieldName = QStringLiteral("doc_id");
        collOpts.vectorFieldName = QStringLiteral("embedding");
        collOpts.metricType = QStringLiteral("COSINE");
        collOpts.description = QStringLiteral("Document embeddings");
        const QJsonObject createColl = parseObj(buildMilvusCreateCollectionCommand(collOpts));
        QCOMPARE(createColl.value(QStringLiteral("operation")).toString(), QStringLiteral("createCollection"));
        QCOMPARE(createColl.value(QStringLiteral("dbName")).toString(), QStringLiteral("analytics"));
        QCOMPARE(createColl.value(QStringLiteral("collectionName")).toString(), QStringLiteral("docs"));
        QCOMPARE(createColl.value(QStringLiteral("dimension")).toInt(), 768);
        QCOMPARE(createColl.value(QStringLiteral("idType")).toString(), QStringLiteral("VarChar"));
        QCOMPARE(createColl.value(QStringLiteral("autoID")).toBool(), false);
        QCOMPARE(createColl.value(QStringLiteral("primaryFieldName")).toString(), QStringLiteral("doc_id"));
        QCOMPARE(createColl.value(QStringLiteral("vectorFieldName")).toString(), QStringLiteral("embedding"));
        QCOMPARE(createColl.value(QStringLiteral("metricType")).toString(), QStringLiteral("COSINE"));

        MilvusAddFieldOptions fieldOpts;
        fieldOpts.dbName = QStringLiteral("analytics");
        fieldOpts.collectionName = QStringLiteral("docs");
        fieldOpts.fieldName = QStringLiteral("category");
        fieldOpts.dataType = QStringLiteral("VarChar");
        fieldOpts.maxLength = 128;
        fieldOpts.defaultValueJson = QStringLiteral("\"general\"");
        const QJsonObject addField = parseObj(buildMilvusAddFieldCommand(fieldOpts));
        QCOMPARE(addField.value(QStringLiteral("operation")).toString(), QStringLiteral("addField"));
        const QJsonObject fieldSchema = addField.value(QStringLiteral("schema")).toObject();
        QCOMPARE(fieldSchema.value(QStringLiteral("fieldName")).toString(), QStringLiteral("category"));
        QCOMPARE(fieldSchema.value(QStringLiteral("nullable")).toBool(), true);
        QCOMPARE(fieldSchema.value(QStringLiteral("defaultValue")).toString(), QStringLiteral("general"));
        QCOMPARE(fieldSchema.value(QStringLiteral("elementTypeParams")).toObject()
                     .value(QStringLiteral("max_length")).toInt(), 128);

        const QJsonObject dropColl = parseObj(buildMilvusDropCollectionCommand(
            QStringLiteral("analytics"), QStringLiteral("docs")));
        QCOMPARE(dropColl.value(QStringLiteral("operation")).toString(), QStringLiteral("dropCollection"));
        QCOMPARE(dropColl.value(QStringLiteral("confirm")).toString(), QStringLiteral("analytics/docs"));
    }

    void searchCrudAndIndexBuilders() {
        MilvusSearchOptions sOpts;
        sOpts.dbName = QStringLiteral("default");
        sOpts.collectionName = QStringLiteral("articles");
        sOpts.vectorText = QStringLiteral("[0.1, 0.2, 0.3, 0.4]");
        sOpts.annsField = QStringLiteral("embedding");
        sOpts.filter = QStringLiteral("status == \"pub\"");
        sOpts.outputFields = QStringList{QStringLiteral("title"), QStringLiteral("tag")};
        sOpts.partitionNames = QStringList{QStringLiteral("p_2026")};
        sOpts.limit = 5;
        sOpts.offset = 2;
        sOpts.consistencyLevel = QStringLiteral("Bounded");
        sOpts.searchParamsJson = QStringLiteral("{\"ef\":64}");
        const QJsonObject searchObj = parseObj(buildMilvusSearchCommand(sOpts));
        QCOMPARE(searchObj.value(QStringLiteral("operation")).toString(), QStringLiteral("search"));
        QCOMPARE(searchObj.value(QStringLiteral("data")).toArray().size(), 1);
        QCOMPARE(searchObj.value(QStringLiteral("data")).toArray().at(0).toArray().size(), 4);
        QCOMPARE(searchObj.value(QStringLiteral("limit")).toInt(), 5);
        QCOMPARE(searchObj.value(QStringLiteral("offset")).toInt(), 2);
        QCOMPARE(searchObj.value(QStringLiteral("searchParams")).toObject().value(QStringLiteral("ef")).toInt(), 64);

        const QJsonObject getObj = parseObj(buildMilvusGetCommand(
            QStringLiteral("default"), QStringLiteral("articles"),
            QStringList{QStringLiteral("101"), QStringLiteral("abc")}));
        QCOMPARE(getObj.value(QStringLiteral("operation")).toString(), QStringLiteral("get"));
        QCOMPARE(getObj.value(QStringLiteral("id")).toArray().size(), 2);

        MilvusEntityWriteOptions wOpts;
        wOpts.dbName = QStringLiteral("default");
        wOpts.collectionName = QStringLiteral("articles");
        wOpts.partitionName = QStringLiteral("p_2026");
        wOpts.partialUpdate = true;
        const QJsonArray entities{QJsonObject{{QStringLiteral("id"), 1}, {QStringLiteral("title"), QStringLiteral("hi")}}};
        const QJsonObject upsertObj = parseObj(buildMilvusUpsertCommand(wOpts, entities));
        QCOMPARE(upsertObj.value(QStringLiteral("operation")).toString(), QStringLiteral("upsert"));
        QCOMPARE(upsertObj.value(QStringLiteral("confirm")).toString(), QStringLiteral("default/articles/p_2026"));
        QCOMPARE(upsertObj.value(QStringLiteral("partialUpdate")).toBool(), true);

        const QJsonObject delObj = parseObj(buildMilvusDeleteCommand(
            QStringLiteral("default"), QStringLiteral("articles"), QStringLiteral("id in [1,2]")));
        QCOMPARE(delObj.value(QStringLiteral("operation")).toString(), QStringLiteral("delete"));
        QCOMPARE(delObj.value(QStringLiteral("confirm")).toString(), QStringLiteral("default/articles"));

        const QStringList allIndexTypes = supportedMilvusIndexTypes();
        QCOMPARE(int(allIndexTypes.size()), 9);
        for (int i = 0; i < int(allIndexTypes.size()); ++i) {
            MilvusIndexOptions idxOpts;
            idxOpts.dbName = QStringLiteral("default");
            idxOpts.collectionName = QStringLiteral("articles");
            idxOpts.fieldName = QStringLiteral("f");
            idxOpts.indexName = QStringLiteral("idx_") + allIndexTypes.at(i).toLower();
            idxOpts.indexType = allIndexTypes.at(i);
            idxOpts.metricType = QStringLiteral("L2");
            const QJsonObject idxObj = parseObj(buildMilvusCreateIndexCommand(idxOpts));
            QCOMPARE(idxObj.value(QStringLiteral("operation")).toString(), QStringLiteral("createIndex"));
            const QJsonObject spec = idxObj.value(QStringLiteral("indexParams")).toArray().at(0).toObject();
            QCOMPARE(spec.value(QStringLiteral("params")).toObject().value(QStringLiteral("index_type")).toString(),
                     allIndexTypes.at(i));
            const bool isScalar = (allIndexTypes.at(i) == QStringLiteral("BITMAP") ||
                                   allIndexTypes.at(i) == QStringLiteral("INVERTED"));
            QCOMPARE(spec.contains(QStringLiteral("metricType")), !isScalar);
        }

        const QJsonObject dropIdx = parseObj(buildMilvusDropIndexCommand(
            QStringLiteral("default"), QStringLiteral("articles"), QStringLiteral("idx_hnsw")));
        QCOMPARE(dropIdx.value(QStringLiteral("confirm")).toString(), QStringLiteral("default/articles/idx_hnsw"));

        const QJsonObject releaseObj = parseObj(buildMilvusReleaseCollectionCommand(
            QStringLiteral("default"), QStringLiteral("articles")));
        QCOMPARE(releaseObj.value(QStringLiteral("confirm")).toString(), QStringLiteral("default/articles"));

        const QJsonObject dropPart = parseObj(buildMilvusDropPartitionCommand(
            QStringLiteral("default"), QStringLiteral("articles"), QStringLiteral("p_old")));
        QCOMPARE(dropPart.value(QStringLiteral("confirm")).toString(), QStringLiteral("default/articles/p_old"));

        const QJsonObject grantRole = parseObj(buildMilvusGrantRoleCommand(
            QStringLiteral("alice"), QStringLiteral("reader")));
        QCOMPARE(grantRole.value(QStringLiteral("operation")).toString(), QStringLiteral("accountGrantRole"));

        const QJsonObject grantPriv = parseObj(buildMilvusGrantPrivilegeCommand(
            QStringLiteral("reader"), QStringLiteral("default"), QStringLiteral("*"), QStringLiteral("Search")));
        QCOMPARE(grantPriv.value(QStringLiteral("operation")).toString(), QStringLiteral("accountGrantPrivilege"));
    }

    void validationErrors() {
        QVERIFY_EXCEPTION_THROWN(milvusDbaValidateDatabaseName(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusDbaValidateDatabaseName(QStringLiteral("bad/db")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusDbaValidateCollectionName(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildMilvusDropCollectionCommand(QStringLiteral("default"), QStringLiteral("docs"), QStringLiteral("wrong")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildMilvusDeleteCommand(QStringLiteral("default"), QStringLiteral("docs"), QStringLiteral("   ")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusDbaParseVector(QStringLiteral("")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusDbaParseVector(QStringLiteral("[1.0, \"x\"]")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(milvusDbaParseVector(QStringLiteral("0.1, 0.2"), 4), std::runtime_error);

        MilvusCollectionCreateOptions badColl;
        badColl.collectionName = QStringLiteral("docs");
        badColl.dimension = 0;
        QVERIFY_EXCEPTION_THROWN(buildMilvusCreateCollectionCommand(badColl), std::runtime_error);
        badColl.dimension = 128;
        badColl.primaryFieldName = QStringLiteral("same");
        badColl.vectorFieldName = QStringLiteral("same");
        QVERIFY_EXCEPTION_THROWN(buildMilvusCreateCollectionCommand(badColl), std::runtime_error);
        badColl.vectorFieldName = QStringLiteral("vec");
        badColl.idType = QStringLiteral("Float");
        QVERIFY_EXCEPTION_THROWN(buildMilvusCreateCollectionCommand(badColl), std::runtime_error);

        MilvusIndexOptions badIdx;
        badIdx.collectionName = QStringLiteral("docs");
        badIdx.fieldName = QStringLiteral("vec");
        badIdx.indexType = QStringLiteral("UNKNOWN_INDEX");
        QVERIFY_EXCEPTION_THROWN(buildMilvusCreateIndexCommand(badIdx), std::runtime_error);
    }

    void jsonlRoundTripAndParsers() {
        const QString jsonl = QStringLiteral(
            "{\"id\":1,\"tag\":\"a\",\"vec\":[0.1,0.2]}\n\n"
            "{\"id\":2,\"tag\":\"b\",\"vec\":[0.3,0.4]}\n"
            "not-json\n");
        const auto parsed = parseMilvusEntitiesJsonl(jsonl);
        QCOMPARE(int(parsed.entities.size()), 2);
        QCOMPARE(parsed.skippedEmptyLines, 2);
        QCOMPARE(int(parsed.errors.size()), 1);

        const QString exported = exportMilvusEntitiesJsonl(parsed.entities);
        const auto reparsed = parseMilvusEntitiesJsonl(exported);
        QCOMPARE(int(reparsed.entities.size()), 2);
        QCOMPARE(int(reparsed.errors.size()), 0);
        QVERIFY_EXCEPTION_THROWN(parseMilvusEntitiesJsonl(exported, 1), std::runtime_error);

        QueryResult namesRes;
        namesRes.columns = QStringList{QStringLiteral("名称")};
        namesRes.rows = {{QStringLiteral("c1")}, {QStringLiteral("c2")}};
        QCOMPARE(parseMilvusNameList(namesRes), (QStringList{QStringLiteral("c1"), QStringLiteral("c2")}));

        QueryResult statsRes;
        statsRes.columns = QStringList{QStringLiteral("属性"), QStringLiteral("值")};
        statsRes.rows = {{QStringLiteral("rowCount"), 4096}};
        const auto stats = parseMilvusCollectionStats(statsRes);
        QVERIFY(stats.hasRowCount);
        QCOMPARE(stats.rowCount, qint64(4096));

        QueryResult loadRes;
        loadRes.columns = QStringList{QStringLiteral("属性"), QStringLiteral("值")};
        loadRes.rows = {{QStringLiteral("loadState"), QStringLiteral("LoadStateLoaded")},
                        {QStringLiteral("loadProgress"), 100}};
        const auto loadInfo = parseMilvusLoadState(loadRes);
        QVERIFY(loadInfo.loaded);
        QCOMPARE(loadInfo.loadProgress, QStringLiteral("100"));

        QueryResult fieldRes;
        fieldRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("type"), QStringLiteral("primaryKey")};
        fieldRes.rows = {{QStringLiteral("id"), QStringLiteral("Int64"), true},
                         {QStringLiteral("vec"), QStringLiteral("FloatVector"), false}};
        const auto fields = parseMilvusFields(fieldRes);
        QCOMPARE(int(fields.size()), 2);
        QVERIFY(fields.at(0).primaryKey);

        QueryResult idxRes;
        idxRes.columns = QStringList{QStringLiteral("indexName"), QStringLiteral("fieldName"),
                                     QStringLiteral("indexType"), QStringLiteral("metricType")};
        idxRes.rows = {{QStringLiteral("idx_vec"), QStringLiteral("vec"),
                        QStringLiteral("HNSW"), QStringLiteral("COSINE")}};
        const auto idxs = parseMilvusIndexes(idxRes);
        QCOMPARE(int(idxs.size()), 1);
        QCOMPARE(idxs.at(0).indexType, QStringLiteral("HNSW"));

        QueryResult hitRes;
        hitRes.columns = QStringList{QStringLiteral("id"), QStringLiteral("distance"), QStringLiteral("title")};
        hitRes.rows = {{11, 0.9125, QStringLiteral("Hello")}};
        const auto hits = parseMilvusSearchHits(hitRes);
        QCOMPARE(int(hits.size()), 1);
        QCOMPARE(hits.at(0).id, QStringLiteral("11"));
        QVERIFY(hits.at(0).hasDistance);
        QVERIFY(hits.at(0).fieldsJson.contains(QStringLiteral("Hello")));
        QVERIFY(exportMilvusEntitiesJsonl(hitRes).contains(QStringLiteral("Hello")));
    }

    void maintenanceScriptsAndQdrantTemplates() {
        const QString flush = buildMilvusFlushScript(QStringLiteral("default"), QStringLiteral("docs"));
        QVERIFY(flush.contains(QStringLiteral("client.flush(")));
        QVERIFY(flush.contains(QStringLiteral("MILVUS_TOKEN")));

        const QString compact = buildMilvusCompactionScript(QStringLiteral("default"), QStringLiteral("docs"), true);
        QVERIFY(compact.contains(QStringLiteral("client.compact(")));
        QVERIFY(compact.contains(QStringLiteral("get_compaction_state")));

        const QString alias = buildMilvusAliasSwitchScript(
            QStringLiteral("default"), QStringLiteral("prod_docs"), QStringLiteral("docs_v2"));
        QVERIFY(alias.contains(QStringLiteral("alter_alias")));
        QVERIFY(alias.contains(QStringLiteral("/v2/vectordb/aliases/alter")));

        MilvusRbacGrantOptions rbac;
        rbac.userName = QStringLiteral("bob");
        rbac.roleName = QStringLiteral("writer");
        rbac.dbName = QStringLiteral("default");
        rbac.collectionName = QStringLiteral("docs");
        rbac.privilege = QStringLiteral("Insert");
        rbac.revoke = true;
        const QString rbacScript = buildMilvusRbacScript(rbac);
        QVERIFY(rbacScript.contains(QStringLiteral("revoke_role")));
        QVERIFY(rbacScript.contains(QStringLiteral("revoke_privilege_v2")));

        QdrantCollectionTemplateOptions qc;
        qc.collectionName = QStringLiteral("items");
        qc.vectorSize = 384;
        qc.distance = QStringLiteral("Cosine");
        qc.onDiskPayload = true;
        const QJsonObject qcObj = parseObj(buildQdrantCreateCollectionCommand(qc));
        QCOMPARE(qcObj.value(QStringLiteral("operation")).toString(), QStringLiteral("createCollection"));
        QCOMPARE(qcObj.value(QStringLiteral("vectors")).toObject().value(QStringLiteral("size")).toInt(), 384);
        QCOMPARE(qcObj.value(QStringLiteral("on_disk_payload")).toBool(), true);

        QdrantSearchTemplateOptions qs;
        qs.collectionName = QStringLiteral("items");
        qs.vectorText = QStringLiteral("0.25 0.5 0.75");
        qs.limit = 8;
        const QJsonObject qsObj = parseObj(buildQdrantSearchCommand(qs));
        QCOMPARE(qsObj.value(QStringLiteral("operation")).toString(), QStringLiteral("query"));
        QCOMPARE(qsObj.value(QStringLiteral("query")).toArray().size(), 3);

        const QString snap = buildQdrantSnapshotTemplate(QStringLiteral("items"), QStringLiteral("http://127.0.0.1:6333"));
        QVERIFY(snap.contains(QStringLiteral("/collections/items/snapshots")));
        QVERIFY(snap.contains(QStringLiteral("QDRANT_API_KEY")));
    }

    void dialogOffscreenSwitchingAndPreviews() {
        setCurrentThemeId(QStringLiteral("light"));
        ConnectionProfile milvusProfile;
        milvusProfile.driver = DatabaseKind::Milvus;
        milvusProfile.name = QStringLiteral("Local Milvus");
        milvusProfile.host = QStringLiteral("127.0.0.1");
        milvusProfile.port = 19530;
        milvusProfile.database = QStringLiteral("default");

        QPointer<ui::MilvusToolsDialog> dlg = new ui::MilvusToolsDialog(milvusProfile, 1, QStringLiteral("articles"));
        QCOMPARE(dlg->engine(), VectorDbaEngine::Milvus);
        QCOMPARE(dlg->currentPageIndex(), 1);
        dlg->switchToPage(0);
        QCOMPARE(dlg->currentPageIndex(), 0);
        dlg->setCollectionFormValues(QStringLiteral("analytics"), QStringLiteral("docs"), 256, QStringLiteral("L2"));
        dlg->previewCreateCollectionCommand();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("\"createCollection\"")));
        dlg->setAddFieldFormValues(QStringLiteral("lang"), QStringLiteral("VarChar"), 16);
        dlg->previewAddFieldCommand();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("\"nullable\": true")));
        dlg->switchToPage(1);
        dlg->setSearchFormValues(QStringLiteral("docs"), QStringLiteral("0.1, 0.2, 0.3"), 7, QStringLiteral("id > 0"));
        dlg->previewSearchCommand();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("\"search\"")));
        dlg->switchToPage(2);
        dlg->setIndexFormValues(QStringLiteral("vector"), QStringLiteral("idx_vec"), QStringLiteral("IVF_FLAT"), QStringLiteral("COSINE"));
        dlg->previewCreateIndexCommand();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("IVF_FLAT")));
        dlg->previewLoadStateCommand();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("\"loadState\"")));
        dlg->switchToPage(3);
        dlg->setAliasFormValues(QStringLiteral("docs_prod"), QStringLiteral("docs"));
        dlg->previewFlushScript();
        dlg->previewCompactionScript();
        dlg->previewAliasSwitchScript();
        dlg->setRbacFormValues(QStringLiteral("alice"), QStringLiteral("reader"), QStringLiteral("Search"), false);
        dlg->previewRbacScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("client.flush(")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("client.compact(")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("alter_alias")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("grant_role")));

        setCurrentThemeId(QStringLiteral("dark"));
        dlg->refreshThemeStyles();
        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        QVERIFY(dlg.isNull());

        ConnectionProfile qdrantProfile;
        qdrantProfile.driver = DatabaseKind::Qdrant;
        qdrantProfile.host = QStringLiteral("127.0.0.1");
        qdrantProfile.port = 6333;
        QPointer<ui::MilvusToolsDialog> qDlg = new ui::MilvusToolsDialog(qdrantProfile, 3, QStringLiteral("items"));
        QCOMPARE(qDlg->engine(), VectorDbaEngine::Qdrant);
        QCOMPARE(qDlg->currentPageIndex(), 3);
        qDlg->previewQdrantCollectionCommand();
        qDlg->setSearchFormValues(QStringLiteral("items"), QStringLiteral("0.5, 0.5"), 5);
        qDlg->previewQdrantSearchCommand();
        qDlg->previewQdrantSnapshotTemplate();
        QVERIFY(qDlg->consoleText().contains(QStringLiteral("Qdrant createCollection")));
        QVERIFY(qDlg->consoleText().contains(QStringLiteral("Qdrant query")));
        QVERIFY(qDlg->consoleText().contains(QStringLiteral("/collections/items/snapshots")));
        qDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        QVERIFY(qDlg.isNull());
    }
};

QTEST_MAIN(MilvusDbaTest)
#include "milvus_dba_test.moc"
