// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_health_report_dialog.hpp"
#include "dba_health_report_pane.hpp"
#include "quesail/dba_health_report.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QtTest/QtTest>

using namespace quesail;

class DbaHealthReportTest final : public QObject {
    Q_OBJECT

private slots:
    void scoreComputationAndClamping() {
        QVector<DbaCheckItem> items;
        QCOMPARE(computeDbaHealthScore(items), 100);

        DbaCheckItem passItem;
        passItem.severity = DbaCheckSeverity::Pass;
        DbaCheckItem infoItem;
        infoItem.severity = DbaCheckSeverity::Info;
        DbaCheckItem warnItem;
        warnItem.severity = DbaCheckSeverity::Warn;
        DbaCheckItem critItem;
        critItem.severity = DbaCheckSeverity::Critical;

        items.append(passItem);
        items.append(infoItem);
        QCOMPARE(computeDbaHealthScore(items), 100);

        items.append(warnItem);
        QCOMPARE(computeDbaHealthScore(items), 92);

        items.append(critItem);
        QCOMPARE(computeDbaHealthScore(items), 70);

        DbaHealthReport report;
        report.items = items;
        finalizeDbaHealthReportCounts(report);
        QCOMPARE(report.passCount, 1);
        QCOMPARE(report.infoCount, 1);
        QCOMPARE(report.warnCount, 1);
        QCOMPARE(report.criticalCount, 1);
        QCOMPARE(report.healthScore, 70);

        QVector<DbaCheckItem> severe;
        for (int i = 0; i < 10; ++i)
            severe.append(critItem);
        QCOMPARE(computeDbaHealthScore(severe), 0);
    }

