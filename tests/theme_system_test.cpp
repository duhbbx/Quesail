#include "application_settings.hpp"
#include "components.hpp"
#include "connection_dialog.hpp"
#include "data_pane.hpp"
#include "database_action_form.hpp"
#include "dependency_graph_view.hpp"
#include "dictionary_wizard.hpp"
#include "editor.hpp"
#include "er_pane.hpp"
#include "estimated_plan_view.hpp"
#include "export_paths.hpp"
#include "main_window.hpp"
#include "memory_monitor_dialog.hpp"
#include "navigation_pane.hpp"
#include "source_pane.hpp"
#include "sql_ast_view.hpp"
#include "table_object_model.hpp"
#include "table_pane.hpp"
#include "table_task_dialog.hpp"
#include "message_dialog.hpp"
#include "migration_copilot_panel.hpp"
#include "object_dialogs.hpp"
#include "objects_pane.hpp"
#include "popup_surface.hpp"
#include "preferences_widgets.hpp"
#include "ssh_key_dialog.hpp"
#include "query_history_pane.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "result_model.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/debugger.hpp"
#include "quesail/i18n.hpp"
#include "quesail/infra_connection.hpp"
#include "quesail/local_store.hpp"
#include "quesail/migration_task.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/ui_theme.hpp"
#include "ui_i18n_filter.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsView>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyleFactory>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWidgetAction>
#include <QtTest>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace quesail;

class ThemeSystemTest : public QObject {
    Q_OBJECT

private slots:
    void builtinThemesAndResolution();
    void jsonImportExportAndExternalDirectory();
    void widgetAndEditorLiveRefresh();
    void autoTranslatorRetranslatesWidgetsLive();
    void menuBarRetranslatesBackToZhCn();
    void dialogsAndControlsMatchAllFourThemes();
    void preferencesApplyAndLivePreview();
    void paletteSelectPopupAndConnectionDialogDarkTheme();
    void listSpinboxModelHeadersToolbarMenuAndAiPrompt();
    void dialogButtonsAndConnectionI18nWidth();
    void darkControlsAndLayoutGuards();
    void enUsRuntimeNoUntranslatedCjk();
    void instantThemeAndLanguageSwitchDeferredTabsAndDynamicPanes();
    void erPaneAndCanvasFollowAllFourThemes();
    void dictionaryWizardFollowsAllThemesAndEnUs();
    void i18nAndDependencyGraphRegressions();
    void defaultFileDialogDirectoriesAndSaveFilenames();
    void additionalI18nLeaksFixedInEnUs();
    void grantPrivilegesDialogLayoutAndDropdown();
    void reportedPanesHeadersAndTabsTranslatedInEnUs();
    void menuShowRetranslationSkipsRedundantRelayoutAndTranslatesDynamicActions();
    void documentModeTabBarBaseFollowsActiveTheme();
    void reportedI18nLeaksRedisHeadersDiagnosticsAndRollback();
};

#ifndef Q_MOC_RUN

