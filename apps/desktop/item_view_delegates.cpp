#include "item_view_delegates.hpp"

#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOptionViewItem>
#include <algorithm>

namespace quesail::ui {

namespace {
struct BadgeColors {
    QColor bg;
    QColor fg;
    QColor border;
};

BadgeColors badgeColorsForKind(const QString &kind) {
    const auto &c = quesail::activeThemeSpec().colors;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger"))
        return {QColor(c.badgeProdBg), QColor(c.badgeProdFg), QColor(c.badgeProdFg)};
    if (kind == QLatin1String("staging"))
        return {QColor(c.badgeStagingBg), QColor(c.badgeStagingFg), QColor(c.badgeStagingFg)};
    if (kind == QLatin1String("test") || kind == QLatin1String("warning"))
        return {QColor(c.badgeTestBg), QColor(c.badgeTestFg), QColor(c.badgeTestFg)};
    if (kind == QLatin1String("dev") || kind == QLatin1String("success"))
        return {QColor(c.badgeDevBg), QColor(c.badgeDevFg), QColor(c.badgeDevFg)};
    return {QColor(c.bgSubtle), QColor(c.textSecondary), QColor(c.border)};
}

QPoint mousePos(const QMouseEvent *ev) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return ev->position().toPoint();
#else
    return ev->pos();
#endif
}
} // namespace

BadgePillDelegate::BadgePillDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

void BadgePillDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                              const QModelIndex &index) const {
    if (!painter)
        return;
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);
    const QString text = index.data(Qt::DisplayRole).toString();
    const QString kind = index.data(kBadgeKindRole).toString();
    opt.text.clear();
    if (opt.widget && opt.widget->style())
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);
    if (text.isEmpty())
        return;

    if (kind.isEmpty()) {
        // Non-badge rows (e.g. child column type strings) render as plain text.
        painter->save();
        const auto &c = quesail::activeThemeSpec().colors;
        painter->setPen(opt.state & QStyle::State_Selected ? QColor(c.textSelected) : QColor(c.textSecondary));
        painter->setFont(opt.font);
        painter->drawText(opt.rect.adjusted(6, 0, -6, 0), Qt::AlignLeft | Qt::AlignVCenter, text);
        painter->restore();
        return;
    }

    const BadgeColors colors = badgeColorsForKind(kind);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    QFont font = opt.font;
    font.setPixelSize(11);
    font.setWeight(QFont::DemiBold);
    painter->setFont(font);
    const QFontMetrics fm(font);
    const int pillW = std::min(std::max(36, fm.horizontalAdvance(text) + 16), std::max(24, opt.rect.width() - 6));
    const int pillH = std::min(20, std::max(16, opt.rect.height() - 4));
    const QRect pillRect(opt.rect.left() + 4, opt.rect.top() + (opt.rect.height() - pillH) / 2, pillW, pillH);
    painter->setBrush(colors.bg);
    painter->setPen(QPen(colors.border, 1.0));
    painter->drawRoundedRect(QRectF(pillRect).adjusted(0.5, 0.5, -0.5, -0.5), pillH / 2.0, pillH / 2.0);
    painter->setPen(colors.fg);
    painter->drawText(pillRect.adjusted(6, 0, -6, 0), Qt::AlignCenter,
                      fm.elidedText(text, Qt::ElideRight, std::max(1, pillRect.width() - 12)));
    painter->restore();
}

QSize BadgePillDelegate::sizeHint(const QStyleOptionViewItem &option,
                                  const QModelIndex &index) const {
    const QSize base = QStyledItemDelegate::sizeHint(option, index);
    QFont font = option.font;
    font.setPixelSize(11);
    font.setWeight(QFont::DemiBold);
    const QString text = index.data(Qt::DisplayRole).toString();
    return QSize(std::max(base.width(), QFontMetrics(font).horizontalAdvance(text) + 26),
                 std::max(base.height(), 24));
}

