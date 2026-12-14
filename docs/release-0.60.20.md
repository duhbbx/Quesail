# Quesail 0.60.20 发布说明

- **查询结果集查看、筛选、排序与行内编辑全面对齐表数据视图（DataPane）体验**：
  - **行内筛选与排序工具栏（`queryResultFilterBar`）**：在查询结果表格上方直接提供与表数据页一致的字段选择、10 种筛选运算符（含数值范围 `<` / `<=` / `>` / `>=` 与 `NULL` 判定、右键设默认筛选条件）、筛选值输入框、筛选历史菜单（支持复用与清空）、快速排序字段/方向下拉框，以及“应用 / 清除 / 筛选与排序”快捷入口；支持 `QEvent::LanguageChange` 实时切换语言。
  - **高级多条件筛选（`queryResultFilterDialog`）**：扩展查询结果筛选弹窗至全部 10 种运算符，并支持 `AND / OR` 多条件组合添加与移除。
  - **查询结果行内编辑增强（`CachedQueryRowsEditor` / `DataGridModel`）**：
    - 新增工具栏与右键菜单动作：**复制行**（跳过自增列与只读/生成列）、**粘贴新行**（解析剪贴板制表符或逗号分隔多行数据）、**查看单元格**（可编辑单元格直接在检视弹窗内修改值或设为 `NULL` 并应用）、**刷新** 与 **在数据页打开**，并实时显示新增/修改/删除待提交计数摘要。
    - 提交修改成功后自动将已提交的新增、修改与删除同步回当前结果模型（`ResultModel`），保留当前视图可见状态。
    - 统一使用 `quesail::activeThemeSpec()` 主题色混合计算待提交新增/修改/删除行背景与搜索高亮，适配全部浅色、深色及自定义 JSON 主题。
  - **编辑模式交互一致性修复**：
    - 修复编辑模式下右键菜单“列显示格式”“高亮相同值单元格”“显示零宽与不可见字符”“列值分布与排序”“按当前值筛选结果”、`定位查找` 搜索高亮与跳转、行转列检视抽屉字段类型与注释读取、以及列头点击排序与排序指示器同步。
- **国际化与测试**：
  - 提取并同步 `query` 模块 24 条新增源键至全部 8 种语言（100.0% 覆盖），通过 `scripts/check-ui-standards.sh`（6/6）检查。
  - 新增 `WorkbenchRegressionTest::testQueryResultViewingAndEditingParity` 等回归测试，并通过 `quesail-workbench-regression`、`quesail-ui-tests` 相关用例、`quesail-theme-system`、`quesail-i18n-fk` 与 `quesail-core` 验证。
