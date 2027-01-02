#include <QSettings>
#include "export_paths.hpp"
#include "quesail/local_store.hpp"
#include "sql_formatting.hpp"
#include "sql_formatting_internal.hpp"
#include "sql_format_profiles_ui.hpp"
#include "application_settings.hpp"
#include "result_view_options_popover.hpp"
#include "application_settings_statement_frame.hpp"
#include "application_settings_safety.hpp"
#include "application_settings_editor_behavior.hpp"
#include "application_settings_editor_prefs.hpp"
#include "about_settings_page.hpp"
#include "quesail/app_logger.hpp"
#include "application_settings_hints.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include "preferences_widgets.hpp"
#include "editor.hpp"
#include "editor_vim_mode.hpp"
#include "live_template_manager_dialog.hpp"
#include "font_picker_helpers.hpp"
#include "ui_i18n_filter.hpp"
#include "message_dialog.hpp"
#include "ai_model_dialog.hpp"
#include "agent_mcp_settings.hpp"
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QSaveFile>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

namespace {
namespace sc = quesail::sql::compiler;
using quesail::desktop::sql_fmt_internal::registerSqlFormatResult;
using quesail::desktop::sql_fmt_internal::sqlFormatExample;
using quesail::desktop::sql_fmt_internal::sqlFormatResultError;
using quesail::desktop::sql_fmt_internal::startSqlFormatPreviewTask;
} // namespace

struct ApplicationSettingsEditor::State {
  State(QWidget *parent, const QString &path, const ApplicationSettings &initial,
        QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime)
      : path(path), settings(initial), secrets(secrets ? *secrets : localSecrets),
        localRuntime(runtime ? nullptr : std::make_unique<AgentMcpRuntime>(QFileInfo(path).absolutePath())),
        runtime(runtime ? *runtime : *localRuntime), dialog(parent) {}

  int version() {
    try {
      if (!store && path.endsWith(".sqlite") && QFileInfo(path).isFile())
        store = std::make_unique<quesail::LocalStore>(path);
      return store ? store->dataVersion() : -1;
    } catch (const std::exception &) {
      store.reset();
      aiVersion = mcpVersion = -1;
      return -1;
    }
  }

  const QString path;
  ApplicationSettings settings;
  QHash<QString, quesail::AiProfileSecrets> localSecrets;
  QHash<QString, quesail::AiProfileSecrets> &secrets;
  std::unique_ptr<AgentMcpRuntime> localRuntime;
  AgentMcpRuntime &runtime;
  std::unique_ptr<quesail::LocalStore> store;
  const QVector<quesail::ConnectionProfile> *profiles = nullptr;
  QString connection, database;
  sc::Dialect dialect = sc::Dialect::SQLite;
  std::function<QString()> sample;
  std::function<void(int)> prepare;
  std::function<void()> afterClose;
  std::function<void(const QString &, const QString &, const QString &, int)> previewAppearance;
  std::function<void(const ApplicationSettings &)> applySettings;
  QString committedThemeMode;
  QString committedUiLanguage;
  QString committedUiFontFamily;
  int committedUiFontSize = 12;
  QString lastPreviewTheme;
  QString lastPreviewLang;
  QString lastPreviewUiFontFamily;
  int lastPreviewUiFontSize = 12;
  QVector<std::function<void()>> savedControls;
  bool suppressPreview = false;
  QWidget *aiPage = nullptr, *mcpPage = nullptr;
  std::function<bool()> saveAi, saveMcp;
  int aiVersion = -1, mcpVersion = -1;
  bool aiVisited = false, mcpVisited = false;
  QTimer debounce;
  quint64 generation = 0;
  std::shared_ptr<std::atomic_bool> cancel;
  quesail::ui::Dialog dialog;
};