void ThemeSystemTest::builtinThemesAndResolution() {
    resetCustomThemes();
    const auto restore = qScopeGuard([] {
        resetCustomThemes();
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    const QStringList ids = builtinThemeIds();
    QCOMPARE(ids, QStringList({"light", "dark", "light-yellow", "light-green"}));

    const auto themes = availableThemes();
    QCOMPARE(themes.size(), 4);
    QVERIFY(hasTheme(QStringLiteral("light")));
    QVERIFY(hasTheme(QStringLiteral("dark")));
    QVERIFY(hasTheme(QStringLiteral("light-yellow")));
    QVERIFY(hasTheme(QStringLiteral("light-green")));
    QVERIFY(!hasTheme(QStringLiteral("nonexistent-theme")));

    const ThemeSpec lightSpec = themeSpecById(QStringLiteral("light"));
    const ThemeSpec darkSpec = themeSpecById(QStringLiteral("dark"));
    const ThemeSpec yellowSpec = themeSpecById(QStringLiteral("light-yellow"));
    const ThemeSpec greenSpec = themeSpecById(QStringLiteral("light-green"));

    QVERIFY(!lightSpec.isDark);
    QVERIFY(darkSpec.isDark);
    QVERIFY(!yellowSpec.isDark);
    QVERIFY(!greenSpec.isDark);

    QVERIFY(!yellowSpec.colors.bgCanvas.isEmpty());
    QVERIFY(!greenSpec.colors.bgCanvas.isEmpty());
    QVERIFY(yellowSpec.colors.bgCanvas != lightSpec.colors.bgCanvas);
    QVERIFY(greenSpec.colors.bgCanvas != lightSpec.colors.bgCanvas);

    // Unknown ID falls back safely to light
    QCOMPARE(themeSpecById(QStringLiteral("unknown-x")).id, QStringLiteral("light"));

    // Setting normalization and system theme resolution
    QCOMPARE(normalizeThemeSetting(QStringLiteral("DARK")), QStringLiteral("dark"));
    QCOMPARE(normalizeThemeSetting(QStringLiteral("light-yellow")), QStringLiteral("light-yellow"));
    QCOMPARE(normalizeThemeSetting(QStringLiteral("light-green")), QStringLiteral("light-green"));
    QCOMPARE(normalizeThemeSetting(QStringLiteral("auto")), QStringLiteral("system"));
    QCOMPARE(normalizeThemeSetting(QStringLiteral("invalid")), QStringLiteral("light"));

    QCOMPARE(resolveThemeId(QStringLiteral("system"), true), QStringLiteral("dark"));
    QCOMPARE(resolveThemeId(QStringLiteral("system"), false), QStringLiteral("light"));
    QCOMPARE(resolveThemeId(QStringLiteral("light-yellow"), true), QStringLiteral("light-yellow"));
    QCOMPARE(ui::resolveThemeId(QStringLiteral("system"), true), QStringLiteral("dark"));
    QCOMPARE(ui::resolveThemeId(QStringLiteral("system"), false), QStringLiteral("light"));
}

void ThemeSystemTest::jsonImportExportAndExternalDirectory() {
    resetCustomThemes();
    const auto restore = qScopeGuard([] {
        resetCustomThemes();
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    // Export and re-parse round-trip
    const ThemeSpec yellow = themeSpecById(QStringLiteral("light-yellow"));
    const QByteArray exported = exportThemeSpecJson(yellow);
    ThemeSpec reparsed;
    QString err;
    QVERIFY2(parseThemeSpecJson(exported, reparsed, &err), qPrintable(err));
    QCOMPARE(reparsed.id, yellow.id);
    QCOMPARE(reparsed.colors.bgCanvas, yellow.colors.bgCanvas);
    QCOMPARE(reparsed.editor.keyword, yellow.editor.keyword);

    // Partial custom JSON inherits omitted tokens from dark/light baseline
    const QByteArray customJson = QByteArrayLiteral(R"({
        "id": "nord-night",
        "name": "Nord Night",
        "isDark": true,
        "colors": {
            "bgCanvas": "#2e3440",
            "bgSurface": "#3b4252",
            "bgSubtle": "#434c5e",
            "bgHover": "#4c566a",
            "bgSelected": "#434c5e",
            "border": "#4c566a",
            "borderFocus": "#88c0d0",
            "textPrimary": "#eceff4",
            "textSecondary": "#d8dee9",
            "textMuted": "#9aa5b8",
            "accent": "#88c0d0",
            "accentHover": "#81a1c1"
        },
        "editor": {
            "background": "#2e3440",
            "foreground": "#eceff4",
            "currentLineBg": "#3b4252",
            "selectionBg": "#4c566a",
            "gutterBg": "#2e3440",
            "gutterText": "#81a1c1",
            "keyword": "#81a1c1",
            "stringLiteral": "#a3be8c",
            "number": "#b48ead",
            "comment": "#616e88"
        }
    })");
    QString registeredId;
    QVERIFY2(registerCustomThemeJson(customJson, &registeredId, &err), qPrintable(err));
    QCOMPARE(registeredId, QStringLiteral("nord-night"));
    QVERIFY(hasTheme(QStringLiteral("nord-night")));
    const ThemeSpec customSpec = themeSpecById(QStringLiteral("nord-night"));
    QVERIFY(customSpec.isDark);
    QVERIFY(!customSpec.colors.bgToolbar.isEmpty());
    QVERIFY(!customSpec.editor.operatorSymbol.isEmpty());

    // Invalid JSON / invalid ID rejected
    ThemeSpec badSpec;
    QVERIFY(!parseThemeSpecJson(QByteArrayLiteral("{invalid json"), badSpec, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!registerCustomThemeJson(QByteArrayLiteral(R"({"id":"Bad ID!","name":"Bad","isDark":false,"colors":{},"editor":{}})"), nullptr, &err));

    // External themes directory loading (skips theme-schema.json)
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QFile schemaFile(QDir(tempDir.path()).filePath(QStringLiteral("theme-schema.json")));
    QVERIFY(schemaFile.open(QIODevice::WriteOnly));
    schemaFile.write("{}");
    schemaFile.close();

    QFile extTheme(QDir(tempDir.path()).filePath(QStringLiteral("ocean-breeze.json")));
    QVERIFY(extTheme.open(QIODevice::WriteOnly));
    extTheme.write(R"({
        "id": "ocean-breeze",
        "name": "Ocean Breeze",
        "isDark": false,
        "colors": {
            "bgCanvas": "#f2f8fb",
            "bgSurface": "#ffffff",
            "bgSubtle": "#e5f1f6",
            "bgHover": "#d6eaf3",
            "bgSelected": "#c6e2ee",
            "border": "#b5d5e3",
            "borderFocus": "#1c7aa8",
            "textPrimary": "#153243",
            "textSecondary": "#3e6277",
            "textMuted": "#6d8c9e",
            "accent": "#1c7aa8",
            "accentHover": "#155f84"
        },
        "editor": {
            "background": "#ffffff",
            "foreground": "#153243",
            "currentLineBg": "#eef7fb",
            "selectionBg": "#bae1f2",
            "gutterBg": "#f2f8fb",
            "gutterText": "#6d8c9e",
            "keyword": "#0f5c8a",
            "stringLiteral": "#1d7a64",
            "number": "#a15826",
            "comment": "#7592a2"
        }
    })");
    extTheme.close();

    resetCustomThemes();
    QCOMPARE(loadExternalThemesFromDirectory(tempDir.path(), &err), 1);
    QVERIFY(hasTheme(QStringLiteral("ocean-breeze")));
}

void ThemeSystemTest::widgetAndEditorLiveRefresh() {
    const auto restore = qScopeGuard([] {
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    QMainWindow window;
    QDialog prefDialog(&window);
    SqlEditor editor(&window);
    editor.setPlainText(QStringLiteral("SELECT id, 'ok' FROM demo_users WHERE id = 42; -- comment"));
    SqlReadOnlyView readOnly(&window);
    readOnly.setSourceSql(QStringLiteral("CREATE TABLE demo_users (id INT PRIMARY KEY);"));

    for (const QString &themeId : builtinThemeIds()) {
        const ThemeSpec spec = themeSpecById(themeId);
        ui::setCurrentThemeId(themeId);
        ui::applyTheme(&window, spec);
        ui::applyPreferencesTheme(prefDialog);
        editor.refreshTheme();
        readOnly.refreshTheme();

        QVERIFY(window.styleSheet().isEmpty());
        QVERIFY(qApp->styleSheet().contains(spec.colors.bgCanvas, Qt::CaseInsensitive));
        QVERIFY(prefDialog.styleSheet().contains(spec.colors.bgCanvas, Qt::CaseInsensitive));
        QCOMPARE(editor.palette().color(QPalette::Base), QColor(spec.editor.background));
        QCOMPARE(readOnly.palette().color(QPalette::Base), QColor(spec.editor.background));
    }
}

void ThemeSystemTest::autoTranslatorRetranslatesWidgetsLive() {
    resetCustomTranslations();
    setCurrentUiLanguage(UiLanguage::ZhCn);
    const auto restore = qScopeGuard([] {
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
    });

    ui::installUiAutoTranslator(qApp);

    const QByteArray customEn = QByteArrayLiteral(R"({
        "导出": "Export",
        "取消": "Cancel",
        "查询": "Query",
        "常规": "General",
        "请输入关键词": "Enter keyword",
        "连接": "Connection",
        "类型": "Type",
        "经典浅色": "Classic Light",
        "经典深色": "Classic Dark"
    })");
    const QByteArray customTw = QByteArrayLiteral(R"({
        "导出": "匯出",
        "取消": "取消",
        "查询": "查詢",
        "常规": "常規",
        "请输入关键词": "請輸入關鍵字",
        "连接": "連線",
        "类型": "類型",
        "经典浅色": "經典淺色",
        "经典深色": "經典深色"
    })");
    QString err;
    QVERIFY2(loadCustomTranslationsForLanguage(UiLanguage::EnUs, customEn, QStringLiteral("__global__"), &err),
             qPrintable(err));
    QVERIFY2(loadCustomTranslationsForLanguage(UiLanguage::ZhTw, customTw, QStringLiteral("__global__"), &err),
             qPrintable(err));

    QDialog dialog;
    dialog.setWindowTitle(QStringLiteral("查询"));
    auto *label = new QLabel(QStringLiteral("连接"), &dialog);
    auto *btn = new QPushButton(QStringLiteral("导出"), &dialog);
    auto *check = new QCheckBox(QStringLiteral("取消"), &dialog);
    auto *group = new QGroupBox(QStringLiteral("常规"), &dialog);
    auto *edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(QStringLiteral("请输入关键词"));
    edit->setText(QStringLiteral("中文用户输入不能被改写"));

    auto *combo = new QComboBox(&dialog);
    combo->addItem(QStringLiteral("经典浅色"), QStringLiteral("light"));
    combo->addItem(QStringLiteral("经典深色"), QStringLiteral("dark"));

    auto *tabs = new QTabWidget(&dialog);
    tabs->addTab(new QWidget(tabs), QStringLiteral("常规"));
    tabs->addTab(new QWidget(tabs), QStringLiteral("连接"));

    auto *table = new QTableWidget(1, 2, &dialog);
    table->setHorizontalHeaderLabels({QStringLiteral("连接"), QStringLiteral("类型")});
    table->setItem(0, 0, new QTableWidgetItem(QStringLiteral("测试用户表行数据")));

    QMenu menu(QStringLiteral("查询"), &dialog);
    QAction *act = menu.addAction(QStringLiteral("导出"));

    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::retranslateWidgetTree(&dialog);
    ui::retranslateWidgetTree(&menu);

    QCOMPARE(dialog.windowTitle(), QStringLiteral("Query"));
    QCOMPARE(label->text(), QStringLiteral("Connection"));
    QCOMPARE(btn->text(), QStringLiteral("Export"));
    QCOMPARE(check->text(), QStringLiteral("Cancel"));
    QCOMPARE(group->title(), QStringLiteral("General"));
    QCOMPARE(edit->placeholderText(), QStringLiteral("Enter keyword"));
    QCOMPARE(edit->text(), QStringLiteral("中文用户输入不能被改写"));
    QCOMPARE(combo->itemText(0), QStringLiteral("Classic Light"));
    QCOMPARE(combo->itemData(0).toString(), QStringLiteral("light"));
    QCOMPARE(combo->itemText(1), QStringLiteral("Classic Dark"));
    QCOMPARE(tabs->tabText(0), QStringLiteral("General"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("Connection"));
    QCOMPARE(table->horizontalHeaderItem(0)->text(), QStringLiteral("Connection"));
    QCOMPARE(table->horizontalHeaderItem(1)->text(), QStringLiteral("Type"));
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("测试用户表行数据"));
    QCOMPARE(menu.title(), QStringLiteral("Query"));
    QCOMPARE(act->text(), QStringLiteral("Export"));

    setCurrentUiLanguage(UiLanguage::ZhTw);
    ui::retranslateWidgetTree(&dialog);
    ui::retranslateWidgetTree(&menu);
    QCOMPARE(btn->text(), QStringLiteral("匯出"));
    QCOMPARE(edit->placeholderText(), QStringLiteral("請輸入關鍵字"));
    QCOMPARE(table->horizontalHeaderItem(1)->text(), QStringLiteral("類型"));
    QCOMPARE(edit->text(), QStringLiteral("中文用户输入不能被改写"));

    setCurrentUiLanguage(UiLanguage::ZhCn);
    ui::retranslateWidgetTree(&dialog);
    ui::retranslateWidgetTree(&menu);
    QCOMPARE(dialog.windowTitle(), QStringLiteral("查询"));
    QCOMPARE(btn->text(), QStringLiteral("导出"));
    QCOMPARE(edit->placeholderText(), QStringLiteral("请输入关键词"));
    QCOMPARE(table->horizontalHeaderItem(0)->text(), QStringLiteral("连接"));
    QCOMPARE(menu.title(), QStringLiteral("查询"));
}

void ThemeSystemTest::menuBarRetranslatesBackToZhCn() {
    setCurrentUiLanguage(UiLanguage::ZhCn);
    const auto restore = qScopeGuard([] { setCurrentUiLanguage(UiLanguage::ZhCn); });

    QMainWindow window;
    auto addTop = [&](const QString &key) {
        QMenu *m = window.menuBar()->addMenu(quesail::trText(key));
        m->menuAction()->setProperty("i18nKey", key);
        return m;
    };
    QMenu *fileMenu = addTop(QStringLiteral("文件"));
    QAction *newConn = ui::addIconAction(*fileMenu, ui::QuickActionIcon::Connection, QStringLiteral("新建连接"));
    QMenu *viewMenu = addTop(QStringLiteral("视图"));
    QMenu *themeSub = ui::addIconMenu(*viewMenu, ui::QuickActionIcon::Settings, QStringLiteral("界面主题"));
    QAction *sysTheme = ui::addIconAction(*themeSub, ui::QuickActionIcon::Settings, QStringLiteral("跟随系统"));

    // Switch through EnUs -> ZhTw -> JaJp -> back to ZhCn
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::retranslateWidgetTree(&window);
    QCOMPARE(fileMenu->title(), QStringLiteral("File"));
    QCOMPARE(fileMenu->menuAction()->text(), QStringLiteral("File"));
    QCOMPARE(viewMenu->title(), QStringLiteral("View"));
    QCOMPARE(newConn->text(), QStringLiteral("New Connection"));
    QVERIFY(!themeSub->title().isEmpty());

    setCurrentUiLanguage(UiLanguage::ZhTw);
    ui::retranslateWidgetTree(&window);
    QCOMPARE(fileMenu->title(), QStringLiteral("檔案"));
    QCOMPARE(viewMenu->title(), QStringLiteral("檢視"));
    QCOMPARE(themeSub->title(), QStringLiteral("介面主題"));

    setCurrentUiLanguage(UiLanguage::JaJp);
    ui::retranslateWidgetTree(&window);
    QCOMPARE(fileMenu->title(), QStringLiteral("ファイル"));
    QCOMPARE(viewMenu->title(), QStringLiteral("表示"));

    // Critically, switching back to Simplified Chinese restores every menu bar title cleanly
    setCurrentUiLanguage(UiLanguage::ZhCn);
    ui::retranslateWidgetTree(&window);
    QCOMPARE(fileMenu->title(), QStringLiteral("文件"));
    QCOMPARE(fileMenu->menuAction()->text(), QStringLiteral("文件"));
    QCOMPARE(viewMenu->title(), QStringLiteral("视图"));
    QCOMPARE(viewMenu->menuAction()->text(), QStringLiteral("视图"));
    QCOMPARE(newConn->text(), QStringLiteral("新建连接"));
    QCOMPARE(themeSub->title(), QStringLiteral("界面主题"));
    QCOMPARE(sysTheme->text(), QStringLiteral("跟随系统"));
}

void ThemeSystemTest::dialogsAndControlsMatchAllFourThemes() {
    const auto restore = qScopeGuard([] { ui::setCurrentThemeId(QStringLiteral("light")); });

    QMainWindow window;
    for (const QString &themeId : builtinThemeIds()) {
        const ThemeSpec spec = themeSpecById(themeId);
        ui::setCurrentThemeId(themeId);
        ui::applyTheme(&window, spec);

        QVERIFY(qApp->styleSheet().contains(QStringLiteral("QTableCornerButton::section")));
        QVERIFY(qApp->styleSheet().contains(QStringLiteral("QHeaderView {")));
        QVERIFY(qApp->styleSheet().contains(QStringLiteral("QScrollBar:horizontal")));

        ui::MessageDialog msg(QMessageBox::Warning, QStringLiteral("警告"), QStringLiteral("内容"),
                              QMessageBox::Ok, &window);
        QVERIFY((msg.styleSheet() + qApp->styleSheet()).contains(spec.colors.bgSurface, Qt::CaseInsensitive) &&
                (msg.styleSheet() + qApp->styleSheet()).contains(spec.colors.textPrimary, Qt::CaseInsensitive));

        ui::DatabaseErrorDialog errDlg(&window);
        QVERIFY(errDlg.styleSheet().contains(spec.colors.bgSurface, Qt::CaseInsensitive));
        QVERIFY(errDlg.styleSheet().contains(spec.colors.accent, Qt::CaseInsensitive));

        ui::Dialog actionDlg(&window);
        ui::databaseActionForm::layout(actionDlg, QStringLiteral("详情"), QStringLiteral("目标"), "database");
        QVERIFY(actionDlg.styleSheet().contains(spec.colors.bgCanvas, Qt::CaseInsensitive));
        QVERIFY(actionDlg.styleSheet().contains(spec.colors.bgSurface, Qt::CaseInsensitive));

        ui::ContextSelect picker(&window);
        picker.showPopup();
        QVERIFY(picker.findChild<QFrame *>(QStringLiteral("contextPickerPopup"))
                    ->styleSheet()
                    .contains(spec.colors.bgSurface, Qt::CaseInsensitive));
        picker.hidePopup();

        QCOMPARE(ui::popupFillColor(), spec.colors.bgSurface);
        QCOMPARE(ui::popupBorderColor(), spec.colors.border);
    }
}

void ThemeSystemTest::preferencesApplyAndLivePreview() {
    const auto restore = qScopeGuard([] {
        ui::setCurrentThemeId(QStringLiteral("light"));
        setCurrentUiLanguage(UiLanguage::ZhCn);
    });

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString dbPath = QDir(tempDir.path()).filePath(QStringLiteral("prefs.sqlite"));

    ApplicationSettings initial;
    initial.themeMode = QStringLiteral("light");
    initial.uiLanguage = QStringLiteral("zh_CN");

    ApplicationSettingsEditor editor(nullptr, dbPath, initial);
    QString previewTheme;
    QString previewLang;
    int applyCount = 0;
    ApplicationSettings lastApplied;

    editor.setLiveAppearancePreviewCallback([&](const QString &t, const QString &l) {
        previewTheme = t;
        previewLang = l;
        ui::setCurrentThemeId(ui::resolveThemeId(t));
        setCurrentUiLanguage(uiLanguageFromKey(l));
    });
    editor.setApplySettingsCallback([&](const ApplicationSettings &saved) {
        ++applyCount;
        lastApplied = saved;
    });

    QTimer::singleShot(30, qApp, [&] {
        auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dlg) return;
        const auto closeDlg = qScopeGuard([dlg] { if (dlg && dlg->isVisible()) dlg->reject(); });
        auto *themeCombo = dlg->findChild<QComboBox *>(QStringLiteral("settingsThemeMode"));
        auto *langCombo = dlg->findChild<QComboBox *>(QStringLiteral("settingsUiLanguage"));
        auto *applyBtn = dlg->findChild<QPushButton *>(QStringLiteral("settingsApplyButton"));
        auto *btnBox = dlg->findChild<QDialogButtonBox *>();
        QVERIFY(themeCombo != nullptr);
        QVERIFY(langCombo != nullptr);
        QVERIFY(applyBtn != nullptr);
        QVERIFY(btnBox != nullptr);

        // Hover preview via highlighted() signal before selecting
        const int greenIdx = themeCombo->findData(QStringLiteral("light-green"));
        QVERIFY(greenIdx >= 0);
        emit themeCombo->highlighted(greenIdx);
        QTRY_COMPARE(ui::currentThemeId(), QStringLiteral("light-green"));

        // Commit dark + English via Apply without closing dialog
        const int darkIdx = themeCombo->findData(QStringLiteral("dark"));
        const int enIdx = langCombo->findData(QStringLiteral("en_US"));
        QVERIFY(darkIdx >= 0);
        QVERIFY(enIdx >= 0);
        themeCombo->setCurrentIndex(darkIdx);
        langCombo->setCurrentIndex(enIdx);
        QCOMPARE(ui::currentThemeId(), QStringLiteral("dark"));
        QCOMPARE(currentUiLanguage(), UiLanguage::EnUs);

        applyBtn->click();
        QVERIFY(dlg->isVisible());
        QCOMPARE(applyCount, 1);
        QCOMPARE(lastApplied.themeMode, QStringLiteral("dark"));
        QCOMPARE(lastApplied.uiLanguage, QStringLiteral("en_US"));

        // Further unapplied preview followed by Cancel reverts back to Apply-committed dark + en_US
        const int yellowIdx = themeCombo->findData(QStringLiteral("light-yellow"));
        QVERIFY(yellowIdx >= 0);
        themeCombo->setCurrentIndex(yellowIdx);
        QCOMPARE(ui::currentThemeId(), QStringLiteral("light-yellow"));

        dlg->reject();
    });

    const bool accepted = editor.open(sql::compiler::Dialect::SQLite, {}, 0, {});
    QVERIFY(!accepted);
    QCOMPARE(applyCount, 1);
    QCOMPARE(ui::currentThemeId(), QStringLiteral("dark"));
    QCOMPARE(currentUiLanguage(), UiLanguage::EnUs);
    QCOMPARE(editor.settings().themeMode, QStringLiteral("dark"));
    QCOMPARE(editor.settings().uiLanguage, QStringLiteral("en_US"));
}

void ThemeSystemTest::paletteSelectPopupAndConnectionDialogDarkTheme() {
    const auto restore = qScopeGuard([] {
        ui::setCurrentThemeId(QStringLiteral("light"));
        QMainWindow resetWin;
        ui::applyTheme(&resetWin);
    });

    QMainWindow win;
    ui::setCurrentThemeId(QStringLiteral("dark"));
    ui::applyTheme(&win);

    const auto darkSpec = activeThemeSpec();
    const QPalette appPal = qApp->palette();
    QVERIFY(appPal.color(QPalette::Active, QPalette::Base).lightness() < 80);
    QVERIFY(appPal.color(QPalette::Active, QPalette::AlternateBase).lightness() < 80);
    QCOMPARE(appPal.color(QPalette::Active, QPalette::Window).name(), QColor(darkSpec.colors.bgCanvas).name());
    QCOMPARE(appPal.color(QPalette::Active, QPalette::Base).name(), QColor(darkSpec.colors.bgSurface).name());
    QCOMPARE(appPal.color(QPalette::Inactive, QPalette::Highlight).name(), QColor(darkSpec.colors.bgSelected).name());
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("QTreeView")));
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("alternate-background-color")));
    QVERIFY(qApp->styleSheet().contains(QStringLiteral(":selected:!active")));

    // bindThemeRefresh live update for visible widgets and auto-pruning on destroy.
    int calls = 0;
    { QWidget owned; owned.show(); ui::bindThemeRefresh(&owned, [&calls] { ++calls; }); QCOMPARE(calls, 1); ui::notifyThemeRefreshes(); QCOMPARE(calls, 2); }
    ui::notifyThemeRefreshes();
    QCOMPARE(calls, 2);

    // Select popup must stay opaque and render cleanly in dark theme.
    QWidget host;
    auto *select = new ui::Select(&host);
    select->addItem(QStringLiteral("item-a"));
    select->addItem(QStringLiteral("item-b"));
    host.show();
    QCoreApplication::processEvents();
    select->showPopup();
    QCoreApplication::processEvents();
    if (auto *popup = select->view() ? select->view()->window() : nullptr; popup && popup != &host) {
        QCOMPARE(popup->windowOpacity(), 1.0);
    }
    select->hidePopup();

    // ConnectionDialog must use active dark theme tokens instead of hardcoded light CSS,
    // and live-update when notifyThemeRefreshes() fires.
    QueryService service;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::PostgreSQL;
    ConnectionDialog dlg(profile, false, {}, service, nullptr, true, false);
    QVERIFY(!dlg.styleSheet().contains(QStringLiteral("#f1f6fa"), Qt::CaseInsensitive));
    QVERIFY(dlg.styleSheet().contains(darkSpec.colors.bgCanvas, Qt::CaseInsensitive));
    QVERIFY(dlg.styleSheet().contains(darkSpec.colors.bgSurface, Qt::CaseInsensitive));

    ui::setCurrentThemeId(QStringLiteral("light-green"));
    ui::applyTheme(&win);
    ui::notifyThemeRefreshes();
    dlg.show();
    QCoreApplication::processEvents();
    QVERIFY(dlg.styleSheet().contains(activeThemeSpec().colors.bgCanvas, Qt::CaseInsensitive));
}

