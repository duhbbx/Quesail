#pragma once

#include <QStyledItemDelegate>
#include <QVector>
#include <functional>

namespace quesail::ui {

constexpr int kBadgeKindRole = Qt::UserRole + 50;

class BadgePillDelegate final : public QStyledItemDelegate {
public:
    explicit BadgePillDelegate(QObject *parent = nullptr);

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;
};

struct InlineRowAction {
    QString label;
    std::function<bool(int row)> isEnabled;
    std::function<void(int row)> onClick;
};

class InlineActionsDelegate final : public QStyledItemDelegate {
public:
    explicit InlineActionsDelegate(QVector<InlineRowAction> actions, QObject *parent = nullptr);

    void setActions(QVector<InlineRowAction> actions);
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;
    bool editorEvent(QEvent *event, QAbstractItemModel *model,
                     const QStyleOptionViewItem &option,
                     const QModelIndex &index) override;

private:
    QVector<QRect> buttonRects(const QStyleOptionViewItem &option, int row) const;

    QVector<InlineRowAction> actions_;
    mutable QPersistentModelIndex hoveredIndex_;
    mutable int hoveredAction_ = -1;
};

} // namespace quesail::ui
