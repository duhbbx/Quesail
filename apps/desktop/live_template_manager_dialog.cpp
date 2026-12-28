// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "live_template_manager_dialog.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCursor>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QString makeScopeToken(quesail::TemplateScopeKind kind, const QString &key) {
    if (kind == quesail::TemplateScopeKind::Global)
        return QStringLiteral("global:");
    if (kind == quesail::TemplateScopeKind::DialectFamily)
        return QStringLiteral("family:") + key;
    return QStringLiteral("dialect:") + key;
}

QPair<quesail::TemplateScopeKind, QString> parseScopeToken(const QString &token) {
    if (token.startsWith(QStringLiteral("family:")))
        return {quesail::TemplateScopeKind::DialectFamily, token.mid(7)};
    if (token.startsWith(QStringLiteral("dialect:")))
        return {quesail::TemplateScopeKind::DatabaseKind, token.mid(8)};
    return {quesail::TemplateScopeKind::Global, {}};
}

quesail::DatabaseKind representativeDialectForScope(quesail::TemplateScopeKind kind, const QString &key) {
    if (kind == quesail::TemplateScopeKind::DatabaseKind) {
        const auto k = quesail::databaseKindFromKey(key);
        if (k != quesail::DatabaseKind::Unknown)
            return k;
    }
    if (kind == quesail::TemplateScopeKind::DialectFamily) {
        if (key == QLatin1String("mysql_family")) return quesail::DatabaseKind::MySQL;
        if (key == QLatin1String("pg_family")) return quesail::DatabaseKind::PostgreSQL;
        if (key == QLatin1String("oracle_family")) return quesail::DatabaseKind::Oracle;
        if (key == QLatin1String("sqlserver")) return quesail::DatabaseKind::SQLServer;
        if (key == QLatin1String("sqlite")) return quesail::DatabaseKind::SQLite;
        if (key == QLatin1String("clickhouse")) return quesail::DatabaseKind::ClickHouse;
    }
    return quesail::DatabaseKind::PostgreSQL;
}

bool isSameEntry(const quesail::SqlLiveTemplate &a, const quesail::SqlLiveTemplate &b) {
    if (!a.id.isEmpty() && !b.id.isEmpty() && a.id == b.id)
        return true;
    return a.scopeKind == b.scopeKind &&
           a.scopeKey.compare(b.scopeKey, Qt::CaseInsensitive) == 0 &&
           a.trigger.compare(b.trigger, Qt::CaseInsensitive) == 0;
}

QString triggerKeyBadge(quesail::TemplateTriggerKey tk) {
    return tk == quesail::TemplateTriggerKey::SpaceOrTab
               ? quesail::trText(QStringLiteral("空格 / Tab"))
               : quesail::trText(QStringLiteral("仅 Tab"));
}

} // namespace

