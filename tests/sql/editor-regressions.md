# Quesail SQL 编辑器回归测试

## 从故障到用例

在 `syntax/<方言>/` 下新建或追加一个 `.sqltest` 文件。文件名用英文。同一个文件可以放多条用例，每条用例都有独立上下文。跨语句共享表结构时，将建表和后续查询写在同一个 `script-valid` 或 `script-error` 块里。结束标记单独占一行，SQL 里的注释和分号不承担分隔用例的职责。

例如，在 `syntax/postgresql/` 下可以这样检查别名可见性和主键依赖。

```sql
case scoped-alias valid <<SQL
SELECT p.id FROM parcels AS p
WHERE EXISTS (SELECT 1 FROM events AS e WHERE e.ref = p.id);
SQL

case leaked-alias semantic-error UnknownColumn <<SQL
SELECT e.ref FROM parcels AS p
WHERE EXISTS (SELECT 1 FROM events AS e WHERE e.ref = p.id);
SQL

case missing-operand syntax-error ExpectedToken <<SQL
SELECT 1 WHERE 2 = AND 3 = 3;
SQL

case group-without-complete-key script-error InvalidQueryShape <<SQL
CREATE TABLE bins (rack int, slot int, item text, PRIMARY KEY(rack,slot));
SELECT rack, item FROM bins GROUP BY rack;
SQL
```

## 各层的职责

| 测试入口 | 需要验证的行为 |
| --- | --- |
| `syntax_fixture_test.cpp` | 区分词法、语法、语义、脚本和例程错误。附上具体错误码，避免别的错误让负例意外通过。只在明确超出当前方言覆盖范围时使用 `unsupported`。 |
| `compiler_test.cpp` | 断言诊断的源字节区间、预期类别和实际类别，检查 AST、统一模型、格式化后重解析和同方言回写。跨方言遇到无法保留的查询提示要明确拒绝。 |
| `completion_test.cpp` | 用竖线标出光标，在内存目录中同时断言应出现和不应出现的候选。覆盖别名遮蔽、同级隔离、未闭合查询和动态 SQL。 |
| `tests/core_test.cpp` | 检查脚本切分、引号和注释，以及各方言是否保留末尾分号。 |
| `tests/workbench_regression_test.cpp` | 检查 Qt 的 UTF-16 下划线区间、消息和严重程度，包含中文、非 BMP 字符和行尾空白。 |

编译器用半开字节区间记录位置，编辑器在展示前统一转换。语法恢复只对补全分析副本生效，最多重试一次，限制为 128 KiB、8192 个词法单元和 32 层嵌套，并遵守更小的编译器限制。实际执行继续检查原文。新增方言语法时，先在对应前端解析，再把下游需要的语义保存到模型中。字符串分隔符涉及脚本切分时应同时覆盖公共词法入口和编译器。

## 专项 A、B 回归记录

每条记录只覆盖表中场景。离线用例通过不能代替对具体服务器版本或桌面输入法的验证。

