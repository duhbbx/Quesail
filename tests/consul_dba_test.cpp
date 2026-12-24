// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "consul_tools_dialog.hpp"
#include "quesail/consul_commands.hpp"
#include "quesail/consul_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile makeConsulProfile() {
    ConnectionProfile profile;
    profile.name = QStringLiteral("prod-consul");
    profile.driver = DatabaseKind::Consul;
    profile.host = QStringLiteral("consul.internal");
    profile.port = 8500;
    profile.tls = true;
    profile.database = QStringLiteral("app/");
    profile.password = QStringLiteral("s3cr3t-token-must-never-leak");
    profile.readOnly = false;
    return profile;
}

} // namespace

class ConsulDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void kvCommandBuildersMatchConsulKvRequest() {
        const ConnectionProfile profile = makeConsulProfile();

        const QJsonObject keysCmd = buildConsulKvKeysCommand(QStringLiteral("app/"), QStringLiteral("dc1"));
        const ConsulKvRequest keysReq = consulKvRequest(profile, keysCmd);
        QCOMPARE(keysReq.method, QByteArray("GET"));
        QCOMPARE(keysReq.operation, QStringLiteral("keys"));
        QVERIFY(keysReq.path.contains("/v1/kv/app/"));
        QVERIFY(keysReq.path.contains("keys=true"));
        QVERIFY(keysReq.path.contains("separator=%2F"));
        QVERIFY(keysReq.path.contains("dc=dc1"));

        const QJsonObject scanCmd = buildConsulKvScanKeysCommand(QStringLiteral("app/"));
        QCOMPARE(consulKvRequest(profile, scanCmd).operation, QStringLiteral("scanKeys"));

        const QJsonObject listCmd = buildConsulKvListCommand(QStringLiteral("app/"), QStringLiteral("dc1"), QStringLiteral("team-a"));
        const ConsulKvRequest listReq = consulKvRequest(profile, listCmd);
        QCOMPARE(listReq.operation, QStringLiteral("list"));
        QVERIFY(listReq.path.contains("recurse=true"));
        QVERIFY(listReq.path.contains("ns=team-a"));

        const QJsonObject getCmd = buildConsulKvGetCommand(QStringLiteral("app/env"));
        QCOMPARE(consulKvRequest(profile, getCmd).operation, QStringLiteral("get"));

        const QJsonObject createCmd = buildConsulKvPutCommand(QStringLiteral("app/new"), QStringLiteral("hello"), true, 0, 7);
        const ConsulKvRequest createReq = consulKvRequest(profile, createCmd);
        QCOMPARE(createReq.method, QByteArray("PUT"));
        QCOMPARE(createReq.operation, QStringLiteral("create"));
        QVERIFY(createReq.path.contains("cas=0"));
        QVERIFY(createReq.path.contains("flags=7"));

        const QJsonObject updateCmd = buildConsulKvPutCommand(QStringLiteral("app/new"), QStringLiteral("world"), false, 42, 7);
        const ConsulKvRequest updateReq = consulKvRequest(profile, updateCmd);
        QCOMPARE(updateReq.operation, QStringLiteral("update"));
        QVERIFY(updateReq.path.contains("cas=42"));

        const QJsonObject delCmd = buildConsulKvDeleteCommand(QStringLiteral("app/new"), 42, QStringLiteral("app/new"));
        const ConsulKvRequest delReq = consulKvRequest(profile, delCmd);
        QCOMPARE(delReq.method, QByteArray("DELETE"));
        QCOMPARE(delReq.operation, QStringLiteral("delete"));