LiveTemplateManagerDialog::LiveTemplateManagerDialog(QWidget *parent) : Dialog(parent) {
    setObjectName(QStringLiteral("liveTemplateManagerDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("自动替换与实时模板")));
    resize(1020, 640);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);

    // Tab 1: AutoReplace & Live Templates
    auto *tplPage = new QWidget(tabs_);
    auto *tplLay = new QVBoxLayout(tplPage);
    tplLay->setContentsMargins(8, 8, 8, 8);
    tplLay->setSpacing(8);

    // Filter & import/export bar
    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(8);
    searchInput_ = new TextInput(tplPage);
    searchInput_->setObjectName(QStringLiteral("liveTplSearch"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索触发词、说明或 SQL 内容")));
    searchInput_->setClearButtonEnabled(true);
    topBar->addWidget(searchInput_, 2);

    scopeFilterSelect_ = new Select(tplPage);
    scopeFilterSelect_->setObjectName(QStringLiteral("liveTplScopeFilter"));
    populateScopeOptions(scopeFilterSelect_, true);
    topBar->addWidget(scopeFilterSelect_, 1);

    importBtn_ = new Button(quesail::trText(QStringLiteral("导入")),
                            QStringLiteral("liveTplImport"), QuickActionIcon::Import, tplPage);
    exportBtn_ = new Button(quesail::trText(QStringLiteral("导出")),
                            QStringLiteral("liveTplExport"), QuickActionIcon::Export, tplPage);
    resetAllBtn_ = new Button(quesail::trText(QStringLiteral("恢复默认")),
                              QStringLiteral("liveTplResetAll"), QuickActionIcon::Refresh, tplPage);
    topBar->addWidget(importBtn_);
    topBar->addWidget(exportBtn_);
    topBar->addWidget(resetAllBtn_);
    tplLay->addLayout(topBar);

    auto *splitter = new QSplitter(Qt::Horizontal, tplPage);
    splitter->setChildrenCollapsible(false);

    // Left: template list
    auto *left = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(left);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(6);

    tplList_ = new QTreeWidget(left);
    tplList_->setObjectName(QStringLiteral("liveTplTree"));
    tplList_->setRootIsDecorated(false);
    tplList_->setAlternatingRowColors(true);
    tplList_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("触发词")),
        quesail::trText(QStringLiteral("触发键")),
        quesail::trText(QStringLiteral("适用范围")),
        quesail::trText(QStringLiteral("说明")),
        quesail::trText(QStringLiteral("来源"))
    });
    tplList_->header()->resizeSection(0, 96);
    tplList_->header()->resizeSection(1, 84);
    tplList_->header()->resizeSection(2, 118);
    tplList_->header()->resizeSection(4, 62);
    tplList_->header()->setStretchLastSection(false);
    tplList_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    leftLay->addWidget(tplList_, 1);

    auto *leftBtns = new QHBoxLayout;
    leftBtns->setSpacing(6);
    addBtn_ = new Button(quesail::trText(QStringLiteral("新建")),
                         QStringLiteral("liveTplAdd"), QuickActionIcon::Add, left);
    dupBtn_ = new Button(quesail::trText(QStringLiteral("复制")),
                         QStringLiteral("liveTplDuplicate"), QuickActionIcon::Copy, left);
    deleteBtn_ = new Button(quesail::trText(QStringLiteral("删除")),
                            QStringLiteral("liveTplDelete"), QuickActionIcon::Remove, left);
    leftBtns->addWidget(addBtn_);
    leftBtns->addWidget(dupBtn_);
    leftBtns->addWidget(deleteBtn_);
    leftBtns->addStretch(1);
    leftLay->addLayout(leftBtns);
    splitter->addWidget(left);

    // Right: editor panel
    auto *right = new QWidget(splitter);
    auto *rightLay = new QVBoxLayout(right);
    rightLay->setContentsMargins(10, 0, 0, 0);
    rightLay->setSpacing(8);

    auto *formGrid = new QGridLayout;
    formGrid->setHorizontalSpacing(8);
    formGrid->setVerticalSpacing(6);

    formGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("触发词")), right), 0, 0);
    triggerInput_ = new TextInput(right);
    triggerInput_->setObjectName(QStringLiteral("liveTplTriggerInput"));
    formGrid->addWidget(triggerInput_, 0, 1);

    formGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("适用范围")), right), 0, 2);
    scopeSelect_ = new Select(right);
    scopeSelect_->setObjectName(QStringLiteral("liveTplScopeSelect"));
    populateScopeOptions(scopeSelect_, false);
    formGrid->addWidget(scopeSelect_, 0, 3);

    formGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("触发方式")), right), 1, 0);
    triggerKeySelect_ = new Select(right);
    triggerKeySelect_->setObjectName(QStringLiteral("liveTplTriggerKeySelect"));
    triggerKeySelect_->addItem(quesail::trText(QStringLiteral("仅 Tab 展开")),
                               int(quesail::TemplateTriggerKey::TabOnly));
    triggerKeySelect_->addItem(quesail::trText(QStringLiteral("空格或 Tab（自动替换）")),
                               int(quesail::TemplateTriggerKey::SpaceOrTab));
    formGrid->addWidget(triggerKeySelect_, 1, 1);

    formGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("说明")), right), 1, 2);
    descInput_ = new TextInput(right);
    descInput_->setObjectName(QStringLiteral("liveTplDescInput"));
    formGrid->addWidget(descInput_, 1, 3);
    formGrid->setColumnStretch(1, 1);
    formGrid->setColumnStretch(3, 1);
    rightLay->addLayout(formGrid);

    auto *flagsRow = new QHBoxLayout;
    flagsRow->setSpacing(14);
    enabledCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用")), right);
    enabledCheck_->setObjectName(QStringLiteral("liveTplEnabledCheck"));
    stmtStartCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅语句开头生效")), right);
    stmtStartCheck_->setObjectName(QStringLiteral("liveTplStmtStartCheck"));
    completionAfterCheck_ = new CheckBox(quesail::trText(QStringLiteral("展开后自动补全")), right);
    completionAfterCheck_->setObjectName(QStringLiteral("liveTplCompletionAfterCheck"));
    flagsRow->addWidget(enabledCheck_);
    flagsRow->addWidget(stmtStartCheck_);
    flagsRow->addWidget(completionAfterCheck_);
    flagsRow->addStretch(1);
    rightLay->addLayout(flagsRow);

    auto *bodyHeader = new QHBoxLayout;
    bodyHeader->setSpacing(4);
    bodyHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("模板内容")), right));
    bodyHeader->addStretch(1);
    const QList<QPair<QString, QString>> chips{
        {QStringLiteral("${1:表名}"), QStringLiteral("${1:table_name}")},
        {QStringLiteral("${2:条件}"), QStringLiteral("${2:1 = 1}")},
        {QStringLiteral("$END$"), QStringLiteral("$END$")},
        {QStringLiteral("$DATE$"), QStringLiteral("$DATE$")},
        {QStringLiteral("$SCHEMA$"), QStringLiteral("$SCHEMA$")},
        {QStringLiteral("$CLIPBOARD$"), QStringLiteral("$CLIPBOARD$")},
    };
    for (int i = 0; i < int(chips.size()); ++i) {
        const auto &chip = chips.at(i);
        auto *chipBtn = new Button(chip.first, QString(), right);
        chipBtn->setToolTip(quesail::trText(QStringLiteral("插入占位符 %1")).arg(chip.second));
        const QString tok = chip.second;
        connect(chipBtn, &QToolButton::clicked, this, [this, tok] { insertPlaceholder(tok); });
        bodyHeader->addWidget(chipBtn);
    }
    rightLay->addLayout(bodyHeader);

    bodyEditor_ = new SqlEditor(right);
    bodyEditor_->setObjectName(QStringLiteral("liveTplBodyEditor"));
    bodyEditor_->setStatementGutterEnabled(false);
    bodyEditor_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    bodyEditor_->setMinimumHeight(140);
    rightLay->addWidget(bodyEditor_, 2);

    rightLay->addWidget(new QLabel(quesail::trText(QStringLiteral("展开预览")), right));
    previewEdit_ = new QPlainTextEdit(right);
    previewEdit_->setObjectName(QStringLiteral("liveTplPreview"));
    previewEdit_->setReadOnly(true);
    previewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    previewEdit_->setMaximumHeight(92);
    rightLay->addWidget(previewEdit_, 1);

    saveBtn_ = new PushButton(quesail::trText(QStringLiteral("保存")), right);
    saveBtn_->setObjectName(QStringLiteral("liveTplSave"));
    saveBtn_->setProperty("primary", true);
    rightLay->addWidget(saveBtn_, 0, Qt::AlignRight);

    splitter->addWidget(right);
    splitter->setStretchFactor(0, 5);
    splitter->setStretchFactor(1, 5);
    tplLay->addWidget(splitter, 1);
    tabs_->addTab(tplPage, quesail::trText(QStringLiteral("自动替换与实时模板")));

    // Tab 2: Postfix rules
    auto *pfPage = new QWidget(tabs_);
    auto *pfLay = new QVBoxLayout(pfPage);
    auto *pfHint = new QLabel(quesail::trText(QStringLiteral("在表名或表达式后输入以下后缀并按 Tab 即可就地展开：")), pfPage);
    pfHint->setObjectName(QStringLiteral("muted"));
    pfLay->addWidget(pfHint);
    postfixTable_ = new QTableWidget(pfPage);
    postfixTable_->setColumnCount(2);
    postfixTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("后缀")),
        quesail::trText(QStringLiteral("展开规则"))
    });
    postfixTable_->horizontalHeader()->setStretchLastSection(true);
    postfixTable_->horizontalHeader()->resizeSection(0, 100);
    postfixTable_->verticalHeader()->hide();
    postfixTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    postfixTable_->setAlternatingRowColors(true);
    pfLay->addWidget(postfixTable_, 1);
    tabs_->addTab(pfPage, quesail::trText(QStringLiteral("后缀补全")));

    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(searchInput_, &QLineEdit::textChanged, this, [this] { refreshTreeFilter(); });
    connect(scopeFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { refreshTreeFilter(); });
    connect(tplList_, &QTreeWidget::currentItemChanged, this, [this] { loadSelectedIntoEditor(); });
    connect(tplList_, &QTreeWidget::itemChanged, this, &LiveTemplateManagerDialog::onItemCheckChanged);
    connect(scopeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { syncEditorDialectFromScope(); updateLivePreview(); });
    connect(bodyEditor_, &QPlainTextEdit::textChanged, this, [this] { updateLivePreview(); });

    connect(addBtn_, &QToolButton::clicked, this, [this] { addNewTemplate(); });
    connect(dupBtn_, &QToolButton::clicked, this, [this] { duplicateCurrentTemplate(); });
    connect(deleteBtn_, &QToolButton::clicked, this, [this] { deleteOrResetCurrentTemplate(); });
    connect(importBtn_, &QToolButton::clicked, this, [this] { importTemplates(); });
    connect(exportBtn_, &QToolButton::clicked, this, [this] { exportTemplates(); });
    connect(resetAllBtn_, &QToolButton::clicked, this, [this] { resetAllDefaults(); });
    connect(saveBtn_, &QPushButton::clicked, this, [this] { saveCurrentTemplate(); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    applyThemeStyles();
    populatePostfixTable();
    reloadTemplateList();
}

void LiveTemplateManagerDialog::populateScopeOptions(Select *combo, bool includeAllAndCustomFilter) {
    combo->clear();
    if (includeAllAndCustomFilter)
        combo->addItem(quesail::trText(QStringLiteral("全部范围")), QStringLiteral("all"));
    combo->addItem(quesail::trText(QStringLiteral("通用 SQL")), QStringLiteral("global:"));
    combo->addItem(quesail::trText(QStringLiteral("MySQL 族")), QStringLiteral("family:mysql_family"));
    combo->addItem(quesail::trText(QStringLiteral("PostgreSQL 族")), QStringLiteral("family:pg_family"));
    combo->addItem(quesail::trText(QStringLiteral("Oracle / 达梦 / 崖山")), QStringLiteral("family:oracle_family"));
    combo->addItem(quesail::databaseKindName(quesail::DatabaseKind::Dameng),
                   QStringLiteral("dialect:") + quesail::databaseKindKey(quesail::DatabaseKind::Dameng));
    combo->addItem(QStringLiteral("SQL Server"), QStringLiteral("family:sqlserver"));
    combo->addItem(QStringLiteral("SQLite"), QStringLiteral("family:sqlite"));
    combo->addItem(QStringLiteral("ClickHouse"), QStringLiteral("family:clickhouse"));
    if (includeAllAndCustomFilter)
        combo->addItem(quesail::trText(QStringLiteral("仅自定义与已修改")), QStringLiteral("custom"));
}

void LiveTemplateManagerDialog::applyThemeStyles() {
    if (bodyEditor_)
        bodyEditor_->refreshTheme();
}

void LiveTemplateManagerDialog::populatePostfixTable() {
    const auto rules = quesail::builtInSqlPostfixRules();
    postfixTable_->setRowCount(int(rules.size()));
    for (int i = 0; i < int(rules.size()); ++i) {
        postfixTable_->setItem(i, 0, new QTableWidgetItem(rules.at(i).first));
        postfixTable_->setItem(i, 1, new QTableWidgetItem(rules.at(i).second));
    }
}

void LiveTemplateManagerDialog::reloadTemplateList() {
    builtIns_ = quesail::builtInSqlLiveTemplates();
    customOverrides_ = quesail::loadCustomSqlLiveTemplates();
    templates_ = quesail::mergedSqlLiveTemplates();

    updatingChecks_ = true;
    const int prevIdx = currentTemplateIndex();
    const QString prevId = (prevIdx >= 0 && prevIdx < int(templates_.size())) ? templates_.at(prevIdx).id : QString();
    tplList_->clear();

    QTreeWidgetItem *selectItem = nullptr;
    for (int i = 0; i < int(templates_.size()); ++i) {
        const auto &t = templates_.at(i);
        const bool hasOverride = std::any_of(customOverrides_.cbegin(), customOverrides_.cend(),
                                             [&](const auto &c) { return isSameEntry(c, t); });
        const QString sourceText = t.builtIn
                                       ? (hasOverride ? quesail::trText(QStringLiteral("已修改"))
                                                      : quesail::trText(QStringLiteral("内置")))
                                       : quesail::trText(QStringLiteral("自定义"));
        auto *item = new QTreeWidgetItem(QStringList{
            t.trigger,
            triggerKeyBadge(t.triggerKey),
            quesail::liveTemplateScopeDisplayName(t.scopeKind, t.scopeKey),
            t.description,
            sourceText
        });
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, t.enabled ? Qt::Checked : Qt::Unchecked);
        item->setData(0, Qt::UserRole, i);
        tplList_->addTopLevelItem(item);
        if (!prevId.isEmpty() && t.id == prevId)
            selectItem = item;
    }
    updatingChecks_ = false;
    refreshTreeFilter();

    if (selectItem && !selectItem->isHidden()) {
        tplList_->setCurrentItem(selectItem);
    } else {
        for (int i = 0; i < tplList_->topLevelItemCount(); ++i) {
            if (!tplList_->topLevelItem(i)->isHidden()) {
                tplList_->setCurrentItem(tplList_->topLevelItem(i));
                break;
            }
        }
    }
}