| 场景 | 离线入口 | 验证范围 |
| --- | --- | --- |
| Spanner 建表和保留策略 | `spannerTableCompletions` | GoogleSQL 和 PostgreSQL 模式的 INTERLEAVE、PARENT、ON DELETE、行删除策略及 TTL。区分策略存在、缺失和未知，按已知类型过滤字段。用建表语句回填候选再编译，验证基础方言不出现扩展语法。未连接服务端验证，字段类型未知时仍保留候选。 |
| 未写完的谓词与多层 CTE | `unfinishedPredicateCteScopes` | 通过八层 CTE 核对右侧 IN、BETWEEN、IS、IS NOT、LIKE、带括号的比较、PostgreSQL ILIKE 和 IS DISTINCT FROM、MySQL REGEXP 和空值安全比较尚未填完时前面字段的补全范围，不能带入同名真实表或下层字段。执行解析仍拒绝未完成的 IN 列表。 |
| 同名大小写变体的候选排序 | `bindingCaseCompletion` | PostgreSQL、Oracle 的未加引号名称按方言折叠，双引号内按输入大小写匹配。目录和候选上限均为 1 时仍要命中。回填 SQL 后查询 IR 实际绑定的表名和字段序号。 |
| 已有字段前的别名替换 | `expressionQualifierEdits` | Oracle、MySQL、MariaDB、TiDB、PostgreSQL、SQLite 和 SQL Server。覆盖 JOIN、WHERE、ORDER BY、同名字段、保留注释、大小写引号与单候选上限。将候选实际写回后验证绑定，另测 Oracle、OceanBase Oracle 模式、达梦的跨模式字段可见性及标识符内的引号。 |
| SHOW CREATE 目标补全 | `showCreateTargets` | MySQL、MariaDB、TiDB 根据对象类型和库限定名补全，排除无关模板及关键字。验证库名保护子句、引号中间替换、目标结束位置、版本方言差异。 |
| 带连字符的表路径 | `dashedRelationCompletion`、`testDashedRelationCompletion` | PostgreSQL、金仓验证表预览和补全分别引用模式名、表名，包含当前模式、跨模式、光标处于名称中间、数字后缀、注释和减法。执行语法仍要求正确加引号。 |
| 区分大小写的表名及别名 | `caseSensitiveRelationCompletion` | MySQL、MariaDB、TiDB、Doris、SelectDB、StarRocks 的区分大小写目录。验证同名大小写变体的 JOIN、嵌套查询、未完成条件、字段展开、引号和小候选上限。另用不区分大小写目录核对内层同名别名遮蔽。 |
| 异步物化视图命令 | `materialized-view-commands.sqltest`、`olapViewDefinition`、`olapViewNameCompletion`、`olapMaterializedViewCompletion` | Doris、SelectDB、StarRocks 的 SHOW CREATE 与 DROP 使用专属对象类型。覆盖限定名、反引号内替换、IF EXISTS、完整内存目录下的类型检查、原方言回写和跨方言拒绝。模拟目录检查同名去重、字段保留、读取失败和截断。未验证真实服务器，不含同步视图 ON 子句和 FORCE。 |
| 递归查询的栈开销 | `correlatedScopeAndOwnership` | 验证 PostgreSQL 八层 WITH 的模型和列绑定，以及 126 层 WITH 在接近栈上限时只允许完整模型或资源限制诊断。低嵌套预算下 WITH 和带括号的 UNION ALL 应报告 ResourceLimit 且不生成残缺模型。解析和 IR 降级分别检查当前线程的剩余栈空间，仅在可获取栈边界的平台生效。 |
| 全文检索的列作用域 | `fullTextColumnScopes` | SQL Server CONTAINS、FREETEXT、PROPERTY 和 MySQL MATCH。小候选上限下按前缀查找靠后的列，检查首个未限定列所属表、首列重名和错误限定名的隔离。推断预算耗尽时停止查找。未验证服务端全文索引可用性。 |
| 未写等号的 UPDATE SET | `incompleteUpdateTargets` | SQL Server 的 FROM 别名、OUTPUT 和方括号，PostgreSQL 的 RETURNING，四种方言排除光标两侧已赋值的字段。仅在补全分析副本中临时补全赋值。未覆盖元组和变量捕获。 |
| 多表 UPDATE 的赋值目标 | `joinedUpdateTargets` | MySQL、MariaDB、TiDB。检查 JOIN、逗号连接、自连接、派生来源、同名列、注释和引号。在分析副本中补临时右值，通过绑定表和字段排除已赋值项。右值和 WHERE 的读取范围不受影响。未覆盖存储过程内未完成的赋值与可更新视图权限。 |
| 表达式中的标识符引号 | `quotedExpressionCompletion` | MySQL、MariaDB、TiDB、PostgreSQL、Oracle、SQLite、SQL Server。对照带引号的字段、目录函数、已有调用括号和未加引号的聚合函数，验证替换后绑定，排除丢弃用户引号的内置函数与值关键字。 |
| PostgreSQL 例程属性 | `postgresRoutineAttributeCompletion`、`postgresql/routine-attributes.sqltest` | 检查 LANGUAGE 前后和函数体后的易变性与权限冲突，排除其他方言属性。补全区分函数、过程与 DO 匿名块，按已声明的属性收窄候选。美元引号结束后的不完整属性仍属于当前声明，外层分号后恢复语句候选。 |
| 调用前的模式与库名 | `schemaCallQualifierEdits` | PostgreSQL、SQL Server 按函数名匹配所属模式，MySQL 和 MariaDB 使用已知库名，避免在补全时扫描各库例程。检查点号和已有参数。 |
| SQL Server 模块限定名 | `sqlServerModuleOwnerEdits` | EXEC、EXECUTE、返回状态变量、数据库和架构分别编辑，保留省略的架构、方括号和命名参数。跨库查找隔离本地同名架构，排除表值函数。未覆盖链接服务器四段式路径。 |
| Oracle 调用前的包与模式 | `oracleCallQualifierEdits` | 在已有函数或过程调用左侧编辑包名、模式名，只替换当前段。覆盖不同模式的同名包、引号、注释和带空格的标识符。按成员名和调用类别筛选，不推断重载参数。 |
| Oracle 跨模式同名表 | `oracleCrossSchemaCompletion`、`oracle/derived-tables.sqltest` | 在不同模式中使用相同的表名，核对小写输入、带双引号的小写模式、无模式前缀的本地表、同名列和重复显式别名。候选回填后核对 IR 绑定的表序号。排除数据库链接与已解析的同义词。 |
| Oracle 公共同义词和查询作用域 | `oracleDualAndAliasShadowing` | 修复完整目录遗漏 DUAL 的误报，区分 SYS、其他模式、大小写及本地同名表。补测 CTE 内外同名别名、错误字段和 ORDER BY 输出别名。 |
| SQL Server 批次分隔 | `sqlServerBatchComments`、`clientCommentsAndRoutineBoundaries`、`sqlServerLocalVariableExecutionSpans` | GO 支持同行行注释、连续或嵌套的同行块注释。覆盖 CR、LF、CRLF、TRY/CATCH、格式化幂等、长行重复 go 列名及引号中的伪指令。拒绝重复次数和跨行的 GO 尾注释。 |
| SQL Server 例程变量拼写 | `sqlServerDeclaredVariableSpelling` | 在声明的源码位置读取形参、局部变量和只读表参数的拼写。验证 DECLARE 之后的注释、成组变量、中文、混合大小写、双 @ 和跨 GO 的字节范围。只改变候选文本，名称解析仍使用原有排序规则。 |
| SQL Server 局部变量 | `sqlServerLocalVariableExecutionSpans`、`sqlServerFileBatchPreflight`、`completion_test.cpp` | 从语句开头的 DECLARE @ 标量或表变量到 GO 保持同一执行片段，检查批间补全隔离、参数映射、危险写入提示和文件事务预检。仅离线验证，未覆盖游标声明和服务器执行。 |
| 多段命名参数 | `dottedTemplateParameters`、`testClientParameterCompletion` | MySQL 系列的双花括号参数支持点分名称。覆盖分段校验、重复引用、绑定顺序、写入预查询、注释和引号中的原文及补全字节位置。每条路径绑定一个值，不读取对象属性，不替换标识符。 |
| 过程体与参数识别 | `clientCommentsAndRoutineBoundaries` | 补测 MySQL 行尾注释、DELIMITER、循环标签、变量和字符串，以及达梦触发器伪记录与下条语句的参数隔离。 |
| 投影函数尚未闭合 | `replacementAndAliasSites`、`testCompletionBeforeClause` | 左括号触发时，依据方言内置函数目录，在补全分析副本中临时闭合 FROM 前的调用。测试 COUNT DISTINCT、聚合嵌套标量、子查询别名遮蔽、TRIM 的内部 FROM、跨语句隔离。采纳只写入候选，执行语法校验仍拒绝缺右括号的语句。 |
| 紧邻子句补全 | `replacementAndAliasSites`、`testCompletionBeforeClause` | 在 FROM、WHERE、ORDER BY 等子句和 IS NULL、NOT IN、LIKE、BETWEEN、AND、OR 等谓词或运算符前插入表名或字段。验证含注释的谓词与 brand 等标识符的边界。Qt 实测 SQL Server 的 SELECT、UPDATE SET 后空格触发、继续键入前缀、Tab 采纳和单步撤销。无输入记录时不拆开已有标识符。 |
| 视图定义跳转 | `testViewDefinitionNavigation` | 使用不同模式下的同名表、视图和物化视图，验证 SQL Server 方括号限定名、定义跳转及 Ctrl/Cmd 点击的目标类型。 |
| INSERT 状态提示 | `testInsertStatusAfterDiagnostics` | 验证异步诊断更新后值位置仍显示目标字段，移出时恢复诊断提示。 |
| F6 手动补全 | `testManualF6Completion` | 关闭自动补全后，F6 仍使用当前 Oracle 元数据提供表和别名字段。只读编辑器和 Ctrl+F6 不触发补全。 |
| 自动补全触发条件 | `testCompletionPrefixTriggers`、`unifiedSettingsCategoriesTabsAndAtomicSave` | 最短前缀仅计算光标左侧的名称字符。检查预填 SQL 中间输入、退格、符号触发、仅前缀模式与手动请求。 |
| 回车接受偏好 | `testCompletionPopupKeys`、`unifiedSettingsCategoriesTabsAndAtomicSave`、`databaseMenuRunsConsoleWithCompletion` | 验证设置对话框、JSON / SQLite 读写、默认启用、关闭时主键盘和小键盘回车换行、Tab 仍生效。命令行候选可见时，未采纳的回车不会执行命令。 |
| 关键字大小写与首项 | `testCompletionKeywordCase` | 使用真实异步候选，直接按 Tab、主键盘回车和小键盘 Enter 接受首项。通用语法关键字跟随格式设置，保留模式沿用已输入前缀。对象名、类型和代码片段保持原样。 |
| 补全弹窗按键 | `testCompletionPopupKeys` | 使用 Qt 键盘事件检查候选首行、详情列、Tab、回车、小键盘 Enter、空格与 Esc。无选中行或替换区间越界时，缩进和换行仍生效。 |
| Oracle 序列名自动提示开关 | `testDesktopCatalogCompletion`、`unifiedSettingsCategoriesTabsAndAtomicSave`、`completion_test.cpp` | 默认开启。关闭后在 Oracle、达梦、OceanBase Oracle 表达式中隐藏序列名，保留手动请求、显式成员和 DDL 目标。验证 Oracle 可选 IF EXISTS 与表、视图、函数、过程、序列同屏候选，以及 IF 后只补 EXISTS。 |
| 序列表达式和候选 | `dameng/sequence-values.sqltest`、`oceanbase-oracle/sequence-values.sqltest`、`completion_test.cpp`、`conversion_test.cpp`、`testDesktopCatalogCompletion` | 复用 Oracle 的表达式位置判定，区分同名列、聚合、窗口、嵌套查询和写入目标。验证本地序列 IR、同模式 DUAL 查询回读、跨模式拒绝、注释和非 BMP 字符后的替换位置。未校验真实服务端版本和会话当前值。 |
| SQL 文本选择与候选导航 | `testQuotedValueDragSelection`、`testPostgresCompletionNavigation` | INSERT 中从引号内首字符向右拖选，校验中文、双写引号及非 BMP 字符。PostgreSQL 字段弹窗处理上下键和翻页时保留编辑位置，Esc 关闭。 |
| 隐式别名与回车 | `automaticAliasCompletion`、`testAutomaticAliasEnter` | 表、JOIN、子查询、CTE 和投影的单字母别名保留回车换行，编辑已有别名时保留后缀。检查后续子句前缀、字段引用、手动触发及实际键盘输入。 |
| 标点边界及投影展开 | `replacementAndAliasSites`、`projectionExpansion`、`testDesktopCompletionScope` | 用全角逗号、等号、中英文和非 BMP 字符验证 UTF-8 与 UTF-16 替换范围。`testQualifiedStarCompletion` 验证达梦输入别名加星号时只出现字段展开项、Tab 替换与撤销、仅前缀模式及手动请求。覆盖 TOP、UNIQUE、多项投影及逗号两侧，比较字段展开后的整句文本，保留限定名和注释，跳过隐藏字段。验证 PostgreSQL 同名表、MySQL 库名、SQL Server 三段名，限定符内的注释只保留一次。验证 CTE 列别名和内层别名遮蔽。过期或不完整的元数据、重名输出、重复别名、非限定多表查询、乘法及 COUNT 星号不会误展开。 |
| 数据页筛选与排序字段 | `dataFieldPickersPreserveColumnIdentity`、`dataPaneEditsAndRestoresAdvancedCriteria` | 普通和组合条件使用可搜索列选择器。省略下划线匹配字段，显式下划线保持字面含义，原名匹配优先。验证回车、取消、无结果、中文与列索引。 |
| DuckDB 查询列前缀别名 | `duckdb/prefix-aliases.sqltest`、`duckDbPrefixAliasContexts` | SELECT 和 FROM 优先写法中的前缀别名进入投影模型，检查 CTE 输出、排序、QUALIFY 窗口别名、错误列、重复声明、Unicode 候选替换和格式化幂等。冒号与真实绑定参数独立，普通 PostgreSQL 不接收此写法。另见 `duckdb/relation-prefixes.sqltest`，覆盖 FROM、JOIN、派生表、VALUES、表函数的前缀别名，校验关联子查询和同名遮蔽、原表名隐藏及重复别名。 |
| 脚本写入失败后停止 | `compilerAnalysisRunsInsideExecutionWithoutChangingSql` | 临时 SQLite 表触发主键冲突，验证后续 DELETE 未执行，先前自动提交的行仍存在，且中文和表情后的错误语句能按 UTF-16 偏移准确定位。 |
| 跨库与跨模式候选 | `testQualifiedCatalogCompletion`、`mysqlRoutineMetadataFollowsOwner` | MySQL 按服务器标识符大小写设置解析库名、表、列和过程，并隔离同名表与过期快照。检验 OceanBase Oracle、达梦和 PostgreSQL 模式限定、混合大小写引号，以及 SQL Server 中文名称中段匹配。 |
| MySQL 类型与字符集转换 | `mysql/conversion.sqltest`、`mySqlConversions`、`mySqlConversionCompletion` | 分开检查 CONVERT 的表达式、类型、USING 字符集和 CHAR 长度，验证列解析、排序规则冲突、中文后的替换范围与 IR 往返，保留 SQL Server 的类型在前写法。 |
| MySQL 建表和连续建索引 | `mysqlIndexScriptOrder` | 注释字面量内的分号不切分语句，核对建表和四条建索引语句在 IR 中的名称、对象类型、次序与原文位置。 |
| TiDB 中文视图与别名 | `tidbViewAliasScopes` | 通过 14 个左连接和 CASE 表达式生成中文列名，验证视图输出可见、内部表别名不能外泄、未知输出列会报错。 |
| SQL Server 表提示 | `sqlServerHintFormatting` | 校验 CTE 内的组合提示与两种别名后的 WITH (NOLOCK) 在重复格式化后仍归属于各自的表。 |
| Oracle 包体排版 | `oracleNestedPackageFormatting` | 复查包声明、嵌套 IF、ELSIF 和包初始化段的缩进，并比较重新编译后的过程节点顺序。 |
| MySQL 版本分区注释 | `mysqlVersionedPartitionComments`、`mysql/partition-comments.sqltest` | 仅在 MySQL 建表的分区位置识别 `/*!50100 PARTITION BY … */`，验证分区键、界限、注释和原文偏移，格式化保留整个注释。显式低于 5.1 的配置、其它版本标记、语句分隔符及跨注释拼接仍不支持。 |
| MySQL 长 SQL 格式化 | `mysqlLongUnionFormatting` | 对 20 段带排序和行数限制的 UNION ALL 及外层 JOIN 逐词比较映射、内容和位置，检查重复格式化与重新编译。 |
| IRIS、Caché 谓词及脚本边界 | `testInterSystemsStatementBoundary`、`interSystemsPredicateCompletion`、`accessAndInterSystemsFrontends` | 单个左方括号是包含运算符。验证带中文、表情和分号的字符串后的语句定位、布尔类型、格式化往返、CASE 分支、百分号关键字及替换范围。区分 Access 的方括号名称与日期字面量。 |
| 脚本命令与光标定位 | `statementCursorClientBoundaries`、`testCurrentStatementClientCommands` | 分隔符内部和同一行尾注仍定位原语句。`standaloneCursorScripts` 验证 MySQL 过程再次切分时保留分隔符上下文、不夹带此前的 SQL，空批次不会跨命令运行。DELIMITER、SET TERM、GO、独立斜杠及 plsqlUseSlash 指令行不选择相邻语句。检查引号、注释、CRLF、连续命令、脚本上限及解释请求。 |
| 注释开头的查询结果 | `testCommentedQueryResultSelection` | Vastbase 的行注释、块注释和 CTE 使用执行切分器与查询分析器验证。模拟单结果和结果列表，零行但有列头仍显示表格，取消、失败和无结果时显示消息。 |
| 选区及当前语句 | `testSelectedSqlLineBreaks`、`testCurrentStatementTerminator`、`testStatementAtLineEnd` | 选区中的软换行和分段符统一转成换行。SQL Server 保留原始 MERGE 分号。中英文及非 BMP 字符混排时，光标在分号后的行尾空白和同行注释中仍选中本句，进入下一句才切换。验证 MySQL 井号注释与双减号算术表达式。 |
| 文件开头与注释边界 | `sqlSourcePrefixAndCommentLines` | 脚本切分、编译和格式化识别开头的 UTF-8 BOM，偏移按原文计算。覆盖 SQL Server 变量批次、MySQL DELIMITER、字符串内的 BOM 及 PostgreSQL 单独回车结束的行注释。 |
| 已有分隔符的限定名 | `relationQualifierBoundaries`、`testDesktopCompletionScope` | 在库名或模式名中间接受候选，保留已有点号、注释、表名和后续语句。验证带连字符的模式、SQL Server 双点、Trino 三段名、Oracle 及 OceanBase Oracle 模式、MySQL 触发器 NEW 和 PostgreSQL 冲突更新行。桌面测试检查 UTF-16 光标位置及同一连接的缓存库名。 |
| JOIN 条件与集合查询的候选隔离 | `incompleteQueryScopes` | 分析副本可以用空格临时覆盖 FROM 前的多余逗号，保留原始偏移，普通语法检查仍然拒绝错误写法。多处错误时按当前层级隔离后续 SELECT、JOIN 和逗号连接，保留 SQLite 自左向右的连接次序。嵌套的带括号连接树仍以正式解析成功时的作用域为准。 |
| 未完成查询中的多表补全 | `incompleteQueryScopes` | 投影末尾多写逗号时，从 FROM、JOIN 和逗号连接中恢复表名和别名。覆盖表名前、AS 两侧的行注释与块注释，检查候选隔离及替换位置。 |
| 相关子查询的排序、分组与分页 | `correlatedJoinTailCompletion`、`testDesktopCompletionScope` | 验证 MySQL 多表子查询中数据库前缀和内外层别名的候选。五种方言下，在 EXISTS 内 JOIN 条件中补全外层列。光标后缺少分组键、排序键或分页数量时，仅修复补全分析副本。验证注释和替换范围、CTE 输出列、内层同名遮蔽、兄弟查询隔离与原文语法错误。 |
| 已闭合但条件未写完的子查询 | `incompleteQueryScopes` | 光标右侧遇到未写完的 WHERE、HAVING、ON、逻辑或比较表达式时，在分析副本中尝试补齐一处内部谓词。检查相关引用、内层同名遮蔽、LATERAL、普通派生表和跨语句隔离，原始语句仍报语法错误。 |
| 瀚高 MySQL 模式 | `highGoSchemaCompletions` | 在当前库的模式名与另一个库的库名相同时，验证 USE、表名、写入列、函数、过程、跨模式同名表的字段候选及 IR 绑定。对照普通 MySQL 的跨库查找。 |
| 文首 BOM 与光标位置 | `testCompletionBomOffsets`、`testSqlBlockPairs`、`testCurrentStatementTerminator` | 编辑器把已存在的 U+FEFF 算作一个字符。覆盖关键词按 Tab 接受和撤销、后续语句位置、中文与补充平面字符前缀、过程块关键字选区。 |
| 补全替换范围 | `replacementAndAliasSites` | 验证实际应用候选后的完整 SQL，包括中文、表情、双引号及未闭合引号、方括号、反引号及后续语句。 |
| 补全语法位置 | `replacementAndAliasSites` | 修复 AS 声明位置的字段干扰，保留 SELECT、COUNT、UPDATE SET、SHOW CREATE TABLE 和通配符 REPLACE 的引用候选。 |
| SQL Server 可省略分号的语句边界 | `sqlserver/procedure-messages.sqltest` | SELECT、UPDATE、会话设置和 EXEC 后的 PRINT、IF、RETURN、BREAK 交还过程解析器。检查 CASE、注释、方括号标识符、未声明变量、THROW 和 MERGE 的分号要求以及错误参数列表。过程内 MERGE 和 CTE MERGE 必须带真实分号，注释中的分号无效。混合 USE、建表与过程控制的整批脚本仍待支持。 |
| 方言查询与编辑器元数据 | `testDialectQueryCatalogDiagnostics` | 验证 DuckDB 的 FROM 优先查询、PostgreSQL 的 TABLE 和 VALUES 后续语句、达梦的 TOP、JOIN 和 UPDATE，检查中文列名与 UTF-16 标记位置。非本方言及无效起始语句不放宽后续检查。 |
| SQL Server 变量声明 | `sqlServerDeclarationCompletion` | 检查 DECLARE 关键字、标量和表变量模板与回编译、函数参数和返回值、过程体内的类型槽。声明新变量时不填已有变量，初始化时按 GO 批次隔离可见变量。 |
| SQL Server 转换表达式 | `sqlServerConversionCompletion` | CONVERT、TRY_CONVERT 的首参及 TRY_CAST 的 AS 后按类型补全。保留长度、逗号与样式参数，检查嵌套、限定或带引号的普通调用、函数签名和中文注释后的字节范围。 |
| SQL Server 切库和跨库引用 | `sqlserver/database-context.sqltest`、`sqlServerDatabaseSelection`、`testSqlServerDatabaseDiagnostics`、`core_test.cpp` | 覆盖 USE、方括号转义、跨 GO 的库选择、临时表存续、变量失效和三段名回指原库。对同一连接的两个库检查列候选、无效列位置、更新快照后撤销旧标记及原生 SQL 回写。 |
| SQL Server 消息与过程返回状态 | `sqlserver/procedure-messages.sqltest`、`sqlServerDeclaredVariableSpelling`、`conversion_test.cpp` | 验证 PRINT、带返回值的 RETURN、无外层 BEGIN 的过程体、条件分支及 GO 批次。检查过程参数和局部变量的引用、未声明变量、无效标量、函数中误用 PRINT、补全替换范围和同方言回写。跨方言转换遇到无映射的消息或过程状态时拒绝输出。 |
| SQL Server 表变量 | `completion_test.cpp` 中的 `@inventory` 和 `dbo.LineList` | 未输入等号或右括号时，按批次、过程和类型解析 UPDATE、INSERT 和 OUTPUT INTO 的目标列，排除已赋值列、只读参数及同名实体表。验证别名和变量成员互不串用。 |
| Gauss 系列函数脚本切分 | `gaussFunctionScriptBoundaries` | 验证函数返回类型后的 AS/IS、声明、局部函数、IF 和 CASE、斜杠后的注释、相邻 DROP 及不闭合的函数。对照 PostgreSQL 的美元引号、C 外部函数、SQL RETURN 谓词和 BEGIN ATOMIC 内的 END 别名。 |
| Gauss 系列过程脚本切分 | `gaussProcedureScriptBoundaries` | 使用 GaussDB、openGauss、MogDB 的脚本方言测试未加引号的 AS/IS 过程体、局部过程、嵌套块、分支、独立斜杠及后续 SQL 字节位置。前向声明及默认值中的 CAST、IS NULL 不计为局部过程体，内层 DECLARE 中的局部子程序不会推迟外层结束。单独 CR 后的斜杠行和普通除法分别判断。过程体缺少配对的 BEGIN 和 END 时拒绝拆出内部语句。保留 PostgreSQL 的引号过程体与 BEGIN ATOMIC 行为。 |
| SQL Server 跨库调用补全 | `sqlServerRoutinePrefixes`、`testSqlServerRoutineCompletion` | EXEC 和 EXECUTE 支持数据库与架构前缀，省略架构时从目标库提供显式架构。核对过程、标量函数与表值函数隔离，模糊前缀、参数、注释及方括号保留，采纳完成的调用再次编译。 |
| SQL Server 省略架构名 | `sqlServerOmittedSchema`、`replacementAndAliasSites` | SELECT、INSERT、UPDATE、DELETE 的 `库名..表名` 在 AST 和 IR 中保留空架构位置。验证本库字段、跨库未知默认架构、显式三段名、候选替换范围、格式化与原方言回写。 |
| 引号包围的会话变量 | `mysqlQuotedSessionVariables`、`testDesktopCompletionScope` | MySQL、MariaDB、OceanBase 和 TiDB 的 SET 赋值与后续引用，以及 MySQL 的 SELECT INTO。检查空前缀、未闭合引号、中间插入、转义、中文、账号主机、系统变量和后续 SQL。只使用当前脚本中已识别的声明。 |
| 变量名中的客户端分隔符 | `mysql/session-variables.sqltest`、`conversion_test.cpp`、`clientCommentsAndRoutineBoundaries` | 变量名中的分隔符和整行 DELIMITER 不应改变切分、格式化与同方言回写，裸变量后紧邻的分隔符仍生效。MySQL 和 MariaDB 过程脚本验证 DELIMITER @@，普通语句中的未完成系统变量仍然报错。覆盖 LF、CRLF、单独 CR 的过程边界、格式化后重解析、参数补全及 UTF-8 替换范围。与注释冲突的分隔符（如 ##）会被拒绝。对照反引号标识符末尾的反斜杠、双写反引号及字符串内的反斜杠转义。绑定参数仅识别引号外的问号。 |
| MySQL 系列例程所属库 | `mysqlRoutineMetadataFollowsOwner`、`mysql/cross-namespace.sqltest`、`testDesktopCompletionScope` | MySQL、MariaDB 和 OceanBase 的限定名例程按所属库解析同名表，显式限定可切回编辑器所在的库。模拟相关元数据快照，验证失效和异连接隔离、后续语句恢复原库。 |
| 例程闭合语句与缩进 | `routineBlockEdits` | MySQL、MariaDB、OceanBase 验证 END 和 IF 之间以及分号前有注释时的完整替换结果。覆盖 CR、LF、CRLF、非 BMP 字符、条件选区和当前行缩进。 |
| 例程内未闭合的标识符 | `mysqlRoutineCompletionScopes`、`testDesktopCompletionScope` | 在 DELIMITER 脚本中验证参数、局部变量、内层遮蔽、表、字段和过程调用，核对接受候选后的完整 SQL、后续引号以及 UTF-8 和 UTF-16 位置。仅恢复光标处的单个词法错误，字符串和注释不参与补全。 |
| MySQL 系列输出别名 | `mysqlOutputAliasScopes`、`mysql/output-alias-scope.sqltest` | GROUP BY、HAVING 和 ORDER BY 内部表达式的可见性，聚合与窗口函数限制，同名输入列优先级，嵌套查询隔离，未闭合表达式的补全恢复。 |
| 输出名称声明 | `outputNameDeclarations` | CTE、派生表、表函数及插入行列名声明不显示补全占位符。验证未完成列表、引号、递归 CTE、PostgreSQL JSON_TABLE、H2、Derby、Drill 文件表、Trino 通配符和下游查询对新列名的引用。CREATE INDEX 的列引用继续补全。 |
| 跨库和跨模式同名表 | `sameNameJoinResolution`、`sameNameJoinCompletions`、`testDesktopCompletionScope`、三个方言的 `cross-namespace.sqltest` | 检查跨库或跨模式 JOIN 的列绑定、同名字段、短限定名和完整限定名、单独引用带空格的名称、缺少字段快照及跨连接隔离。对照 PostgreSQL 先匹配表和 MySQL、SQLite 按表与列组合匹配的差异。 |
| 标识符和作用域 | `caseAndDerivedScopes`、`sqliteMixedCaseResolution`、`sqlite/identifier-scopes.sqltest` | SQLite、Trino、Spark SQL、GoogleSQL、Teradata 和 DuckDB 的别名遮蔽及跨表字段重名。对照 PostgreSQL 双引号别名。验证 SQLite 同名表在不同目录中的隔离、脚本新建表、CTE、INSERT 和 UPDATE 已赋值列。 |
| 匿名派生表 | `caseAndDerivedScopes` | 只暴露派生表输出。检查同级重名、USING 合并列、相关子查询的就近绑定，以及 SQL 未闭合时补全不生成虚构限定名。MySQL 和 SQL Server 正式解析仍要求别名。 |
| JOIN 合并列引用 | `mergedJoinReferences` | USING 和 NATURAL JOIN 的合并列可直接补全。验证二次连接后重名、ON 可见子树、带引号的列、部分目录及表别名限定。 |
| PostgreSQL 位置参数边界 | `postgresParameterTokens`、`postgresParameterBoundaries`、`postgresql/prepared.sqltest` | 从 15 开始，编号与未加引号的名称相连时，词法检查标明完整范围，绑定前也会提示。保留 14 版规则，隔离注释、引号、美元字符串和列名中的美元符号。 |
| PostgreSQL 数组类型 | `postgresArrayBounds`、`postgresArrayParameters`、`postgresql/array-bounds.sqltest` | 检查 ARRAY、带长度和多维方括号、函数签名、显式转换和未完成语句的参数提示。原文范围含长度，回写规范化为方括号，不强制数组大小。 |
| PostgreSQL 关系列别名 | `postgresRelationColumnAliases`、`postgresql/relation-column-aliases.sqltest`、`outputNameDeclarations` | 基表和 CTE 引用可独立重命名前几列。检查名字遮蔽、位置绑定、主键和唯一键、缺失元数据、超长列表、重复标签、格式化和 SQL 回写。 |
| 补全标识符回写 | `catalogIdentifierRoundTrips` | PostgreSQL、Oracle、MySQL、MariaDB、TiDB、OceanBase、SQLite、SQL Server 各 32 个列名。逐个应用候选、重新解析，验证字段绑定位置和后续 WHERE，包含与参数、关键字、注释和时间表达式冲突的名称。 |
| 递归 CTE 工作表 | `recursiveMemberCompletion`、`compiler_test.cpp`、`recursive-working-table.sqltest` | 验证递归成员的表名与列、种子查询隔离、同名基表遮蔽、错误列诊断、IR 工作表引用和原方言回写。仅覆盖单个直接递归成员，不推断互递归、多个递归成员或扩展方言。 |
| 未写完的多段 CTE | `incompleteCteScopes` | 在分析副本中补齐缺失的主查询，测试嵌套 WITH、同名遮蔽、递归、自关联、行尾注释、不完整谓词和跨语句隔离。原始输入仍由正常解析器报错。 |
| 已闭合 CTE 的后续错误 | `incompleteCteScopes` | 主查询停在 FROM、JOIN、ORDER BY 或后续 CTE 尚未写完时，仅使用解析器确认的顶层 CTE 范围恢复。验证五种方言、递归前向引用、中文注释与光标两侧的原文位置。 |
| 过程块折叠及配对 | `foldProceduralPairs`、`testSqlBlockPairs` | 词法配对复用于折叠和光标高亮。验证 MySQL 自定义分隔符、Oracle 嵌套循环、SQL Server TRY/CATCH 与 GO、PostgreSQL DO 和 PL/pgSQL 美元体。排除字符串、注释、事务起点、标量 IF 和错配后缀。 |
| 标识符首字母排序 | `identifierInitials` | 对照同优先级下的精确名称、字面前缀、下划线词首、驼峰、普通子串和离散字符。核对缩写的高亮下标以及带限定名的原始插入文本。 |
| 大目录候选 | `truncatedCatalogPrefixes` | 前方有大量模糊匹配时，为精确名称及直接前缀各自保留候选。覆盖表、函数、存储过程和其他数据库同名前缀的隔离。 |
| 宽表字段与重名列 | `wideColumnPrefixes` | 缩小目录预算，检查 SELECT、UPDATE SET、INSERT 的后部字段、已赋值列排除、字面前缀与模糊匹配、JOIN 限定符和扫描上限。在 512 列带长注释的宽表中限制为 4 条候选，验证直接查询、派生表和自连接在目录销毁后仍保留末列的注释和插入文本。 |
| SQL Server 临时表和变量选词 | `testSqlServerTokenSelection` | Qt 离屏双击验证 #、##、@ 和 @@ 前缀。覆盖中文、非 BMP 字符、数字、方括号内转义、嵌套注释、字符串、MySQL 对照。超过 256 Ki 个 UTF-16 码元时沿用 Qt 默认选词。 |
| 函数补全与已有参数 | `completionCallBoundaries`、`testDesktopCompletionScope` | 12 个方言通过词法单元识别已有左括号。覆盖换行、注释内括号、嵌套注释、MySQL 井号注释、分号边界、中文和表情字符，另测 CALL、UNNEST。SQL Server 跨库表值函数使用显式架构消除同名歧义，不替换点号后的注释。直接手写省略架构的表值函数调用仍不在语法范围内。 |
| PolarDB PostgreSQL 提示注释 | `polarDbQueryHints`、`polarDbHintStatementSources`、`polardb-postgres/query-hints.sqltest`、`optimizer_test.cpp` | 仅在该方言识别 `/*+ … */`，保留提示位置，验证词法隔离、语义诊断、脚本切分、格式化及参数检查。未解释服务端提示内容。SQL 转换、重新生成和本地优化遇到这些提示时报告不能保留其语义，避免静默丢弃。 |
| SQL Server 内联表值函数 | `sqlServerInlineTableFunctions`、`sqlserver/inline-table-functions.sqltest`、`conversion_test.cpp` | 解析 CREATE、ALTER 和 CREATE OR ALTER 的 RETURNS TABLE [AS] RETURN 查询。验证函数体内的参数、表别名与 CTE，跨 GO 的 FROM、APPLY 返回列和旧签名遮蔽，展开未知星号时保留不确定性。同方言输出可回读，缺少跨方言映射时拒绝生成。内联函数可识别 WITH SCHEMABINDING、ENCRYPTION，检查物理表名是否含架构，区分嵌套 CTE 和派生表。未覆盖多语句返回表变量、服务端权限和依赖对象绑定状态。 |
| SQL Server 删除例程后的补全 | `sqlServerInlineTableFunctions`、`sqlserver/inline-table-functions.sqltest` | DROP FUNCTION 和 DROP PROCEDURE 对当前脚本内的定义与输入快照同时生效，按库、架构和对象类别隔离。删除后不再提供旧的函数、过程或返回列，重新创建后使用新签名。未建模的事务回滚沿用保守失效策略，不推断服务端最终状态。 |
| SQL Server 临时表物理名 | `sqlServerPhysicalTemporaryNames` | 从补全列表排除 tempdb 中超出局部名称长度的内部表名。按字符检查上限，保留全局临时表、脚本中声明的尾部下划线和省略架构的双点。不根据物理后缀猜测其他会话的对象。 |
| SQL Server 临时表查找 | `sqlServerSelectInto`、`sqlserver/select-into.sqltest`、`replacementAndAliasSites` | 脚本内 # 和 ## 临时表统一解析到 tempdb.dbo，保留原始名称和省略的架构。验证限定名、跨 GO、别名、UPDATE、INSERT、删除后重建、旧缓存遮蔽和远端隔离。补全副本允许输入单独的 #、## 或未闭合的方括号，实际解析仍拒绝缺少名称的标记。未验证跨会话全局临时表或动态 SQL 的生命周期。 |
| SQL Server 投影建表 | `sqlserver/select-into.sqltest`、`sqlServerSelectInto`、`sqlServerTemporaryNameBoundaries` | 从 SELECT、CTE、星号和集合查询推导普通表、# 和 ## 临时表的列。检查 INTO 的源位置、建表写入分类、列名冲突与缺失、跨 GO、删除重建、已声明的类型宽度、原方言回写和跨方言拒绝。 |
| 批量补齐分组字段 | `groupingExpansion` | 在五种方言中把 GROUP BY 候选写回后重新编译。只处理当前 SELECT 中已绑定的直接列和聚合函数。至少需要两个不同的分组字段。测试引号、同列去重、CTE 和子查询作用域。通配符、窗口、计算表达式、未解析列和已有分组项不触发该片段。 |
| 分组与排序补全 | `replacementAndAliasSites` | PostgreSQL、MySQL、SQL Server、Oracle、SQLite、H2 在没有 WHERE 的 GROUP BY、HAVING、ORDER BY 中按表达式提示字段。对照 FROM 后的逗号，覆盖子查询、限定列及函数参数。 |
| 语句片段优先级 | `statementSnippetBoundaries`、`testDesktopCompletionScope` | 语句开头完整输入 sf 时优先提供查询片段并选中表名。验证同名函数、光标右侧仍有标识符、已有 FROM 子句、关闭片段、中文及非 BMP 前缀。 |
| 客户端参数与补全 | `testClientParameterCompletion`、`completionKeepsParameterOffsets` | 验证 MySQL、MariaDB、TiDB 的模板和编号参数，以及 SQL Server 的问号参数。覆盖参数后同一条查询和下一条查询的字段、中文参数的 UTF-8 偏移、字符串、注释、片段与存储过程。只改补全使用的副本。 |
| 片段内补全与 Tab 导航 | `testSnippetCompletionTabStops` | Windows 换行、中文与表情混排时，接受表名后继续跳到字段、空占位符和最终位置。撤销或替换文档后不再跳到旧位置。 |
| 查询作用域与列注释 | `testScopedCompletionComments` | 在 IRIS、Caché、PostgreSQL 的别名遮蔽、未完成 JOIN、UNION 及多条 SQL 下验证候选列来源和中文注释，检查弹窗的注释角色、摘要和悬浮说明。 |
| 查询库片段替换 | `testSnippetReplacementBoundaries` | 验证组合字符与预组字符的等价匹配，非 BMP 字符、未闭合多词名称和紧邻新输入前缀的 WHERE。检查 MySQL 查询引用未闭合、只输入一个右花括号、名称含空格、相邻引用、WHERE、行内注释和下一条 SQL。注释和字符串内不提供片段。 |
| INSERT 投影列对应 | `testInsertProjectionPairs`、`testInsertStatusAfterDiagnostics` | 验证显式目标列与 SELECT、VALUES 的双向定位、空位、子查询、数组、集合查询、TOP、DISTINCT ON、中文及表情偏移。遇到星号时停止推断后续列。异步诊断更新后保留提示，离开对应位置恢复最近检查结果。 |
| 查询投影的字段注释 | `derivedColumnComments` | PostgreSQL、MySQL、SQL Server 和 SQLite 的直接字段、重命名、多层 CTE、星号和 JOIN 按 IR 绑定获取字段注释。表达式和集合运算不按名称猜测。继承的注释超过预算时仍提供字段名。 |
| 写入和 DDL 的字段注释 | `testTargetColumnComments` | 为 SQL Server、MySQL、PostgreSQL 构造两张同名字段且注释不同的表。验证 JOIN、UPDATE、INSERT、删除列、索引和外键候选显示目标列的中文注释，插入文本只包含字段名。另测金仓及 CTE、派生表补全。未验证服务器端注释采集。 |
| 编辑器列作用域 | `testDesktopCompletionScope` | 通过异步控制器核对 MySQL、PostgreSQL 的 CTE 遮蔽、JOIN 歧义列、已赋值目标列和重命名的列，检查界面不再补回被排除的字段。 |
| 查询字段补全带表别名 | `explicitAliasColumnCompletion`、`testDesktopCompletionScope`、`unifiedSettingsCategoriesTabsAndAtomicSave` | 验证开关保存、当前作用域与外层别名、CTE、带引号的字段和标识符中途替换。已输入别名时不重复插入，未命名的来源和写入目标沿用原规则。 |
| ClickHouse 数组函数 | `clickHouseArrayLambdas`、`clickHouseLambdaCompletion`、`clickhouse/array-lambdas.sqltest` | 校验 arrayMap、arrayFilter、arrayExists、arrayAll、arrayFirst、arrayLast 及两个索引函数的箭头参数、嵌套遮蔽、数组字面量、类型、补全和格式化。只比较已知字面量长度，不推测运行时长度，不支持任意函数的箭头表达式或跨库生成。 |
| ClickHouse 标量 WITH | `clickHouseScalarScopes`、`clickHouseWithCompletion`、`clickhouse/scalar-with.sqltest` | 保留先前标量声明和普通 CTE 的作用域，表达式引用保留定义位置，不复制子树。覆盖嵌套遮蔽、重复声明和 merge 补全。不涵盖 WITH 内的 lambda 定义、前向引用或服务端自由变量解析。 |
| ClickHouse 动态表来源 | `clickHouseMergeSources`、`clickhouse/merge-source.sqltest` | 解析 merge 的字符串表名模式及可选库名，保留参数范围，排除同名物理表。支持别名与连接。模式实际匹配的表、字段和正则有效性由服务端确定。未覆盖动态参数或 REGEXP 库名。 |
| MySQL 切换数据库后的补全 | `mysqlRoutineMetadataFollowsOwner` | 用离线快照测试 USE 后的 FROM、SHOW TABLES、再次 USE 和系统视图字段。仅提供同一连接、驱动及服务身份的有效数据库，排除失效快照，保留当前库对未限定表的绑定。 |
| 联邦目录补全 | `testDesktopCatalogCompletion` | Trino、Doris、StarRocks 覆盖同名模式隔离、未加载的目录、失效快照、注释、关键字、分隔符转义，验证光标在名称中间时保留后续 WHERE。 |
| 多字节替代引号 | `scriptDelimitersInsideTokens`、`compiler_test.cpp`、`completion_test.cpp` | 对照 2、3、4 字节定界符、错配、文本中的分号和注释、原方言回写，以及动态 SQL 完整和未闭合字面量的替换位置。 |
| Oracle 客户端脚本 | `oracleAnonymousScriptBoundaries`、`oracleBatchAndCommentLayout` | 对照带局部过程、标签、嵌套块、CASE、替代引号的匿名块、缺失外层 END 的反例，以及多行除法和带注释的斜杠分隔行。覆盖 LF、CRLF 和单独 CR。五千行包体用于防止反复扫描已读内容。 |
| 瀚高包分隔行 | `highGoLegacyCompatibility` | 瀚高 9.0 的包声明在斜杠后允许单行注释、同一行闭合的块注释，保留后续查询。带数字的斜杠行继续报错。 |
| 独立注释与尾注 | `projectionCommentLineBoundaries` | 对 MySQL、PostgreSQL、Oracle、SQL Server 的三种预设和 CR、LF、CRLF 输入验证独立行的单行及块注释保留行边界，字段尾注仍在原字段所在行，并核对重复格式化及重新编译。 |
| 别名和行尾注释对齐 | `projectionAliasAndCommentLayout` | 在四种方言的 SELECT 中分别验证 AS、隐式别名、连续行尾注释的开关和重复格式化。检查 ClickHouse 表名及别名原始大小写。 |
| 格式化注释保真 | `oracleBatchAndCommentLayout` | 六个方言、三种预设、两种逗号位置。检查行尾注释、最后一条语句、注释中的空格和制表符。再次格式化结果应保持不变。 |
| 长 SQL 文件 | `testLongFailedSqlExport` | 验证 MySQL 超过 256 KiB 的语句保留末尾含分号的多字节文本。用临时 SQLite 库验证执行失败后导出完整语句，超限时显示未导出条数。 |
| 文件预处理 | `testSqlFileDirectiveLexing` | 验证 SQL*Plus 命令及文件包含跳过多行文本、带引号标识符、美元引号和嵌套注释。用临时目录测试真实的嵌套包含与循环引用，不执行 SQL。 |

