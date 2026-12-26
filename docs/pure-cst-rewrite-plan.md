# Pure-CST Academic Green-Tree Rewrite Plan (`Wave P1` – `Wave P10`)

目标：**100% 学术级纯绿树（Academic Pure-Green-Tree）** —— 将全部 52 个方言、118 个前端文件、16.9K 行 `model_*.cpp` 与 `dump*.cpp` / `outline.cpp` 全部迁至无损 `GreenNode` / 零拷贝 `SyntaxRef`，最终物理删除 `src/sql/compiler/parse_arena.hpp` 及全部中间语法结构体（`Expr`、`SelectStatement`、`TableSource`、`DdlSyntax`、`DmlSyntax`、`DialectExtBag`）。

## 节点分类体系（`QUESAIL_SYNTAX_KINDS` 单一真理源）

在 [syntax_tree.hpp](../include/quesail/sql/cst/syntax_tree.hpp) 中使用 `enum class SyntaxKind : std::uint16_t` + X-macro `QUESAIL_SYNTAX_KINDS(X)` 统一生成枚举、`syntaxKindName`、`syntaxKindPriority` 与面包屑默认标签：

| 分组 | 数量 | 说明 |
| :--- | ---: | :--- |
| 历史基础节点 | 82 | 100% 保留原有名称、优先级（`0..11`）与默认标签 |
| 核心查询子句与子项 | 12 | `TableSourceNode`, `TableAliasClause`, `OnClause`, `UsingClause`, `OrderItem`, `AliasClause`, `WhenClause`, `ElseClause`, `WindowFrameClause`, `WindowBoundClause`, `GroupingSetsClause`, `WildcardModifierClause` |
| 核心表达式节点 | 35 | 覆盖 `ModelExprKind` 全部核心表达式与字面量节点 |
| 方言表达式节点 | 58 | 覆盖 Oracle / PostgreSQL / DuckDB / DB2 / SQL Server / MySQL / MariaDB / Couchbase / Vitess / Trino / HSQLDB / CUBRID / CrateDB / ClickHouse / Firebird 等专属表达式 |
| 表源与查询方言子句 | 55 | 覆盖采样、PIVOT/UNPIVOT、MATCH_RECOGNIZE、Flashback/TimeTravel、JSON_TABLE、TVF、提示、层次查询、PREWHERE/QUALIFY/LIMIT BY 等 |
| 专有语句节点 | 85 | 覆盖 `StatementKind` 全部特化语句与 8 个 `Dialect*Statement` + `RoutineBlockStatement` |
| **合计** | **327** | 满足 `>= 280` 目标；零额外头文件扇出 |

## 10 波次路线图

