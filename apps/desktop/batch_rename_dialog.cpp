#include "batch_rename_dialog.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QString statusLabel(BatchRenameRowStatus status) {
    switch (status) {
    case BatchRenameRowStatus::Unchanged:
        return quesail::trText(QStringLiteral("未修改"));
    case BatchRenameRowStatus::Ready:
        return quesail::trText(QStringLiteral("就绪"));
    case BatchRenameRowStatus::Reordered:
        return quesail::trText(QStringLiteral("自动排序"));
    case BatchRenameRowStatus::CycleTempHop:
        return quesail::trText(QStringLiteral("临时名中转"));
    case BatchRenameRowStatus::AtomicSwap:
        return quesail::trText(QStringLiteral("原子互换"));
    case BatchRenameRowStatus::Conflict:
        return quesail::trText(QStringLiteral("名称冲突"));
    case BatchRenameRowStatus::Invalid:
        return quesail::trText(QStringLiteral("名称无效"));
    }
    return {};
}

QColor statusForeground(BatchRenameRowStatus status, const ThemeColorTokens &c) {
    switch (status) {
    case BatchRenameRowStatus::Conflict:
    case BatchRenameRowStatus::Invalid:
        return QColor(c.danger);
    case BatchRenameRowStatus::CycleTempHop:
    case BatchRenameRowStatus::Reordered:
        return QColor(c.warning);
    case BatchRenameRowStatus::AtomicSwap:
    case BatchRenameRowStatus::Ready:
        return QColor(c.success);
    case BatchRenameRowStatus::Unchanged:
        return QColor(c.textMuted);
    }
    return QColor(c.textSecondary);
}

QString scopeLabel(const ConnectionProfile &profile, const QVector<CatalogNode> &nodes) {
    QStringList parts;
    if (!profile.name.isEmpty())
        parts << profile.name;
    if (!nodes.isEmpty()) {
        if (!nodes.front().database.isEmpty())
            parts << nodes.front().database;
        if (!nodes.front().schema.isEmpty() && nodes.front().schema != nodes.front().database)
            parts << nodes.front().schema;
    }
    return parts.join(QStringLiteral(" / "));
}

} // namespace

