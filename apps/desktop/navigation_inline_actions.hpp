// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>
#include <QPersistentModelIndex>
#include <QRect>
#include <QString>
#include <QStringList>
#include <functional>

class QAbstractItemView;
class QEvent;
class QModelIndex;
class QPainter;
class QStyle;
class QStyleOptionViewItem;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

struct GroupConnectionSummary {
    int openCount = 0;
    int totalCount = 0;
    QString countText;
    QString tooltip;
};

GroupConnectionSummary summarizeGroupConnections(
    const QTreeWidgetItem *groupItem,
    const std::function<bool(const QString &)> &isOpenFn);

int refreshAllGroupConnectionCounts(
    QTreeWidget *tree,
    const std::function<bool(const QString &)> &isOpenFn);

QStringList collectOpenConnectionIdsInGroup(
    QTreeWidget *tree,
    const QString &groupId,
    const std::function<bool(const QString &)> &isOpenFn);

QStringList collectAllOpenConnectionIds(
    QTreeWidget *tree,
    const std::function<bool(const QString &)> &isOpenFn);

bool itemSupportsInlineClose(const QModelIndex &index);

QRect inlineCloseButtonRect(const QAbstractItemView *view,
                            const QRect &rowRect,
                            Qt::LayoutDirection dir);

void paintInlineCloseButton(QPainter *painter,
                            const QStyleOptionViewItem &option,
                            const QModelIndex &index,
                            bool buttonHovered,
                            bool buttonPressed);

void paintNavigationItemAnnotations(QPainter *painter,
                                    const QStyle &style,
                                    const QStyleOptionViewItem &option,
                                    const QModelIndex &index,
                                    const QString &displayName,
                                    const QString &countText,
                                    const QString &commentText,
                                    const QRect &contentClip);

class NavigationInlineCloseController final : public QObject {
    Q_OBJECT

  public:
    explicit NavigationInlineCloseController(QTreeWidget *tree,
                                             QObject *parent = nullptr);

    bool isButtonHovered(const QModelIndex &index) const;
    bool isButtonPressed(const QModelIndex &index) const;
    bool shouldShowButton(const QStyleOptionViewItem &option,
                          const QModelIndex &index) const;

  signals:
    void closeConnectionRequested(const QString &profileId);
    void closeGroupRequested(const QString &groupId);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    QRect buttonRectForIndex(const QModelIndex &index) const;
    void updateRow(const QModelIndex &index) const;
    void clearHover();

    QTreeWidget *tree_ = nullptr;
    QPersistentModelIndex hoveredRow_;
    bool hoveredOnButton_ = false;
    QPersistentModelIndex pressedRow_;
};

} // namespace quesail::ui
