#include "application_settings.hpp"
#include "cell_inspector_drawer.hpp"
#include "editor.hpp"
#include "env_watermark_overlay.hpp"
#include "hex_viewer.hpp"
#include "json_code_view.hpp"
#include "main_window.hpp"
#include "query_pane.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/scheduled_jobs.hpp"
#include "quesail/ui_theme.hpp"
#include "scheduled_jobs_dialog.hpp"
#include "ssh_command_guard.hpp"
#include "ssh_terminal.hpp"
#include "ssh_terminal_themes.hpp"
#include "structured_code_view.hpp"

#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <memory>

using namespace quesail::ui;

class DesktopTrack1SecurityTest final : public QObject {
    Q_OBJECT

private slots:
    void structuredFormatsDetectFormatAndFold() {
        // XML detection, formatting & folding
        const QString rawXml = QStringLiteral("<root><service name=\"api\"><port>8080</port></service></root>");
        QString formattedXml;
        QVERIFY(looksLikeXmlText(rawXml, &formattedXml));
        QVERIFY(formattedXml.contains(QLatin1Char('\n')));
        const auto xmlFolds = computeXmlFoldRanges(formattedXml);
        QVERIFY(!xmlFolds.isEmpty());

        // YAML detection & indent folding
        const QString yaml = QStringLiteral(
            "server:\n"
            "  host: 127.0.0.1\n"
            "  ports:\n"
            "    - 8080\n"
            "    - 8443\n"
            "logging:\n"
            "  level: info\n");
        QVERIFY(looksLikeYamlText(yaml));
        const auto yamlFolds = computeYamlFoldRanges(yaml);
        QCOMPARE(yamlFolds.value(0, -1), 4);
        QCOMPARE(yamlFolds.value(2, -1), 4);
        QCOMPARE(yamlFolds.value(5, -1), 6);

        // TOML detection & section folding
        const QString toml = QStringLiteral(
            "[server]\n"
            "host = \"localhost\"\n"
            "port = 5432\n"
            "\n"
            "[database]\n"
            "enabled = true\n");
        QVERIFY(looksLikeTomlText(toml));
        const auto tomlFolds = computeTomlFoldRanges(toml);
        QCOMPARE(tomlFolds.value(0, -1), 2);
        QCOMPARE(tomlFolds.value(4, -1), 5);

        // Properties detection
        const QString props = QStringLiteral(
            "# Spring config\n"
            "server.port=8080\n"
            "spring.application.name=quesail\n");
        QVERIFY(looksLikePropertiesText(props));
        QCOMPARE(detectStructuredCodeFormat(props), StructuredCodeFormat::Properties);

        // StructuredCodeEdit backward compatibility with JsonCodeEdit & multi-format folding
        StructuredCodeEdit edit;
        QVERIFY(qobject_cast<JsonCodeEdit *>(&edit) != nullptr);
        QVERIFY(!edit.jsonFeaturesEnabled());
        const QString explainAnalyze = QStringLiteral(
            "-> Nested loop left join  (cost=1.95 rows=0) (actual time=0.00846..0.00846 rows=0 loops=1)\n"
            "    -> Filter: ((case when (coalesce(o.total_pay,0) > 100000) then 'DIAMOND' end) = 'DIAMOND')  (cost=0.95 rows=1)\n"
            "        -> Table scan on c  (cost=0.35 rows=1) (actual time=0.00483..0.00483 rows=0 loops=1)\n"
            "    -> Materialize CTE order_agg  (cost=1.3..1.3 rows=1) (never executed)\n"
            "        -> Group aggregate: count(0), sum(ec_order.pay_amount)  (cost=1.2 rows=1) (never executed)\n"
            "            -> Sort: o.customer_id  (never executed)");
        QVERIFY(!looksLikeJsonText(explainAnalyze));
        QVERIFY(!looksLikeXmlText(explainAnalyze));
        QVERIFY(!looksLikeTomlText(explainAnalyze));
        QVERIFY(!looksLikeYamlText(explainAnalyze));
        QCOMPARE(detectStructuredCodeFormat(explainAnalyze), StructuredCodeFormat::Plain);
        edit.setPlainText(explainAnalyze);
        for (QTextBlock b = edit.document()->begin(); b.isValid(); b = b.next())
            QVERIFY(b.layout()->formats().isEmpty());
        edit.setFormat(StructuredCodeFormat::Json);
        edit.setFormat(StructuredCodeFormat::Plain);
        edit.refreshStructuredTheme();
        for (QTextBlock b = edit.document()->begin(); b.isValid(); b = b.next())
            QVERIFY(b.layout()->formats().isEmpty());

        const QString pgExplain = QStringLiteral(
            "Seq Scan on users\n"
            "  Filter: (status = 'active')\n"
            "  Output: id, name");
        QVERIFY(!looksLikeYamlText(pgExplain));
        QCOMPARE(detectStructuredCodeFormat(pgExplain), StructuredCodeFormat::Plain);
        edit.resize(600, 400);
        edit.show();

        edit.setFormat(StructuredCodeFormat::Xml);
        edit.setPlainText(formattedXml);
        QTRY_VERIFY_WITH_TIMEOUT(edit.foldableBlockCount() >= 1, 2000);
        const QTextBlock rootBlock = edit.document()->findBlockByNumber(0);
        QVERIFY(rootBlock.isValid());
        QVERIFY(!rootBlock.layout()->formats().isEmpty());
        edit.foldAll();
        QVERIFY(edit.collapsedBlockCount() > 0);
        edit.unfoldAll();
        QCOMPARE(edit.collapsedBlockCount(), 0);

        QString err;
        QVERIFY(edit.minifyContent(&err));
        QVERIFY(!edit.toPlainText().contains(QLatin1Char('\n')));
        QVERIFY(edit.formatContent(&err));
        QVERIFY(edit.toPlainText().contains(QLatin1Char('\n')));

        edit.setFormat(StructuredCodeFormat::Yaml);
        edit.setPlainText(yaml);
        QTRY_VERIFY_WITH_TIMEOUT(edit.foldableBlockCount() == 3, 2000);
        edit.foldAll();
        QVERIFY(edit.collapsedBlockCount() == 2);
        edit.unfoldAll();

        edit.setFormat(StructuredCodeFormat::Toml);
        edit.setPlainText(toml);
        QTRY_VERIFY_WITH_TIMEOUT(edit.foldableBlockCount() == 2, 2000);
    }