void ThemeSystemTest::listSpinboxModelHeadersToolbarMenuAndAiPrompt() {
    const auto restore = qScopeGuard([] {
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::retranslateAllTopLevelWidgets();
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    setCurrentUiLanguage(UiLanguage::ZhCn);
    QDialog dlg;
    auto *layout = new QVBoxLayout(&dlg);

    auto *list = new QListWidget(&dlg);
    list->addItem(QStringLiteral("关系型数据库"));
    layout->addWidget(list);

    auto *spin = new QSpinBox(&dlg);
    spin->setSuffix(QStringLiteral(" 分钟"));
    layout->addWidget(spin);

    auto *stdModel = new QStandardItemModel(1, 2, &dlg);
    stdModel->setHorizontalHeaderLabels({QStringLiteral("账号"), QStringLiteral("类型")});
    auto *tableView = new QTableView(&dlg);
    tableView->setModel(stdModel);
    layout->addWidget(tableView);

    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::retranslateWidgetTree(&dlg);

    QCOMPARE(list->item(0)->text(), QStringLiteral("Relational Databases"));
    QCOMPARE(spin->suffix(), QStringLiteral(" minutes"));
    QCOMPARE(stdModel->horizontalHeaderItem(0)->text(), QStringLiteral("Account"));
    QCOMPARE(stdModel->horizontalHeaderItem(1)->text(), QStringLiteral("Type"));

    setCurrentUiLanguage(UiLanguage::ZhCn);
    ui::retranslateWidgetTree(&dlg);
    QCOMPARE(list->item(0)->text(), QStringLiteral("关系型数据库"));
    QCOMPARE(spin->suffix(), QStringLiteral(" 分钟"));
    QCOMPARE(stdModel->horizontalHeaderItem(0)->text(), QStringLiteral("账号"));
    QCOMPARE(stdModel->horizontalHeaderItem(1)->text(), QStringLiteral("类型"));

    // ToolbarMenu sizing + opaque dark surface rendering.
    ui::setCurrentThemeId(QStringLiteral("dark"));
    QWidget host;
    ui::applyTheme(&host);
    auto *anchor = new ui::Button(QStringLiteral("Model"), QStringLiteral("openModels"), &host);
    auto *menu = ui::attachToolbarMenu(anchor);
    menu->addAction(QStringLiteral("New ER Model"));
    menu->addAction(QStringLiteral("Open ER Model"));
    menu->addAction(QStringLiteral("Import from Database"));
    host.show();
    menu->popup(host.mapToGlobal(QPoint(0, 30)));
    QCoreApplication::processEvents();
    QVERIFY(menu->width() >= menu->sizeHint().width());
    QVERIFY(menu->width() >= 160);
    const QImage menuShot = menu->grab().toImage();
    QCOMPARE(menuShot.pixelColor(menuShot.width() / 2, menuShot.height() / 2).alpha(), 255);
    menu->close();

    // AI system prompt must carry active UI language directive when provided.
    const QJsonArray msgs = aiAssistantMessages(
        QJsonObject{{"question", "help"}, {"uiLanguage", "en_US"}, {"uiLanguageName", "English"}}, false);
    QVERIFY(!msgs.isEmpty());
    const QString sysContent = msgs.first().toObject().value(QStringLiteral("content")).toString();
    QVERIFY(sysContent.contains(QStringLiteral("English (en_US)")));
}

void ThemeSystemTest::dialogButtonsAndConnectionI18nWidth() {
    const auto restore = qScopeGuard([] {
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::setCurrentThemeId(QStringLiteral("dark"));

    // MessageDialog standard + custom buttons must stay in English after retranslateWidgetTree().
    ui::MessageDialog msg(QMessageBox::Question,
                          QStringLiteral("保存 SQL 草稿"),
                          QStringLiteral("“t1”的 SQL 有未保存修改。关闭前是否保存到文件？"),
                          QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (auto *discard = msg.button(QMessageBox::Discard)) {
        const QString text = trText(QStringLiteral("不保存并关闭"));
        discard->setProperty("_qI18nKey", QStringLiteral("不保存并关闭"));
        discard->setProperty("_qI18nOut", text);
        discard->setProperty("_qI18nTouched", true);
        discard->setText(text);
    }
    msg.show();
    ui::retranslateWidgetTree(&msg);
    QCoreApplication::processEvents();
    QCOMPARE(msg.button(QMessageBox::Save)->text(), trText(QStringLiteral("保存")));
    QCOMPARE(msg.button(QMessageBox::Discard)->text(), trText(QStringLiteral("不保存并关闭")));
    QCOMPARE(msg.button(QMessageBox::Cancel)->text(), trText(QStringLiteral("取消")));
    msg.close();

    // ConnectionDialog: category list widens to avoid ellipsis truncation, and provider/status/title translate.
    QueryService service;
    ConnectionProfile profile;
    ConnectionDialog picker(profile, false, {}, service, nullptr, true, false);
    picker.show();
    QCoreApplication::processEvents();
    auto *categories = picker.findChild<QListWidget *>(QStringLiteral("connectionCategories"));
    QVERIFY(categories);
    QVERIFY(categories->width() > 164);
    int longestText = 0;
    for (int i = 0; i < categories->count(); ++i)
        longestText = qMax(longestText, categories->fontMetrics().horizontalAdvance(categories->item(i)->text()));
    QVERIFY(categories->viewport()->width() >= longestText);

    if (auto *pgCard = picker.findChild<QToolButton *>(QStringLiteral("choose_polardb_postgres"))) {
        pgCard->setChecked(true);
        auto *selection = picker.findChild<QLabel *>(QStringLiteral("connectionTypeSelection"));
        QVERIFY(selection);
        QVERIFY(!selection->toolTip().contains(QStringLiteral("基于 PostgreSQL 兼容内核")));
        QVERIFY(selection->toolTip().contains(QStringLiteral("PostgreSQL"), Qt::CaseInsensitive));
    }
    picker.close();

    ConnectionProfile redisProfile;
    redisProfile.driver = DatabaseKind::Redis;
    ConnectionDialog redisDlg(redisProfile, false, {}, service, nullptr, false, false);
    redisDlg.show();
    QCoreApplication::processEvents();
    const auto titleLabels = redisDlg.findChildren<QLabel *>(QStringLiteral("connectionTitle"));
    QVERIFY(!titleLabels.isEmpty());
    QLabel *titleLabel = titleLabels.last();
    QVERIFY(titleLabel->text().contains(QStringLiteral("New Connection")));
    QVERIFY(titleLabel->text().contains(QStringLiteral("Redis")));
    QVERIFY(!titleLabel->text().contains(QStringLiteral("新建连接")));
    auto *driverStatus = redisDlg.findChild<QLabel *>(QStringLiteral("driverStatus"));
    QVERIFY(driverStatus);
    QVERIFY(!driverStatus->text().contains(QStringLiteral("适配器已编译")));
    QVERIFY(!driverStatus->text().contains(QStringLiteral("此构建未包含适配器")));
    redisDlg.close();
}

void ThemeSystemTest::darkControlsAndLayoutGuards() {
    const auto restore = qScopeGuard([] {
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });
    if (!dynamic_cast<ui::ChromeStyle *>(qApp->style()))
        qApp->setStyle(new ui::ChromeStyle);
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::setCurrentThemeId(QStringLiteral("dark"));

    QWidget host;
    host.resize(260, 200);
    auto *hostLayout = new QVBoxLayout(&host);
    auto *cb = new ui::CheckBox(QStringLiteral("Case Sensitive"), &host);
    auto *rb = new ui::RadioButton(QStringLiteral("Mode"), &host);
    auto *tree = new QTreeWidget(&host);
    tree->setHeaderHidden(true);
    auto *rootItem = new QTreeWidgetItem(tree, {QStringLiteral("schema")});
    new QTreeWidgetItem(rootItem, {QStringLiteral("child")});
    hostLayout->addWidget(cb);
    hostLayout->addWidget(rb);
    hostLayout->addWidget(tree, 1);
    ui::applyTheme(&host, activeThemeSpec());
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("QCheckBox::indicator")));
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("QRadioButton::indicator")));
    host.show();
    QCoreApplication::processEvents();

    const QImage cbImg = cb->grab().toImage();
    int cbBright = 0;
    for (int y = 0; y < cbImg.height(); ++y) {
        for (int x = 0; x < qMin(26, cbImg.width()); ++x) {
            if (cbImg.pixelColor(x, y).lightness() >= 120)
                ++cbBright;
        }
    }
    QVERIFY2(cbBright >= 8, "Dark-mode QCheckBox indicator border must be visibly brighter than dark background");

    const QRect itemRect = tree->visualItemRect(rootItem);
    const QImage treeImg = tree->viewport()->grab().toImage();
    int chevronBright = 0;
    const int branchMaxX = qMin(treeImg.width(), qMax(18, itemRect.left()));
    for (int y = qMax(0, itemRect.top()); y < qMin(treeImg.height(), itemRect.bottom() + 1); ++y) {
        for (int x = 0; x < branchMaxX; ++x) {
            if (treeImg.pixelColor(x, y).lightness() >= 140)
                ++chevronBright;
        }
    }
    QVERIFY2(chevronBright >= 6, "Dark-mode QTreeWidget branch chevron must be visibly rendered in bright foreground color");
    host.close();

    // QueryPane resultHeader must keep compact fixed height and Format SQL button must translate.
    QVector<ConnectionProfile> profiles;
    ConnectionProfile p;
    p.id = QStringLiteral("p1");
    p.name = QStringLiteral("TestSql");
    p.driver = DatabaseKind::SQLServer;
    profiles << p;
    QueryPane pane(profiles, quesail::WorkspaceTabKind::Query);
    pane.setSafetyReviewPending(false);
    pane.resize(1680, 760);
    pane.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    auto *resultArea = pane.findChild<QWidget *>(QStringLiteral("queryResultArea"));
    auto *resultHeader = pane.findChild<QWidget *>(QStringLiteral("resultHeader"));
    QVERIFY(resultArea && resultHeader);
    QVERIFY(resultArea->height() >= 300);
    QVERIFY2(resultHeader->height() <= 60,
             qPrintable(QStringLiteral("Unexpected tall resultHeader height: %1").arg(resultHeader->height())));
    auto *formatBtn = pane.findChild<QToolButton *>(QStringLiteral("formatQuery"));
    QVERIFY(formatBtn);
    QCOMPARE(formatBtn->text(), QStringLiteral("Format SQL"));
    auto *checkStatusLbl = pane.findChild<QLabel *>(QStringLiteral("sqlCheckStatus"));
    QVERIFY(checkStatusLbl);
    QVERIFY2(checkStatusLbl->maximumWidth() > 180 && checkStatusLbl->maximumWidth() <= 460,
             qPrintable(QStringLiteral("Unexpected sqlCheckStatus maxWidth: %1").arg(checkStatusLbl->maximumWidth())));
    QueryResult errRes;
    errRes.error = QStringLiteral("Access denied");
    const QString errSummary = QueryPane::resultSummary(errRes);
    QVERIFY(errSummary.startsWith(QStringLiteral("Execution failed:")));
    QVERIFY(errSummary.contains(QStringLiteral("Access denied")));
    pane.close();

    // Live LayoutRequest & WindowTitleChange interception after show().
    ui::installUiAutoTranslator(qApp);
    QDialog liveDlg;
    auto *liveLayout = new QVBoxLayout(&liveDlg);
    auto *liveStatus = new QLabel(QStringLiteral("准备就绪"), &liveDlg);
    auto *dataLbl = new QLabel(QStringLiteral("我的生产库"), &liveDlg);
    dataLbl->setProperty("i18nSkip", true);
    liveLayout->addWidget(liveStatus);
    liveLayout->addWidget(dataLbl);
    liveDlg.show();
    QCoreApplication::processEvents();
    liveDlg.setWindowTitle(QStringLiteral("编辑数据库 · QuesailDemo"));
    liveStatus->setText(QStringLiteral("读取选项失败，可手动填写。\n选项过多，请直接输入名称"));
    dataLbl->setText(QStringLiteral("级联删除数据库"));
    QCoreApplication::processEvents();
    QCOMPARE(liveDlg.windowTitle(), QStringLiteral("Edit Database · QuesailDemo"));
    QCOMPARE(liveStatus->text(),
             QStringLiteral("Failed to read options. You can enter them manually.\nToo many options; please enter the name directly"));
    QCOMPARE(dataLbl->text(), QStringLiteral("级联删除数据库"));
    liveDlg.close();

    // Dark-mode item-view checkable indicator (QTableWidget / QTreeWidget / QListWidget).
    QTableWidget checkTable(1, 1);
    checkTable.resize(200, 80);
    auto *checkItem = new QTableWidgetItem;
    checkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
    checkItem->setCheckState(Qt::Checked);
    checkTable.setItem(0, 0, checkItem);
    ui::applyTheme(&checkTable, activeThemeSpec());
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("QTableWidget::indicator:checked")));
    checkTable.show();
    QCoreApplication::processEvents();
    const QRect cellRect = checkTable.visualItemRect(checkItem);
    const QImage tableImg = checkTable.viewport()->grab().toImage();
    int checkedBright = 0;
    const int maxX = qMin(tableImg.width(), cellRect.left() + 36);
    const int maxY = qMin(tableImg.height(), cellRect.bottom() + 1);
    for (int y = qMax(0, cellRect.top()); y < maxY; ++y) {
        for (int x = qMax(0, cellRect.left()); x < maxX; ++x) {
            if (tableImg.pixelColor(x, y).lightness() >= 120)
                ++checkedBright;
        }
    }
    QVERIFY2(checkedBright >= 20, "Dark-mode checked item-view indicator must render visibly bright");
    checkTable.close();

    // MigrationCopilotPanel uses theme card styling (no hardcoded #f8fafc) and translates stage/context.
    MigrationCopilotPanel copilot;
    copilot.setCurrentStage(QStringLiteral("S4 对象与策略"), QString{});
    copilot.show();
    QCoreApplication::processEvents();
    auto *ctrlCard = copilot.findChild<QFrame *>(QStringLiteral("copilotControlCard"));
    QVERIFY(ctrlCard);
    QVERIFY(!ctrlCard->styleSheet().contains(QStringLiteral("#f8fafc"), Qt::CaseInsensitive));
    QVERIFY(!ctrlCard->styleSheet().contains(QStringLiteral("#e2e8f0"), Qt::CaseInsensitive));
    auto *stageBadge = copilot.findChild<QLabel *>(QStringLiteral("copilotStageBadge"));
    QVERIFY(stageBadge);
    for (const QChar ch : stageBadge->text()) {
        QVERIFY2(!(ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF),
                 qPrintable(stageBadge->text()));
    }
    copilot.close();

    // Global QTabBar rule strips light native background in dark mode.
    QVERIFY(qApp->styleSheet().contains(QStringLiteral("QTabBar { background:transparent; border:0; }")));

    // ObjectDetailsDialog translates "对象类型" and "摘要说明" values (e.g. "类型", "表类型 (TVP)").
    CatalogNode typeNode;
    typeNode.kind = QStringLiteral("type");
    typeNode.object = QStringLiteral("OrderItemList");
    typeNode.name = QStringLiteral("OrderItemList");
    ui::ObjectDetailsDialog detailsDlg(p, typeNode, nullptr);
    CatalogObjectDetails details;
    details.properties << qMakePair(QStringLiteral("对象类型"), QStringLiteral("类型"))
                       << qMakePair(QStringLiteral("摘要说明"), QStringLiteral("表类型 (TVP)"));
    detailsDlg.showDetails(details);
    auto *detailsTable = detailsDlg.findChild<QTableView *>();
    QVERIFY(detailsTable && detailsTable->model());
    bool foundType = false, foundTvp = false;
    for (int r = 0; r < detailsTable->model()->rowCount(); ++r) {
        const QString val = detailsTable->model()->index(r, 1).data().toString();
        if (val == QStringLiteral("Type")) foundType = true;
        if (val == QStringLiteral("Table Type (TVP)")) foundTvp = true;
    }
    QVERIFY2(foundType, "ObjectDetailsDialog must translate 对象类型 -> Type");
    QVERIFY2(foundTvp, "ObjectDetailsDialog must translate 摘要说明 -> Table Type (TVP)");

    // ConnectionDialog under EnUs must keep default clientTextEncoding empty on Test/Save (SQL Server & MySQL).
    QueryService qs;
    ConnectionProfile sqlSrvProf;
    sqlSrvProf.driver = DatabaseKind::SQLServer;
    sqlSrvProf.host = QStringLiteral("127.0.0.1");
    sqlSrvProf.port = 1433;
    sqlSrvProf.user = QStringLiteral("sa");
    ConnectionDialog sqlSrvDlg(sqlSrvProf, true, {}, qs, nullptr, false, false);
    sqlSrvDlg.show();
    QCoreApplication::processEvents();
    const ConnectionProfile outSqlSrv = sqlSrvDlg.profile();
    QCOMPARE(outSqlSrv.advanced.clientTextEncoding, QString());
    quesail::validateConnectionOptions(outSqlSrv);
    sqlSrvDlg.close();

    ConnectionProfile mysqlProf;
    mysqlProf.driver = DatabaseKind::MySQL;
    mysqlProf.host = QStringLiteral("127.0.0.1");
    mysqlProf.port = 3306;
    mysqlProf.user = QStringLiteral("root");
    ConnectionDialog mysqlDlg(mysqlProf, true, {}, qs, nullptr, false, false);
    mysqlDlg.show();
    QCoreApplication::processEvents();
    const ConnectionProfile outMysql = mysqlDlg.profile();
    QCOMPARE(outMysql.advanced.clientTextEncoding, QString());
    quesail::validateConnectionOptions(outMysql);
    mysqlDlg.close();
}