Oracle 匿名块缺少斜杠时，仅在过程解析器确认外层 END 和分号后才单独切出。包、函数和存储过程与后续 SQL 连用时仍需独立的斜杠行。斜杠后支持单个行注释或单行块注释，前一条语句应以分号结束。

SQLite 相关子查询按别名和字段名一起匹配。内层同名来源没有该列且元数据完整时，继续向外查找。只输入点号时先展示最近一层，输入字段前缀后可匹配外层独有列。已用内存 SQLite 验证 `sqlite/identifier-scopes.sqltest` 中的 7 个正反例。

这里的查询名称按各方言现有规则折叠 ASCII 字母，保留标识符原始拼写。不推断服务端自定义排序规则。SQLite 内存目录将二段名的第一段作为当前连接内的模式名，不自动发现新附加的文件。

同名基表的命名空间规则覆盖 MySQL、MariaDB、TiDB、OceanBase MySQL、PostgreSQL、Oracle 和 SQLite 基础方言。只写短表名时从已解析的元数据获取所属库或模式。另测了瀚高 MySQL 兼容模式下的跨模式引用。SQL Server 跨库连接中未设置别名的同名表，以及其他扩展方言的名称冲突仍待验证。SQLite 短表名指向整个连接输入时支持 USING 和 NATURAL 的合并键，混合多个别名的复杂连接、重复显式别名及通配符冲突仍需单独验证。

