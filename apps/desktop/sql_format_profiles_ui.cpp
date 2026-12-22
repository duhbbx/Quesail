#include "sql_format_profiles_ui.hpp"
#include "application_settings_hints.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "preferences_widgets.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/ui_theme.hpp"
#include "sql_formatting.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace {
namespace sc = quesail::sql::compiler;

void applyStyleToControls(const QMap<QString, QWidget *> &controls,
                          const sc::FormatStyle &style) {
  const auto lines = QString::fromStdString(sc::dumpFormatStyle(style)).split('\n');
  for (const auto &line : lines) {
    if (line.startsWith('#') || !line.contains(':')) continue;
    const QString key = line.section(':', 0, 0).trimmed();
    auto *c = controls.value(key);
    if (!c) continue;
    const QString v = line.section(':', 1).trimmed();
    const QSignalBlocker blocker(c);
    if (auto *check = qobject_cast<QCheckBox *>(c)) {
      check->setChecked(v == QLatin1String("true"));
    } else if (auto *spin = qobject_cast<QSpinBox *>(c)) {
      spin->setValue(v.toInt());
    } else if (auto *combo = qobject_cast<QComboBox *>(c)) {
      const int idx = combo->findData(v);
      if (idx >= 0) combo->setCurrentIndex(idx);
    }
  }
}

sc::FormatStyle readStyleFromControls(const QMap<QString, QWidget *> &controls) {
  QString config;
  for (auto it = controls.begin(); it != controls.end(); ++it) {
    auto *c = it.value();
    QString v;
    if (auto *check = qobject_cast<QCheckBox *>(c))
      v = check->isChecked() ? QStringLiteral("true") : QStringLiteral("false");
    else if (auto *spin = qobject_cast<QSpinBox *>(c))
      v = QString::number(spin->value());
    else if (auto *combo = qobject_cast<QComboBox *>(c))
      v = combo->currentData().toString();
    config += it.key() + QStringLiteral(": ") + v + QLatin1Char('\n');
  }
  return sc::parseFormatStyleConfig(config.toStdString(), {}, /*strict=*/false).style;
}

void rebuildPresetSelect(QComboBox *combo,
                         const QVector<ApplicationSettings::CustomFormatProfile> &customs,
                         const QString &activePreset) {
  const QSignalBlocker blocker(combo);
  combo->clear();
  for (const auto &p : sc::formatPresets()) {
    combo->addItem(QString::fromStdString(p.displayName),
                   QString::fromStdString(p.id));
    combo->setItemData(combo->count() - 1,
                       QString::fromStdString(p.description),
                       Qt::ToolTipRole);
  }
  for (const auto &cp : customs) {
    if (cp.name.trimmed().isEmpty()) continue;
    combo->addItem(quesail::trText(QStringLiteral("自定义: %1")).arg(cp.name.trimmed()),
                   QStringLiteral("custom:") + cp.name.trimmed());
  }
  int idx = combo->findData(activePreset);
  if (idx < 0) idx = combo->findData(QStringLiteral("Readable"));
  if (idx >= 0) combo->setCurrentIndex(idx);
}

QString buildUnifiedDiffLines(const QString &beforeSql,
                              const QString &afterSql,
                              QVector<int> &lineKinds) {
  // Simple bounded LCS-free line diff: highlights removed/added lines cleanly
  // while keeping identical prefix/suffix lines as context.
  const QStringList a = beforeSql.split('\n');
  const QStringList b = afterSql.split('\n');
  lineKinds.clear();
  QStringList out;
  const int maxLines = 400;
  int prefix = 0;
  while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) {
    ++prefix;
  }
  int suffix = 0;
  while (suffix < a.size() - prefix && suffix < b.size() - prefix &&
         a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
    ++suffix;
  }
  for (int i = 0; i < prefix && out.size() < maxLines; ++i) {
    out.append(QStringLiteral("  ") + a[i]);
    lineKinds.append(0);
  }
  for (int i = prefix; i < a.size() - suffix && out.size() < maxLines; ++i) {
    out.append(QStringLiteral("- ") + a[i]);
    lineKinds.append(-1);
  }
  for (int i = prefix; i < b.size() - suffix && out.size() < maxLines; ++i) {
    out.append(QStringLiteral("+ ") + b[i]);
    lineKinds.append(1);
  }
  for (int i = a.size() - suffix; i < a.size() && out.size() < maxLines; ++i) {
    out.append(QStringLiteral("  ") + a[i]);
    lineKinds.append(0);
  }
  return out.join('\n');
}

