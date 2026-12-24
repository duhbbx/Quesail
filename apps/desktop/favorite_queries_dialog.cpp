// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "favorite_queries_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/table_crud_templates.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QUuid>
#include <QVBoxLayout>
#include <stdexcept>

namespace quesail::ui {
namespace {

constexpr int kMaxDetectedParams = 128;

QString compactScopeText(const QuerySnippet &s) {
    if (s.profileId.isEmpty() && s.database.isEmpty())
        return QStringLiteral("global");
    if (s.database.isEmpty())
        return s.profileId;
    if (s.profileId.isEmpty())
        return s.database;
    return s.profileId + QStringLiteral(" / ") + s.database;
}

bool matchesSearchFilter(const QuerySnippet &s, const QString &needle) {
    if (needle.isEmpty())
        return true;
    return s.name.contains(needle, Qt::CaseInsensitive) ||
           s.description.contains(needle, Qt::CaseInsensitive) ||
           s.sql.contains(needle, Qt::CaseInsensitive);
}

} // namespace

FavoriteQueriesDialog::FavoriteQueriesDialog(const FavoriteQueriesContext &context,
                                             QWidget *parent)
    : Dialog(parent)
    , context_(context) {
    setWindowTitle(quesail::trText(QStringLiteral("收藏查询与快速运行")));
    resize(980, 660);
    setMinimumSize(820, 540);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this]() { applyCardStyles(); });

    if (!context_.storePath.trimmed().isEmpty()) {
        reloadFromStore();
    } else {
        refreshList();
    }
}

