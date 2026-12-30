# Quesail SQL 编译器 v17 演进路线图

v17 聚焦于两条深度主干：**编译主干“整数 SymbolId + 异常集中化”终极性能收敛（Track 3）** 与 **超越单查询的深度语义：多步 DDL 迁移安全证明 & 轻量 LIA/LRA SMT 求解（Track 4）**，并已完成从 C++17 零 Qt 内核到 LSP、C API、CLI、Go Web API、Web 工作台与桌面端的全栈产品化落地。

## Track 3：编译主干性能收敛（`SymbolId` + 异常集中化）

- **O(1) `SymbolId` Token 索引与 SoA 旁表**
  - [parser_symbol_index.hpp](../../include/quesail/sql/compiler/parser_symbol_index.hpp) / [parser_symbol_index.cpp](../../src/sql/compiler/parser/parser_symbol_index.cpp)
  - 构建 `constexpr` 首字节分桶表（覆盖 ~240 个 SQL 关键字与符号）与零分配 `asciiEqualUpperSpan`。
  - 维护 `ParserTokenIndex` SoA 旁表（`kinds`、`lengths`、`symbolIds`、`reservedFlags`），接入 `Parser::at`、`Parser::unreservedNameAhead`、`Parser::nameToken`、构造函数与 `setTypeTokenStream`。
- **异常抛出集中化（`Parser::failAt`）**
  - 将分散在 10 个解析器实现文件（`ddl.cpp`、`ddl_alter_index.cpp`、`ddl_table_options.cpp`、`dml.cpp`、`dml_merge.cpp`、`json_table.cpp`、`merge.cpp`、`parser.cpp`、`parser_clauses.cpp`、`parser_primary.cpp`、`query_extensions.cpp`）中的 **35 处** `context_.report(...); throw ParseFailure{};` 全部收敛至 `Parser::fail` 与 `Parser::failAt`（仅保留 `parser.cpp` 集中抛出点）。
- **验证指标**
  - 1,000 次解析基准（800 条合法 + 200 条畸形 SQL）：**104.656 ms**（`~0.105 ms/stmt`）。

## Track 4A：多步 DDL 迁移安全证明（Migration Safety Prover）

- **核心引擎**
  - [migration_safety_prover.hpp](../../include/quesail/sql/optimizer/migration_safety_prover.hpp) / [migration_safety_prover.cpp](../../src/sql/optimizer/migration_safety_prover.cpp)
  - 基于 `OverlayCatalog` 执行多步 DDL 推演，检测 6 类高危变更：
    - `MIG_NOT_NULL_NO_DEFAULT`
    - `MIG_INDEX_BLOCKING_LOCK`
    - `MIG_LOCK_REWRITE_ALTER_TYPE`
    - `MIG_DESTRUCTIVE_DROP`
    - `MIG_BROKEN_DOWNSTREAM_FK`
    - `MIG_BROKEN_DOWNSTREAM_VIEW`
  - 自动合成反向回滚脚本 `downMigrationStatements`，并执行 Up + Down 往返 Schema 等价性验证（`roundTripEquivalent` / `roundTripDiffs`）。
- **验证指标**
  - `quesail-sql-v17-track3-4-core`：`safeRoundTrip=1`、`unsafeHazards=6`、`downStmts=3`。

## Track 4B：内置 LIA/LRA 差分逻辑 + 3VL SMT 求解器

- **核心引擎**
  - [smt_arithmetic_solver.hpp](../../include/quesail/sql/optimizer/smt_arithmetic_solver.hpp) / [smt_arithmetic_solver.cpp](../../src/sql/optimizer/smt_arithmetic_solver.cpp)
  - 覆盖 `AND`/`OR`/`NOT`、3VL `NULL`、`IS [NOT] NULL`、`[NOT] BETWEEN`、`[NOT] IN`、比较运算、线性平移（`x+c`、`x-c`、`x-y`）及 `CASE WHEN ... THEN ... ELSE ... END`。
  - 采用带无穷小 `(val, eps)` 的 Bellman-Ford 求解 LRA（`Real`/`Decimal`）差分约束，以及 floor/ceil 收紧求解 LIA（`Integer`）约束，并对反例执行独立 3VL 赋值验证。
  - 已集成至 [counterexample_generator.cpp](../../src/sql/optimizer/counterexample_generator.cpp) Step 6.5。
- **验证指标**
  - `DECIMAL`：`amount BETWEEN 6 AND 9` vs `amount > 5 AND amount < 10` → 精准给出分离见证 `amount=5.5`。
  - `INT`：`id BETWEEN 6 AND 9` vs `id > 5 AND id < 10` → `ProvenEquivalent`。

## 全栈产品化接线（Wave B）

| 层级 | 文件 / 接口 |
| --- | --- |
| LSP 服务端 | `include/quesail/sql/lsp/server.hpp`、`src/sql/lsp/server_v16_bridge.cpp`：`SqlLspServer::proveMigrationSafety(...)` |
| Desktop 线程安全门面 | `apps/desktop/editor_lsp_session.{hpp,cpp}`：`EditorLspSession::proveMigrationSafety(...)` |
| C ABI (`quesail_sql_c`) | `include/quesail/sql/c_api.h`、`src/sql/capi/c_api_v16_wave2.cpp`：op `prove_migration_safety`（别名 `prove-migration-safety`） |
| CLI (`quesail-sql`) | `apps/sql/main.cpp`：`--check-migration` 输出 JSON 报告，`zeroDowntimeSafe` 返回 `0`，否则 `1` |
| Go Web API | `internal/sqlkernel/kernel_v16_wave2.go`、`internal/httpapi/handlers_sql_kernel_v16_wave2.go`、`POST /api/v1/sql/migration-safety` |
| Web 工作台 | `SqlV16MigrationSafetyPanel`（接入 `SqlV16InsightsDrawer`「迁移安全证明」页签） |
| Desktop 桌面端 | `apps/desktop/sql_v16_migration_opt_dialog.cpp`（Tab 4「迁移安全与自动回滚」） |

## 测试与门禁

- C++ 核心回归：`tests/sql/v17_track3_4_core_test.cpp`（目标 `quesail-sql-v17-track3-4-core`）
- Go CGo 集成回归：`services/web-api/internal/sqlkernel/kernel_v16_test.go`（`TestV17MigrationSafetyAndSmtEquivalence`）
- 架构依赖图：`docs/architecture-deps.mmd`（231 targets，0 cycles）
