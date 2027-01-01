// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_inline_actions.hpp"

#include "navigation_pane_roles.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTreeWidget>
#include <QTreeWidgetItem>

namespace quesail::ui {
namespace {

constexpr int kMaxTooltipOpenNames = 5;

bool isConnectionChildItem(const QTreeWidgetItem *item) {
    if (!item || item->data(0, GroupRole).isValid())
        return false;
    const auto data = item->data(0, CatalogRole);
    return data.isValid() &&
           data.value<quesail::CatalogNode>().kind == QLatin1String("connection");
}

} // namespace

GroupConnectionSummary summarizeGroupConnections(
    const QTreeWidgetItem *groupItem,
    const std::function<bool(const QString &)> &isOpenFn) {
    GroupConnectionSummary summary;
    if (!groupItem)
        return summary;
    QStringList openNames;
    for (int i = 0; i < groupItem->childCount(); ++i) {
        const auto *child = groupItem->child(i);
        if (!isConnectionChildItem(child))
            continue;
        ++summary.totalCount;
        const QString id = child->data(0, ProfileRole).toString();
        if (!id.isEmpty() && isOpenFn && isOpenFn(id)) {
            ++summary.openCount;
            if (int(openNames.size()) < kMaxTooltipOpenNames)
                openNames.push_back(child->text(0));
        }
    }
    summary.countText = QStringLiteral("(%1/%2)")
                            .arg(summary.openCount)
                            .arg(summary.totalCount);
    if (summary.openCount > 0) {
        summary.tooltip = quesail::trText(QStringLiteral("活跃 %1 / 共 %2 个连接"))
                              .arg(summary.openCount)
                              .arg(summary.totalCount);
        if (!openNames.isEmpty()) {
            QString detail = openNames.join(QStringLiteral("、"));
            const int extra = summary.openCount - int(openNames.size());
            if (extra > 0)
                detail = quesail::trText(QStringLiteral("%1 等 %2 个"))
                             .arg(detail)
                             .arg(summary.openCount);
            summary.tooltip += QLatin1Char('\n') + detail;
        }
    } else {
        summary.tooltip = quesail::trText(QStringLiteral("共 %1 个连接（待机）"))
                              .arg(summary.totalCount);
    }
    return summary;
}

int refreshAllGroupConnectionCounts(
    QTreeWidget *tree,
    const std::function<bool(const QString &)> &isOpenFn) {
    if (!tree)
        return 0;
    int totalOpen = 0;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *item = tree->topLevelItem(i);
        if (!item)
            continue;
        if (item->data(0, GroupRole).isValid()) {
            const auto summary = summarizeGroupConnections(item, isOpenFn);
            totalOpen += summary.openCount;
            if (item->data(0, GroupOpenCountRole).toInt() != summary.openCount)
                item->setData(0, GroupOpenCountRole, summary.openCount);
            if (item->data(0, NavigationCountRole).toString() != summary.countText)
                item->setData(0, NavigationCountRole, summary.countText);
            if (item->data(0, Qt::AccessibleDescriptionRole).toString() != summary.countText)
                item->setData(0, Qt::AccessibleDescriptionRole, summary.countText);
            if (item->toolTip(0) != summary.tooltip)
                item->setToolTip(0, summary.tooltip);
        } else if (isConnectionChildItem(item)) {
            const QString id = item->data(0, ProfileRole).toString();
            if (!id.isEmpty() && isOpenFn && isOpenFn(id))
                ++totalOpen;
        }
    }
    return totalOpen;
}

QStringList collectOpenConnectionIdsInGroup(
    QTreeWidget *tree,
    const QString &groupId,
    const std::function<bool(const QString &)> &isOpenFn) {
    QStringList ids;
    if (!tree || groupId.isEmpty() || !isOpenFn)
        return ids;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        const auto *item = tree->topLevelItem(i);
        if (!item || item->data(0, GroupRole).toString() != groupId)
            continue;
        for (int j = 0; j < item->childCount(); ++j) {
            const auto *child = item->child(j);
            if (!isConnectionChildItem(child))
                continue;
            const QString id = child->data(0, ProfileRole).toString();
            if (!id.isEmpty() && isOpenFn(id) && !ids.contains(id))
                ids.push_back(id);
        }
        break;
    }
    return ids;
}

QStringList collectAllOpenConnectionIds(
    QTreeWidget *tree,
    const std::function<bool(const QString &)> &isOpenFn) {
    QStringList ids;
    if (!tree || !isOpenFn)
        return ids;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        const auto *item = tree->topLevelItem(i);
        if (!item)
            continue;
        if (item->data(0, GroupRole).isValid()) {
            for (int j = 0; j < item->childCount(); ++j) {
                const auto *child = item->child(j);
                if (!isConnectionChildItem(child))
                    continue;
                const QString id = child->data(0, ProfileRole).toString();
                if (!id.isEmpty() && isOpenFn(id) && !ids.contains(id))
                    ids.push_back(id);
            }
        } else if (isConnectionChildItem(item)) {
            const QString id = item->data(0, ProfileRole).toString();
            if (!id.isEmpty() && isOpenFn(id) && !ids.contains(id))
                ids.push_back(id);
        }
    }
    return ids;
}

void paintNavigationItemAnnotations(QPainter *painter,
                                    const QStyle &style,
                                    const QStyleOptionViewItem &option,
                                    const QModelIndex &index,
                                    const QString &displayName,
                                    const QString &countText,
                                    const QString &commentText,
                                    const QRect &contentClip) {
    if (!painter || (countText.isEmpty() && commentText.isEmpty()))
        return;
    const auto margin = style.pixelMetric(QStyle::PM_FocusFrameHMargin, &option, option.widget) + 1;
    QRect textRect = style.subElementRect(QStyle::SE_ItemViewItemText, &option, option.widget)
                         .adjusted(margin, 0, -margin, 0);
    if (!contentClip.isEmpty())
        textRect = textRect.intersected(contentClip);
    if (textRect.isEmpty())
        return;
    const bool rtl = option.direction == Qt::RightToLeft;
    const int direction = rtl ? -1 : 1;
    const auto &metrics = option.fontMetrics;
    const int gap = metrics.horizontalAdvance(QStringLiteral("  "));
    int cursor = (rtl ? textRect.right() + 1 : textRect.left()) +
                 direction * metrics.horizontalAdvance(displayName);
    const int baseline = textRect.top() + (textRect.height() - metrics.height()) / 2 + metrics.ascent();
    painter->save();
    painter->setClipRect(textRect, Qt::IntersectClip);
    painter->setFont(option.font);
    const auto drawAnnotation = [&](const QString &text, const QColor &color) {
        if (text.isEmpty())
            return;
        cursor += direction * gap;
        const int width = metrics.horizontalAdvance(text);
        painter->setPen(color);
        painter->drawText(QPoint(rtl ? cursor - width : cursor, baseline), text);
        cursor += direction * width;
    };
    const auto themeSpec = quesail::activeThemeSpec();
    const bool mutedGroup = index.data(GroupRole).isValid() && index.data(GroupOpenCountRole).toInt() == 0;
    drawAnnotation(countText, QColor(mutedGroup ? themeSpec.colors.textMuted : themeSpec.colors.accentText));
    drawAnnotation(commentText, QColor(themeSpec.colors.textMuted));
    painter->restore();
}

} // namespace quesail::ui