FavoriteQueriesDialog *FavoriteQueriesDialog::openModeless(const FavoriteQueriesContext &context,
                                                           QWidget *parent) {
    auto *dlg = new FavoriteQueriesDialog(context, parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
    return dlg;
}

void FavoriteQueriesDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(10);

    // Header Banner Card
    auto *headerCard = new QFrame(this);
    cards_.append(headerCard);
    styleCardPanel(headerCard);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(10);

    auto *iconLabel = new QLabel(headerCard);
    const QIcon icon = (context_.kind != DatabaseKind::Unknown)
                           ? databaseIcon(context_.kind)
                           : objectIcon(QStringLiteral("query"));
    iconLabel->setPixmap(icon.pixmap(28, 28));
    iconLabel->setFixedSize(28, 28);
    headerLayout->addWidget(iconLabel);

    auto *titleBox = new QVBoxLayout();
    titleBox->setSpacing(2);
    auto *titleLabel = new QLabel(quesail::trText(QStringLiteral("收藏查询与快速运行")), headerCard);
    applyRelativeFont(titleLabel, 3, true);
    titleBox->addWidget(titleLabel);

    QString subtitle;
    if (!context_.profileName.trimmed().isEmpty()) {
        subtitle = context_.profileName.trimmed();
        if (!context_.database.trimmed().isEmpty())
            subtitle += QStringLiteral(" / ") + context_.database.trimmed();
    } else if (!context_.database.trimmed().isEmpty()) {
        subtitle = context_.database.trimmed();
    } else {
        subtitle = quesail::trText(QStringLiteral("全局查询片段库"));
    }
    headerSubtitle_ = new QLabel(subtitle, headerCard);
    headerSubtitle_->setProperty("i18nSkip", true);
    headerSubtitle_->setProperty("muted", true);
    titleBox->addWidget(headerSubtitle_);
    headerLayout->addLayout(titleBox, 1);

    modeBadge_ = makeBadgeLabel(
        context_.storePath.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("内存模式"))
            : quesail::trText(QStringLiteral("本地存储")),
        context_.storePath.trimmed().isEmpty() ? QStringLiteral("dev") : QStringLiteral("test"),
        headerCard);
    headerLayout->addWidget(modeBadge_);

    countBadge_ = makeBadgeLabel(QStringLiteral("0"), QStringLiteral("default"), headerCard);
    countBadge_->setProperty("i18nSkip", true);
    headerLayout->addWidget(countBadge_);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), headerCard);
    headerLayout->addWidget(refreshBtn_);
    root->addWidget(headerCard);

    // Main Horizontal Splitter
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    // Left Card: Search + Scope + Favorites List
    auto *leftCard = new QFrame(splitter);
    cards_.append(leftCard);
    styleCardPanel(leftCard);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(12, 12, 12, 12);
    leftLayout->setSpacing(8);

    auto *leftTitle = new QLabel(quesail::trText(QStringLiteral("收藏列表")), leftCard);
    applyRelativeFont(leftTitle, 1, true);
    leftLayout->addWidget(leftTitle);

    searchInput_ = new TextInput(leftCard);
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索名称、描述或 SQL")));
    searchInput_->setClearButtonEnabled(true);
    leftLayout->addWidget(searchInput_);

    scopeOnlyCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅当前连接/数据库")), leftCard);
    const bool hasScope = !context_.profileId.trimmed().isEmpty() ||
                          !context_.database.trimmed().isEmpty();
    scopeOnlyCheck_->setEnabled(hasScope);
    scopeOnlyCheck_->setChecked(false);
    leftLayout->addWidget(scopeOnlyCheck_);

    listWidget_ = new QListWidget(leftCard);
    listWidget_->setAlternatingRowColors(true);
    listWidget_->setSelectionMode(QAbstractItemView::SingleSelection);
    listWidget_->setUniformItemSizes(true);
    leftLayout->addWidget(listWidget_, 1);

    auto *listActions = new QHBoxLayout();
    listActions->setSpacing(6);
    addBtn_ = new PushButton(quesail::trText(QStringLiteral("新建")), leftCard);
    editBtn_ = new PushButton(quesail::trText(QStringLiteral("编辑")), leftCard);
    deleteBtn_ = new PushButton(quesail::trText(QStringLiteral("删除")), leftCard);
    listActions->addWidget(addBtn_);
    listActions->addWidget(editBtn_);
    listActions->addWidget(deleteBtn_);
    leftLayout->addLayout(listActions);

    splitter->addWidget(leftCard);

    // Right Stacked Widget: Detail/Run View vs Inline Add/Edit Form
    detailStack_ = new QStackedWidget(splitter);

    // Page 0: Detail + Parameter Fill
    auto *detailPage = new QWidget(detailStack_);
    auto *detailPageLayout = new QVBoxLayout(detailPage);
    detailPageLayout->setContentsMargins(0, 0, 0, 0);
    detailPageLayout->setSpacing(10);

    auto *rightSplitter = new QSplitter(Qt::Vertical, detailPage);
    rightSplitter->setChildrenCollapsible(false);

    auto *previewCard = new QFrame(rightSplitter);
    cards_.append(previewCard);
    styleCardPanel(previewCard);
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(14, 12, 14, 12);
    previewLayout->setSpacing(8);

    auto *detailHeader = new QHBoxLayout();
    detailHeader->setSpacing(8);
    detailTitle_ = new QLabel(quesail::trText(QStringLiteral("请选择一条收藏查询")), previewCard);
    detailTitle_->setProperty("i18nSkip", true);
    applyRelativeFont(detailTitle_, 1, true);
    detailHeader->addWidget(detailTitle_, 1);

    detailScopeBadge_ = makeBadgeLabel(QString(), QStringLiteral("default"), previewCard);
    detailScopeBadge_->setProperty("i18nSkip", true);
    detailHeader->addWidget(detailScopeBadge_);

    substitutePreviewCheck_ = new CheckBox(quesail::trText(QStringLiteral("实时预览参数替换")), previewCard);
    substitutePreviewCheck_->setChecked(true);
    detailHeader->addWidget(substitutePreviewCheck_);
    previewLayout->addLayout(detailHeader);

    detailDesc_ = new QLabel(previewCard);
    detailDesc_->setProperty("i18nSkip", true);
    detailDesc_->setProperty("muted", true);
    detailDesc_->setWordWrap(true);
    previewLayout->addWidget(detailDesc_);

    sqlPreview_ = new MultiLineInput(previewCard);
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreview_->setPlaceholderText(quesail::trText(QStringLiteral("SQL 预览区域")));
    previewLayout->addWidget(sqlPreview_, 1);

    rightSplitter->addWidget(previewCard);

    // Parameter Fill Card
    auto *paramCard = new QFrame(rightSplitter);
    cards_.append(paramCard);
    styleCardPanel(paramCard);
    auto *paramLayout = new QVBoxLayout(paramCard);
    paramLayout->setContentsMargins(14, 12, 14, 12);
    paramLayout->setSpacing(8);

    auto *paramHeader = new QHBoxLayout();
    paramHeader->setSpacing(8);
    auto *paramTitle = new QLabel(quesail::trText(QStringLiteral("查询参数填充")), paramCard);
    applyRelativeFont(paramTitle, 1, true);
    paramHeader->addWidget(paramTitle);
    auto *paramHint = new QLabel(quesail::trText(QStringLiteral("自动识别 :param 与 {{param}}")), paramCard);
    paramHint->setProperty("muted", true);
    paramHeader->addWidget(paramHint, 1);
    paramCountBadge_ = makeBadgeLabel(QStringLiteral("0"), QStringLiteral("default"), paramCard);
    paramCountBadge_->setProperty("i18nSkip", true);
    paramHeader->addWidget(paramCountBadge_);
    paramLayout->addLayout(paramHeader);

    paramTable_ = new QTableWidget(0, 2, paramCard);
    paramTable_->setHorizontalHeaderLabels(
        QStringList{quesail::trText(QStringLiteral("参数名")),
                    quesail::trText(QStringLiteral("参数值"))});
    paramTable_->setAlternatingRowColors(true);
    paramTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    paramTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    paramTable_->setShowGrid(false);
    paramTable_->verticalHeader()->setVisible(false);
    paramTable_->verticalHeader()->setDefaultSectionSize(30);
    paramTable_->horizontalHeader()->setStretchLastSection(true);
    paramTable_->setColumnWidth(0, 180);
    paramLayout->addWidget(paramTable_, 1);

    rightSplitter->addWidget(paramCard);
    rightSplitter->setStretchFactor(0, 3);
    rightSplitter->setStretchFactor(1, 2);
    rightSplitter->setSizes(QList<int>{320, 180});

    detailPageLayout->addWidget(rightSplitter);
    detailStack_->addWidget(detailPage);

    // Page 1: Add / Edit Inline Form
    auto *formCard = new QFrame(detailStack_);
    cards_.append(formCard);
    styleCardPanel(formCard);
    auto *formOuter = new QVBoxLayout(formCard);
    formOuter->setContentsMargins(16, 16, 16, 16);
    formOuter->setSpacing(12);

    formTitle_ = new QLabel(quesail::trText(QStringLiteral("新建收藏查询")), formCard);
    applyRelativeFont(formTitle_, 1, true);
    formOuter->addWidget(formTitle_);

    auto *form = new QFormLayout();
    form->setSpacing(10);

    formNameInput_ = new TextInput(formCard);
    formNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入唯一的收藏名称")));
    form->addRow(quesail::trText(QStringLiteral("名称")), formNameInput_);

    formDescInput_ = new TextInput(formCard);
    formDescInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选用途说明")));
    form->addRow(quesail::trText(QStringLiteral("描述")), formDescInput_);

    formOuter->addLayout(form);

    auto *sqlLabel = new QLabel(quesail::trText(QStringLiteral("SQL 模板（支持 :param 与 {{param}}）")), formCard);
    formOuter->addWidget(sqlLabel);

    formSqlInput_ = new MultiLineInput(formCard);
    formSqlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    formSqlInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如：SELECT * FROM users WHERE id = :id LIMIT 50;")));
    formOuter->addWidget(formSqlInput_, 1);

    formHintLabel_ = new QLabel(formCard);
    formHintLabel_->setProperty("muted", true);
    formHintLabel_->setWordWrap(true);
    formOuter->addWidget(formHintLabel_);

    auto *formButtons = new QHBoxLayout();
    formButtons->setSpacing(8);
    formButtons->addStretch(1);
    formCancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消")), formCard);
    formSaveBtn_ = new PushButton(quesail::trText(QStringLiteral("保存收藏")), formCard);
    formSaveBtn_->setProperty("primary", true);
    formButtons->addWidget(formCancelBtn_);
    formButtons->addWidget(formSaveBtn_);
    formOuter->addLayout(formButtons);

    detailStack_->addWidget(formCard);

    splitter->addWidget(detailStack_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes(QList<int>{290, 650});
    root->addWidget(splitter, 1);

    // Footer Bar
    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    footer->addWidget(statusLabel_, 1);

    insertBtn_ = new PushButton(quesail::trText(QStringLiteral("插入编辑器")), this);
    runBtn_ = new PushButton(quesail::trText(QStringLiteral("立即运行")), this);
    runBtn_->setProperty("primary", true);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(insertBtn_);
    footer->addWidget(runBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    // Signal wiring
    connect(refreshBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::reloadFromStore);
    connect(searchInput_, &QLineEdit::textChanged, this, [this](const QString &) { refreshList(); });
    connect(scopeOnlyCheck_, &QCheckBox::toggled, this, [this](bool) { refreshList(); });
    connect(listWidget_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *current, QListWidgetItem *) {
                selectedId_ = current ? current->data(Qt::UserRole).toString() : QString();
                if (detailStack_->currentIndex() == 0)
                    refreshDetailPane();
            });
    connect(listWidget_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *) { emitInsertSql(); });

    connect(addBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::beginCreateFavorite);
    connect(editBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::beginEditFavorite);
    connect(deleteBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::archiveSelectedFavorite);

    connect(formSaveBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::saveEditorForm);
    connect(formCancelBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::cancelEditorForm);

    connect(substitutePreviewCheck_, &QCheckBox::toggled, this, [this](bool) { updateSqlPreview(); });
    connect(paramTable_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (updatingParams_ || !item || item->column() != 1 || selectedId_.isEmpty())
            return;
        const int row = item->row();
        if (row < 0 || row >= int(currentParamNames_.size()))
            return;
        paramValuesById_[selectedId_].insert(currentParamNames_.at(row), item->text());
        updateSqlPreview();
    });

    connect(insertBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::emitInsertSql);
    connect(runBtn_, &QPushButton::clicked, this, &FavoriteQueriesDialog::emitRunSql);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);
}