    void checkPlanCoverageAcrossEngines() {
        const QVector<DatabaseKind> engines = QVector<DatabaseKind>{
            DatabaseKind::PostgreSQL,
            DatabaseKind::Kingbase,
            DatabaseKind::OpenGauss,
            DatabaseKind::GaussDb,
            DatabaseKind::MySQL,
            DatabaseKind::MariaDB,
            DatabaseKind::TiDB,
            DatabaseKind::OceanBase,
            DatabaseKind::SQLServer,
            DatabaseKind::Oracle,
            DatabaseKind::Dameng,
            DatabaseKind::ClickHouse,
            DatabaseKind::Doris,
            DatabaseKind::StarRocks,
            DatabaseKind::Db2,
            DatabaseKind::SapHana,
            DatabaseKind::CockroachDb,
            DatabaseKind::YugabyteDb
        };
        QVERIFY(int(engines.size()) >= 15);

        for (int i = 0; i < int(engines.size()); ++i) {
            const QVector<DbaHealthCheckSpec> plan = buildDbaHealthCheckPlan(engines.at(i));
            QVERIFY(int(plan.size()) >= 6);
            QSet<int> cats;
            for (int j = 0; j < int(plan.size()); ++j) {
                const DbaHealthCheckSpec &spec = plan.at(j);
                QVERIFY(!spec.title.trimmed().isEmpty());
                QVERIFY(!spec.sql.trimmed().isEmpty());
                QVERIFY(!spec.remediationSql.trimmed().isEmpty());
                cats.insert(int(spec.category));
            }
            QCOMPARE(int(cats.size()), 6);
        }

        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                                DatabaseKind::Vastbase, DatabaseKind::GBase8c}) {
            const QVector<DbaHealthCheckSpec> plan = buildDbaHealthCheckPlan(kind);
            bool foundLocks = false;
            for (int j = 0; j < int(plan.size()); ++j) {
                if (plan.at(j).category == DbaCheckCategory::Locks) {
                    foundLocks = true;
                    QVERIFY2(plan.at(j).sql.contains(QStringLiteral("WHERE waiting")),
                             qPrintable(databaseKindKey(kind)));
                    QVERIFY2(!plan.at(j).sql.contains(QStringLiteral("WHERE wait_event_type")),
                             qPrintable(databaseKindKey(kind)));
                }
            }
            QVERIFY(foundLocks);
        }
    }

    void htmlEscapingAndPasswordNonLeakage() {
        const QString fakeSecret = QStringLiteral("Sup3r$ecret!Pass");

        ConnectionProfile profile;
        profile.name = QStringLiteral("Prod <script>alert(1)</script>");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5432;
        profile.database = QStringLiteral("orders");
        profile.user = QStringLiteral("dba_reader");
        profile.password = fakeSecret;

        const QString label = sanitizeHealthConnectionLabel(profile);
        QVERIFY(!label.contains(fakeSecret));
        QVERIFY(label.contains(QStringLiteral("dba_reader")));

        DbaHealthReport demo = buildDemoDbaHealthReport(profile);
        QVERIFY(!demo.connectionLabel.contains(fakeSecret));
        QCOMPARE(demo.healthScore, 62);
        QCOMPARE(demo.criticalCount, 1);
        QCOMPARE(demo.warnCount, 2);
        QCOMPARE(demo.infoCount, 2);
        QCOMPARE(demo.passCount, 5);

        DbaCheckItem xss;
        xss.category = DbaCheckCategory::SecurityParams;
        xss.severity = DbaCheckSeverity::Warn;
        xss.title = QStringLiteral("<img src=x onerror=\"alert(1)\">");
        xss.metricSummary = QStringLiteral("a & b < c > d");
        xss.detail = QStringLiteral("ALTER USER x PASSWORD = '") + fakeSecret + QStringLiteral("'");
        xss.remediationSql = QStringLiteral("ALTER USER u IDENTIFIED BY '") + fakeSecret + QStringLiteral("';");
        demo.items.append(xss);
        finalizeDbaHealthReportCounts(demo);

        const QString md = renderDbaHealthReportMarkdown(demo);
        QVERIFY(!md.contains(fakeSecret));
        QVERIFY(md.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(md.contains(QStringLiteral("```sql")));

        const QString html = renderDbaHealthReportHtml(demo);
        QVERIFY(!html.contains(fakeSecret));
        QVERIFY(!html.contains(QStringLiteral("<script>")));
        QVERIFY(!html.contains(QStringLiteral("<img src=x")));
        QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert(1)&lt;/script&gt;")));
        QVERIFY(html.contains(QStringLiteral("&lt;img src=x onerror=&quot;alert(1)&quot;&gt;")));
        QVERIFY(html.contains(QStringLiteral("a &amp; b &lt; c &gt; d")));
        QVERIFY(html.contains(QStringLiteral("&lt;PASSWORD&gt;")));
    }

    void markdownAndHtmlRendering() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Analytics");
        profile.driver = DatabaseKind::ClickHouse;
        profile.host = QStringLiteral("10.0.0.9");
        profile.port = 8123;
        profile.database = QStringLiteral("events");
        profile.user = QStringLiteral("readonly");

        const DbaHealthReport report = buildDemoDbaHealthReport(profile);
        const QString md = renderDbaHealthReportMarkdown(report);
        QVERIFY(md.contains(QStringLiteral("# ")));
        QVERIFY(md.contains(QStringLiteral("62 / 100")));
        QVERIFY(md.contains(QStringLiteral("ClickHouse")));
        QVERIFY(md.contains(QStringLiteral("```sql")));

        const QString html = renderDbaHealthReportHtml(report);
        QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(html.contains(QStringLiteral("62 / 100")));
        QVERIFY(html.contains(QStringLiteral("ClickHouse")));
        QVERIFY(html.contains(QStringLiteral("<pre><code>")));
    }

    void dialogDemoReportPagesFilterAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Demo PG");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5432;
        profile.database = QStringLiteral("app");
        profile.user = QStringLiteral("postgres");
        profile.password = QStringLiteral("DoNotLeakMe99!");

        QPointer<ui::DbaHealthReportDialog> dlg(new ui::DbaHealthReportDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->healthScore(), -1);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("dbaHealthSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("dbaHealthPages"));
        auto *scoreBadge = dlg->findChild<QLabel *>(QStringLiteral("dbaHealthScoreBadge"));
        auto *demoBtn = dlg->findChild<QPushButton *>(QStringLiteral("dbaHealthDemoBtn"));
        auto *filter = dlg->findChild<QComboBox *>(QStringLiteral("dbaHealthSeverityFilter"));
        auto *findingsTable = dlg->findChild<QTableWidget *>(QStringLiteral("dbaHealthFindingsTable"));
        auto *categoryTable = dlg->findChild<QTableWidget *>(QStringLiteral("dbaHealthCategoryTable"));
        auto *remView = dlg->findChild<QPlainTextEdit *>(QStringLiteral("dbaHealthRemediationView"));
        auto *htmlView = dlg->findChild<QTextBrowser *>(QStringLiteral("dbaHealthHtmlView"));
        auto *mdView = dlg->findChild<QPlainTextEdit *>(QStringLiteral("dbaHealthMarkdownView"));

        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(scoreBadge != nullptr);
        QVERIFY(demoBtn != nullptr);
        QVERIFY(filter != nullptr);
        QVERIFY(findingsTable != nullptr);
        QVERIFY(categoryTable != nullptr);
        QVERIFY(remView != nullptr);
        QVERIFY(htmlView != nullptr);
        QVERIFY(mdView != nullptr);

        QCOMPARE(sidebar->count(), 4);
        QCOMPARE(pages->count(), 4);

        dlg->loadDemoReport();
        QCOMPARE(dlg->healthScore(), 62);
        QVERIFY(scoreBadge->text().contains(QStringLiteral("62")));
        QCOMPARE(categoryTable->rowCount(), 6);
        QCOMPARE(findingsTable->rowCount(), 10);
        QVERIFY(!remView->toPlainText().trimmed().isEmpty());
        QVERIFY(htmlView->toPlainText().contains(QStringLiteral("62 / 100")));
        QVERIFY(!htmlView->toPlainText().contains(profile.password));
        QVERIFY(mdView->toPlainText().contains(QStringLiteral("62 / 100")));
        QVERIFY(!mdView->toPlainText().contains(profile.password));

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Severity filter: critical -> 1 row, warn -> 2 rows, all -> 10 rows
        dlg->switchToPage(1);
        const int critIdx = filter->findData(QStringLiteral("critical"));
        QVERIFY(critIdx >= 0);
        filter->setCurrentIndex(critIdx);
        QCOMPARE(findingsTable->rowCount(), 1);

        const int warnIdx = filter->findData(QStringLiteral("warn"));
        QVERIFY(warnIdx >= 0);
        filter->setCurrentIndex(warnIdx);
        QCOMPARE(findingsTable->rowCount(), 2);

        const int allIdx = filter->findData(QStringLiteral("all"));
        QVERIFY(allIdx >= 0);
        filter->setCurrentIndex(allIdx);
        QCOMPARE(findingsTable->rowCount(), 10);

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

    void embeddedPaneLifecycleAndHidesCloseButton() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("pg-health-report-1");
        profile.name = QStringLiteral("Demo PG");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5432;
        profile.database = QStringLiteral("app");
        profile.user = QStringLiteral("postgres");

        ui::DbaHealthReportPane pane(profile, true);
        QCOMPARE(pane.kind, WorkspaceTabKind::Definition);
        QCOMPARE(pane.connectionKey(), QStringLiteral("pg-health-report-1"));
        pane.loadDemoReport();
        QCOMPARE(pane.healthScore(), 62);
        pane.switchToPage(2);
        QCOMPARE(pane.currentPageIndex(), 2);
        const QJsonObject state = pane.sessionState();
        QCOMPARE(state.value(QStringLiteral("tool")).toString(), QStringLiteral("dbaHealthReport"));
        QCOMPARE(state.value(QStringLiteral("profileId")).toString(), QStringLiteral("pg-health-report-1"));
        QCOMPARE(state.value(QStringLiteral("page")).toInt(), 2);
        QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("dbaHealthCloseBtn")) == nullptr);
    }
};

QTEST_MAIN(DbaHealthReportTest)
#include "dba_health_report_test.moc"