namespace {

bool hasCjkChar(const QString &text) {
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if (u >= 0x4E00 && u <= 0x9FFF)
            return true;
    }
    return false;
}

bool isAllowedNativeLanguageText(const QString &text) {
    const QString t = text.trimmed();
    return t == QStringLiteral("简体中文")
        || t == QStringLiteral("繁體中文")
        || t == QStringLiteral("日本語")
        || t == QStringLiteral("한국어");
}

void collectCjkViolations(QWidget *root, const QString &scope, QStringList &violations) {
    if (!root)
        return;

    QSet<const void *> seen;
    auto record = [&](const QObject *obj, const QString &prop, const QString &text) {
        if (!obj || text.trimmed().isEmpty() || obj->property("i18nSkip").toBool())
            return;
        if (isAllowedNativeLanguageText(text))
            return;
        if (hasCjkChar(text)) {
            violations.append(QStringLiteral("[%1] %2(%3).%4 = %5")
                                  .arg(scope,
                                       QString::fromLatin1(obj->metaObject()->className()),
                                       obj->objectName(),
                                       prop,
                                       text));
        }
    };

    QList<QWidget *> widgets = root->findChildren<QWidget *>();
    widgets.prepend(root);
    for (QWidget *w : widgets) {
        if (!w || w->property("i18nSkip").toBool())
            continue;
        if (w == root || w->isWindow())
            record(w, QStringLiteral("windowTitle"), w->windowTitle());
        if (auto *btn = qobject_cast<QAbstractButton *>(w)) {
            record(w, QStringLiteral("text"), btn->text());
            record(w, QStringLiteral("toolTip"), btn->toolTip());
        } else if (auto *lbl = qobject_cast<QLabel *>(w)) {
            record(w, QStringLiteral("text"), lbl->text());
            record(w, QStringLiteral("toolTip"), lbl->toolTip());
        } else if (auto *grp = qobject_cast<QGroupBox *>(w)) {
            record(w, QStringLiteral("title"), grp->title());
        } else if (auto *tabs = qobject_cast<QTabBar *>(w)) {
            for (int i = 0; i < tabs->count(); ++i) {
                record(w, QStringLiteral("tabText[%1]").arg(i), tabs->tabText(i));
                record(w, QStringLiteral("tabToolTip[%1]").arg(i), tabs->tabToolTip(i));
            }
        } else if (auto *combo = qobject_cast<QComboBox *>(w)) {
            for (int i = 0; i < combo->count(); ++i)
                record(w, QStringLiteral("itemText[%1]").arg(i), combo->itemText(i));
        } else if (auto *tree = qobject_cast<QTreeWidget *>(w)) {
            if (auto *hdr = tree->headerItem()) {
                for (int col = 0; col < tree->columnCount(); ++col)
                    record(w, QStringLiteral("header[%1]").arg(col), hdr->text(col));
            }
        } else if (auto *tbl = qobject_cast<QTableWidget *>(w)) {
            for (int col = 0; col < tbl->columnCount(); ++col) {
                if (auto *hdr = tbl->horizontalHeaderItem(col))
                    record(w, QStringLiteral("hHeader[%1]").arg(col), hdr->text());
            }
        } else if (auto *le = qobject_cast<QLineEdit *>(w)) {
            record(w, QStringLiteral("placeholderText"), le->placeholderText());
        } else if (auto *te = qobject_cast<QTextEdit *>(w)) {
            record(w, QStringLiteral("placeholderText"), te->placeholderText());
        } else if (auto *pte = qobject_cast<QPlainTextEdit *>(w)) {
            record(w, QStringLiteral("placeholderText"), pte->placeholderText());
        }
    }

    for (QAction *act : root->findChildren<QAction *>()) {
        if (!act || act->isSeparator() || seen.contains(act))
            continue;
        seen.insert(act);
        record(act, QStringLiteral("text"), act->text());
        record(act, QStringLiteral("toolTip"), act->toolTip());
    }
    for (QMenu *menu : root->findChildren<QMenu *>()) {
        if (!menu || seen.contains(menu))
            continue;
        seen.insert(menu);
        record(menu, QStringLiteral("title"), menu->title());
    }
}

} // namespace

void ThemeSystemTest::enUsRuntimeNoUntranslatedCjk() {
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    const auto restore = qScopeGuard([] {
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
    });

    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    ApplicationSettings enPrefs;
    enPrefs.uiLanguage = QStringLiteral("en_US");
    saveApplicationSettings(localStorePath(tmpDir.path()), enPrefs);

    QStringList violations;

    // MainWindow constructor reads saved preferences (default zh_CN); switch live to EnUs afterwards.
    MainWindow mainWindow(tmpDir.path(), nullptr, nullptr, false);
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::retranslateWidgetTree(&mainWindow);
    mainWindow.show();
    QCoreApplication::processEvents();
    collectCjkViolations(&mainWindow, QStringLiteral("MainWindow"), violations);
    mainWindow.close();

    QueryService qs;
    ConnectionProfile pgProf;
    pgProf.driver = DatabaseKind::PostgreSQL;
    pgProf.host = QStringLiteral("127.0.0.1");
    pgProf.port = 5432;
    pgProf.user = QStringLiteral("postgres");
    ConnectionDialog connDlg(pgProf, true, {}, qs, nullptr, false, false);
    connDlg.show();
    QCoreApplication::processEvents();
    collectCjkViolations(&connDlg, QStringLiteral("ConnectionDialog"), violations);
    connDlg.close();

    MigrationCopilotPanel copilot;
    copilot.setCurrentStage(QStringLiteral("S4 对象与策略"), QString{});
    copilot.show();
    QCoreApplication::processEvents();
    collectCjkViolations(&copilot, QStringLiteral("MigrationCopilotPanel"), violations);
    copilot.close();

    ui::MessageDialog msgDlg(QMessageBox::Information,
                             QStringLiteral("断开会话"),
                             QStringLiteral("断开此连接的所有活跃会话？未提交的 SQL 事务会回滚，查询文本、目录缓存和本地编辑草稿会保留。"),
                             QMessageBox::Ok);
    msgDlg.show();
    QCoreApplication::processEvents();
    collectCjkViolations(&msgDlg, QStringLiteral("MessageDialog"), violations);
    msgDlg.close();

    // Verify SqlReadOnlyView mode buttons, TablePane column buttons, TableTaskDialog dictionary prompt, and data generation rules under en_US.
    auto *readonlyPreview = new SqlReadOnlyView;
    readonlyPreview->setDatabaseKind(DatabaseKind::PostgreSQL);
    readonlyPreview->setSourceSql(QStringLiteral("SELECT 1;"));
    QScopedPointer<QWidget> previewPanel(readonlyPreview->withActions());
    previewPanel->show();
    QCoreApplication::processEvents();
    QVERIFY(previewPanel->findChild<QToolButton *>(QStringLiteral("sqlPreviewSetDefaultMode")) == nullptr);
    auto *rawBtn = previewPanel->findChild<QToolButton *>(QStringLiteral("sqlPreviewRawMode"));
    auto *formatBtn = previewPanel->findChild<QToolButton *>(QStringLiteral("formatSqlPreview"));
    QVERIFY(rawBtn && formatBtn);
    QVERIFY(!hasCjkChar(rawBtn->text()));
    QVERIFY(!hasCjkChar(formatBtn->text()));
    QVERIFY(formatBtn->text().contains(QStringLiteral("Format")));
    collectCjkViolations(previewPanel.data(), QStringLiteral("SqlReadOnlyView"), violations);
    previewPanel->close();

    CatalogNode newTableNode;
    newTableNode.kind = QStringLiteral("table");
    newTableNode.schema = QStringLiteral("sales");
    TablePane newTablePane(pgProf, newTableNode, false);
    newTablePane.show();
    QCoreApplication::processEvents();
    QVERIFY(newTablePane.add->text().contains(QStringLiteral("Column")));
    QVERIFY(newTablePane.remove->text().contains(QStringLiteral("Column")));
    collectCjkViolations(&newTablePane, QStringLiteral("TablePane"), violations);
    newTablePane.close();

    TableTask dictTask;
    dictTask.action = TableAction::Dictionary;
    dictTask.node.kind = QStringLiteral("table");
    dictTask.node.database = QStringLiteral("shop");
    TableTaskDialog dictDlg(pgProf, dictTask, qs);
    dictDlg.show();
    QCoreApplication::processEvents();
    auto *taskPreview = dictDlg.findChild<SqlReadOnlyView *>();
    QVERIFY(taskPreview);
    QVERIFY(taskPreview->toPlainText().contains(QStringLiteral("Please select a specific table or device")));
    QVERIFY(!hasCjkChar(taskPreview->toPlainText()));
    collectCjkViolations(&dictDlg, QStringLiteral("TableTaskDialog"), violations);
    dictDlg.close();

    for (const QString &ruleLabel : generationRuleLabels())
        QVERIFY(!hasCjkChar(trText(ruleLabel)));
    for (const char *distKey : {"均匀", "偏低", "偏高", "钟形"})
        QVERIFY(!hasCjkChar(trText(QString::fromUtf8(distKey))));
    QVERIFY(!hasCjkChar(trText(QStringLiteral(" 未知字符集按 UTF-8 估算。"))));
    QVERIFY(!hasCjkChar(trText(QStringLiteral("\n按生成样本和常见行、索引开销估算。事务日志、压缩和实际空页另计。"))));

    if (!violations.isEmpty()) {
        qWarning().noquote() << QStringLiteral("Runtime en_US CJK leak audit found %1 violation(s):")
                                    .arg(violations.size());
        for (const QString &v : violations)
            qWarning().noquote() << " " << v;
    }
    QVERIFY2(violations.isEmpty(),
             qPrintable(QStringLiteral("Found %1 untranslated CJK widget/action item(s) under en_US")
                            .arg(violations.size())));
}