void LiveTemplateManagerDialog::refreshTreeFilter() {
    const QString kw = searchInput_ ? searchInput_->text().trimmed().toLower() : QString();
    const QString scopeFilter = scopeFilterSelect_ ? scopeFilterSelect_->currentData().toString() : QStringLiteral("all");

    for (int i = 0; i < tplList_->topLevelItemCount(); ++i) {
        auto *item = tplList_->topLevelItem(i);
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= int(templates_.size()))
            continue;
        const auto &t = templates_.at(idx);

        bool matchScope = true;
        if (scopeFilter == QLatin1String("custom")) {
            const bool overridden = std::any_of(customOverrides_.cbegin(), customOverrides_.cend(),
                                                [&](const auto &c) { return isSameEntry(c, t); });
            matchScope = !t.builtIn || overridden;
        } else if (scopeFilter != QLatin1String("all")) {
            matchScope = (makeScopeToken(t.scopeKind, t.scopeKey) == scopeFilter);
        }

        bool matchKw = true;
        if (!kw.isEmpty()) {
            matchKw = t.trigger.toLower().contains(kw) ||
                      t.description.toLower().contains(kw) ||
                      t.body.toLower().contains(kw);
        }
        item->setHidden(!(matchScope && matchKw));
    }
}

int LiveTemplateManagerDialog::currentTemplateIndex() const {
    auto *item = tplList_ ? tplList_->currentItem() : nullptr;
    if (!item)
        return -1;
    const int idx = item->data(0, Qt::UserRole).toInt();
    return (idx >= 0 && idx < int(templates_.size())) ? idx : -1;
}

