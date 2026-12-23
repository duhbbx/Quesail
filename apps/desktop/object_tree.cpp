#include "object_tree.hpp"
#include "search_highlights.hpp"

#include <QAbstractItemModel>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QVector>
#include <algorithm>

namespace quesail::ui {

ObjectTree::ObjectTree(QWidget *parent) : QTreeWidget(parent) {
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
}

void ObjectTree::afterDoubleClick(QTreeWidgetItem *item, std::function<void(QTreeWidgetItem *)> action) {
    if (!handlingDoubleClick_) {
        action(item);
        return;
    }
    const QPersistentModelIndex index = indexFromItem(item);
    afterRelease_ = [this, index, action = std::move(action)] {
        if (index.isValid())
            action(itemFromIndex(index));
    };
}

QModelIndex ObjectTree::expandedBranchHaloIndexAt(const QPoint &pos) const {
    if (!itemsExpandable() || indentation() <= 0 || !viewport())
        return {};
    const QModelIndex idx = indexAt(pos);
    if (!idx.isValid() || idx.column() != 0)
        return {};
    if (!rootIsDecorated() && !idx.parent().isValid())
        return {};
    auto *item = itemFromIndex(idx);
    if (!item)
        return {};
    const auto policy = item->childIndicatorPolicy();
    const bool hasIndicator =
        policy == QTreeWidgetItem::ShowIndicator ||
        (policy != QTreeWidgetItem::DontShowIndicator &&
         (item->childCount() > 0 || (model() && model()->hasChildren(idx))));
    if (!hasIndicator)
        return {};
    const QRect itemRect = visualRect(idx);
    if (itemRect.isEmpty() || pos.y() < itemRect.top() || pos.y() > itemRect.bottom())
        return {};
    const bool checkable =
        (item->flags() & Qt::ItemIsUserCheckable) && !item->data(0, Qt::CheckStateRole).isNull();
    constexpr int kOuterSlack = 6;
    const int innerSlack = checkable ? 0 : 5;
    const int indent = indentation();
    if (layoutDirection() == Qt::RightToLeft) {
        const int nativeLeft = itemRect.right() + 1;
        const int nativeRight = nativeLeft + indent - 1;
        if (pos.x() >= nativeLeft && pos.x() <= nativeRight)
            return {};
        const int hitLeft = nativeLeft - innerSlack;
        const int hitRight = qMin(viewport()->width() - 1, nativeRight + kOuterSlack);
        return (pos.x() >= hitLeft && pos.x() <= hitRight) ? idx : QModelIndex{};
    }
    const int nativeLeft = itemRect.left() - indent;
    const int nativeRight = itemRect.left() - 1;
    if (pos.x() >= nativeLeft && pos.x() <= nativeRight)
        return {};
    const int hitLeft = qMax(0, nativeLeft - kOuterSlack);
    const int hitRight = nativeRight + innerSlack;
    return (pos.x() >= hitLeft && pos.x() <= hitRight) ? idx : QModelIndex{};
}

void ObjectTree::mousePressEvent(QMouseEvent *event) {
    afterRelease_ = {};
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier) {
        if (const QModelIndex branchIdx = expandedBranchHaloIndexAt(event->pos()); branchIdx.isValid()) {
            setExpanded(branchIdx, !isExpanded(branchIdx));
            event->accept();
            return;
        }
    }
    QTreeWidget::mousePressEvent(event);
}

void ObjectTree::mouseDoubleClickEvent(QMouseEvent *event) {
    afterRelease_ = {};
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier) {
        if (const QModelIndex branchIdx = expandedBranchHaloIndexAt(event->pos()); branchIdx.isValid()) {
            setExpanded(branchIdx, !isExpanded(branchIdx));
            event->accept();
            return;
        }
    }
    handlingDoubleClick_ = event->button() == Qt::LeftButton;
    QTreeWidget::mouseDoubleClickEvent(event);
    handlingDoubleClick_ = false;
}