BatchRenameDialog::BatchRenameDialog(const ConnectionProfile &profile,
                                     const QVector<CatalogNode> &nodes,
                                     const QStringList &existingSiblingNames,
                                     QWidget *parent)
    : Dialog(parent), profile_(profile), nodes_(nodes), existingSiblingNames_(existingSiblingNames) {
    setObjectName(QStringLiteral("batchRenameDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("批量重命名对象")));
    setMinimumSize(720, 480);
    resize(840, 560);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // Header context summary
    const QString scope = scopeLabel(profile_, nodes_);
    const QString kindName = nodes_.isEmpty() ? QString{} : quesail::trText(quesail::catalogObjectTypeName(nodes_.front().kind));
    auto *header = new QLabel(
        scope.isEmpty()
            ? quesail::trText(QStringLiteral("已选择 %1 个%2，在右侧「新名称」列直接修改。"))
                  .arg(nodes_.size())
                  .arg(kindName)
            : quesail::trText(QStringLiteral("%1 · 已选择 %2 个%3，在右侧「新名称」列直接修改。"))
                  .arg(scope)
                  .arg(nodes_.size())
                  .arg(kindName),
        this);
    header->setObjectName(QStringLiteral("batchRenameHeader"));
    header->setWordWrap(true);
    header->setTextFormat(Qt::PlainText);
    root->addWidget(header);

    // Quick-fill toolbar (prefix / suffix / find-replace / reset)
    auto *quickBar = new QFrame(this);
    quickBar->setObjectName(QStringLiteral("batchRenameQuickBar"));
    auto *quickLayout = new QVBoxLayout(quickBar);
    quickLayout->setContentsMargins(10, 8, 10, 8);
    quickLayout->setSpacing(6);

    auto *row1 = new QHBoxLayout;
    row1->setSpacing(6);
    prefixInput_ = new TextInput(quickBar);
    prefixInput_->setObjectName(QStringLiteral("batchRenamePrefixInput"));
    prefixInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入前缀")));
    auto *prefixBtn = new Button(quesail::trText(QStringLiteral("加前缀")), QStringLiteral("batchRenameApplyPrefix"),
                                 QuickActionIcon::Add, quickBar);
    suffixInput_ = new TextInput(quickBar);
    suffixInput_->setObjectName(QStringLiteral("batchRenameSuffixInput"));
    suffixInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入后缀")));
    auto *suffixBtn = new Button(quesail::trText(QStringLiteral("加后缀")), QStringLiteral("batchRenameApplySuffix"),
                                 QuickActionIcon::Add, quickBar);
    auto *resetBtn = new Button(quesail::trText(QStringLiteral("重置")), QStringLiteral("batchRenameReset"),
                                QuickActionIcon::Refresh, quickBar);
    row1->addWidget(prefixInput_, 1);
    row1->addWidget(prefixBtn);
    row1->addSpacing(8);
    row1->addWidget(suffixInput_, 1);
    row1->addWidget(suffixBtn);
    row1->addSpacing(8);
    row1->addWidget(resetBtn);
    quickLayout->addLayout(row1);

    auto *row2 = new QHBoxLayout;
    row2->setSpacing(6);
    findInput_ = new TextInput(quickBar);
    findInput_->setObjectName(QStringLiteral("batchRenameFindInput"));
    findInput_->setPlaceholderText(quesail::trText(QStringLiteral("查找文本")));
    replaceInput_ = new TextInput(quickBar);
    replaceInput_->setObjectName(QStringLiteral("batchRenameReplaceInput"));
    replaceInput_->setPlaceholderText(quesail::trText(QStringLiteral("替换为")));
    auto *replaceBtn = new Button(quesail::trText(QStringLiteral("查找替换")), QStringLiteral("batchRenameApplyReplace"),
                                  QuickActionIcon::Edit, quickBar);
    row2->addWidget(findInput_, 1);
    row2->addWidget(replaceInput_, 1);
    row2->addWidget(replaceBtn);
    quickLayout->addLayout(row2);
    root->addWidget(quickBar);

    // 3-column mapping table: Old Name | New Name | Status
    table_ = new QTableWidget(nodes_.size(), 3, this);
    table_->setObjectName(QStringLiteral("batchRenameTable"));
    table_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("原名称")),
        quesail::trText(QStringLiteral("新名称")),
        quesail::trText(QStringLiteral("状态"))});
    table_->verticalHeader()->setVisible(false);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectItems);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked |
                            QAbstractItemView::EditKeyPressed |
                            QAbstractItemView::AnyKeyPressed |
                            QAbstractItemView::SelectedClicked);
    auto *hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setMinimumSectionSize(90);

    for (int i = 0; i < nodes_.size(); ++i) {
        const QString oldName = catalogNodeRenameDisplayName(nodes_[i]);
        auto *oldItem = new QTableWidgetItem(oldName);
        oldItem->setFlags(oldItem->flags() & ~Qt::ItemIsEditable);
        table_->setItem(i, 0, oldItem);

        auto *newItem = new QTableWidgetItem(oldName);
        table_->setItem(i, 1, newItem);

        auto *statusItem = new QTableWidgetItem;
        statusItem->setFlags(statusItem->flags() & ~Qt::ItemIsEditable);
        table_->setItem(i, 2, statusItem);
    }
    table_->resizeColumnToContents(0);
    if (table_->columnWidth(0) < 160)
        table_->setColumnWidth(0, 160);
    root->addWidget(table_, 1);

    // Live conflict / cycle / reorder notice banner
    banner_ = new QFrame(this);
    banner_->setObjectName(QStringLiteral("batchRenameBanner"));
    auto *bannerLayout = new QHBoxLayout(banner_);
    bannerLayout->setContentsMargins(10, 7, 10, 7);
    bannerText_ = new QLabel(banner_);
    bannerText_->setObjectName(QStringLiteral("batchRenameBannerText"));
    bannerText_->setWordWrap(true);
    bannerText_->setTextFormat(Qt::PlainText);
    bannerText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bannerLayout->addWidget(bannerText_, 1);
    root->addWidget(banner_);
    banner_->setVisible(false);

    // Collapsible SQL preview bar
    auto *previewHeader = new QHBoxLayout;
    previewToggle_ = new Button(quesail::trText(QStringLiteral("展开 SQL 预览")),
                                QStringLiteral("batchRenamePreviewToggle"),
                                QuickActionIcon::Query, this);
    previewToggle_->setCheckable(true);
    previewHeader->addWidget(previewToggle_);
    previewHeader->addStretch();
    root->addLayout(previewHeader);

    previewView_ = new SqlReadOnlyView(this);
    previewView_->setObjectName(QStringLiteral("batchRenameSqlPreview"));
    previewView_->setDatabaseKind(profile_.driver);
    previewView_->setFormattingEnabled(false);
    previewView_->setPlaceholderText(quesail::trText(QStringLiteral("修改任意对象名称后将在此预览执行 SQL。")));
    previewWrap_ = previewView_->withActions();
    previewWrap_->setMinimumHeight(140);
    previewWrap_->setMaximumHeight(220);
    root->addWidget(previewWrap_);
    previewWrap_->setVisible(false);

    // Footer buttons
    auto *buttons = new FormButtons(this);
    executeBtn_ = buttons->button(QDialogButtonBox::Save);
    executeBtn_->setObjectName(QStringLiteral("batchRenameExecuteButton"));
    executeBtn_->setText(quesail::trText(QStringLiteral("执行重命名")));
    executeBtn_->setAutoDefault(false);
    executeBtn_->setDefault(false);
    root->addWidget(buttons);

    connect(prefixBtn, &QToolButton::clicked, this, &BatchRenameDialog::applyPrefix);
    connect(suffixBtn, &QToolButton::clicked, this, &BatchRenameDialog::applySuffix);
    connect(replaceBtn, &QToolButton::clicked, this, &BatchRenameDialog::applyFindReplace);
    connect(resetBtn, &QToolButton::clicked, this, &BatchRenameDialog::resetNames);
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (!updatingTable_ && item && item->column() == 1)
            rebuildPlan();
    });
    connect(previewToggle_, &QToolButton::toggled, this, [this](bool expanded) {
        previewWrap_->setVisible(expanded);
        previewToggle_->setText(expanded ? quesail::trText(QStringLiteral("收起 SQL 预览"))
                                         : quesail::trText(QStringLiteral("展开 SQL 预览")));
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        rebuildPlan();
        if (plan_.hasChanges && !plan_.hasBlockingErrors)
            accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    bindThemeRefresh(this, [this] {
        const auto &c = quesail::activeThemeSpec().colors;
        setStyleSheet(
            QStringLiteral(R"(
                QFrame#batchRenameQuickBar { background:%1; border:1px solid %2; border-radius:7px; }
                QLabel#batchRenameHeader { color:%3; }
                QFrame#batchRenameBanner { background:%4; border:1px solid %5; border-radius:7px; }
                QLabel#batchRenameBannerText { color:%6; background:transparent; border:0; }
                QFrame#batchRenameBanner[level="warning"] { background:%7; border-color:%8; }
                QLabel#batchRenameBannerText[level="warning"] { color:%8; }
                QFrame#batchRenameBanner[level="error"] { background:%9; border-color:%10; }
                QLabel#batchRenameBannerText[level="error"] { color:%10; }
            )")
                .arg(c.bgSubtle, c.border, c.textSecondary, c.accentSoft, c.accentBorder,
                     c.accentText, c.badgeTestBg, c.badgeTestFg, c.badgeProdBg, c.badgeProdFg));
        rebuildPlan();
    });
    rebuildPlan();
}

QStringList BatchRenameDialog::currentTargetNames() const {
    QStringList names;
    names.reserve(table_->rowCount());
    for (int i = 0; i < table_->rowCount(); ++i) {
        auto *item = table_->item(i, 1);
        names.push_back(item ? item->text() : QString{});
    }
    return names;
}

void BatchRenameDialog::applyPrefix() {
    const QString prefix = prefixInput_->text();
    if (prefix.isEmpty())
        return;
    updatingTable_ = true;
    for (int i = 0; i < table_->rowCount(); ++i) {
        auto *item = table_->item(i, 1);
        if (!item)
            continue;
        if (!item->text().startsWith(prefix))
            item->setText(prefix + item->text());
    }
    updatingTable_ = false;
    rebuildPlan();
}

void BatchRenameDialog::applySuffix() {
    const QString suffix = suffixInput_->text();
    if (suffix.isEmpty())
        return;
    updatingTable_ = true;
    for (int i = 0; i < table_->rowCount(); ++i) {
        auto *item = table_->item(i, 1);
        if (!item)
            continue;
        if (!item->text().endsWith(suffix))
            item->setText(item->text() + suffix);
    }
    updatingTable_ = false;
    rebuildPlan();
}

void BatchRenameDialog::applyFindReplace() {
    const QString find = findInput_->text();
    if (find.isEmpty())
        return;
    const QString repl = replaceInput_->text();
    updatingTable_ = true;
    for (int i = 0; i < table_->rowCount(); ++i) {
        auto *item = table_->item(i, 1);
        if (!item)
            continue;
        QString next = item->text();
        next.replace(find, repl);
        item->setText(next);
    }
    updatingTable_ = false;
    rebuildPlan();
}

void BatchRenameDialog::resetNames() {
    updatingTable_ = true;
    for (int i = 0; i < table_->rowCount(); ++i) {
        auto *oldItem = table_->item(i, 0);
        auto *newItem = table_->item(i, 1);
        if (oldItem && newItem)
            newItem->setText(oldItem->text());
    }
    updatingTable_ = false;
    rebuildPlan();
}

void BatchRenameDialog::applyBannerTheme() {
    QString level = QStringLiteral("info");
    QString text;
    if (plan_.hasBlockingErrors) {
        level = QStringLiteral("error");
        text = plan_.errors.join(QLatin1Char('\n'));
    } else if (!plan_.warnings.isEmpty()) {
        level = (plan_.hasCycles || plan_.hasChainReordering || plan_.usesRebuildSimulation)
                    ? QStringLiteral("warning")
                    : QStringLiteral("info");
        text = plan_.warnings.join(QLatin1Char('\n'));
    }
    if (banner_->property("level").toString() != level) {
        banner_->setProperty("level", level);
        bannerText_->setProperty("level", level);
        banner_->style()->unpolish(banner_);
        banner_->style()->polish(banner_);
        bannerText_->style()->unpolish(bannerText_);
        bannerText_->style()->polish(bannerText_);
    }
    bannerText_->setText(text);
    banner_->setVisible(!text.isEmpty());
}

void BatchRenameDialog::rebuildPlan() {
    plan_ = planBatchObjectRename(profile_, nodes_, currentTargetNames(), existingSiblingNames_);
    const auto &c = quesail::activeThemeSpec().colors;

    updatingTable_ = true;
    for (int i = 0; i < plan_.rows.size() && i < table_->rowCount(); ++i) {
        const auto &row = plan_.rows[i];
        auto *statusItem = table_->item(i, 2);
        if (!statusItem)
            continue;
        statusItem->setText(statusLabel(row.status));
        statusItem->setToolTip(row.message);
        statusItem->setForeground(statusForeground(row.status, c));
        if (auto *newItem = table_->item(i, 1))
            newItem->setToolTip(row.message);
    }
    updatingTable_ = false;

    table_->resizeColumnToContents(2);
    applyBannerTheme();
    previewView_->setSourceSql(plan_.previewSql);
    executeBtn_->setEnabled(plan_.hasChanges && !plan_.hasBlockingErrors);
}

} // namespace quesail::ui
