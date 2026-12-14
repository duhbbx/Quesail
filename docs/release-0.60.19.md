# Quesail 0.60.19 发布说明

- 修复 Windows 与 Linux 全平台构建与测试失败项（对应 CI run `49290235705`）：
  - **Windows 7 / 8（Qt 5.15 / C++17）**：
    - `src/core/source_design.cpp`：为 `QRegularExpression::AnchorAtOffsetMatchOption` 增加 `#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)` 条件编译，Qt 5.15 下回退为 `AnchoredMatchOption`。
    - `apps/desktop/components.hpp`：将 `bindThemeRefresh` / `notifyThemeRefreshes` 中的 C++20 `std::erase_if` 替换为 C++17 `std::remove_if` + `erase` 并补充 `#include <algorithm>`。
  - **Windows 10 / 11（MSVC）**：
    - `apps/desktop/components.hpp`：将 `applyTheme` 中超过 16 KB 的 `QStringLiteral(R"(...)")` QSS 文本拆分为 3 段拼接，消除 MSVC `error C2026: string too big, trailing characters truncated`。
  - **Linux Ubuntu / Debian / Debian 12**：
    - `tests/migration_agent_test.cpp`：补充 `#include <QJsonDocument>`，修复在非 precompiled 头文件布局下 `QJsonDocument` 不完整类型编译错误。
  - **Linux Arch / Fedora**：
    - `apps/desktop/connection_dialog.cpp`：适当放宽连接分类列表宽度上限（`272` -> `360`），避免 Linux 字体度量下英文分类文本超出视口宽度的布局断言失败。
    - `tests/workbench_regression_test.cpp`：在多标签快速过滤断言用例中加宽测试窗口（`800` -> `1100`），确保清零过滤后 3 个标签不会因右侧工具区溢出而被正常折叠。
    - `tests/ui_test.cpp`：将 `sshConfigImportPreviewsAndKeepsJumpReferences` 与 `chooseJar` 中的 `QFileDialog` 自动化统一改为先切换目录、再选中文件并异步 `accept`（附超时保护），避免在 Linux xcb/offscreen 文件对话框中卡死超时。
- 保留 `0.60.17` / `0.60.18` 的右键二级菜单 hover 流畅度及弹窗性能优化。
