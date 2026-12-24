// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/search_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "search_tools_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

class SearchDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineResolutionAndDefaults() {
        QCOMPARE(SearchDbaResolveEngine(DatabaseKind::Elasticsearch), SearchDbaEngine::Elasticsearch);
        QCOMPARE(SearchDbaResolveEngine(DatabaseKind::OpenSearch), SearchDbaEngine::OpenSearch);
        QCOMPARE(SearchDbaResolveEngine(DatabaseKind::Easysearch), SearchDbaEngine::Easysearch);
        QCOMPARE(SearchDbaResolveEngine(DatabaseKind::Solr), SearchDbaEngine::Solr);
        QCOMPARE(SearchDbaResolveEngine(DatabaseKind::Meilisearch), SearchDbaEngine::Meilisearch);

        QVERIFY(SearchDbaSupportsLiveRest(DatabaseKind::Elasticsearch));
        QVERIFY(SearchDbaSupportsLiveRest(DatabaseKind::OpenSearch));
        QVERIFY(SearchDbaSupportsLiveRest(DatabaseKind::Easysearch));
        QVERIFY(!SearchDbaSupportsLiveRest(DatabaseKind::Solr));
        QVERIFY(!SearchDbaSupportsLiveRest(DatabaseKind::Meilisearch));

