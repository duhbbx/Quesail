// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_list_filter.hpp"

#include "chrome_buttons.hpp"
#include "navigation_pane.hpp"
#include "search_highlights.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QEvent>
#include <QHBoxLayout>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QStyle>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kOrigOrderRole = Qt::UserRole + 295;

void repolish(QWidget *w) {
    if (!w || !w->style())
        return;
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

void splitPatternExpression(const QString &expression,
                            QStringList &includes,
                            QStringList &excludes) {
    static const QRegularExpression kSep(QStringLiteral("[,;]"));
    const QStringList tokens = expression.split(kSep, Qt::SkipEmptyParts);
    for (const QString &rawTok : tokens) {
        const QString tok = rawTok.trimmed();
        if (tok.isEmpty())
            continue;
        if (tok.startsWith(QLatin1Char('!'))) {
            const QString ex = tok.mid(1).trimmed();
            if (!ex.isEmpty())
                excludes.append(ex);
        } else {
            includes.append(tok);
        }
    }
}

void recordOriginalOrderIfMissing(QTreeWidgetItem *parent) {
    if (!parent)
        return;
    for (int i = 0; i < parent->childCount(); ++i) {
        QTreeWidgetItem *child = parent->child(i);
        if (!child->data(0, kOrigOrderRole).isValid())
            child->setData(0, kOrigOrderRole, i);
        recordOriginalOrderIfMissing(child);
    }
}

int originalOrderOf(QTreeWidgetItem *item, int fallback) {
    const QVariant v = item->data(0, kOrigOrderRole);
    return v.isValid() ? v.toInt() : fallback;
}

void setItemMuted(QTreeWidgetItem *item, bool muted) {
    const int cols = qMax(1, item->columnCount());
    const QVariant target = muted ? QVariant(true) : QVariant();
    for (int col = 0; col < cols; ++col) {
        if (item->data(col, searchMatchMutedRole) != target)
            item->setData(col, searchMatchMutedRole, target);
    }
}

void reorderChildren(QTreeWidgetItem *parent,
                     const QVector<QTreeWidgetItem *> &desired) {
    const int count = int(desired.size());
    if (count <= 1 || parent->childCount() != count)
        return;
    bool alreadyOrdered = true;
    for (int i = 0; i < count; ++i) {
        if (parent->child(i) != desired.at(i)) {
            alreadyOrdered = false;
            break;
        }
    }
    if (alreadyOrdered)
        return;
    QVector<QTreeWidgetItem *> taken;
    taken.reserve(count);
    while (parent->childCount() > 0)
        taken.append(parent->takeChild(0));
    for (int i = 0; i < count; ++i)
        parent->insertChild(i, desired.at(i));
}

} // namespace