void ThemeSystemTest::instantThemeAndLanguageSwitchDeferredTabsAndDynamicPanes() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    resetCustomThemes();
    preloadUiLanguage(UiLanguage::EnUs);
    preloadUiLanguage(UiLanguage::JaJp);

    const auto restore = qScopeGuard([] {
        resetCustomThemes();
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    MainWindow mainWindow(tmpDir.path(), nullptr, nullptr, false);
    auto *tabs = mainWindow.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);
    QVERIFY(tabs->property("_quesailLazyRetranslateTabs").toBool());

    QueryService qs;
    ConnectionProfile pgProf;
    pgProf.id = QStringLiteral("prof-1");
    pgProf.name = QStringLiteral("Demo");
    pgProf.driver = DatabaseKind::PostgreSQL;

    CatalogNode tableNode;
    tableNode.kind = QStringLiteral("table");
    tableNode.database = QStringLiteral("postgres");
    tableNode.schema = QStringLiteral("public");
    tableNode.object = QStringLiteral("orders");
    tableNode.name = QStringLiteral("orders");

    auto *dataPane = new DataPane(pgProf, tableNode, qs, [pgProf] { return pgProf; });
    auto *objectsPane = new ObjectsPane;
    auto *queryPane = new QueryPane({pgProf}, quesail::WorkspaceTabKind::Query);

    const int dataIdx = tabs->addTab(dataPane, dataPane->tabTitle());
    const int objIdx = tabs->addTab(objectsPane, trText(QStringLiteral("对象")));
    const int queryIdx = tabs->addTab(queryPane, trText(QStringLiteral("查询 2")));
    Q_UNUSED(dataIdx);
    Q_UNUSED(objIdx);
    tabs->setCurrentIndex(queryIdx);
    mainWindow.show();
    QCoreApplication::processEvents();

    QElapsedTimer langTimer;
    langTimer.start();
    auto *enAct = mainWindow.findChild<QAction *>(QStringLiteral("menuEnglishUi"));
    QVERIFY(enAct);
    enAct->trigger();
    const qint64 enSwitchMs = langTimer.elapsed();

    // Active tab (`queryPane`) and tab bar titles update immediately; inactive tabs (`dataPane`, `objectsPane`)
    // remain deferred until activated.
    QCOMPARE(tabs->tabText(objIdx), trText(QStringLiteral("对象"), UiLanguage::EnUs));
    QVERIFY(tabs->tabText(dataIdx).contains(trText(QStringLiteral("数据"), UiLanguage::EnUs)));
    QCOMPARE(queryPane->resultTabs->tabText(0), trText(QStringLiteral("数据"), UiLanguage::EnUs));
    QVERIFY(dataPane->property("_qI18nGen").toULongLong() != ui::currentI18nGeneration());
    QVERIFY(objectsPane->property("_qI18nGen").toULongLong() != ui::currentI18nGeneration());

    // Activating each deferred tab triggers instant lazy retranslation and dynamic LanguageChange updates.
    tabs->setCurrentWidget(dataPane);
    QCoreApplication::processEvents();
    auto *filterCol = dataPane->findChild<QComboBox *>(QStringLiteral("dataFilterColumn"));
    auto *sortCol = dataPane->findChild<QComboBox *>(QStringLiteral("dataSortColumn"));
    QVERIFY(filterCol && sortCol);
    QCOMPARE(filterCol->itemText(0), trText(QStringLiteral("筛选字段"), UiLanguage::EnUs));
    QCOMPARE(sortCol->itemText(0), trText(QStringLiteral("按主键排序"), UiLanguage::EnUs));
    QCOMPARE(dataPane->property("_qI18nGen").toULongLong(), ui::currentI18nGeneration());

    tabs->setCurrentWidget(objectsPane);
    QCoreApplication::processEvents();
    auto *defView = objectsPane->findChild<SqlReadOnlyView *>(QStringLiteral("objectDefinitionPreview"));
    QVERIFY(defView);
    QCOMPARE(defView->placeholderText(), trText(QStringLiteral("选择对象查看定义"), UiLanguage::EnUs));
    QCOMPARE(objectsPane->property("_qI18nGen").toULongLong(), ui::currentI18nGeneration());

    // Switch through JaJp and back to ZhCn, verifying full round-trip and measuring timing.
    auto *jaAct = mainWindow.findChild<QAction *>(QStringLiteral("menuLang_ja_JP"));
    auto *zhAct = mainWindow.findChild<QAction *>(QStringLiteral("menuLang_zh_CN"));
    QVERIFY(jaAct && zhAct);
    langTimer.restart();
    jaAct->trigger();
    const qint64 jaSwitchMs = langTimer.elapsed();

    langTimer.restart();
    zhAct->trigger();
    const qint64 zhSwitchMs = langTimer.elapsed();
    tabs->setCurrentWidget(dataPane);
    QCoreApplication::processEvents();
    QCOMPARE(filterCol->itemText(0), QStringLiteral("筛选字段"));
    QCOMPARE(sortCol->itemText(0), QStringLiteral("按主键排序"));
    QCOMPARE(dataPane->tabTitle(), QStringLiteral("orders · 数据"));

    // Theme switching across light -> dark -> light-yellow -> light-green -> light + deferred tab sync.
    const QString initialCss = qApp->styleSheet();
    ui::applyTheme(&mainWindow); // Identical theme key deduplication must keep existing stylesheet untouched.
    QVERIFY(mainWindow.styleSheet().isEmpty());
    QCOMPARE(qApp->styleSheet(), initialCss);

    tabs->setCurrentWidget(objectsPane);
    QCoreApplication::processEvents();

    auto *darkAct = mainWindow.findChild<QAction *>(QStringLiteral("menuDarkTheme"));
    QVERIFY(darkAct);
    QElapsedTimer themeTimer;
    themeTimer.start();
    darkAct->trigger();
    const qint64 darkSwitchMs = themeTimer.elapsed();
    QCOMPARE(mainWindow.property("quesailThemeId").toString(), QStringLiteral("dark"));
    const quint64 activeDarkGen = objectsPane->property("_quesailThemeGen").toULongLong();
    QVERIFY(activeDarkGen > 0);
    QVERIFY(queryPane->property("_quesailThemeGen").toULongLong() != activeDarkGen);

    tabs->setCurrentWidget(queryPane);
    QCoreApplication::processEvents();
    QCOMPARE(queryPane->property("_quesailThemeGen").toULongLong(), activeDarkGen);
    QCOMPARE(queryPane->editor->palette().color(QPalette::Base),
             QColor(themeSpecById(QStringLiteral("dark")).editor.background));

    themeTimer.restart();
    for (const QString &themeId :
         {QStringLiteral("light-yellow"), QStringLiteral("light-green"), QStringLiteral("light")}) {
        auto *act = mainWindow.findChild<QAction *>(QStringLiteral("menuTheme_") + themeId);
        QVERIFY(act);
        act->trigger();
    }
    const qint64 multiThemeMs = themeTimer.elapsed();
    QCOMPARE(mainWindow.property("quesailThemeId").toString(), QStringLiteral("light"));

    qInfo().noquote() << QStringLiteral(
        "Instant switch benchmarks (ms): en_US=%1, ja_JP=%2, zh_CN=%3, dark=%4, 3xThemeCycle=%5")
                             .arg(enSwitchMs)
                             .arg(jaSwitchMs)
                             .arg(zhSwitchMs)
                             .arg(darkSwitchMs)
                             .arg(multiThemeMs);

    mainWindow.close();
}

void ThemeSystemTest::erPaneAndCanvasFollowAllFourThemes() {
    const auto restore = qScopeGuard([] {
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ErPane pane(dir.path());
    pane.resize(1100, 720);

    quesail::er::Project project;
    project.driver = DatabaseKind::PostgreSQL;
    project.database = QStringLiteral("shop");

    quesail::er::Entity users;
    users.id = 1;
    users.table.node.kind = QStringLiteral("table");
    users.table.node.schema = QStringLiteral("sales");
    users.table.node.object = users.table.node.name = QStringLiteral("users");
    TableColumn pkCol;
    pkCol.name = QStringLiteral("id");
    pkCol.type = QStringLiteral("bigint");
    pkCol.primaryKey = 1;
    TableColumn nameCol;
    nameCol.name = QStringLiteral("email");
    nameCol.type = QStringLiteral("text");
    users.table.columns = {pkCol, nameCol};

    quesail::er::Entity summary;
    summary.id = 2;
    summary.table.node.kind = QStringLiteral("view");
    summary.table.node.schema = QStringLiteral("sales");
    summary.table.node.object = summary.table.node.name = QStringLiteral("v_user_summary");
    TableColumn cntCol;
    cntCol.name = QStringLiteral("total_count");
    cntCol.type = QStringLiteral("bigint");
    summary.table.columns = {cntCol};

    project.entities = {users, summary};
    pane.useProject(std::move(project));
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    auto *erToolbar = pane.findChild<QWidget *>(QStringLiteral("erToolbar"));
    auto *erViewToolbar = pane.findChild<QWidget *>(QStringLiteral("erViewToolbar"));
    auto *canvas = pane.findChild<QWidget *>(QStringLiteral("erCanvas"));
    QVERIFY(erToolbar && erToolbar->styleSheet().isEmpty());
    QVERIFY(erViewToolbar);
    QVERIFY(canvas);

    const QRgb lightSurfaceRgb = QColor(themeSpecById(QStringLiteral("light")).colors.bgSurface).rgb();
    const auto imageContainsRgb = [](const QImage &img, QRgb target) {
        for (int y = 0; y < img.height(); ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                if (line[x] == target)
                    return true;
            }
        }
        return false;
    };

    for (const QString &themeId :
         {QStringLiteral("dark"), QStringLiteral("light"),
          QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        ui::setCurrentThemeId(themeId);
        const ThemeSpec spec = themeSpecById(themeId);
        ui::applyTheme(&pane, spec);
        QCoreApplication::processEvents();

        const QImage grab = canvas->grab().toImage().convertToFormat(QImage::Format_ARGB32);
        QVERIFY(!grab.isNull());
        QCOMPARE(grab.pixelColor(2, 2).name(), QColor(spec.colors.bgCanvas).name());
        QVERIFY(imageContainsRgb(grab, QColor(spec.colors.bgSurface).rgb()));
        if (spec.isDark) {
            QVERIFY(!imageContainsRgb(grab, lightSurfaceRgb));
        }
    }
    pane.close();
}

void ThemeSystemTest::dictionaryWizardFollowsAllThemesAndEnUs() {
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    const auto restore = qScopeGuard([] {
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const ThemeSpec darkSpec = themeSpecById(QStringLiteral("dark"));
    ui::setCurrentThemeId(QStringLiteral("dark"));
    setCurrentUiLanguage(UiLanguage::EnUs);

    QWidget host;
    ui::applyTheme(&host, darkSpec);
    ConnectionProfile pgProf;
    pgProf.id = QStringLiteral("dict-pg");
    pgProf.name = QStringLiteral("PG Demo");
    pgProf.driver = DatabaseKind::PostgreSQL;
    pgProf.database = QStringLiteral("shop");
    ConnectionProfile dmProf;
    dmProf.id = QStringLiteral("dict-dm");
    dmProf.name = QStringLiteral("DM Demo");
    dmProf.driver = DatabaseKind::Dameng;
    QVector<ConnectionProfile> allProfiles{pgProf, dmProf};
    const std::initializer_list<std::pair<const char *, DatabaseKind>> excluded{
        {"Redis Demo", DatabaseKind::Redis},
        {"Valkey Demo", DatabaseKind::Valkey},
        {"SSH Demo", DatabaseKind::Ssh},
        {"RabbitMQ Demo", DatabaseKind::RabbitMq},
        {"Kafka Demo", DatabaseKind::Kafka},
        {"RocketMQ Demo", DatabaseKind::RocketMq},
        {"Pulsar Demo", DatabaseKind::Pulsar},
        {"NATS Demo", DatabaseKind::Nats},
        {"MQTT Demo", DatabaseKind::Mqtt},
        {"Artemis Demo", DatabaseKind::Artemis},
        {"SQS Demo", DatabaseKind::Sqs},
        {"ServiceBus Demo", DatabaseKind::ServiceBus},
        {"PubSub Demo", DatabaseKind::PubSub},
    };
    int excludedIdx = 0;
    for (const auto &[label, kind] : excluded) {
        ConnectionProfile p;
        p.id = QStringLiteral("dict-ex-%1").arg(++excludedIdx);
        p.name = QString::fromUtf8(label);
        p.driver = kind;
        allProfiles.push_back(std::move(p));
    }
    CatalogNode schemaNode;
    schemaNode.kind = QStringLiteral("schema");
    schemaNode.database = QStringLiteral("shop");
    schemaNode.schema = QStringLiteral("sales");

    ui::showDictionaryWizard(
        &host, allProfiles, pgProf.id, schemaNode, localStorePath(dir.path()),
        [&](const QString &id, const CatalogNode &) -> std::optional<ConnectionProfile> {
            for (const auto &p : allProfiles)
                if (p.id == id) return p;
            return {};
        },
        [](const QString &) -> QVector<CatalogNode> { return {}; });

    auto *wizard = host.findChild<QDialog *>(QStringLiteral("databaseDictionary"));
    QVERIFY(wizard);
    auto *scopeTree = wizard->findChild<QTreeWidget *>(QStringLiteral("dictionaryScopeTree"));
    QVERIFY(scopeTree && scopeTree->topLevelItemCount() == 1);
    auto *connRoot = scopeTree->topLevelItem(0);
    QStringList visibleConnections;
    for (int i = 0; i < connRoot->childCount(); ++i)
        visibleConnections << connRoot->child(i)->text(0);
    QCOMPARE(visibleConnections, QStringList({QStringLiteral("PG Demo"), QStringLiteral("DM Demo")}));
    auto *status = wizard->findChild<QLabel *>(QStringLiteral("dictionaryStatus"));
    QVERIFY(status);
    QVERIFY(status->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    QVERIFY(status->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard));
    ui::applyTheme(wizard, darkSpec);
    QVERIFY(QTest::qWaitForWindowExposed(wizard));
    QCoreApplication::processEvents();

    auto *header = wizard->findChild<QWidget *>(QStringLiteral("dictionaryHeader"));
    auto *footer = wizard->findChild<QWidget *>(QStringLiteral("dictionaryFooter"));
    auto *inspector = wizard->findChild<QWidget *>(QStringLiteral("dictionaryInspector"));
    auto *zoomBar = wizard->findChild<QWidget *>(QStringLiteral("dictionaryZoomBar"));
    auto *paper = wizard->findChild<QGraphicsView *>(QStringLiteral("dictionaryPaperPreview"));
    QVERIFY(header && footer && inspector && zoomBar && paper);
    for (QWidget *section : {header, footer, inspector, zoomBar}) {
        QVERIFY(!section->autoFillBackground());
        QVERIFY(section->styleSheet().isEmpty());
    }
    for (int i = 0; i < 5; ++i) {
        auto *tile = wizard->findChild<QToolButton *>(QStringLiteral("dictionaryTheme%1").arg(i));
        QVERIFY(tile);
        QVERIFY(tile->property("dictionaryThemeTile").toBool());
        QVERIFY(tile->styleSheet().isEmpty());
    }

    QCOMPARE(header->grab().toImage().pixelColor(4, 4).name(), QColor(darkSpec.colors.bgPanelHeader).name());
    QCOMPARE(footer->grab().toImage().pixelColor(4, 4).name(), QColor(darkSpec.colors.bgPanelHeader).name());
    QCOMPARE(inspector->grab().toImage().pixelColor(4, 4).name(), QColor(darkSpec.colors.bgSubtle).name());
    QCOMPARE(paper->backgroundBrush().color().name(), QColor(darkSpec.colors.bgCanvas).name());

    bool foundStepText = false;
    for (auto *lbl : wizard->findChildren<QLabel *>()) {
        if (lbl->text().contains(QStringLiteral("1 / 5")) && lbl->text().contains(QStringLiteral("Scope")))
            foundStepText = true;
    }
    QVERIFY(foundStepText);

    QStringList violations;
    collectCjkViolations(wizard, QStringLiteral("DictionaryWizard"), violations);
    if (!violations.isEmpty()) {
        for (const QString &v : violations)
            qWarning().noquote() << " " << v;
    }
    QVERIFY(violations.isEmpty());

    for (const QString &themeId :
         {QStringLiteral("light"), QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        ui::setCurrentThemeId(themeId);
        const ThemeSpec spec = themeSpecById(themeId);
        ui::applyTheme(wizard, spec);
        QCoreApplication::processEvents();
        QCOMPARE(paper->backgroundBrush().color().name(), QColor(spec.colors.bgCanvas).name());
    }

    wizard->close();
}

void ThemeSystemTest::i18nAndDependencyGraphRegressions() {
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    const auto restore = qScopeGuard([] {
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    const ThemeSpec darkSpec = themeSpecById(QStringLiteral("dark"));
    const ThemeSpec lightSpec = themeSpecById(QStringLiteral("light"));
    ui::setCurrentThemeId(QStringLiteral("dark"));
    setCurrentUiLanguage(UiLanguage::EnUs);

    // 1. Standard text-edit context menu actions localize under en_US regardless of OS locale.
    SqlEditor sqlEditor;
    sqlEditor.setPlainText(QStringLiteral("SELECT 1;"));
    sqlEditor.selectAll();
    std::unique_ptr<QMenu> stdMenu(sqlEditor.createStandardContextMenu());
    QVERIFY(stdMenu);
    ui::setTextMenuIcons(*stdMenu);
    int localizedStdCount = 0;
    for (QAction *act : stdMenu->actions()) {
        if (!act || act->isSeparator())
            continue;
        QVERIFY2(!hasCjkChar(act->text()), qPrintable(act->text()));
        if (act->objectName() == QLatin1String("edit-copy")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Copy")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("edit-delete")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Delete")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("edit-undo")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Undo")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("edit-redo")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Redo")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("edit-cut")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Cut")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("edit-paste")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Paste")));
            ++localizedStdCount;
        } else if (act->objectName() == QLatin1String("select-all") ||
                   act->objectName() == QLatin1String("edit-select-all")) {
            QVERIFY(act->text().startsWith(QStringLiteral("Select All")));
            ++localizedStdCount;
        }
    }
    QVERIFY(localizedStdCount >= 6);

    // 2. SourcePane translates "<type> Name" label and updates live on LanguageChange.
    ConnectionProfile sqlServerProf;
    sqlServerProf.id = QStringLiteral("reg-mssql");
    sqlServerProf.name = QStringLiteral("MSSQL Demo");
    sqlServerProf.driver = DatabaseKind::SQLServer;
    CatalogNode seqNode;
    seqNode.kind = QStringLiteral("sequence");
    seqNode.database = QStringLiteral("QuesailDemo");
    seqNode.schema = QStringLiteral("sales");
    seqNode.object = QStringLiteral("shipment_number_seq");
    seqNode.name = QStringLiteral("shipment_number_seq");
    SourcePane seqPane(sqlServerProf, seqNode, true);
    seqPane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&seqPane));
    QCoreApplication::processEvents();
    auto *nameLbl = seqPane.findChild<QLabel *>(QStringLiteral("sourceNameLabel"));
    QVERIFY(nameLbl);
    QCOMPARE(nameLbl->text(), QStringLiteral("Sequence Name"));
    QStringList seqViolations;
    collectCjkViolations(&seqPane, QStringLiteral("SourcePaneSequence"), seqViolations);
    QVERIFY2(seqViolations.isEmpty(), qPrintable(seqViolations.join(QLatin1Char('\n'))));
    setCurrentUiLanguage(UiLanguage::ZhCn);
    ui::retranslateWidgetTree(&seqPane);
    QCoreApplication::processEvents();
    QCOMPARE(nameLbl->text(), QStringLiteral("序列名称"));
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::retranslateWidgetTree(&seqPane);
    QCoreApplication::processEvents();
    QCOMPARE(nameLbl->text(), QStringLiteral("Sequence Name"));
    seqPane.close();

    // 3. ObjectDetailsDialog translates properties ("是" -> "Yes"), dependency type ("表" -> "Table"),
    //    dependency notice ("来自数据库元数据"), and DependencyGraphView canvas follows theme palette.
    CatalogNode trigNode;
    trigNode.kind = QStringLiteral("trigger");
    trigNode.database = QStringLiteral("QuesailDemo");
    trigNode.schema = QStringLiteral("sales");
    trigNode.object = QStringLiteral("trg_order_items_audit");
    trigNode.name = QStringLiteral("trg_order_items_audit");
    trigNode.key = QStringLiteral("order_items");
    ui::ObjectDetailsDialog trigDlg(sqlServerProf, trigNode, nullptr);
    trigDlg.requestDependencies = [](bool, const QString &) { return true; };
    ui::applyTheme(&trigDlg, darkSpec);
    trigDlg.show();
    QVERIFY(QTest::qWaitForWindowExposed(&trigDlg));

    CatalogObjectDetails trigDetails;
    trigDetails.properties << qMakePair(QStringLiteral("对象类型"), QStringLiteral("触发器"))
                           << qMakePair(QStringLiteral("启用"), QStringLiteral("是"))
                           << qMakePair(QStringLiteral("所属表"), QStringLiteral("sales.order_items"));
    trigDlg.showDetails(trigDetails);

    trigDlg.showSection(QStringLiteral("dependencies"));
    CatalogDependencyResult depRes;
    depRes.metadata = true;
    CatalogDependencyObject depTable;
    depTable.kind = QStringLiteral("table");
    depTable.database = QStringLiteral("QuesailDemo");
    depTable.schema = QStringLiteral("sales");
    depTable.object = QStringLiteral("order_items");
    CatalogDependencyObject anchorObj;
    anchorObj.kind = QStringLiteral("trigger");
    anchorObj.database = QStringLiteral("QuesailDemo");
    anchorObj.schema = QStringLiteral("sales");
    anchorObj.object = QStringLiteral("trg_order_items_audit");
    anchorObj.container = QStringLiteral("order_items");
    depRes.edges << CatalogDependencyEdge{anchorObj, depTable};
    trigDlg.showDependencies(depRes);
    QCoreApplication::processEvents();

    auto *propsGrid = trigDlg.findChild<QTableView *>(QStringLiteral("objectPropertiesGrid"));
    QVERIFY(propsGrid && propsGrid->model());
    bool foundEnabledYes = false;
    for (int r = 0; r < propsGrid->model()->rowCount(); ++r) {
        if (propsGrid->model()->index(r, 1).data().toString() == QStringLiteral("Yes"))
            foundEnabledYes = true;
    }
    QVERIFY2(foundEnabledYes, "ObjectDetailsDialog must translate boolean property value 是 -> Yes");

    auto *depList = trigDlg.findChild<QTreeWidget *>(QStringLiteral("objectDependenciesList"));
    QVERIFY(depList && depList->topLevelItemCount() == 1);
    QCOMPARE(depList->topLevelItem(0)->text(1), QStringLiteral("Table"));
    auto *depStatus = trigDlg.findChild<QLabel *>(QStringLiteral("objectDependenciesStatus"));
    QVERIFY(depStatus);
    QVERIFY(depStatus->text().contains(QStringLiteral("From database metadata")));
    QVERIFY2(!hasCjkChar(depStatus->text()), qPrintable(depStatus->text()));

    trigDlg.showSection(QStringLiteral("graph"));
    QCoreApplication::processEvents();
    auto *graphView = trigDlg.findChild<ui::DependencyGraphView *>(QStringLiteral("dependencyGraphView"));
    QVERIFY(graphView);
    const QImage darkGraphImg = graphView->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    QCOMPARE(darkGraphImg.pixelColor(4, 4).name(), QColor(darkSpec.colors.bgCanvas).name());

    ui::setCurrentThemeId(QStringLiteral("light"));
    ui::applyTheme(&trigDlg, lightSpec);
    QCoreApplication::processEvents();
    const QImage lightGraphImg = graphView->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    QCOMPARE(lightGraphImg.pixelColor(4, 4).name(), QColor(lightSpec.colors.bgCanvas).name());

    QStringList dlgViolations;
    collectCjkViolations(&trigDlg, QStringLiteral("ObjectDetailsTrigger"), dlgViolations);
    QVERIFY2(dlgViolations.isEmpty(), qPrintable(dlgViolations.join(QLatin1Char('\n'))));
    trigDlg.close();

    // 4. DatabaseErrorDialog translates SQL Server read-only error details in QPlainTextEdit.
    ui::DatabaseErrorDialog errDlg(nullptr);
    const QString sqlSrvErr = QStringLiteral("SQL Server 尚未实现可靠的只读会话，请使用服务器只读账号并取消此选项。");
    errDlg.setError(QStringLiteral("生成 SQL 失败"), sqlSrvErr);
    auto *errDetails = errDlg.findChild<QPlainTextEdit *>(QStringLiteral("databaseErrorDetails"));
    QVERIFY(errDetails);
    QVERIFY2(!hasCjkChar(errDetails->toPlainText()), qPrintable(errDetails->toPlainText()));
    QVERIFY2(!hasCjkChar(errDlg.windowTitle()), qPrintable(errDlg.windowTitle()));

    // 5. SSH infra catalog child nodes are translatable and translate cleanly under en_US.
    ConnectionProfile sshProf;
    sshProf.id = QStringLiteral("reg-ssh");
    sshProf.name = QStringLiteral("本机 SSH 演示");
    sshProf.driver = DatabaseKind::Ssh;
    CatalogNode sshConn;
    sshConn.kind = QStringLiteral("connection");
    const CatalogResult sshCatalog = loadInfraCatalog(sshProf, sshConn);
    QCOMPARE(sshCatalog.nodes.size(), 13);
    for (const CatalogNode &child : sshCatalog.nodes) {
        QVERIFY2(NavigationPane::isTranslatableNode(child), qPrintable(child.kind));
        const QString translated = trText(child.name);
        QVERIFY2(!hasCjkChar(translated), qPrintable(translated));
    }
    QVERIFY(!NavigationPane::isTranslatableNode(sshConn));
}

