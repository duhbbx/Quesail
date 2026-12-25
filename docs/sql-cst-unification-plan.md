# SQL 单引擎 CST + 零拷贝 AST 视图统一路线图（Phase K）

> 基线：`origin/main` `eb58c4f9c`（Phase J2 完成，SQLite + PostgreSQL 严格 CST 灰度默认开启，`17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` 一致性、`16/16` 门禁全部通过）。

## 1. 设计目标

彻底回归 **rust-analyzer / Roslyn / SwiftSyntax** 目标范式：

1. **全仓唯一解析器**：由主 `Parser`（已覆盖 80+ 方言及全部 17,659 条夹具）原生直接产出细粒度、字节无损的 `CstEventStream → GreenNode/RedNode`。
2. **AST 只是 CST 上的零拷贝视图**：语义分析、lowering、诊断、格式化、补全、大纲、转换直接消费 `cst::SyntaxRef`（[zero_copy_ast.hpp](../include/quesail/sql/cst/zero_copy_ast.hpp)）产出统一 `ModelProgram`。
3. **物理删除旧 `ASTContext`**：删除 `Compilation::ast`、`Compilation::statements`、`Compilation::recoveredStatements`、`RoutineAst` 以及过渡期双轨胶水（`cst_graduated_policy.*`、`DirectCstParser` 校验白名单）。

## 2. 精确盘点基线（`origin/main` `eb58c4f9c`）

### 代码规模分布
| 目录 | 文件数 | 总行数 |
|---|---:|---:|
| `src/sql/compiler/`（含子目录） | 389 | 217,470 |
| `src/sql/compiler/frontends/` | 118 | 48,555 |
| `src/sql/optimizer/` | 74 | 53,732 |
| `src/sql/lsp/` | 3 | 2,975 |
| `src/sql/capi/` | 2 | 1,721 |

- **外部层旧 AST 依赖已清零**：`apps/`、`src/core/`、`src/drivers/`、`src/sql/optimizer/`、`quesail_sql_ide` 均为 **0 引用**（门禁 `[16/16]`）。
- **`Parser::` 解析器本体**：`212` 个文件、**`95,478` 行**；已有 `cstRecorder_` 与 `CstSpanGuard` 钩子（`parser.cpp`: 59、`dml.cpp`: 33、`parser_clauses.cpp`: 26、`ddl.cpp`: 19、`routine.cpp`: 9 等）。
- **内部仍接触旧 AST 符号（`.ast` / `->ast` / `ASTContext` / `.statements` / `recoveredStatements` / `RoutineAst`）的文件**：`56` 个（按 `SelectStatement` / `DdlSyntax` 计入解析器与 `frontends/` 共 `192` 个）。

### 5 个同心圆分层
1. **Ring 1 — 外围消费者（Phase K1–K2 优先清零）**
   - `embedded_sql_literal_check.cpp`（Phase K1 清零）
   - `completion_provider_scope_symbols.cpp`（Phase K1 清零）
   - `query_inspection.cpp` 的 `validateAgentSelectExpressions` / `extractAgentSelectTables`（Phase K1 切 `ModelProgram`）
   - 剩余：`formatter_ast_hints.cpp`、`outline.cpp`、`ide_outline_bridge.cpp`、`ide_routine_bridge.cpp`、`scope_resolver.cpp`、`completion_recovery_scopes.cpp`、`completion.cpp`、`query_inspection.cpp`（`query_safety` 辅助函数）
2. **Ring 2 — 工具 / CFG / 转换 / 脚本上下文（Phase K2）**
   - `procedural_cfg_builder.cpp`、`procedural_flow_view.cpp`、`conversion.cpp`、`conversion_internal.hpp`、`conversion_script.cpp`、`script_context.cpp`、`symbol_info.cpp`、`symbol_info_rename.cpp`
3. **Ring 3 — 主 `Parser` 原生 CST 事件发射（Phase K3）**
   - `parser.hpp` / `parser.cpp` / `parser_clauses.cpp` / `dml.cpp` / `ddl.cpp` / `ddl_alter_index.cpp` / `joins.cpp` / `merge.cpp` / `query_extensions.cpp` / `routine*.cpp` / `frontends/*.cpp`
   - 扩展 `include/quesail/sql/cst/zero_copy_ast.hpp` 覆盖全量方言节点视图。