void FavoriteQueriesDialog::applyCardStyles() {
    for (int i = 0; i < int(cards_.size()); ++i)
        styleCardPanel(cards_.at(i));
}

void FavoriteQueriesDialog::setLibrary(const QuerySnippetLibrary &library) {
    library_ = library;
    refreshList();
}

void FavoriteQueriesDialog::reloadFromStore() {
    if (context_.storePath.trimmed().isEmpty()) {
        refreshList();
        updateStatus(quesail::trText(QStringLiteral("已刷新当前内存列表")));
        return;
    }
    try {
        library_ = loadQuerySnippets(context_.storePath);
        refreshList();
        updateStatus(quesail::trText(QStringLiteral("已从本地存储加载 %1 条收藏"))
                         .arg(visibleFavoriteCount()),
                     QStringLiteral("success"));
    } catch (const std::exception &e) {
        updateStatus(quesail::trText(QStringLiteral("加载失败：%1"))
                         .arg(QString::fromUtf8(e.what())),
                     QStringLiteral("error"));
    }
}

int FavoriteQueriesDialog::visibleFavoriteCount() const {
    return listWidget_ ? listWidget_->count() : 0;
}

bool FavoriteQueriesDialog::selectFavoriteById(const QString &id) {
    if (!listWidget_)
        return false;
    for (int i = 0; i < listWidget_->count(); ++i) {
        QListWidgetItem *item = listWidget_->item(i);
        if (item && item->data(Qt::UserRole).toString() == id) {
            listWidget_->setCurrentRow(i);
            return true;
        }
    }
    return false;
}

