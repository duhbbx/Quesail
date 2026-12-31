#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include "quesail/memory_diagnostics.hpp"
#include "theme_style.hpp"
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QMenu>
#include <QPixmapCache>
#include <QPointer>
#include <QScopeGuard>
#include <QWidget>

namespace quesail::ui {
namespace {
bool syncNativeMouseButtonsImpl(QWidget* anchor, bool flushEvents);

bool hasStaleNativeButtons(NSUInteger osButtons) {
    const Qt::MouseButtons qtButtons = QGuiApplication::mouseButtons();
    if (qtButtons == Qt::NoButton)
        return false;
    return (qtButtons.testFlag(Qt::RightButton) && !(osButtons & (1u << 1))) ||
           (qtButtons.testFlag(Qt::LeftButton) && !(osButtons & (1u << 0))) ||
           (qtButtons.testFlag(Qt::MiddleButton) && !(osButtons & (1u << 2)));
}

NSEvent* syntheticMouseEvent(NSEventType type, NSPoint windowPoint, NSWindow* window, NSInteger buttonNumber = 0) {
    return [NSEvent mouseEventWithType:type
                              location:windowPoint
                         modifierFlags:[NSEvent modifierFlags]
                             timestamp:[[NSProcessInfo processInfo] systemUptime]
                          windowNumber:window ? [window windowNumber] : 0
                               context:nil
                           eventNumber:0
                            clickCount:1
                              pressure:(type == NSEventTypeRightMouseDown || type == NSEventTypeLeftMouseDown ||
                                        type == NSEventTypeOtherMouseDown) ? 1.0f : 0.0f];
    (void)buttonNumber;
}

bool dispatchStaleReleases(NSView* view) {
    if (!view || ![view window])
        return false;
    bool dispatched = false;
    const NSPoint offBounds = NSMakePoint(-10000.0, -10000.0);
    const NSUInteger osButtons = [NSEvent pressedMouseButtons];
    const Qt::MouseButtons qtButtons = QGuiApplication::mouseButtons();
    if (qtButtons.testFlag(Qt::RightButton) && !(osButtons & (1u << 1)) &&
        [view respondsToSelector:@selector(rightMouseUp:)]) {
        [view rightMouseUp:syntheticMouseEvent(NSEventTypeRightMouseUp, offBounds, [view window])];
        dispatched = true;
    }
    if (QGuiApplication::mouseButtons().testFlag(Qt::LeftButton) && !(osButtons & (1u << 0)) &&
        [view respondsToSelector:@selector(mouseUp:)]) {
        [view mouseUp:syntheticMouseEvent(NSEventTypeLeftMouseUp, offBounds, [view window])];
        dispatched = true;
    }
    if (QGuiApplication::mouseButtons().testFlag(Qt::MiddleButton) && !(osButtons & (1u << 2)) &&
        [view respondsToSelector:@selector(otherMouseUp:)]) {
        [view otherMouseUp:syntheticMouseEvent(NSEventTypeOtherMouseUp, offBounds, [view window])];
        dispatched = true;
    }
    return dispatched;
}

class NativeMouseSyncFilter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (QGuiApplication::mouseButtons() == Qt::NoButton)
            return false;
        switch (event->type()) {
        case QEvent::MouseMove:
            return syncNativeMouseButtonsImpl(qobject_cast<QWidget*>(watched), false);
        case QEvent::MouseButtonPress:
        case QEvent::HoverMove:
        case QEvent::Wheel:
        case QEvent::ApplicationActivate:
        case QEvent::WindowActivate:
            (void)syncNativeMouseButtonsImpl(qobject_cast<QWidget*>(watched), false);
            break;
        default:
            break;
        }
        return false;
    }
};
bool syncNativeMouseButtonsImpl(QWidget* anchor, bool flushEvents) {
    static bool syncing = false;
    if (syncing)
        return false;
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return false;
    if (QGuiApplication::mouseButtons() == Qt::NoButton)
        return false;
    syncing = true;
    const auto reset = qScopeGuard([] { syncing = false; });

    bool cleared = false;
    @autoreleasepool {
        if (!hasStaleNativeButtons([NSEvent pressedMouseButtons]))
            return false;

        NSView* targetView = nil;
        if (anchor && anchor->window() && anchor->window()->testAttribute(Qt::WA_WState_Created))
            targetView = reinterpret_cast<NSView*>(anchor->window()->winId());
        else if (QWidget* active = QApplication::activeWindow();
                 active && active->testAttribute(Qt::WA_WState_Created))
            targetView = reinterpret_cast<NSView*>(active->winId());
        else if (NSWindow* keyOrMain = [NSApp keyWindow] ?: [NSApp mainWindow])
            targetView = [keyOrMain contentView];

        const bool dispatchedPrimary = dispatchStaleReleases(targetView);
        cleared |= dispatchedPrimary;
        if (dispatchedPrimary && flushEvents)
            QCoreApplication::processEvents();

        if (hasStaleNativeButtons([NSEvent pressedMouseButtons])) {
            for (NSWindow* window in [NSApp windows]) {
                if (![window isVisible])
                    continue;
                if (dispatchStaleReleases([window contentView])) {
                    cleared = true;
                    if (flushEvents)
                        QCoreApplication::processEvents();
                }
                if (!hasStaleNativeButtons([NSEvent pressedMouseButtons]))
                    break;
            }
        }
    }
    return cleared;
}
} // namespace

void syncNativeMouseButtons(QWidget* anchor, bool flushEvents) {
    (void)syncNativeMouseButtonsImpl(anchor, flushEvents);
}

