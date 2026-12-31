#include "theme_style.hpp"

#include "chrome_buttons.hpp"
#include "popup_surface.hpp"
#include <QAction>
#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QGuiApplication>
#include <QHash>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPolygonF>
#include <QResizeEvent>
#include <QStyleHints>
#include <QStyleOption>
#include <QStyleOptionProgressBar>
#include <QToolButton>
#include <QWidget>
#include <algorithm>
#include <vector>

namespace quesail::ui {
namespace {

struct ThemeRefreshEntry {
    QPointer<QWidget> owner;
    std::function<void()> refresh;
};

std::vector<ThemeRefreshEntry> &themeRefreshRegistry() {
    static std::vector<ThemeRefreshEntry> entries;
    return entries;
}

} // namespace

bool detectSystemDarkTheme() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const auto *hints = QGuiApplication::styleHints()) {
        const auto scheme = hints->colorScheme();
        if (scheme == Qt::ColorScheme::Dark)
            return true;
        if (scheme == Qt::ColorScheme::Light)
            return false;
    }
#endif
    if (qApp)
        return qApp->palette().color(QPalette::Window).lightness() < 128;
    return false;
}

QString resolveThemeId(const QString &setting, std::optional<bool> osDarkOverride) {
    const QString lower = setting.trimmed().toLower();
    if (lower == QLatin1String("system") || lower == QLatin1String("auto")) {
        const bool isDark = osDarkOverride.has_value() ? *osDarkOverride : detectSystemDarkTheme();
        return quesail::resolveThemeId(lower, isDark);
    }
    return quesail::resolveThemeId(lower, false);
}

ThemeMode resolveThemeMode(const QString &setting, std::optional<bool> osDarkOverride) {
    const QString resolvedId = resolveThemeId(setting, osDarkOverride);
    return quesail::themeSpecById(resolvedId).isDark ? ThemeMode::Dark : ThemeMode::Light;
}

void drawChevron(QPainter &painter, const QRect &bounds, const QColor &color, Qt::ArrowType arrow,
                 qreal maxHalfMajor, qreal maxHalfMinor) {
    if (!bounds.isValid() || bounds.width() < 4 || bounds.height() < 4)
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QRectF r(bounds);
    const QPointF c = r.center();
    QPolygonF points;
    if (arrow == Qt::RightArrow || arrow == Qt::LeftArrow) {
        const qreal hw = qMin(maxHalfMinor, r.width() * 0.25);
        const qreal hh = qMin(maxHalfMajor, r.height() * 0.36);
        const qreal dir = (arrow == Qt::RightArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - dir * hw, c.y() - hh)
               << QPointF(c.x() + dir * hw, c.y())
               << QPointF(c.x() - dir * hw, c.y() + hh);
    } else {
        const qreal hw = qMin(maxHalfMajor, r.width() * 0.35);
        const qreal hh = qMin(maxHalfMinor, r.height() * 0.28);
        const qreal dir = (arrow == Qt::DownArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - hw, c.y() - dir * hh)
               << QPointF(c.x(), c.y() + dir * hh)
               << QPointF(c.x() + hw, c.y() - dir * hh);
    }
    painter.drawPolyline(points);
    painter.restore();
}

QColor indicatorStrokeColor(const QStyleOption *option, const QWidget *widget, bool isMenu) {
    const auto spec = activeThemeSpec();
    if (!option || !(option->state & QStyle::State_Enabled)) {
        if (option) {
            const QColor disabled = option->palette.color(QPalette::Disabled, QPalette::Text);
            if (disabled.isValid())
                return disabled;
        }
        return QColor(spec.colors.textDisabled);
    }
    if (isMenu && (option->state & QStyle::State_Selected)) {
        if (widget && widget->objectName() == QLatin1String("toolbarPopup") && !spec.isDark) {
            return QColor(spec.colors.toolbarPopupSelectedFg);
        }
        return QColor(spec.colors.menuPopupSelectedFg);
    }
    return QColor(spec.isDark ? spec.colors.textMuted : spec.colors.textSecondary);
}

bool drawIndicatorPrimitive(QStyle::PrimitiveElement element, const QStyleOption *option,
                            QPainter *painter, const QWidget *widget) {
    if (!option || !painter)
        return false;
    const bool isMenu = qobject_cast<const QMenu *>(widget) != nullptr;
    switch (element) {
    case QStyle::PE_IndicatorArrowRight:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::RightArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowLeft:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::LeftArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::DownArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorArrowUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::UpArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorSpinUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::UpArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorSpinDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::DownArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorMenuCheckMark: {
        const QRectF r(option->rect);
        if (!r.isValid() || r.width() < 6 || r.height() < 6)
            return false;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(indicatorStrokeColor(option, widget, isMenu), 1.6, Qt::SolidLine,
                             Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = r.center();
        const qreal s = qMin(1.0, qMin(r.width(), r.height()) / 12.0);
        QPolygonF check;
        check << QPointF(c.x() - 3.6 * s, c.y() + 0.2 * s)
              << QPointF(c.x() - 0.9 * s, c.y() + 2.8 * s)
              << QPointF(c.x() + 4.0 * s, c.y() - 2.6 * s);
        painter->drawPolyline(check);
        painter->restore();
        return true;
    }
    case QStyle::PE_IndicatorBranch: {
        if (!(option->state & QStyle::State_Children))
            return true;
        const auto &c = activeThemeSpec().colors;
        QColor stroke;
        if (!(option->state & QStyle::State_Enabled))
            stroke = QColor(c.textDisabled);
        else if (option->state & QStyle::State_Selected)
            stroke = QColor(c.textSelected);
        else if (option->state & QStyle::State_MouseOver)
            stroke = QColor(c.textPrimary);
        else
            stroke = QColor(c.textSecondary);
        const bool open = (option->state & QStyle::State_Open) != 0;
        const Qt::ArrowType arrow = open ? Qt::DownArrow
                                         : (option->direction == Qt::RightToLeft ? Qt::LeftArrow : Qt::RightArrow);
        drawChevron(*painter, option->rect, stroke, arrow, 3.5, open ? 1.8 : 2.1);
        return true;
    }
    case QStyle::PE_FrameTabBarBase: {
        const auto &c = activeThemeSpec().colors;
        painter->fillRect(option->rect, QColor(c.bgCanvas));
        painter->setPen(QColor(c.borderSubtle));
        painter->drawLine(option->rect.bottomLeft(), option->rect.bottomRight());
        return true;
    }
    default:
        return false;
    }
}

bool resolveMenuStyleHint(QStyle::StyleHint hint, int &value) {
    switch (hint) {
    case QStyle::SH_Menu_SloppySubMenus:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuPopupDelay:
        value = 60;
        return true;
    case QStyle::SH_Menu_SubMenuSloppyCloseTimeout:
        value = 160;
        return true;
    case QStyle::SH_Menu_SubMenuSloppySelectOtherActions:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuUniDirection:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuUniDirectionFailCount:
        value = 0;
        return true;
    case QStyle::SH_Menu_FlashTriggeredItem:
        value = 0;
        return true;
    case QStyle::SH_Menu_FadeOutOnHide:
        value = 0;
        return true;
    default:
        return false;
    }
}

ChromeStyle::ChromeStyle() {
    if (const auto *base = baseStyle())
        setObjectName(base->objectName());
}

int ChromeStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                           QStyleHintReturn *result) const {
    int value = 0;
    if (resolveMenuStyleHint(hint, value))
        return value;
    return QProxyStyle::styleHint(hint, option, widget, result);
}

bool isCompactNavTreeWidget(const QWidget *widget) {
    const auto matches = [](const QWidget *w) {
        if (!w) return false;
        const QString name = w->objectName();
        return name == QLatin1String("connectionTree") ||
               name == QLatin1String("cachedNavigationResults");
    };
    return matches(widget) || (widget && matches(widget->parentWidget()));
}

int ChromeStyle::pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const {
    if (metric == QStyle::PM_FocusFrameHMargin && isCompactNavTreeWidget(widget))
        return 0;
#if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
    if (metric == QStyle::PM_LineEditIconMargin)
        return 2;
#endif
    return QProxyStyle::pixelMetric(metric, option, widget);
}

QRect ChromeStyle::subElementRect(SubElement element, const QStyleOption *option,
                                  const QWidget *widget) const {
    if (option) {
        switch (element) {
        case QStyle::SE_PushButtonLayoutItem:
        case QStyle::SE_ComboBoxLayoutItem:
        case QStyle::SE_CheckBoxLayoutItem:
        case QStyle::SE_RadioButtonLayoutItem:
            return option->rect;
        default:
            break;
        }
    }
    return QProxyStyle::subElementRect(element, option, widget);
}

void ChromeStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                                const QWidget *widget) const {
    if (drawIndicatorPrimitive(element, option, painter, widget))
        return;
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

QSize ChromeStyle::sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                                    const QWidget *widget) const {
    QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
    if (type == QStyle::CT_ProgressBar) {
        if (const auto *pb = qstyleoption_cast<const QStyleOptionProgressBar *>(option);
            pb && pb->textVisible) {
            s.setHeight(std::max(s.height(), 18));
        }
    }
    return s;
}

void ChromeStyle::drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                              const QWidget *widget) const {
    if (element == QStyle::CE_ProgressBar && painter) {
        if (const auto *pb = qstyleoption_cast<const QStyleOptionProgressBar *>(option)) {
            const auto &c = quesail::activeThemeSpec().colors;
            const QColor trackBg(c.bgSubtle);
            const QColor borderColor(c.border);
            const QColor chunkColor(c.accent);
            const QColor unfilledTextColor(c.textPrimary);
            const auto luminance = [](const QColor &color) -> double {
                return 0.2126 * color.redF() + 0.7152 * color.greenF() + 0.0722 * color.blueF();
            };
            const QColor filledTextColor = luminance(chunkColor) < 0.55
                ? QColor(Qt::white)
                : (luminance(unfilledTextColor) < 0.55 ? unfilledTextColor : QColor(Qt::black));

            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);

            const QRectF outer = QRectF(pb->rect).adjusted(0.5, 0.5, -0.5, -0.5);
            painter->setPen(QPen(borderColor, 1.0));
            painter->setBrush(trackBg);
            painter->drawRoundedRect(outer, 2.0, 2.0);

            const QRectF inner = QRectF(pb->rect).adjusted(1.0, 1.0, -1.0, -1.0);
            const bool determinate = pb->maximum > pb->minimum;
            const bool horizontal = (pb->state & QStyle::State_Horizontal) ||
                                    pb->rect.width() >= pb->rect.height();
            QRectF fillRect;

            if (determinate) {
                const double ratio = std::clamp(
                    double(pb->progress - pb->minimum) / double(pb->maximum - pb->minimum),
                    0.0, 1.0);
                if (horizontal) {
                    const bool rtl = (pb->direction == Qt::RightToLeft) != pb->invertedAppearance;
                    const qreal fillW = inner.width() * ratio;
                    fillRect = rtl
                        ? QRectF(inner.right() - fillW, inner.top(), fillW, inner.height())
                        : QRectF(inner.left(), inner.top(), fillW, inner.height());
                    if (fillW > 0.5) {
                        painter->save();
                        QPainterPath clipPath;
                        clipPath.addRoundedRect(inner, 1.5, 1.5);
                        painter->setClipPath(clipPath);
                        painter->setPen(Qt::NoPen);
                        painter->setBrush(chunkColor);
                        painter->drawRect(fillRect);
                        painter->restore();
                    }
                } else {
                    const qreal fillH = inner.height() * ratio;
                    fillRect = pb->invertedAppearance
                        ? QRectF(inner.left(), inner.top(), inner.width(), fillH)
                        : QRectF(inner.left(), inner.bottom() - fillH, inner.width(), fillH);
                    if (fillH > 0.5) {
                        painter->save();
                        QPainterPath clipPath;
                        clipPath.addRoundedRect(inner, 1.5, 1.5);
                        painter->setClipPath(clipPath);
                        painter->setPen(Qt::NoPen);
                        painter->setBrush(chunkColor);
                        painter->drawRect(fillRect);
                        painter->restore();
                    }
                }
            } else {
                QStyleOptionProgressBar indOpt = *pb;
                indOpt.rect = inner.toRect();
                indOpt.palette.setColor(QPalette::Highlight, chunkColor);
                QProxyStyle::drawControl(QStyle::CE_ProgressBarContents, &indOpt, painter, widget);
            }

            if (pb->textVisible && !pb->text.isEmpty()) {
                QFont f = painter->font();
                f.setWeight(QFont::DemiBold);
                painter->setFont(f);
                if (determinate && horizontal) {
                    const QRectF full(pb->rect);
                    const bool rtl = (pb->direction == Qt::RightToLeft) != pb->invertedAppearance;
                    const QRectF unfilledRect = rtl
                        ? QRectF(full.left(), full.top(), std::max<qreal>(0.0, fillRect.left() - full.left()), full.height())
                        : QRectF(fillRect.right(), full.top(), std::max<qreal>(0.0, full.right() - fillRect.right()), full.height());
                    if (unfilledRect.width() > 0.5) {
                        painter->save();
                        painter->setClipRect(unfilledRect);
                        painter->setPen(unfilledTextColor);
                        painter->drawText(pb->rect, Qt::AlignCenter, pb->text);
                        painter->restore();
                    }
                    if (fillRect.width() > 0.5) {
                        painter->save();
                        painter->setClipRect(fillRect);
                        painter->setPen(filledTextColor);
                        painter->drawText(pb->rect, Qt::AlignCenter, pb->text);
                        painter->restore();
                    }
                } else {
                    painter->setPen(unfilledTextColor);
                    painter->drawText(pb->rect, Qt::AlignCenter, pb->text);
                }
            }

            painter->restore();
            return;
        }
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

ThemePalette themePaletteFromSpec(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    return {
        c.bgCanvas, c.bgSurface, c.bgSubtle, c.bgHover, c.bgSelected,
        c.border, c.borderFocus,
        c.textPrimary, c.textSecondary, c.textMuted,
        c.accent, c.accentHover, c.danger, c.warning, c.success,
        c.badgeProdBg, c.badgeProdFg,
        c.badgeStagingBg, c.badgeStagingFg,
        c.badgeTestBg, c.badgeTestFg,
        c.badgeDevBg, c.badgeDevFg,
    };
}

ThemePalette themePalette(ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark)
        return themePaletteFromSpec(active);
    return themePaletteFromSpec(quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

QString menuStyleSheet(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const int basePx = currentUiFontSizePx();
    return QStringLiteral(
               "QMenu { background:%1; border:1px solid %2; border-radius:%3px; padding:3px; font-size:%11px; color:%4; }\n"
               "QMenu::item { padding:3px 24px 3px 9px; margin:0px; border-radius:2px; color:%4; }\n"
               "QMenu::item:selected { background:%5; color:%6; }\n"
               "QMenu::item:disabled { color:%7; }\n"
               "QMenu::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu::right-arrow { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:7px; }\n"
               "QMenu::indicator { width:14px; height:14px; }\n"
               "QMenu::separator { height:1px; background:%8; margin:3px 8px; }\n"
               "QMenu#toolbarPopup { background:transparent; border:1px solid transparent; padding:3px; font-size:%12px; }\n"
               "QMenu#toolbarPopup::item { color:%4; border-radius:2px; padding:3px 22px 3px 9px; margin:0px; }\n"
               "QMenu#toolbarPopup::item:selected { background:%9; color:%10; }\n"
               "QMenu#toolbarPopup::item:disabled { color:%7; }\n"
               "QMenu#toolbarPopup::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu#navSearchOptionsMenu { background:transparent; border:1px solid transparent; padding:3px; font-size:%13px; color:%4; }\n"
               "QMenu#navSearchOptionsMenu::item { color:%4; border-radius:2px; padding:3px 16px 3px 8px; margin:0px; }\n"
               "QMenu#navSearchOptionsMenu::item:selected { background:%9; color:%10; }\n"
               "QMenu#navSearchOptionsMenu::item:disabled { color:%7; }\n"
               "QMenu#navSearchOptionsMenu::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu#navSearchOptionsMenu::indicator { width:12px; height:12px; }\n"
               "QMenu#navSearchOptionsMenu::separator { height:1px; background:%8; margin:3px 6px; }\n"
               "QToolTip { background:%14; color:%4; border:1px solid %2; border-radius:3px; padding:4px 8px; }")
        .arg(c.menuPopupBg, c.border)
        .arg(popupCornerRadius)
        .arg(c.textPrimary, c.menuPopupSelectedBg, c.menuPopupSelectedFg, c.textDisabled,
             c.borderSubtle, c.toolbarPopupSelectedBg, c.toolbarPopupSelectedFg)
        .arg(basePx + 1)
        .arg(basePx)
        .arg(qMax(10, basePx - 1))
        .arg(c.bgSurface);
}

QString menuStyleSheet(ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark)
        return menuStyleSheet(active);
    return menuStyleSheet(quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

QLabel *makeBadgeLabel(const QString &text, const QString &kind, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setProperty("badgeKind", kind.isEmpty() ? QStringLiteral("default") : kind);
    return label;
}

void styleCardPanel(QFrame *frame, ThemeMode mode) {
    if (!frame)
        return;
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setProperty("cardPanel", true);
    frame->setProperty("flatPanel", false);
    frame->setProperty("toolbarStrip", false);
    if (mode == currentThemeMode()) {
        // Styled by the global QFrame[cardPanel="true"] rule in applyTheme() —
        // avoid attaching per-card local QSS and theme-refresh callbacks.
        return;
    }
    const auto p = themePalette(mode);
    frame->setStyleSheet(QStringLiteral("QFrame[cardPanel=\"true\"] { background:%1; border:1px solid %2; "
                                        "border-radius:3px; }")
                             .arg(p.bgSurface, p.border));
}

void styleFlatPanel(QFrame *frame, ThemeMode mode) {
    if (!frame)
        return;
    frame->setFrameShape(QFrame::NoFrame);
    frame->setProperty("cardPanel", false);
    frame->setProperty("toolbarStrip", false);
    frame->setProperty("flatPanel", true);
    if (mode == currentThemeMode()) {
        return;
    }
    const auto p = themePalette(mode);
    frame->setStyleSheet(QStringLiteral("QFrame[flatPanel=\"true\"] { background:%1; border:0; border-radius:0px; }")
                             .arg(p.bgSurface));
}

void styleToolbarStrip(QFrame *frame, ThemeMode mode) {
    if (!frame)
        return;
    frame->setFrameShape(QFrame::NoFrame);
    frame->setProperty("cardPanel", false);
    frame->setProperty("flatPanel", false);
    frame->setProperty("toolbarStrip", true);
    if (mode == currentThemeMode()) {
        return;
    }
    const auto p = themePalette(mode);
    frame->setStyleSheet(QStringLiteral("QFrame[toolbarStrip=\"true\"] { background:%1; border:0; "
                                        "border-bottom:1px solid %2; border-radius:0px; }")
                             .arg(p.bgSubtle, p.border));
}

QPalette buildThemePalette(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    QPalette pal = QApplication::style() ? QApplication::style()->standardPalette() : QPalette();
    const QColor canvas(c.bgCanvas);
    const QColor surface(c.bgSurface);
    const QColor hover(c.bgHover);
    const QColor selected(c.bgSelected);
    const QColor textPrimary(c.textPrimary);
    const QColor textMuted(c.textMuted);
    const QColor textDisabled(c.textDisabled);
    const QColor textSelected(c.textSelected);
    const QColor border(c.border);
    const QColor borderSubtle(c.borderSubtle);
    const QColor accentText(c.accentText);

    for (QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
        const QColor &fg = (group == QPalette::Disabled) ? textDisabled : textPrimary;
        pal.setColor(group, QPalette::Window, canvas);
        pal.setColor(group, QPalette::WindowText, fg);
        pal.setColor(group, QPalette::Base, surface);
        pal.setColor(group, QPalette::AlternateBase, canvas);
        pal.setColor(group, QPalette::Text, fg);
        pal.setColor(group, QPalette::PlaceholderText, textMuted);
        pal.setColor(group, QPalette::Button, surface);
        pal.setColor(group, QPalette::ButtonText, fg);
        pal.setColor(group, QPalette::Highlight, selected);
        pal.setColor(group, QPalette::HighlightedText, textSelected);
        pal.setColor(group, QPalette::Link, accentText);
        pal.setColor(group, QPalette::Mid, border);
        pal.setColor(group, QPalette::Midlight, borderSubtle);
        pal.setColor(group, QPalette::Dark, border);
        pal.setColor(group, QPalette::Light, hover);
        pal.setColor(group, QPalette::ToolTipBase, surface);
        pal.setColor(group, QPalette::ToolTipText, textPrimary);
        pal.setColor(group, QPalette::BrightText, textSelected);
    }
    return pal;
}

namespace {
class DeferredThemeRefreshFilter final : public QObject {
public:
    DeferredThemeRefreshFilter(QWidget *owner, std::function<void()> refresh)
        : QObject(owner), owner_(owner), refresh_(std::move(refresh)) {
        if (owner)
            owner->installEventFilter(this);
    }

    void setRefresh(std::function<void()> refresh) { refresh_ = std::move(refresh); }
    void markDirty() { dirty_ = true; }
    void clearDirty() { dirty_ = false; }
    void flushIfNeeded() {
        if (!dirty_ || owner_.isNull() || !refresh_)
            return;
        dirty_ = false;
        refresh_();
    }

protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (dirty_ && event && event->type() == QEvent::Show)
            flushIfNeeded();
        return false;
    }

private:
    QPointer<QWidget> owner_;
    std::function<void()> refresh_;
    bool dirty_ = false;
};
} // namespace

void bindThemeRefresh(QWidget *owner, std::function<void()> refresh) {
    if (!owner || !refresh)
        return;
    refresh();
    auto *filter = static_cast<DeferredThemeRefreshFilter *>(
        owner->findChild<QObject *>(QStringLiteral("_quesailDeferredThemeRefresh"), Qt::FindDirectChildrenOnly));
    if (!filter) {
        filter = new DeferredThemeRefreshFilter(owner, refresh);
        filter->setObjectName(QStringLiteral("_quesailDeferredThemeRefresh"));
    } else {
        filter->setRefresh(refresh);
        filter->clearDirty();
    }
    auto &entries = themeRefreshRegistry();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [owner](const ThemeRefreshEntry &entry) {
        return entry.owner.isNull() || entry.owner == owner;
    }), entries.end());
    entries.push_back({QPointer<QWidget>(owner), std::move(refresh)});
}