void saveCurrentScopeBuffer(SqlFormattingSettingsPanel *panel) {
  const sc::FormatStyle edited = readStyleFromControls(panel->controls);
  if (panel->currentScopeKey.isEmpty()) {
    panel->globalStyle = edited;
  } else {
    panel->dialectOverrides.insert(panel->currentScopeKey,
                                   QString::fromStdString(sc::dumpFormatStyle(edited)));
  }
}

void loadScopeBuffer(SqlFormattingSettingsPanel *panel) {
  panel->suppressSignals = true;
  sc::FormatStyle toShow = panel->globalStyle;
  bool hasOverride = false;
  if (!panel->currentScopeKey.isEmpty()) {
    const QString ov = panel->dialectOverrides.value(panel->currentScopeKey);
    if (!ov.trimmed().isEmpty()) {
      toShow = sc::parseFormatStyleConfig(ov.toStdString(), panel->globalStyle, /*strict=*/false).style;
      hasOverride = true;
    }
  }
  applyStyleToControls(panel->controls, toShow);
  if (panel->resetScopeBtn) {
    panel->resetScopeBtn->setEnabled(!panel->currentScopeKey.isEmpty() && hasOverride);
  }
  panel->suppressSignals = false;
}

void updateDeleteButton(SqlFormattingSettingsPanel *panel) {
  if (!panel->deleteProfileBtn || !panel->presetSelect) return;
  panel->deleteProfileBtn->setEnabled(
      panel->presetSelect->currentData().toString().startsWith(QLatin1String("custom:")));
}

} // namespace

void SqlFormattingSettingsPanel::loadFromSettings(const ApplicationSettings &settings) {
  suppressSignals = true;
  globalStyle = settings.formatting;
  dialectOverrides = settings.dialectFormatOverrides;
  customProfiles = settings.customFormatProfiles;
  activePreset = settings.activeFormatPreset.isEmpty() ? QStringLiteral("Readable")
                                                       : settings.activeFormatPreset;
  currentScopeKey.clear();
  if (scopeSelect) {
    const QSignalBlocker blocker(scopeSelect);
    scopeSelect->setCurrentIndex(0);
  }
  if (discoverProjectCheck) {
    const QSignalBlocker blocker(discoverProjectCheck);
    discoverProjectCheck->setChecked(settings.discoverProjectFormatConfig);
  }
  if (formatOnSaveCheck) {
    const QSignalBlocker blocker(formatOnSaveCheck);
    formatOnSaveCheck->setChecked(settings.formatSqlOnSave);
  }
  rebuildPresetSelect(presetSelect, customProfiles, activePreset);
  updateDeleteButton(this);
  suppressSignals = false;
  loadScopeBuffer(this);
}

void SqlFormattingSettingsPanel::commitToSettings(ApplicationSettings &settings) {
  saveCurrentScopeBuffer(this);
  settings.formatting = globalStyle;
  settings.dialectFormatOverrides = dialectOverrides;
  settings.customFormatProfiles = customProfiles;
  settings.activeFormatPreset = activePreset.isEmpty() ? QStringLiteral("Readable") : activePreset;
  if (discoverProjectCheck)
    settings.discoverProjectFormatConfig = discoverProjectCheck->isChecked();
  if (formatOnSaveCheck)
    settings.formatSqlOnSave = formatOnSaveCheck->isChecked();
}

sc::FormatStyle SqlFormattingSettingsPanel::currentEditorStyle() const {
  return readStyleFromControls(controls);
}