| 波次 | 范围 | 状态 |
| :--- | :--- | :--- |
| **Wave P1** | 扩展 `SyntaxKind` 至 327 种（X-macro）、新增 `Compilation::cstRoot`、创建 `pure_cst_views.{hpp,cpp}` 与 `SyntaxCursor`、升级 `DialectAstParser` 输出精确 `Dialect*Statement`、新增燃尽脚本 `scripts/check-pure-cst-progress.py` | **已完成** |
| **Wave P2** | 主 `Parser` 核心表达式发射细粒度 `NameExpr` / `Literal` / `BetweenExpr` / `InExpr` / `IsNullExpr` / `CastExpression` / `SubscriptExpr` 等全量事件 | **已完成**（`parser.cpp` 集中 `exprSyntaxKind` + `temporal.cpp` / `time_zone_expression.cpp`） |
| **Wave P3** | 主 `Parser` 核心 `SELECT` / `FROM` / `JOIN` / `GROUP BY` / `WINDOW` / `ORDER BY` / `LIMIT` 发射细粒度子句与 `TableSourceNode` | **已完成**（12 个子句文件；`WhenClause`/`ElseClause`/`OnClause`/`UsingClause`/`WindowExpr`/`AliasClause` 等全量对齐） |
| **Wave P4** | 主 `Parser` 核心 `INSERT` / `UPDATE` / `DELETE` / `MERGE` / `CREATE` / `ALTER` / `DROP` 与 52 个方言子句发射细粒度节点 | **已完成**（DML/MERGE 6 文件 + DDL 14 文件） |
| **Wave P5** | 107 个 `frontends/*.cpp` 批量并发补齐剩余零钩子前端及全部方言专属表达式/子句细粒度节点 | **已完成**（4 分片并发交付 + `postgres_corpus_extensions.cpp`/`postgres_graph_table.cpp` 全部补齐） |
| **Wave P6** | 重写 `model_dialect_statements.cpp` + `model_expr.cpp` 直接消费 `SyntaxRef` / `SyntaxCursor` | **进行中**（`lowerDialectStatementFromCst`、`findCstStatementByRange`、`findCstJoinByRange`、扩展 `inspectCstExpr`/`classifyCstStatementKind` 及 `model_expr.cpp`/`model_select.cpp` 实时 `c.cstRoot` 接入已完成；待全面替换旧 AST 读取） |
| **Wave P7** | 重写 `model_select.cpp` + `model_select_clauses.cpp` + `model_select_commands.cpp` 直接消费 `SyntaxRef` | **进行中**（`cteDependencyOrder` 已切纯绿树遍历 `c.cstRoot`，`lowerIndexHints`/`lowerSqlServerHints` 摆脱 `TableSource`，冗余 7 参包装已删，`syntaxIdent` 已全量换 `rawIdentifier`） |
| **Wave P8** | 重写 `model_dml_ddl.cpp` + `model_ddl.cpp` + `model_ddl_lowering.cpp` + `model.cpp` 直接消费 `SyntaxRef` | **进行中**（`model_ddl_lowering.cpp` 旧语法引用归零，`validateDerbyUpdatableCursor`/`validateRowLockTargets` 脱离 `SelectStatement`，`model_ddl.cpp` `syntaxIdent` 归零） |
| **Wave P9** | 重写 `dump*.cpp` 与 `outline.cpp` / `ide_outline_bridge.cpp`，切换 `compile()` 全量填充 `cstRoot` 并移除 `ParseArena` 读写 | **已完成（100%）**（`dump/outline` `78 → 0`；删除 655 行旧 `ParseArena` dump 代码；`dumpAST()` 直连 `dumpModel()`，零重解析） |
| **Wave P10** | 物理删除 `parse_arena.hpp` 与全部瞬态语法结构体，更新 `[16/16]` 硬零禁令并全仓收口 | **进行中**（见下方 4 阶段终局路线） |

## Wave P10 完整终局路线（彻底删除 `parse_arena.hpp`）

1. **Stage 1（已完成）**：`dump*.cpp` / `dump_internal.hpp` 全量删除 `ParseArena` 旧语法重载，`dumpAST()` 直连 `dumpModel()`，`dump/outline` **`78 → 0`**（Wave P9 100% 收口）。
2. **Stage 2（待执行）**：彻底移除 `IdentifierId` / `ParseArena::identifiers_` —— 将 `NamePart` 直接存 `std::string`（或 `std::shared_ptr<const std::string>` / `StringInterner`），一次性清零 105 文件 `astIdent` 与 61 文件 `astIntern`。
3. **Stage 3（待执行）**：将 `Parser` 产出的核心语句/表达式（`SelectStatement`、`TableSource`、`Expr`、`DdlSyntax`）直接构建至 `ModelProgram`（或零拷贝 `SyntaxRef` 视图），使 `model_*.cpp` 剩余 73 处旧语法引用归零并移除 `ParseArena::expressions_` / `queries_` / `statements`。
4. **Stage 4（待执行）**：物理删除 `src/sql/compiler/parse_arena.hpp`、`compilation.hpp::parseArena_`、`context.cpp` 中 21 处 `ParseArena` 代码，在 `[16/16]` 门禁中新增 `ParseArena` 硬零禁令并全仓验证 `172/172` + `17,659/17,659` + `16/16`。

## 进度监控

随时运行：

```bash
python3 scripts/check-pure-cst-progress.py
```

每波交付均需通过：`quesail-sql-cst-fine-grained`、`17,659 / 17,659` 语法夹具、`172 / 172` SQL CTests、`quesail_desktop_editor` 构建、`check-wave2-shards.py` 及 `bash scripts/check-ui-standards.sh` **16/16**。

### 当前燃尽快照（Wave P9 完成 — Stage 1 收口）

- `SyntaxKind`：`327`（目标 `>= 280`）
- `CST span/recordSpan sites`：`1,381` / `153` 文件（较 Wave P1 净增 `+325` 处、`+27` 文件）
- `Files referencing ParseArena`：`10` → `7` → **`5`**（目标 `0`）
- `model* legacy syntax refs`：`106` → **`73`** / `10` 文件（`-31%`，`model_ddl_lowering.cpp` 已归零）
- `dump/outline arena+bridge`：`78` → `2` → **`0`**（**100% 清零**）
