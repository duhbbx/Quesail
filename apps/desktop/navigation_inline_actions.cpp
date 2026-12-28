// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_inline_actions.hpp"

#include "navigation_pane_roles.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractItemView>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>

namespace quesail::ui {
namespace {

constexpr int kInlineCloseButtonSize = 20;
constexpr int kInlineCloseIconSize = 14;
constexpr int kInlineCloseRightMargin = 4;
constexpr int kMaxTooltipOpenNames = 5;

bool isConnectionChildItem(const QTreeWidgetItem *item) {
    if (!item || item->data(0, GroupRole).isValid())
        return false;
    const auto data = item->data(0, CatalogRole);
    return data.isValid() &&
           data.value<quesail::CatalogNode>().kind == QLatin1String("connection");
}

QPoint mouseEventPos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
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
        summary.tooltip = quesail::trText(QStringLiteral("已打开 %1 / 共 %2 个连接"))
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
        summary.tooltip = quesail::trText(QStringLiteral("共 %1 个连接（均未打开）"))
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

bool itemSupportsInlineClose(const QModelIndex &index) {
    if (!index.isValid())
        return false;
    if (index.data(GroupRole).isValid())
        return index.data(GroupOpenCountRole).toInt() > 0;
    const auto data = index.data(CatalogRole);
    return data.isValid() &&
           data.value<quesail::CatalogNode>().kind == QLatin1String("connection") &&
           index.data(ConnectedRole).toBool();
}

QRect inlineCloseButtonRect(const QAbstractItemView *view,
                            const QRect &rowRect,
                            Qt::LayoutDirection dir) {
    if (rowRect.isEmpty())
        return {};
    const int size = qMin(kInlineCloseButtonSize, qMax(14, rowRect.height() - 2));
    const int y = rowRect.top() + (rowRect.height() - size) / 2;
    if (dir == Qt::RightToLeft) {
        const int visibleLeft = (view && view->viewport())
            ? qMax(rowRect.left(), 0)
            : rowRect.left();
        return QRect(visibleLeft + kInlineCloseRightMargin, y, size, size);
    }
    const int visibleRight = (view && view->viewport())
        ? qMin(rowRect.right(), view->viewport()->width() - 1)
        : rowRect.right();
    return QRect(visibleRight - kInlineCloseRightMargin - size + 1, y, size, size);
}

void paintInlineCloseButton(QPainter *painter,
                            const QStyleOptionViewItem &option,
                            const QModelIndex &index,
                            bool buttonHovered,
                            bool buttonPressed) {
    if (!painter || !itemSupportsInlineClose(index))
        return;
    const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
    const QRect btnRect = inlineCloseButtonRect(view, option.rect, option.direction);
    if (btnRect.isEmpty())
        return;

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (buttonPressed || buttonHovered) {
        const QColor fill(buttonPressed ? c.bgPressed : c.bgHover);
        painter->setBrush(fill);
        painter->setPen(QPen(QColor(buttonPressed ? c.danger : c.border), 1.0));
        painter->drawRoundedRect(QRectF(btnRect).adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
    }
    const QIcon icon = quesail::ui::quickActionIcon(QuickActionIcon::Disconnect, spec.isDark);
    const int iconSize = qMin(kInlineCloseIconSize, qMax(10, btnRect.height() - 4));
    const QRect iconRect(btnRect.left() + (btnRect.width() - iconSize) / 2,
                         btnRect.top() + (btnRect.height() - iconSize) / 2,
                         iconSize, iconSize);
    if (!buttonHovered && !buttonPressed)
        painter->setOpacity(0.75);
    icon.paint(painter, iconRect, Qt::AlignCenter);
    painter->restore();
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

NavigationInlineCloseController::NavigationInlineCloseController(QTreeWidget *tree,
                                                                 QObject *parent)
    : QObject(parent), tree_(tree) {
    if (tree_ && tree_->viewport()) {
        tree_->viewport()->setMouseTracking(true);
        tree_->viewport()->installEventFilter(this);
    }
}

bool NavigationInlineCloseController::isButtonHovered(const QModelIndex &index) const {
    return hoveredOnButton_ && hoveredRow_.isValid() && hoveredRow_ == index;
}

bool NavigationInlineCloseController::isButtonPressed(const QModelIndex &index) const {
    return pressedRow_.isValid() && pressedRow_ == index;
}

bool NavigationInlineCloseController::shouldShowButton(const QStyleOptionViewItem &option,
                                                       const QModelIndex &index) const {
    if (!itemSupportsInlineClose(index))
        return false;
    return (option.state & QStyle::State_MouseOver) ||
           (hoveredRow_.isValid() && hoveredRow_ == index);
}

QRect NavigationInlineCloseController::buttonRectForIndex(const QModelIndex &index) const {
    if (!tree_ || !index.isValid() || !itemSupportsInlineClose(index))
        return {};
    const QRect rowRect = tree_->visualRect(index);
    return inlineCloseButtonRect(tree_, rowRect, tree_->layoutDirection());
}

void NavigationInlineCloseController::updateRow(const QModelIndex &index) const {
    if (!tree_ || !tree_->viewport() || !index.isValid())
        return;
    const QRect rect = tree_->visualRect(index);
    if (!rect.isEmpty())
        tree_->viewport()->update(rect);
}

void NavigationInlineCloseController::clearHover() {
    if (!hoveredRow_.isValid() && !hoveredOnButton_)
        return;
    const QModelIndex oldRow = hoveredRow_;
    hoveredRow_ = QPersistentModelIndex{};
    hoveredOnButton_ = false;
    updateRow(oldRow);
}

bool NavigationInlineCloseController::eventFilter(QObject *watched, QEvent *event) {
    if (!tree_ || watched != tree_->viewport() || !event)
        return QObject::eventFilter(watched, event);

    switch (event->type()) {
    case QEvent::MouseMove: {
        const auto *me = static_cast<QMouseEvent *>(event);
        const QPoint pos = mouseEventPos(me);
        const QModelIndex idx = tree_->indexAt(pos);
        const bool onBtn = idx.isValid() && buttonRectForIndex(idx).contains(pos);
        if (idx != hoveredRow_ || onBtn != hoveredOnButton_) {
            const QModelIndex oldRow = hoveredRow_;
            hoveredRow_ = idx.isValid() ? QPersistentModelIndex(idx) : QPersistentModelIndex{};
            hoveredOnButton_ = onBtn;
            updateRow(oldRow);
            updateRow(idx);
        }
        break;
    }
    case QEvent::Leave:
        clearHover();
        if (pressedRow_.isValid()) {
            const QModelIndex oldPressed = pressedRow_;
            pressedRow_ = QPersistentModelIndex{};
            updateRow(oldPressed);
        }
        break;
    case QEvent::ToolTip: {
        const auto *he = static_cast<QHelpEvent *>(event);
        const QPoint pos = he->pos();
        const QModelIndex idx = tree_->indexAt(pos);
        if (idx.isValid() && buttonRectForIndex(idx).contains(pos)) {
            const QString tip = idx.data(GroupRole).isValid()
                ? quesail::trText(QStringLiteral("关闭组内连接"))
                : quesail::trText(QStringLiteral("关闭连接"));
            QToolTip::showText(he->globalPos(), tip, tree_->viewport());
            return true;
        }
        break;
    }
    case QEvent::MouseButtonPress: {
        const auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) {
            const QPoint pos = mouseEventPos(me);
            const QModelIndex idx = tree_->indexAt(pos);
            if (idx.isValid() && buttonRectForIndex(idx).contains(pos)) {
                pressedRow_ = QPersistentModelIndex(idx);
                hoveredRow_ = pressedRow_;
                hoveredOnButton_ = true;
                updateRow(idx);
                return true;
            }
        }
        break;
    }
    case QEvent::MouseButtonRelease: {
        const auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton && pressedRow_.isValid()) {
            const QModelIndex idx = pressedRow_;
            pressedRow_ = QPersistentModelIndex{};
            updateRow(idx);
            const QPoint pos = mouseEventPos(me);
            if (idx.isValid() && buttonRectForIndex(idx).contains(pos)) {
                if (idx.data(GroupRole).isValid()) {
                    const QString groupId = idx.data(GroupRole).toString();
                    if (!groupId.isEmpty())
                        emit closeGroupRequested(groupId);
                } else {
                    const QString profileId = idx.data(ProfileRole).toString();
                    if (!profileId.isEmpty())
                        emit closeConnectionRequested(profileId);
                }
            }
            return true;
        }
        break;
    }
    case QEvent::MouseButtonDblClick: {
        const auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) {
            const QPoint pos = mouseEventPos(me);
            const QModelIndex idx = tree_->indexAt(pos);
            if (idx.isValid() && buttonRectForIndex(idx).contains(pos))
                return true;
        }
        break;
    }
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

} // namespace quesail::ui
