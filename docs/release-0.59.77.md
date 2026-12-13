# Quesail 0.59.77

## Bug Fixes & Stability Hardening

- **Fix macOS Window Input Freeze After Native Context Menus (`context_menu_mac.mm`)**:
  - AppKit's `[NSMenu popUpMenuPositioningItem:...]` tracking loop could consume the releasing `NSRightMouseUp` event without forwarding it to Qt's `QNSView`, leaving `QGuiApplication::mouseButtons()` stuck with `Qt::RightButton` and locking `qt_button_down` onto the source widget (making all buttons and tabs unclickable while wheel scrolling continued to work).
  - Added `quesail::ui::syncNativeMouseButtons()` right after native context menu tracking ends (and before triggering the chosen menu action) to compare Qt's pressed button flags against macOS `[NSEvent pressedMouseButtons]` and dispatch synthetic off-bounds release events to `QNSView` when physical buttons have already been released.
  - Installed `quesail::ui::installNativeMouseSyncFilter()` on `QApplication` as a zero-overhead global safety net (fast-pathing out whenever `QGuiApplication::mouseButtons() == Qt::NoButton`) and reconciled native button state after `QDrag::exec()` in the Visual Query Builder.
- **UI State & Bounds Hardening**:
  - Updated `ObjectTree::mouseReleaseEvent` and `ObjectGrid::mouseReleaseEvent` (`apps/desktop/components.hpp`) to emit `customContextMenuRequested` only when the right-click release stays inside the viewport.
  - Guarded `QThread` + `QEventLoop` synchronization in `workspace_session_store.cpp` (`Qt::QueuedConnection` + `!writer->isFinished()`) and wrapped `setUpdatesEnabled(false)` blocks with `qScopeGuard` in `cell_inspector_drawer.cpp`, `data_compare_pane.cpp`, `quick_jump_dialog.cpp`, and `sql_outline.cpp`.
- **Tests**:
  - Added `UiTest::objectTreeAndGridIgnoreOutOfBoundsContextRelease` and real-Cocoa `UiTest::nativeContextMenuMouseSyncClearsStaleButtons` in `tests/ui_test.cpp`.

## 简体中文

- **修复 macOS 原生右键菜单后整窗按钮/标签页点击失效问题（`context_menu_mac.mm`）**：
  - macOS AppKit 的 `[NSMenu popUpMenuPositioningItem:...]` 菜单循环在松开右键时会吞掉 `NSRightMouseUp` 事件，导致 Qt 内部 `QGuiApplication::mouseButtons()` 长期卡在 `Qt::RightButton` 且 `qt_button_down` 锁死在原控件上（表现为滚轮仍可滚动，但所有按钮与标签页均无法点击）。
  - 在原生菜单退出后（执行菜单动作前）新增 `syncNativeMouseButtons()`，对照系统真实按键状态 `[NSEvent pressedMouseButtons]`，向对应 `QNSView` 补发屏外坐标释放事件清理残留按键；同时在 `main.cpp` 挂载全局事件自愈过滤器，并在可视化查询构建器拖拽结束后同步状态。
- **同类 UI 状态卡死隐患加固**：
  - `ObjectTree` 与 `ObjectGrid` 右键释放增加 `viewport()->rect().contains(event->pos())` 视口边界判断；
  - 加固 `workspace_session_store.cpp` 线程完成退出事件循环的竞态保护，并为 `cell_inspector_drawer.cpp`、`data_compare_pane.cpp`、`quick_jump_dialog.cpp`、`sql_outline.cpp` 中的 `setUpdatesEnabled(false)` 加上 `qScopeGuard` 恢复保护。
- **回归测试**：在 `tests/ui_test.cpp` 新增越界右键释放与 macOS Cocoa 真机右键卡死清理自愈测试。