void ObjectTree::mouseReleaseEvent(QMouseEvent *event) {
    const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                         || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
        ;
    QTreeWidget::mouseReleaseEvent(event);
    // Tab changes and credential dialogs can move focus. Run them after
    // the double-click gesture has delivered its final release.
    if (event->button() == Qt::LeftButton && afterRelease_) {
        QTimer::singleShot(0, this, std::move(afterRelease_));
        afterRelease_ = {};
    }
    // Some native/assisted input paths deliver a secondary mouse click
    // without a QContextMenuEvent. Use the same viewport coordinates on
    // every platform; consume the later native event to avoid two menus.
    if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
        event->accept();
        const auto point = event->pos();
        QTimer::singleShot(0, this, [this, point] {
            if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                emit customContextMenuRequested(point);
        });
    }
}

bool ObjectTree::viewportEvent(QEvent *event) {
    if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
        // QAbstractScrollArea can emit the custom menu signal directly for
        // a viewport event. Mouse releases already queue that signal.
        contextMenuEvent(static_cast<QContextMenuEvent *>(event));
        return true;
    }
    return QTreeWidget::viewportEvent(event);
}

void ObjectTree::contextMenuEvent(QContextMenuEvent *event) {
    if (contextMenuPolicy() != Qt::CustomContextMenu) {
        QTreeWidget::contextMenuEvent(event);
        return;
    }
    if (event->reason() == QContextMenuEvent::Keyboard)
        showKeyboardMenu();
    event->accept();
}

void ObjectTree::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Menu ||
        (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
        showKeyboardMenu();
        event->accept();
        return;
    }
    QTreeWidget::keyPressEvent(event);
}

void ObjectTree::showKeyboardMenu() {
    emit customContextMenuRequested(currentItem() ? visualItemRect(currentItem()).center() : QPoint(8, 8));
}

ObjectGrid::ObjectGrid(QWidget *parent) : DeferredItemView<QTableView>(parent) {
    setItemDelegate(new SearchHighlightDelegate(this));
    if (auto *header = horizontalHeader())
        header->setHighlightSections(false);
}

bool ObjectGrid::isEditingCell() const {
    return state() == QAbstractItemView::EditingState;
}

void ObjectGrid::mouseReleaseEvent(QMouseEvent *event) {
    const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                         || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
        ;
    DeferredItemView<QTableView>::mouseReleaseEvent(event);
    if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
        event->accept();
        const auto point = event->pos();
        QTimer::singleShot(0, this, [this, point] {
            if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                emit customContextMenuRequested(point);
        });
    }
}

bool ObjectGrid::viewportEvent(QEvent *event) {
    if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
        contextMenuEvent(static_cast<QContextMenuEvent *>(event));
        return true;
    }
    return QTableView::viewportEvent(event);
}

void ObjectGrid::contextMenuEvent(QContextMenuEvent *event) {
    if (contextMenuPolicy() != Qt::CustomContextMenu) {
        QTableView::contextMenuEvent(event);
        return;
    }
    if (event->reason() == QContextMenuEvent::Keyboard)
        showKeyboardMenu();
    event->accept();
}

void ObjectGrid::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Menu ||
        (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
        showKeyboardMenu();
        event->accept();
        return;
    }
    QTableView::keyPressEvent(event);
}

void ObjectGrid::showKeyboardMenu() {
    emit customContextMenuRequested(currentIndex().isValid() ? visualRect(currentIndex()).center() : QPoint(8, 8));
}

std::pair<int, int> visibleRowBounds(const QTableView *view) {
    if (!view || !view->model() || !view->viewport())
        return {-1, -1};
    const int total = view->model()->rowCount();
    if (total <= 0)
        return {-1, -1};
    int top = view->rowAt(0);
    if (top < 0)
        top = 0;
    int bottom = view->rowAt(std::max(0, view->viewport()->height() - 1));
    if (bottom < 0)
        bottom = total - 1;
    if (bottom < top)
        bottom = top;
    return {std::max(0, top - 1), std::min(total - 1, bottom + 1)};
}