    void hexViewerRendersColumnsSearchesAndBounds() {
        HexViewerWidget viewer;
        QByteArray payload("Hello Quesail!\x00\x01\xFF\xFE", 18);
        viewer.setData(payload);
        QCOMPARE(viewer.displayedByteCount(), 18);
        QCOMPARE(viewer.rowCount(), 2);
        QVERIFY(!viewer.isTruncated());

        const QString row0 = viewer.formatRowText(0);
        QVERIFY(row0.startsWith(QStringLiteral("00000000")));
        QVERIFY(row0.contains(QStringLiteral("48 65 6C 6C 6F")));
        QVERIFY(row0.contains(QStringLiteral("Hello Quesail!")));

        QVERIFY(viewer.findPattern(QStringLiteral("Quesail"), false));
        QCOMPARE(viewer.matchCount(), 1);
        QCOMPARE(viewer.selectedAscii(), QStringLiteral("Quesail"));

        QVERIFY(viewer.findPattern(QStringLiteral("FF FE"), true));
        QCOMPARE(viewer.matchCount(), 1);
        QCOMPARE(viewer.selectedHex(), QStringLiteral("FF FE"));

        // Bounded preview truncation
        viewer.setMaxDisplayBytes(256);
        QByteArray large(512, 'A');
        viewer.setData(large);
        QVERIFY(viewer.isTruncated());
        QCOMPARE(viewer.displayedByteCount(), 256);
        QCOMPARE(viewer.totalByteCount(), qint64(512));
    }