ApplicationSettingsEditor::ApplicationSettingsEditor(QWidget *parent, const QString &globalConfig,
    const ApplicationSettings &initial, QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime)
    : state_(std::make_unique<State>(parent, globalConfig, initial, secrets, runtime)) {
  registerSqlFormatResult();
  auto &state = *state_;
  auto &dialog = state.dialog;
  const auto &settings = state.settings;
  dialog.setWindowTitle("首选项");
  dialog.setObjectName("applicationSettings");
  quesail::ui::applyPreferencesTheme(dialog);
  dialog.setMinimumSize(780, 525);
  dialog.resize(1080, 700);
  using Icon = quesail::ui::QuickActionIcon;
  using quesail::ui::PreferenceForm;
  using quesail::ui::PreferenceSwitch;
  auto *root = new QVBoxLayout(&dialog);
  root->setContentsMargins(0, 0, 0, 0);
  root->setSpacing(0);
  auto *body = new QHBoxLayout;
  body->setSpacing(0);
  root->addLayout(body, 1);

  auto *sidebar = new QFrame;
  sidebar->setObjectName("settingsSidebar");
  sidebar->setFixedWidth(174);
  auto *side = new QVBoxLayout(sidebar);
  side->setContentsMargins(11, 16, 11, 12);
  auto *categories = new quesail::ui::CategoryList;
  categories->setObjectName("settingsCategories");
  categories->setStyleSheet({});
  categories->setAccessibleName("设置分类");
  categories->setIconSize({17, 17});
  const std::pair<const char*, Icon> sections[] = {
      {"常规", Icon::Settings}, {"SQL 编辑器", Icon::Query}, {"查询与结果", Icon::Tables},
      {"SQL 格式化", Icon::Format}, {"元数据", Icon::Database}, {"SQL 分析与优化", Icon::Bi},
      {"SQL 执行安全", Icon::Protection}, {"SSH", Icon::Terminal}, {"数据库命令行", Icon::Terminal},
      {"对象导航", Icon::Folder}, {"AI", Icon::Message}, {"MCP", Icon::Plug},
      {"关于我们", Icon::Info}};
  for (const auto& [title, icon] : sections)
    categories->addItem(new QListWidgetItem(quesail::ui::quickActionIcon(icon, false), title));
  side->addWidget(categories);
  body->addWidget(sidebar);

  auto *content = new QWidget;
  content->setObjectName("settingsContent");
  auto *contentLayout = new QVBoxLayout(content);
  contentLayout->setContentsMargins(22, 16, 20, 12);
  contentLayout->setSpacing(14);
  body->addWidget(content, 1);
  auto *pageTitle = new QLabel;
  pageTitle->setObjectName("settingsPageTitle");
  auto *search = new quesail::ui::TextInput;
  search->setObjectName("settingsSearch");
  search->setAccessibleName("搜索设置");
  search->setPlaceholderText("搜索设置");
  search->setClearButtonEnabled(true);
  search->setMinimumWidth(220);
  search->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
  contentLayout->addWidget(search);
  contentLayout->addWidget(pageTitle);
  auto *contentPages = new QStackedWidget;
  contentLayout->addWidget(contentPages, 1);
  auto *settingsPages = new QStackedWidget;
  settingsPages->setObjectName("settingsPages");
  contentPages->addWidget(settingsPages);
  auto *searchResults = new QListWidget;
  searchResults->setObjectName("settingsSearchResults");
  searchResults->setAccessibleName("设置搜索结果");
  searchResults->setIconSize({16, 16});
  searchResults->setTextElideMode(Qt::ElideRight);
  quesail::ui::bindViewSearchHighlight(searchResults, search);
  contentPages->addWidget(searchResults);
  auto *emptyResults = new QLabel("未找到匹配的设置");
  emptyResults->setObjectName("preferenceHelp");
  emptyResults->setAlignment(Qt::AlignCenter);
  contentPages->addWidget(emptyResults);

  auto formPage = [&] {
    auto *page = new QWidget;
    page->setObjectName("settingsPage");
    auto *form = new PreferenceForm(page);
    settingsPages->addWidget(quesail::ui::preferenceScroll(page));
    return form;
  };
  auto *general = formPage();
  general->section("启动");
  auto *restore = new PreferenceSwitch("启动时恢复上次的标签和 SQL 草稿");
  restore->setObjectName("settingsRestoreWorkspace");
  restore->setChecked(settings.restoreWorkspace); general->addRow(restore);
  auto *switchProjSessions = new PreferenceSwitch("切换项目时按项目独立保存和恢复标签页"); switchProjSessions->setObjectName("settingsSwitchProjectSessions"); switchProjSessions->setChecked(settings.switchProjectSessions); general->addRow(switchProjSessions);
  auto *discProjConns = new PreferenceSwitch("切换项目时自动断开原项目的私有连接"); discProjConns->setObjectName("settingsDisconnectPrivateOnSwitch"); discProjConns->setChecked(settings.disconnectPrivateConnectionsOnProjectSwitch); general->addRow(discProjConns);
  auto *restoreNav = new quesail::ui::Select;
  restoreNav->setObjectName("settingsRestoreNavigationState");
  restoreNav->addItem(quesail::trText("关闭"), QStringLiteral("off"));
  restoreNav->addItem(quesail::trText("仅恢复分组展开状态"), QStringLiteral("groups"));
  restoreNav->addItem(quesail::trText("恢复分组并自动重连已展开连接"), QStringLiteral("full"));
  restoreNav->setCurrentIndex(qMax(0, restoreNav->findData(normalizeRestoreNavigationState(settings.restoreNavigationState))));
  general->addRow("启动时恢复左侧导航状态", restoreNav);
  auto *updates = new PreferenceSwitch("启动完成后检查更新");
  updates->setObjectName("settingsAutomaticUpdateCheck");
  updates->setChecked(settings.automaticUpdateCheck);
  general->addRow(updates);
  general->section("外观与语言");
  auto *themeCombo = new quesail::ui::Select;
  themeCombo->setObjectName("settingsThemeMode");
  themeCombo->addItem(quesail::trText("跟随系统"), QStringLiteral("system"));
  for (const auto &spec : quesail::availableThemes())
    themeCombo->addItem(quesail::trText(spec.name), spec.id);
  {
    const QString normalizedTheme = quesail::normalizeThemeSetting(settings.themeMode);
    int idx = themeCombo->findData(normalizedTheme);
    if (idx < 0)
      idx = themeCombo->findData(QStringLiteral("light"));
    if (idx >= 0)
      themeCombo->setCurrentIndex(idx);
  }
  general->addRow("界面主题", themeCombo);
  auto *languageCombo = new quesail::ui::Select;
  languageCombo->setObjectName("settingsUiLanguage"); languageCombo->setProperty("i18nSkip", true);
  for (const auto lang : quesail::supportedUiLanguages())
    languageCombo->addItem(quesail::uiLanguageLabel(lang), quesail::uiLanguageKey(lang));
  {
    const QString langKey = quesail::uiLanguageKey(quesail::uiLanguageFromKey(settings.uiLanguage));
    const int idx = languageCombo->findData(langKey);
    if (idx >= 0)
      languageCombo->setCurrentIndex(idx);
  }
  general->addRow("界面语言", languageCombo);
  const QString uiFontDataDir = QFileInfo(state.path).absolutePath();
  quesail::ui::registerBundledAndCustomUiFonts(uiFontDataDir);
  auto *uiFontRow = new QWidget;
  auto *uiFontLayout = new QHBoxLayout(uiFontRow);
  uiFontLayout->setContentsMargins(0, 0, 0, 0);
  auto *uiFontCombo = new quesail::ui::Select;
  uiFontCombo->setObjectName("settingsUiFontFamily");
  uiFontCombo->setAccessibleName("界面字体");
  quesail::ui::populateFontSelect(uiFontCombo, quesail::ui::FontPickerKind::Ui, settings.uiFontFamily);
  auto *importUiFontBtn = new quesail::ui::PushButton("导入字体");
  importUiFontBtn->setObjectName("settingsImportUiFont");
  uiFontLayout->addWidget(uiFontCombo, 1);
  uiFontLayout->addWidget(importUiFontBtn);
  uiFontRow->setFocusProxy(uiFontCombo);
  general->addRow("界面字体", uiFontRow, {}, true);
  auto *uiFontSize = new quesail::ui::NumberInput;
  uiFontSize->setObjectName("settingsUiFontSize");
  uiFontSize->setRange(10, 20);
  uiFontSize->setSuffix(QStringLiteral(" px"));
  uiFontSize->setValue(qBound(10, settings.uiFontSize, 20));
  general->addRow("界面字号", uiFontSize);
  auto *generalEditorFontCombo = new quesail::ui::Select;
  generalEditorFontCombo->setObjectName("settingsGeneralEditorFontFamily");
  generalEditorFontCombo->setAccessibleName("编辑器字体");
  quesail::ui::populateFontSelect(generalEditorFontCombo, quesail::ui::FontPickerKind::Editor, settings.editorFontFamily);
  general->addRow("编辑器字体", generalEditorFontCombo);
  auto *generalEditorFontSize = new quesail::ui::NumberInput;
  generalEditorFontSize->setObjectName("settingsGeneralEditorFontSize");
  generalEditorFontSize->setRange(8, 24);
  generalEditorFontSize->setSuffix(QStringLiteral(" pt"));
  generalEditorFontSize->setValue(qBound(8, settings.editorFontSize, 24));
  general->addRow("编辑器字号（pt）", generalEditorFontSize);
  general->section("工作区标签页");
  const auto tabSwitch = [&](const QString& title, const char* name, bool checked) {
    auto* control = new PreferenceSwitch(title);
    control->setObjectName(name);
    control->setChecked(checked);
    general->addRow(control);
    return control;
  };
  auto* compactTabs = tabSwitch("紧凑显示标签页", "settingsCompactWorkspaceTabs", settings.workspaceTabs.compact);
  auto* foldTabs = tabSwitch("空间不足时自动收起标签页", "settingsFoldWorkspaceTabs", settings.workspaceTabs.foldInactive);
  auto* editedTabs = tabSwitch("优先显示未保存的标签页", "settingsPreferEditedWorkspaceTabs", settings.workspaceTabs.keepEditedVisible);
  editedTabs->setEnabled(foldTabs->isChecked());
  QObject::connect(foldTabs, &QAbstractButton::toggled, editedTabs, &QWidget::setEnabled);
  auto* hoverClose = tabSwitch("悬停时显示非当前标签页的关闭按钮", "settingsHoverCloseWorkspaceTabs", settings.workspaceTabs.hoverClose);
  auto* connPrefix = tabSwitch("页签显示连接名称前缀", "settingsWorkspaceTabConnectionPrefix", settings.workspaceTabs.showConnectionPrefix);
  auto* userPrefix = tabSwitch("页签连接前缀包含用户名", "settingsWorkspaceTabUserPrefix", settings.workspaceTabs.showUserInConnectionPrefix);
  userPrefix->setEnabled(connPrefix->isChecked());
  QObject::connect(connPrefix, &QAbstractButton::toggled, userPrefix, &QWidget::setEnabled);
  using Insertion = WorkspaceTabSettings::Insertion;
  auto* insertion = new quesail::ui::Select;
  insertion->setObjectName("settingsWorkspaceTabInsertion");
  insertion->addItem("放在末尾", int(Insertion::End));
  insertion->addItem("放在当前标签页右侧", int(Insertion::AfterCurrent));
  insertion->addItem("放在首位（固定标签页之后）", int(Insertion::Start));
  insertion->setCurrentIndex(insertion->findData(int(settings.workspaceTabs.insertion)));
  general->addRow("新标签页位置", insertion);
  auto* newButtonPosition = new quesail::ui::Select;
  newButtonPosition->setObjectName("settingsWorkspaceNewTabButtonPosition");
  newButtonPosition->addItems({"右侧", "左侧"});
  newButtonPosition->setCurrentIndex(settings.workspaceTabs.newButtonOnLeft ? 1 : 0);
  general->addRow("新建查询按钮位置", newButtonPosition);
  auto *directoryRow = new QWidget;
  auto *directoryLayout = new QHBoxLayout(directoryRow);
  directoryLayout->setContentsMargins(0, 0, 0, 0);
  auto *exportDirectory = new quesail::ui::TextInput(settings.exportDirectory);
  exportDirectory->setObjectName("settingsExportDirectory");
  exportDirectory->setPlaceholderText(QDir::toNativeSeparators(quesail::ui::systemDownloadDirectory()));
  auto *chooseDirectory = new quesail::ui::PushButton("选择");
  auto *resetDirectory = new quesail::ui::PushButton("使用系统默认");
  resetDirectory->setObjectName("settingsResetExportDirectory");
  directoryLayout->addWidget(exportDirectory, 1);
  directoryLayout->addWidget(chooseDirectory);
  directoryLayout->addWidget(resetDirectory);
  directoryRow->setFocusProxy(exportDirectory);
  general->section("文件位置");
  general->addRow("导出与下载保存目录", directoryRow, {}, true);
  QObject::connect(chooseDirectory, &QPushButton::clicked, &dialog, [&dialog, exportDirectory] {
    const auto current = exportDirectory->text().trimmed();
    const auto chosen = QFileDialog::getExistingDirectory(&dialog, "选择默认保存目录",
        quesail::ui::defaultOpenDirectory(&dialog, current));
    if (!chosen.isEmpty())
      exportDirectory->setText(QDir::toNativeSeparators(chosen));
  });
  QObject::connect(resetDirectory, &QPushButton::clicked, exportDirectory, &QLineEdit::clear);
  auto *editor = formPage();
  editor->section("字体与排版");
  auto *editorFontRow = new QWidget;
  auto *editorFontLayout = new QHBoxLayout(editorFontRow);
  editorFontLayout->setContentsMargins(0, 0, 0, 0);
  auto *family = new quesail::ui::Select;
  family->setObjectName("settingsEditorFontFamily");
  family->setAccessibleName("编辑器字体");
  quesail::ui::populateFontSelect(family, quesail::ui::FontPickerKind::Editor, settings.editorFontFamily);
  auto *importEditorFontBtn = new quesail::ui::PushButton("导入字体");
  importEditorFontBtn->setObjectName("settingsImportEditorFont");
  editorFontLayout->addWidget(family, 1);
  editorFontLayout->addWidget(importEditorFontBtn);
  editorFontRow->setFocusProxy(family);
  editor->addRow("编辑器字体", editorFontRow, {}, true);
  auto *font = new quesail::ui::NumberInput;
  font->setObjectName("settingsEditorFontSize");
  font->setRange(8, 24);
  font->setValue(settings.editorFontSize);
  editor->addRow("编辑器字号（pt）", font);
  auto *indent = new quesail::ui::NumberInput;
  indent->setObjectName("settingsEditorIndentWidth");
  indent->setRange(1, 8);
  indent->setValue(settings.editorIndentWidth);
  editor->addRow("Tab / 编辑缩进宽度", indent);
  auto *wrap = new PreferenceSwitch("自动换行");
  wrap->setObjectName("settingsEditorWordWrap");
  wrap->setChecked(settings.editorWordWrap);
  editor->addRow(wrap);
  auto *indentGuides = new PreferenceSwitch("显示缩进参考线");
  indentGuides->setObjectName("settingsEditorIndentGuides");
  indentGuides->setChecked(settings.showIndentGuides);
  editor->addRow(indentGuides);
  auto *rainbowBrackets = new PreferenceSwitch("彩虹括号着色");
  rainbowBrackets->setObjectName("settingsEditorRainbowBrackets"); rainbowBrackets->setChecked(settings.rainbowBrackets); editor->addRow(rainbowBrackets);
  auto *bracketPairGuides = new PreferenceSwitch("显示括号配对参考线");
  bracketPairGuides->setObjectName("settingsEditorBracketPairGuides"); bracketPairGuides->setChecked(settings.showBracketPairGuides); editor->addRow(bracketPairGuides);
  const auto statementFrameHandle = addStatementFrameSettingsSection(editor, settings, &dialog);
  auto *vimMode = new PreferenceSwitch("启用 Vim 编辑模式");
  vimMode->setObjectName("settingsEditorVimMode");
  vimMode->setChecked(settings.vimModeEnabled);
  editor->addRow(vimMode);
  auto *completion = new PreferenceSwitch("输入时自动显示上下文补全");
  completion->setObjectName("settingsEditorCompletion");
  completion->setChecked(settings.editorCompletion);

  auto *prefix = new quesail::ui::NumberInput;
  prefix->setObjectName("settingsCompletionMinPrefix");
  prefix->setRange(1, 4);
  prefix->setValue(settings.completionMinPrefix);
  auto *completionDelay = new quesail::ui::NumberInput;
  completionDelay->setObjectName("settingsCompletionTriggerDelayMs");
  completionDelay->setRange(0, 2000);
  completionDelay->setSingleStep(50);
  completionDelay->setSuffix(QStringLiteral(" ms"));
  completionDelay->setValue(settings.completionTriggerDelayMs);
  auto *lineSpacing = new quesail::ui::DecimalInput;
  lineSpacing->setObjectName("settingsEditorLineSpacing");
  lineSpacing->setRange(1.0, 2.5);
  lineSpacing->setSingleStep(0.1);
  lineSpacing->setDecimals(2);
  lineSpacing->setSuffix(QStringLiteral(" x"));
  lineSpacing->setValue(settings.editorLineSpacing);
  editor->addRow("行距倍率", lineSpacing);
  auto *appearancePreview = new SqlReadOnlyView;
  appearancePreview->setObjectName("settingsSqlAppearancePreview");
  appearancePreview->setFormattingEnabled(false);
  appearancePreview->setFixedHeight(108);
  appearancePreview->setSourceSql("-- SQL 字体预览\nSELECT '数据库' AS name, 42 AS value;");
  editor->addRow("字体预览", appearancePreview, {}, true);
  const auto refreshAppearance = [=, &dialog] {
    setSqlTextAppearance(dialog, family->currentData().toString(), font->value(), indent->value());
  };
  const auto syncEditorFontCombos = [family, generalEditorFontCombo](const QString &fam) {
    const QSignalBlocker b1(family), b2(generalEditorFontCombo);
    if (const int i1 = family->findData(fam); i1 >= 0) family->setCurrentIndex(i1);
    if (const int i2 = generalEditorFontCombo->findData(fam); i2 >= 0) generalEditorFontCombo->setCurrentIndex(i2);
  };
  QObject::connect(family, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, [family, syncEditorFontCombos, refreshAppearance] { syncEditorFontCombos(family->currentData().toString()); refreshAppearance(); });
  QObject::connect(generalEditorFontCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, [generalEditorFontCombo, syncEditorFontCombos, refreshAppearance] { syncEditorFontCombos(generalEditorFontCombo->currentData().toString()); refreshAppearance(); });
  QObject::connect(font, QOverload<int>::of(&QSpinBox::valueChanged), &dialog, [generalEditorFontSize, refreshAppearance](int v) { const QSignalBlocker b(generalEditorFontSize); generalEditorFontSize->setValue(v); refreshAppearance(); });
  QObject::connect(generalEditorFontSize, QOverload<int>::of(&QSpinBox::valueChanged), &dialog, [font, refreshAppearance](int v) { const QSignalBlocker b(font); font->setValue(v); refreshAppearance(); });
  QObject::connect(indent, QOverload<int>::of(&QSpinBox::valueChanged), &dialog, refreshAppearance);
  refreshAppearance();
  auto *appearanceNote = new QLabel("字体和字号应用于查询、编辑器、SQL 预览与执行消息。");
  appearanceNote->setWordWrap(true);
  editor->addNote(appearanceNote);
  editor->section("补全");
#ifdef Q_OS_MACOS
  editor->addRow(completion, "按 F6、Option+Space、Option+/、Option+Esc 或 Ctrl+Space 可手动触发。");
#else
  editor->addRow(completion, "按 F6、Ctrl+Space、Alt+/ 或 Alt+Esc 可手动触发。");
#endif
  auto *uppercaseOnSpace = new PreferenceSwitch("按空格时将常用 SQL 关键字转为大写");
  uppercaseOnSpace->setObjectName("settingsUppercaseKeywordsOnSpace");
  uppercaseOnSpace->setChecked(settings.uppercaseKeywordsOnSpace);
  editor->addRow(uppercaseOnSpace, "仅处理光标前的完整关键字，跳过注释、字符串和带引号的名称。");
  auto *smartFullwidthPunctuation = new PreferenceSwitch("自动转换 SQL 代码区的中文全角标点");
  smartFullwidthPunctuation->setObjectName("settingsSmartFullwidthPunctuation");
  smartFullwidthPunctuation->setChecked(settings.smartFullwidthPunctuation);
  editor->addRow(smartFullwidthPunctuation, "输入中文全角分号、逗号、括号和比较符号时自动转为英文半角，跳过字符串、注释和带引号的名称。");
  auto *autoCloseBracketsAndQuotes = new PreferenceSwitch("自动闭合括号和引号");
  autoCloseBracketsAndQuotes->setObjectName("settingsAutoCloseBracketsAndQuotes");
  autoCloseBracketsAndQuotes->setChecked(settings.autoCloseBracketsAndQuotes);
  editor->addRow(autoCloseBracketsAndQuotes, "输入括号或引号时自动补全右半边、支持选中文本包裹与退格成对删除，跳过注释与已有字符串内部。");
  auto *acceptOnEnter = new PreferenceSwitch("回车键接受补全");
  acceptOnEnter->setObjectName("settingsCompletionAcceptOnEnter");
  acceptOnEnter->setChecked(settings.completionAcceptOnEnter);
  editor->addRow(acceptOnEnter, "关闭后，候选列表显示时按回车换行，按 Tab 接受候选。");
  auto *qualifyWithAlias = new PreferenceSwitch("补全查询字段时带上表别名");
  qualifyWithAlias->setObjectName("settingsCompletionQualifyWithAlias");
  qualifyWithAlias->setChecked(settings.completionQualifyWithAlias);
  editor->addRow(qualifyWithAlias, "例如，FROM users u 中的 name 会补全为 u.name。关闭后只在需要区分字段时添加前缀。");
  auto *sequenceNames = new PreferenceSwitch("自动补全时提示 Oracle 序列名");
  sequenceNames->setObjectName("settingsCompletionSequenceNames");
  sequenceNames->setChecked(settings.completionSequenceNames);
  editor->addRow(sequenceNames, "关闭后仍可按 F6 查找序列。输入序列名和点号后仍会提示 NEXTVAL 和 CURRVAL。");
  auto *prefixOnly = new PreferenceSwitch("仅在输入名称前缀时自动补全");
  prefixOnly->setObjectName("settingsCompletionPrefixOnly");
  prefixOnly->setChecked(settings.completionPrefixOnly);
  editor->addRow(prefixOnly, "开启后，空格、句点、逗号和左括号等符号不再自动弹出列表。仍可通过快捷键手动补全。");
  editor->addRow("自动补全的最短前缀", prefix);
  editor->addRow("自动补全激活延迟", completionDelay);
  auto *hoverDdlPreview = new PreferenceSwitch("悬停 SQL 标识符时预览对象定义");
  hoverDdlPreview->setObjectName("settingsHoverDdlPreview");
  hoverDdlPreview->setChecked(settings.hoverDdlPreview);
  editor->addRow(hoverDdlPreview);
  const auto tplSettings = quesail::loadLiveTemplateSettings();
  editor->section("自动替换与实时模板");
  auto *tplEnabled = new PreferenceSwitch("启用实时模板（Tab 展开）");
  tplEnabled->setObjectName("settingsLiveTemplatesEnabled");
  tplEnabled->setChecked(tplSettings.liveTemplatesEnabled);
  editor->addRow(tplEnabled);
  auto *tplSpaceReplace = new PreferenceSwitch("启用空格自动替换（如 sf + 空格）");
  tplSpaceReplace->setObjectName("settingsAutoReplaceOnSpace");
  tplSpaceReplace->setChecked(tplSettings.autoReplaceOnSpace);
  editor->addRow(tplSpaceReplace, "短语缩写仅在安全位置生效；多行模板默认仅 Tab 展开。");
  auto *tplFollowCase = new PreferenceSwitch("展开关键字跟随 SQL 格式化大小写");
  tplFollowCase->setObjectName("settingsLiveTemplatesFollowCase");
  tplFollowCase->setChecked(tplSettings.followKeywordCase);
  editor->addRow(tplFollowCase);
  auto *tplInCompletion = new PreferenceSwitch("在自动补全中显示模板与缩写");
  tplInCompletion->setObjectName("settingsLiveTemplatesInCompletion");
  tplInCompletion->setChecked(tplSettings.showInCompletion);
  editor->addRow(tplInCompletion);
  auto *manageTplBtn = new quesail::ui::PushButton("管理自动替换与模板");
  manageTplBtn->setObjectName("settingsManageLiveTemplates");
  QObject::connect(manageTplBtn, &QPushButton::clicked, &dialog, [&dialog] {
    quesail::ui::LiveTemplateManagerDialog dlg(&dialog);
    dlg.exec();
  });
  editor->addRow("模板库", manageTplBtn);
  editor->section("静态检查与内联提示");
  auto *sqlStaticLint = new PreferenceSwitch("启用 SQL 静态规则检查");
  sqlStaticLint->setObjectName("settingsSqlStaticLint");
  sqlStaticLint->setChecked(settings.sqlStaticLintEnabled);
  editor->addRow(sqlStaticLint, "在后台语法校验基础上提示常见反模式，例如 SELECT *、缺少 WHERE 的写入或未使用的 CTE。");
  auto *sqlInlayHints = new PreferenceSwitch("显示 SQL 内联提示");
  sqlInlayHints->setObjectName("settingsSqlInlayHints");
  sqlInlayHints->setChecked(settings.sqlInlayHintsEnabled);
  editor->addRow(sqlInlayHints, "在行尾以轻量标签显示可展开的列清单或 INSERT 参数位置提示。");
  auto *sqlLintDisabledRules = new quesail::ui::TextInput;
  sqlLintDisabledRules->setObjectName("settingsSqlLintDisabledRules");
  sqlLintDisabledRules->setPlaceholderText("例如 lint.select_star, lint.missing_where");
  sqlLintDisabledRules->setText(settings.sqlLintDisabledRules.join(QStringLiteral(", ")));
  editor->addRow("禁用的 Lint 规则", sqlLintDisabledRules, "使用逗号分隔规则 ID，列出的规则将不再提示。");
  auto *sqlLintRuleConfigJson = new quesail::ui::TextInput;
  sqlLintRuleConfigJson->setObjectName("settingsSqlLintRuleConfigJson");
  sqlLintRuleConfigJson->setPlaceholderText("{\"QSQL001\":\"off\",\"QSQL006\":\"error\"}");
  sqlLintRuleConfigJson->setText(settings.sqlLintRuleConfigJson);
  editor->addRow("规则级别 JSON 配置", sqlLintRuleConfigJson, "覆盖内置 SQL 检查规则级别，支持 error / warning / info / hint / off。");
  editor->section("数据库调试");
  auto *debugKeymap = new quesail::ui::Select;
  debugKeymap->setObjectName("settingsDebugKeymap");
  debugKeymap->addItems({"VS Code（F5 / F10 / F11）", "传统 IDE（F9 / F8 / F7）"});
  debugKeymap->setCurrentIndex(QSettings().value("debugger/keymap",0).toInt()==1?1:0);
  editor->addRow("数据库调试快捷键",debugKeymap);
  auto *query = formPage();
  query->section("新查询默认值");
  auto *rowLimit = new quesail::ui::Select;
  rowLimit->setObjectName("settingsQueryRowLimit");
  for (int n : {1000, 5000, 10000})
    rowLimit->addItem(quesail::trText(QStringLiteral("%1 行")).arg(n), n);
  rowLimit->setCurrentIndex(rowLimit->findData(settings.queryRowLimit));
  query->addRow("新查询默认缓存行数", rowLimit);
  auto *resultLayout = new quesail::ui::Select;
  resultLayout->setObjectName("settingsResultLayout");
  resultLayout->addItems({"结果在下方", "结果在右侧"});
  resultLayout->setCurrentIndex(settings.resultsBeside ? 1 : 0);
  query->addRow("结果布局", resultLayout, "新建查询使用此布局。");
  query->section("SQL 执行上限");
  auto *queryStatements = new quesail::ui::NumberInput;
  queryStatements->setObjectName("settingsQueryStatementLimit");
  queryStatements->setRange(1, quesail::sql::maxQueryStatements);
  queryStatements->setValue(settings.queryStatementLimit);
  queryStatements->setSuffix(" 条");
  query->addRow("查询页每次最多执行", queryStatements, "适用于一次运行的 SQL 批次。");
  auto *fileStatements = new quesail::ui::NumberInput;
  fileStatements->setObjectName("settingsSqlFileStatementLimit");
  fileStatements->setRange(1, quesail::maxSqlFileStatements);
  fileStatements->setValue(settings.sqlFileStatementLimit);
  fileStatements->setSuffix(" 条");
  query->addRow("每个 SQL 文件最多执行", fileStatements, "适用于从连接、数据库或模式执行的 SQL 文件。");
  query->section("表数据与方言");
  auto addQuerySwitch = [&](const QString &title, const char *objName, bool checked, const QString &hint = {}) {
    auto *sw = new PreferenceSwitch(title);
    sw->setObjectName(QString::fromLatin1(objName));
    sw->setChecked(checked);
    if (hint.isEmpty()) query->addRow(sw);
    else query->addRow(sw, hint);
    return sw;
  };
  auto *defaultTablePkSortDesc = addQuerySwitch("打开表时默认按主键降序排序", "settingsDefaultTablePkSortDesc", settings.defaultTablePkSortDescending, "仅在未配置自定义排序时生效；仍可随时手动切换升降序。");
  auto *damengVarcharUnit = new quesail::ui::Select;
  damengVarcharUnit->setObjectName("settingsDamengVarcharUnit");
  damengVarcharUnit->addItem("自动保持", QStringLiteral("auto"));
  damengVarcharUnit->addItem("CHAR", QStringLiteral("CHAR"));
  damengVarcharUnit->addItem("BYTE", QStringLiteral("BYTE"));
  const int dmUnitIdx = damengVarcharUnit->findData(settings.damengVarcharUnit);
  damengVarcharUnit->setCurrentIndex(dmUnitIdx >= 0 ? dmUnitIdx : 0);
  query->addRow("达梦 VARCHAR 长度单位", damengVarcharUnit);
  auto *minimalQuoting = addQuerySwitch("生成 SQL 仅对必要标识符加引号", "settingsMinimalSqlQuoting", settings.minimalSqlIdentifierQuoting, "保留字、特殊字符及需区分大小写的名称仍自动加引号。");
  auto *showGridComments = addQuerySwitch("在结果与数据表列头显示字段注释", "settingsShowGridColumnComments", settings.showGridColumnComments);
  auto *gridTypeColorCoding = addQuerySwitch("表格按数据类型着色", "settingsGridTypeColorCoding", settings.gridTypeColorCoding, "开启后，查询结果与表数据按日期时间、数值、布尔和二进制类型区分颜色；默认关闭。");
  auto *freezeTransposedColumns = addQuerySwitch("行转列时默认冻结字段名与类型列", "settingsFreezeTransposedColumns", settings.freezeTransposedFieldColumns, "开启后，横向滚动行转列结果或表数据时，字段名与类型列保持固定不动。");
  auto *explicitColumnQueryEdit = addQuerySwitch("允许显式列查询编辑结果集", "settingsAllowExplicitColumnQueryEditing", settings.allowExplicitColumnQueryEditing, "开启后，单表显式列出纯列名（无别名或表达式）且包含主键列的 SELECT 查询也可直接行内编辑。");
  auto *queryContinueOnError = addQuerySwitch("多条 SQL 执行出错时继续执行", "settingsQueryContinueOnError", settings.queryContinueOnError, "默认关闭（出错即停止）；开启后新建查询默认在出错时继续执行后续语句，也可在查询页单独切换。");
  auto *preferDedicatedWorkbench = addQuerySwitch("NoSQL / 专用引擎新建查询时默认打开专用工作台", "settingsPreferDedicatedWorkbench", settings.preferDedicatedWorkbenchOnNewQuery, "开启后，对搜索、MongoDB、图和时序引擎点击“新建查询”将优先打开对应工作台；消息队列与 KV/配置中心默认直达工作台。");
  auto *maxColWidth = new quesail::ui::NumberInput; maxColWidth->setObjectName("settingsMaxGridColumnWidth"); maxColWidth->setRange(120, 1200); maxColWidth->setSingleStep(20); maxColWidth->setSuffix(QStringLiteral(" px")); maxColWidth->setValue(qBound(120, settings.maxGridColumnWidth, 1200));
  query->addRow("表格自适应最大列宽", maxColWidth, "查询结果与表数据表格根据内容自动调整列宽时的单列上限（像素）。");
  const auto gridAppearanceControls = quesail::ui::appendGridAppearanceSettingsRows(query->parentWidget(), [query](const QString &l, QWidget *w, const QString &h) { query->addRow(l, w, h); }, settings);
  auto *formatting = new QWidget; auto *layout = new QVBoxLayout(formatting);
  formatting->setObjectName("settingsPage");
  layout->setContentsMargins(2, 3, 0, 5);
  layout->setSpacing(9);
  settingsPages->addWidget(formatting);
  auto *metadata = formPage();
  metadata->section("目录缓存");
  auto *autoMetadata = new PreferenceSwitch("自动同步数据库元数据");
  autoMetadata->setObjectName("settingsAutoMetadata");
  autoMetadata->setChecked(settings.autoMetadata);
  metadata->addRow(autoMetadata, "无需手动打开连接，按需自动后台刷新；缓存过期后暂停缺失对象检查。"); auto *idleSessionTimeout = addIdleSessionTimeoutRow(metadata, settings);
  auto *cost = formPage();
  cost->section("规划预算");
  auto numberSetting = [&](const QString &label, const QString &key, int min,
                           int max, int value) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(key);
    input->setRange(min, max);
    input->setValue(value);
    cost->addRow(label, input);
    return input;
  };
  auto *assumed =
      numberSetting("缺少统计时的表行数", "settingsOptimizerAssumedRows", 0,
                    1000000000, settings.optimizerAssumedRows);
  auto *operatorMemory =
      numberSetting("算子内存预算（MiB）", "settingsOptimizerMemoryMiB", 1,
                    4096, settings.optimizerMemoryMiB);
  auto *planningTime =
      numberSetting("搜索时间上限（ms）", "settingsOptimizerTimeMs", 50, 10000,
                    settings.optimizerTimeMs);
  auto *groups = numberSetting("Memo 等价组上限", "settingsOptimizerGroups", 32,
                               8192, settings.optimizerGroups);
  auto *memoMemory =
      numberSetting("搜索空间预算（MiB）", "settingsOptimizerMemoMiB", 1, 256,
                    settings.optimizerMemoMiB);
  cost->section("成本权重");
  auto weightSetting = [&](const QString &label, const QString &key,
                           double value) {
    auto *input = new quesail::ui::DecimalInput;
    input->setObjectName(key);
    input->setRange(0, 1000000);
    input->setDecimals(6);
    input->setValue(value);
    cost->addRow(label, input);
    return input;
  };
  auto *cpuWeight = weightSetting("CPU 相对权重", "settingsOptimizerCpuWeight",
                                  settings.optimizerCpuWeight);
  auto *ioWeight = weightSetting("页 I/O 相对权重", "settingsOptimizerIoWeight",
                                 settings.optimizerIoWeight);
  auto *memoryWeight =
      weightSetting("内存相对权重 / 字节", "settingsOptimizerMemoryWeight",
                    settings.optimizerMemoryWeight);
  cost->section("优化规则");
  auto ruleSetting = [&](const QString &label, const QString &key, bool value) {
    auto *input = new PreferenceSwitch(label);
    input->setObjectName(key);
    input->setChecked(value);
    cost->addRow(input);
    return input;
  };
  auto *filterRule = ruleSetting("过滤优化", "settingsOptimizerFilterPushdown",
                                 settings.optimizerFilterPushdown);
  filterRule->setToolTip("过滤下推、恒真条件移除和受限的常量空结果化简。");
  auto *commuteRule = ruleSetting("内连接交换", "settingsOptimizerJoinCommute",
                                  settings.optimizerJoinCommute);
  auto *associateRule =
      ruleSetting("内连接结合", "settingsOptimizerJoinAssociate",
                  settings.optimizerJoinAssociate);
  auto *hepRule=ruleSetting("启发式规则预处理（Hep）","settingsOptimizerHep",settings.optimizerHep);
  hepRule->setToolTip("有界规则程序：合并过滤、移除恒等投影 / 重复排序、合并常量分页、按已知唯一键移除冗余 DISTINCT。");
  auto *costNote = new QLabel(
      "这些默认值应用于之后打开的本地优化窗口。成本是通用相对值，不是毫秒或服务"
      "端 "
      "COST；达到预算会保留已完成的计划。目录统计在已连接时随元数据静默更新。");
  costNote->setWordWrap(true);
  cost->addNote(costNote);
  auto *safety = formPage();
  auto safetySection = buildSqlSafetySettingsSection(safety, &dialog, settings);

  auto *ssh = formPage();
  ssh->section("SSH 会话默认值");
  const auto sshNumber = [&](const QString &label, const char *name, int value, int minimum, int maximum) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(name);
    input->setRange(minimum, maximum);
    input->setValue(value);
    input->setSuffix(" 秒");
    ssh->addRow(label, input);
    return input;
  };
  auto *sshConnect = sshNumber("连接超时", "settingsSshConnectTimeout", settings.sshDefaults.connectTimeout, 1, 60);
  auto *sshOperation = sshNumber("操作超时", "settingsSshOperationTimeout", settings.sshDefaults.operationTimeout, 1, 300);
  auto *sshKeepAlive = sshNumber("保活间隔", "settingsSshKeepAlive", settings.sshDefaults.keepAliveSeconds, 0, 3600);
  sshKeepAlive->setSpecialValueText("关闭");
  sshKeepAlive->setToolTip("Keepalive。设为关闭时停止发送 SSH 保活消息。");
  auto *sshCompression = new PreferenceSwitch("启用 SSH 压缩");
  sshCompression->setObjectName("settingsSshCompression");
  sshCompression->setChecked(settings.sshDefaults.compression);
  ssh->addRow(sshCompression);
  auto *sshNote = new QLabel("默认值用于新打开的 SSH 会话。每个连接可在自己的设置中覆盖这些值。");
  sshNote->setWordWrap(true);
  ssh->addNote(sshNote);
  ssh->section("终端光标");
  auto *sshCursor = new quesail::ui::Select;
  sshCursor->setObjectName("settingsSshCursorStyle");
  sshCursor->addItem("跟随远端", int(SshCursorStyle::Remote));
  sshCursor->addItem("方块 (Block)", int(SshCursorStyle::Block));
  sshCursor->addItem("竖线 (Line)", int(SshCursorStyle::Bar));
  sshCursor->addItem("下划线 (Underline)", int(SshCursorStyle::Underline));
  sshCursor->setCurrentIndex(sshCursor->findData(int(settings.sshCursorStyle)));
  ssh->addRow("光标样式", sshCursor);
  auto *sshBlink = new PreferenceSwitch("光标闪烁");
  sshBlink->setObjectName("settingsSshCursorBlink");
  sshBlink->setChecked(settings.sshCursorBlink);
  ssh->addRow(sshBlink);

  auto *console = formPage();
  using Console = DatabaseConsoleSettings;
  const auto consoleNumber = [&](const QString &label, const char *name, int value,
                                 int minimum, int maximum, const QString &suffix) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(name);
    input->setRange(minimum, maximum);
    input->setValue(value);
    input->setSuffix(suffix);
    console->addRow(label, input);
    return input;
  };
  const auto &consoleSettings = settings.databaseConsole;
  console->section("输入");
  auto *consoleInputFont = consoleNumber("输入字号", "settingsConsoleInputFontSize", consoleSettings.inputFontSize,
                                        Console::minFontSize, Console::maxFontSize, " pt");
  auto *consoleInputLines = consoleNumber("单条命令最多行数", "settingsConsoleInputLines", consoleSettings.inputLines,
                                         1, Console::maxInputLines, " 行");
  console->section("输出");
  auto *consoleOutputFont = consoleNumber("输出字号", "settingsConsoleOutputFontSize", consoleSettings.outputFontSize,
                                         Console::minFontSize, Console::maxFontSize, " pt");
  auto *consoleResultRows = consoleNumber("每个查询结果最多显示行数", "settingsConsoleResultRows", consoleSettings.resultRows,
                                         1, Console::maxResultRows, " 行");
  auto *consoleRetainedLines = consoleNumber("保留的输出行数", "settingsConsoleRetainedLines", consoleSettings.retainedLines,
                                             1, Console::maxRetainedLines, " 行");
  auto *consoleNote = new QLabel("输出包含执行过的命令、结果和错误。达到保留上限后，最早的输出会被清除。");
  consoleNote->setWordWrap(true);
  console->addNote(consoleNote);

  auto *navigation = formPage();
  navigation->section("导航树");
  const auto navigationSwitch = [navigation](const QString &label, const char *name, bool checked) {
    auto *option = new PreferenceSwitch(label);
    option->setObjectName(name);
    option->setChecked(checked);
    navigation->addRow(option);
    return option;
  };
  const auto &navigationSettings = settings.objectNavigation;
  auto *showSystemObjects = navigationSwitch("显示系统对象", "settingsNavigationShowSystemObjects",
                                              navigationSettings.showSystemObjects);
  auto *showColumns = navigationSwitch("显示字段", "settingsNavigationShowColumns",
                                         navigationSettings.showColumns);
  auto *showCounts = navigationSwitch("显示对象数量", "settingsNavigationShowCounts",
                                        navigationSettings.showCounts);
  auto *prefetchCounts = navigationSwitch("展开父节点时提前读取子目录数量",
                                         "settingsNavigationPrefetchCounts", navigationSettings.prefetchCounts);
  prefetchCounts->setEnabled(showCounts->isChecked());
  QObject::connect(showCounts, &QCheckBox::toggled, prefetchCounts, &QWidget::setEnabled);
  auto *showTableRowCounts = navigationSwitch("显示表估算行数", "settingsNavigationShowTableRowCounts",
                                              navigationSettings.showTableRowCounts);
  showTableRowCounts->setEnabled(showCounts->isChecked());
  QObject::connect(showCounts, &QCheckBox::toggled, showTableRowCounts, &QWidget::setEnabled);
  auto *showComments = navigationSwitch("显示对象注释", "settingsNavigationShowComments",
                                          navigationSettings.showComments);
  auto *hiddenTablePrefixes = new quesail::ui::TextInput;
  hiddenTablePrefixes->setObjectName("settingsNavigationHiddenTablePrefixes");
  hiddenTablePrefixes->setPlaceholderText("例如 t_, tb_, sys_");
  hiddenTablePrefixes->setText(navigationSettings.hiddenTablePrefixes);
  navigation->addRow("隐藏表名前缀", hiddenTablePrefixes, "逗号分隔；仅影响导航树展示名称，不影响 SQL 与表名复制。");
  auto *catalogLimit = new quesail::ui::NumberInput;
  catalogLimit->setObjectName("settingsNavigationCatalogObjectLimit");
  catalogLimit->setRange(100, 50000);
  catalogLimit->setSingleStep(500);
  catalogLimit->setValue(qBound(100, navigationSettings.catalogObjectLimit, 50000));
  catalogLimit->setSuffix(" 条");
  navigation->addRow("单目录默认加载上限", catalogLimit, "每个连接或分组还可单独覆盖此上限（最大 50,000）。");

  SqlFormattingSettingsPanel *formatPanel =
      buildSqlFormattingSettingsPanel(formatting, &dialog, settings, [&state, settingsPages, formatting] {
        state.debounce.stop();
        ++state.generation;
        if (state.cancel)
          state.cancel->store(true);
        if (state.profiles && settingsPages->currentWidget() == formatting)
          state.debounce.start();
      });
  auto *pages = formatPanel->categoryTabs;
  auto *previewSource = formatPanel->previewSource; auto *preview = formatPanel->previewView;
  auto *status = formatPanel->statusLabel;
  auto editorBehaviorSection = buildEditorBehaviorSettingsSection(editor, &dialog, settings, minimalQuoting, formatPanel->formatOnSaveCheck);

  auto *aiScroll = quesail::ui::preferenceScroll(new QWidget);
  aiScroll->setProperty("preferenceTitle", "AI 模型配置");
  aiScroll->setProperty("preferenceDetail", "API 密钥 Claude Codex 重试 查询结果 目标编辑器 SQL 执行上限 语句 审核 Skill 全局指令 Prompt 模板");
  settingsPages->addWidget(aiScroll);
  auto *mcpContainer = new QWidget;
  auto *mcpLayout = new QVBoxLayout(mcpContainer);
  mcpLayout->setContentsMargins(0, 0, 0, 0);
  mcpContainer->setProperty("preferenceTitle", "MCP 服务与权限");
  mcpContainer->setProperty("preferenceDetail", "stdio HTTP Codex Claude Cursor VS Code 工具能力 调用历史 查询超时 语句上限 连接授权 数据库范围");
  settingsPages->addWidget(mcpContainer);
  AboutSettingsPageHandle aboutHandle;
  aboutHandle = createAboutSettingsPage({
      [&state, &aboutHandle] {
        auto s = state.settings;
        if (aboutHandle.debugLogSwitch) s.debugLogEnabled = aboutHandle.debugLogSwitch->isChecked();
        return s;
      },
      [&state](const ApplicationSettings &imported) {
        state.settings = imported;
        saveApplicationSettings(state.path, imported);
        if (state.prepare) state.prepare(aboutSettingsCategory);
        if (state.applySettings) state.applySettings(state.settings);
      },
      [&state](bool enabled) {
        if (!state.suppressPreview)
          quesail::setLogLevel(enabled ? quesail::LogLevel::Debug : quesail::LogLevel::Info);
      },
      QFileInfo(state.path).absolutePath()});
  settingsPages->addWidget(aboutHandle.scrollArea);

  const auto loadPage = [&state, aiScroll, mcpLayout](int category) {
    if (!state.profiles) return;
    if (category == aiSettingsCategory && !state.aiVisited) {
      const int version = state.version();
      if (!state.aiPage) {
        state.aiPage = createAiModelsPage(state.path, state.secrets, state.saveAi);
        aiScroll->setWidget(state.aiPage);
      } else if (version < 0 || version != state.aiVersion) {
        reloadAiModelsPage(state.aiPage);
      }
      state.aiVersion = version;
      state.aiVisited = true;
    }
    if (category == mcpSettingsCategory && !state.mcpVisited) {
      const int version = state.version();
      if (!state.mcpPage || !reuseAgentMcpSettings(state.mcpPage, *state.profiles,
              version < 0 || version != state.mcpVersion, state.connection, state.database)) {
        delete state.mcpPage;
        state.mcpPage = createAgentMcpSettings(state.runtime, *state.profiles, state.saveMcp,
                                              state.connection, state.database);
        mcpLayout->addWidget(state.mcpPage);
      }
      state.mcpVersion = version;
      state.mcpVisited = true;
    }
  };

  auto *footer = new QFrame;
  footer->setObjectName("settingsFooter");
  auto *footerLayout = new QHBoxLayout(footer);
  footerLayout->setContentsMargins(16, 9, 19, 9);
  auto *applyFeedback = new QLabel(footer);
  applyFeedback->setObjectName("settingsApplyFeedback");
  applyFeedback->setVisible(false);
  auto *applyFeedbackTimer = new QTimer(&dialog);
  applyFeedbackTimer->setSingleShot(true);
  applyFeedbackTimer->setInterval(3500);
  QObject::connect(applyFeedbackTimer, &QTimer::timeout, &dialog, [applyFeedback] {
    applyFeedback->clear();
    applyFeedback->setVisible(false);
  });
  auto *buttons = new quesail::ui::FormButtons;
  buttons->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  auto *applyButton = new quesail::ui::PushButton(quesail::trText("应用"), footer);
  applyButton->setObjectName("settingsApplyButton");
  applyButton->setToolTip("立即保存并应用当前配置，不关闭首选项窗口");
  applyButton->setAutoDefault(false);
  applyButton->setDefault(false);
  for (auto *button : buttons->buttons()) {
    if (auto *push = qobject_cast<QPushButton*>(button)) {
      push->setAutoDefault(false);
      push->setDefault(false);
    }
  }
  footerLayout->setSpacing(8);
  footerLayout->addWidget(applyFeedback);
  footerLayout->addStretch(1);
  footerLayout->addWidget(applyButton);
  footerLayout->addWidget(buttons);
  root->addWidget(footer);
  quesail::ui::applyApplicationSettingsTooltips(dialog);
  struct SettingMatch {
    int category;
    int formatTab;
    QWidget* row;
    QString title;
    QString terms;
  };
  QVector<SettingMatch> settingMatches;
  for (int i = 0; i < settingsPages->count(); ++i) {
    const auto name = categories->item(i)->text();
    settingMatches.push_back({i, -1, nullptr, name, name});
    auto *page = settingsPages->widget(i);
    auto rows = page->findChildren<QWidget*>();
    rows.prepend(page);
    for (auto *row : rows) {
      const auto title = row->property("preferenceTitle").toString();
      if (title.isEmpty()) continue;
      int tab = -1;
      for (int j = 0; j < pages->count(); ++j) {
        if (pages->widget(j)->isAncestorOf(row)) {
          tab = j;
          break;
        }
      }
      const auto detail = row->property("preferenceDetail").toString();
      const auto section = tab >= 0 ? name + " · " + pages->tabText(tab) : name;
      const auto* target = row->focusProxy();
      const auto help = target ? target->toolTip() : QString{};
      settingMatches.push_back({i, tab, row, title + "    ·    " + section,
                                  title + ' ' + quesail::trText(title) + ' ' + detail + ' ' + quesail::trText(detail) + ' ' + help + ' ' + name});
    }
  }

  const auto showCategory = [=](int index) {
    if (index < 0) return;
    loadPage(index);
    contentPages->setCurrentWidget(settingsPages);
    settingsPages->setCurrentIndex(index);
    pageTitle->setText(categories->item(index)->text());
  };
  QObject::connect(categories, &QListWidget::currentRowChanged, &dialog, [=](int index) {
    search->clear();
    showCategory(index);
  });
  QObject::connect(search, &QLineEdit::textChanged, &dialog, [=](const QString& text) {
    const auto words = text.simplified().split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) {
      showCategory(categories->currentRow());
      return;
    }
    searchResults->clear();
    for (int i = 0; i < settingMatches.size(); ++i) {
      const auto& item = settingMatches.at(i);
      const auto matched = std::all_of(words.cbegin(), words.cend(), [&](const QString& word) {
        return item.terms.contains(word, Qt::CaseInsensitive);
      });
      if (!matched) continue;
      auto *result = new QListWidgetItem(categories->item(item.category)->icon(), item.title);
      result->setData(Qt::UserRole, i);
      searchResults->addItem(result);
    }
    pageTitle->setText("搜索结果");
    if (searchResults->count()) {
      searchResults->setCurrentRow(0);
      contentPages->setCurrentWidget(searchResults);
    } else {
      contentPages->setCurrentWidget(emptyResults);
    }
  });
  const auto openResult = [=, &dialog](QListWidgetItem* result) {
    if (!result || contentPages->currentWidget() != searchResults) return;
    const auto match = settingMatches.at(result->data(Qt::UserRole).toInt());
    search->clear();
    categories->setCurrentRow(match.category);
    if (match.formatTab >= 0)
      pages->setCurrentIndex(match.formatTab);
    if (!match.row) {
      categories->setFocus();
      return;
    }
    QTimer::singleShot(0, &dialog, [row = match.row] {
      for (auto* parent = row->parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto* scroll = qobject_cast<QScrollArea*>(parent)) {
          scroll->ensureWidgetVisible(row, 0, 12);
          break;
        }
      }
      if (row->focusProxy() && row->focusProxy()->isEnabled())
        row->setFocus(Qt::TabFocusReason);
    });
  };
  QObject::connect(searchResults, &QListWidget::itemClicked, &dialog, openResult);
  QObject::connect(searchResults, &QListWidget::itemActivated, &dialog, openResult);
  QObject::connect(search, &QLineEdit::returnPressed, &dialog, [=] { openResult(searchResults->currentItem()); });
  auto *settingsFind = new QShortcut(QKeySequence::Find, &dialog);
  QObject::connect(settingsFind, &QShortcut::activated, &dialog, [search] {
    search->setFocus();
    search->selectAll();
  });

  state.debounce.setSingleShot(true);
  state.debounce.setInterval(200);
  const auto refresh = [&state, settingsPages, formatting] {
    state.debounce.stop();
    ++state.generation;
    if (state.cancel)
      state.cancel->store(true);
    if (state.profiles && settingsPages->currentWidget() == formatting)
      state.debounce.start();
  };
  QObject::connect(settingsPages, &QStackedWidget::currentChanged, &dialog, refresh);
  QObject::connect(&state.debounce, &QTimer::timeout, &dialog,
                   [&state, &dialog, formatPanel, previewSource, preview, status] {
    try {
      const auto style = formatPanel->currentEditorStyle();
      const auto effDialect = formatPanel->previewDialect(state.dialect);
      preview->setDialect(effDialect);
      QString beforeSource = previewSource->currentIndex() == 0
                                 ? (state.sample ? state.sample() : QString{}).left(12000)
                                 : sqlFormatExample(effDialect, previewSource->currentIndex());
      if (beforeSource.trimmed().isEmpty())
        beforeSource = "select a,b from items where a=1 and b>2;";
      const auto current = state.generation;
      const bool queued = startSqlFormatPreviewTask(
          effDialect, style, beforeSource, &dialog, &state.cancel,
          [&state, formatPanel, preview, status, current, style, beforeSource](const sc::FormatResult &r) {
            if (current != state.generation)
              return;
            if (r.ok()) {
              const QString afterSql = QString::fromStdString(r.sql);
              preview->setFormatStyle(style);
              preview->setSourceSql(afterSql);
              formatPanel->updateDiffView(beforeSource, afterSql);
              status->setText("预览已更新");
            } else
              status->setText(sqlFormatResultError(r));
          });
      if (!queued) {
        state.debounce.start();
        return;
      }
    } catch (const std::exception &e) {
      status->setText(QString::fromUtf8(e.what()));
    }
  });
  QObject::connect(previewSource,
                   qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                   refresh);
  QList<QWidget *> generalControls;
  for (int i = 0; i < aiSettingsCategory; ++i)
    generalControls += settingsPages->widget(i)->findChildren<QWidget *>();
  const auto snapshot = [generalControls, exportDirectory, sqlLintDisabledRules, debugLogSwitch = aboutHandle.debugLogSwitch] {
    QVector<std::function<void()>> restore;
    if (debugLogSwitch) {
      const bool val = debugLogSwitch->isChecked();
      restore.append([debugLogSwitch, val] {
        debugLogSwitch->setChecked(val);
        quesail::setLogLevel(val ? quesail::LogLevel::Debug : quesail::LogLevel::Info);
      });
    }
    restore.append([exportDirectory, value = exportDirectory->text()] { exportDirectory->setText(value); });
    restore.append([sqlLintDisabledRules, value = sqlLintDisabledRules->text()] { sqlLintDisabledRules->setText(value); });
    for (auto *control : generalControls) {
      if (auto *check = qobject_cast<QCheckBox *>(control))
        restore.append([check, value = check->isChecked()] { check->setChecked(value); });
      else if (auto *select = qobject_cast<QComboBox *>(control))
        restore.append([select, value = select->currentIndex()] { select->setCurrentIndex(value); });
      else if (auto *number = qobject_cast<QSpinBox *>(control))
        restore.append([number, value = number->value()] { number->setValue(value); });
      else if (auto *number = qobject_cast<QDoubleSpinBox *>(control))
        restore.append([number, value = number->value()] { number->setValue(value); });
    }
    return restore;
  };
  state.committedThemeMode = settings.themeMode;
  state.committedUiLanguage = settings.uiLanguage;
  state.committedUiFontFamily = settings.uiFontFamily;
  state.committedUiFontSize = qBound(10, settings.uiFontSize, 20);
  state.lastPreviewTheme = settings.themeMode;
  state.lastPreviewLang = settings.uiLanguage;
  state.lastPreviewUiFontFamily = settings.uiFontFamily;
  state.lastPreviewUiFontSize = qBound(10, settings.uiFontSize, 20);
  state.savedControls = snapshot();

  const auto applyLivePreview = [&state, &dialog](const QString &themeMode, const QString &uiLang,
                                                  const QString &uiFontFam, int uiFontPx) {
    if (state.suppressPreview)
      return;
    const int clampedPx = qBound(10, uiFontPx, 20);
    const bool themeChanged = (themeMode != state.lastPreviewTheme);
    const bool langChanged = (uiLang != state.lastPreviewLang);
    const bool fontChanged = (uiFontFam != state.lastPreviewUiFontFamily || clampedPx != state.lastPreviewUiFontSize);
    if (!themeChanged && !langChanged && !fontChanged)
      return;
    state.lastPreviewTheme = themeMode;
    state.lastPreviewLang = uiLang;
    state.lastPreviewUiFontFamily = uiFontFam;
    state.lastPreviewUiFontSize = clampedPx;
    if (state.previewAppearance) {
      state.previewAppearance(themeMode, uiLang, uiFontFam, clampedPx);
    } else {
      if (fontChanged)
        quesail::ui::setActiveUiFont(uiFontFam, clampedPx);
      if (themeChanged) {
        const QString resolved = quesail::ui::resolveThemeId(quesail::normalizeThemeSetting(themeMode));
        quesail::ui::setCurrentThemeId(resolved);
      }
      if (themeChanged || fontChanged) {
        quesail::ui::applyTheme(&dialog);
        quesail::ui::applyPreferencesTheme(dialog);
      }
      if (langChanged) {
        quesail::setCurrentUiLanguage(quesail::uiLanguageFromKey(uiLang));
        quesail::ui::retranslateWidgetTree(&dialog);
      }
    }
    if (themeChanged) {
      for (auto *ro : dialog.findChildren<SqlReadOnlyView *>())
        ro->refreshTheme();
      for (auto *ed : dialog.findChildren<SqlEditor *>())
        ed->refreshTheme();
    }
  };

  class ComboPopupPreviewFilter final : public QObject {
  public:
    ComboPopupPreviewFilter(QObject *parent, std::function<void()> onHide)
        : QObject(parent), onHide_(std::move(onHide)) {}

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
      if (event->type() == QEvent::Hide && onHide_)
        onHide_();
      return QObject::eventFilter(watched, event);
    }

  private:
    std::function<void()> onHide_;
  };

  struct PendingHoverPreview {
    QString themeMode, uiLang, uiFontFam;
    int uiFontPx = 13;
  };
  auto pendingHover = std::make_shared<PendingHoverPreview>();
  auto *hoverPreviewTimer = new QTimer(&dialog);
  hoverPreviewTimer->setSingleShot(true);
  hoverPreviewTimer->setInterval(100);
  QObject::connect(hoverPreviewTimer, &QTimer::timeout, &dialog, [applyLivePreview, pendingHover] {
    applyLivePreview(pendingHover->themeMode, pendingHover->uiLang,
                     pendingHover->uiFontFam, pendingHover->uiFontPx);
  });
  const auto scheduleHoverPreview = [hoverPreviewTimer, pendingHover](
      const QString &themeMode, const QString &uiLang, const QString &uiFontFam, int uiFontPx) {
    pendingHover->themeMode = themeMode;
    pendingHover->uiLang = uiLang;
    pendingHover->uiFontFam = uiFontFam;
    pendingHover->uiFontPx = uiFontPx;
    hoverPreviewTimer->start();
  };
  const auto revertHoverPreview = [hoverPreviewTimer, applyLivePreview, themeCombo, languageCombo, uiFontCombo, uiFontSize] {
    hoverPreviewTimer->stop();
    applyLivePreview(themeCombo->currentData().toString(), languageCombo->currentData().toString(),
                     uiFontCombo->currentData().toString(), uiFontSize->value());
  };
  QObject::connect(themeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                   [hoverPreviewTimer, applyLivePreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     hoverPreviewTimer->stop();
                     applyLivePreview(themeCombo->itemData(idx).toString(),
                                      languageCombo->currentData().toString(),
                                      uiFontCombo->currentData().toString(), uiFontSize->value());
                   });
  QObject::connect(themeCombo, qOverload<int>(&QComboBox::highlighted), &dialog,
                   [scheduleHoverPreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     scheduleHoverPreview(themeCombo->itemData(idx).toString(),
                                          languageCombo->currentData().toString(),
                                          uiFontCombo->currentData().toString(), uiFontSize->value());
                   });
  QObject::connect(languageCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                   [hoverPreviewTimer, applyLivePreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     hoverPreviewTimer->stop();
                     applyLivePreview(themeCombo->currentData().toString(),
                                      languageCombo->itemData(idx).toString(),
                                      uiFontCombo->currentData().toString(), uiFontSize->value());
                   });
  QObject::connect(languageCombo, qOverload<int>(&QComboBox::highlighted), &dialog,
                   [scheduleHoverPreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     scheduleHoverPreview(themeCombo->currentData().toString(),
                                          languageCombo->itemData(idx).toString(),
                                          uiFontCombo->currentData().toString(), uiFontSize->value());
                   });
  QObject::connect(uiFontCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                   [hoverPreviewTimer, applyLivePreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     hoverPreviewTimer->stop();
                     applyLivePreview(themeCombo->currentData().toString(),
                                      languageCombo->currentData().toString(),
                                      uiFontCombo->itemData(idx).toString(), uiFontSize->value());
                   });
  QObject::connect(uiFontCombo, qOverload<int>(&QComboBox::highlighted), &dialog,
                   [scheduleHoverPreview, themeCombo, languageCombo, uiFontCombo, uiFontSize](int idx) {
                     scheduleHoverPreview(themeCombo->currentData().toString(),
                                          languageCombo->currentData().toString(),
                                          uiFontCombo->itemData(idx).toString(), uiFontSize->value());
                   });
  QObject::connect(uiFontSize, qOverload<int>(&QSpinBox::valueChanged), &dialog,
                   [hoverPreviewTimer, applyLivePreview, themeCombo, languageCombo, uiFontCombo](int px) {
                     hoverPreviewTimer->stop();
                     applyLivePreview(themeCombo->currentData().toString(),
                                      languageCombo->currentData().toString(),
                                      uiFontCombo->currentData().toString(), px);
                   });
  const auto handleFontImport = [=, &dialog](bool forEditor) {
    const QString title = forEditor ? quesail::trText(QStringLiteral("导入编辑器字体")) : quesail::trText(QStringLiteral("导入界面字体"));
    const QString chosen = QFileDialog::getOpenFileName(&dialog, title, quesail::ui::defaultOpenDirectory(&dialog), quesail::trText(QStringLiteral("字体文件 (*.ttf *.otf *.ttc)")));
    if (chosen.isEmpty()) return;
    QString error;
    const QString imported = quesail::ui::importCustomUiFontFile(chosen, uiFontDataDir, &error);
    if (imported.isEmpty()) { quesail::ui::MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("导入字体失败")), error.isEmpty() ? quesail::trText(QStringLiteral("无法加载所选字体文件。")) : error); return; }
    const QString keepUi = forEditor ? uiFontCombo->currentData().toString() : imported, keepEd = forEditor ? imported : family->currentData().toString();
    quesail::ui::populateFontSelect(uiFontCombo, quesail::ui::FontPickerKind::Ui, keepUi, true);
    quesail::ui::populateFontSelect(family, quesail::ui::FontPickerKind::Editor, keepEd, true);
    quesail::ui::populateFontSelect(generalEditorFontCombo, quesail::ui::FontPickerKind::Editor, keepEd, true);
    if (forEditor) refreshAppearance(); else applyLivePreview(themeCombo->currentData().toString(), languageCombo->currentData().toString(), uiFontCombo->currentData().toString(), uiFontSize->value());
  };
  QObject::connect(importUiFontBtn, &QPushButton::clicked, &dialog, [handleFontImport] { handleFontImport(false); });
  QObject::connect(importEditorFontBtn, &QPushButton::clicked, &dialog, [handleFontImport] { handleFontImport(true); });
  if (auto *v = themeCombo->view())
    v->installEventFilter(new ComboPopupPreviewFilter(v, revertHoverPreview));
  if (auto *v = languageCombo->view())
    v->installEventFilter(new ComboPopupPreviewFilter(v, revertHoverPreview));
  if (auto *v = uiFontCombo->view())
    v->installEventFilter(new ComboPopupPreviewFilter(v, revertHoverPreview));

  const auto commitSettings = [=, &state, &dialog](bool closeDialog) -> bool {
    hoverPreviewTimer->stop();
    try {
      auto settings = state.settings;
      auto directory = QDir::fromNativeSeparators(exportDirectory->text().trimmed());
      if (directory.startsWith("~/"))
        directory = QDir::home().filePath(directory.mid(2));
      if (!directory.isEmpty()) {
        const QFileInfo info(directory);
        if (!info.isAbsolute() || (!info.isDir() && directory != settings.exportDirectory))
          throw std::runtime_error("请选择一个现有的保存目录，或恢复为系统默认目录。");
        directory = QDir::cleanPath(directory);
      }
      settings.exportDirectory = directory;
      settings.restoreWorkspace = restore->isChecked(); settings.switchProjectSessions = switchProjSessions->isChecked(); settings.disconnectPrivateConnectionsOnProjectSwitch = discProjConns->isChecked();
      settings.restoreNavigationState = normalizeRestoreNavigationState(restoreNav->currentData().toString());
      settings.workspaceTabs = {Insertion(insertion->currentData().toInt()),
                                newButtonPosition->currentIndex() == 1, compactTabs->isChecked(),
                                foldTabs->isChecked(), editedTabs->isChecked(), hoverClose->isChecked(),
                                connPrefix->isChecked(), userPrefix->isChecked()};
      settings.automaticUpdateCheck = updates->isChecked();
      settings.debugLogEnabled = aboutHandle.debugLogSwitch && aboutHandle.debugLogSwitch->isChecked();
      settings.themeMode = themeCombo->currentData().toString();
      settings.uiLanguage = languageCombo->currentData().toString();
      settings.uiFontFamily = uiFontCombo->currentData().toString().trimmed();
      settings.uiFontSize = uiFontSize->value();
      settings.editorFontFamily = family->currentData().toString();
      settings.editorFontSize = font->value();
      settings.editorIndentWidth = indent->value();
      settings.editorWordWrap = wrap->isChecked();
      settings.showIndentGuides = indentGuides->isChecked();
      settings.rainbowBrackets = rainbowBrackets->isChecked();
      settings.showBracketPairGuides = bracketPairGuides->isChecked();
      statementFrameHandle.applyTo(settings);
      settings.editorCompletion = completion->isChecked();
      settings.vimModeEnabled = vimMode->isChecked();
      settings.completionAcceptOnEnter = acceptOnEnter->isChecked();
      settings.uppercaseKeywordsOnSpace = uppercaseOnSpace->isChecked();
      settings.smartFullwidthPunctuation = smartFullwidthPunctuation->isChecked();
      settings.autoCloseBracketsAndQuotes = autoCloseBracketsAndQuotes->isChecked();
      settings.completionQualifyWithAlias = qualifyWithAlias->isChecked();
      settings.completionSequenceNames = sequenceNames->isChecked();
      settings.completionPrefixOnly = prefixOnly->isChecked();
      settings.completionMinPrefix = prefix->value();
      settings.completionTriggerDelayMs = completionDelay->value();
      settings.editorLineSpacing = lineSpacing->value();
      settings.hoverDdlPreview = hoverDdlPreview->isChecked();
      quesail::SqlLiveTemplateSettings nextTpl;
      nextTpl.liveTemplatesEnabled = tplEnabled->isChecked();
      nextTpl.autoReplaceOnSpace = tplSpaceReplace->isChecked();
      nextTpl.followKeywordCase = tplFollowCase->isChecked();
      nextTpl.showInCompletion = tplInCompletion->isChecked();
      quesail::saveLiveTemplateSettings(nextTpl);
      const auto kc = settings.formatting.keywordCase;
      quesail::setLiveTemplateKeywordCase(
          kc == quesail::sql::compiler::KeywordCase::Lower ? quesail::LiveTemplateKeywordCase::Lower
          : kc == quesail::sql::compiler::KeywordCase::Upper ? quesail::LiveTemplateKeywordCase::Upper
          : quesail::LiveTemplateKeywordCase::Preserve);
      settings.sqlStaticLintEnabled = sqlStaticLint->isChecked();
      settings.sqlInlayHintsEnabled = sqlInlayHints->isChecked();
      {
        QStringList rules;
        for (const QString &part : sqlLintDisabledRules->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
          const QString trimmed = part.trimmed();
          if (!trimmed.isEmpty() && !rules.contains(trimmed))
            rules.append(trimmed);
          if (rules.size() >= 128)
            break;
        }
        settings.sqlLintDisabledRules = rules;
      }
      settings.sqlLintRuleConfigJson = sqlLintRuleConfigJson->text().trimmed();
      settings.queryRowLimit = rowLimit->currentData().toInt();
      settings.queryStatementLimit = queryStatements->value();
      settings.sqlFileStatementLimit = fileStatements->value();
      settings.defaultTablePkSortDescending = defaultTablePkSortDesc->isChecked();
      settings.damengVarcharUnit = damengVarcharUnit->currentData().toString();
      settings.minimalSqlIdentifierQuoting = minimalQuoting->isChecked();
      settings.showGridColumnComments = showGridComments->isChecked();
      settings.gridTypeColorCoding = gridTypeColorCoding->isChecked();
      settings.freezeTransposedFieldColumns = freezeTransposedColumns->isChecked();
      settings.allowExplicitColumnQueryEditing = explicitColumnQueryEdit->isChecked();
      settings.queryContinueOnError = queryContinueOnError->isChecked();
      settings.preferDedicatedWorkbenchOnNewQuery = preferDedicatedWorkbench->isChecked();
      settings.maxGridColumnWidth = qBound(120, maxColWidth->value(), 1200);
      quesail::ui::applyGridAppearanceSettingsControls(gridAppearanceControls, settings);
      settings.resultsBeside = resultLayout->currentIndex() == 1;
      settings.autoMetadata = autoMetadata->isChecked(); settings.idleSessionTimeoutMinutes = idleSessionTimeout->value();
      settings.sshDefaults = {sshKeepAlive->value(), sshConnect->value(), sshOperation->value(), sshCompression->isChecked()};
      settings.sshCursorStyle = SshCursorStyle(sshCursor->currentData().toInt());
      settings.sshCursorBlink = sshBlink->isChecked();
      settings.objectNavigation.showSystemObjects = showSystemObjects->isChecked();
      settings.objectNavigation.showColumns = showColumns->isChecked();
      settings.objectNavigation.showCounts = showCounts->isChecked();
      settings.objectNavigation.showComments = showComments->isChecked();
      settings.objectNavigation.prefetchCounts = prefetchCounts->isChecked();
      settings.objectNavigation.showTableRowCounts = showTableRowCounts->isChecked();
      settings.objectNavigation.catalogObjectLimit = catalogLimit->value();
      settings.objectNavigation.hiddenTablePrefixes = hiddenTablePrefixes->text().trimmed();
      settings.databaseConsole = {consoleInputFont->value(), consoleOutputFont->value(),
                                  consoleInputLines->value(), consoleResultRows->value(),
                                  consoleRetainedLines->value()};
      safetySection.commit(settings);
      settings.optimizerAssumedRows = assumed->value();
      settings.optimizerMemoryMiB = operatorMemory->value();
      settings.optimizerTimeMs = planningTime->value();
      settings.optimizerGroups = groups->value();
      settings.optimizerMemoMiB = memoMemory->value();
      settings.optimizerCpuWeight = cpuWeight->value();
      settings.optimizerIoWeight = ioWeight->value();
      settings.optimizerMemoryWeight = memoryWeight->value();
      settings.optimizerFilterPushdown = filterRule->isChecked();
      settings.optimizerJoinCommute = commuteRule->isChecked();
      settings.optimizerJoinAssociate = associateRule->isChecked();
      settings.optimizerHep = hepRule->isChecked();
      formatPanel->commitToSettings(settings);
      editorBehaviorSection.commit(settings);
      if (state.aiVisited && !state.saveAi()) {
        categories->setCurrentRow(aiSettingsCategory);
        if (auto *feedback = state.aiPage->findChild<QLabel *>("aiModelFeedback"))
          aiScroll->ensureWidgetVisible(feedback);
        return false;
      }
      if (state.mcpVisited && !state.saveMcp()) {
        categories->setCurrentRow(mcpSettingsCategory);
        return false;
      }
      saveApplicationSettings(state.path, settings); applyDriverIsolationSetting(settings.isolateHighRiskNativeDrivers);
      quesail::ui::EditorVimController::applyVimModeToAllEditors(settings.vimModeEnabled);
      state.settings = settings;
      state.committedThemeMode = settings.themeMode;
      state.committedUiLanguage = settings.uiLanguage;
      state.committedUiFontFamily = settings.uiFontFamily;
      state.committedUiFontSize = qBound(10, settings.uiFontSize, 20);
      state.lastPreviewTheme = settings.themeMode;
      state.lastPreviewLang = settings.uiLanguage;
      state.lastPreviewUiFontFamily = settings.uiFontFamily;
      state.lastPreviewUiFontSize = qBound(10, settings.uiFontSize, 20);
      state.savedControls = snapshot();
      QSettings().setValue("debugger/keymap", debugKeymap->currentIndex());
      if (state.applySettings)
        state.applySettings(state.settings);
      else
        applyLivePreview(settings.themeMode, settings.uiLanguage, settings.uiFontFamily, settings.uiFontSize);
      if (closeDialog) {
        dialog.accept();
      } else {
        applyFeedback->setText(quesail::trText(QStringLiteral("已应用当前配置")));
        applyFeedback->setVisible(true);
        applyFeedbackTimer->start();
      }
      return true;
    } catch (const std::exception &e) {
      quesail::ui::MessageDialog::warning(&dialog, "设置未保存", QString::fromUtf8(e.what()));
      return false;
    }
  };
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [commitSettings] { commitSettings(true); });
  QObject::connect(applyButton, &QPushButton::clicked, &dialog, [commitSettings] { commitSettings(false); });
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  state.prepare = [=, &state, &dialog](int category) {
    applyFeedbackTimer->stop();
    applyFeedback->clear();
    applyFeedback->setVisible(false);
    formatPanel->loadFromSettings(state.settings);
    previewSource->setCurrentIndex(state.sample ? 0 : 1);
    state.committedThemeMode = state.settings.themeMode;
    state.committedUiLanguage = state.settings.uiLanguage;
    state.committedUiFontFamily = state.settings.uiFontFamily;
    state.committedUiFontSize = qBound(10, state.settings.uiFontSize, 20);
    state.lastPreviewTheme = state.settings.themeMode;
    state.lastPreviewLang = state.settings.uiLanguage;
    state.lastPreviewUiFontFamily = state.settings.uiFontFamily;
    state.lastPreviewUiFontSize = qBound(10, state.settings.uiFontSize, 20);
    state.suppressPreview = true;
    {
      const QString normTheme = quesail::normalizeThemeSetting(state.settings.themeMode);
      int tIdx = themeCombo->findData(normTheme);
      if (tIdx < 0)
        tIdx = themeCombo->findData(QStringLiteral("light"));
      if (tIdx >= 0)
        themeCombo->setCurrentIndex(tIdx);
      const QString langKey = quesail::uiLanguageKey(quesail::uiLanguageFromKey(state.settings.uiLanguage));
      const int lIdx = languageCombo->findData(langKey);
      if (lIdx >= 0)
        languageCombo->setCurrentIndex(lIdx);
      restoreNav->setCurrentIndex(qMax(0, restoreNav->findData(normalizeRestoreNavigationState(state.settings.restoreNavigationState))));
      safetySection.load(state.settings);
      editorBehaviorSection.load(state.settings);
      quesail::ui::populateFontSelect(uiFontCombo, quesail::ui::FontPickerKind::Ui, state.settings.uiFontFamily, false);
      uiFontSize->setValue(qBound(10, state.settings.uiFontSize, 20));
      quesail::ui::populateFontSelect(family, quesail::ui::FontPickerKind::Editor, state.settings.editorFontFamily, false);
      quesail::ui::populateFontSelect(generalEditorFontCombo, quesail::ui::FontPickerKind::Editor, state.settings.editorFontFamily, false);
      font->setValue(qBound(8, state.settings.editorFontSize, 24));
      generalEditorFontSize->setValue(qBound(8, state.settings.editorFontSize, 24));
      if (aboutHandle.debugLogSwitch) aboutHandle.debugLogSwitch->setChecked(state.settings.debugLogEnabled);
      if (aboutHandle.refresh) aboutHandle.refresh();
    }
    state.suppressPreview = false;
    state.savedControls = snapshot();
    quesail::ui::applyPreferencesTheme(dialog);
    const quint64 i18nGen = quesail::ui::currentI18nGeneration();
    if (dialog.property("_quesailI18nGen").toULongLong() != i18nGen) {
      quesail::ui::retranslateWidgetTree(&dialog);
      dialog.setProperty("_quesailI18nGen", i18nGen);
    }
    const int index = qBound(0, category, settingsPages->count() - 1);
    const QSignalBlocker searchBlocker(search);
    const QSignalBlocker categoryBlocker(categories);
    search->clear();
    categories->setCurrentRow(index);
    showCategory(index);
    refresh();
  };
  state.afterClose = [&state, &dialog, applyLivePreview, snapshot, applyFeedback, applyFeedbackTimer, hoverPreviewTimer, safetySection, editorBehaviorSection]() mutable {
    hoverPreviewTimer->stop();
    if (dialog.result() == QDialog::Accepted) {
      state.committedThemeMode = state.settings.themeMode;
      state.committedUiLanguage = state.settings.uiLanguage;
      state.committedUiFontFamily = state.settings.uiFontFamily;
      state.committedUiFontSize = qBound(10, state.settings.uiFontSize, 20);
      state.savedControls = snapshot();
    } else {
      state.suppressPreview = true;
      for (const auto &restore : state.savedControls)
        restore();
      safetySection.load(state.settings);
      editorBehaviorSection.load(state.settings);
      state.suppressPreview = false;
      applyLivePreview(state.committedThemeMode, state.committedUiLanguage,
                       state.committedUiFontFamily, state.committedUiFontSize);
    }
    if (state.aiVisited)
      endAiModelsSession(state.aiPage);
    state.debounce.stop();
    applyFeedbackTimer->stop();
    applyFeedback->clear();
    applyFeedback->setVisible(false);
    ++state.generation;
    if (state.cancel) state.cancel->store(true);
  };
}

