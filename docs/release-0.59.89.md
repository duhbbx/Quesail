# Quesail 0.59.89 发布说明

## 主题系统深度打磨与深色模式完整性修复

- **全局调色板（`QPalette`）与斑马纹 / 失焦高亮统一适配**：
  - 在 `apps/desktop/components.hpp` 中新增 `buildThemePalette()`，于切换主题时同步更新 `QApplication` 与窗口的 `Window` / `Base` / `AlternateBase` / `Text` / `Highlight` 等调色板角色，彻底消除 `用户与权限`、`语法树` 等启用了交替行背景的 `QTreeView` / `QTreeWidget` / `QTableWidget` 在暗色主题下出现白底黑字或淡灰行不可读的问题。
  - 在全局样式表中补齐 `QTreeView`、`QTableWidget` 的 `alternate-background-color` 与 `:selected:!active` 规则，以及 `QToolTip` 和 `QProgressBar` 主题 token 样式。
- **macOS 原生窗口标题栏与实时刷新注册表**：
  - 在 `MainWindow::applyActiveTheme()` 中同步 `QGuiApplication::styleHints()->setColorScheme(...)`（跟随系统时自动 `unsetColorScheme()`），使暗色模式下弹窗与主窗口标题栏保持深色一致。
  - 新增 `quesail::ui::bindThemeRefresh()` / `notifyThemeRefreshes()`，支持所有已打开窗口与工作区面板在首选项滑选/应用主题时即时无刷新联动。
- **下拉弹窗（`Select`）不透明绘制与深色配色修复**：
  - 在 `apps/desktop/popup_surface.hpp` 与 `apps/desktop/select.cpp` 中强制 `windowOpacity(1.0)`、使用 `CompositionMode_Source` 清理圆角外透明区域，并将列表项行委托文字、分隔线、悬停/选中及对勾全部切换为 `activeThemeSpec().colors` token，解决「备份与恢复」等下拉菜单半透明穿底及暗底黑字问题。
- **全量对话框与核心工作区面板主题化**：
  - 全面改造「新建连接 / 编辑连接」向导（类型选择卡片、分类列表、连接示意图与表单页）、SQLite/MySQL/服务器账号权限面板、`PreferenceSwitch` 开关、标签溢出选择器、后台任务中心、关于窗口、AI 模型编辑对话框、表设计器、驱动管理、控制台与库内搜索、AI 助手以及代码补全弹窗徽章。
