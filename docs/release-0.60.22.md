# Quesail 0.60.22 发布说明

- 新增中文界面下的连接类型拼音搜索支持：
  - 新增 `apps/desktop/connection_search.hpp` 并接入 `ConnectionDialog`（`apps/desktop/connection_dialog.cpp`）。
  - 在简体中文（`zh_CN`）与繁体中文（`zh_TW`）界面下，支持通过全拼（如 `hangao`）、拼音首字母及音节锚定模糊拼音（如 `hano`、`hg`）以及多词混输（如 `tengxun mysql`、`aliyun oss`）搜索连接类型（如“瀚高 HighGo”）；在非中文界面下保持原有文本与厂商说明匹配行为，不误触发中文拼音匹配。
  - 新增 `UiTest::connectionTypeSearchSupportsChinesePinyinOnlyInChineseUi` 单元与对话框回归测试。