ApplicationSettingsEditor::~ApplicationSettingsEditor() = default;

void ApplicationSettingsEditor::setLiveAppearancePreviewCallback(
    std::function<void(const QString &themeMode, const QString &uiLanguage,
                       const QString &uiFontFamily, int uiFontSize)> callback) {
  state_->previewAppearance = std::move(callback);
}

void ApplicationSettingsEditor::setLiveAppearancePreviewCallback(
    std::function<void(const QString &themeMode, const QString &uiLanguage)> callback) {
  state_->previewAppearance = [cb = std::move(callback)](const QString &themeMode, const QString &uiLanguage,
                                                        const QString &, int) {
    if (cb)
      cb(themeMode, uiLanguage);
  };
}

void ApplicationSettingsEditor::setApplySettingsCallback(
    std::function<void(const ApplicationSettings &)> callback) {
  state_->applySettings = std::move(callback);
}

const ApplicationSettings &ApplicationSettingsEditor::settings() const {
  return state_->settings;
}

bool ApplicationSettingsEditor::open(sc::Dialect dialect, std::function<QString()> sample, int category,
    const QVector<quesail::ConnectionProfile> &profiles, const QString &connection, const QString &database) {
  auto &state = *state_;
  if (state.dialog.isVisible())
    return false;
  state.profiles = &profiles;
  state.connection = connection;
  state.database = database;
  state.dialect = dialect;
  state.sample = std::move(sample);
  state.aiVisited = state.mcpVisited = false;
  state.prepare(category);
  const bool accepted = state.dialog.exec() == QDialog::Accepted;
  state.profiles = nullptr;
  state.sample = {};
  state.afterClose();
  return accepted;
}

bool editApplicationSettings(QWidget *parent, const QString &path, sc::Dialect dialect, const QString &sample,
    int category, QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime,
    const QVector<quesail::ConnectionProfile> &profiles, const QString &connection, const QString &database) {
  ApplicationSettings settings;
  try {
    settings = loadApplicationSettings(path);
  } catch (const std::exception &error) {
    quesail::ui::MessageDialog::warning(parent, "无法读取设置", QString::fromUtf8(error.what()));
    return false;
  }
  ApplicationSettingsEditor editor(parent, path, settings, secrets, runtime);
  std::function<QString()> sampleSource;
  if (!sample.trimmed().isEmpty()) sampleSource = [sample] { return sample; };
  return editor.open(dialect, std::move(sampleSource), category, profiles, connection, database);
}
