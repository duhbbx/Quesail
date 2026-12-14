# Quesail 0.60.4

## 变更说明

- **后台无锁预热与统一语言包缓存**：
  - [i18n.hpp](file:///Users/a9/Projects/Quesail/include/quesail/i18n.hpp) 与 [i18n.cpp](file:///Users/a9/Projects/Quesail/src/core/i18n.cpp)：合并内置语言包双份缓存，在互斥锁外解析 JSON，新增 `preloadUiLanguage`、`isUiLanguagePreloaded` 与 `warmupUiLanguagesAsync`。
  - [main.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main.cpp)：应用启动 400ms 后在后台预热其余 UI 语言包，消除首次切换语言的解析停顿。
- **QSS/调色板缓存与无闪烁工作区延迟刷新**：
  - [components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)：缓存构建后的主题 QSS 与 `QPalette`，并通过 `_quesailAppliedThemeKey` 跳过重复刷新。
  - [ui_i18n_filter.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.hpp)、[ui_i18n_filter.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.cpp) 与 [main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)：引入 `setUpdatesEnabled(false)` 防闪烁保护，以及非激活工作区标签页的按需懒重译与懒主题同步（切回该页签时即时完成刷新）。
  - [sql_formatting.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_formatting.cpp)：解耦首选项中主题与语言的实时预览，避免互相重复刷新。
- **工作区已打开面板的实时语言切换与回归测试**：
  - [data_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_pane.cpp)、[objects_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/objects_pane.cpp)、[query_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.cpp) 与 [main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)：补充 `QEvent::LanguageChange` 动态重译与工作区页签标题/导航树视口同步刷新。
  - [i18n_fk_test.cpp](file:///Users/a9/Projects/Quesail/tests/i18n_fk_test.cpp) 与 [theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)：新增语言预热测试与多页签/动态面板热切换耗时回归测试。