const QuerySnippet *FavoriteQueriesDialog::findFavorite(const QString &id) const {
    return library_.find(id);
}

QString FavoriteQueriesDialog::effectiveProfileId() const {
    const QString p = context_.profileId.trimmed();
    return p.isEmpty() ? QStringLiteral("global") : p;
}

QString FavoriteQueriesDialog::effectiveDatabase() const {
    const QString d = context_.database.trimmed();
    return d.isEmpty() ? QStringLiteral("default") : d;
}

void FavoriteQueriesDialog::refreshList() {
    if (!listWidget_)
        return;

    const QString prevSelected = selectedId_;
    const QString needle = searchInput_ ? searchInput_->text().trimmed() : QString();
    const bool scopeOnly = scopeOnlyCheck_ && scopeOnlyCheck_->isEnabled() && scopeOnlyCheck_->isChecked();
    const QString targetProfile = context_.profileId.trimmed();
    const QString targetDb = context_.database.trimmed();

    listWidget_->blockSignals(true);
    listWidget_->clear();

    int restoreRow = -1;
    for (int i = 0; i < int(library_.snippets.size()); ++i) {
        const QuerySnippet &s = library_.snippets.at(i);
        if (s.archived)
            continue;
        if (scopeOnly) {
            if (!targetProfile.isEmpty() && s.profileId != targetProfile)
                continue;
            if (!targetDb.isEmpty() && s.database != targetDb)
                continue;
        }
        if (!matchesSearchFilter(s, needle))
            continue;

        auto *item = new QListWidgetItem(s.name, listWidget_);
        item->setData(Qt::UserRole, s.id);
        item->setToolTip(compactScopeText(s) + (s.description.isEmpty() ? QString() : (QLatin1Char('\n') + s.description)));
        if (s.id == prevSelected)
            restoreRow = listWidget_->count() - 1;
    }

    if (restoreRow >= 0) {
        listWidget_->setCurrentRow(restoreRow);
        selectedId_ = prevSelected;
    } else if (listWidget_->count() > 0) {
        listWidget_->setCurrentRow(0);
        selectedId_ = listWidget_->item(0)->data(Qt::UserRole).toString();
    } else {
        selectedId_.clear();
    }
    listWidget_->blockSignals(false);

    updateHeaderBadge();
    if (detailStack_->currentIndex() == 0)
        refreshDetailPane();
}