ObjectFilterBox::ObjectFilterBox(QWidget *parent, const QString &inputObjectName)
    : QFrame(parent) {
    setProperty("unifiedSearchBox", true);
    setAttribute(Qt::WA_StyledBackground, true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    if (!inputObjectName.isEmpty())
        setObjectName(inputObjectName + QStringLiteral("Box"));

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(4, 1, 3, 1);
    row->setSpacing(2);

    input_ = new TextInput(this);
    if (!inputObjectName.isEmpty())
        input_->setObjectName(inputObjectName);
    input_->setClearButtonEnabled(true);
    input_->setProperty(kOnlyShowMatchesProperty, onlyShowMatches_);
    input_->addAction(quickActionIcon(QuickActionIcon::Search, false),
                      QLineEdit::LeadingPosition);
    input_->installEventFilter(this);
    row->addWidget(input_, 1);

    onlyMatchesButton_ = new Button(QString{},
                                    inputObjectName.isEmpty()
                                        ? QStringLiteral("objectFilterOnlyMatches")
                                        : inputObjectName + QStringLiteral("OnlyMatches"),
                                    this);
    onlyMatchesButton_->setProperty("i18nSkip", true);
    onlyMatchesButton_->setProperty("searchOptionToggle", true);
    onlyMatchesButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    onlyMatchesButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    onlyMatchesButton_->setIconSize(QSize(13, 13));
    onlyMatchesButton_->setCheckable(true);
    onlyMatchesButton_->setChecked(onlyShowMatches_);
    onlyMatchesButton_->setCursor(Qt::PointingHandCursor);
    row->addWidget(onlyMatchesButton_);

    connect(input_, &QLineEdit::textChanged, this, [this](const QString &t) {
        syncFrameState(input_->hasFocus());
        emit textChanged(t);
        emit filterChanged();
    });
    connect(onlyMatchesButton_, &QToolButton::toggled, this, [this](bool checked) {
        if (onlyShowMatches_ == checked)
            return;
        onlyShowMatches_ = checked;
        input_->setProperty(kOnlyShowMatchesProperty, onlyShowMatches_);
        syncToggleVisuals();
        emit onlyShowMatchesChanged(checked);
        emit filterChanged();
    });

    bindThemeRefresh(this, [this] { syncToggleVisuals(); });
    syncToggleVisuals();
    syncFrameState(false);
}

QToolButton *ObjectFilterBox::toggleButton() const {
    return onlyMatchesButton_;
}

QString ObjectFilterBox::text() const {
    return input_ ? input_->text() : QString{};
}

void ObjectFilterBox::setText(const QString &text) {
    if (input_)
        input_->setText(text);
}

void ObjectFilterBox::clear() {
    if (input_)
        input_->clear();
}

void ObjectFilterBox::setPlaceholderText(const QString &text) {
    if (input_)
        input_->setPlaceholderText(text);
}

void ObjectFilterBox::setFilterToolTip(const QString &text) {
    if (input_)
        input_->setToolTip(text);
}

void ObjectFilterBox::setOnlyShowMatches(bool only) {
    if (onlyShowMatches_ == only && input_->property(kOnlyShowMatchesProperty).toBool() == only)
        return;
    onlyShowMatches_ = only;
    if (input_)
        input_->setProperty(kOnlyShowMatchesProperty, onlyShowMatches_);
    if (onlyMatchesButton_) {
        const QSignalBlocker blocker(onlyMatchesButton_);
        onlyMatchesButton_->setChecked(onlyShowMatches_);
    }
    syncToggleVisuals();
    emit onlyShowMatchesChanged(onlyShowMatches_);
    emit filterChanged();
}

bool ObjectFilterBox::eventFilter(QObject *watched, QEvent *event) {
    if (watched == input_ && event) {
        if (event->type() == QEvent::FocusIn)
            syncFrameState(true);
        else if (event->type() == QEvent::FocusOut)
            syncFrameState(false);
    }
    return QFrame::eventFilter(watched, event);
}

void ObjectFilterBox::changeEvent(QEvent *event) {
    QFrame::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange)
        syncToggleVisuals();
}