void notifyThemeRefreshes() {
    static bool notifying = false;
    if (notifying)
        return;
    notifying = true;
    auto &entries = themeRefreshRegistry();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [](const ThemeRefreshEntry &entry) {
        return entry.owner.isNull();
    }), entries.end());
    const auto snapshot = entries;
    for (const auto &entry : snapshot) {
        if (entry.owner.isNull() || !entry.refresh)
            continue;
        auto *filter = static_cast<DeferredThemeRefreshFilter *>(
            entry.owner->findChild<QObject *>(QStringLiteral("_quesailDeferredThemeRefresh"), Qt::FindDirectChildrenOnly));
        if (!entry.owner->isVisible() && filter) {
            filter->markDirty();
            continue;
        }
        if (filter)
            filter->clearDirty();
        entry.refresh();
    }
    notifying = false;
}

QString themeCacheKey(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    QString key;
    key.reserve(512);
    key += spec.id;
    key += spec.isDark ? QLatin1String("|D|") : QLatin1String("|L|");
    key += currentUiFontFamily();
    key += QLatin1Char('|');
    key += QString::number(currentUiFontSizePx());
    key += QLatin1Char('|');
    for (const QString *tok : {
             &c.bgCanvas, &c.bgSurface, &c.bgSubtle, &c.bgHover, &c.border, &c.textPrimary,
             &c.textSecondary, &c.textMuted, &c.accent, &c.accentHover, &c.borderFocus,
             &c.bgSelected, &c.bgToolbar, &c.textDisabled, &c.bgDisabled, &c.borderSubtle,
             &c.accentDisabledBg, &c.accentDisabledFg, &c.textSelected, &c.accentSoft,
             &c.accentBorder, &c.accentText, &c.danger, &c.dangerHover, &c.tabSelectedText,
             &c.tabSelectedBorder, &c.borderToolbar, &c.bgPressed, &c.tabInactiveBg,
             &c.bgPanelHeader, &c.scrollTrack, &c.scrollHandle, &c.menuPopupBg,
             &c.menuPopupSelectedBg, &c.menuPopupSelectedFg, &c.toolbarPopupSelectedBg,
             &c.toolbarPopupSelectedFg, &c.badgeProdBg, &c.badgeProdFg, &c.badgeStagingBg,
             &c.badgeStagingFg, &c.badgeTestBg, &c.badgeTestFg, &c.badgeDevBg, &c.badgeDevFg,
             &ed.background, &ed.foreground, &ed.selectionBg, &ed.selectionFg}) {
        key += *tok;
        key += QLatin1Char(';');
    }
    return key;
}

QStringList cachedSystemFontFamilies(bool forceRefresh) {
    static QStringList cached;
    if (forceRefresh || cached.isEmpty()) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        cached = QFontDatabase::families();
#else
        cached = QFontDatabase().families();
#endif
    }
    return cached;
}

