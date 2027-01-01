// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QRect>
#include <QString>
#include <QStringList>
#include <functional>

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

void paintNavigationItemAnnotations(QPainter *painter,
                                    const QStyle &style,
                                    const QStyleOptionViewItem &option,
                                    const QModelIndex &index,
                                    const QString &displayName,
                                    const QString &countText,
                                    const QString &commentText,
                                    const QRect &contentClip);

} // namespace quesail::ui