        QCOMPARE(SearchDbaDefaultPort(SearchDbaEngine::Elasticsearch), 9200);
        QCOMPARE(SearchDbaDefaultPort(SearchDbaEngine::Solr), 8983);
        QCOMPARE(SearchDbaDefaultPort(SearchDbaEngine::Meilisearch), 7700);
        QVERIFY(SearchDbaIsOpenSearchLike(SearchDbaEngine::OpenSearch));
        QVERIFY(!SearchDbaIsOpenSearchLike(SearchDbaEngine::Elasticsearch));
    }

    void requestBuildersAndRedactedCurl() {
        // Cluster health across engines
        const auto esHealth = SearchDbaBuildClusterHealthRequest(SearchDbaEngine::Elasticsearch);
        QCOMPARE(esHealth.method, QStringLiteral("GET"));
        QVERIFY(esHealth.path.startsWith(QStringLiteral("/_cluster/health")));
        QVERIFY(esHealth.supportedLive);

        const auto solrHealth = SearchDbaBuildClusterHealthRequest(SearchDbaEngine::Solr);
        QVERIFY(solrHealth.path.contains(QStringLiteral("/admin/collections?action=CLUSTERSTATUS")));
        QVERIFY(!solrHealth.supportedLive);

        const auto meiliHealth = SearchDbaBuildClusterHealthRequest(SearchDbaEngine::Meilisearch);
        QCOMPARE(meiliHealth.path, QStringLiteral("/health"));
        QVERIFY(!meiliHealth.supportedLive);

        // Shards, explain & reroute
        const auto shards = SearchDbaBuildShardsRequest(
            SearchDbaEngine::Elasticsearch, QStringLiteral("logs-*"), true);
        QVERIFY(shards.path.contains(QStringLiteral("/_cat/shards/")));
        QVERIFY(shards.path.contains(QStringLiteral("format=json")));

        const auto solrShards = SearchDbaBuildShardsRequest(
            SearchDbaEngine::Solr, QStringLiteral("products"), false);
        QVERIFY(solrShards.path.contains(QStringLiteral("collection=products")));

        const auto explain = SearchDbaBuildAllocationExplainRequest(
            SearchDbaEngine::Elasticsearch, QStringLiteral("logs-2026"), 2, true);
        QCOMPARE(explain.method, QStringLiteral("POST"));
        QCOMPARE(explain.path, QStringLiteral("/_cluster/allocation/explain?include_disk_info=true"));
        QVERIFY(explain.body.contains(QStringLiteral("\"index\": \"logs-2026\"")));
        QVERIFY(explain.body.contains(QStringLiteral("\"shard\": 2")));
        QVERIFY(explain.body.contains(QStringLiteral("\"primary\": true")));

        const auto reroute = SearchDbaBuildReroutePreviewRequest(
            SearchDbaEngine::Elasticsearch, QStringLiteral("allocate_replica"),
            QStringLiteral("logs-2026"), 1, QStringLiteral("node-2"), false);
        QCOMPARE(reroute.method, QStringLiteral("POST"));
        QVERIFY(reroute.body.contains(QStringLiteral("allocate_replica")));
        QVERIFY(reroute.body.contains(QStringLiteral("node-2")));

        // Nodes, JVM/breaker & disk watermark settings
        const auto nodesReq = SearchDbaBuildNodesRequest(SearchDbaEngine::Elasticsearch);
        QVERIFY(nodesReq.path.contains(QStringLiteral("/_cat/nodes?format=json")));

        const auto jvmReq = SearchDbaBuildNodesStatsRequest(SearchDbaEngine::OpenSearch);
        QCOMPARE(jvmReq.path, QStringLiteral("/_nodes/stats/jvm,breaker"));

        SearchDbaWatermarkConfig wmCfg;
        wmCfg.lowThreshold = QStringLiteral("80%");
        wmCfg.highThreshold = QStringLiteral("88%");
        wmCfg.floodStageThreshold = QStringLiteral("94%");
        const auto wmReq = SearchDbaBuildWatermarkSettingsRequest(SearchDbaEngine::Elasticsearch, wmCfg);
        QCOMPARE(wmReq.method, QStringLiteral("PUT"));
        QCOMPARE(wmReq.path, QStringLiteral("/_cluster/settings"));
        QVERIFY(wmReq.body.contains(QStringLiteral("\"persistent\"")));
        QVERIFY(wmReq.body.contains(QStringLiteral("80%")));

        // Lifecycle ILM vs OpenSearch ISM
        const auto ilmList = SearchDbaBuildListLifecyclePoliciesRequest(SearchDbaEngine::Elasticsearch);
        QCOMPARE(ilmList.path, QStringLiteral("/_ilm/policy"));
        const auto ismList = SearchDbaBuildListLifecyclePoliciesRequest(SearchDbaEngine::OpenSearch);
        QCOMPARE(ismList.path, QStringLiteral("/_plugins/_ism/policies"));

        const auto ilmPut = SearchDbaBuildPutLifecyclePolicyRequest(
            SearchDbaEngine::Elasticsearch, QStringLiteral("logs-ilm"), 7, 50, 30);
        QCOMPARE(ilmPut.path, QStringLiteral("/_ilm/policy/logs-ilm"));
        QVERIFY(ilmPut.body.contains(QStringLiteral("\"phases\"")));

        const auto ismPut = SearchDbaBuildPutLifecyclePolicyRequest(
            SearchDbaEngine::OpenSearch, QStringLiteral("logs-ism"), 7, 50, 30);
        QCOMPARE(ismPut.path, QStringLiteral("/_plugins/_ism/policies/logs-ism"));
        QVERIFY(ismPut.body.contains(QStringLiteral("\"states\"")));

        // ForceMerge, refresh & slowlog
        const auto fm = SearchDbaBuildForceMergeRequest(
            SearchDbaEngine::Elasticsearch, QStringLiteral("logs-2025"), 1, true);
        QCOMPARE(fm.method, QStringLiteral("POST"));
        QVERIFY(fm.path.contains(QStringLiteral("/_forcemerge?max_num_segments=1&only_expunge_deletes=true")));

        const auto rf = SearchDbaBuildRefreshRequest(
            SearchDbaEngine::Easysearch, QStringLiteral("orders"));
        QCOMPARE(rf.path, QStringLiteral("/orders/_refresh"));

        SearchDbaSlowlogConfig slowCfg;
        slowCfg.index = QStringLiteral("orders-*");
        slowCfg.searchQueryWarn = QStringLiteral("2s");
        const auto slowReq = SearchDbaBuildSlowlogSettingsRequest(SearchDbaEngine::Elasticsearch, slowCfg);
        QCOMPARE(slowReq.method, QStringLiteral("PUT"));
        QVERIFY(slowReq.body.contains(QStringLiteral("index.search.slowlog.threshold.query.warn")));

        // Snapshots
        SearchDbaSnapshotConfig snapCfg;
        snapCfg.repoName = QStringLiteral("backup_fs");
        snapCfg.repoType = QStringLiteral("fs");
        snapCfg.location = QStringLiteral("/mnt/es-backups");
        snapCfg.snapshotName = QStringLiteral("snap_001");
        snapCfg.indices = QStringLiteral("orders-*");
        snapCfg.renamePattern = QStringLiteral("orders-(.+)");
        snapCfg.renameReplacement = QStringLiteral("restored-$1");
        snapCfg.maxRestoreBytesPerSec = QStringLiteral("40mb");

        const auto regReq = SearchDbaBuildRegisterSnapshotRepoRequest(SearchDbaEngine::Elasticsearch, snapCfg);
        QCOMPARE(regReq.path, QStringLiteral("/_snapshot/backup_fs"));
        QVERIFY(regReq.body.contains(QStringLiteral("/mnt/es-backups")));

        const auto createSnap = SearchDbaBuildCreateSnapshotRequest(SearchDbaEngine::Elasticsearch, snapCfg);
        QVERIFY(createSnap.path.contains(QStringLiteral("/_snapshot/backup_fs/snap_001")));

        const auto restoreSnap = SearchDbaBuildRestoreSnapshotRequest(SearchDbaEngine::Elasticsearch, snapCfg);
        QVERIFY(restoreSnap.path.contains(QStringLiteral("/_snapshot/backup_fs/snap_001/_restore")));
        QVERIFY(restoreSnap.body.contains(QStringLiteral("rename_pattern")));
        QVERIFY(restoreSnap.body.contains(QStringLiteral("40mb")));

        // Credential redaction in curl preview
        ConnectionProfile esProfile;
        esProfile.driver = DatabaseKind::Elasticsearch;
        esProfile.host = QStringLiteral("es.internal");
        esProfile.port = 9200;
        esProfile.tls = true;
        esProfile.user = QStringLiteral("elastic");
        esProfile.password = QStringLiteral("UltraSecretPass123!");
        const QString esCurl = SearchDbaBuildCurlPreview(esProfile, regReq);
        QVERIFY(!esCurl.contains(QStringLiteral("UltraSecretPass123!")));
        QVERIFY(esCurl.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(esCurl.contains(QStringLiteral("https://es.internal:9200/_snapshot/backup_fs")));

        ConnectionProfile meiliProfile;
        meiliProfile.driver = DatabaseKind::Meilisearch;
        meiliProfile.host = QStringLiteral("127.0.0.1");
        meiliProfile.port = 7700;
        meiliProfile.tls = false;
        meiliProfile.password = QStringLiteral("meiliMasterKeyXYZ");
        const QString meiliCurl = SearchDbaBuildCurlPreview(meiliProfile, meiliHealth);
        QVERIFY(!meiliCurl.contains(QStringLiteral("meiliMasterKeyXYZ")));
        QVERIFY(meiliCurl.contains(QStringLiteral("Bearer <API_KEY>")));

        const QString redacted = SearchDbaRedactSecrets(
            QStringLiteral("curl -u admin:superpw https://x && Authorization: Bearer abc.def api_key=tok99"));
        QVERIFY(!redacted.contains(QStringLiteral("superpw")));
        QVERIFY(!redacted.contains(QStringLiteral("abc.def")));
        QVERIFY(!redacted.contains(QStringLiteral("tok99")));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateIndexName(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateIndexName(QStringLiteral("../etc/passwd")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateIndexName(QStringLiteral("bad/name")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateIndexName(QStringLiteral("bad*name"), false), std::runtime_error);
        QCOMPARE(SearchDbaValidateIndexName(QStringLiteral("logs-*"), true), QStringLiteral("logs-*"));

        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateRepoPath(QStringLiteral("relative/path")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateRepoPath(QStringLiteral("/mnt/../escape")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateThreshold(QStringLiteral("120%"), QStringLiteral("low")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaValidateDuration(QStringLiteral("10x"), QStringLiteral("warn")), std::runtime_error);

        // Primary force allocation requires explicit allowPrimary=true
        QVERIFY_EXCEPTION_THROWN(
            SearchDbaBuildReroutePreviewRequest(
                SearchDbaEngine::Elasticsearch, QStringLiteral("allocate_empty_primary"),
                QStringLiteral("logs"), 0, QStringLiteral("node-1"), false),
            std::runtime_error);

        // Watermarks must satisfy low < high < flood
        SearchDbaWatermarkConfig badWm;
        badWm.lowThreshold = QStringLiteral("90%");
        badWm.highThreshold = QStringLiteral("85%");
        badWm.floodStageThreshold = QStringLiteral("95%");
        QVERIFY_EXCEPTION_THROWN(
            SearchDbaBuildWatermarkSettingsRequest(SearchDbaEngine::Elasticsearch, badWm),
            std::runtime_error);

        // Unsupported operations on Solr / Meilisearch
        QVERIFY_EXCEPTION_THROWN(SearchDbaBuildNodesRequest(SearchDbaEngine::Solr), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaBuildShardsRequest(SearchDbaEngine::Meilisearch), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(SearchDbaBuildListLifecyclePoliciesRequest(SearchDbaEngine::Solr), std::runtime_error);
    }

    void jsonParsersHandleRepresentativePayloads() {
        const QByteArray healthJson = R"json({
            "cluster_name": "prod-es",
            "status": "yellow",
            "timed_out": false,
            "number_of_nodes": 5,
            "number_of_data_nodes": 3,
            "active_primary_shards": 24,
            "active_shards": 46,
            "relocating_shards": 0,
            "initializing_shards": 1,
            "unassigned_shards": 2,
            "delayed_unassigned_shards": 1,
            "number_of_pending_tasks": 3,
            "active_shards_percent_as_number": 95.8
        })json";
        const auto h = SearchDbaParseClusterHealth(healthJson);
        QCOMPARE(h.clusterName, QStringLiteral("prod-es"));
        QCOMPARE(h.status, QStringLiteral("yellow"));
        QCOMPARE(h.numberOfNodes, 5);
        QCOMPARE(h.unassignedShards, 2);
        QVERIFY(qAbs(h.activeShardsPercent - 95.8) < 0.01);

        const QByteArray solrHealthJson = R"json({
            "cluster": {
                "live_nodes": ["n1:8983_solr", "n2:8983_solr"],
                "collections": {
                    "items": {
                        "shards": {
                            "shard1": {"state": "active"},
                            "shard2": {"state": "down"}
                        }
                    }
                }
            }
        })json";
        const auto sh = SearchDbaParseClusterHealth(solrHealthJson, SearchDbaEngine::Solr);
        QCOMPARE(sh.numberOfNodes, 2);
        QCOMPARE(sh.activeShards, 1);
        QCOMPARE(sh.unassignedShards, 1);
        QCOMPARE(sh.status, QStringLiteral("yellow"));

        const QByteArray meiliHealthJson = R"json({"status":"available"})json";
        const auto mh = SearchDbaParseClusterHealth(meiliHealthJson, SearchDbaEngine::Meilisearch);
        QCOMPARE(mh.status, QStringLiteral("available"));

        const QByteArray shardsJson = R"json([
            {"index":"logs-1","shard":"0","prirep":"p","state":"STARTED","docs":"100","store":"1mb","ip":"10.0.0.1","node":"n1"},
            {"index":"logs-1","shard":"0","prirep":"r","state":"UNASSIGNED","unassigned.reason":"CLUSTER_RECOVERED"}
        ])json";
        QCOMPARE(SearchDbaParseShards(shardsJson, false).size(), 2);
        const auto unassigned = SearchDbaParseShards(shardsJson, true);
        QCOMPARE(unassigned.size(), 1);
        QCOMPARE(unassigned.at(0).unassignedReason, QStringLiteral("CLUSTER_RECOVERED"));

        const QByteArray explainJson = R"json({
            "index": "logs-1",
            "shard": 0,
            "primary": false,
            "current_state": "unassigned",
            "unassigned_info": {"reason": "INDEX_CREATED", "details": "waiting"},
            "can_allocate": "no",
            "allocate_explanation": "cannot allocate",
            "node_allocation_decisions": [
                {"node_name": "n1", "node_decision": "no",
                 "deciders": [{"decider": "same_shard", "decision": "NO", "explanation": "already exists"}]}
            ]
        })json";
        const auto ex = SearchDbaParseAllocationExplain(explainJson);
        QCOMPARE(ex.index, QStringLiteral("logs-1"));
        QCOMPARE(ex.canAllocate, QStringLiteral("no"));
        QCOMPARE(ex.nodeDecisions.size(), 1);

        const QByteArray nodesJson = R"json([
            {"name":"es-node-1","ip":"10.0.0.1","node.role":"him","master":"*","heap.percent":"62","ram.percent":"74","cpu":"18","load_1m":"1.25","disk.used_percent":"81.4","disk.avail":"120gb","disk.total":"650gb","uptime":"12d","version":"8.12.0"}
        ])json";
        const auto nodes = SearchDbaParseNodes(nodesJson);
        QCOMPARE(nodes.size(), 1);
        QCOMPARE(nodes.at(0).name, QStringLiteral("es-node-1"));
        QVERIFY(qAbs(nodes.at(0).diskUsedPercent - 81.4) < 0.01);

        const QByteArray statsJson = R"json({
            "nodes": {
                "abc": {
                    "name": "es-node-1",
                    "host": "10.0.0.1",
                    "jvm": {
                        "mem": {"heap_used_percent": 65, "heap_used_in_bytes": 1000, "heap_max_in_bytes": 2000,
                                "pools": {"old": {"used_in_bytes": 600}}},
                        "gc": {"collectors": {"young": {"collection_count": 40}, "old": {"collection_count": 3}}}
                    },
                    "breakers": {
                        "parent": {"limit_size_in_bytes": 1900, "estimated_size_in_bytes": 1100, "overhead": 1.0, "tripped": 2}
                    }
                }
            }
        })json";
        const auto jvmRows = SearchDbaParseNodeJvmBreakers(statsJson);
        QCOMPARE(jvmRows.size(), 1);
        QCOMPARE(jvmRows.at(0).breakerName, QStringLiteral("parent"));
        QCOMPARE(jvmRows.at(0).breakerTrippedCount, qint64(2));
        QCOMPARE(jvmRows.at(0).oldGcCount, qint64(3));

        const QByteArray ilmJson = R"json({"logs-ilm":{"version":2,"modified_date":"2026-01-01","policy":{"phases":{"hot":{},"delete":{}}}}})json";
        const auto ilmPolicies = SearchDbaParseLifecyclePolicies(ilmJson, SearchDbaEngine::Elasticsearch);
        QCOMPARE(ilmPolicies.size(), 1);
        QCOMPARE(ilmPolicies.at(0).engineKind, QStringLiteral("ILM"));

        const QByteArray ismJson = R"json({"policies":[{"_id":"logs-ism","_seq_no":1,"policy":{"last_updated_time":1700000000,"states":[{"name":"hot"},{"name":"delete"}]}}]})json";
        const auto ismPolicies = SearchDbaParseLifecyclePolicies(ismJson, SearchDbaEngine::OpenSearch);
        QCOMPARE(ismPolicies.size(), 1);
        QCOMPARE(ismPolicies.at(0).engineKind, QStringLiteral("ISM"));
        QCOMPARE(ismPolicies.at(0).phaseSummary, QStringLiteral("hot -> delete"));

        const QByteArray reposJson = R"json({"my_repo":{"type":"fs","settings":{"location":"/mnt/snap","compress":true}}})json";
        const auto repos = SearchDbaParseSnapshotRepos(reposJson);
        QCOMPARE(repos.size(), 1);
        QCOMPARE(repos.at(0).location, QStringLiteral("/mnt/snap"));

        const QByteArray snapsJson = R"json({"snapshots":[{"snapshot":"snap1","state":"SUCCESS","start_time":"2026-01-01T00:00:00Z","duration_in_millis":4200,"indices":["a","b"],"shards":{"total":4,"successful":4,"failed":0},"version":"8.12.0"}]})json";
        const auto snaps = SearchDbaParseSnapshots(snapsJson, QStringLiteral("my_repo"));
        QCOMPARE(snaps.size(), 1);
        QCOMPARE(snaps.at(0).indicesCount, 2);
        QCOMPARE(snaps.at(0).durationInMillis, qint64(4200));
    }

    void dialogPagesPreviewsAndThemesWorkAcrossEngines() {
        // Test ES, OpenSearch, and Solr dialogs
        const QVector<DatabaseKind> kinds = {
            DatabaseKind::Elasticsearch,
            DatabaseKind::OpenSearch,
            DatabaseKind::Solr
        };
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        for (int k = 0; k < int(kinds.size()); ++k) {
            ConnectionProfile profile;
            profile.driver = kinds.at(k);
            profile.name = QStringLiteral("Search Test");
            profile.host = QStringLiteral("127.0.0.1");
            profile.port = (kinds.at(k) == DatabaseKind::Solr) ? 8983 : 9200;
            profile.user = QStringLiteral("ops");
            profile.password = QStringLiteral("DoNotLeakMe!");

            QPointer<ui::SearchToolsDialog> dlg(new ui::SearchToolsDialog(profile));
            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("searchDbaSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("searchDbaPages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("searchDbaConsole"));
            QVERIFY(sidebar != nullptr);
            QVERIFY(pages != nullptr);
            QVERIFY(console != nullptr);
            QCOMPARE(pages->count(), 4);

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCOMPARE(pages->currentIndex(), i);
                QCOMPARE(dlg->currentPageIndex(), i);
            }

            // Cluster health preview button works for all engines and never leaks password
            dlg->switchToPage(0);
            auto *healthBtn = dlg->findChild<QPushButton *>(QStringLiteral("searchDbaPreviewHealthBtn"));
            QVERIFY(healthBtn != nullptr);
            healthBtn->click();
            const QString out = console->toPlainText();
            QVERIFY(!out.contains(QStringLiteral("DoNotLeakMe!")));
            if (kinds.at(k) == DatabaseKind::Solr) {
                QVERIFY(out.contains(QStringLiteral("CLUSTERSTATUS")));
            } else {
                QVERIFY(out.contains(QStringLiteral("/_cluster/health")));
            }

            if (kinds.at(k) != DatabaseKind::Solr) {
                dlg->switchToPage(2);
                dlg->setLifecycleFormValues(QStringLiteral("demo-policy"), 7, 50, 30);
                auto *policyBtn = dlg->findChild<QPushButton *>(QStringLiteral("searchDbaPreviewPolicyPutBtn"));
                QVERIFY(policyBtn != nullptr);
                policyBtn->click();
                if (kinds.at(k) == DatabaseKind::OpenSearch) {
                    QVERIFY(console->toPlainText().contains(QStringLiteral("/_plugins/_ism/policies/demo-policy")));
                } else {
                    QVERIFY(console->toPlainText().contains(QStringLiteral("/_ilm/policy/demo-policy")));
                }

                dlg->switchToPage(3);
                dlg->setSnapshotFormValues(QStringLiteral("repo1"), QStringLiteral("fs"),
                                           QStringLiteral("/mnt/snap"), QStringLiteral("snap1"));
                auto *regBtn = dlg->findChild<QPushButton *>(QStringLiteral("searchDbaPreviewRepoRegBtn"));
                QVERIFY(regBtn != nullptr);
                regBtn->click();
                QVERIFY(console->toPlainText().contains(QStringLiteral("/_snapshot/repo1")));
                QVERIFY(!console->toPlainText().contains(QStringLiteral("DoNotLeakMe!")));
            }

            for (int t = 0; t < int(themes.size()); ++t) {
                setCurrentThemeId(themes.at(t));
                ui::notifyThemeRefreshes();
                dlg->refreshThemeStyles();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dlg.isNull());
        }

        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();
    }
};

QTEST_MAIN(SearchDbaTest)
#include "search_dba_test.moc"