void applyTheme(QWidget *widget, const quesail::ThemeSpec &spec) {
    struct CachedThemeAssets {
        QString css;
        QPalette pal;
    };
    static QHash<QString, CachedThemeAssets> cache;
    const int basePx = currentUiFontSizePx();
    const QString cacheKey = themeCacheKey(spec);
    auto it = cache.constFind(cacheKey);
    if (it == cache.constEnd()) {
        const auto menuCss = menuStyleSheet(spec);
        const QString fontCss = resolvedUiFontFamilyCss(currentUiFontFamily());
        const auto &c = spec.colors;
        const auto &ed = spec.editor;
        CachedThemeAssets assets;
        assets.css = (QStringLiteral(R"(
        QMainWindow, QDialog { background:%2; color:%7; }
        QWidget { font-family:%42; font-size:%39px; color:%7; }
        QFrame[cardPanel="true"] { background:%3; border:1px solid %17; border-radius:3px; }
        QFrame[flatPanel="true"] { background:%3; border:0; border-radius:0px; }
        QFrame[toolbarStrip="true"] { background:%35; border:0; border-bottom:1px solid %17; border-radius:0px; }
        QToolButton, QPushButton { padding:4px 8px; border:1px solid transparent; border-radius:3px; background:transparent; color:%7; }
        QPushButton { min-height:20px; }
        QToolButton:hover, QPushButton:hover { background:%5; border-color:transparent; }
        QToolButton:pressed, QPushButton:pressed { background:%29; border-color:transparent; }
        QToolButton:disabled, QPushButton:disabled { color:%15; }
        QToolButton#runQuery { background:%10; border-color:%10; color:white; padding:3px 12px; font-weight:600; border-radius:3px; }
        QToolButton#runQuery:hover { background:%11; border-color:%11; }
        QToolButton#runQuery:disabled { background:%18; border-color:%18; color:%19; }
        QToolButton#stopQuery { color:%24; }
        QToolButton#stopQuery:disabled { color:%15; }
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { border:1px solid %6; border-radius:3px; background:%3; color:%7; padding:2px 8px; min-height:22px; }
        QLineEdit[hasLeadingIcon="true"] { padding-left:3px; }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QTimeEdit:focus, QDateTimeEdit:focus { border-color:%12; }
        QFrame[unifiedSearchBox="true"] { background:%3; border:1px solid %6; border-radius:3px; min-height:24px; }
        QFrame[unifiedSearchBox="true"][searchFocused="true"] { border-color:%12; }
        QFrame[unifiedSearchBox="true"][filterActive="true"] { border-color:%22; }
        QFrame[unifiedSearchBox="true"] QLineEdit, QFrame[unifiedSearchBox="true"] QLineEdit:focus { border:0; background:transparent; color:%7; padding:2px 2px; min-height:18px; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions { border:1px solid transparent; border-radius:2px; padding:1px 5px; min-height:18px; color:%8; background:transparent; }
        QFrame[unifiedSearchBox="true"] QToolButton[searchOptionToggle="true"] { border:1px solid %17; border-radius:2px; padding:1px 6px; min-height:18px; color:%8; background:%4; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions:hover, QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions:open, QFrame[unifiedSearchBox="true"] QToolButton[searchOptionToggle="true"]:hover { background:%5; border-color:%6; color:%7; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions[optionsActive="true"], QFrame[unifiedSearchBox="true"] QToolButton[searchOptionToggle="true"][optionsActive="true"], QFrame[unifiedSearchBox="true"] QToolButton[searchOptionToggle="true"]:checked { background:%21; border-color:%22; color:%23; font-weight:600; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions::menu-indicator, QFrame[unifiedSearchBox="true"] QToolButton[searchOptionToggle="true"]::menu-indicator { image:none; width:0px; height:0px; }
        QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { padding:2px 4px 2px 8px; }
        QAbstractSpinBox QLineEdit, QAbstractSpinBox QLineEdit:focus, QAbstractSpinBox QLineEdit:disabled { border:0; border-radius:0; background:transparent; padding:0; min-height:0; }
        QAbstractSpinBox QLineEdit:disabled { color:%15; }
        QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button, QDateEdit::up-button, QDateEdit::down-button, QTimeEdit::up-button, QTimeEdit::down-button, QDateTimeEdit::up-button, QDateTimeEdit::down-button { subcontrol-origin:border; width:20px; border:0; background:transparent; }
        QSpinBox::up-button, QDoubleSpinBox::up-button, QDateEdit::up-button, QTimeEdit::up-button, QDateTimeEdit::up-button { subcontrol-position:top right; }
        QSpinBox::down-button, QDoubleSpinBox::down-button, QDateEdit::down-button, QTimeEdit::down-button, QDateTimeEdit::down-button { subcontrol-position:bottom right; }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, QDateEdit::up-arrow, QTimeEdit::up-arrow, QDateTimeEdit::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, QDateEdit::down-arrow, QTimeEdit::down-arrow, QDateTimeEdit::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
        QComboBox { combobox-popup:0; border-radius:3px; padding-right:4px; }
        QComboBox:editable { padding:2px 0px 2px 7px; }
        QComboBox QLineEdit, QComboBox QLineEdit:focus, QComboBox QLineEdit:disabled { border:0; border-radius:0; background:transparent; padding:0; min-height:0; }
        QComboBox QLineEdit:disabled { color:%15; }
        QLineEdit QToolButton, QLineEdit QToolButton:hover, QLineEdit QToolButton:pressed { padding:0; border:0; border-radius:0; background:transparent; }
        QComboBox::drop-down { subcontrol-origin:border; subcontrol-position:top right; border:0; width:22px; background:transparent; }
        QComboBox::down-arrow { image:none; width:0; height:0; }
        QComboBox QAbstractItemView { background:%3; color:%7; border:1px solid %6; selection-background-color:%13; selection-color:%20; }
        QCheckBox, QRadioButton { spacing:6px; color:%7; }
        QCheckBox:disabled, QRadioButton:disabled { color:%15; }
        QCheckBox::indicator { width:12px; height:12px; border:1px solid %9; border-radius:2px; background:%3; }
        QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color:%12; background:%5; }
        QCheckBox::indicator:checked { background:%10; border-color:%10; image:url(:/connection/icons/check.png); }
        QCheckBox::indicator:checked:hover { background:%11; border-color:%11; }
        QCheckBox::indicator:disabled { background:%16; border-color:%6; }
        QCheckBox::indicator:checked:disabled { background:%18; border-color:%18; image:url(:/connection/icons/check.png); }
        QTableView::indicator, QTableWidget::indicator, QTreeView::indicator, QTreeWidget::indicator, QListView::indicator, QListWidget::indicator { width:12px; height:12px; border:1px solid %9; border-radius:2px; background:%3; }
        QTableView::indicator:hover, QTableWidget::indicator:hover, QTreeView::indicator:hover, QTreeWidget::indicator:hover, QListView::indicator:hover, QListWidget::indicator:hover { border-color:%12; background:%5; }
        QTableView::indicator:checked, QTableWidget::indicator:checked, QTreeView::indicator:checked, QTreeWidget::indicator:checked, QListView::indicator:checked, QListWidget::indicator:checked { background:%10; border-color:%10; image:url(:/connection/icons/check.png); }
        QTableView::indicator:checked:hover, QTableWidget::indicator:checked:hover, QTreeView::indicator:checked:hover, QTreeWidget::indicator:checked:hover, QListView::indicator:checked:hover, QListWidget::indicator:checked:hover { background:%11; border-color:%11; }
        QTableView::indicator:disabled, QTableWidget::indicator:disabled, QTreeView::indicator:disabled, QTreeWidget::indicator:disabled, QListView::indicator:disabled, QListWidget::indicator:disabled { background:%16; border-color:%6; }
        QTableView::indicator:checked:disabled, QTableWidget::indicator:checked:disabled, QTreeView::indicator:checked:disabled, QTreeWidget::indicator:checked:disabled, QListView::indicator:checked:disabled, QListWidget::indicator:checked:disabled { background:%18; border-color:%18; image:url(:/connection/icons/check.png); }
        QRadioButton::indicator { width:12px; height:12px; border:1px solid %9; border-radius:7px; background:%3; } /* radius-allow: radio circle */
        QRadioButton::indicator:hover, QRadioButton::indicator:focus { border-color:%12; background:%5; }
        QRadioButton::indicator:checked { width:6px; height:6px; border:4px solid %10; border-radius:7px; background:%3; } /* radius-allow: radio circle */
        QRadioButton::indicator:disabled { background:%16; border-color:%6; }
        QRadioButton::indicator:checked:disabled { width:6px; height:6px; border:4px solid %18; border-radius:7px; background:%16; } /* radius-allow: radio circle */
        )") + QStringLiteral(R"(
        QGroupBox { border:1px solid %17; border-radius:3px; margin-top:8px; padding-top:10px; color:%8; }
        QGroupBox::title { subcontrol-origin:margin; left:10px; padding:0 4px; }
        QTreeView, QTreeWidget, QListWidget, QListView { border:0; background:%4; alternate-background-color:%3; color:%7; outline:0; }
        QTreeWidget#connectionTree, QTreeWidget#cachedNavigationResults { padding:0px; }
        QTreeView::item, QTreeWidget::item { padding:3px 6px; border-radius:0px; }
        QListWidget::item, QListView::item { padding:4px 6px; border-radius:2px; }
        QTreeWidget#connectionTree::item, QTreeWidget#cachedNavigationResults::item { padding:2px 6px 2px 4px; border-radius:0px; }
        QTreeWidget#scriptRepoTree { padding:2px 0px; }
        QTreeWidget#scriptRepoTree::item { padding:1px 6px 1px 2px; min-height:20px; border-radius:0px; }
        QTreeView::item:selected, QTreeView::item:selected:!active, QTreeWidget::item:selected, QTreeWidget::item:selected:!active, QListWidget::item:selected, QListWidget::item:selected:!active, QListView::item:selected, QListView::item:selected:!active { background:%13; color:%20; }
        QTreeView::item:hover:!selected, QTreeWidget::item:hover:!selected, QListWidget::item:hover:!selected, QListView::item:hover:!selected { background:%5; }
        QListWidget[categoryList="true"] { border:1px solid %6; background:%4; color:%7; }
        QListWidget[categoryList="true"]::item { padding:12px 10px; }
        QListWidget[categoryList="true"]::item:selected { background:%13; color:%20; }
        QTabWidget::tab-bar { alignment:left; }
        QToolButton#closeWorkspaceTab { font-size:%40px; min-width:14px; border-radius:2px; padding:0px; margin:0px; }
        QToolButton#closeWorkspaceTab:hover { background:%5; border-color:transparent; }
        QToolButton#closeAllConnectionsButton, QToolButton#collapseNavigation { padding:3px; min-width:22px; min-height:22px; }
        QWidget#globalToolbar { background:%14; border-bottom:1px solid %28; }
        QWidget[compactToolbar="true"] QToolButton, QWidget[compactToolbar="true"] QPushButton { padding:3px 5px; }
        QWidget#globalToolbar QToolButton { border-radius:3px; min-width:36px; padding:4px 6px; }
        QWidget#globalToolbar QToolButton:hover { background:%5; border-color:transparent; }
        QWidget#globalToolbar QToolButton[categorySelected="true"], QWidget#globalToolbar QToolButton[categorySelected="true"]:hover { background:%13; border-color:transparent; color:%20; }
        QToolButton[toolbarMenu="true"] { border-radius:3px; padding-left:8px; padding-right:22px; }
        QWidget[compactToolbar="true"] QToolButton[toolbarMenu="true"] { padding-left:6px; padding-right:22px; }
        QWidget#globalToolbar QToolButton[toolbarMenu="true"] { padding-right:18px; }
        QToolButton[toolbarMenu="true"]:pressed, QToolButton[toolbarMenu="true"]:open { background:%21; border-color:%22; }
        QToolButton::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:5px; }
        QToolButton[toolbarMenu="true"]::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:6px; }
        QToolButton#openModels::menu-indicator { subcontrol-position:right bottom; right:8px; bottom:6px; }
        QToolButton#queryToolbarMore { background:%2; border:1px solid %6; }
        QToolButton#queryToolbarMore:hover, QToolButton#queryToolbarMore:open { background:%5; border-color:%22; }
        QWidget#queryToolbar QToolButton { padding:2px 8px 3px 8px; border-radius:3px; }
        QWidget#queryToolbar QToolButton[toolbarMenu="true"] { padding:2px 22px 3px 9px; border-radius:3px; }
        QWidget#queryToolbar QToolButton#queryToolbarMore { padding:2px 22px 3px 10px; }
        QWidget#queryToolbar QToolButton#runQuery { padding:2px 10px 3px 10px; border-radius:3px; }
        QWidget#queryToolbar QComboBox { padding:3px 4px 3px 7px; min-height:18px; }
        QWidget#queryToolbar QComboBox:editable { padding:3px 0px 3px 7px; }
        QWidget#queryToolbar QComboBox#queryDatabase:editable, QWidget#queryToolbar QComboBox#querySchema:editable { padding:3px 0px 3px 2px; }
        QWidget#queryViewToolbar QToolButton:checked { background:%21; border-color:%22; color:%23; font-weight:600; }
        QWidget#queryViewToolbar QToolButton[iconOnly="true"] { padding:3px 5px; }
        QWidget#resultHeader QToolButton:checked, QWidget#dataToolbar QToolButton:checked { background:%21; border-color:%22; color:%23; font-weight:600; }
        QToolButton[primary="true"] { background:%10; border-color:%10; color:white; }
        QToolButton[primary="true"]:hover { background:%11; border-color:%11; }
        QToolButton#runQuery:pressed, QToolButton[primary="true"]:pressed, QPushButton[primary="true"]:pressed, QDialog QPushButton[primary="true"]:pressed { background:%11; border-color:%12; }
        QToolButton[primary="true"]:disabled { background:%18; border-color:%18; color:%19; }
        QDialog QPushButton, QDialogButtonBox QPushButton { background:%3; border:1px solid %6; border-radius:3px; min-height:20px; padding:3px 10px; color:%7; }
        QDialog QPushButton:hover, QDialogButtonBox QPushButton:hover { background:%5; border-color:%12; }
        QDialog QPushButton:pressed, QDialogButtonBox QPushButton:pressed { background:%29; }
        QDialog QPushButton:focus, QDialogButtonBox QPushButton:focus { border-color:%12; }
        QDialog QPushButton:disabled, QDialogButtonBox QPushButton:disabled { background:%16; border-color:%17; color:%15; }
        QPushButton[primary="true"], QDialog QPushButton[primary="true"] { background:%10; border-color:%10; color:white; }
        QPushButton[primary="true"]:hover, QDialog QPushButton[primary="true"]:hover { background:%11; border-color:%11; }
        QPushButton[primary="true"]:disabled, QDialog QPushButton[primary="true"]:disabled { background:%18; border-color:%18; color:%19; }
        QDialog QPushButton[destructive="true"], QPushButton[destructive="true"] { background:%24; border-color:%24; color:white; }
        QDialog QPushButton[destructive="true"]:hover, QPushButton[destructive="true"]:hover { background:%25; border-color:%25; }
        QPushButton[destructive="true"]:pressed, QDialog QPushButton[destructive="true"]:pressed { background:%25; border-color:%25; }
        QDialog QPushButton[destructive="true"]:disabled, QPushButton[destructive="true"]:disabled { background:%16; border-color:%17; color:%15; }
        QDialog QListWidget, QDialog QListView, QDialog QTreeView, QDialog QTreeWidget, QDialog QTableView, QDialog QTableWidget { background:%3; alternate-background-color:%2; color:%7; border:1px solid %17; border-radius:3px; outline:0; }
        QDialog QListWidget::item, QDialog QListView::item { padding:4px 6px; border-radius:2px; }
        QDialog QTreeView::item, QDialog QTreeWidget::item { padding:3px 6px; border-radius:0px; }
        QDialog QListWidget::item:selected, QDialog QListWidget::item:selected:!active, QDialog QListView::item:selected, QDialog QListView::item:selected:!active, QDialog QTreeView::item:selected, QDialog QTreeView::item:selected:!active, QDialog QTreeWidget::item:selected, QDialog QTreeWidget::item:selected:!active { background:%13; color:%20; }
        QDialog QTabWidget::pane { border:1px solid %17; border-radius:3px; background:%3; }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QDateEdit:disabled, QTimeEdit:disabled, QDateTimeEdit:disabled { background:%16; color:%15; }
        %1
        QTabWidget::pane { border:0; background:%3; }
        QTabBar { background:transparent; border:0; }
        QTabBar::tab { background:transparent; color:%8; padding:5px 10px; margin:0px 1px 0px 0px; border:0; border-top-left-radius:0px; border-top-right-radius:0px; border-bottom:2px solid transparent; min-width:52px; }
        QTabBar::tab:hover:!selected { background:%5; color:%7; }
        QTabBar::tab:selected { background:%3; color:%26; font-weight:600; border-bottom:2px solid %27; }
        QTabBar#workspaceTabBar::tab { padding:4px 6px; min-width:52px; }
        QTabBar#workspaceTabBar::tab:selected { padding:4px 6px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab { padding:4px 5px; min-width:24px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab:selected { padding:4px 5px; }
        QToolButton#workspaceNewTab, QToolButton#workspaceTabPicker { padding:2px 4px; }
        QWidget#resultPanelCornerControls { background:transparent; }
        QFrame#resultPanelCornerDivider { background:%17; border:0; }
        QToolButton#toggleMaximizeResultPanel, QToolButton#hideResultPanel { background:transparent; border:1px solid transparent; border-radius:2px; padding:0px; margin:0px; min-width:0px; min-height:0px; }
        QToolButton#toggleMaximizeResultPanel:hover, QToolButton#hideResultPanel:hover { background:%5; border-color:%6; }
        QToolButton#toggleMaximizeResultPanel:checked { background:%13; border-color:%12; }
        )") + QStringLiteral(R"(
        QPlainTextEdit { background:%31; color:%32; border:0; selection-background-color:%33; selection-color:%34; padding:10px 4px; }
        QDialog QPlainTextEdit { background:%2; color:%7; border:1px solid %17; border-radius:3px; padding:8px 10px; }
        QPlainTextEdit[multiLineInput="true"], QDialog QPlainTextEdit[multiLineInput="true"] { background:%3; color:%7; border:1px solid %6; border-radius:3px; padding:5px 7px; }
        QPlainTextEdit[multiLineInput="true"]:focus, QDialog QPlainTextEdit[multiLineInput="true"]:focus { border-color:%12; }
        QPlainTextEdit[sqlTextViewport="true"], QDialog QPlainTextEdit[sqlTextViewport="true"] { background:%31; color:%32; border:0; padding:0; margin:0; }
        QTableView, QTableWidget { background:%3; alternate-background-color:%2; color:%7; border:0; gridline-color:%17; selection-background-color:%33; selection-color:%34; }
        QTableView::item:selected:!active, QTableWidget::item:selected:!active { background:%13; color:%20; }
        QHeaderView { background:%35; color:%8; border:0; }
        QHeaderView::section { background:%35; color:%8; font-weight:600; border:0; border-right:1px solid %17; border-bottom:1px solid %17; padding:5px 8px; }
        QHeaderView::section:horizontal:checked { background:%35; color:%8; font-weight:600; }
        QHeaderView::section:vertical:checked { background:%33; color:%34; font-weight:600; }
        QTableView QTableCornerButton::section, QTableWidget QTableCornerButton::section { background:%35; border:0; border-right:1px solid %17; border-bottom:1px solid %17; }
        QAbstractScrollArea::corner { background:transparent; border:0; }
        QToolTip { background:%3; color:%7; border:1px solid %6; padding:4px 8px; border-radius:3px; }
        QSplitter::handle { background:%17; width:1px; height:1px; }
        QSplitter::handle:horizontal { width:1px; }
        QSplitter::handle:vertical { height:1px; }
        QSplitter::handle:hover { background:%12; }
        QLabel[sqlSeverity="error"] { color:%24; font-weight:600; }
        QLabel[sqlSeverity="warning"] { color:%38; }
        QStatusBar { background:%35; border-top:1px solid %17; color:%8; min-height:24px; }
        QStatusBar::item { border:0; }
        QStatusBar QLabel { background:transparent; color:%8; padding:0 4px; }
        QStatusBar QWidget#statusConnections { background:transparent; }
        QStatusBar QPushButton#taskCenterButton { background:transparent; border:1px solid transparent; border-radius:2px; color:%8; padding:1px 8px; min-height:18px; }
        QStatusBar QPushButton#taskCenterButton:hover { background:%5; border-color:%6; color:%7; }
        QStatusBar QPushButton#taskCenterButton[tasksActive="true"] { background:%21; border-color:%22; color:%23; font-weight:600; }
        QStatusBar QPushButton#taskCenterButton[tasksActive="true"]:hover { background:%13; border-color:%12; color:%23; }
        QLabel#muted { color:%9; }
        QLabel#brand { font-size:%41px; font-weight:600; letter-spacing:-0.2px; }
        QLabel#sectionTitle { font-weight:600; }
        QWidget#appHeader { background:%3; border-bottom:1px solid %17; }
        QWidget#queryViewToolbar, QWidget#objectsToolbar, QWidget#queryToolbar, QWidget#tableToolbar, QWidget#dataToolbar, QWidget#dataFilterToolbar, QWidget#erToolbar, QWidget#erViewToolbar, QWidget#dictionaryHeader { background:%35; border-bottom:1px solid %17; }
        QWidget#resultHeader, QWidget#queryResultEditToolbar, QWidget#queryResultFilterBar { background:%3; border-bottom:1px solid %17; }
        QWidget#dataFooter, QWidget#dictionaryFooter, QWidget#dictionaryZoomBar, QWidget#queryResultFooter { background:%35; border-top:1px solid %17; }
        QWidget#queryResultStatusStrip { background:%4; border-top:1px solid %17; }
        QLabel#querySelectionSummary, QLabel#queryFilteredResultCount, QLabel#queryResultEditStatus, QLabel#queryResultRowCount, QLabel#queryResultPageProgress { color:%9; background:transparent; }
        QLabel#erStatus { background:%35; border-top:1px solid %17; color:%9; }
        QToolButton[dictionaryThemeTile="true"] { background:%3; border:1px solid %6; border-radius:3px; padding:10px; color:%7; }
        QToolButton[dictionaryThemeTile="true"]:hover { background:%5; border-color:%12; }
        QToolButton[dictionaryThemeTile="true"]:checked { background:%13; border:2px solid %10; color:%27; }
        QLabel#dataTransactionStatus { background:%4; color:%9; border-top:1px solid %17; padding:4px 10px; }
        QWidget#snippetMetadata { background:%2; border-bottom:1px solid %17; }
        QWidget#snippetEditorToolbar { background:%35; border-bottom:1px solid %17; }
        QWidget#snippetDatabaseScope { background:%30; border:1px solid %6; border-radius:2px; }
        QLabel#snippetFieldLabel { font-weight:600; color:%8; }
        QLabel#snippetEditorHint { color:%9; border-bottom:1px solid %17; }
        QWidget#snippetEditorToolbar QToolButton:checked { background:%21; border-color:%22; color:%23; }
        QFrame#objectBrowserDetails, QWidget#dictionaryInspector { background:%4; border-left:1px solid %17; }
        QWidget#sqlBreadcrumbsBar { background:%4; border-top:1px solid %17; }
        QWidget#sqlBreadcrumbsBar QToolButton { background:transparent; border:1px solid transparent; border-radius:2px; padding:1px 5px; color:%8; }
        QWidget#sqlBreadcrumbsBar QToolButton[breadcrumbLeaf="true"] { color:%7; font-weight:500; }
        QWidget#sqlBreadcrumbsBar QToolButton:hover { background:%5; color:%7; }
        QWidget#sqlBreadcrumbsBar QLabel { background:transparent; color:%9; }
        QWidget#sqlOutline QToolButton { padding:2px; border-radius:2px; }
        QFrame#transferStepperCard QToolButton { padding:3px 10px; min-height:18px; border-radius:3px; font-weight:500; color:%7; }
        QFrame#transferStepperCard QToolButton:hover { background:%5; color:%7; }
        QFrame#transferStepperCard QToolButton:checked { background:%10; border-color:%10; color:white; font-weight:600; }
        QFrame#transferStepperCard QToolButton:checked:hover { background:%11; border-color:%11; color:white; }
        QFrame#transferStepperCard QToolButton:checked:disabled { background:%18; border-color:%18; color:%19; }
        QLabel#objectInspectorName { font-size:%40px; font-weight:650; color:%7; }
        QLabel#objectInspectorScope, QLabel#objectDefinitionStatus, QLabel#objectPropertyKey { color:%8; }
        QLabel#objectPropertySection { font-weight:650; color:%26; padding-top:6px; }
        QScrollBar:vertical { width:6px; background:transparent; border:0; margin:0px; }
        QScrollBar::handle:vertical { background:%37; min-height:28px; border-radius:3px; margin:0px; }
        QScrollBar::handle:vertical:hover { background:%9; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; width:0; background:transparent; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background:transparent; }
        QScrollBar:horizontal { height:6px; background:transparent; border:0; margin:0px; }
        QScrollBar::handle:horizontal { background:%37; min-width:28px; border-radius:3px; margin:0px; }
        QScrollBar::handle:horizontal:hover { background:%9; }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width:0; height:0; background:transparent; }
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background:transparent; }
    )")).arg(menuCss, c.bgCanvas, c.bgSurface, c.bgSubtle, c.bgHover, c.border,
                                      c.textPrimary, c.textSecondary, c.textMuted, c.accent, c.accentHover,
                                      c.borderFocus, c.bgSelected, c.bgToolbar, c.textDisabled, c.bgDisabled,
                                      c.borderSubtle, c.accentDisabledBg, c.accentDisabledFg, c.textSelected,
                                      c.accentSoft, c.accentBorder, c.accentText, c.danger, c.dangerHover,
                                      c.tabSelectedText, c.tabSelectedBorder, c.borderToolbar, c.bgPressed)
                                      .arg(c.tabInactiveBg, ed.background, ed.foreground, ed.selectionBg,
                                           ed.selectionFg, c.bgPanelHeader, c.scrollHandle, c.warning)
                                      .arg(basePx)
                                      .arg(basePx + 3)
                                      .arg(basePx + 6)
                                      .arg(fontCss)
                                      + QStringLiteral(R"(
        QLabel[badgeKind] { background:%1; color:%2; border:1px solid %3; border-radius:2px; padding:1px 6px; font-size:11px; font-weight:600; }
        QLabel[badgeKind="prod"], QLabel[badgeKind="danger"] { background:%4; color:%5; border-color:%5; }
        QLabel[badgeKind="staging"] { background:%6; color:%7; border-color:%7; }
        QLabel[badgeKind="test"], QLabel[badgeKind="warning"] { background:%8; color:%9; border-color:%9; }
        QLabel[badgeKind="dev"], QLabel[badgeKind="success"] { background:%10; color:%11; border-color:%11; }
    )").arg(c.bgSubtle, c.textSecondary, c.border, c.badgeProdBg, c.badgeProdFg, c.badgeStagingBg,
            c.badgeStagingFg, c.badgeTestBg, c.badgeTestFg, c.badgeDevBg, c.badgeDevFg)
        + QStringLiteral(R"(
        QLabel[statusTone="error"] { color:%1; }
        QLabel[statusTone="warning"] { color:%2; }
        QLabel[statusTone="success"] { color:%3; }
        QLabel[statusTone="info"] { color:%4; }
        QLabel[statusTone="muted"] { color:%5; }
    )").arg(c.danger, c.warning, c.success, c.accent, c.textMuted)
        + QStringLiteral(R"(
        QFrame#accountBannerRow { background:transparent; border:1px solid transparent; border-radius:3px; }
        QFrame#accountBannerRow QLabel { color:%1; background:transparent; border:0; }
        QFrame#accountBannerRow[accountBannerTone="error"] { background:%2; border-color:%3; }
        QFrame#accountBannerRow[accountBannerTone="error"] QLabel { color:%4; font-weight:600; }
        QFrame#accountBannerRow[accountBannerTone="warning"] { background:%5; border-color:%6; }
        QFrame#accountBannerRow[accountBannerTone="warning"] QLabel { color:%7; font-weight:500; }
    )").arg(c.textMuted, c.badgeProdBg, c.danger, c.badgeProdFg, c.badgeTestBg, c.warning, c.badgeTestFg)
        + QStringLiteral(R"(
        QFrame#inlineFindBar, QFrame#sqlFindBar, QFrame#queryMessagesFindBar { background:%1; border:1px solid %2; border-radius:3px; }
        QFrame#inlineFindInputBox { background:%3; border:1px solid %2; border-radius:2px; }
        QFrame#inlineFindInputBox[focused="true"] { border-color:%4; }
        QFrame#inlineFindInputBox QLineEdit { background:transparent; border:0; color:%5; padding:0; }
        QFrame#inlineFindBar QLineEdit#sqlReplaceText, QFrame#sqlFindBar QLineEdit#sqlReplaceText { background:%3; border:1px solid %2; border-radius:2px; color:%5; padding:1px 6px; }
        QFrame#inlineFindBar QLineEdit#sqlReplaceText:focus, QFrame#sqlFindBar QLineEdit#sqlReplaceText:focus { border-color:%4; }
        QFrame#inlineFindBar QToolButton, QFrame#sqlFindBar QToolButton, QFrame#queryMessagesFindBar QToolButton { background:transparent; border:1px solid transparent; border-radius:2px; color:%6; padding:0 6px; }
        QFrame#inlineFindBar QToolButton[inlineIconOnly="true"], QFrame#sqlFindBar QToolButton[inlineIconOnly="true"], QFrame#queryMessagesFindBar QToolButton[inlineIconOnly="true"] { padding:0; }
        QFrame#inlineFindBar QToolButton:hover, QFrame#sqlFindBar QToolButton:hover, QFrame#queryMessagesFindBar QToolButton:hover { background:%7; color:%5; }
        QFrame#inlineFindBar QToolButton:checked, QFrame#sqlFindBar QToolButton:checked, QFrame#queryMessagesFindBar QToolButton:checked { background:%8; border-color:%9; color:%10; font-weight:600; }
        QLabel#sqlFindStatus { color:%11; background:transparent; padding:0 2px; }
        QLabel#sqlFindStatus[findStatusKind="none"], QLabel#sqlFindStatus[findStatusKind="error"] { color:%12; }
        QWidget#queryMessagesToolbar { background:%13; border-bottom:1px solid %14; }
        QWidget#queryMessagesToolbar QToolButton { background:transparent; border:1px solid transparent; border-radius:2px; color:%6; padding:2px 8px; min-height:18px; }
        QWidget#queryMessagesToolbar QToolButton[iconOnly="true"] { padding:0px; min-height:0px; border-radius:2px; }
        QWidget#queryMessagesToolbar QToolButton:hover { background:%7; color:%5; }
        QWidget#queryMessagesToolbar QToolButton[filterTone="all"]:checked { background:%8; border-color:%9; color:%10; font-weight:600; }
        QWidget#queryMessagesToolbar QToolButton[filterTone="success"]:checked { background:%15; border-color:%16; color:%16; font-weight:600; }
        QWidget#queryMessagesToolbar QToolButton[filterTone="danger"]:checked { background:%17; border-color:%18; color:%18; font-weight:600; }
        QListView#queryMessagesList { background:%3; border:0; outline:0; }
    )").arg(c.bgSurface, c.border, ed.background, c.borderFocus, c.textPrimary, c.textSecondary, c.bgHover,
            c.accentSoft, c.accentBorder, c.accentText, c.textMuted, c.danger, c.bgPanelHeader, c.borderSubtle,
            c.badgeDevBg, c.success, c.badgeProdBg, c.danger)
        + QStringLiteral(R"(
        QDialog[quesailMessageDialog="true"] { color:%1; background:%2; }
        QWidget#messageHeader, QWidget#messageBody { background:%2; }
        QDialog[quesailMessageDialog="true"] QLabel { background:transparent; color:%1; border:0; }
        QLabel#messageTitle { font-size:17px; font-weight:600; color:%1; }
        QLabel#messageDescription, QLabel#messageInformative { font-size:13px; }
        QLabel#messageInformative { color:%3; }
        QLabel#messageDialogCopied { font-size:12px; color:%16; background:transparent; border:0; }
        QScrollArea#messageScroll { background:%2; border:0; }
        QWidget#messageFooter { background:%4; border-top:1px solid %5; }
        QDialog[quesailMessageDialog="true"] QPushButton { background:%2; border:1px solid %6; border-radius:3px;
                      min-height:18px; min-width:56px; padding:3px 10px; color:%1; }
        QDialog[quesailMessageDialog="true"] QPushButton:hover { background:%7; border-color:%8; }
        QDialog[quesailMessageDialog="true"] QPushButton:pressed { background:%9; }
        QDialog[quesailMessageDialog="true"] QPushButton[messagePrimary=true] { background:%10; border-color:%10; color:white; }
        QDialog[quesailMessageDialog="true"] QPushButton[messagePrimary=true]:hover { background:%11; border-color:%11; }
        QDialog[quesailMessageDialog="true"] QPushButton[messageDiscard=true] { color:%12; }
        QDialog[quesailMessageDialog="true"] QPushButton:focus { border:2px solid %8; padding:2px 9px; }
        QDialog[quesailMessageDialog="true"] QPlainTextEdit { background:%13; color:%1; border:1px solid %5; border-radius:3px; selection-background-color:%14; selection-color:%15; }
    )").arg(c.textPrimary, c.bgSurface, c.textSecondary, c.bgPanelHeader, c.borderSubtle,
            c.border, c.bgHover, c.borderFocus, c.bgPressed, c.accent, c.accentHover,
            c.danger, c.bgCanvas, ed.selectionBg, ed.selectionFg, c.accentText)
        + QStringLiteral(R"(
        QWidget#resultSqlOriginBar { background:%1; border-bottom:1px solid %2; }
        QWidget#resultSqlOriginBar QToolButton { background:transparent; border:1px solid transparent; border-radius:2px; color:%8; padding:1px 6px; min-height:18px; }
        QWidget#resultSqlOriginBar QToolButton:hover { background:%6; border-color:%2; color:%7; }
        QWidget#resultSqlOriginBar QToolButton:checked { background:%3; border-color:%4; color:%5; font-weight:600; }
        QToolButton#resultSqlLinePill { background:%3; border:1px solid %4; border-radius:2px; color:%5; padding:1px 6px; font-weight:600; min-height:17px; }
        QToolButton#resultSqlLinePill:hover { background:%6; border-color:%5; color:%5; }
        QToolButton#resultSqlLinePill[sqlOriginStale="true"] { background:%1; border-color:%2; color:%8; font-weight:500; }
    )").arg(c.bgSubtle, c.borderSubtle, c.accentSoft, c.accentBorder, c.accentText,
            c.bgHover, c.textPrimary, c.textSecondary)
        + QStringLiteral(R"(
        QWidget#resultSqlOriginBar QToolButton:hover { border-color:%1; }
        QToolButton#resultSqlLinePill[sqlOriginStale="true"] { border-color:%1; }
        QWidget#resultSqlOriginDrawer { background:%2; border-bottom:1px solid %3; }
        QWidget#detachedWindowHeader, QWidget#dataStagingHeader { background:%4; border-bottom:1px solid %3; }
        QWidget#dataStagingDrawer { background:%5; border-top:1px solid %1; }
        QTabBar#secondaryWorkspaceTabBar::tab { padding:3px 9px; min-width:48px; }
        QLabel#dataSelectionStats, QLabel#querySelectionSummary { background:%4; border:1px solid %3; border-radius:2px; padding:1px 6px; }
        QLabel#dataSelectionStats:hover, QLabel#querySelectionSummary:hover { background:%6; border-color:%1; }
        QDialog QPushButton[localEngineCard="true"] { background:transparent; border:0px; padding:0px; margin:0px; min-height:58px; }
        QDialog QPushButton[localEngineCard="true"]:hover, QDialog QPushButton[localEngineCard="true"]:pressed, QDialog QPushButton[localEngineCard="true"]:focus { background:transparent; border:0px; padding:0px; margin:0px; }
    )").arg(c.border, ed.background, c.borderSubtle, c.bgSubtle, c.bgSurface, c.bgHover)
        + QStringLiteral(R"(
        QWidget#topUtilityToolbar { background:transparent; }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton {
            background:transparent; border:0; border-radius:3px;
            color:%1; min-width:18px; min-height:22px; padding:2px 3px; font-weight:500;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton[utilityExpanded="true"] {
            padding:2px 4px;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton:hover {
            background:%2; border-color:transparent; color:%1;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton:pressed {
            background:%3;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton {
            background:%4; color:%1; border:1px solid %5; border-radius:3px;
            padding:2px 6px; min-width:0px; margin-right:2px; font-weight:600;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton:hover {
            background:%2; color:%1; border-color:%5;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton:pressed {
            background:%3; color:%1; border-color:%5;
        }
    )").arg(c.textPrimary, c.bgHover, c.bgPressed, c.bgSurface, c.border)
        + QStringLiteral(R"(
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton[updateState="available"] {
            background:%1; color:%2; border:1px solid %3;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton[updateState="available"]:hover,
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton[updateState="available"]:pressed {
            background:%4; color:%2; border-color:%3;
        }
        QWidget#globalToolbar QWidget#topUtilityToolbar QToolButton#utilityUpdateButton[updateState="ready"] {
            background:%5; color:%6; border:1px solid %6;
        }
    )").arg(c.accentSoft, c.accentText, c.accentBorder, c.bgSelected, c.badgeDevBg, c.badgeDevFg)
        + QStringLiteral(R"(
        QWidget#scriptRepoDock { background:%1; }
        QWidget#scriptRepoDockHeader { background:%2; border-bottom:1px solid %3; }
        QLabel#scriptRepoDockTitle { color:%4; }
        QToolButton#scriptRepoDockClose { padding:0px; min-width:24px; min-height:24px; border:0; border-radius:2px; background:transparent; }
        QToolButton#scriptRepoDockClose:hover { background:%5; }
    )").arg(c.bgSurface, c.bgPanelHeader, c.borderSubtle, c.textPrimary, c.bgHover);
        assets.pal = buildThemePalette(spec);
        it = cache.insert(cacheKey, std::move(assets));
    }
    QApplication *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    if (app) {
        installSelectableTipLabelsFilter(app);
        if (app->property("_quesailAppliedThemeKey").toString() != cacheKey) {
            app->setProperty("_quesailAppliedThemeKey", cacheKey);
            QFont appFont = app->font();
            const QString preferredFamily = currentUiFontFamily().trimmed();
            if (!preferredFamily.isEmpty()) {
                appFont.setFamily(preferredFamily);
            } else {
#ifdef Q_OS_WIN
                appFont.setFamily(QStringLiteral("Microsoft YaHei UI"));
#elif defined(Q_OS_MACOS)
                appFont.setFamily(QStringLiteral("PingFang SC"));
#else
                appFont.setFamily(QStringLiteral("Noto Sans CJK SC"));
#endif
            }
            appFont.setPixelSize(basePx);
            app->setFont(appFont);
            app->setPalette(it->pal);
            app->setStyleSheet(it->css);
            syncNativeAppAppearance(spec);
        }
    }
    if (widget && widget->property("_quesailAppliedThemeKey").toString() != cacheKey) {
        widget->setProperty("_quesailAppliedThemeKey", cacheKey);
        widget->setProperty("quesailThemeId", spec.id);
        widget->setPalette(it->pal);
        if (!app)
            widget->setStyleSheet(it->css);
    }
    if (widget) {
        syncNativeWindowTitleBar(widget->window(), spec);
    }
}

void applyTheme(QWidget *widget, ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark) {
        applyTheme(widget, active);
        return;
    }
    applyTheme(widget, quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

void applyTheme(QWidget *widget) {
    applyTheme(widget, activeThemeSpec());
}

QFont adjustedFont(QFont base, qreal delta, qreal minSize) {
    const qreal floorSize = std::max<qreal>(1.0, minSize);
    if (base.pixelSize() > 0) {
        base.setPixelSize(std::max(1, qRound(std::max(floorSize, static_cast<qreal>(base.pixelSize()) + delta))));
    } else if (base.pointSizeF() > 0.0) {
        base.setPointSizeF(std::max(floorSize, base.pointSizeF() + delta)); // theme-allow: guarded by pointSizeF() > 0
    } else {
        base.setPixelSize(std::max(1, qRound(std::max(floorSize, static_cast<qreal>(currentUiFontSizePx()) + delta))));
    }
    return base;
}

void applyRelativeFont(QWidget *widget, int deltaPx, bool bold, int minPx) {
    if (!widget)
        return;
    widget->setProperty("quesailRelativeFont", true);
    const QPointer<QWidget> target(widget);
    bindThemeRefresh(widget, [target, deltaPx, bold, minPx]() {
        if (target.isNull())
            return;
        const int px = std::max(std::max(1, minPx), currentUiFontSizePx() + deltaPx);
        target->setStyleSheet(
            bold ? QStringLiteral("QWidget[quesailRelativeFont=\"true\"] { font-size:%1px;font-weight:700; }").arg(px)
                 : QStringLiteral("QWidget[quesailRelativeFont=\"true\"] { font-size:%1px; }").arg(px));
        target->ensurePolished();
    });
}

void TextInput::setLeadingIconFlag(bool hasLeading) {
    if (property("hasLeadingIcon").toBool() == hasLeading)
        return;
    setProperty("hasLeadingIcon", hasLeading);
    if (QStyle *s = style()) {
        s->unpolish(this);
        s->polish(this);
    }
}

void TextInput::addAction(QAction *action, ActionPosition position) {
    QLineEdit::addAction(action, position);
    if (position == QLineEdit::LeadingPosition)
        setLeadingIconFlag(true);
}

QAction *TextInput::addAction(const QIcon &icon, ActionPosition position) {
    QAction *action = QLineEdit::addAction(icon, position);
    if (position == QLineEdit::LeadingPosition)
        setLeadingIconFlag(true);
    return action;
}

void TextInput::resizeEvent(QResizeEvent *event) {
    QLineEdit::resizeEvent(event);
    if (property("hasLeadingIcon").toBool() || width() <= 48)
        return;
    const auto buttons = findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly);
    for (const QToolButton *btn : buttons) {
        if (btn && btn->width() > 0 && (btn->x() + btn->width() / 2) < width() / 2) {
            setLeadingIconFlag(true);
            break;
        }
    }
}

} // namespace quesail::ui