跨目录测试使用内存快照，覆盖目录与模式分别存储或以 `catalog.schema` 保存的形式，不测试连接驱动和在线刷新。

PostgreSQL 命名关系的列别名支持限于 FROM 数据源，未扩展写入目标的语法或跨方言改写。
补全恢复不臆测缺失的表名。若当前 CTE 自身的 FROM 没有数据源，或依赖尚未写完的后续 CTE，字段仍可能无法推断。仅顶层 WITH 支持按解析器记录的完整定义截断后续错误。

宽表补全对已有内存目录按键入内容筛选。未输入前缀时保留原扫描限制，输入后可检查到列推断预算（默认 32,768 列）和目录预算两者中的较大值，弹窗候选总上限不变。此项不扩大语义分析的列数上限，也不读取在线目录。

原生 SQL Server 的 USE 只更新分析上下文中的库。测试包括独立语句、无分号的后续查询及批次开头 USE 后接 PRINT。在仅输出消息的批次后输入 GO，下一批的 JOIN 字段补全保留所选库。跨库检查依赖已加载且有效的元数据。未连接服务器核对用户在目标库的默认架构、权限或排序规则。控制流内部切库和链接服务器仍未覆盖。

SQL Server 未知目标库默认架构时，补全可插入显式架构，语义分析不推测远端字段。此处未覆盖链接服务器、DDL 和表达式中省略架构名的所有用法。