void ThemeSystemTest::defaultFileDialogDirectoriesAndSaveFilenames() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString homePath = QDir::cleanPath(QDir::homePath());
    const QString existingDir = QDir::cleanPath(tempDir.filePath(QStringLiteral("configured-downloads")));
    const QString missingDir = QDir::cleanPath(tempDir.filePath(QStringLiteral("missing-downloads")));
    QVERIFY(QDir().mkpath(existingDir));

    const QVariant prevAppProp = qApp->property("quesailExportDirectory");
    const auto restoreApp = qScopeGuard([prevAppProp] {
        qApp->setProperty("quesailExportDirectory", prevAppProp);
    });
    qApp->setProperty("quesailExportDirectory", QVariant());

    // 1. Existing configured download directory is used for both Open and Save with sanitized default filename.
    QWidget host;
    ui::setExportDirectory(host, existingDir);
    QCOMPARE(ui::exportDirectory(&host), existingDir);
    QCOMPARE(ui::defaultOpenDirectory(&host), existingDir);
    QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("report.sql")),
             QDir(existingDir).filePath(QStringLiteral("report.sql")));
    QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("../sub/bad:name*.sql")),
             QDir(existingDir).filePath(QStringLiteral("bad_name_.sql")));
    QCOMPARE(ui::defaultSaveFilePath(&host, QString()),
             QDir(existingDir).filePath(QStringLiteral("quesail-export")));

    // 2. Missing configured download directory falls back to user home directory (not OS Downloads).
    ui::setExportDirectory(host, missingDir);
    QCOMPARE(ui::exportDirectory(&host), homePath);
    QCOMPARE(ui::defaultOpenDirectory(&host), homePath);
    QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("export.json")),
             QDir(homePath).filePath(QStringLiteral("export.json")));

    // 3. Unset configured directory uses accessible OS downloads, or falls back to home when OS downloads cannot open.
    const QString fakeHome = QDir::cleanPath(tempDir.filePath(QStringLiteral("fake-home")));
    QVERIFY(QDir().mkpath(fakeHome));
    QCOMPARE(ui::resolveDownloadDirectory(QString(), existingDir, false, fakeHome), existingDir);
    QCOMPARE(ui::resolveDownloadDirectory(QString(), missingDir, false, fakeHome), fakeHome);
    QCOMPARE(ui::resolveDownloadDirectory(QString(), missingDir, true, fakeHome), fakeHome);

#ifndef Q_OS_WIN
    if (::geteuid() != 0) {
        const QString lockedDir = QDir::cleanPath(tempDir.filePath(QStringLiteral("locked-downloads")));
        const QString readOnlyDir = QDir::cleanPath(tempDir.filePath(QStringLiteral("readonly-downloads")));
        QVERIFY(QDir().mkpath(lockedDir));
        QVERIFY(QDir().mkpath(readOnlyDir));
        const auto restorePerms = qScopeGuard([&] {
            ::chmod(QFile::encodeName(lockedDir).constData(), 0755);
            ::chmod(QFile::encodeName(readOnlyDir).constData(), 0755);
        });

        // Unreadable / non-traversable directory cannot be opened -> falls back to home for both Open & Save.
        QCOMPARE(::chmod(QFile::encodeName(lockedDir).constData(), 0000), 0);
        ui::setExportDirectory(host, lockedDir);
        QCOMPARE(ui::exportDirectory(&host), homePath);
        QCOMPARE(ui::defaultOpenDirectory(&host), homePath);
        QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("query.sql")),
                 QDir(homePath).filePath(QStringLiteral("query.sql")));
        QCOMPARE(ui::defaultOpenDirectory(&host, lockedDir), homePath);
        QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("query.sql"), lockedDir),
                 QDir(homePath).filePath(QStringLiteral("query.sql")));

        // Read-only directory can still be opened, but Save falls back to home.
        QCOMPARE(::chmod(QFile::encodeName(readOnlyDir).constData(), 0555), 0);
        ui::setExportDirectory(host, readOnlyDir);
        QCOMPARE(ui::defaultOpenDirectory(&host), readOnlyDir);
        QCOMPARE(ui::defaultSaveFilePath(&host, QStringLiteral("query.sql")),
                 QDir(homePath).filePath(QStringLiteral("query.sql")));
    }
#endif

    // 4. Parentless dialogs inherit configured download directory propagated from MainWindow.
    QMainWindow mainWindow;
    ui::setExportDirectory(mainWindow, existingDir);
    QCOMPARE(ui::defaultOpenDirectory(nullptr), existingDir);
    QCOMPARE(ui::defaultSaveFilePath(nullptr, QStringLiteral("backup.sql")),
             QDir(existingDir).filePath(QStringLiteral("backup.sql")));

    // 5. Hidden dot-directories (.ssh) and extensionless private keys (id_ed25519) remain selectable.
    const QString hiddenSshDir = QDir::cleanPath(tempDir.filePath(QStringLiteral(".ssh")));
    QVERIFY(QDir().mkpath(hiddenSshDir));
    const auto writeFixture = [](const QString &path, const QByteArray &data) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), qint64(data.size()));
    };
    const QString edKey = QDir(hiddenSshDir).filePath(QStringLiteral("id_ed25519"));
    const QString customKey = QDir(hiddenSshDir).filePath(QStringLiteral("id_custom"));
    writeFixture(edKey, "-----BEGIN OPENSSH PRIVATE KEY-----\nTESTKEY\n-----END OPENSSH PRIVATE KEY-----\n");
    writeFixture(edKey + QStringLiteral(".pub"),
                 "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAINotARealKeyForTestOnly test@quesail\n");
    writeFixture(customKey, "-----BEGIN OPENSSH PRIVATE KEY-----\nCUSTOM\n-----END OPENSSH PRIVATE KEY-----\n");
    writeFixture(QDir(hiddenSshDir).filePath(QStringLiteral("known_hosts")),
                 "example.com ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAINotARealKey\n");
    writeFixture(QDir(hiddenSshDir).filePath(QStringLiteral("config")),
                 "Host demo\n  HostName 127.0.0.1\n");

    QFileDialog dirPicker(&host, QStringLiteral("选择已有私钥"));
    ui::configureOpenFileDialog(dirPicker, &host, hiddenSshDir, {}, true);
    QCOMPARE(dirPicker.fileMode(), QFileDialog::ExistingFile);
    QVERIFY(dirPicker.filter().testFlag(QDir::Hidden));
    QCOMPARE(dirPicker.directory().canonicalPath(), QFileInfo(hiddenSshDir).canonicalFilePath());

    QFileDialog keyPicker(&host, QStringLiteral("选择已有私钥"));
    keyPicker.setOption(QFileDialog::DontUseNativeDialog, true);
    ui::configureOpenFileDialog(keyPicker, &host, edKey, {}, true);
    QCOMPARE(keyPicker.directory().canonicalPath(), QFileInfo(hiddenSshDir).canonicalFilePath());
    const QStringList selected = keyPicker.selectedFiles();
    QVERIFY(!selected.isEmpty());
    QCOMPARE(QFileInfo(selected.first()).fileName(), QStringLiteral("id_ed25519"));

    const QStringList discovered = discoverSshPrivateKeys(hiddenSshDir);
    QVERIFY(discovered.contains(QFileInfo(edKey).canonicalFilePath()));
    QVERIFY(discovered.contains(QFileInfo(customKey).canonicalFilePath()));
    QCOMPARE(discovered.first(), QFileInfo(edKey).canonicalFilePath());
    QVERIFY(!discovered.contains(QFileInfo(edKey + QStringLiteral(".pub")).canonicalFilePath()));
    QVERIFY(!discovered.contains(QFileInfo(QDir(hiddenSshDir).filePath(QStringLiteral("known_hosts"))).canonicalFilePath()));
    QVERIFY(!discovered.contains(QFileInfo(QDir(hiddenSshDir).filePath(QStringLiteral("config"))).canonicalFilePath()));
}

