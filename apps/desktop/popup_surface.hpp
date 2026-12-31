#pragma once

#include "quesail/ui_theme.hpp"
#include <QAbstractItemView>
#include <QEvent>
#include <QFrame>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

namespace quesail::ui {

inline constexpr int popupCornerRadius = 4;

inline QString popupFillColor() { return quesail::activeThemeSpec().colors.bgSurface; }
inline QString popupBorderColor() { return quesail::activeThemeSpec().colors.border; }

// 准备弹出窗口（popup）的辅助函数，把一个普通 QWidget 配置成适合作为自定义弹出窗口使用的状态
inline void preparePopupWindow(QWidget &widget) {
    // macOS can add a rectangular outline with its window shadow. The popup
    // draws its own edge, and the window only supplies transparent corners.
    const Qt::WindowFlags required = Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint;
    if ((widget.windowFlags() & required) != required)
        widget.setWindowFlags(widget.windowFlags() | required);

    if (!widget.testAttribute(Qt::WA_TranslucentBackground))
        widget.setAttribute(Qt::WA_TranslucentBackground);
    if (widget.autoFillBackground())
        widget.setAutoFillBackground(false);
    if (!qFuzzyCompare(widget.windowOpacity(), 1.0))
        widget.setWindowOpacity(1.0);
}

inline QColor parseThemeColor(const QString &value, const QColor &fallback) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty())
        return fallback;
    const QColor direct(trimmed);
    if (direct.isValid())
        return direct;
    static const QRegularExpression rgbaRe(
        QStringLiteral("^rgba?\\(\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})(?:\\s*,\\s*([0-9]*\\.?[0-9]+))?\\s*\\)$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = rgbaRe.match(trimmed);
    if (m.hasMatch()) {
        const int r = qBound(0, m.captured(1).toInt(), 255);
        const int g = qBound(0, m.captured(2).toInt(), 255);
        const int b = qBound(0, m.captured(3).toInt(), 255);
        int a = 255;
        if (!m.captured(4).isEmpty()) {
            bool ok = false;
            const double af = m.captured(4).toDouble(&ok);
            if (ok)
                a = qBound(0, qRound(af * 255.0), 255);
        }
        return QColor(r, g, b, a);
    }
    return fallback;
}

inline void paintPopupSurface(QWidget &widget, const QString &fillOverride = {}) {
    QPainter painter(&widget);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(widget.rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor surfaceFallback = parseThemeColor(popupFillColor(), Qt::white);
    QColor fill = parseThemeColor(fillOverride.isEmpty() ? popupFillColor() : fillOverride, surfaceFallback);
    fill.setAlpha(255);
    painter.setPen(parseThemeColor(popupBorderColor(), Qt::gray));
    painter.setBrush(fill);
    painter.drawRoundedRect(
        QRectF(widget.rect()).adjusted(0.5, 0.5, -0.5, -0.5), popupCornerRadius,
        popupCornerRadius);
}

class PopupSurface : public QFrame {
  public:
    explicit PopupSurface(QWidget *parent, Qt::WindowFlags flags = Qt::Popup)
        : QFrame(parent, flags) {
        preparePopupWindow(*this);
    }

  protected:
    void paintEvent(QPaintEvent *) override { paintPopupSurface(*this); }
};

inline QString popupSurfaceStyle() {
    return QStringLiteral(
               "background:%1; border:1px solid %2; border-radius:%3px;")
        .arg(popupFillColor(), popupBorderColor())
        .arg(popupCornerRadius);
}

class PopupListSurface final : public QObject {
  public:
    explicit PopupListSurface(QAbstractItemView &view) : QObject(&view) {
        view.installEventFilter(this);
    }

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() != QEvent::Paint)
            return false;
        // This paints the popup window. The list viewport paints the rows
        // separately.
        paintPopupSurface(*static_cast<QWidget *>(watched));
        return true;
    }
};

inline void stylePopupList(QAbstractItemView &view) {
    if (view.property("_quesailPopupListStyled").toBool())
        return;
    view.setProperty("_quesailPopupListStyled", true);
    preparePopupWindow(view);
    view.setStyleSheet("QAbstractItemView { border:1px solid transparent; "
                       "padding:3px; outline:0; "
                       "background:transparent; }");
    new PopupListSurface(view);
}

void syncNativeWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec);
void configureMacPopupWindow(QWidget *window, bool visible);
void releaseMacWindowSurfaces(QWidget *window);

// 这段代码是一个 Qt 事件过滤器，核心作用是：在 QMenu 即将被"打磨"（Polish）完成、准备显示之前，
// 拦截它并调用 preparePopupWindow() 对菜单的弹出窗口做统一定制
// 它是一个全局的、对所有 QMenu（含 Qt 内置菜单）生效的弹出窗口预处理钩子，
// 利用 Polish 时机在菜单显示前统一做窗口级定制，解决了"Qt 内部菜单无法在创建处定制"的问题。
// 常见用途包括：统一菜单圆角/阴影/透明度、设置弹出窗口类型以适配 Wayland/X11、修复多屏 DPI 下菜单位置错位等。
// 具体做什么，取决于 preparePopupWindow() 的实现。
class MenuPopupStyle final : public QObject {
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        // Includes menus created by Qt, such as submenus and line edit menus.
        const auto type = event->type();
        if (type == QEvent::Polish) {
            if (auto *menu = qobject_cast<QMenu *>(watched)) {
                preparePopupWindow(*menu);
            } else if (auto *w = qobject_cast<QWidget *>(watched); w && w->isWindow()) {
                if (w->windowType() == Qt::ToolTip &&
                    (w->inherits("QTipLabel") || w->inherits("QLabel"))) {
                    preparePopupWindow(*w);
                } else if (auto *view = qobject_cast<QAbstractItemView *>(w);
                           view && view->windowType() == Qt::Popup &&
                           !view->property("_quesailPopupListStyled").toBool()) {
                    stylePopupList(*view);
                }
            }
        } else if (type == QEvent::Show || type == QEvent::WinIdChange) {
            if (auto *w = qobject_cast<QWidget *>(watched); w && w->isWindow()) {
                const bool isMenu = qobject_cast<QMenu *>(w) != nullptr;
                const Qt::WindowType wt = w->windowType();
                if (wt == Qt::Popup || wt == Qt::ToolTip || isMenu)
                    configureMacPopupWindow(w, w->isVisible());
                if (!isMenu) {
                    if (type == QEvent::Show && wt == Qt::ToolTip && w->inherits("QTipLabel")) {
                        if (!qFuzzyCompare(w->windowOpacity(), 1.0))
                            w->setWindowOpacity(1.0);
                    }
                    syncNativeWindowTitleBar(w, quesail::activeThemeSpec());
                }
            }
        } else if (type == QEvent::Hide) {
            if (auto *w = qobject_cast<QWidget *>(watched);
                w && w->isWindow() &&
                (w->windowType() == Qt::Popup || w->windowType() == Qt::ToolTip ||
                 w->windowType() == Qt::Dialog || w->windowType() == Qt::Sheet ||
                 qobject_cast<QMenu *>(w))) {
                if (w->windowType() == Qt::Popup || w->windowType() == Qt::ToolTip ||
                    qobject_cast<QMenu *>(w)) {
                    configureMacPopupWindow(w, false);
                }
                QPointer<QWidget> safe(w);
                QTimer::singleShot(0, w, [safe] {
                    if (safe && !safe->isVisible())
                        releaseMacWindowSurfaces(safe);
                });
            }
        }
        return false;
    }
};

} // namespace quesail::ui