void LiveTemplateManagerDialog::loadSelectedIntoEditor() {
    const int idx = currentTemplateIndex();
    if (idx < 0)
        return;
    const auto &t = templates_.at(idx);
    loadingSelection_ = true;

    triggerInput_->setText(t.trigger);
    descInput_->setText(t.description);
    {
        const QSignalBlocker b(scopeSelect_);
        const int si = scopeSelect_->findData(makeScopeToken(t.scopeKind, t.scopeKey));
        scopeSelect_->setCurrentIndex(si >= 0 ? si : 0);
    }
    {
        const QSignalBlocker b(triggerKeySelect_);
        const int ti = triggerKeySelect_->findData(int(t.triggerKey));
        triggerKeySelect_->setCurrentIndex(ti >= 0 ? ti : 0);
    }
    enabledCheck_->setChecked(t.enabled);
    stmtStartCheck_->setChecked(t.statementStartOnly);
    completionAfterCheck_->setChecked(t.triggerCompletionAfter);

    syncEditorDialectFromScope();
    bodyEditor_->setPlainText(t.body);

    const bool hasOverride = std::any_of(customOverrides_.cbegin(), customOverrides_.cend(),
                                         [&](const auto &c) { return isSameEntry(c, t); });
    deleteBtn_->setText(t.builtIn ? quesail::trText(QStringLiteral("恢复此项"))
                                  : quesail::trText(QStringLiteral("删除")));
    deleteBtn_->setEnabled(!t.builtIn || hasOverride);

    loadingSelection_ = false;
    updateLivePreview();
}

