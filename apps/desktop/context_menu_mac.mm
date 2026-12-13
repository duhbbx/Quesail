#import <AppKit/AppKit.h>
#include "components.hpp"
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QScopeGuard>
#include <QWidget>
#include <vector>

@interface NVDContextMenuTarget : NSObject {
@public NSInteger selected;
}
- (void)choose:(NSMenuItem*)sender;
@end
@implementation NVDContextMenuTarget
- (instancetype)init { self=[super init];if(self)selected=-1;return self; }
- (void)choose:(NSMenuItem*)sender { selected=[sender tag]; }
@end

namespace quesail::ui {
namespace {
NSString* text(const QString& value) {return [NSString stringWithUTF8String:value.toUtf8().constData()];}
void shortcut(NSMenuItem* item,const QKeySequence& sequence) {
    if(sequence.isEmpty())return;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    const int combined=sequence[0].toCombined();
#else
    const int combined=sequence[0];
#endif
    const int key=combined & ~int(Qt::KeyboardModifierMask);NSEventModifierFlags modifiers=0;
    if(combined & Qt::ControlModifier)modifiers|=NSEventModifierFlagCommand;
    if(combined & Qt::MetaModifier)modifiers|=NSEventModifierFlagControl;
    if(combined & Qt::ShiftModifier)modifiers|=NSEventModifierFlagShift;
    if(combined & Qt::AltModifier)modifiers|=NSEventModifierFlagOption;
    if(key>=Qt::Key_F1 && key<=Qt::Key_F35){unichar code=NSF1FunctionKey+key-Qt::Key_F1;[item setKeyEquivalent:[NSString stringWithCharacters:&code length:1]];}
    else if(key>0 && key<0x10000)[item setKeyEquivalent:text(QString(QChar(key)).toLower())];
    [item setKeyEquivalentModifierMask:modifiers];
}
// Use AppKit's menu tracking with the same action artwork as the Qt menu.
void applyIcon(NSMenuItem* item, const QAction* action) {
    if (!action->isIconVisibleInMenu() || action->icon().isNull()) return;
    QByteArray bytes;
    QBuffer data(&bytes);
    if (!data.open(QIODevice::WriteOnly) ||
        !action->icon().pixmap(QSize(32, 32)).save(&data, "PNG")) return;
    auto* imageData = [NSData dataWithBytes:bytes.constData() length:static_cast<NSUInteger>(bytes.size())];
    NSImage* icon = [[NSImage alloc] initWithData:imageData];
    [icon setSize:NSMakeSize(16, 16)];
    [item setImage:icon];
    [icon release];
}
NSMenu* buildMenu(QMenu* source,NVDContextMenuTarget* target,std::vector<QPointer<QAction>>& actions) {
    NSMenu* native=[[NSMenu alloc]initWithTitle:@""];[native setAutoenablesItems:NO];
    for(auto* action:source->actions()) {
        if(!action->isVisible())continue;
        if(action->isSeparator()){[native addItem:[NSMenuItem separatorItem]];continue;}
        NSMenuItem* item=[[NSMenuItem alloc]initWithTitle:text(action->text()) action:nil keyEquivalent:@""];
        [item setEnabled:action->isEnabled()];
        applyIcon(item, action);
        if(auto* submenu=action->menu()) {
            auto* child=buildMenu(submenu,target,actions);[item setSubmenu:child];[child release];
        }else {
            [item setTag:static_cast<NSInteger>(actions.size())];actions.emplace_back(action);[item setTarget:target];[item setAction:@selector(choose:)];shortcut(item,action->shortcut());
            if(action->isCheckable())[item setState:action->isChecked()?NSControlStateValueOn:NSControlStateValueOff];
        }
        [native addItem:item];[item release];
    }
    return native;
}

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
        case QEvent::MouseButtonPress:
        case QEvent::MouseMove:
        case QEvent::HoverMove:
        case QEvent::Wheel:
        case QEvent::ApplicationActivate:
        case QEvent::WindowActivate:
            syncNativeMouseButtons(qobject_cast<QWidget*>(watched), false);
            break;
        default:
            break;
        }
        return false;
    }
};
} // namespace

void syncNativeMouseButtons(QWidget* anchor, bool flushEvents) {
    static bool syncing = false;
    if (syncing)
        return;
    if (QGuiApplication::platformName() != QLatin1String("cocoa"))
        return;
    if (QGuiApplication::mouseButtons() == Qt::NoButton)
        return;
    syncing = true;
    const auto reset = qScopeGuard([] { syncing = false; });

    @autoreleasepool {
        if (!hasStaleNativeButtons([NSEvent pressedMouseButtons]))
            return;

        NSView* targetView = nil;
        if (anchor && anchor->window() && anchor->window()->testAttribute(Qt::WA_WState_Created))
            targetView = reinterpret_cast<NSView*>(anchor->window()->winId());
        else if (QWidget* active = QApplication::activeWindow();
                 active && active->testAttribute(Qt::WA_WState_Created))
            targetView = reinterpret_cast<NSView*>(active->winId());
        else if (NSWindow* keyOrMain = [NSApp keyWindow] ?: [NSApp mainWindow])
            targetView = [keyOrMain contentView];

        const bool dispatchedPrimary = dispatchStaleReleases(targetView);
        if (dispatchedPrimary && flushEvents)
            QCoreApplication::processEvents();

        if (hasStaleNativeButtons([NSEvent pressedMouseButtons])) {
            for (NSWindow* window in [NSApp windows]) {
                if (![window isVisible])
                    continue;
                if (dispatchStaleReleases([window contentView]) && flushEvents)
                    QCoreApplication::processEvents();
                if (!hasStaleNativeButtons([NSEvent pressedMouseButtons]))
                    break;
            }
        }
    }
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

bool showNativeContextMenu(QMenu* menu, QWidget* anchor, const QPoint& globalPosition) {
    if (!menu || !anchor || !anchor->window())
        return false;
    NSView* view = reinterpret_cast<NSView*>(anchor->window()->winId());
    if (!view)
        return false;
    QPointer<QWidget> anchorWindow(anchor->window());
    @autoreleasepool {
        // AppKit handles rendering, tracking and accessibility. QAction remains
        // the source of labels, enabled states, submenus and command callbacks.
        NVDContextMenuTarget* target = [[NVDContextMenuTarget alloc] init];
        std::vector<QPointer<QAction>> actions;
        NSMenu* native = buildMenu(menu, target, actions);
        [native setMinimumWidth:200];
        const auto local = anchor->window()->mapFromGlobal(globalPosition);
        const auto y = [view isFlipped] ? local.y() : NSHeight([view bounds]) - local.y();
        [view retain];
        [native popUpMenuPositioningItem:nil atLocation:NSMakePoint(local.x(), y) inView:view];
        [view release];
        // AppKit's menu tracking loop consumes the releasing right-mouse-up event;
        // reconcile Qt's pressed button state before dispatching any action.
        syncNativeMouseButtons(anchorWindow.data());
        const auto selected = target->selected;
        [native release];
        [target release];
        // Dispatch after native tracking ends, so commands may open Qt dialogs.
        if (selected >= 0 && static_cast<size_t>(selected) < actions.size() &&
            actions[selected] && actions[selected]->isEnabled()) {
            actions[selected]->trigger();
        }
    }
    return true;
}
}