void FavoriteQueriesDialog::updateHeaderBadge() {
    if (countBadge_)
        countBadge_->setText(QString::number(visibleFavoriteCount()));
}

void FavoriteQueriesDialog::refreshDetailPane() {
    const QuerySnippet *fav = findFavorite(selectedId_);
    const bool hasSelection = (fav != nullptr && !fav->archived);

    editBtn_->setEnabled(hasSelection);
    deleteBtn_->setEnabled(hasSelection);
    insertBtn_->setEnabled(hasSelection && detailStack_->currentIndex() == 0);
    runBtn_->setEnabled(hasSelection && detailStack_->currentIndex() == 0);

    if (!hasSelection) {
        detailTitle_->setText(quesail::trText(QStringLiteral("请选择一条收藏查询")));
        detailScopeBadge_->setText(QString());
        detailScopeBadge_->hide();
        detailDesc_->setText(quesail::trText(QStringLiteral("点击左侧“新建”添加可复用的参数化 SQL")));
        sqlPreview_->clear();
        rebuildParamTable(QString());
        return;
    }

    detailTitle_->setText(fav->name);
    detailScopeBadge_->setText(compactScopeText(*fav));
    detailScopeBadge_->show();
    detailDesc_->setText(fav->description.isEmpty()
                             ? quesail::trText(QStringLiteral("无描述"))
                             : fav->description);
    rebuildParamTable(fav->sql);
    updateSqlPreview();
}

