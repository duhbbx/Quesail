// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "neo4j_tools_dialog.hpp"
#include "quesail/neo4j_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QPointer>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class Neo4jDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifiersAndEscapingValidation() {
        QCOMPARE(Neo4jDbaValidateIdentifier(QStringLiteral("Person")), QStringLiteral("`Person`"));
        QCOMPARE(Neo4jDbaValidateIdentifier(QStringLiteral("a`b")), QStringLiteral("`a``b`"));
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateIdentifier(QStringLiteral("bad\\name")), std::runtime_error);

        QCOMPARE(Neo4jDbaEscapeStringLiteral(QStringLiteral("O'Brien\nline\\2")),
                 QStringLiteral("'O\\'Brien\\nline\\\\2'"));
        QVERIFY_EXCEPTION_THROWN(
            Neo4jDbaEscapeStringLiteral(QStringLiteral("a") + QChar(0) + QStringLiteral("b")),
            std::runtime_error);

        QCOMPARE(Neo4jDbaValidateDatabaseName(QStringLiteral("graph.prod-1")), QStringLiteral("graph.prod-1"));
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateDatabaseName(QStringLiteral("ab")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateDatabaseName(QStringLiteral("BadCase")), std::runtime_error);

        QCOMPARE(Neo4jDbaValidateCsvUrl(QStringLiteral("file:///import/data.csv")),
                 QStringLiteral("file:///import/data.csv"));
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaValidateCsvUrl(QStringLiteral("ftp://example.com/a.csv")),
                                 std::runtime_error);

        QVERIFY(Neo4jDbaIsNebula(DatabaseKind::NebulaGraph));
        QVERIFY(!Neo4jDbaIsNebula(DatabaseKind::Neo4j));
    }

    void schemaOverviewBuilders() {
        QVERIFY(Neo4jDbaBuildListLabelsCypher().contains(QStringLiteral("CALL db.labels()")));
        QVERIFY(Neo4jDbaBuildListRelationshipTypesCypher().contains(QStringLiteral("CALL db.relationshipTypes()")));
        QVERIFY(Neo4jDbaBuildListPropertyKeysCypher().contains(QStringLiteral("CALL db.propertyKeys()")));
        QVERIFY(Neo4jDbaBuildSchemaVisualizationCypher().contains(QStringLiteral("CALL db.schema.visualization()")));

        const QString allCounts = Neo4jDbaBuildLabelCountsCypher();
        QVERIFY(allCounts.contains(QStringLiteral("UNWIND labels(n)")));
        const QString scopedCounts = Neo4jDbaBuildLabelCountsCypher(QStringList{QStringLiteral("Person"), QStringLiteral("Order")});
        QVERIFY(scopedCounts.contains(QStringLiteral("MATCH (n:`Person`)")));
        QVERIFY(scopedCounts.contains(QStringLiteral("UNION ALL")));
    }

    void nodeAndRelationshipCrudBuilders() {
        Neo4jDbaNodeCrudOptions createOpts;
        createOpts.label = QStringLiteral("User Profile");
        createOpts.propertiesJson = QStringLiteral("{\"id\":\"u'1\",\"age\":28,\"active\":true}");
        createOpts.mode = Neo4jDbaNodeWriteMode::Create;
        const QString createCypher = Neo4jDbaBuildNodeCrudCypher(createOpts);
        QVERIFY(createCypher.startsWith(QStringLiteral("CREATE (n:`User Profile`")));
        QVERIFY(createCypher.contains(QStringLiteral("'u\\'1'")));
        QVERIFY(createCypher.contains(QStringLiteral("`age`: 28")));
        QVERIFY(createCypher.contains(QStringLiteral("`active`: true")));

        Neo4jDbaNodeCrudOptions mergeOpts;
        mergeOpts.label = QStringLiteral("Person");
        mergeOpts.keyProperty = QStringLiteral("id");
        mergeOpts.keyValueJson = QStringLiteral("\"u-42\"");
        mergeOpts.propertiesJson = QStringLiteral("{\"name\":\"Bob\"}");
        mergeOpts.mode = Neo4jDbaNodeWriteMode::Merge;
        QCOMPARE(Neo4jDbaBuildNodeCrudCypher(mergeOpts),
                 QStringLiteral("MERGE (n:`Person` {`id`: 'u-42'}) SET n += {`name`: 'Bob'} RETURN n"));

        Neo4jDbaNodeCrudOptions setOpts = mergeOpts;
        setOpts.mode = Neo4jDbaNodeWriteMode::Set;
        QCOMPARE(Neo4jDbaBuildNodeCrudCypher(setOpts),
                 QStringLiteral("MATCH (n:`Person` {`id`: 'u-42'}) SET n += {`name`: 'Bob'} RETURN n"));

        setOpts.propertiesJson.clear();
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaBuildNodeCrudCypher(setOpts), std::runtime_error);

        Neo4jDbaNodeCrudOptions delOpts = mergeOpts;
        delOpts.mode = Neo4jDbaNodeWriteMode::DetachDelete;
        QCOMPARE(Neo4jDbaBuildNodeCrudCypher(delOpts),
                 QStringLiteral("MATCH (n:`Person` {`id`: 'u-42'}) DETACH DELETE n"));

        Neo4jDbaRelCrudOptions relOpts;
        relOpts.fromLabel = QStringLiteral("Person");
        relOpts.fromKeyProperty = QStringLiteral("id");
        relOpts.fromKeyValueJson = QStringLiteral("1");
        relOpts.relationshipType = QStringLiteral("FOLLOWS");
        relOpts.toLabel = QStringLiteral("Person");
        relOpts.toKeyProperty = QStringLiteral("id");
        relOpts.toKeyValueJson = QStringLiteral("2");
        relOpts.propertiesJson = QStringLiteral("{\"weight\":0.75}");
        relOpts.mode = Neo4jDbaRelWriteMode::Merge;
        const QString relMerge = Neo4jDbaBuildRelCrudCypher(relOpts);
        QVERIFY(relMerge.contains(QStringLiteral("MERGE (a)-[r:`FOLLOWS`]->(b) SET r += {`weight`: 0.75}")));

        relOpts.mode = Neo4jDbaRelWriteMode::Connect;
        QVERIFY(Neo4jDbaBuildRelCrudCypher(relOpts).contains(QStringLiteral("CREATE (a)-[r:`FOLLOWS` {`weight`: 0.75}]->(b)")));

        relOpts.mode = Neo4jDbaRelWriteMode::Disconnect;
        QVERIFY(Neo4jDbaBuildRelCrudCypher(relOpts).endsWith(QStringLiteral("MATCH (a)-[r:`FOLLOWS`]->(b) DELETE r")));
    }

    void loadCsvImportGenerator() {
        Neo4jDbaCsvImportOptions opts;
        opts.csvUrl = QStringLiteral("https://example.com/users.csv");
        opts.label = QStringLiteral("User");
        opts.fieldMappingJson = QStringLiteral("{\"id\":\"user_id\",\"name\":\"full_name\"}");
        opts.mergeKeyProperty = QStringLiteral("id");
        opts.batchSize = 500;
        opts.useMerge = true;
        opts.withHeaders = true;
        const QString cypher = Neo4jDbaBuildLoadCsvCypher(opts);
        QVERIFY(cypher.contains(QStringLiteral("LOAD CSV WITH HEADERS FROM 'https://example.com/users.csv' AS row")));
        QVERIFY(cypher.contains(QStringLiteral("MERGE (n:`User` {`id`: row['user_id']})")));
        QVERIFY(cypher.contains(QStringLiteral("IN TRANSACTIONS OF 500 ROWS")));

        opts.mergeKeyProperty = QStringLiteral("missing");
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaBuildLoadCsvCypher(opts), std::runtime_error);
    }

    void explainProfileAnalyzerDetectsBottlenecks() {
        QCOMPARE(Neo4jDbaBuildExplainCypher(QStringLiteral("EXPLAIN MATCH (n) RETURN n"), true),
                 QStringLiteral("PROFILE MATCH (n) RETURN n"));

        const QString badPlan = QStringLiteral(
            "ProduceResults | Eager | CartesianProduct | Expand(All) | "
            "NodeByLabelScan | AllNodesScan | dbHits: 125000 | pageCacheHits: 100 | pageCacheMisses: 1500");
        const Neo4jDbaPlanAnalysis bad = analyzeNeo4jQueryPlan(badPlan);
        QVERIFY(bad.operators.contains(QStringLiteral("AllNodesScan")));
        QVERIFY(bad.operators.contains(QStringLiteral("NodeByLabelScan")));
        QVERIFY(bad.operators.contains(QStringLiteral("CartesianProduct")));
        QVERIFY(bad.operators.contains(QStringLiteral("Expand(All)")));
        QVERIFY(bad.operators.contains(QStringLiteral("Eager")));
        QCOMPARE(bad.totalDbHits, qint64(125000));
        QCOMPARE(bad.pageCacheMisses, qint64(1500));
        QVERIFY(bad.pageCacheMissRate > 0.9);
        QVERIFY(int(bad.findings.size()) >= 7);

        QueryResult planRes;
        planRes.columns = QStringList{QStringLiteral("operator"), QStringLiteral("dbHits"),
                                      QStringLiteral("pageCacheHits"), QStringLiteral("pageCacheMisses")};
        planRes.rows.append(QVector<QVariant>{QStringLiteral("NodeUniqueIndexSeek"), 12, 95, 2});
        const Neo4jDbaPlanAnalysis good = analyzeNeo4jQueryPlan(planRes);
        QCOMPARE(good.totalDbHits, qint64(12));
        QCOMPARE(good.pageCacheMisses, qint64(2));
        QVERIFY(good.findings.isEmpty());
    }

    void indexesConstraintsTransactionsDatabasesAndRbac() {
        Neo4jDbaIndexSpec idx;
        idx.kind = Neo4jDbaIndexKind::Fulltext;
        idx.name = QStringLiteral("ft_docs");
        idx.tokens = QStringList{QStringLiteral("Article"), QStringLiteral("Note")};
        idx.properties = QStringList{QStringLiteral("title"), QStringLiteral("body")};
        const QString ftDdl = Neo4jDbaBuildCreateIndexCypher(idx);
        QVERIFY(ftDdl.contains(QStringLiteral("CREATE FULLTEXT INDEX `ft_docs` IF NOT EXISTS")));
        QVERIFY(ftDdl.contains(QStringLiteral("EACH [item.`title`, item.`body`]")));

        Neo4jDbaIndexSpec vec;
        vec.kind = Neo4jDbaIndexKind::Vector;
        vec.name = QStringLiteral("vec_emb");
        vec.tokens = QStringList{QStringLiteral("Chunk")};
        vec.properties = QStringList{QStringLiteral("embedding")};
        vec.vectorDimensions = 768;
        vec.vectorSimilarity = QStringLiteral("cosine");
        const QString vecDdl = Neo4jDbaBuildCreateIndexCypher(vec);
        QVERIFY(vecDdl.contains(QStringLiteral("CREATE VECTOR INDEX `vec_emb` IF NOT EXISTS")));
        QVERIFY(vecDdl.contains(QStringLiteral("`vector.dimensions`: 768")));
        QVERIFY(vecDdl.contains(QStringLiteral("'cosine'")));

        Neo4jDbaIndexSpec pt;
        pt.kind = Neo4jDbaIndexKind::Point;
        pt.tokens = QStringList{QStringLiteral("Place")};
        pt.properties = QStringList{QStringLiteral("location")};
        QVERIFY(Neo4jDbaBuildCreateIndexCypher(pt).contains(QStringLiteral("CREATE POINT INDEX")));

        Neo4jDbaConstraintSpec con;
        con.kind = Neo4jDbaConstraintKind::NodeKey;
        con.name = QStringLiteral("nk_order");
        con.token = QStringLiteral("Order");
        con.properties = QStringList{QStringLiteral("tenant"), QStringLiteral("code")};
        QVERIFY(Neo4jDbaBuildCreateConstraintCypher(con).contains(QStringLiteral("IS NODE KEY")));

        con.kind = Neo4jDbaConstraintKind::RelationshipKey;
        con.name = QStringLiteral("rk_edge");
        con.token = QStringLiteral("SENT");
        con.properties = QStringList{QStringLiteral("seq")};
        const QString rk = Neo4jDbaBuildCreateConstraintCypher(con);
        QVERIFY(rk.contains(QStringLiteral("()-[item:`SENT`]-()")));
        QVERIFY(rk.contains(QStringLiteral("IS RELATIONSHIP KEY")));

        QCOMPARE(Neo4jDbaBuildDropIndexCypher(QStringLiteral("idx_a")),
                 QStringLiteral("DROP INDEX `idx_a` IF EXISTS"));
        QCOMPARE(Neo4jDbaBuildDropConstraintCypher(QStringLiteral("con_a"), false),
                 QStringLiteral("DROP CONSTRAINT `con_a`"));

        QCOMPARE(Neo4jDbaBuildTerminateTransactionCypher(QStringLiteral("neo4j-transaction-9")),
                 QStringLiteral("TERMINATE TRANSACTIONS 'neo4j-transaction-9'"));
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaBuildStopDatabaseCypher(QStringLiteral("system")), std::runtime_error);
        QVERIFY(Neo4jDbaBuildCreateDatabaseCypher(QStringLiteral("analytics")).contains(QStringLiteral("CREATE DATABASE `analytics`")));
        QVERIFY(Neo4jDbaBuildStartDatabaseCypher(QStringLiteral("analytics")).contains(QStringLiteral("START DATABASE `analytics`")));
        QVERIFY(Neo4jDbaBuildDropDatabaseCypher(QStringLiteral("analytics")).contains(QStringLiteral("DROP DATABASE `analytics`")));

        QVERIFY(Neo4jDbaBuildComponentsCypher().contains(QStringLiteral("dbms.components()")));
        QVERIFY(Neo4jDbaBuildShowSettingsCypher(QStringLiteral("pagecache")).contains(QStringLiteral("'pagecache'")));
        QVERIFY(Neo4jDbaBuildStatsRetrieveCypher(QStringLiteral("GRAPH COUNTS")).contains(QStringLiteral("db.stats.retrieve('GRAPH COUNTS')")));
        QVERIFY_EXCEPTION_THROWN(Neo4jDbaBuildStatsRetrieveCypher(QStringLiteral("DROP")), std::runtime_error);

        QCOMPARE(Neo4jDbaBuildRoleAssignmentCypher(true, QStringLiteral("reader"), QStringLiteral("alice")),
                 QStringLiteral("GRANT ROLE `reader` TO `alice`"));
        QCOMPARE(Neo4jDbaBuildPrivilegeCypher(false, QStringLiteral("READ {*}"), QStringLiteral("neo4j"), QStringLiteral("reader")),
                 QStringLiteral("REVOKE READ {*} ON GRAPH `neo4j` FROM `reader`"));

        // Parsers
        QueryResult idxRes;
        idxRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("state"), QStringLiteral("type"),
                                     QStringLiteral("entityType"), QStringLiteral("labelsOrTypes"),
                                     QStringLiteral("properties"), QStringLiteral("populationPercent"),
                                     QStringLiteral("owningConstraint")};
        idxRes.rows.append(QVector<QVariant>{QStringLiteral("i1"), QStringLiteral("ONLINE"), QStringLiteral("RANGE"),
                                              QStringLiteral("NODE"), QStringLiteral("Person"), QStringLiteral("id"), 100.0, QString{}});
        const auto parsedIdx = Neo4jDbaParseIndexes(idxRes);
        QCOMPARE(int(parsedIdx.size()), 1);
        QCOMPARE(parsedIdx.first().name, QStringLiteral("i1"));
        QCOMPARE(parsedIdx.first().populationPercent, 100.0);

        QueryResult dbRes;
        dbRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("role"), QStringLiteral("requestedStatus"),
                                    QStringLiteral("currentStatus"), QStringLiteral("error"),
                                    QStringLiteral("default"), QStringLiteral("home")};
        dbRes.rows.append(QVector<QVariant>{QStringLiteral("neo4j"), QStringLiteral("primary"), QStringLiteral("online"),
                                             QStringLiteral("online"), QString{}, true, true});
        const auto parsedDbs = Neo4jDbaParseDatabases(dbRes);
        QCOMPARE(int(parsedDbs.size()), 1);
        QVERIFY(parsedDbs.first().isDefault);
        QVERIFY(parsedDbs.first().isHome);
    }

    void nebulaNgqlBuilders() {
        QCOMPARE(NebulaDbaBuildShowSpacesNgql(), QStringLiteral("SHOW SPACES;"));
        QCOMPARE(NebulaDbaBuildShowHostsNgql(), QStringLiteral("SHOW HOSTS;"));
        QCOMPARE(NebulaDbaBuildShowSessionsNgql(), QStringLiteral("SHOW SESSIONS;"));
        QCOMPARE(NebulaDbaBuildShowJobsNgql(), QStringLiteral("SHOW JOBS;"));
        QCOMPARE(NebulaDbaBuildBalanceDataNgql(), QStringLiteral("BALANCE DATA;"));
        QCOMPARE(NebulaDbaBuildKillQueryNgql(42, 7), QStringLiteral("KILL QUERY (session=42, plan=7);"));
        QCOMPARE(NebulaDbaBuildSubmitJobNgql(QStringLiteral("compact")), QStringLiteral("SUBMIT JOB COMPACT;"));
        QCOMPARE(NebulaDbaBuildSubmitJobNgql(QStringLiteral("stats")), QStringLiteral("SUBMIT JOB STATS;"));
        QVERIFY_EXCEPTION_THROWN(NebulaDbaBuildKillQueryNgql(0, 7), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(NebulaDbaBuildSubmitJobNgql(QStringLiteral("bogus")), std::runtime_error);
    }

    void offscreenDialogSmokeAndHooks() {
        ConnectionProfile neoProfile;
        neoProfile.driver = DatabaseKind::Neo4j;
        neoProfile.host = QStringLiteral("127.0.0.1");
        neoProfile.port = 7687;
        neoProfile.database = QStringLiteral("neo4j");
        neoProfile.user = QStringLiteral("neo4j");

        QPointer<ui::Neo4jToolsDialog> dlg = new ui::Neo4jToolsDialog(neoProfile, nullptr, 1, QStringLiteral("Movie"));
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->currentPageIndex(), 1);
        dlg->switchToPage(0);
        QCOMPARE(dlg->currentPageIndex(), 0);

        dlg->setCrudFormValues(QStringLiteral("Movie"), QStringLiteral("title"),
                               QStringLiteral("\"Matrix\""), QStringLiteral("{\"year\":1999}"), 1);
        dlg->previewSchemaOverviewCypher();
        dlg->previewNodeCrudCypher();
        dlg->previewRelCrudCypher();
        dlg->previewLoadCsvCypher();

        dlg->switchToPage(1);
        dlg->setSchemaFormValues(QStringLiteral("idx_movie_title"), QStringLiteral("Movie"),
                                 QStringLiteral("title"), 0, false);
        dlg->previewCreateIndexCypher();
        dlg->previewCreateConstraintCypher();

        dlg->switchToPage(2);
        dlg->setPlanCypher(QStringLiteral("MATCH (m:Movie) RETURN m LIMIT 10"));
        dlg->previewExplainCypher(true);
        dlg->previewShowTransactionsCypher();

        dlg->switchToPage(3);
        dlg->previewDatabaseLifecycleCypher(QStringLiteral("create"));
        dlg->previewDiagnosticsCypher();
        dlg->previewRbacCypher();

        const QString log = dlg->consoleText();
        QVERIFY(log.contains(QStringLiteral("CALL db.labels()")));
        QVERIFY(log.contains(QStringLiteral("MERGE (n:`Movie`")));
        QVERIFY(log.contains(QStringLiteral("LOAD CSV WITH HEADERS")));
        QVERIFY(log.contains(QStringLiteral("CREATE RANGE INDEX `idx_movie_title`")));
        QVERIFY(log.contains(QStringLiteral("PROFILE MATCH (m:Movie)")));
        QVERIFY(log.contains(QStringLiteral("SHOW TRANSACTIONS")));
        QVERIFY(log.contains(QStringLiteral("GRANT ROLE")));

        const QStringList themes = QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                               QStringLiteral("light-yellow"), QStringLiteral("light-green")};
        for (int i = 0; i < int(themes.size()); ++i) {
            quesail::setCurrentThemeId(themes.at(i));
            dlg->refreshThemeStyles();
        }
        dlg->close();
        QCoreApplication::processEvents();

        // NebulaGraph variant
        ConnectionProfile nebulaProfile = neoProfile;
        nebulaProfile.driver = DatabaseKind::NebulaGraph;
        nebulaProfile.port = 9669;
        QPointer<ui::Neo4jToolsDialog> nebDlg = new ui::Neo4jToolsDialog(nebulaProfile, nullptr, 3);
        auto *badge = nebDlg->findChild<QLabel *>(QStringLiteral("neo4jDbaEngineBadge"));
        QVERIFY(badge != nullptr);
        QVERIFY(badge->text().contains(QStringLiteral("NebulaGraph")));
        nebDlg->previewNebulaOpsNgql();
        QVERIFY(nebDlg->consoleText().contains(QStringLiteral("SHOW SPACES;")));
        QVERIFY(nebDlg->consoleText().contains(QStringLiteral("BALANCE DATA;")));
        nebDlg->close();
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(Neo4jDbaTest)
#include "neo4j_dba_test.moc"
