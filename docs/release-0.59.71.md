# Quesail 0.59.71

## 新增与增强功能

- **工作区页签 `用户名@连接名` 前缀显示**：在偏好设置与标签栏前缀格式化中新增「页签连接前缀包含用户名」选项（`WorkspaceTabs::formatConnectionPrefixLabel`），便于同时打开同名开发/测试库连接时区分账号。
- **结果网格整行选中高对比度样式**：加强浅色与深色主题下 `QTableView` 选中态及 `QHeaderView::section:checked` 的配色对比度，并开启结果网格行/列表头高亮联动。
- **数据浏览页签快速生成表查询 SQL**：在 SQL 表/视图的数据浏览工具栏新增「新建查询」，经 `buildTableSelectQuerySql` 按当前方言（含 `LIMIT` / `SELECT TOP` / `FETCH FIRST`）及当前筛选条件自动在新查询页签生成 `SELECT` 语句。
- **对象定义页签 DDL 格式化切换**：在 `Definition` 对象定义工具栏新增可勾选的「格式化 DDL」按钮，联动只读预览与格式化引擎在原始 DDL 与规范排版之间切换并保持非脏状态。
- **自定义代码片段占位符与 `Tab` 跳转**：`expandSnippetPlaceholders` 与 `SqlEditor` 支持 `${N:default}`、`${N}`、`$N` 占位符展开，插入后自动选中首个占位符并支持 `Tab` 顺序跳转与 `Esc` 退出；片段弹窗保留引用模式并新增「插入展开内容」。
- **Redis 键浏览器 `Ctrl/Cmd+A` 全选键**：绑定系统全选快捷键并优化 `selectAllLoadedKeys()`，在前缀树模式下自动跳过目录分组行、仅选中真实 Key。

## 缺陷修复与兼容性

- **Oracle / OceanBase / 达梦 / Gauss SQL 文件 `PROMPT` 等客户端指令过滤**：`stripOracleSqlPlusDirectives` 在字符串与块注释之外安全剥离 `PROMPT`、`REM`、`SET DEFINE/FEEDBACK/SERVEROUTPUT/...`、`SPOOL` 等 SQL*Plus 指令并保留精确行号映射。
- **Oracle `SDO_GEOMETRY` / 对象列数据分页保护**：`isOracleUnsupportedObjectColumnType` 与 `oracleSafeSelectColumnExpression` 为空间及对象列生成安全只读投影并保留 `NULL` 语义，避免整页查询因权限或对象序列化报错中断。
- **MongoDB 表格视图跨文档字段并集展开**：`flattenMongoResultTable` 扫描当前页全部 Extended JSON 文档求顶层字段并集（`_id` 优先，稀疏缺失字段补 `NULL`），切换表格视图时完整展示异构文档列。
- **Nacos / HTTP 经代理与 SSH 隧道保留 HTTPS SNI 与 `Host` 头**：`HttpJsonTransport` 在 `transportHost` / `transportPort` 改写为隧道地址时仍保留原始域名的 TLS `peerVerifyName` 与 HTTP `Host` 请求头。
- **达梦（Dameng）等数据库无 Schema 前缀 `Ctrl+点击` 跳转**：当本地元数据快照未缓存时，`SqlEditor::resolveNavigationTarget` 自动结合 `diagnosticSchema_` 解析无前缀表名跳转。
- **回归测试扩展**：在 `workbench_regression_test` 新增 `testSprintQFeatures` 与 `testSprintQBugFixesAndRegressions`，覆盖上述全部 11 项需求与修复。