void FavoriteQueriesDialog::rebuildParamTable(const QString &sql) {
    if (!paramTable_)
        return;

    updatingParams_ = true;
    paramTable_->setRowCount(0);
    currentParamNames_ = extractFavoriteQueryParams(sql);
    if (int(currentParamNames_.size()) > kMaxDetectedParams)
        currentParamNames_ = currentParamNames_.mid(0, kMaxDetectedParams);

    const QHash<QString, QString> storedValues = paramValuesById_.value(selectedId_);
    paramTable_->setRowCount(int(currentParamNames_.size()));
    for (int i = 0; i < int(currentParamNames_.size()); ++i) {
        const QString &name = currentParamNames_.at(i);
        auto *keyItem = new QTableWidgetItem(name);
        keyItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        paramTable_->setItem(i, 0, keyItem);

        auto *valItem = new QTableWidgetItem(storedValues.value(name));
        valItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
        paramTable_->setItem(i, 1, valItem);
    }

    if (paramCountBadge_)
        paramCountBadge_->setText(QString::number(int(currentParamNames_.size())));
    updatingParams_ = false;
}

QString FavoriteQueriesDialog::resolvedPreviewSql() const {
    const QuerySnippet *fav = findFavorite(selectedId_);
    if (!fav || fav->archived)
        return QString();
    const QHash<QString, QString> values = paramValuesById_.value(selectedId_);
    return values.isEmpty() ? fav->sql : applyFavoriteQueryParams(fav->sql, values);
}

void FavoriteQueriesDialog::updateSqlPreview() {
    const QuerySnippet *fav = findFavorite(selectedId_);
    if (!fav || fav->archived) {
        sqlPreview_->clear();
        return;
    }
    const bool applySubs = substitutePreviewCheck_ && substitutePreviewCheck_->isChecked();
    sqlPreview_->setPlainText(applySubs ? resolvedPreviewSql() : fav->sql);
}

void FavoriteQueriesDialog::updateStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

void FavoriteQueriesDialog::beginCreateFavorite() {
    creatingNew_ = true;
    editingId_.clear();
    formTitle_->setText(quesail::trText(QStringLiteral("新建收藏查询")));
    formNameInput_->setEnabled(true);
    formNameInput_->clear();
    formDescInput_->clear();
    formSqlInput_->clear();
    formHintLabel_->setText(
        quesail::trText(QStringLiteral("归属范围：%1 / %2"))
            .arg(effectiveProfileId(), effectiveDatabase()));
    detailStack_->setCurrentIndex(1);
    insertBtn_->setEnabled(false);
    runBtn_->setEnabled(false);
    formNameInput_->setFocus();
}

void FavoriteQueriesDialog::beginEditFavorite() {
    const QuerySnippet *fav = findFavorite(selectedId_);
    if (!fav || fav->archived)
        return;
    creatingNew_ = false;
    editingId_ = fav->id;
    formTitle_->setText(quesail::trText(QStringLiteral("编辑收藏查询")));
    // Persisted snippet names/scopes stay immutable to preserve {{snippet:...}} references.
    formNameInput_->setText(fav->name);
    formNameInput_->setEnabled(context_.storePath.trimmed().isEmpty());
    formDescInput_->setText(fav->description);
    formSqlInput_->setPlainText(fav->sql);
    formHintLabel_->setText(
        context_.storePath.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("内存模式下可直接修改名称、描述与 SQL"))
            : quesail::trText(QStringLiteral("为保护已有引用，持久化模式下仅可修改描述与 SQL")));
    detailStack_->setCurrentIndex(1);
    insertBtn_->setEnabled(false);
    runBtn_->setEnabled(false);
    formSqlInput_->setFocus();
}

void FavoriteQueriesDialog::cancelEditorForm() {
    detailStack_->setCurrentIndex(0);
    refreshDetailPane();
}