4. **Ring 4 — 核心 Lowering 与 Dump（Phase K4）**
   - `model_select.cpp` / `model_select_clauses.cpp` / `model_select_commands.cpp` / `model_dml_ddl.cpp` / `model_ddl.cpp` / `model_ddl_lowering.cpp` / `model_dialect_statements.cpp` / `model_syntax_bridge.*`
   - `dump.cpp` / `dump_query.cpp` / `dump_ddl.cpp` / `dump_ddl_objects.cpp` / `dump_internal.hpp`
   - `routine_semantic*.cpp` / `routine_emit.cpp` / `routine_printer.cpp`
5. **Ring 5 — 物理删除旧 AST 与双轨胶水（Phase K5）**
   - 删除 `ASTContext`、`Compilation::ast`、`Compilation::statements`、`Compilation::recoveredStatements`、`RoutineAst`
   - 删除过渡期 `cst_graduated_policy.*` 与重复的绑定胶水。

## 3. 五阶段执行计划与验收标准

| 阶段 | 核心动作 | 验收指标 |
|---|---|---|
| **Phase K1+K2A+K3A**（已交付 `68792fdce`） | 迁移 `embedded_sql_literal_check`、`completion_provider_scope_symbols`、`completion`、`conversion`/`conversion_script`、`query_inspection`（agent 校验 + `ModelStatement` 重载）；抽离 `cst_graduated_policy.{hpp,cpp}` 并瘦身 `compile_driver.cpp`/`cst_model_lowering.cpp`；在 `[16/16]` 新增内部编译器旧 AST 消费者棘轮门禁（`1,239/47 → 1,194/39` 文件）；主 `Parser` 补齐 `CaseExpression` 细粒度 CST span 并验证 5 大方言无损细粒度 CST | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、`16/16` 门禁 |
| **Phase K2B**（已交付 `353e82952`） | 外部层 `Compilation::statements` 全面清零（`editor_diagnostics`、`federated_query_pane`、`apps/tools/federate`、`apps/sql/main`、`agent_server_query`、`query_parameters`、`agent_review`、`query_safety`，同时修复 strict-CST 毕业方言下核心层读空 `statements` 的缺陷）；补齐 `ModelTable::sourceRange`、`ModelDdl::nameOrigin`、`BasicPartitionOperation::targetsRange`、`BasicOracleStorage::nameOrigin`；`query_inspection` 移除全部旧 `SelectStatement`/`DdlSyntax`/`QualifiedName` 重载；`conversion`/`conversion_script`/`ConversionChanges` 全面切至 `ModelProgram`；`[16/16]` 外部新增 `Compilation::statements` 硬零封口门禁，内部消除 CST 假阳性并收紧棘轮至 **`1,144/35`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、核心安全/Agent/参数单测全绿、`16/16` 门禁 |
| **Phase K2C+K3B**（已交付 `afc538fe9`） | 格式化器（`formatter_ast_hints.{hpp,cpp}` + `cst_formatter_driver.cpp`）100% 迁至 `ModelProgram`（补齐 `ModelProjection` 通配符关键字范围与 `BasicDamengIdentityInsert::tableOrigin`），将 `formatter_ast_hints.{hpp,cpp}` 纳入 `[16/16]` `IDE_FILES`/`IDE_HEADERS` 硬零封口；主 `Parser` 补齐 `CAST(...)` `FunctionCall` 细粒度 CST span 并扩展 5 大方言全子句细粒度 CST 无损往返校验；棘轮收紧至 **`1,132/33`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、`16/16` 门禁 |
| **Phase K2D**（已交付 `7cc495605`） | 移除 `populateCompilationFromGreen` 中的 `comp.statements` 占位构造实现真正零 `SelectStatement` 的 strict-CST 编译（`cst_model_lowering.cpp` `3 → 0`）；升级 `scope_resolver_cst_recovery.{hpp,cpp}` 支持显式 CTE 列清单、投影别名与 FK join hints，删除 `scope_resolver.cpp` 全部 `recoveredStatements` 回退路径（`5 → 0`）；清理 `query_inspection` 中死代码 `inspectRecoveredProjection`（`95 → 91`）；棘轮收紧至 **`1,120/31`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、`16/16` 门禁 |
| **Phase K2E**（已交付 `91f48b80d`） | 删除 `Completer::recoveredAstScope`（`completion.cpp` `1 → 0`、`completion_recovery_scopes.cpp` `3 → 0`，全部 18 个补全文件零旧 AST）；删除 `query_inspection.{hpp,cpp}` 中全部剩余 4 个非过程 SQL AST 辅助函数（`91 → 82`，现仅余 `RoutineAst`）；升级 `scope_resolver_cst_recovery.{hpp,cpp}` 新增 `inferCteColumnsFromBody` 与 `collectCteDefsFromTokens`（支持嵌套 `WITH`、`SELECT *`、残缺 CTE 体列推断与同名基表防泄漏）；将 `recoveredStatements` 升入 `[16/16]` 硬零 `IDE_LEGACY_AST_RE` 并收紧棘轮至 **`1,107/29`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、`16/16` 门禁 |
| **Phase K2F**（已交付 `566010272`） | `outline.cpp`（`2 → 0`）切换至 `ide_outline_bridge::outlineAstSingleStatement`，将 `Compilation::statements` 升入 `[16/16]` 硬零 `IDE_LEGACY_AST_RE` 封口全部 46 个 `IDE_FILES` + 21 个 `IDE_HEADERS`；`RoutineModel` 新增 `rootBody`，迁移 `sqlserver_control_flow.cpp`（`3 → 0`）与 `sqlserver_dynamic.cpp`（`1 → 0`）退出旧 AST 追踪；扩展 `cst_fine_grained_test.cpp` 主 `Parser` 细粒度无损 CST 校验覆盖 `SetOperationClause`/`WindowClause`/DML/DDL；棘轮收紧至 **`1,102/26`** 文件并同步收紧行数基线 | `17,659/17,659` 夹具、`173/173` SQL CTests、`140/140` parity、`16/16` 门禁 |
| **Phase K3C+K4A**（已交付 `1546c8d15`） | MySQL 正式毕业开启 strict-CST 默认路径（`sqlite` + `postgresql` + `mysql` 三大方言齐毕业，`cst_graduated_policy.{hpp,cpp}` 统一为 `isGraduatedDialectEligible`，新增 10 条 MySQL parity 用例至 `150/150`）；`dump_internal.hpp`/`dump_ddl.cpp`/`dump_query.cpp`/`dump.cpp` 全部 18 处标识符查找切至 `model_detail::syntaxIdent`（清零 3 个文件，`-18` refs）；移除公开 `buildProceduralCfg(const RoutineAst &)` 重载（`procedural_ir.hpp` 彻底零 `RoutineAst`）；补齐 `zero_copy_ast.hpp` 全部 10 个零拷贝类型视图并新增主 `Parser` CST 往返单测；棘轮收紧至 **`1,083/23`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`150/150` parity、`16/16` 门禁 |
| **Phase K3D+K4B**（已交付 `48e581d6f`） | SQL Server 与 MariaDB 正式毕业开启 strict-CST 默认路径（**5 大核心方言齐毕业**：`SQLite` / `PostgreSQL` / `MySQL` / `MariaDB` / `SQL Server`；parity 用例 `150 → 165` 并新增主 `Parser` `GreenNode → lowerCstToModel` 端到端一致性证明）；`RoutineModel` 通过 `RoutineModelSyncGuard` 提升元数据并迁清 `procedural_flow_view.cpp`（`2 → 0`）与 `procedural_cfg_builder.cpp`（`10 → 0`），全部 CFG / 数据流 / T-SQL 控制流模块零 `RoutineAst`；棘轮收紧至 **`1,071/21`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`165/165` parity、`16/16` 门禁 |
| **Phase K3E+K4C**（已交付 `7f45cc398`） | Oracle 正式毕业开启 strict-CST 默认路径（**6 大核心 SQL 引擎全部毕业**：`SQLite` / `PostgreSQL` / `MySQL` / `MariaDB` / `SQL Server` / `Oracle`；`canonicalCstIdent` + `bindColumnName` 支持 Oracle 未引号标识符大写折叠与 `FROM`/`AS` 守卫；parity 用例 `165 → 175`）；主 `Parser` `GreenNode → lowerCstToModel` 端到端一致性扩展至 6 引擎 × 8 语法形态（**48 条断言**）；抽离 `conversion_report.hpp` 释放 `conversion.hpp` 行数余量（`798 → 772`）；`RoutineModel::decl` + `routineSignature(const RoutineModel &)` 迁清 `script_context.cpp`（`1 → 0`，非 `routine*.cpp` 仅余 7 个文件）；棘轮收紧至 **`1,070/20`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`175/175` parity、48 条主 `Parser` lowering、`16/16` 门禁 |
| **Phase K3F+K4D**（已交付 `5cae52edc`） | `TiDB` 与 `OceanBase` 毕业开启 strict-CST 默认路径（**8 大 SQL 引擎齐毕业**；parity 用例 `175 → 185`）；在 `isGraduatedDialectEligible` 放开高频业务子句（`SELECT DISTINCT`、`IS [NOT] NULL`、`BETWEEN`、`LIKE`、`IN (list)`）直连零 `ASTContext` 快路径；抽离 `lowerSubqueryExprRef` 统一主 `Parser` 与 `DirectCstParser` 子查询布局并扩展主 `Parser` `GreenNode → lowerCstToModel` 至窗口函数/派生表/相关 `EXISTS`/核心 DDL（`48 + 25` 条断言）；删除死函数 `outlineAstQueryCount`（`ide_outline_bridge.cpp` `16 → 15`）并迁移 `inspectRoutineBodyCacheInfo` 至 `RoutineModel`（`query_inspection.cpp` `82 → 77`）；棘轮收紧至 **`1,064/20`** 文件 | `17,659/17,659` 夹具、`173/173` SQL CTests、`185/185` parity、73 条主 `Parser` lowering、`16/16` 门禁 |
| **Phase K3G+K4E**（已交付 `949fe3174`） | `Snowflake` 与 `H2` 毕业开启 strict-CST 默认路径（**10 大 SQL 引擎齐毕业**，大写折叠收敛至 `dialectParserTraits.unquotedIdentFoldsUpper` SSOT；parity 用例 `185 → 195`）；在 `isGraduatedDialectEligible` 放开 **`GROUP BY` / `HAVING` + 核心聚合（`COUNT`/`SUM`/`AVG`/`MIN`/`MAX`）**（`UNION` 暂保留保守回退待 Phase K4F 补齐 set-op 类型合成与列数校验）；扩展主 `Parser` `GreenNode → lowerCstToModel` 至 **125 条断言**（10 引擎基础 + 扩展窗口/子查询/DDL + `ALTER TABLE`/`CREATE VIEW`/`CREATE INDEX`/`VALUES`/UPSERT）；抽离 `routine_decl_meta.hpp`（`conversion.hpp` 降至 759 行），在 `RoutineParser::parse` 同步 `RoutineDeclMeta`，批量迁清 `query_inspection.cpp` 7 个函数与 `ide_outline_bridge.cpp` 2 个函数；棘轮收紧至 **`1,018/20`** 文件（`-46` refs） | `17,659/17,659` 夹具、`173/173` SQL CTests、`195/195` parity、125 条主 `Parser` lowering、`16/16` 门禁 |
| **Wave 1 契约冻结**（已交付 `b64a23404`） | 冻结全仓统一 CST 契约：在 [syntax_tree.hpp](../include/quesail/sql/cst/syntax_tree.hpp) 新增 15 个通用方言/命令/类型/过程体 `SyntaxKind`（同步 `syntaxKindName` / breadcrumb / `syntaxKindPriority`），在 [zero_copy_ast.hpp](../include/quesail/sql/cst/zero_copy_ast.hpp) 补齐全部 16 个零拷贝 `SyntaxRef` 视图并新增契约单测；产出机器校验的 10 分片互斥并发清单（[wave2-shards.json](../scripts/wave2-shards.json) + [check-wave2-shards.py](../scripts/check-wave2-shards.py) + [sql-cst-wave2-shards.md](sql-cst-wave2-shards.md)），覆盖 152 文件 / 96,334 行、0 重叠、10 个冻结文件 | `check-wave2-shards.py` OK、`cst_fine_grained`、`17,659/17,659` 夹具、`173/173` SQL CTests、`195/195` parity、`16/16` 门禁 |
| **Wave 2 并发 10 分片**（已交付 `0544e395b`） | 10 个互斥子 Agent 并发执行、零冲突按 A→B→C 三层合入（131 文件修改）：Tier A（Shards 1–6，112 文件）补齐 80+ 方言前端 + 核心查询/表达/JOIN/时态/DML/DDL/MERGE 细粒度无损 CST span（`parser.cpp` `2535→2527`、`ddl.cpp` `1836→1832`、`dml.cpp` `1749→1747`）；Tier B（Shards 7–8，6 文件）新增 `SyntaxRef` 零拷贝降级描述符与 CST 优先检查（`model_select.cpp` `3572→3566`），并将 `ide_outline_bridge.cpp`（`13→2`）与 `dump.cpp`（`5→3`）迁至 `RoutineModel`/语法桥；Tier C（Shards 9–10，13 文件）接入全方言例程 CST span（`routine.cpp` `2560→2557`），并将 `ide_routine_bridge.cpp`（`59→33`）、`query_inspection.cpp`（`33→19`）、`routine_emit.cpp`（`94→62`）、`routine_semantic.cpp`（`311→165`）、`routine_semantic_checks.cpp`（`19→5`）实质迁至 `RoutineModel`。棘轮收紧至 **`773/20`** 文件（**-245** refs） | `check-wave2-shards.py` OK、`cst_fine_grained`、`17,659/17,659` 夹具、`173/173` SQL CTests、`195/195` parity、`16/16` 门禁 |
| **Wave 3 物理删除 `RoutineAst`**（已交付 `98eff6dd8`） | 物理删除 [conversion.hpp](../include/quesail/sql/compiler/conversion.hpp) 中 `struct RoutineAst`、`RoutineModel::syntax`、`RoutineCompilation::ast` 及 `routineSignature(const RoutineAst &)`（`conversion.hpp` `759→741`）；全部例程解析器直接写入 `RoutineModel::nodes`（`routine.cpp` `2557→2552`），`routine_semantic.cpp` 改为原地 `nodeIdx` lowering（`2823→2821`），迁清全部例程/桥接/测试文件并新增全仓 `include/src/apps` `RoutineAst` 硬零封口门禁。棘轮从 `773/20` 骤降至 **`11/5`**（真 legacy AST 仅余 4 文件 / 10 refs + `query_inspection.cpp` 1 处 `plan.statements` 误报） | `cst_fine_grained`、`17,659/17,659` 夹具、`195/195` parity + `125/125` 主 `Parser` lowering、`173/173` SQL CTests、`16/16` 门禁 |
| **Wave 4 里程碑 A 收官**（已交付 `2ae3d9a3c`） | 在 `cst_model_lowering_expr.cpp` 支持零拷贝 `CastExpression`（`CAST(... AS ...)` / `::`）与 `LiteralExpression` 解包；strict-CST 毕业引擎从 **10 个扩至 24 个**（新增 `DB2`/`Trino`/`Spark SQL`/`GoogleSQL`/`Firebird`/`Databend` 与 `DuckDB`/`ClickHouse`/`CockroachDB`/`Doris`/`StarRocks`/`Dameng`/`openGauss`/`Greenplum`），`compile_driver.cpp` 统一守卫逻辑并扩展 `cst-direct-parity-bench` 验证全部 24 引擎默认走 zero-`ASTContext` 快路径与 `CAST(...)` 主 `Parser` lowering | `cst_fine_grained`、`17,659/17,659` 夹具、`195/195` parity + `142` 主 `Parser` lowering、`173/173` SQL CTests、`16/16` 门禁 |
| **Wave 5 单引擎收敛加速**（本次交付） | 物理删除 `Compilation::recoveredStatements`（`compiler.hpp`、`parser.cpp` `2527→2525`，迁清 `compiler_test_part08.cpp` 至无损 CST 恢复校验）并新增全仓 `recoveredStatements` 硬零封口门禁；删除公开头文件 `include/quesail/sql/cst/direct_parser.hpp`，将 `parseSqlCstDirect` 私有化至 `cst_direct_parser_internal.hpp` 并把 6 处外部调用切回统一 `cst::parseSqlCst`；将 `isStrictCstGraduated` 放开至 **~60+ 主流 SQL 方言**（仅排除 11 个特殊语法方言与 10 个兼容模式）；排除 `plan.statements` 误报并将 `[16/16]` 棘轮收紧至 **`10 / 4`**（仅余 `dump.cpp`:3、`ide_outline_bridge.cpp`:2、`model.cpp`:2、`model_syntax_bridge.cpp`:3） | `cst_fine_grained`、`17,659/17,659` 夹具、`195/195` parity + `158` 主 `Parser`/毕业断言、`173/173` SQL CTests、`16/16` 门禁 |
| **Phase K3** | 主 `Parser` 全面升级为原生细粒度 `CstEventStream` 发射器，补齐 `zero_copy_ast.hpp` 视图，消除粗糙 `cstRecorder_` 桥接 | 80+ 方言全部原生无损 CST，`green->toText() == 原源码` |
| **Phase K4** | 按 `Expr → Select → DML → DDL → Routine → Dump` 逐模块改写 `model_*`、`routine_*`、`dump*` 直接消费 `SyntaxRef` | 旧 AST 写入与读取归零 |
| **Phase K5** | 物理删除 `ASTContext`、`Compilation::ast/statements/recoveredStatements`、`RoutineAst` 及双轨策略文件，棘轮收紧为硬零 | `[16/16]` 全仓硬零；单引擎单一真理源 |