Gauss 系列用例验证客户端脚本切分。Gauss 系列的未加引号函数体和过程体仍需单独验证完整过程语法、语义及服务端行为。
SQL Server 投影建表的推断范围限于当前脚本和已知对象。未接入 `INTO ... ON 文件组`、跨会话的全局临时表发现或完整的 IDENTITY 继承规则。

- `foldNamedRegionsAndJoins`、`testNamedSqlFolds` 覆盖独占一行的命名注释区域、嵌套查询中多行 JOIN 的结束位置和编辑器立即折叠、后台折叠。引号和美元字符串内的伪标记、未闭合区域不生成命名折叠。禁用折叠时快捷操作也不应隐藏正文。

- `testInsertProjectionPairs`、`testInsertStatusAfterDiagnostics` 检查未闭合的多行 VALUES、MySQL 分区目标与 ROW、PostgreSQL OVERRIDING、SQL Server TOP、表提示及 OUTPUT INTO。只标记显式目标列和对应表达式，输出目标列表不参与匹配。
- `wideCteCompletionAndDepthBudget` 覆盖 PostgreSQL、Greenplum 和 Cloudberry 超过 5000 个词法单元的 CTE，用尾列补全和替换范围检验列传递。300 层括号应返回资源上限诊断。本用例仅覆盖本地前端。