        QVERIFY_EXCEPTION_THROWN(buildConsulKvGetCommand(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildConsulKvGetCommand(QStringLiteral("app/../secret")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildConsulKvPutCommand(QStringLiteral("app/k"), QStringLiteral("v"), false, 0, 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildConsulKvDeleteCommand(QStringLiteral("app/k"), 10, QStringLiteral("wrong")), std::runtime_error);

        const QString putCurl = buildConsulKvPutCurl(profile, QStringLiteral("app/k"), QStringLiteral("val"), 3, true, 99, QStringLiteral("dc1"));
        QVERIFY(putCurl.contains(QStringLiteral("CONSUL_HTTP_TOKEN")));
        QVERIFY(putCurl.contains(QStringLiteral("flags=3")));
        QVERIFY(putCurl.contains(QStringLiteral("cas=99")));
        QVERIFY(!putCurl.contains(profile.password));

        const QString delCurl = buildConsulKvDeleteCurl(profile, QStringLiteral("app/"), true, QStringLiteral("dc1"));
        QVERIFY(delCurl.contains(QStringLiteral("recurse=true")));
        QVERIFY(!delCurl.contains(profile.password));
    }

    void snapshotExportImportAndDiff() {
        QueryResult qr;
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("app/a"), QByteArray("line1\nline2\nline3"), quint64(10), quint64(5), quint64(1), QString{}, quint64(0)
        });
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("app/b"), QByteArray("old-only"), quint64(11), quint64(6), quint64(0), QString{}, quint64(0)
        });
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("app/same"), QByteArray("unchanged"), quint64(12), quint64(7), quint64(0), QString{}, quint64(0)
        });

        const ConsulKvSnapshot baseline = parseConsulKvSnapshotFromQueryResult(qr, QStringLiteral("app/"), QStringLiteral("dc1"));
        QCOMPARE(int(baseline.entries.size()), 3);

        const QString json = exportConsulKvSnapshotJson(baseline);
        const ConsulKvSnapshot parsedBack = parseConsulKvSnapshotJson(json);
        QCOMPARE(parsedBack.prefix, QStringLiteral("app/"));
        QCOMPARE(parsedBack.datacenter, QStringLiteral("dc1"));
        QCOMPARE(int(parsedBack.entries.size()), 3);
        QCOMPARE(parsedBack.entries.at(0).key, QStringLiteral("app/a"));
        QCOMPARE(parsedBack.entries.at(0).modifyIndex, quint64(10));

        const QString yaml = exportConsulKvSnapshotYaml(baseline);
        QVERIFY(yaml.contains(QStringLiteral("prefix: \"app/\"")));
        QVERIFY(yaml.contains(QStringLiteral("key: \"app/a\"")));
        QVERIFY(yaml.contains(QStringLiteral("flags: 1")));

        // Raw Consul /v1/kv/?recurse=true JSON array import (with uint64 values)
        const QString rawConsulJson = QStringLiteral(
            "["
            "{\"Key\":\"app/a\",\"Value\":\"bGluZTEKbGluZTItbmV3CmxpbmUz\",\"Flags\":2,\"CreateIndex\":5,\"ModifyIndex\":999999999999999999,\"LockIndex\":0},"
            "{\"Key\":\"app/c\",\"Value\":\"YWRkZWQ=\",\"Flags\":0,\"CreateIndex\":20,\"ModifyIndex\":20,\"LockIndex\":0},"
            "{\"Key\":\"app/same\",\"Value\":\"dW5jaGFuZ2Vk\",\"Flags\":0,\"CreateIndex\":7,\"ModifyIndex\":12,\"LockIndex\":0}"
            "]");
        const ConsulKvSnapshot target = parseConsulKvSnapshotJson(rawConsulJson);
        QCOMPARE(int(target.entries.size()), 3);
        QCOMPARE(target.entries.at(0).modifyIndex, quint64(999999999999999999ULL));

        const ConsulKvDiffReport diff = diffConsulKvSnapshots(baseline, target);
        QCOMPARE(diff.added, 1);
        QCOMPARE(diff.removed, 1);
        QCOMPARE(diff.modified, 1);
        QCOMPARE(diff.unchanged, 1);
        QCOMPARE(int(diff.entries.size()), 3);

        // Verify line-level diff for modified key app/a
        const ConsulKvDiffEntry &mod = diff.entries.at(0);
        QCOMPARE(mod.key, QStringLiteral("app/a"));
        QCOMPARE(mod.kind, ConsulKvDiffKind::Modified);
        QVERIFY(mod.flagsChanged);
        bool hasMinus = false;
        bool hasPlus = false;
        for (int i = 0; i < int(mod.lineDiff.size()); ++i) {
            if (mod.lineDiff.at(i).marker == QLatin1Char('-') && mod.lineDiff.at(i).text == QStringLiteral("line2"))
                hasMinus = true;
            if (mod.lineDiff.at(i).marker == QLatin1Char('+') && mod.lineDiff.at(i).text == QStringLiteral("line2-new"))
                hasPlus = true;
        }
        QVERIFY(hasMinus);
        QVERIFY(hasPlus);

        const ConsulKvDiffReport withUnchanged = diffConsulKvSnapshots(baseline, target, true);
        QCOMPARE(int(withUnchanged.entries.size()), 4);
        QVERIFY(!formatConsulKvDiffSummary(diff).isEmpty());
    }

    void txnPayloadAndCurl() {
        const ConnectionProfile profile = makeConsulProfile();
        const QVector<ConsulTxnKvOp> ops = {
            ConsulTxnKvOp{QStringLiteral("set"), QStringLiteral("app/k1"), QStringLiteral("hello"), 5, 0},
            ConsulTxnKvOp{QStringLiteral("cas"), QStringLiteral("app/k2"), QStringLiteral("v2"), 0, 42},
            ConsulTxnKvOp{QStringLiteral("check-index"), QStringLiteral("app/guard"), {}, 0, 100},
            ConsulTxnKvOp{QStringLiteral("delete"), QStringLiteral("app/old"), {}, 0, 0},
            ConsulTxnKvOp{QStringLiteral("delete-tree"), QStringLiteral("app/tmp/"), {}, 0, 0}
        };

        const QString payload = buildConsulTxnPayload(ops);
        const QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8());
        QVERIFY(doc.isArray());
        QCOMPARE(int(doc.array().size()), 5);

        const QJsonObject firstKv = doc.array().at(0).toObject().value(QStringLiteral("KV")).toObject();
        QCOMPARE(firstKv.value(QStringLiteral("Verb")).toString(), QStringLiteral("set"));
        QCOMPARE(firstKv.value(QStringLiteral("Value")).toString(), QString::fromLatin1(QByteArray("hello").toBase64()));

        const QJsonObject secondKv = doc.array().at(1).toObject().value(QStringLiteral("KV")).toObject();
        QCOMPARE(secondKv.value(QStringLiteral("Index")).toInt(), 42);

        const QString curl = buildConsulTxnCurl(profile, ops, QStringLiteral("dc1"));
        QVERIFY(curl.contains(QStringLiteral("/v1/txn?dc=dc1")));
        QVERIFY(curl.contains(QStringLiteral("CONSUL_HTTP_TOKEN")));
        QVERIFY(!curl.contains(profile.password));

        QVERIFY_EXCEPTION_THROWN(buildConsulTxnPayload({}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildConsulTxnPayload({ConsulTxnKvOp{QStringLiteral("bogus"), QStringLiteral("a"), {}, 0, 0}}), std::runtime_error);

        QVector<ConsulTxnKvOp> tooMany;
        for (int i = 0; i < 65; ++i)
            tooMany.append(ConsulTxnKvOp{QStringLiteral("get"), QStringLiteral("k/%1").arg(i), {}, 0, 0});
        QVERIFY_EXCEPTION_THROWN(buildConsulTxnPayload(tooMany), std::runtime_error);
    }

    void healthChecksAndServiceAnalysis() {
        const ConnectionProfile profile = makeConsulProfile();
        const QString json = QStringLiteral(
            "["
            "{\"Node\":\"n1\",\"CheckID\":\"serfHealth\",\"Name\":\"Serf\",\"Status\":\"passing\",\"ServiceID\":\"\",\"ServiceName\":\"\",\"Output\":\"Agent alive\"},"
            "{\"Node\":\"n1\",\"CheckID\":\"svc:api\",\"Name\":\"API TCP\",\"Status\":\"passing\",\"ServiceID\":\"api-1\",\"ServiceName\":\"api\",\"Output\":\"OK\"},"
            "{\"Node\":\"n2\",\"CheckID\":\"svc:api\",\"Name\":\"API TCP\",\"Status\":\"warning\",\"ServiceID\":\"api-2\",\"ServiceName\":\"api\",\"Output\":\"High latency\"},"
            "{\"Node\":\"n2\",\"CheckID\":\"svc:pay\",\"Name\":\"Pay HTTP\",\"Status\":\"critical\",\"ServiceID\":\"pay-1\",\"ServiceName\":\"payments\",\"Output\":\"503\"}"
            "]");

        const QVector<ConsulHealthCheck> checks = parseConsulHealthChecks(json);
        QCOMPARE(int(checks.size()), 4);

        const ConsulClusterHealthReport report = analyzeConsulServiceHealth(checks);
        QCOMPARE(report.totalChecks, 4);
        QCOMPARE(report.passing, 2);
        QCOMPARE(report.warning, 1);
        QCOMPARE(report.critical, 1);
        QCOMPARE(int(report.failingChecks.size()), 2);
        QCOMPARE(report.criticalServices, 1);
        QCOMPARE(report.degradedServices, 1);
        QCOMPARE(report.healthyServices, 1);
        QCOMPARE(report.services.at(0).serviceName, QStringLiteral("payments"));

        const QString hcCurl = buildConsulHealthChecksCurl(profile, QStringLiteral("payments"), {}, QStringLiteral("dc1"));
        QVERIFY(hcCurl.contains(QStringLiteral("/v1/health/checks/payments?dc=dc1")));
        QVERIFY(!hcCurl.contains(profile.password));

        const QString stateCurl = buildConsulHealthChecksCurl(profile, {}, QStringLiteral("critical"), QStringLiteral("dc1"));
        QVERIFY(stateCurl.contains(QStringLiteral("/v1/health/state/critical?dc=dc1")));

        const QString catCurl = buildConsulCatalogServicesCurl(profile, QStringLiteral("dc1"));
        QVERIFY(catCurl.contains(QStringLiteral("/v1/catalog/services?dc=dc1")));
    }

    void sessionsLocksAndScripts() {
        const ConnectionProfile profile = makeConsulProfile();
        const QString uuid = QStringLiteral("adf4238a-882b-9ddc-4a9d-5b6758e4159e");
        const QString sessionsJson = QStringLiteral(
            "[{\"ID\":\"%1\",\"Name\":\"leader\",\"Node\":\"n1\",\"Behavior\":\"release\",\"TTL\":\"30s\",\"LockDelay\":15000000000,\"CreateIndex\":10,\"ModifyIndex\":11,\"NodeChecks\":[\"serfHealth\"],\"ServiceChecks\":[{\"ID\":\"svc:api\"}]}]")
            .arg(uuid);

        const auto sessions = parseConsulSessions(sessionsJson);
        QCOMPARE(int(sessions.size()), 1);
        QCOMPARE(sessions.at(0).id, uuid);
        QCOMPARE(sessions.at(0).lockDelaySec, 15.0);
        QCOMPARE(sessions.at(0).nodeChecks, QStringList{QStringLiteral("serfHealth")});
        QCOMPARE(sessions.at(0).serviceChecks, QStringList{QStringLiteral("svc:api")});

        const QString listCurl = buildConsulSessionListCurl(profile, QStringLiteral("dc1"));
        QVERIFY(listCurl.contains(QStringLiteral("/v1/session/list?dc=dc1")));
        const QString destroyCurl = buildConsulSessionDestroyCurl(profile, uuid, QStringLiteral("dc1"));
        QVERIFY(destroyCurl.contains(QStringLiteral("/v1/session/destroy/%1?dc=dc1").arg(uuid)));
        const QString createCurl = buildConsulSessionCreateCurl(profile, QStringLiteral("leader"), QStringLiteral("n1"), QStringLiteral("30s"), QStringLiteral("release"), 10, QStringLiteral("dc1"));
        QVERIFY(createCurl.contains(QStringLiteral("/v1/session/create?dc=dc1")));
        const QString acqCurl = buildConsulLockAcquireCurl(profile, QStringLiteral("locks/svc"), uuid, QStringLiteral("node1"), QStringLiteral("dc1"));
        QVERIFY(acqCurl.contains(QStringLiteral("acquire=%1").arg(uuid)));
        const QString relCurl = buildConsulLockReleaseCurl(profile, QStringLiteral("locks/svc"), uuid, QStringLiteral("dc1"));
        QVERIFY(relCurl.contains(QStringLiteral("release=%1").arg(uuid)));

        QVERIFY_EXCEPTION_THROWN(buildConsulSessionDestroyCurl(profile, QStringLiteral("not-a-uuid")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildConsulSessionCreateCurl(profile, QStringLiteral("s"), {}, QStringLiteral("30s"), QStringLiteral("invalid")), std::runtime_error);

        // Audit, cluster & snapshot CLI scripts
        const QString intentions = buildConsulIntentionsAuditScript(profile, QStringLiteral("dc1"));
        const QString aclAudit = buildConsulAclAuditScript(profile, QStringLiteral("dc1"));
        const QString cluster = buildConsulClusterHealthScript(profile, QStringLiteral("dc1"));
        ConsulSnapshotCliOptions opts;
        opts.snapshotPath = QStringLiteral("./backup/prod.snap");
        opts.datacenter = QStringLiteral("dc1");
        opts.stale = true;
        opts.verifyTls = false;
        const QString saveCli = buildConsulSnapshotSaveCli(profile, opts);
        const QString restoreCli = buildConsulSnapshotRestoreCli(profile, opts);
        const QString inspectCli = buildConsulSnapshotInspectCli(opts.snapshotPath);

        const QStringList scripts = QStringList{
            listCurl, destroyCurl, createCurl, acqCurl, relCurl,
            intentions, aclAudit, cluster, saveCli, restoreCli
        };
        for (int i = 0; i < int(scripts.size()); ++i) {
            QVERIFY(scripts.at(i).contains(QStringLiteral("CONSUL_HTTP_TOKEN")));
            QVERIFY(!scripts.at(i).contains(profile.password));
        }
        QVERIFY(intentions.contains(QStringLiteral("/v1/connect/intentions")));
        QVERIFY(aclAudit.contains(QStringLiteral("/v1/acl/policies")));
        QVERIFY(cluster.contains(QStringLiteral("/v1/operator/autopilot/health")));
        QVERIFY(cluster.contains(QStringLiteral("/v1/status/peers")));
        QVERIFY(saveCli.contains(QStringLiteral("consul snapshot save")));
        QVERIFY(saveCli.contains(QStringLiteral("-stale")));
        QVERIFY(saveCli.contains(QStringLiteral("-tls-skip-verify")));
        QVERIFY(restoreCli.contains(QStringLiteral("consul snapshot restore")));
        QVERIFY(inspectCli.contains(QStringLiteral("consul snapshot inspect")));
    }

    void dialogSmokeNavigationPreviewsAndThemes() {
        const ConnectionProfile profile = makeConsulProfile();
        QPointer<ui::ConsulToolsDialog> dlg = new ui::ConsulToolsDialog(profile, nullptr, 1, QStringLiteral("svc/"));
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->currentPageIndex(), 1);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("consulToolsSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("consulToolsPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("consulToolsConsole"));
        auto *prefixEdit = dlg->findChild<QLineEdit *>(QStringLiteral("consulKvPrefixInput"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(prefixEdit != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(prefixEdit->text(), QStringLiteral("svc/"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: KV preview, diff, and txn
        dlg->switchToPage(0);
        dlg->setSnapshotInputs(
            QStringLiteral("app/"),
            QStringLiteral("dc1"),
            QStringLiteral("[{\"Key\":\"app/x\",\"Value\":\"MQ==\",\"Flags\":0,\"CreateIndex\":1,\"ModifyIndex\":1}]"),
            QStringLiteral("[{\"Key\":\"app/x\",\"Value\":\"Mg==\",\"Flags\":0,\"CreateIndex\":1,\"ModifyIndex\":2},{\"Key\":\"app/y\",\"Value\":\"Mw==\",\"Flags\":0,\"CreateIndex\":3,\"ModifyIndex\":3}]"));
        dlg->setTxnInputs(QStringLiteral("cas"), QStringLiteral("app/x"), QStringLiteral("2"), 1, 10);
        dlg->previewKvKeysCommand();
        dlg->previewSnapshotJsonExport();
        dlg->previewSnapshotYamlExport();
        dlg->previewSnapshotDiff();
        dlg->previewTxnCommand();

        auto *diffTable = dlg->findChild<QTableWidget *>(QStringLiteral("consulDiffTable"));
        QVERIFY(diffTable != nullptr);
        QCOMPARE(diffTable->rowCount(), 2);

        // Page 1: Health previews
        dlg->switchToPage(1);
        auto *healthJson = dlg->findChild<QPlainTextEdit *>(QStringLiteral("consulHealthJsonInput"));
        QVERIFY(healthJson != nullptr);
        healthJson->setPlainText(QStringLiteral("[{\"Node\":\"n1\",\"CheckID\":\"c1\",\"Name\":\"API\",\"Status\":\"critical\",\"ServiceID\":\"a1\",\"ServiceName\":\"api\",\"Output\":\"down\"}]"));
        auto *analyzeBtn = dlg->findChild<QPushButton *>(QStringLiteral("consulAnalyzeHealthBtn"));
        QVERIFY(analyzeBtn != nullptr);
        analyzeBtn->click();
        dlg->previewHealthChecksScript();
        dlg->previewCatalogServicesScript();

        // Page 2: Session & lock previews
        dlg->switchToPage(2);
        const QString uuid = QStringLiteral("adf4238a-882b-9ddc-4a9d-5b6758e4159e");
        dlg->setSessionInputs(uuid, QStringLiteral("locks/job"), QStringLiteral("worker-1"), QStringLiteral("job-lock"), QStringLiteral("n1"), QStringLiteral("30s"), QStringLiteral("release"), 15);
        dlg->previewSessionListScript();
        dlg->previewSessionCreateScript();
        dlg->previewSessionDestroyScript();
        dlg->previewLockAcquireScript();
        dlg->previewLockReleaseScript();

        // Page 3: ACL, Cluster & Snapshot CLI previews
        dlg->switchToPage(3);
        dlg->setSnapshotCliInputs(QStringLiteral("./consul.snap"), QStringLiteral("dc1"), true, true);
        dlg->previewIntentionsAuditScript();
        dlg->previewAclAuditScript();
        dlg->previewClusterHealthScript();
        dlg->previewSnapshotSaveScript();
        dlg->previewSnapshotRestoreScript();
        dlg->previewSnapshotInspectScript();

        const QString out = dlg->consoleText();
        QVERIFY(out.contains(QStringLiteral("\"operation\":\"keys\"")));
        QVERIFY(out.contains(QStringLiteral("/v1/txn")));
        QVERIFY(out.contains(QStringLiteral("/v1/health/state/")));
        QVERIFY(out.contains(QStringLiteral("/v1/session/destroy/")));
        QVERIFY(out.contains(QStringLiteral("/v1/connect/intentions")));
        QVERIFY(out.contains(QStringLiteral("/v1/operator/autopilot/health")));
        QVERIFY(out.contains(QStringLiteral("consul snapshot save")));
        QVERIFY(out.contains(QStringLiteral("consul snapshot restore")));
        QVERIFY(out.contains(QStringLiteral("consul snapshot inspect")));
        QVERIFY(out.contains(QStringLiteral("CONSUL_HTTP_TOKEN")));
        QVERIFY(!out.contains(profile.password));

        // 4-theme live refresh
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(ConsulDbaTest)
#include "consul_dba_test.moc"
