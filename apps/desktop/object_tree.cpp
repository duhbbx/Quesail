#include "object_tree.hpp"

#include <QContextMenuEvent>
#include <QEvent>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMouseEvent>

namespace quesail::ui {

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

void ObjectTree::mousePressEvent(QMouseEvent *event) {
    afterRelease_ = {};
    QTreeWidget::mousePressEvent(event);
}

void ObjectTree::mouseDoubleClickEvent(QMouseEvent *event) {
    afterRelease_ = {};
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

} // namespace quesail::ui