void LiveTemplateManagerDialog::syncEditorDialectFromScope() {
    if (!bodyEditor_ || !scopeSelect_)
        return;
    const auto pair = parseScopeToken(scopeSelect_->currentData().toString());
    bodyEditor_->setDiagnosticContext(representativeDialectForScope(pair.first, pair.second));
}

void LiveTemplateManagerDialog::updateLivePreview() {
    if (!previewEdit_ || !bodyEditor_)
        return;
    const auto pair = parseScopeToken(scopeSelect_ ? scopeSelect_->currentData().toString() : QString());
    quesail::LiveTemplateContext ctx;
    ctx.dialect = representativeDialectForScope(pair.first, pair.second);
    ctx.database = QStringLiteral("demo_db");
    ctx.schema = QStringLiteral("public");
    ctx.user = QStringLiteral("dba");
    ctx.clipboard = QStringLiteral("clipboard_text");
    ctx.keywordCase = quesail::loadLiveTemplateSettings().followKeywordCase
                          ? quesail::liveTemplateKeywordCase()
                          : quesail::LiveTemplateKeywordCase::Preserve;
    const auto res = quesail::parseLiveTemplateBody(bodyEditor_->toPlainText(), 0, 0, {}, ctx);
    previewEdit_->setPlainText(res.expandedText);
}