- `clientTemplateLayout` 对四种方言的单列、星号与限定星号执行三种预设的幂等检查。格式化器只原样保留 `${name}`、`#{row.id,jdbcType=BIGINT}` 这类客户端模板，保留源映射，不替换变量、不放宽执行语法。MySQL 按方言保留井号行注释，后续文字不能移出注释。

- `unfinishedSelectBoundaries` 保留编辑中相邻顶层 SELECT 原有的换行，包含块注释和不同换行符。只对排版生效，不增加分号或改变执行切分。另验证集合运算、INSERT SELECT 和派生表。

- `configuredSectionBreaks` 对比保留空行上限与语句间空行。覆盖行尾注释、单独注释、过程体、不同换行符与重复排版，语句间预设空行和原文保留行数取较大值。

- `testCompletionOverlayLifetime` 同时测试编辑器自身和外层容器承载的候选列表。编辑区收窄至不足一行、只读切换、隐藏或光标不动仅更改选区时，旧候选不能遮挡其他面板或截获 Tab。使用手工送达的延迟结果检查恢复行为。

- `incompleteQueryScopes` 还检查光标之前已闭合的派生表和 CTE。内层条件缺少最后一个操作数时，仅在补全副本中以等长空白掩蔽一个悬空词法单元。补全保留外层投影、注释、中文和表情后的替换位置，排除内层别名；正常语法检查仍报错。

- `foldSharedLineKeepsFollowingSql` 和 `testNamedSqlFolds` 对比立即折叠与后台轮廓。多行 IN 列表、派生表、块注释或 CASE 末行还有其他 SQL 时，该行保持可见。结构范围仍包含闭合符，单独的右括号和 MySQL 的 END$$ 仍能折叠。

## 本地运行

在仓库根目录使用已启用本地编译器的构建目录，测试只使用内存目录或项目测试库。

```sh
cmake --build build --target quesail-sql-syntax-tests quesail-sql-tests quesail-sql-completion-tests quesail-tests quesail-workbench-regression-tests
build/src/sql/compiler/quesail-sql-syntax-tests tests/sql/syntax/postgresql/grouping-context.sqltest
QT_QPA_PLATFORM=offscreen build/quesail-workbench-regression-tests testSqlFileDirectiveLexing testSnippetReplacementBoundaries testDesktopCompletionScope testDesktopCatalogCompletion testEditorSyntaxLocations
ctest --test-dir build -R '^quesail-(sql-(syntax|foundation|completion)|workbench-regression|core)$' --output-on-failure
```

语法测试会按目录自动发现新文件。新增 SQL 用例无需改 CMake。运行单文件时保留方言父目录，方便测试器选择正确的前端。
