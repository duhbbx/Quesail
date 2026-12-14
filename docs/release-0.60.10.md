# Quesail 0.60.10

## 变更说明

- **数据字典向导主题全量适配与多语言补齐**：
  - [components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp) 与 [dictionary_wizard.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/dictionary_wizard.cpp)：移除 `DictionaryWizard` 顶部栏、右侧详情栏、底部控制栏、预览缩放栏、模板卡片及 `PaperPreview` 画布中的硬编码浅灰/白色背景与文字颜色，统一接入 `QWidget#dictionaryHeader`、`QWidget#dictionaryFooter`、`QWidget#dictionaryInspector`、`QWidget#dictionaryZoomBar`、`QToolButton[dictionaryThemeTile="true"]`、`QLabel#muted` 与 `activeThemeSpec()` 令牌；响应调色板与语言实时切换事件。
  - [dictionary_wizard.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/dictionary_wizard.cpp)：修复步骤条 `"1 / 5 · 范围"`、版式子页签（“封面 / 目录 / 页眉或页脚 / 正文 / 纸张”）、向导标题、“下一步 / 完成”、“默认字体”、“选择图片”、方案保存/加载提示与异步目录/导出状态文案的 `quesail::trText(...)` 包装。
  - [theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)：新增 `dictionaryWizardFollowsAllThemesAndEnUs` 回归测试，校验深色及内置 4 套主题下的背景色、无硬编码样式以及英文运行时无中文残留（包括步骤栏与对象卡片）。