void LiveTemplateManagerDialog::insertPlaceholder(const QString &token) {
    if (!bodyEditor_)
        return;
    bodyEditor_->setFocus();
    QTextCursor tc = bodyEditor_->textCursor();
    tc.insertText(token);
    bodyEditor_->setTextCursor(tc);
}

void LiveTemplateManagerDialog::addNewTemplate() {
    tplList_->clearSelection();
    tplList_->setCurrentItem(nullptr);
    loadingSelection_ = true;
    triggerInput_->clear();
    descInput_->clear();
    enabledCheck_->setChecked(true);
    stmtStartCheck_->setChecked(false);
    completionAfterCheck_->setChecked(false);
    triggerKeySelect_->setCurrentIndex(triggerKeySelect_->findData(int(quesail::TemplateTriggerKey::SpaceOrTab)));
    bodyEditor_->setPlainText(QStringLiteral("SELECT * FROM ${1:table_name};$END$"));
    deleteBtn_->setEnabled(false);
    loadingSelection_ = false;
    updateLivePreview();
    triggerInput_->setFocus();
}

void LiveTemplateManagerDialog::duplicateCurrentTemplate() {
    const int idx = currentTemplateIndex();
    if (idx < 0)
        return;
    const auto src = templates_.at(idx);
    tplList_->setCurrentItem(nullptr);
    loadingSelection_ = true;
    triggerInput_->setText(src.trigger + QStringLiteral("_copy"));
    descInput_->setText(src.description);
    scopeSelect_->setCurrentIndex(qMax(0, scopeSelect_->findData(makeScopeToken(src.scopeKind, src.scopeKey))));
    triggerKeySelect_->setCurrentIndex(qMax(0, triggerKeySelect_->findData(int(src.triggerKey))));
    enabledCheck_->setChecked(true);
    stmtStartCheck_->setChecked(src.statementStartOnly);
    completionAfterCheck_->setChecked(src.triggerCompletionAfter);
    bodyEditor_->setPlainText(src.body);
    deleteBtn_->setEnabled(false);
    loadingSelection_ = false;
    updateLivePreview();
    triggerInput_->setFocus();
}

