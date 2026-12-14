# Quesail 0.60.0

## 变更说明

- **CI 国际化全量不中断门禁与清单汇总**：
  - [extract-i18n.py](file:///Users/a9/Projects/Quesail/scripts/extract-i18n.py)：新增只读校验参数 `--check` 与 `--report`，扩大扫描范围至 `include/quesail/`（跳过 `src/sql/` 与 `include/quesail/sql/`），完善多行 SQL 片段过滤规则，全量列出未入库词条；清理并补全头文件及 `menu.json` 新增词条的 8 语种译文（`19,566` 词条 100.0% 覆盖）。
  - [check-i18n.py](file:///Users/a9/Projects/Quesail/scripts/check-i18n.py)：新增 `--require-complete`（阻断任何语种空译文）、`--check-cjk-leaks`（阻断非汉字语种译文残留中文）与 `--report`，并移除缺失/多余键截断限制，全量输出所有违规条目。
  - [check-i18n-code.py](file:///Users/a9/Projects/Quesail/scripts/check-i18n-code.py)：新增源码静态国际化扫描脚本，全仓检查未包装的 `drawText` / `setHtml` 中文文案，在增量 diff 中拦截中文 `+` 字符串拼接（支持 `// i18n-allow: <reason>`），并全量输出存量拼接 `[AUDIT]` 清单。
  - 修复全仓 14 处未包装 `quesail::trText(...)` 的 `drawText` 中文文案。
  - [check-ui-standards.sh](file:///Users/a9/Projects/Quesail/scripts/check-ui-standards.sh)、[build.yml](file:///Users/a9/Projects/Quesail/.github/workflows/build.yml) 与 [quality-security.yml](file:///Users/a9/Projects/Quesail/.github/workflows/quality-security.yml)：改造门禁脚本为全量运行 6 项检查后再统一返回结果（不遇错即停），并生成/上传完整审计报告制品 `i18n-audit-report`。
- **英文运行时 UI 残留中文自动巡检与动态刷新修复**：
  - [theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)：新增 `enUsRuntimeNoUntranslatedCjk` 测试用例，切换 `en_US` 后递归采集并一次性输出主窗口、连接配置、迁移 AI 副驾驶及弹窗上全部未翻译的中文控件文本。
  - 修复 `QueryPane` / [editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)、[task_center.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/task_center.cpp) 与 [connection_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/connection_dialog.cpp) 中 `LanguageChange` 动态刷新、默认标签页标题及 `<p>` 富文本提示的国际化遗漏。