void ThemeSystemTest::additionalI18nLeaksFixedInEnUs() {
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    const auto restore = qScopeGuard([] {
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });

    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::setCurrentThemeId(QStringLiteral("dark"));

    // 1. ErPane group filter "全部分组" and default title "ER 模型" translate cleanly.
    QTemporaryDir erDir;
    QVERIFY(erDir.isValid());
    ErPane erPane(erDir.path());
    QString emittedTitle;
    connect(&erPane, &ErPane::titleChanged, this, [&](const QString &t) { emittedTitle = t; });
    er::Project project;
    erPane.useProject(project);
    auto *groupsCombo = erPane.findChild<QComboBox *>(QStringLiteral("erGroups"));
    QVERIFY(groupsCombo && groupsCombo->count() >= 1);
    QCOMPARE(groupsCombo->itemText(0), QStringLiteral("All Groups"));
    QCOMPARE(emittedTitle, QStringLiteral("ER Model"));

    // 2. SqlAstView translates "统一 AST", child status, and header labels.
    SqlAstView astView;
    SqlExecutionAnalysis analysis;
    analysis.totalStatements = 1;
    SqlStatementAnalysis stmt;
    stmt.index = 0;
    stmt.kind = QStringLiteral("SELECT");
    stmt.state = SqlAnalysisState::Parsed;
    stmt.unifiedAst = QJsonObject{{QStringLiteral("queries"), QJsonArray{QJsonObject{{QStringLiteral("roots"), QJsonArray{1}}}}}};
    analysis.statements << stmt;
    astView.setReport(analysis);
    auto *astTree = astView.findChild<QTreeView *>(QStringLiteral("queryAstTree"));
    QVERIFY(astTree && astTree->model() && astTree->model()->rowCount() == 1);
    const QModelIndex rootIdx = astTree->model()->index(0, 0);
    QVERIFY(astTree->model()->rowCount(rootIdx) >= 1);
    QCOMPARE(astTree->model()->index(0, 0, rootIdx).data().toString(), QStringLiteral("Unified AST"));
    QVERIFY(!hasCjkChar(astTree->model()->index(0, 1).data().toString()));
    QVERIFY(!hasCjkChar(astTree->model()->headerData(0, Qt::Horizontal).toString()));

    // 3. EstimatedPlanView translates tree and table headers under en_US.
    EstimatedPlanView planView;
    auto *planTree = planView.findChild<QTreeView *>(QStringLiteral("estimatedPlanTree"));
    auto *planTable = planView.findChild<QTableView *>(QStringLiteral("estimatedPlanTable"));
    QVERIFY(planTree && planTree->model() && planTable && planTable->model());
    for (int c = 0; c < planTree->model()->columnCount(); ++c) {
        const QString h = planTree->model()->headerData(c, Qt::Horizontal).toString();
        QVERIFY2(!hasCjkChar(h), qPrintable(h));
    }
    for (int c = 0; c < planTable->model()->columnCount(); ++c) {
        const QString h = planTable->model()->headerData(c, Qt::Horizontal).toString();
        QVERIFY2(!hasCjkChar(h), qPrintable(h));
    }
    QCOMPARE(planTable->model()->headerData(3, Qt::Horizontal).toString(), QStringLiteral("Server COST"));

    // 4. queryAnalysisText & QueryMessages localize analysis lines, failure status, and locate SQL.
    QueryOutcome outcome;
    outcome.attemptedStatements = 1;
    outcome.failedStatement = 0;
    outcome.result.error = QStringLiteral("syntax error");
    outcome.analysis.totalStatements = 1;
    outcome.analysis.truncated = true;
    SqlStatementAnalysis failedStmt;
    failedStmt.index = 0;
    failedStmt.kind = QStringLiteral("SELECT");
    failedStmt.state = SqlAnalysisState::NotCovered;
    outcome.analysis.statements << failedStmt;
    const QString summaryText = queryAnalysisText(outcome);
    QVERIFY(summaryText.contains(QStringLiteral("Local parse")));
    QVERIFY(summaryText.contains(QStringLiteral("Failed to parse locally")));
    QVERIFY(summaryText.contains(QStringLiteral("Execution Failed")));
    QVERIFY2(!hasCjkChar(summaryText), qPrintable(summaryText));

    SqlEditor editor;
    editor.setPlainText(QStringLiteral("SELECT * FROM 1;"));
    QueryMessages messages(editor);
    QueryMessageSource msgSrc;
    msgSrc.document = editor.document();
    msgSrc.revision = editor.document()->revision();
    msgSrc.length = editor.document()->characterCount();
    messages.appendSql(QStringLiteral("Execute SQL · Statement 1"), QStringLiteral("SELECT * FROM 1;"), msgSrc, 0, 16);
    auto *msgList = messages.findChild<QListView *>(QStringLiteral("queryMessagesList")); QVERIFY(msgList && msgList->model() && msgList->model()->rowCount() > 0 && msgList->model()->index(0, 0).data(Qt::ToolTipRole).toString().contains(QStringLiteral("Click to jump to SQL")));
    QVERIFY2(!hasCjkChar(messages.toPlainText()), qPrintable(messages.toPlainText()));

    // 5. Combined debugger strings and bulk-table report notes translate without CJK leaks.
    const DebugCapabilities mssqlCaps = debugCapabilities(DatabaseKind::SQLServer, QStringLiteral("2022"));
    const QString mssqlSummary = trText(mssqlCaps.summary);
    QVERIFY2(!mssqlSummary.isEmpty() && !hasCjkChar(mssqlSummary), qPrintable(mssqlSummary));

    const QString traceNoteText = trText(QStringLiteral("每批次最多读取 1000 条，按插入序号排序。日志与业务使用同一事务，回滚后日志可能不可见；此处不会自动提交业务事务。"));
    QVERIFY2(!hasCjkChar(traceNoteText), qPrintable(traceNoteText));

    for (const QString &rawMsg : {
             QStringLiteral("操作已阻止"),
             QStringLiteral("当前表存在引用约束，服务器禁止 TRUNCATE。请选择 DELETE。"),
             QStringLiteral("清空后保留表结构和外键。"),
             QStringLiteral("TRUNCATE 可能重置自增值，且通常不触发 DELETE 触发器。"),
         }) {
        const QString translated = ui::translateErrorText(rawMsg);
        QVERIFY2(!translated.isEmpty() && !hasCjkChar(translated), qPrintable(translated));
    }
}

void ThemeSystemTest::grantPrivilegesDialogLayoutAndDropdown() {
    resetCustomThemes();
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    preloadUiLanguage(UiLanguage::EnUs);
    const auto restore = qScopeGuard([] {
        resetCustomThemes();
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });
    setCurrentUiLanguage(UiLanguage::EnUs);
    ui::setCurrentThemeId(QStringLiteral("dark"));

    ConnectionProfile mssqlProf;
    mssqlProf.id = QStringLiteral("test-mssql");
    mssqlProf.name = QStringLiteral("Local SQL Server");
    mssqlProf.driver = DatabaseKind::SQLServer;
    mssqlProf.advanced.connectTimeout = 1;

    TableTask grantTask;
    grantTask.action = TableAction::GrantPrivileges;
    grantTask.node.kind = QStringLiteral("table");
    grantTask.node.database = QStringLiteral("QuesailDemo");
    grantTask.node.schema = QStringLiteral("sales");
    grantTask.node.object = QStringLiteral("order_archive");
    grantTask.node.name = QStringLiteral("order_archive");

    bool threwExpectedGranteeError = false;
    try {
        (void)tableTaskSql(mssqlProf, grantTask);
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        QCOMPARE(msg, QStringLiteral("请选择或输入用户 / 角色"));
        threwExpectedGranteeError = true;
    }
    QVERIFY(threwExpectedGranteeError);

    TableTask sampleGrant = grantTask;
    sampleGrant.grantee = QStringLiteral("app_reader");
    sampleGrant.privileges = {QStringLiteral("SELECT")};
    QCOMPARE(tableTaskSql(mssqlProf, sampleGrant),
             QStringLiteral("GRANT SELECT ON [sales].[order_archive] TO [app_reader]"));

    QueryService qs;
    TableTaskDialog dlg(mssqlProf, grantTask, qs);
    ui::applyTheme(&dlg);
    dlg.show();
    QCoreApplication::processEvents();

    auto *grantee = dlg.findChild<QComboBox *>(QStringLiteral("taskGrantee"));
    QVERIFY(grantee);
    QVERIFY(grantee->isEditable());
    QVERIFY(grantee->lineEdit());
    QVERIFY(grantee->lineEdit()->isClearButtonEnabled());
    QVERIFY(!grantee->lineEdit()->placeholderText().isEmpty());
    QVERIFY2(!hasCjkChar(grantee->lineEdit()->placeholderText()),
             qPrintable(grantee->lineEdit()->placeholderText()));

    auto *revoke = dlg.findChild<QCheckBox *>(QStringLiteral("taskRevokePrivileges"));
    QVERIFY(revoke);
    QVERIFY2(revoke->height() >= revoke->sizeHint().height(),
             qPrintable(QStringLiteral("revoke height=%1 hint=%2")
                            .arg(revoke->height())
                            .arg(revoke->sizeHint().height())));
    QVERIFY(revoke->geometry().bottom() <= revoke->parentWidget()->rect().bottom());

    auto *preview = dlg.findChild<SqlReadOnlyView *>(QStringLiteral("taskSqlPreview"));
    QVERIFY(preview);
    QVERIFY(!preview->toPlainText().contains(QStringLiteral("valid table name"), Qt::CaseInsensitive));
    QVERIFY2(preview->toPlainText().contains(QStringLiteral("user / role"), Qt::CaseInsensitive),
             qPrintable(preview->toPlainText()));
    QVERIFY2(!hasCjkChar(preview->toPlainText()), qPrintable(preview->toPlainText()));

    auto *resultView = dlg.findChild<QTableView *>(QStringLiteral("taskResult"));
    QVERIFY(resultView);
    QVERIFY(resultView->isVisible());
    QVERIFY(resultView->verticalHeader()->isHidden());
    QVERIFY(resultView->horizontalHeader()->minimumSectionSize() >= 110);

    auto *resultModel = dynamic_cast<ResultModel *>(resultView->model());
    QVERIFY(resultModel);
    QueryResult fakePrivs;
    fakePrivs.columns = {QStringLiteral("grantee"), QStringLiteral("permission_name"), QStringLiteral("state_desc")};
    fakePrivs.columnTypes = {QStringLiteral("nvarchar"), QStringLiteral("nvarchar"), QStringLiteral("nvarchar")};
    fakePrivs.rows = {{QStringLiteral("app_reader"), QStringLiteral("SELECT"), QStringLiteral("GRANT")}};
    resultModel->setResult(fakePrivs);
    QCoreApplication::processEvents();
    const int permHeaderWidth = resultView->horizontalHeader()->fontMetrics().horizontalAdvance(
        QStringLiteral("permission_name"));
    QVERIFY2(resultView->columnWidth(1) >= permHeaderWidth + 16,
             qPrintable(QStringLiteral("permission_name col width=%1 header=%2")
                            .arg(resultView->columnWidth(1))
                            .arg(permHeaderWidth)));

    QStringList violations;
    collectCjkViolations(&dlg, QStringLiteral("TableTaskDialog-GrantPrivileges"), violations);
    if (!violations.isEmpty()) {
        qWarning().noquote() << QStringLiteral("GrantPrivileges en_US CJK leak audit found %1 violation(s):")
                                    .arg(violations.size());
        for (const QString &v : violations)
            qWarning().noquote() << " " << v;
    }
    QVERIFY2(violations.isEmpty(),
             qPrintable(QStringLiteral("Found %1 untranslated CJK item(s) under en_US")
                            .arg(violations.size())));

    grantee->setEditText(QStringLiteral("app_reader"));
    revoke->setChecked(true);
    for (auto *cb : dlg.findChildren<QCheckBox *>()) {
        if (cb->text() == QLatin1String("SELECT")) {
            cb->setChecked(true);
            break;
        }
    }
    QCoreApplication::processEvents();
    QVERIFY2(preview->toPlainText().simplified().contains(QStringLiteral("REVOKE SELECT ON [sales].[order_archive] FROM [app_reader];")),
             qPrintable(preview->toPlainText()));

    dlg.reject();
    qs.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!qs.busy(), 10000);
}