InlineActionsDelegate::InlineActionsDelegate(QVector<InlineRowAction> actions, QObject *parent)
    : QStyledItemDelegate(parent), actions_(std::move(actions)) {}

void InlineActionsDelegate::setActions(QVector<InlineRowAction> actions) {
    actions_ = std::move(actions);
}

QVector<QRect> InlineActionsDelegate::buttonRects(const QStyleOptionViewItem &option, int) const {
    QVector<QRect> rects;
    rects.reserve(actions_.size());
    QFont font = option.font;
    font.setPixelSize(std::max(11, currentUiFontSizePx() - 1));
    const QFontMetrics fm(font);
    const int btnH = std::min(22, std::max(18, option.rect.height() - 6));
    const int top = option.rect.top() + (option.rect.height() - btnH) / 2;
    int x = option.rect.left() + 6;
    for (const auto &action : actions_) {
        const int w = std::max(44, fm.horizontalAdvance(action.label) + 16);
        rects.push_back(QRect(x, top, w, btnH));
        x += w + 6;
    }
    return rects;
}

void InlineActionsDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                                  const QModelIndex &index) const {
    if (!painter)
        return;
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);
    opt.text.clear();
    if (opt.widget && opt.widget->style())
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

    const auto &c = quesail::activeThemeSpec().colors;
    const auto rects = buttonRects(opt, index.row());
    QFont font = opt.font;
    font.setPixelSize(std::max(11, currentUiFontSizePx() - 1));

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setFont(font);
    for (int i = 0; i < actions_.size() && i < rects.size(); ++i) {
        const auto &action = actions_.at(i);
        const bool enabled = !action.isEnabled || action.isEnabled(index.row());
        const bool hovered = enabled && hoveredIndex_ == index && hoveredAction_ == i;
        painter->setBrush(QColor(hovered ? c.bgHover : c.bgSurface));
        painter->setPen(QPen(QColor(enabled ? c.border : c.borderSubtle), 1.0));
        painter->drawRoundedRect(QRectF(rects.at(i)).adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
        painter->setPen(QColor(enabled ? c.textPrimary : c.textDisabled));
        painter->drawText(rects.at(i), Qt::AlignCenter, action.label);
    }
    painter->restore();
}

QSize InlineActionsDelegate::sizeHint(const QStyleOptionViewItem &option,
                                      const QModelIndex &index) const {
    const auto rects = buttonRects(option, index.row());
    int width = 12;
    if (!rects.isEmpty())
        width = rects.last().right() - option.rect.left() + 8;
    return QSize(width, std::max(QStyledItemDelegate::sizeHint(option, index).height(), 28));
}

bool InlineActionsDelegate::editorEvent(QEvent *event, QAbstractItemModel *,
                                        const QStyleOptionViewItem &option,
                                        const QModelIndex &index) {
    if (!event || !index.isValid())
        return false;
    if (event->type() == QEvent::MouseMove) {
        const auto *mouse = static_cast<const QMouseEvent *>(event);
        const auto rects = buttonRects(option, index.row());
        int hit = -1;
        for (int i = 0; i < rects.size(); ++i) {
            if (rects.at(i).contains(mousePos(mouse))) {
                hit = i;
                break;
            }
        }
        hoveredIndex_ = index;
        hoveredAction_ = hit;
        return false;
    }
    if (event->type() == QEvent::MouseButtonRelease) {
        const auto *mouse = static_cast<const QMouseEvent *>(event);
        if (mouse->button() != Qt::LeftButton)
            return false;
        const auto rects = buttonRects(option, index.row());
        for (int i = 0; i < actions_.size() && i < rects.size(); ++i) {
            if (!rects.at(i).contains(mousePos(mouse)))
                continue;
            const auto &action = actions_.at(i);
            if (action.isEnabled && !action.isEnabled(index.row()))
                return true;
            if (action.onClick)
                action.onClick(index.row());
            return true;
        }
    }
    return false;
}

} // namespace quesail::ui
