# Quesail 0.59.79

## 全端统一 Qt 跨平台菜单

- **全端统一使用 Qt `QMenu`**：移除 macOS AppKit `NSMenu` 原生菜单桥接（`showNativeContextMenu`），`quesail::ui::ContextMenu::execAt` 在 macOS、Windows 与 Linux 全端统一走 Qt 跨平台 `QMenu::exec`，彻底消除原生菜单与 Qt 窗口、图标、主题样式和鼠标事件状态之间的跨层差异；保留 `syncNativeMouseButtons` 与 `installNativeMouseSyncFilter` 继续用于 macOS 拖拽与系统失焦场景的按键状态兜底。
- **统一浅色 / 深色主题与圆角弹窗样式**：在 [components.hpp](../apps/desktop/components.hpp) 新增 `menuStyleSheet(ThemeMode)` 并接入 `applyTheme` 与 `QApplication::setStyleSheet`（同时在 [main.cpp](../apps/desktop/main.cpp) 启用 `Qt::AA_DontShowIconsInMenus = false`），确保右键菜单、工具栏下拉菜单、文本编辑内置菜单与子菜单在全平台浅色/深色模式下保持一致的背景、边框、圆角、分割线、禁用态与高亮配色，并全量启用菜单图标显示。
- **屏幕边界钳位与父窗口关联**：`ContextMenu::execAt` 对所有菜单（含 `fitScreen == false`）统一执行屏幕可用区域边界钳位；为 [table_pane.cpp](../apps/desktop/table_pane.cpp) 与 [ssh_terminal.cpp](../apps/desktop/ssh_terminal.cpp) 中的无父对象右键菜单补充父窗口归属。
- **测试验证**：在 [ui_test.cpp](../tests/ui_test.cpp) 新增 `UiTest::contextMenuUsesCrossPlatformQtMenu` 并更新 `UiTest::nativeContextMenuMouseSyncClearsStaleButtons`，在真实 macOS Cocoa 与 `offscreen` 环境下验证跨平台 `QMenu` 弹出、图标可见性、屏幕边界钳位与深浅主题切换，并通过 `ctest` 回归验证。