void LiveTemplateManagerDialog::saveCurrentTemplate() {
    const QString trig = triggerInput_->text().trimmed();
    const QString body = bodyEditor_->toPlainText();
    if (trig.isEmpty() || body.isEmpty()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("保存模板")),
                               quesail::trText(QStringLiteral("触发词和模板内容不能为空。")));
        return;
    }
    const auto scopePair = parseScopeToken(scopeSelect_->currentData().toString());
    quesail::SqlLiveTemplate entry;
    entry.trigger = trig;
    entry.description = descInput_->text().trimmed();
    entry.body = body;
    entry.scopeKind = scopePair.first;
    entry.scopeKey = scopePair.second;
    entry.triggerKey = static_cast<quesail::TemplateTriggerKey>(triggerKeySelect_->currentData().toInt());
    entry.enabled = enabledCheck_->isChecked();
    entry.statementStartOnly = stmtStartCheck_->isChecked();
    entry.triggerCompletionAfter = completionAfterCheck_->isChecked();

    const int idx = currentTemplateIndex();
    if (idx >= 0 && templates_.at(idx).builtIn &&
        templates_.at(idx).trigger.compare(trig, Qt::CaseInsensitive) == 0 &&
        templates_.at(idx).scopeKind == entry.scopeKind &&
        templates_.at(idx).scopeKey.compare(entry.scopeKey, Qt::CaseInsensitive) == 0) {
        entry.id = templates_.at(idx).id;
        entry.builtIn = true;
    } else if (idx >= 0 && !templates_.at(idx).builtIn) {
        entry.id = templates_.at(idx).id.isEmpty()
                       ? (QStringLiteral("user.") + QUuid::createUuid().toString(QUuid::WithoutBraces))
                       : templates_.at(idx).id;
        entry.builtIn = false;
    } else {
        entry.id = QStringLiteral("user.") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        entry.builtIn = false;
    }

    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    bool replaced = false;
    for (int i = 0; i < int(custom.size()); ++i) {
        if (isSameEntry(custom.at(i), entry)) {
            custom[i] = entry;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        custom.append(entry);
    quesail::saveCustomSqlLiveTemplates(custom);
    reloadTemplateList();
}

void LiveTemplateManagerDialog::deleteOrResetCurrentTemplate() {
    const int idx = currentTemplateIndex();
    if (idx < 0)
        return;
    const auto &target = templates_.at(idx);
    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    QVector<quesail::SqlLiveTemplate> kept;
    for (int i = 0; i < int(custom.size()); ++i) {
        if (!isSameEntry(custom.at(i), target))
            kept.append(custom.at(i));
    }
    quesail::saveCustomSqlLiveTemplates(kept);
    reloadTemplateList();
}

void LiveTemplateManagerDialog::onItemCheckChanged(QTreeWidgetItem *item, int column) {
    if (updatingChecks_ || loadingSelection_ || !item || column != 0)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= int(templates_.size()))
        return;
    quesail::SqlLiveTemplate entry = templates_.at(idx);
    const bool checked = (item->checkState(0) == Qt::Checked);
    if (entry.enabled == checked)
        return;
    entry.enabled = checked;

    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    bool replaced = false;
    for (int i = 0; i < int(custom.size()); ++i) {
        if (isSameEntry(custom.at(i), entry)) {
            custom[i] = entry;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        custom.append(entry);
    quesail::saveCustomSqlLiveTemplates(custom);
    templates_[idx].enabled = checked;
    if (currentTemplateIndex() == idx)
        enabledCheck_->setChecked(checked);
}

void LiveTemplateManagerDialog::importTemplates() {
    const QString path = chooseOpenFile(
        this,
        quesail::trText(QStringLiteral("导入自动替换或实时模板")),
        QString(),
        quesail::trText(QStringLiteral("模板与自动替换 (*.json *.txt);;JSON 模板 (*.json);;PL/SQL Developer 自动替换 (*.txt)")));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导入失败")),
                               quesail::trText(QStringLiteral("无法读取文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray raw = file.readAll();
    QVector<quesail::SqlLiveTemplate> imported;
    if (path.endsWith(QStringLiteral(".txt"), Qt::CaseInsensitive)) {
        const auto scopePair = parseScopeToken(scopeSelect_->currentData().toString());
        imported = quesail::importAutoReplaceTxt(QString::fromUtf8(raw), scopePair.first, scopePair.second);
    } else {
        QString err;
        imported = quesail::importLiveTemplatesJson(raw, &err);
        if (!err.isEmpty()) {
            MessageDialog::warning(this, quesail::trText(QStringLiteral("导入失败")), err);
            return;
        }
    }
    if (imported.isEmpty()) {
        MessageDialog::information(this, quesail::trText(QStringLiteral("导入模板")),
                                   quesail::trText(QStringLiteral("未在文件中解析到有效模板条目。")));
        return;
    }

    QVector<quesail::SqlLiveTemplate> custom = quesail::loadCustomSqlLiveTemplates();
    for (int i = 0; i < int(imported.size()); ++i) {
        const auto &imp = imported.at(i);
        bool replaced = false;
        for (int j = 0; j < int(custom.size()); ++j) {
            if (isSameEntry(custom.at(j), imp)) {
                custom[j] = imp;
                replaced = true;
                break;
            }
        }
        if (!replaced)
            custom.append(imp);
    }
    quesail::saveCustomSqlLiveTemplates(custom);
    reloadTemplateList();
    MessageDialog::information(this, quesail::trText(QStringLiteral("导入成功")),
                               quesail::trText(QStringLiteral("已导入 %1 条模板或自动替换规则。"))
                                   .arg(int(imported.size())));
}

void LiveTemplateManagerDialog::exportTemplates() {
    QString selectedFilter;
    const QString path = chooseExportFile(
        this,
        quesail::trText(QStringLiteral("导出自动替换或实时模板")),
        ExportContext{},
        QStringLiteral("live-templates"),
        quesail::trText(QStringLiteral("JSON 模板 (*.json);;PL/SQL Developer 自动替换 (*.txt)")),
        &selectedFilter);
    if (path.isEmpty())
        return;

    const bool asTxt = path.endsWith(QStringLiteral(".txt"), Qt::CaseInsensitive) ||
                       (!path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive) &&
                        selectedFilter.contains(QStringLiteral("txt"), Qt::CaseInsensitive));
    const QByteArray bytes = asTxt
                                 ? quesail::exportAutoReplaceTxt(templates_).toUtf8()
                                 : quesail::exportLiveTemplatesJson(customOverrides_.isEmpty() ? templates_ : customOverrides_);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")),
                               quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    MessageDialog::information(this, quesail::trText(QStringLiteral("导出成功")),
                               quesail::trText(QStringLiteral("已导出到：%1")).arg(QFileInfo(path).fileName()));
}

void LiveTemplateManagerDialog::resetAllDefaults() {
    if (MessageDialog::question(
            this,
            quesail::trText(QStringLiteral("恢复默认模板")),
            quesail::trText(QStringLiteral("确认清除所有自定义模板与对内置模板的修改，并恢复默认配置？")),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    quesail::resetAllCustomSqlLiveTemplates();
    reloadTemplateList();
}

} // namespace quesail::ui