void ThemeSystemTest::reportedPanesHeadersAndTabsTranslatedInEnUs() {
    resetCustomThemes();
    resetCustomTranslations();
    ui::installUiAutoTranslator(qApp);
    preloadUiLanguage(UiLanguage::EnUs);
    const auto restore = qScopeGuard([] {
        resetCustomThemes();
        resetCustomTranslations();
        setCurrentUiLanguage(UiLanguage::ZhCn);
        ui::setCurrentThemeId(QStringLiteral("light"));
    });
    setCurrentUiLanguage(UiLanguage::EnUs);

    // 1. TableObjectModel (Index, ForeignKey, Check, Trigger) returns English headers in en_US.
    for (const auto kind : {TableObjectKind::Index, TableObjectKind::ForeignKey,
                            TableObjectKind::Check, TableObjectKind::Trigger}) {
        TableObjectModel objModel(kind, DatabaseKind::PostgreSQL);
        for (int c = 0; c < objModel.columnCount(); ++c) {
            const QString hdr = objModel.headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
            QVERIFY2(!hdr.isEmpty() && !hasCjkChar(hdr), qPrintable(hdr));
        }
    }

    // 2. Migration task status labels translate cleanly in en_US.
    for (const auto st : {MigrationTaskStatus::Pending, MigrationTaskStatus::Profiling,
                          MigrationTaskStatus::PreChecking, MigrationTaskStatus::Running,
                          MigrationTaskStatus::Paused, MigrationTaskStatus::Completed,
                          MigrationTaskStatus::CompletedWithErrors, MigrationTaskStatus::Confirmed,
                          MigrationTaskStatus::Archived}) {
        const QString lbl = migrationTaskStatusLabel(st);
        QVERIFY2(!lbl.isEmpty() && !hasCjkChar(lbl), qPrintable(lbl));
    }

    // 3. MemoryMonitorDialog flame filter placeholder & diagnostics guide translate cleanly.
    MemoryMonitorDialog memDlg(
        [] {
            WorkspaceMemorySnapshot snap;
            snap.dataDirectory = QStringLiteral("/tmp/quesail-test");
            return snap;
        },
        [] { return QString{}; },
        [] { return QString{}; });
    ui::applyTheme(&memDlg);
    memDlg.show();
    QCoreApplication::processEvents();
    auto *flameSearch = memDlg.findChild<QLineEdit *>(QStringLiteral("flameSearchInput"));
    QVERIFY(flameSearch);
    QVERIFY(flameSearch->text().isEmpty());
    QVERIFY2(!flameSearch->placeholderText().isEmpty() && !hasCjkChar(flameSearch->placeholderText()),
             qPrintable(flameSearch->placeholderText()));
    auto *guideEdit = memDlg.findChild<QPlainTextEdit *>(QStringLiteral("diagnosticsGuideText"));
    QVERIFY(guideEdit);
    const QString guideText = guideEdit->toPlainText();
    QVERIFY(guideText.contains(QStringLiteral("Current Runtime Information")));
    QVERIFY(!guideText.contains(QStringLiteral("未启动")));
    QVERIFY(!guideText.contains(QStringLiteral("完整跨平台指南")));
    QVERIFY2(!hasCjkChar(guideText), qPrintable(guideText));
    memDlg.close();

    // 4. MainWindow static tool tabs & all reported panes' headers/dropdowns translate in en_US
    //    and round-trip cleanly on live language switch.
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    MainWindow mainWindow(tmpDir.path(), nullptr, nullptr, false);
    auto *enAct = mainWindow.findChild<QAction *>(QStringLiteral("menuEnglishUi"));
    auto *zhAct = mainWindow.findChild<QAction *>(QStringLiteral("menuLang_zh_CN"));
    QVERIFY(enAct && zhAct);
    enAct->trigger();
    mainWindow.show();
    QCoreApplication::processEvents();

    mainWindow.openDriverManager();
    mainWindow.openSchemaCompare();
    mainWindow.openDataCompare();
    mainWindow.openQueryHistory();
    mainWindow.openDataTransfer();
    mainWindow.openDbMonitor();
    mainWindow.openFileAnalytics();
    mainWindow.openLineagePlan();
    mainWindow.openFederatedQuery();
    mainWindow.openVisualQueryBuilder();
    mainWindow.openBiDashboard();
    mainWindow.openAutomationPane();
    mainWindow.openGitWorkspace();
    QCoreApplication::processEvents();

    auto *tabs = mainWindow.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);
    QVERIFY(tabs->count() >= 13);

    auto verifyTabAndHeadersClean = [&](const QString &phase) {
        for (int i = 0; i < tabs->count(); ++i) {
            const QString tabText = tabs->tabText(i);
            QVERIFY2(!tabText.isEmpty() && !hasCjkChar(tabText),
                     qPrintable(QStringLiteral("[%1] Tab %2 has CJK: %3").arg(phase).arg(i).arg(tabText)));
            QWidget *page = tabs->widget(i);
            tabs->setCurrentIndex(i);
            QCoreApplication::processEvents();
            for (auto *tv : page->findChildren<QTableView *>()) {
                if (!tv->model())
                    continue;
                for (int c = 0; c < tv->model()->columnCount(); ++c) {
                    const QString hdr = tv->model()->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
                    QVERIFY2(!hasCjkChar(hdr),
                             qPrintable(QStringLiteral("[%1] Table header in tab '%2' col %3 has CJK: %4")
                                            .arg(phase, tabText)
                                            .arg(c)
                                            .arg(hdr)));
                }
            }
            for (auto *tw : page->findChildren<QTreeView *>()) {
                if (!tw->model())
                    continue;
                for (int c = 0; c < tw->model()->columnCount(); ++c) {
                    const QString hdr = tw->model()->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
                    QVERIFY2(!hasCjkChar(hdr),
                             qPrintable(QStringLiteral("[%1] Tree header in tab '%2' col %3 has CJK: %4")
                                            .arg(phase, tabText)
                                            .arg(c)
                                            .arg(hdr)));
                }
            }
        }
    };

    verifyTabAndHeadersClean(QStringLiteral("initial-en_US"));

    if (auto *histPane = mainWindow.findChild<QueryHistoryPane *>(QStringLiteral("queryHistoryPane"))) {
        auto *connSel = histPane->findChild<QComboBox *>(QStringLiteral("historyConnectionSelect"));
        QVERIFY(connSel && connSel->count() > 0);
        QVERIFY2(!hasCjkChar(connSel->itemText(0)), qPrintable(connSel->itemText(0)));
    }

    zhAct->trigger();
    QCoreApplication::processEvents();
    bool sawChineseToolTab = false;
    for (int i = 0; i < tabs->count(); ++i) {
        if (tabs->tabText(i) == QStringLiteral("结构比对"))
            sawChineseToolTab = true;
    }
    QVERIFY(sawChineseToolTab);

    enAct->trigger();
    QCoreApplication::processEvents();
    verifyTabAndHeadersClean(QStringLiteral("roundtrip-en_US"));
    mainWindow.close();
}

void ThemeSystemTest::menuShowRetranslationSkipsRedundantRelayoutAndTranslatesDynamicActions() {
    const auto restoreLang = qScopeGuard([] { setCurrentUiLanguage(UiLanguage::ZhCn); });
    ui::installUiAutoTranslator(qApp);
    setCurrentUiLanguage(UiLanguage::EnUs);

    struct MenuEventSpy final : public QObject {
        int languageChanges = 0;
        int resizes = 0;
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (event->type() == QEvent::LanguageChange)
                ++languageChanges;
            else if (event->type() == QEvent::Resize)
                ++resizes;
            return QObject::eventFilter(watched, event);
        }
    };

    QMenu menu;
    QAction *openAct = menu.addAction(QStringLiteral("打开表"));
    QMenu *sub = menu.addMenu(QStringLiteral("新建对象"));
    QAction *refreshAct = sub->addAction(QStringLiteral("刷新"));

    bool addDynamic = false;
    QAction *dynamicAct = nullptr;
    connect(&menu, &QMenu::aboutToShow, &menu, [&] {
        if (addDynamic && !dynamicAct)
            dynamicAct = menu.addAction(QStringLiteral("导出"));
    });

    MenuEventSpy spy;
    menu.installEventFilter(&spy);

    // 1st show translates static items, submenu title, and submenu items.
    menu.popup(QPoint(180, 180));
    QCoreApplication::processEvents();
    menu.hide();
    QCoreApplication::processEvents();

    QVERIFY2(!openAct->text().isEmpty() && !hasCjkChar(openAct->text()), qPrintable(openAct->text()));
    QVERIFY2(!sub->title().isEmpty() && !hasCjkChar(sub->title()), qPrintable(sub->title()));
    QVERIFY2(!refreshAct->text().isEmpty() && !hasCjkChar(refreshAct->text()), qPrintable(refreshAct->text()));

    // 2nd show without changes must not send LanguageChange or resize the menu.
    spy.languageChanges = 0;
    spy.resizes = 0;
    menu.popup(QPoint(180, 180));
    QCoreApplication::processEvents();
    menu.hide();
    QCoreApplication::processEvents();

    QCOMPARE(spy.languageChanges, 0);
    QCOMPARE(spy.resizes, 0);

    // 3rd show with an aboutToShow-inserted dynamic action must still translate it.
    addDynamic = true;
    menu.popup(QPoint(180, 180));
    QCoreApplication::processEvents();
    menu.hide();
    QCoreApplication::processEvents();

    QVERIFY(dynamicAct);
    QVERIFY2(!dynamicAct->text().isEmpty() && !hasCjkChar(dynamicAct->text()), qPrintable(dynamicAct->text()));

    // A menu containing a QWidgetAction must also translate child widgets inside it.
    QMenu widgetMenu;
    auto *widgetAct = new QWidgetAction(&widgetMenu);
    auto *label = new QLabel(QStringLiteral("筛选"));
    widgetAct->setDefaultWidget(label);
    widgetMenu.addAction(widgetAct);
    widgetMenu.popup(QPoint(200, 200));
    QCoreApplication::processEvents();
    widgetMenu.hide();
    QCoreApplication::processEvents();

    QVERIFY2(!label->text().isEmpty() && !hasCjkChar(label->text()), qPrintable(label->text()));
}

void ThemeSystemTest::documentModeTabBarBaseFollowsActiveTheme() {
    const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
    QApplication::setStyle(new ui::ChromeStyle);
    const auto restore = qScopeGuard([prevStyleName] {
        ui::setCurrentThemeId(QStringLiteral("light"));
        if (!prevStyleName.isEmpty()) {
            if (auto *s = QStyleFactory::create(prevStyleName))
                QApplication::setStyle(s);
        }
    });

    QTabWidget tabs;
    tabs.setDocumentMode(true);
    tabs.addTab(new QWidget, QStringLiteral("Command Line"));
    tabs.addTab(new QWidget, QStringLiteral("Slow Log"));
    tabs.resize(520, 200);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));

    const auto sampleRightStrip = [&tabs]() -> QColor {
        QCoreApplication::processEvents();
        const QPixmap snap = tabs.grab();
        const QImage img = snap.toImage();
        const qreal dpr = snap.devicePixelRatio();
        const int x = qRound((tabs.width() - 20) * dpr);
        const int y = qRound((tabs.tabBar()->geometry().center().y()) * dpr);
        return img.pixelColor(x, y);
    };

    ui::setCurrentThemeId(QStringLiteral("dark"));
    ui::applyTheme(&tabs, themeSpecById(QStringLiteral("dark")));
    const QColor darkBg(themeSpecById(QStringLiteral("dark")).colors.bgCanvas);
    QTRY_COMPARE(sampleRightStrip(), darkBg);

    ui::setCurrentThemeId(QStringLiteral("light"));
    ui::applyTheme(&tabs, themeSpecById(QStringLiteral("light")));
    const QColor lightBg(themeSpecById(QStringLiteral("light")).colors.bgCanvas);
    QTRY_COMPARE(sampleRightStrip(), lightBg);
}

void ThemeSystemTest::reportedI18nLeaksRedisHeadersDiagnosticsAndRollback() {
    const auto restoreLang = qScopeGuard([] { setCurrentUiLanguage(UiLanguage::ZhCn); });
    ui::installUiAutoTranslator(qApp);
    setCurrentUiLanguage(UiLanguage::EnUs);

    // 1. Synthetic result headers (Redis Pub/Sub, Elasticsearch) translate while real typed SQL CJK columns stay verbatim.
    ResultModel pubSubModel;
    QueryResult pubSubRes;
    pubSubRes.columns = {QStringLiteral("接收时间"), QStringLiteral("频道"), QStringLiteral("模式"), QStringLiteral("消息")};
    pubSubModel.setResult(std::move(pubSubRes));
    for (int col = 0; col < pubSubModel.columnCount(); ++col) {
        const QString display = pubSubModel.headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
        const QString tooltip = pubSubModel.headerData(col, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(!display.isEmpty() && !hasCjkChar(display), qPrintable(display));
        QVERIFY2(!tooltip.isEmpty() && !hasCjkChar(tooltip), qPrintable(tooltip));
        QCOMPARE(pubSubModel.headerData(col, Qt::Horizontal, Qt::UserRole).toString(),
                 QStringList({QStringLiteral("接收时间"), QStringLiteral("频道"), QStringLiteral("模式"), QStringLiteral("消息")}).at(col));
    }

    ResultModel esAndSqlModel;
    QueryResult esAndSqlRes;
    esAndSqlRes.columns = {QStringLiteral("文档 ID"), QStringLiteral("结果"), QStringLiteral("名称")};
    esAndSqlRes.columnTypes = {QString(), QString(), QStringLiteral("varchar(64)")};
    esAndSqlModel.setResult(std::move(esAndSqlRes));
    QCOMPARE(esAndSqlModel.headerData(0, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("Document ID"));
    QCOMPARE(esAndSqlModel.headerData(1, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("Result"));
    QVERIFY(esAndSqlModel.headerData(2, Qt::Horizontal, Qt::DisplayRole).toString().startsWith(QStringLiteral("名称\n")));

    setCurrentUiLanguage(UiLanguage::ZhCn);
    QCOMPARE(esAndSqlModel.headerData(0, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("文档 ID"));
    QCOMPARE(esAndSqlModel.headerData(1, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("结果"));
    setCurrentUiLanguage(UiLanguage::EnUs);

    // 2. Rollback/restore messages and prefixed newline keys translate cleanly via trText and translateErrorText.
    const QStringList directKeys = {
        QStringLiteral("  ·  只读"),
        QStringLiteral(" · 扫描完成"),
        QStringLiteral(" · 可以继续扫描"),
        QStringLiteral(" · 已达浏览上限，请缩小匹配范围"),
        QStringLiteral(" · 已跳过超出长度限制的键"),
        QStringLiteral(" · 已达到输出上限"),
        QStringLiteral("对象与元数据检查"),
        QStringLiteral("SQL 语法与语义错误"),
        QStringLiteral("写入风险"),
        QStringLiteral("SQL 警告"),
        QStringLiteral("SQL 检查说明"),
        QStringLiteral(" · 依据本地目录快照"),
        QStringLiteral(" · 执行前检查"),
        QStringLiteral(" · 依据当前脚本"),
        QStringLiteral(" · 此语法可能尚未覆盖"),
        QStringLiteral("暂无缓存字段详情"),
        QStringLiteral("Ctrl/Cmd+点击 打开数据 · Shift 打开设计"),
        QStringLiteral("定义操作已停止"),
        QStringLiteral("\n本次修改已回滚。"),
        QStringLiteral("\n原触发器定义及执行顺序已恢复。"),
        QStringLiteral("\n原例程及授权已恢复。"),
        QStringLiteral("\n对象可能已改变，请重新读取核对后再操作。"),
        QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。是否信任此密钥并重新测试？"),
        QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。已保存的密钥发生变化。是否替换并重新测试？"),
        QStringLiteral("已读取 %1 个数据库（列表已截断）"),
        QStringLiteral("目标主机")
    };
    for (const QString &key : directKeys) {
        const QString translated = quesail::trText(key);
        QVERIFY2(translated != key && !hasCjkChar(translated), qPrintable(key + QStringLiteral(" -> ") + translated));
    }
    const QString sshTrustPrompt = quesail::trText(
        QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。是否信任此密钥并重新测试？"))
        .arg(QStringLiteral("10.0.0.1")).arg(22).arg(QStringLiteral("SHA256:demo"));
    QVERIFY2(!hasCjkChar(sshTrustPrompt) && sshTrustPrompt.contains(QStringLiteral("Trust this key")),
             qPrintable(sshTrustPrompt));

    QVERIFY(!hasCjkChar(ui::translateErrorText(QStringLiteral("本次修改已回滚。"))));
    const QString multiLine = ui::translateErrorText(QStringLiteral("Execution error\n本次修改已回滚。"));
    QVERIFY2(!hasCjkChar(multiLine) && multiLine.contains(QStringLiteral("rolled back")), qPrintable(multiLine));
}

#endif

QTEST_MAIN(ThemeSystemTest)
#include "theme_system_test.moc"