sc::Dialect SqlFormattingSettingsPanel::previewDialect(sc::Dialect fallback) const {
  if (currentScopeKey.isEmpty()) return fallback;
  if (const auto parsed = sc::parseDialect(currentScopeKey.toStdString()))
    return *parsed;
  return fallback;
}

void SqlFormattingSettingsPanel::updateDiffView(const QString &originalSql,
                                                const QString &formattedSql) {
  if (!diffView) return;
  QVector<int> kinds;
  const QString diffText = buildUnifiedDiffLines(originalSql, formattedSql, kinds);
  diffView->setPlainText(diffText);
  const auto &colors = quesail::activeThemeSpec().colors;
  QColor addBg(colors.success);
  addBg.setAlpha(42);
  QColor remBg(colors.danger);
  remBg.setAlpha(42);
  QList<QTextEdit::ExtraSelection> sels;
  QTextBlock blk = diffView->document()->begin();
  for (int i = 0; blk.isValid() && i < kinds.size(); ++i, blk = blk.next()) {
    if (kinds[i] == 0) continue;
    QTextEdit::ExtraSelection sel;
    sel.format.setProperty(QTextFormat::FullWidthSelection, true);
    sel.format.setBackground(kinds[i] > 0 ? addBg : remBg);
    sel.cursor = QTextCursor(blk);
    sels.append(sel);
  }
  diffView->setExtraSelections(sels);
}