void installNativeMouseSyncFilter(QCoreApplication* app) {
    if (!app)
        return;
    for (QObject* child : app->children()) {
        if (dynamic_cast<NativeMouseSyncFilter*>(child))
            return;
    }
    auto* filter = new NativeMouseSyncFilter(app);
    app->installEventFilter(filter);
}

void injectNativeRightMouseDownForTest(QWidget* target, const QPoint& localPos) {
    if (!target || !target->window() || QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;
    NSView* view = reinterpret_cast<NSView*>(target->window()->winId());
    if (!view || ![view window])
        return;
    @autoreleasepool {
        const QPoint winPos = target->mapTo(target->window(), localPos);
        const CGFloat y = [view isFlipped] ? winPos.y() : NSHeight([view bounds]) - winPos.y();
        const NSPoint windowPoint = [view convertPoint:NSMakePoint(winPos.x(), y) toView:nil];
        [view rightMouseDown:syntheticMouseEvent(NSEventTypeRightMouseDown, windowPoint, [view window])];
    }
}

void syncMacWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec) {
    if (!window || !window->isWindow() || !window->testAttribute(Qt::WA_WState_Created))
        return;
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;
    const Qt::WindowFlags flags = window->windowFlags();
    const Qt::WindowType type = window->windowType();
    if ((flags & Qt::FramelessWindowHint) || type == Qt::Popup || type == Qt::ToolTip)
        return;

    @autoreleasepool {
        NSView *view = reinterpret_cast<NSView *>(window->winId());
        NSWindow *nsWindow = view ? [view window] : nil;
        if (!nsWindow || !([nsWindow styleMask] & NSWindowStyleMaskTitled))
            return;

        const QColor titleBg(spec.colors.bgToolbar.isEmpty() ? spec.colors.bgSurface : spec.colors.bgToolbar);
        const QString cacheKey = QStringLiteral("%1|%2|%3")
            .arg(QString::number(reinterpret_cast<quintptr>(nsWindow), 16))
            .arg(spec.isDark ? 1 : 0)
            .arg(titleBg.isValid() ? titleBg.name(QColor::HexArgb) : QString{});
        static constexpr char kTitleBarCacheProp[] = "_quesailMacTitleBarKey";
        if (window->property(kTitleBarCacheProp).toString() == cacheKey)
            return;

        NSAppearanceName appearanceName = spec.isDark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua;
        if (![nsWindow.appearance.name isEqualToString:appearanceName])
            [nsWindow setAppearance:[NSAppearance appearanceNamed:appearanceName]];

        if (titleBg.isValid()) {
            const QColor rgb = titleBg.toRgb();
            if (!nsWindow.titlebarAppearsTransparent)
                nsWindow.titlebarAppearsTransparent = YES;
            nsWindow.backgroundColor = [NSColor colorWithSRGBRed:rgb.redF()
                                                            green:rgb.greenF()
                                                             blue:rgb.blueF()
                                                            alpha:1.0];
        }
        window->setProperty(kTitleBarCacheProp, cacheKey);
    }
}

void syncMacAppAppearance(const quesail::ThemeSpec &spec) {
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;
    @autoreleasepool {
        NSAppearanceName appearanceName = spec.isDark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua;
        if (![NSApp.appearance.name isEqualToString:appearanceName])
            [NSApp setAppearance:[NSAppearance appearanceNamed:appearanceName]];
        for (QWidget *top : QApplication::topLevelWidgets())
            syncMacWindowTitleBar(top, spec);
    }
}

void configureMacPopupWindow(QWidget *window, bool visible) {
    if (!window || !window->isWindow() || !window->testAttribute(Qt::WA_WState_Created))
        return;
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;
    const Qt::WindowType type = window->windowType();
    const bool isPopupLike =
        (type == Qt::Popup || type == Qt::ToolTip || qobject_cast<QMenu *>(window) != nullptr);
    if (!isPopupLike)
        return;

    @autoreleasepool {
        NSView *view = reinterpret_cast<NSView *>(window->winId());
        NSWindow *nsWindow = view ? [view window] : nil;
        if (!nsWindow)
            return;
        if ([nsWindow animationBehavior] != NSWindowAnimationBehaviorNone)
            [nsWindow setAnimationBehavior:NSWindowAnimationBehaviorNone];
        const bool wantIgnoreMouse = !visible || window->testAttribute(Qt::WA_TransparentForMouseEvents);
        const BOOL targetIgnore = wantIgnoreMouse ? YES : NO;
        if ([nsWindow ignoresMouseEvents] != targetIgnore)
            [nsWindow setIgnoresMouseEvents:targetIgnore];
    }
}

void releaseMacWindowSurfaces(QWidget *window) {
    if (!window || !window->isWindow() || window->isVisible() || !window->testAttribute(Qt::WA_WState_Created))
        return;
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;

    @autoreleasepool {
        NSView *view = reinterpret_cast<NSView *>(window->winId());
        if (view && view.layer)
            view.layer.contents = nil;
        if (NSWindow *nsWindow = view ? [view window] : nil; nsWindow && ![nsWindow isVisible])
            [nsWindow setViewsNeedDisplay:NO];
        [CATransaction flush];
    }
}

void trimMacHiddenWindowResources() {
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;

    QPixmapCache::clear();
    @autoreleasepool {
        for (QWidget *top : QApplication::topLevelWidgets()) {
            if (top && !top->isVisible() && top->testAttribute(Qt::WA_WState_Created))
                releaseMacWindowSurfaces(top);
        }
        [CATransaction flush];
    }
    quesail::releaseUnusedProcessMemory();
}
}