void ObjectFilterBox::syncToggleVisuals() {
    if (!onlyMatchesButton_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    onlyMatchesButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    onlyMatchesButton_->setText(onlyShowMatches_
                                    ? quesail::trText(QStringLiteral("仅匹配"))
                                    : quesail::trText(QStringLiteral("置顶")));
    const auto iconKind = onlyShowMatches_ ? QuickActionIcon::Filter : QuickActionIcon::Up;
    const QColor iconColor(onlyShowMatches_ ? c.accentText : c.textSecondary);
    onlyMatchesButton_->setIcon(quickActionIcon(iconKind, false, iconColor));
    onlyMatchesButton_->setProperty("optionsActive", onlyShowMatches_);
    const QString tip = onlyShowMatches_
        ? quesail::trText(QStringLiteral("当前：仅显示匹配项（点击切换为「全量置顶」）"))
        : quesail::trText(QStringLiteral("当前：显示全部对象且匹配项置顶（点击切换为「仅匹配」）"));
    onlyMatchesButton_->setToolTip(tip);
    onlyMatchesButton_->setAccessibleName(tip);
    repolish(onlyMatchesButton_);
}

void ObjectFilterBox::syncFrameState(bool focused) {
    const bool active = input_ && !input_->text().trimmed().isEmpty();
    const bool changed = property("searchFocused").toBool() != focused ||
                         property("filterActive").toBool() != active;
    setProperty("searchFocused", focused);
    setProperty("filterActive", active);
    if (changed)
        repolish(this);
}

bool onlyShowMatchesFor(const QLineEdit *input) {
    if (!input)
        return true;
    const QVariant val = input->property(kOnlyShowMatchesProperty);
    return val.isValid() ? val.toBool() : true;
}

bool matchesObjectFilterExpression(const QString &candidate,
                                   const QString &expression) {
    if (expression.trimmed().isEmpty())
        return true;
    QStringList includes;
    QStringList excludes;
    splitPatternExpression(expression, includes, excludes);
    for (const QString &ex : excludes) {
        if (NavigationPane::matchesObjectFilterPattern(candidate, ex, false))
            return false;
    }
    if (includes.isEmpty())
        return true;
    for (const QString &inc : includes) {
        if (NavigationPane::matchesObjectFilterPattern(candidate, inc, false))
            return true;
    }
    return false;
}

bool ObjectFilterProxyModel::hasActiveExpression() const {
    return !expression_.trimmed().isEmpty();
}

void ObjectFilterProxyModel::setPatternExpression(const QString &expression) {
    if (expression_ == expression)
        return;
    expression_ = expression;
    invalidate();
}

void ObjectFilterProxyModel::setOnlyShowMatches(bool only) {
    if (onlyShowMatches_ == only)
        return;
    onlyShowMatches_ = only;
    invalidate();
}

bool ObjectFilterProxyModel::rowMatches(int sourceRow,
                                        const QModelIndex &sourceParent) const {
    if (!hasActiveExpression() || !sourceModel())
        return true;
    const int totalCols = sourceModel()->columnCount(sourceParent);
    if (totalCols <= 0)
        return true;
    const int keyCol = filterKeyColumn();
    const int firstCol = (keyCol >= 0 && keyCol < totalCols) ? keyCol : 0;
    const int lastCol = (keyCol >= 0 && keyCol < totalCols) ? keyCol : (totalCols - 1);

    QStringList includes;
    QStringList excludes;
    splitPatternExpression(expression_, includes, excludes);

    auto columnMatches = [&](int col, const QString &expr) {
        const QModelIndex idx = sourceModel()->index(sourceRow, col, sourceParent);
        return NavigationPane::matchesObjectFilterPattern(
            idx.data(Qt::DisplayRole).toString(), expr, false);
    };

    for (const QString &ex : excludes) {
        for (int col = firstCol; col <= lastCol; ++col) {
            if (columnMatches(col, ex))
                return false;
        }
    }
    if (includes.isEmpty())
        return true;
    for (const QString &inc : includes) {
        for (int col = firstCol; col <= lastCol; ++col) {
            if (columnMatches(col, inc))
                return true;
        }
    }
    return false;
}

int ObjectFilterProxyModel::matchedRowCount() const {
    if (!sourceModel())
        return 0;
    const int total = sourceModel()->rowCount();
    if (!hasActiveExpression())
        return total;
    int matched = 0;
    for (int r = 0; r < total; ++r) {
        if (rowMatches(r))
            ++matched;
    }
    return matched;
}

QVariant ObjectFilterProxyModel::data(const QModelIndex &index, int role) const {
    if (role == searchMatchMutedRole) {
        if (!index.isValid() || onlyShowMatches_ || !hasActiveExpression())
            return false;
        const QModelIndex src = mapToSource(index);
        return src.isValid() && !rowMatches(src.row(), src.parent());
    }
    return QSortFilterProxyModel::data(index, role);
}

bool ObjectFilterProxyModel::filterAcceptsRow(int sourceRow,
                                              const QModelIndex &sourceParent) const {
    if (!hasActiveExpression() || !onlyShowMatches_)
        return true;
    return rowMatches(sourceRow, sourceParent);
}

bool ObjectFilterProxyModel::lessThan(const QModelIndex &sourceLeft,
                                      const QModelIndex &sourceRight) const {
    if (!onlyShowMatches_ && hasActiveExpression()) {
        const bool lm = rowMatches(sourceLeft.row(), sourceLeft.parent());
        const bool rm = rowMatches(sourceRight.row(), sourceRight.parent());
        if (lm != rm)
            return sortOrder() == Qt::AscendingOrder ? lm : rm;
    }
    return QSortFilterProxyModel::lessThan(sourceLeft, sourceRight);
}

MatchPartitionResult partitionMatchedIndices(
    int count,
    bool filterActive,
    bool onlyShowMatches,
    const std::function<bool(int)> &isAllowed,
    const std::function<bool(int)> &isMatch) {
    MatchPartitionResult result;
    result.ordered.reserve(count);
    QVector<int> unmatched;
    if (filterActive && !onlyShowMatches)
        unmatched.reserve(count);
    for (int i = 0; i < count; ++i) {
        if (isAllowed && !isAllowed(i))
            continue;
        if (!filterActive) {
            result.ordered.append(i);
            ++result.matchedCount;
            continue;
        }
        const bool matched = isMatch ? isMatch(i) : true;
        if (matched) {
            result.ordered.append(i);
            ++result.matchedCount;
        } else if (!onlyShowMatches) {
            unmatched.append(i);
        }
    }
    for (int idx : unmatched)
        result.ordered.append(idx);
    return result;
}

void applyTreeWidgetObjectFilter(
    QTreeWidget *tree,
    const QString &term,
    bool onlyShowMatches,
    const std::function<bool(QTreeWidgetItem *)> &matcher,
    bool ancestorMatchShowsChildren) {
    if (!tree)
        return;
    const QString trimmed = term.trimmed();
    const bool active = !trimmed.isEmpty();

    setViewSearchHighlight(tree, trimmed, Qt::CaseInsensitive, false);

    QTreeWidgetItem *root = tree->invisibleRootItem();
    if (!root)
        return;

    const bool wasUpdatesEnabled = tree->updatesEnabled();
    tree->setUpdatesEnabled(false);
    const QSignalBlocker blocker(tree);
    const auto restore = qScopeGuard([tree, wasUpdatesEnabled] {
        if (tree) {
            tree->setUpdatesEnabled(wasUpdatesEnabled);
            if (tree->viewport())
                tree->viewport()->update();
        }
    });

    recordOriginalOrderIfMissing(root);

    std::function<bool(QTreeWidgetItem *, bool)> visit =
        [&](QTreeWidgetItem *parent, bool ancestorMatched) -> bool {
        const int childCount = parent->childCount();
        QVector<QTreeWidgetItem *> matchedItems;
        QVector<QTreeWidgetItem *> unmatchedItems;
        matchedItems.reserve(childCount);
        unmatchedItems.reserve(childCount);
        bool anyBranchMatched = false;

        for (int i = 0; i < childCount; ++i) {
            QTreeWidgetItem *item = parent->child(i);
            const bool selfMatches = !active || (ancestorMatchShowsChildren && ancestorMatched) ||
                                     (matcher ? matcher(item) : true);
            const bool childMatches = visit(item, selfMatches);
            const bool branchMatches = selfMatches || childMatches;
            if (branchMatches)
                anyBranchMatched = true;

            const bool shouldHide = active && onlyShowMatches && !branchMatches;
            if (item->isHidden() != shouldHide)
                item->setHidden(shouldHide);
            setItemMuted(item, active && !onlyShowMatches && !selfMatches && !childMatches);

            if (active && childMatches && (!selfMatches || !ancestorMatchShowsChildren)) {
                if (!item->isExpanded())
                    item->setExpanded(true);
            }

            if (active && !onlyShowMatches && !branchMatches)
                unmatchedItems.append(item);
            else
                matchedItems.append(item);
        }

        if (childCount > 1) {
            auto byOrigOrder = [](QTreeWidgetItem *a, QTreeWidgetItem *b) {
                return originalOrderOf(a, 0) < originalOrderOf(b, 0);
            };
            std::sort(matchedItems.begin(), matchedItems.end(), byOrigOrder);
            std::sort(unmatchedItems.begin(), unmatchedItems.end(), byOrigOrder);
            if (!unmatchedItems.isEmpty()) {
                for (QTreeWidgetItem *it : unmatchedItems)
                    matchedItems.append(it);
            }
            reorderChildren(parent, matchedItems);
        }
        return anyBranchMatched;
    };

    visit(root, false);
}

} // namespace quesail::ui