SqlFormattingSettingsPanel *buildSqlFormattingSettingsPanel(
    QWidget *parentPage,
    QWidget *dialogOwner,
    const ApplicationSettings &initial,
    std::function<void()> onChanged) {
  using Icon = quesail::ui::QuickActionIcon;
  using quesail::ui::PreferenceForm;
  using quesail::ui::PreferenceSwitch;

  auto *panel = new SqlFormattingSettingsPanel;
  auto *layout = qobject_cast<QVBoxLayout *>(parentPage->layout());
  if (!layout) {
    layout = new QVBoxLayout(parentPage);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
  }

  auto *split = new quesail::ui::PreferencePreviewSplit;
  auto *formatOptions = new QWidget;
  auto *optionsLayout = new QVBoxLayout(formatOptions);
  optionsLayout->setContentsMargins(0, 0, 0, 0);
  optionsLayout->setSpacing(8);

  // Row 1: Preset / Custom Profile selector & Apply action
  auto *presetLabel = new QLabel("格式预设");
  auto *scopeLabel = new QLabel("配置作用域");
  const int labelW = qMax(presetLabel->sizeHint().width(), scopeLabel->sizeHint().width());
  presetLabel->setMinimumWidth(labelW);
  scopeLabel->setMinimumWidth(labelW);

  auto *presetBar = new QHBoxLayout;
  presetBar->setSpacing(6);
  panel->presetSelect = new quesail::ui::Select;
  panel->presetSelect->setObjectName("formatPreset");
  panel->presetSelect->setAccessibleName("格式预设");
  panel->presetSelect->setToolTip("选择内置 SQL 格式化预设或已保存的自定义方案");
  panel->presetSelect->setMinimumWidth(148);
  panel->presetSelect->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  panel->presetSelect->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  auto *applyBtn = new quesail::ui::Button("应用预设", "applyFormatPreset", Icon::Check);
  applyBtn->setToolTip("将当前选中的预设或方案应用到当前作用域的格式配置");
  applyBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  presetBar->addWidget(presetLabel);
  presetBar->addWidget(panel->presetSelect, 1);
  presetBar->addWidget(applyBtn);
  optionsLayout->addLayout(presetBar);

  // Row 2: Profile management & Import/Export buttons
  auto *profileBar = new QHBoxLayout;
  profileBar->setSpacing(6);
  auto *saveProfBtn = new quesail::ui::Button("另存方案", "saveFormatProfile", Icon::Save);
  saveProfBtn->setToolTip("将当前格式配置另存为可复用的自定义方案");
  saveProfBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  panel->deleteProfileBtn = new quesail::ui::Button("删除方案", "deleteFormatProfile", Icon::Remove);
  panel->deleteProfileBtn->setToolTip("删除当前选中的自定义格式方案（内置预设不可删除）");
  panel->deleteProfileBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  auto *importBtn = new quesail::ui::Button("导入配置", "importFormatConfig", Icon::Import);
  importBtn->setToolTip("从 .quesail-format / JSON / YAML 文件导入格式化配置");
  importBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  auto *exportBtn = new quesail::ui::Button("导出配置", "exportFormatConfig", Icon::Export);
  exportBtn->setToolTip("将当前作用域的格式化配置导出为 .quesail-format 或 JSON 文件");
  exportBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  profileBar->addWidget(saveProfBtn);
  profileBar->addWidget(panel->deleteProfileBtn);
  profileBar->addStretch();
  profileBar->addWidget(importBtn);
  profileBar->addWidget(exportBtn);
  optionsLayout->addLayout(profileBar);

  // Row 3: Scope selector (Global default vs per-dialect override)
  auto *scopeBar = new QHBoxLayout;
  scopeBar->setSpacing(6);
  panel->scopeSelect = new quesail::ui::Select;
  panel->scopeSelect->setObjectName("formatScopeSelect");
  panel->scopeSelect->setAccessibleName("配置作用域");
  panel->scopeSelect->setToolTip("选择编辑全局默认格式，或仅针对特定数据库方言覆盖规则");
  panel->scopeSelect->setMinimumWidth(148);
  panel->scopeSelect->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  panel->scopeSelect->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  panel->scopeSelect->addItem("全局默认", QString{});
  const std::vector<sc::Dialect> kMajorDialects = {
      sc::Dialect::PostgreSQL, sc::Dialect::MySQL, sc::Dialect::MariaDB,
      sc::Dialect::Oracle, sc::Dialect::SQLServer, sc::Dialect::SQLite,
      sc::Dialect::OceanBase, sc::Dialect::TiDB, sc::Dialect::Db2,
      sc::Dialect::H2, sc::Dialect::Firebird, sc::Dialect::Trino,
      sc::Dialect::SparkSql, sc::Dialect::GoogleSql, sc::Dialect::Snowflake};
  for (sc::Dialect d : kMajorDialects) {
    const QString key = QString::fromLatin1(sc::dialectName(d));
    panel->scopeSelect->addItem(quesail::trText(QStringLiteral("方言覆盖: %1")).arg(key),
                                key.toLower());
  }
  panel->resetScopeBtn = new quesail::ui::Button("重置方言覆盖", "resetFormatScope", Icon::Refresh);
  panel->resetScopeBtn->setToolTip("清除当前方言的单独覆盖，恢复继承全局默认配置");
  panel->resetScopeBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  scopeBar->addWidget(scopeLabel);
  scopeBar->addWidget(panel->scopeSelect, 1);
  scopeBar->addWidget(panel->resetScopeBtn);
  optionsLayout->addLayout(scopeBar);

  // Exact 4 category tabs matching existing UI tests & conventions
  panel->categoryTabs = new QTabWidget;
  panel->categoryTabs->setObjectName("formatCategoryTabs");
  panel->categoryTabs->tabBar()->setObjectName("preferenceFormatTabs");
  optionsLayout->addWidget(panel->categoryTabs, 1);
  split->addWidget(formatOptions);

  QVector<PreferenceForm *> forms;
  for (const QString &title : QStringList{"基本样式", "字段与列表", "换行与间距", "函数与存储过程"}) {
    auto *page = new QWidget;
    page->setObjectName("settingsPage");
    forms.append(new PreferenceForm(page));
    panel->categoryTabs->addTab(quesail::ui::preferenceScroll(page), title);
  }

  // Schema-driven control creation (single source of truth from formatStyleSchema())
  for (const auto &desc : sc::formatStyleSchema()) {
    const QString key = QString::fromStdString(desc.key);
    QWidget *control = nullptr;
    switch (desc.type) {
    case sc::FormatOptionType::Bool:
      control = new PreferenceSwitch;
      break;
    case sc::FormatOptionType::UInt: {
      auto *spin = new quesail::ui::NumberInput;
      spin->setRange(static_cast<int>(desc.minVal), static_cast<int>(desc.maxVal));
      control = spin;
      break;
    }
    case sc::FormatOptionType::Enum: {
      auto *combo = new quesail::ui::Select;
      for (const auto &ev : desc.enumValues) {
        combo->addItem(QString::fromStdString(ev.label),
                       QString::fromStdString(ev.value));
      }
      control = combo;
      break;
    }
    }
    const QString tip = quesail::ui::sqlFormatOptionHint(key, QString::fromStdString(desc.tooltip));
    if (!tip.isEmpty()) {
      control->setToolTip(tip);
    }
    control->setObjectName("format" + key);
    panel->controls.insert(key, control);
    const int tabIdx = qBound(0, static_cast<int>(desc.category), forms.size() - 1);
    forms[tabIdx]->addRow(QString::fromStdString(desc.label), control);
  }

  panel->discoverProjectCheck = new PreferenceSwitch;
  panel->discoverProjectCheck->setObjectName("formatDiscoverProjectConfig");
  panel->discoverProjectCheck->setToolTip("打开或格式化脚本时，自动向上查找项目目录中的 .quesail-format 或 .quesail-format.json。");
  forms[0]->addRow("自动读取项目格式配置", panel->discoverProjectCheck);

  panel->formatOnSaveCheck = new PreferenceSwitch;
  panel->formatOnSaveCheck->setObjectName("formatSqlOnSave");
  panel->formatOnSaveCheck->setToolTip("保存 SQL 脚本文件前自动按当前格式风格排版。");
  forms[0]->addRow("保存 SQL 文件时自动格式化", panel->formatOnSaveCheck);

  // Preview card with SQL view / Diff toggle
  auto *previewCard = new QFrame;
  previewCard->setObjectName("settingsPreviewCard");
  auto *previewLayout = new QVBoxLayout(previewCard);
  previewLayout->setContentsMargins(10, 9, 10, 10);
  previewLayout->setSpacing(5);
  auto *previewHeader = new QHBoxLayout;
  auto *previewTitle = new QLabel("SQL 预览");
  previewTitle->setObjectName("preferenceSection");
  panel->diffToggleBtn = new quesail::ui::Button("对比差异", "formatPreviewDiffToggle", Icon::Compare);
  panel->diffToggleBtn->setToolTip("在格式化结果视图与前后差异对比视图之间切换");
  panel->diffToggleBtn->setCheckable(true);
  panel->previewSource = new quesail::ui::Select;
  panel->previewSource->setObjectName("formatPreviewSource");
  panel->previewSource->setAccessibleName("预览内容");
  panel->previewSource->setToolTip("选择用于实时预览格式化效果的示例 SQL 或当前编辑器内容");
  panel->previewSource->addItems(
      {"当前 SQL", "查询示例", "DML / DDL 示例", "函数 / 存储过程示例"});
  previewHeader->addWidget(previewTitle);
  previewHeader->addStretch();
  previewHeader->addWidget(panel->diffToggleBtn);
  previewHeader->addWidget(panel->previewSource);
  previewLayout->addLayout(previewHeader);

  panel->previewStack = new QStackedWidget;
  panel->previewView = new SqlReadOnlyView;
  panel->previewView->setObjectName("formatPreview");
  panel->previewView->setMinimumHeight(82);
  panel->diffView = new QPlainTextEdit;
  panel->diffView->setObjectName("formatPreviewDiff");
  panel->diffView->setReadOnly(true);
  panel->diffView->setMinimumHeight(82);
  panel->diffView->setProperty("i18nSkip", true);
  panel->previewStack->addWidget(panel->previewView->withActions());
  panel->previewStack->addWidget(panel->diffView);
  previewLayout->addWidget(panel->previewStack, 1);

  panel->statusLabel = new QLabel;
  panel->statusLabel->setObjectName("preferenceHelp");
  panel->statusLabel->setWordWrap(true);
  previewLayout->addWidget(panel->statusLabel);
  auto *note = new QLabel("保存后应用于 SQL 格式化。预览在本地生成。");
  note->setObjectName("preferenceHelp");
  note->setWordWrap(true);
  previewLayout->addWidget(note);
  split->addWidget(previewCard);
  split->setSizes({320, 215});
  layout->addWidget(split, 1);

  // Initial load
  panel->loadFromSettings(initial);

  // Wire signals
  auto triggerChange = [panel, onChanged] {
    if (panel->suppressSignals) return;
    saveCurrentScopeBuffer(panel);
    if (!panel->currentScopeKey.isEmpty() && panel->resetScopeBtn)
      panel->resetScopeBtn->setEnabled(true);
    if (onChanged) onChanged();
  };

  for (auto *c : panel->controls) {
    if (auto *check = qobject_cast<QCheckBox *>(c))
      QObject::connect(check, &QCheckBox::toggled, dialogOwner, triggerChange);
    else if (auto *spin = qobject_cast<QSpinBox *>(c))
      QObject::connect(spin, qOverload<int>(&QSpinBox::valueChanged), dialogOwner, triggerChange);
    else if (auto *combo = qobject_cast<QComboBox *>(c))
      QObject::connect(combo, &QComboBox::currentTextChanged, dialogOwner, triggerChange);
  }
  QObject::connect(panel->discoverProjectCheck, &QCheckBox::toggled, dialogOwner, triggerChange);
  QObject::connect(panel->formatOnSaveCheck, &QCheckBox::toggled, dialogOwner, triggerChange);

  QObject::connect(panel->presetSelect, qOverload<int>(&QComboBox::currentIndexChanged),
                   dialogOwner, [panel] { updateDeleteButton(panel); });

  QObject::connect(applyBtn, &QToolButton::clicked, dialogOwner, [panel, onChanged] {
    const QString data = panel->presetSelect->currentData().toString();
    sc::FormatStyle nextStyle;
    if (data.startsWith(QLatin1String("custom:"))) {
      const QString name = data.mid(7);
      for (const auto &cp : panel->customProfiles) {
        if (cp.name == name) {
          nextStyle = sc::parseFormatStyleConfig(cp.config.toStdString(), {}, /*strict=*/false).style;
          break;
        }
      }
    } else {
      try {
        nextStyle = sc::formatPreset(data.toStdString());
      } catch (const std::exception &) {
        nextStyle = {};
      }
    }
    panel->activePreset = data;
    panel->suppressSignals = true;
    applyStyleToControls(panel->controls, nextStyle);
    panel->suppressSignals = false;
    saveCurrentScopeBuffer(panel);
    panel->statusLabel->setText(quesail::trText(QStringLiteral("已应用预设: %1"))
                                    .arg(panel->presetSelect->currentText()));
    if (onChanged) onChanged();
  });

  QObject::connect(saveProfBtn, &QToolButton::clicked, dialogOwner, [panel, dialogOwner] {
    bool ok = false;
    const QString name = QInputDialog::getText(
        dialogOwner, quesail::trText(QStringLiteral("另存为格式方案")),
        quesail::trText(QStringLiteral("方案名称")), QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString cfg = QString::fromStdString(sc::dumpFormatStyle(panel->currentEditorStyle()));
    bool replaced = false;
    for (auto &cp : panel->customProfiles) {
      if (cp.name == name) { cp.config = cfg; replaced = true; break; }
    }
    if (!replaced) panel->customProfiles.push_back({name, cfg});
    panel->activePreset = QStringLiteral("custom:") + name;
    rebuildPresetSelect(panel->presetSelect, panel->customProfiles, panel->activePreset);
    updateDeleteButton(panel);
    panel->statusLabel->setText(quesail::trText(QStringLiteral("已保存方案: %1")).arg(name));
  });

  QObject::connect(panel->deleteProfileBtn, &QToolButton::clicked, dialogOwner, [panel] {
    const QString data = panel->presetSelect->currentData().toString();
    if (!data.startsWith(QLatin1String("custom:"))) return;
    const QString name = data.mid(7);
    panel->customProfiles.erase(
        std::remove_if(panel->customProfiles.begin(), panel->customProfiles.end(),
                       [&](const auto &cp) { return cp.name == name; }),
        panel->customProfiles.end());
    panel->activePreset = QStringLiteral("Readable");
    rebuildPresetSelect(panel->presetSelect, panel->customProfiles, panel->activePreset);
    updateDeleteButton(panel);
    panel->statusLabel->setText(quesail::trText(QStringLiteral("已删除方案: %1")).arg(name));
  });

  QObject::connect(importBtn, &QToolButton::clicked, dialogOwner, [panel, dialogOwner, onChanged] {
    const QString file = QFileDialog::getOpenFileName(
        dialogOwner, quesail::trText(QStringLiteral("导入格式配置")), {},
        quesail::trText(QStringLiteral("格式配置 (*.quesail-format *.json *.yaml *.yml);;所有文件 (*)")));
    if (file.isEmpty()) return;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 65536) {
      quesail::ui::MessageDialog::warning(dialogOwner, "导入失败", "无法读取配置文件或文件超过 64 KiB。");
      return;
    }
    const auto parsed = sc::parseFormatStyleConfig(
        f.readAll().toStdString(), panel->globalStyle, /*strict=*/false);
    panel->suppressSignals = true;
    applyStyleToControls(panel->controls, parsed.style);
    panel->suppressSignals = false;
    saveCurrentScopeBuffer(panel);
    for (const auto &[dk, dv] : parsed.dialectOverrides) {
      panel->dialectOverrides.insert(QString::fromStdString(dk).toLower(),
                                     QString::fromStdString(dv));
    }
    panel->statusLabel->setText(parsed.warnings.empty()
                                    ? quesail::trText(QStringLiteral("已导入格式配置"))
                                    : quesail::trText(QStringLiteral("已导入（忽略 %1 个未知或越界项）"))
                                          .arg(static_cast<int>(parsed.warnings.size())));
    if (onChanged) onChanged();
  });

  QObject::connect(exportBtn, &QToolButton::clicked, dialogOwner, [panel, dialogOwner] {
    const QString file = QFileDialog::getSaveFileName(
        dialogOwner, quesail::trText(QStringLiteral("导出格式配置")),
        QStringLiteral(".quesail-format"),
        quesail::trText(QStringLiteral("Quesail 格式配置 (*.quesail-format);;JSON 格式配置 (*.json)")));
    if (file.isEmpty()) return;
    const sc::FormatStyle cur = panel->currentEditorStyle();
    const std::string content = file.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)
                                    ? sc::dumpFormatStyleJson(cur)
                                    : sc::dumpFormatStyle(cur);
    QSaveFile sf(file);
    if (!sf.open(QIODevice::WriteOnly) || sf.write(QByteArray::fromStdString(content)) < 0 ||
        !sf.commit()) {
      quesail::ui::MessageDialog::warning(dialogOwner, "导出失败", "无法写入格式配置文件。");
      return;
    }
    panel->statusLabel->setText(quesail::trText(QStringLiteral("已导出格式配置")));
  });

  QObject::connect(panel->scopeSelect, qOverload<int>(&QComboBox::currentIndexChanged),
                   dialogOwner, [panel, onChanged] {
    if (panel->suppressSignals) return;
    saveCurrentScopeBuffer(panel);
    panel->currentScopeKey = panel->scopeSelect->currentData().toString();
    loadScopeBuffer(panel);
    if (onChanged) onChanged();
  });

  QObject::connect(panel->resetScopeBtn, &QToolButton::clicked, dialogOwner, [panel, onChanged] {
    if (panel->currentScopeKey.isEmpty()) return;
    panel->dialectOverrides.remove(panel->currentScopeKey);
    loadScopeBuffer(panel);
    panel->statusLabel->setText(quesail::trText(QStringLiteral("已重置方言覆盖")));
    if (onChanged) onChanged();
  });

  QObject::connect(panel->diffToggleBtn, &QToolButton::toggled, dialogOwner, [panel](bool on) {
    panel->previewStack->setCurrentIndex(on ? 1 : 0);
  });

  QObject::connect(dialogOwner, &QObject::destroyed, [panel] { delete panel; });
  return panel;
}