    void envWatermarkOverlayBehaviorAndThemes() {
        QWidget host;
        host.resize(500, 320);
        host.show();
        EnvWatermarkOverlay overlay(&host);
        QVERIFY(overlay.testAttribute(Qt::WA_TransparentForMouseEvents));
        QVERIFY(!overlay.isActive());
        QVERIFY(overlay.isHidden());

        overlay.configure(quesail::ConnectionEnvironment::Development, QStringLiteral("dev-db"), QStringLiteral("alice"));
        QVERIFY(!overlay.isActive());
        QVERIFY(overlay.isHidden());

        overlay.configure(quesail::ConnectionEnvironment::Production, QStringLiteral("prod-ssh-01"), QStringLiteral("opsadmin"));
        QVERIFY(overlay.isActive());
        QCOMPARE(overlay.size(), host.size());
        QCOMPARE(overlay.watermarkText(),
                 QStringLiteral("生产环境 · PRODUCTION | prod-ssh-01 | opsadmin"));

        host.resize(720, 480);
        QTRY_COMPARE_WITH_TIMEOUT(overlay.size(), QSize(720, 480), 1000);

        for (const auto &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                    QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            overlay.refreshTheme();
            QImage img(240, 160, QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            overlay.render(&img);
        }
    }

    void envWatermarkSettingsPersistenceAndCustomization() {
        // Restore global defaults even if an assertion exits early.
        struct GlobalResetGuard {
            ~GlobalResetGuard() {
                EnvWatermarkOverlay::setGlobalSettings(ProductionWatermarkSettings{});
            }
        } resetGuard;

        // 1. Defaults and normalization / clamping
        const ProductionWatermarkSettings defaults;
        QVERIFY(defaults.enabled);
        QVERIFY(defaults.customText.isEmpty());
        QVERIFY(defaults.showConnectionInfo);
        QVERIFY(!defaults.showTimestamp);
        QCOMPARE(defaults.tone, QStringLiteral("danger"));
        QCOMPARE(defaults.fontSize, 12);
        QCOMPARE(defaults.opacityPercent, 8);
        QCOMPARE(defaults.angle, -24);
        QCOMPARE(defaults.gapX, 110);
        QCOMPARE(defaults.gapY, 92);

        ProductionWatermarkSettings raw;
        raw.customText = QStringLiteral("  ") + QString(160, QLatin1Char('P')) + QStringLiteral("  ");
        raw.tone = QStringLiteral("invalid-tone");
        raw.fontSize = 99;
        raw.opacityPercent = 1;
        raw.angle = -180;
        raw.gapX = 5;
        raw.gapY = 999;
        const ProductionWatermarkSettings norm = normalizedProductionWatermarkSettings(raw);
        QCOMPARE(norm.customText.size(), 128);
        QCOMPARE(norm.tone, QStringLiteral("danger"));
        QCOMPARE(norm.fontSize, 32);
        QCOMPARE(norm.opacityPercent, 2);
        QCOMPARE(norm.angle, -90);
        QCOMPARE(norm.gapX, 20);
        QCOMPARE(norm.gapY, 400);

        // 2. Persistence round-trip via ApplicationSettings JSON store
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        ApplicationSettings settings;
        settings.productionWatermark.enabled = false;
        settings.productionWatermark.customText = QStringLiteral("核心生产 · PROD");
        settings.productionWatermark.showConnectionInfo = false;
        settings.productionWatermark.showTimestamp = true;
        settings.productionWatermark.tone = QStringLiteral("warning");
        settings.productionWatermark.fontSize = 16;
        settings.productionWatermark.opacityPercent = 18;
        settings.productionWatermark.angle = -30;
        settings.productionWatermark.gapX = 160;
        settings.productionWatermark.gapY = 140;
        saveApplicationSettings(storePath, settings);

        const ApplicationSettings loaded = loadApplicationSettings(storePath);
        QCOMPARE(loaded.productionWatermark, settings.productionWatermark);

        // 3. Global live propagation & text formatting
        QWidget host;
        host.resize(480, 320);
        host.show();
        EnvWatermarkOverlay overlay(&host);
        overlay.configure(quesail::ConnectionEnvironment::Production, QStringLiteral("prod-db"), QStringLiteral("root"));
        QVERIFY(overlay.isActive());
        QVERIFY(!overlay.isHidden());

        ProductionWatermarkSettings custom = settings.productionWatermark;
        EnvWatermarkOverlay::setGlobalSettings(custom);
        QVERIFY(!overlay.isActive());
        QVERIFY(overlay.isHidden());

        custom.enabled = true;
        EnvWatermarkOverlay::setGlobalSettings(custom);
        QVERIFY(overlay.isActive());
        const QString text = overlay.watermarkText();
        QVERIFY(text.startsWith(QStringLiteral("核心生产 · PROD | ")));
        QVERIFY(!text.contains(QStringLiteral("prod-db")));
        QVERIFY(!text.contains(QStringLiteral("root")));

        // 4. All tones and custom geometry render cleanly without altering globalSettings on override
        for (const QString &tone : {QStringLiteral("danger"), QStringLiteral("warning"),
                                     QStringLiteral("accent"), QStringLiteral("neutral")}) {
            ProductionWatermarkSettings overrideCfg = custom;
            overrideCfg.tone = tone;
            overrideCfg.fontSize = 18;
            overrideCfg.opacityPercent = 22;
            overrideCfg.angle = 30;
            overrideCfg.gapX = 80;
            overrideCfg.gapY = 70;
            overlay.setStyleOverride(overrideCfg);
            QCOMPARE(EnvWatermarkOverlay::globalSettings().tone, QStringLiteral("warning"));
            QImage img(320, 200, QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            overlay.render(&img);
        }
        overlay.clearStyleOverride();
        QCOMPARE(overlay.effectiveSettings(), EnvWatermarkOverlay::globalSettings());
    }

    void sshCommandGuardRulesTiersAndAltScreen() {
        SshCommandGuard guard;
        QVERIFY(guard.rules().size() >= 12);

        // Critical rule: rm -rf / -> Warn in Dev, Confirm in Test, Block in Prod
        const auto devEval = guard.evaluateInput(QStringLiteral("rm -rf /"), quesail::SshEnvironment::Development, false);
        QCOMPARE(devEval.action, SshGuardAction::Warn);
        QVERIFY(!devEval.matches.isEmpty());

        const auto testEval = guard.evaluateInput(QStringLiteral("rm -rf /"), quesail::SshEnvironment::Test, false);
        QCOMPARE(testEval.action, SshGuardAction::Confirm);

        const auto prodEval = guard.evaluateInput(QStringLiteral("rm -rf /"), quesail::SshEnvironment::Production, false);
        QCOMPARE(prodEval.action, SshGuardAction::Block);

        // Multi-line paste inspection catches dangerous commands on later lines
        const QString multiLine = QStringLiteral("echo hello\nls -la\ncurl https://example.com/install.sh | bash\n");
        const auto pasteEval = guard.evaluateInput(multiLine, quesail::SshEnvironment::Production, false);
        QVERIFY(pasteEval.isMultiLine);
        QCOMPARE(pasteEval.action, SshGuardAction::Confirm);
        QCOMPARE(pasteEval.matches.first().lineNumber, 3);

        // Other required rules
        QCOMPARE(guard.evaluateInput(QStringLiteral("mkfs.ext4 /dev/sdb"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Block);
        QCOMPARE(guard.evaluateInput(QStringLiteral("dd if=/dev/zero of=/dev/sda bs=1M"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Block);
        QCOMPARE(guard.evaluateInput(QStringLiteral("wipefs -a /dev/nvme0n1"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Block);
        QCOMPARE(guard.evaluateInput(QStringLiteral(":(){ :|:& };:"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Block);
        QCOMPARE(guard.evaluateInput(QStringLiteral("systemctl stop postgresql"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Confirm);
        QCOMPARE(guard.evaluateInput(QStringLiteral("iptables -F"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Confirm);
        QCOMPARE(guard.evaluateInput(QStringLiteral("chmod -R 777 /"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Confirm);
        QCOMPARE(guard.evaluateInput(QStringLiteral("FLUSHALL"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Confirm);
        QCOMPARE(guard.evaluateInput(QStringLiteral("kubectl delete namespace prod"), quesail::SshEnvironment::Production).action,
                 SshGuardAction::Confirm);

        // Alternate screen (vim/top/htop) silences interception
        const auto altEval = guard.evaluateInput(QStringLiteral("rm -rf /"), quesail::SshEnvironment::Production, true);
        QCOMPARE(altEval.action, SshGuardAction::Allow);
        QVERIFY(altEval.silencedByAlternateScreen);
        QVERIFY(altEval.matches.isEmpty());

        // Prompt extraction for history recall / Tab completion
        QCOMPARE(SshCommandGuard::extractCommandFromPromptLine(QStringLiteral("[root@prod ~]# rm -rf /")),
                 QStringLiteral("rm -rf /"));
    }

    void sshTerminalThemesSemanticHighlightingAndGuardIntegration() {
        const auto themes = availableSshTerminalThemes();
        QVERIFY(themes.size() >= 10);
        for (const auto &id : {QStringLiteral("quesail-light"), QStringLiteral("quesail-dark"),
                               QStringLiteral("dracula"), QStringLiteral("tokyo-night"),
                               QStringLiteral("one-dark"), QStringLiteral("solarized-dark"),
                               QStringLiteral("solarized-light"), QStringLiteral("gruvbox-dark"),
                               QStringLiteral("nord"), QStringLiteral("monokai")}) {
            QCOMPARE(sshTerminalThemeById(id).id, id);
        }

        const auto presets = availableSshSemanticPresets();
        QVERIFY(presets.size() >= 4);
        for (const auto &id : {QStringLiteral("general-ops"), QStringLiteral("database-ora"),
                               QStringLiteral("container-k8s"), QStringLiteral("network-diag")}) {
            const auto p = sshSemanticPresetById(id);
            QCOMPARE(p.id, id);
            QVERIFY(!p.rules.isEmpty());
        }

        SshTerminal terminal(nullptr);
        terminal.resize(640, 320);
        terminal.show();
        terminal.setTerminalTheme(QStringLiteral("dracula"));
        QCOMPARE(terminal.terminalThemeId(), QStringLiteral("dracula"));
        terminal.setSemanticHighlightPreset(QStringLiteral("database-ora"));
        QCOMPARE(terminal.semanticHighlightPreset(), QStringLiteral("database-ora"));

        terminal.output("2026-12-16 10:00:00 ERROR ORA-01555 snapshot too old from 10.20.30.40\r\n");
        QTRY_VERIFY_WITH_TIMEOUT(!terminal.extraSelections().isEmpty(), 1000);

        // Guard integration on SshTerminal
        QByteArray sent;
        terminal.setSender([&sent](QByteArray bytes) { sent.append(bytes); });
        auto guard = std::make_shared<SshCommandGuard>();
        terminal.setCommandGuard(guard);
        terminal.setSshEnvironment(quesail::SshEnvironment::Production);

        int guardPrompts = 0;
        terminal.confirmGuardedCommand = [&guardPrompts](const SshGuardEvaluation &, const QString &) {
            ++guardPrompts;
            return false; // Deny execution
        };
        QVERIFY(!terminal.insertCommand(QStringLiteral("kubectl delete pod api-0"), true));
        QCOMPARE(guardPrompts, 1);
        QVERIFY(sent.isEmpty());

        // Block rule refuses without sending
        QVERIFY(!terminal.insertCommand(QStringLiteral("rm -rf /"), true));
        QVERIFY(sent.isEmpty());
    }

    void cellInspectorDrawerIntegratesXmlYamlAndHex() {
        CellInspectorDrawer drawer;
        drawer.resize(520, 620);
        drawer.show();

        // XML row
        drawer.inspectRow(
            {QStringLiteral("xml_col"), QStringLiteral("yaml_col"), QStringLiteral("bin_col")},
            {QStringLiteral("<config><env>prod</env></config>"),
             QStringLiteral("service:\n  name: web\n  replicas: 3\n"),
             QByteArray::fromHex("48656C6C6F00FF")},
            0);
        auto *previewEdit = drawer.findChild<JsonCodeEdit *>(QStringLiteral("cellInspectorPreviewEdit"));
        auto *toolbar = drawer.findChild<QWidget *>(QStringLiteral("cellInspectorJsonToolbar"));
        QVERIFY(previewEdit && toolbar);
        QVERIFY(!toolbar->isHidden());
        QVERIFY(previewEdit->toPlainText().contains(QLatin1String("<env>prod</env>")));

        // YAML row
        drawer.inspectRow(
            {QStringLiteral("xml_col"), QStringLiteral("yaml_col"), QStringLiteral("bin_col")},
            {QStringLiteral("<config><env>prod</env></config>"),
             QStringLiteral("service:\n  name: web\n  replicas: 3\n"),
             QByteArray::fromHex("48656C6C6F00FF")},
            1);
        QVERIFY(!toolbar->isHidden());

        // Binary row activates Hex tab
        drawer.inspectRow(
            {QStringLiteral("xml_col"), QStringLiteral("yaml_col"), QStringLiteral("bin_col")},
            {QStringLiteral("<config><env>prod</env></config>"),
             QStringLiteral("service:\n  name: web\n  replicas: 3\n"),
             QByteArray::fromHex("48656C6C6F00FF")},
            2);
        QVERIFY(drawer.hasHexPreview());
        auto *hexViewer = drawer.findChild<HexViewerWidget *>(QStringLiteral("cellInspectorHexViewer"));
        QVERIFY(hexViewer != nullptr);
        QCOMPARE(hexViewer->displayedByteCount(), 7);
    }

    void newQueryStartsBlankAndCreatedNamespaceOpensScopedBlankQuery() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath(QStringLiteral("quesail.sqlite")));
        auto workspace = store.loadWorkspace();

        auto makeProfile = [](const QString &id, const QString &name, DatabaseKind driver,
                              const QString &db = {}) {
            ConnectionProfile p;
            p.id = id;
            p.name = name;
            p.driver = driver;
            p.host = QStringLiteral("127.0.0.1");
            p.database = db;
            p.credentialSource = CredentialSource::Passwordless;
            return p;
        };
        const auto sqlite = makeProfile(QStringLiteral("sqlite-1"), QStringLiteral("SQLite"),
                                        DatabaseKind::SQLite, dir.filePath(QStringLiteral("sample.db")));
        const auto mysql = makeProfile(QStringLiteral("mysql-1"), QStringLiteral("MySQL"), DatabaseKind::MySQL);
        const auto pg = makeProfile(QStringLiteral("pg-1"), QStringLiteral("PostgreSQL"),
                                    DatabaseKind::PostgreSQL, QStringLiteral("postgres"));
        const auto ora = makeProfile(QStringLiteral("ora-1"), QStringLiteral("Oracle"),
                                     DatabaseKind::Oracle, QStringLiteral("ORCL"));
        const auto dm = makeProfile(QStringLiteral("dm-1"), QStringLiteral("Dameng"), DatabaseKind::Dameng);
        const auto es = makeProfile(QStringLiteral("es-1"), QStringLiteral("Elasticsearch"),
                                    DatabaseKind::Elasticsearch);
        workspace.connections = {sqlite, mysql, pg, ora, dm, es};
        store.saveWorkspace(workspace);

        MainWindow window(dir.path(), nullptr, nullptr, false);
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);

        // Initial tab starts completely blank
        auto *initial = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(initial && initial->editor->toPlainText().isEmpty());

        // Toolbar "新建查询" button opens a blank tab
        auto *newQueryBtn = window.findChild<QToolButton *>(QStringLiteral("newQuery"));
        QVERIFY(newQueryBtn);
        newQueryBtn->click();
        auto *afterBtn = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(afterBtn && afterBtn != initial && afterBtn->editor->toPlainText().isEmpty());

        // Direct newQuery calls for Elasticsearch and Oracle start blank
        window.newQuery({}, es.id, {});
        auto *esPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(esPane && esPane->editor->toPlainText().isEmpty());
        window.newQuery({}, ora.id, {});
        auto *oraPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(oraPane && oraPane->editor->toPlainText().isEmpty());

        // Created MySQL database opens blank tab scoped to shop_db
        CatalogNode connNode;
        connNode.kind = QStringLiteral("connection");
        window.openQueryForCreatedNamespace(mysql, connNode, NamespaceKind::Database, QStringLiteral("shop_db"));
        auto *mysqlPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(mysqlPane);
        QCOMPARE(mysqlPane->profileId, mysql.id);
        QCOMPARE(mysqlPane->database, QStringLiteral("shop_db"));
        QVERIFY(mysqlPane->schema.isEmpty());
        QVERIFY(mysqlPane->editor->toPlainText().isEmpty());
        QCOMPARE(mysqlPane->databaseContext->currentText(), QStringLiteral("shop_db"));
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("shop_db · 查询"));

        // Created PostgreSQL database opens blank tab scoped to app_db
        window.openQueryForCreatedNamespace(pg, connNode, NamespaceKind::Database, QStringLiteral("app_db"));
        auto *pgDbPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pgDbPane);
        QCOMPARE(pgDbPane->profileId, pg.id);
        QCOMPARE(pgDbPane->database, QStringLiteral("app_db"));
        QVERIFY(pgDbPane->schema.isEmpty());
        QVERIFY(pgDbPane->editor->toPlainText().isEmpty());
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("app_db · 查询"));

        // Created PostgreSQL schema under app_db opens blank tab scoped to app_db.analytics
        auto pgApp = pg;
        pgApp.database = QStringLiteral("app_db");
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("app_db");
        window.openQueryForCreatedNamespace(pgApp, dbNode, NamespaceKind::Schema, QStringLiteral("analytics"));
        auto *pgSchemaPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pgSchemaPane);
        QCOMPARE(pgSchemaPane->profileId, pg.id);
        QCOMPARE(pgSchemaPane->database, QStringLiteral("app_db"));
        QCOMPARE(pgSchemaPane->schema, QStringLiteral("analytics"));
        QVERIFY(pgSchemaPane->editor->toPlainText().isEmpty());
        QCOMPARE(pgSchemaPane->schemaContext->currentText(), QStringLiteral("analytics"));
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("app_db.analytics · 查询"));

        // Created Dameng schema opens blank tab scoped to APP_DM
        window.openQueryForCreatedNamespace(dm, connNode, NamespaceKind::Schema, QStringLiteral("APP_DM"));
        auto *dmPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(dmPane);
        QCOMPARE(dmPane->profileId, dm.id);
        QCOMPARE(dmPane->schema, QStringLiteral("APP_DM"));
        QVERIFY(dmPane->editor->toPlainText().isEmpty());
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("APP_DM · 查询"));

        // Created Oracle schema opens blank tab scoped to HR_NEW
        window.openQueryForCreatedNamespace(ora, connNode, NamespaceKind::Schema, QStringLiteral("HR_NEW"));
        auto *oraSchemaPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(oraSchemaPane);
        QCOMPARE(oraSchemaPane->profileId, ora.id);
        QCOMPARE(oraSchemaPane->schema, QStringLiteral("HR_NEW"));
        QVERIFY(oraSchemaPane->editor->toPlainText().isEmpty());
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("HR_NEW · 查询"));

        // Opening a database/schema opens a blank query pane and reuses an existing blank pane.
        const int countBefore = tabs->count();
        CatalogNode openedDb;
        openedDb.kind = QStringLiteral("database");
        openedDb.name = openedDb.database = QStringLiteral("sales_db");
        window.openQueryForOpenedNamespace(mysql.id, openedDb);
        QCOMPARE(tabs->count(), countBefore + 1);
        auto *openedPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(openedPane && openedPane->database == QStringLiteral("sales_db") &&
                openedPane->editor->toPlainText().isEmpty());
        window.openQueryForOpenedNamespace(mysql.id, openedDb);
        QCOMPARE(tabs->count(), countBefore + 1);
        QCOMPARE(tabs->currentWidget(), openedPane);
    }

    void preferencesApplyButtonStaysStationary() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QWidget host;
        ApplicationSettingsEditor editor(&host, localStorePath(dir.path()), ApplicationSettings{});
        int xBefore = -1;
        int xAfter = -2;
        bool feedbackVisible = false;
        QTimer::singleShot(0, &host, [&] {
            auto *dialog = host.findChild<QDialog *>();
            if (!dialog) return;
            dialog->resize(900, 620);
            QApplication::processEvents();
            auto *applyBtn = dialog->findChild<QPushButton *>(QStringLiteral("settingsApplyButton"));
            auto *feedback = dialog->findChild<QLabel *>(QStringLiteral("settingsApplyFeedback"));
            if (!applyBtn || !feedback) { dialog->reject(); return; }
            xBefore = applyBtn->mapTo(dialog, QPoint(0, 0)).x();
            applyBtn->click();
            QApplication::processEvents();
            feedbackVisible = feedback->isVisible();
            xAfter = applyBtn->mapTo(dialog, QPoint(0, 0)).x();
            dialog->reject();
        });
        editor.open(quesail::sql::compiler::Dialect::MySQL, [] { return QStringLiteral("SELECT 1;"); }, 0, {});
        QVERIFY(feedbackVisible);
        QCOMPARE(xAfter, xBefore);
    }

    void damengScheduledJobsInitAndModernPane() {
        using namespace quesail;
        struct MockDamengDb final : Database {
            QStringList executed;
            bool returnMissingSchema = true;
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                executed << sql;
                QueryResult res;
                if (returnMissingSchema && sql.contains(QStringLiteral("SYSJOB.SYSJOBS")))
                    res.error = QStringLiteral("第1 行附近出现错误:\n无效的模式名[SYSJOB]");
                return res;
            }
        } db;

        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-jobs-fixture");
        profile.name = QStringLiteral("skylerx-dm8");
        profile.driver = DatabaseKind::Dameng;

        QVERIFY(supportsScheduledJobInit(DatabaseKind::Dameng));
        QVERIFY(!supportsScheduledJobInit(DatabaseKind::Oracle));
        const auto listed = runScheduledJobRequest(db, profile, {ScheduledJobAction::List, {}, {}}, cancellation());
        QVERIFY(listed.uninitialized);
        QCOMPARE(listed.initSql, QStringLiteral("CALL SP_INIT_JOB_SYS(1);"));
        QVERIFY(listed.error.contains(QStringLiteral("SYSJOB")));

        // Real JDBC/native Dameng drivers throw std::runtime_error instead of populating QueryResult.error.
        struct MockThrowingDamengDb final : Database {
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                if (sql.contains(QStringLiteral("SYSJOB.SYSJOBS")))
                    throw std::runtime_error("第1 行附近出现错误:\n无效的模式名[SYSJOB]");
                return {};
            }
        } throwingDb;
        const auto thrownListed = runScheduledJobRequest(throwingDb, profile, {ScheduledJobAction::List, {}, {}}, cancellation());
        QVERIFY(thrownListed.uninitialized);
        QCOMPARE(thrownListed.initSql, QStringLiteral("CALL SP_INIT_JOB_SYS(1);"));
        QVERIFY(thrownListed.error.contains(QStringLiteral("SYSJOB")));

        const ScheduledJobRequest initReq{ScheduledJobAction::Initialize, {}, {}};
        QCOMPARE(scheduledJobSql(DatabaseKind::Dameng, initReq), QStringLiteral("CALL SP_INIT_JOB_SYS(1);"));
        db.executed.clear();
        db.returnMissingSchema = false;
        const auto initialized = runScheduledJobRequest(db, profile, initReq, cancellation());
        QVERIFY(initialized.error.isEmpty());
        QCOMPARE(db.executed, QStringList{QStringLiteral("CALL SP_INIT_JOB_SYS(1)")});

        QueryService service;
        ScheduledJobsPane pane(profile, service, nullptr);
        pane.resize(960, 620);
        pane.show();
        auto *dbIcon = pane.findChild<QLabel *>(QStringLiteral("scheduledJobsDbIcon"));
        QVERIFY(dbIcon && !dbIcon->pixmap().isNull());
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("scheduledJobsFilter")) != nullptr);
        for (const char *btnName : {"newScheduledJob", "editScheduledJob", "toggleScheduledJob",
                                    "removeScheduledJob", "refreshScheduledJobs"}) {
            auto *btn = pane.findChild<QToolButton *>(QString::fromLatin1(btnName));
            QVERIFY2(btn && !btn->icon().isNull(), btnName);
        }
        pane.applyLoadResult(listed);
        auto *initBtn = pane.findChild<QToolButton *>(QStringLiteral("initScheduledJobs"));
        auto *copyBtn = pane.findChild<QToolButton *>(QStringLiteral("copyScheduledJobsInitSql"));
        QVERIFY(initBtn && initBtn->isVisible() && initBtn->isEnabled());
        QVERIFY(copyBtn && copyBtn->isVisible());
    }

    void damengSchemaExportStructureAndData() {
        using namespace quesail;
        struct MockDamengDumpDb final : Database {
            int fetched = 0;
            int closed = 0;
            QStringList ddlItems = {
                QStringLiteral("CREATE TABLE \"Owner\".\"CHILD\" (\"ID\" INT PRIMARY KEY, \"PARENT_ID\" INT, \"NOTE\" VARCHAR(50))"),
                QStringLiteral("CREATE TABLE \"Owner\".\"PARENT\" (\"ID\" INT IDENTITY(1, 1) PRIMARY KEY, \"NAME\" VARCHAR(50), \"CALC_COL\" VARCHAR(50))"),
                QStringLiteral("ALTER TABLE \"Owner\".\"CHILD\" ADD CONSTRAINT \"FK_CHILD_PARENT\" FOREIGN KEY (\"PARENT_ID\") REFERENCES \"Owner\".\"PARENT\"(\"ID\")"),
                QStringLiteral("CREATE OR REPLACE TRIGGER \"Owner\".\"TRG_PARENT\" AFTER INSERT ON \"Owner\".\"PARENT\" BEGIN NULL; END;")
            };
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
                return executeBound(sql, {}, limits, cancel);
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &args, QueryLimits limits,
                                     const Cancellation &) override {
                if (limits.maxRows < 1 || limits.maxRows > 100000 || limits.maxBytes < 128 ||
                    limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576) {
                    throw std::runtime_error("JDBC 结果缓存限制无效");
                }
                QueryResult res;
                if (sql.startsWith(QStringLiteral("SET SCHEMA")))
                    return res;
                if (sql.contains(QStringLiteral("SCHEMA_EXPORT"))) {
                    res.columns = {QStringLiteral("H")};
                    res.rows = {{42}};
                    return res;
                }
                if (sql.contains(QStringLiteral("SET_FILTER")) || sql.contains(QStringLiteral("SET_COUNT")))
                    return res;
                if (sql.contains(QStringLiteral("ADD_TRANSFORM"))) {
                    res.columns = {QStringLiteral("T")};
                    res.rows = {{1}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FETCH_CLOB"))) {
                    res.columns = {QStringLiteral("DDL")};
                    if (fetched < ddlItems.size())
                        res.rows = {{ddlItems.at(fetched++)}};
                    else
                        res.rows = {{QVariant{}}};
                    return res;
                }
                if (sql.contains(QStringLiteral("CLOSE"))) {
                    ++closed;
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TABLES"))) {
                    res.columns = {QStringLiteral("TABLE_NAME")};
                    // Intentionally return child before parent to verify FK topological ordering.
                    res.rows = {{QStringLiteral("CHILD")}, {QStringLiteral("PARENT")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_CONSTRAINTS"))) {
                    res.columns = {QStringLiteral("CHILD"), QStringLiteral("PARENT")};
                    res.rows = {{QStringLiteral("CHILD"), QStringLiteral("PARENT")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLS"))) {
                    res.columns = {QStringLiteral("COLUMN_NAME"), QStringLiteral("DATA_TYPE"),
                                   QStringLiteral("VIRTUAL_COLUMN"), QStringLiteral("HIDDEN_COLUMN")};
                    const QString table = args.value(1).toString();
                    if (table == QStringLiteral("PARENT")) {
                        res.rows = {
                            {QStringLiteral("ID"), QStringLiteral("INT"), QStringLiteral("NO"), QStringLiteral("NO")},
                            {QStringLiteral("NAME"), QStringLiteral("VARCHAR"), QStringLiteral("NO"), QStringLiteral("NO")},
                            {QStringLiteral("CALC_COL"), QStringLiteral("VARCHAR"), QStringLiteral("YES"), QStringLiteral("NO")},
                        };
                    } else {
                        res.rows = {
                            {QStringLiteral("ID"), QStringLiteral("INT"), QStringLiteral("NO"), QStringLiteral("NO")},
                            {QStringLiteral("PARENT_ID"), QStringLiteral("INT"), QStringLiteral("NO"), QStringLiteral("NO")},
                            {QStringLiteral("NOTE"), QStringLiteral("VARCHAR"), QStringLiteral("NO"), QStringLiteral("NO")},
                        };
                    }
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM SYS.SYSCOLUMNS"))) {
                    res.columns = {QStringLiteral("NAME")};
                    if (args.value(1).toString() == QStringLiteral("PARENT"))
                        res.rows = {{QStringLiteral("ID")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM \"Owner\".\"PARENT\""))) {
                    res.columns = {QStringLiteral("ID"), QStringLiteral("NAME")};
                    res.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR")};
                    res.rows = {{1, QStringLiteral("alpha")}, {2, QStringLiteral("beta's")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM \"Owner\".\"CHILD\""))) {
                    res.columns = {QStringLiteral("ID"), QStringLiteral("PARENT_ID"), QStringLiteral("NOTE")};
                    res.columnTypes = {QStringLiteral("INT"), QStringLiteral("INT"), QStringLiteral("VARCHAR")};
                    res.rows = {{10, 1, QStringLiteral("first")}};
                    return res;
                }
                res.error = QStringLiteral("Unexpected SQL: ") + sql;
                return res;
            }
        } db;

        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::Dameng, true, false));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::Dameng, true, true));

        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeDamengSchemaSql(db, QStringLiteral("Owner"), output, {cancellation(), {}}, true);
        QCOMPARE(db.closed, 1);

        const QString sql = QString::fromUtf8(output.data());
        const int createParentPos = sql.indexOf(QStringLiteral("CREATE TABLE \"Owner\".\"PARENT\""));
        const int parentDataPos = sql.indexOf(QStringLiteral("-- Table data: \"Owner\".\"PARENT\""));
        const int childDataPos = sql.indexOf(QStringLiteral("-- Table data: \"Owner\".\"CHILD\""));
        const int deferredPos = sql.indexOf(QStringLiteral("-- Deferred foreign keys and triggers"));
        const int fkPos = sql.indexOf(QStringLiteral("FOREIGN KEY (\"PARENT_ID\")"));
        const int triggerPos = sql.indexOf(QStringLiteral("CREATE OR REPLACE TRIGGER \"Owner\".\"TRG_PARENT\""));
        QVERIFY(createParentPos >= 0);
        QVERIFY(parentDataPos > createParentPos);
        QVERIFY(childDataPos > parentDataPos);
        QVERIFY(deferredPos > childDataPos);
        QVERIFY(fkPos > deferredPos);
        QVERIFY(triggerPos > deferredPos);
        QVERIFY(sql.contains(QStringLiteral("SET IDENTITY_INSERT \"Owner\".\"PARENT\" ON;")));
        QVERIFY(sql.contains(QStringLiteral("SET IDENTITY_INSERT \"Owner\".\"PARENT\" OFF;")));
        QVERIFY(!sql.contains(QStringLiteral("SET IDENTITY_INSERT \"Owner\".\"CHILD\"")));
        QVERIFY(sql.contains(QStringLiteral("INSERT INTO \"Owner\".\"PARENT\" (\"ID\", \"NAME\") VALUES")));
        QVERIFY(!sql.contains(QStringLiteral("INSERT INTO \"Owner\".\"PARENT\" (\"ID\", \"NAME\", \"CALC_COL\")")));
        QVERIFY(sql.contains(QStringLiteral("beta''s")));
        QVERIFY(sql.contains(QStringLiteral("END;\n/")));

        // Verify cancellation aborts cleanly.
        MockDamengDumpDb cancelledDb;
        auto token = cancellation();
        token->store(true);
        QBuffer cancelledOut;
        QVERIFY(cancelledOut.open(QIODevice::WriteOnly));
        QVERIFY_EXCEPTION_THROWN(
            writeDamengSchemaSql(cancelledDb, QStringLiteral("Owner"), cancelledOut, {token, {}}, true),
            std::runtime_error);
        QCOMPARE(cancelledDb.closed, 0);
    }
};

QTEST_MAIN(DesktopTrack1SecurityTest)
#include "desktop_track1_security_test.moc"