namespace {
class SampledTreeColumnWidthFilter final : public QObject {
public:
    SampledTreeColumnWidthFilter(QTreeWidget *tree, int column)
        : QObject(tree), tree_(tree), column_(column) {
        timer_.setSingleShot(true);
        timer_.setInterval(80);
        connect(&timer_, &QTimer::timeout, this, [this] { recompute(); });
        if (auto *model = tree->model()) {
            connect(model, &QAbstractItemModel::rowsInserted, this, [this] { schedule(); });
            connect(model, &QAbstractItemModel::rowsRemoved, this, [this] { schedule(); });
            connect(model, &QAbstractItemModel::modelReset, this, [this] { schedule(); });
            connect(model, &QAbstractItemModel::layoutChanged, this, [this] { schedule(); });
        }
        connect(tree, &QTreeWidget::itemExpanded, this, [this] { schedule(); });
        connect(tree, &QTreeWidget::itemCollapsed, this, [this] { schedule(); });
        viewport_ = tree->viewport();
        if (viewport_)
            viewport_->installEventFilter(this);
        schedule();
    }

    void schedule() {
        if (!timer_.isActive())
            timer_.start();
    }

    void recompute() {
        if (tree_.isNull() || !tree_->header() || !tree_->viewport())
            return;
        if (!tree_->updatesEnabled()) {
            schedule();
            return;
        }
        auto *header = tree_->header();
        const int viewportWidth = std::max(0, tree_->viewport()->width());
        const int indent = std::max(0, tree_->indentation());
        const QFontMetrics fm = tree_->fontMetrics();
        int maxWidth = viewportWidth;

        struct Entry {
            QTreeWidgetItem *item;
            int depth;
        };
        QVector<Entry> stack;
        const int topCount = tree_->topLevelItemCount();
        stack.reserve(std::min(topCount, 256));
        for (int i = 0; i < topCount && stack.size() < 256; ++i) {
            if (auto *top = tree_->topLevelItem(i); top && !top->isHidden())
                stack.push_back({top, 0});
        }
        std::reverse(stack.begin(), stack.end());
        constexpr int kMaxSampled = 256;
        int sampled = 0;
        while (!stack.isEmpty() && sampled < kMaxSampled) {
            const Entry cur = stack.back();
            stack.pop_back();
            if (!cur.item || cur.item->isHidden())
                continue;
            ++sampled;
            const int textWidth = fm.horizontalAdvance(cur.item->text(column_));
            const int candidate = indent * cur.depth + 48 + textWidth;
            if (candidate > maxWidth)
                maxWidth = candidate;
            if (cur.item->isExpanded() && sampled < kMaxSampled) {
                const int childCount = cur.item->childCount();
                const int pushLimit = std::min(childCount, kMaxSampled - sampled);
                for (int i = pushLimit - 1; i >= 0; --i) {
                    if (auto *child = cur.item->child(i); child && !child->isHidden())
                        stack.push_back({child, cur.depth + 1});
                }
            }
        }
        const int currentWidth = header->sectionSize(column_);
        if (currentWidth < viewportWidth || std::abs(maxWidth - currentWidth) > 4)
            header->resizeSection(column_, maxWidth);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (!event || event->type() != QEvent::Resize)
            return false;
        if (watched == viewport_ && !tree_.isNull())
            schedule();
        return false;
    }

private:
    QPointer<QTreeWidget> tree_;
    QPointer<QWidget> viewport_;
    int column_ = 0;
    QTimer timer_;
};
} // namespace

void installSampledTreeColumnWidth(QTreeWidget *tree, int column) {
    if (!tree || !tree->header() || column < 0)
        return;
    tree->header()->setSectionResizeMode(column, QHeaderView::Interactive);
    const QString name = QStringLiteral("_quesailSampledTreeWidth_%1").arg(column);
    if (tree->findChild<QObject *>(name, Qt::FindDirectChildrenOnly))
        return;
    auto *filter = new SampledTreeColumnWidthFilter(tree, column);
    filter->setObjectName(name);
}

} // namespace quesail::ui