void FavoriteQueriesDialog::saveEditorForm() {
    const QString name = formNameInput_->text().trimmed();
    const QString desc = formDescInput_->text().trimmed();
    const QString sql = formSqlInput_->toPlainText();

    if (name.isEmpty()) {
        updateStatus(quesail::trText(QStringLiteral("收藏名称不能为空")), QStringLiteral("warning"));
        return;
    }
    if (sql.trimmed().isEmpty()) {
        updateStatus(quesail::trText(QStringLiteral("SQL 模板不能为空")), QStringLiteral("warning"));
        return;
    }

    QuerySnippet snippet;
    if (creatingNew_) {
        snippet.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        snippet.profileId = effectiveProfileId();
        snippet.database = effectiveDatabase();
        snippet.name = name;
        snippet.description = desc;
        snippet.sql = sql;
        snippet.archived = false;
    } else {
        const QuerySnippet *existing = findFavorite(editingId_);
        if (!existing) {
            cancelEditorForm();
            return;
        }
        snippet = *existing;
        if (context_.storePath.trimmed().isEmpty())
            snippet.name = name;
        snippet.description = desc;
        snippet.sql = sql;
    }

    if (!context_.storePath.trimmed().isEmpty()) {
        try {
            updateQuerySnippets(context_.storePath, [&snippet](QuerySnippetLibrary &lib) {
                upsertQuerySnippetInPlace(lib, snippet);
            });
            library_ = loadQuerySnippets(context_.storePath);
        } catch (const std::exception &e) {
            updateStatus(quesail::trText(QStringLiteral("保存失败：%1"))
                             .arg(QString::fromUtf8(e.what())),
                         QStringLiteral("error"));
            return;
        }
    } else {
        upsertQuerySnippetInPlace(library_, snippet);
    }

    selectedId_ = snippet.id;
    detailStack_->setCurrentIndex(0);
    refreshList();
    selectFavoriteById(snippet.id);
    emit libraryChanged();
    updateStatus(quesail::trText(QStringLiteral("已保存收藏查询：%1")).arg(snippet.name),
                 QStringLiteral("success"));
}

void FavoriteQueriesDialog::archiveSelectedFavorite() {
    const QuerySnippet *fav = findFavorite(selectedId_);
    if (!fav || fav->archived)
        return;
    const QString targetId = fav->id;
    const QString targetName = fav->name;

    if (!context_.storePath.trimmed().isEmpty()) {
        try {
            updateQuerySnippets(context_.storePath, [&targetId](QuerySnippetLibrary &lib) {
                for (int i = 0; i < int(lib.snippets.size()); ++i) {
                    if (lib.snippets.at(i).id == targetId) {
                        lib.snippets[i].archived = true;
                        break;
                    }
                }
            });
            library_ = loadQuerySnippets(context_.storePath);
        } catch (const std::exception &e) {
            updateStatus(quesail::trText(QStringLiteral("归档失败：%1"))
                             .arg(QString::fromUtf8(e.what())),
                         QStringLiteral("error"));
            return;
        }
    } else {
        for (int i = 0; i < int(library_.snippets.size()); ++i) {
            if (library_.snippets.at(i).id == targetId) {
                library_.snippets[i].archived = true;
                break;
            }
        }
    }

    paramValuesById_.remove(targetId);
    selectedId_.clear();
    refreshList();
    emit libraryChanged();
    updateStatus(quesail::trText(QStringLiteral("已移除收藏查询：%1")).arg(targetName));
}

void FavoriteQueriesDialog::emitInsertSql() {
    const QString sql = resolvedPreviewSql();
    if (sql.trimmed().isEmpty())
        return;
    emit insertSqlRequested(sql);
    updateStatus(quesail::trText(QStringLiteral("已发送 SQL 到编辑器")), QStringLiteral("success"));
}

void FavoriteQueriesDialog::emitRunSql() {
    const QString sql = resolvedPreviewSql();
    if (sql.trimmed().isEmpty())
        return;
    emit runSqlRequested(sql);
    updateStatus(quesail::trText(QStringLiteral("已触发立即运行")), QStringLiteral("success"));
}

} // namespace quesail::ui
