#pragma once

#include <QListView>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QTableView>
#include <QTimer>
#include <QTreeWidget>
#include <functional>
#include <utility>

namespace quesail::ui {

class ObjectTree : public QTreeWidget {
public:
    using QTreeWidget::indexFromItem;
    using QTreeWidget::itemFromIndex;
    using QTreeWidget::QTreeWidget;
    void afterDoubleClick(QTreeWidgetItem *item, std::function<void(QTreeWidgetItem *)> action);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    bool viewportEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
    void showKeyboardMenu();
};

template <typename View> class DeferredItemView : public View {
public:
    using View::View;

    void afterDoubleClick(const QModelIndex &item, std::function<void(const QModelIndex &)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (this->isVisible() && index.isValid())
                action(index);
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        View::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        View::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        View::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
};

using ObjectList = DeferredItemView<QListView>;

class ObjectGrid : public DeferredItemView<QTableView> {
public:
    explicit ObjectGrid(QWidget *parent = nullptr);
    bool isEditingCell() const;

protected:
    void mouseReleaseEvent(QMouseEvent *event) override;
    bool viewportEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void showKeyboardMenu();
};

} // namespace quesail::ui
