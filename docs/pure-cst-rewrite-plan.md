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
| **Wave P1** | 扩展 `SyntaxKind` 至 327 种（X-macro）、新增 `Compilation::cstRoot`、创建 `pure_cst_views.{hpp,cpp}` 与 `SyntaxCursor`、升级 `DialectAstParser` 输出精确 `Dialect*Statement`、新增燃尽脚本 `scripts/check-pure-cst-progress.py` | **已完成（100%）** |
| **Wave P2** | 主 `Parser` 核心表达式发射细粒度 `NameExpr` / `Literal` / `BetweenExpr` / `InExpr` / `IsNullExpr` / `CastExpression` / `SubscriptExpr` 等全量事件 | **已完成（100%）**（`parser.cpp` 集中 `exprSyntaxKind` + `temporal.cpp` / `time_zone_expression.cpp`） |
| **Wave P3** | 主 `Parser` 核心 `SELECT` / `FROM` / `JOIN` / `GROUP BY` / `WINDOW` / `ORDER BY` / `LIMIT` 发射细粒度子句与 `TableSourceNode` | **已完成（100%）**（12 个子句文件；`WhenClause`/`ElseClause`/`OnClause`/`UsingClause`/`WindowExpr`/`AliasClause` 等全量对齐） |
| **Wave P4** | 主 `Parser` 核心 `INSERT` / `UPDATE` / `DELETE` / `MERGE` / `CREATE` / `ALTER` / `DROP` 与 52 个方言子句发射细粒度节点 | **已完成（100%）**（DML/MERGE 6 文件 + DDL 14 文件） |
| **Wave P5** | 107 个 `frontends/*.cpp` 批量并发补齐剩余零钩子前端及全部方言专属表达式/子句细粒度节点 | **已完成（100%）**（4 分片并发交付 + `postgres_corpus_extensions.cpp`/`postgres_graph_table.cpp` 全部补齐） |
| **Wave P6** | 重写 `model_dialect_statements.cpp` + `model_expr.cpp` 直接消费 `SyntaxRef` / `SyntaxCursor` 并删除 `struct Expr` | **已完成（100%）**（Stage 3B `2e3cd87df` 物理删除 `struct Expr`，Parser 直建 `ModelExpression`） |
| **Wave P7** | 重写 `model_select.cpp` + `model_select_clauses.cpp` + `model_select_commands.cpp` 直接消费 `SyntaxRef` 并删除中间查询结构体 | **已完成（100%）**（Stage 3C-1 `eb2ab821a` 删除 `NamedWindowDefinition`/`CommonTableExpression`/`Projection`；Stage 3C-2 `b992a690e` 删除 `TableSource`；Stage 4 删除 `SelectStatement`） |
| **Wave P8** | 重写 `model_dml_ddl.cpp` + `model_ddl.cpp` + `model_ddl_lowering.cpp` + `model.cpp` 直接消费 `SyntaxRef` 并删除 `DdlSyntax`/`DmlSyntax` | **已完成（100%）**（Stage 3C-3A `a9bd2fc41` 删除 `DdlSyntax`；Stage 3C-3B `7ad37b63d` 统一全部命令与 `Dialect*Syntax` 至 `Model*`） |
| **Wave P9** | 重写 `dump*.cpp` 与 `outline.cpp` / `ide_outline_bridge.cpp`，切换 `compile()` 全量填充 `cstRoot` 并移除 `ParseArena` 读写 | **已完成（100%）**（Stage 1 `69e512297`：`dump/outline` `78 → 0`；删除 655 行旧 `ParseArena` dump 代码；`dumpAST()` 直连 `dumpModel()`，零重解析） |
| **Wave P10** | 物理删除 `parse_arena.hpp` 与全部瞬态语法结构体，更新 `[16/16]` 硬零禁令并全仓收口 | **已完成（100%）**（见下方 4 阶段终局收口记录） |

## Wave P10 4 阶段终局收口（`parse_arena.hpp` 已物理删除）

1. **Stage 1（Wave P9 100%，`69e512297`）**：`dump*.cpp` / `dump_internal.hpp` 全量删除 `ParseArena` 旧语法重载，`dumpAST()` 直连 `dumpModel()`，`dump/outline` **`78 → 0`**。
2. **Stage 2（`aa62eae42`）**：物理删除 `IdentifierId` 与 `ParseArena` 标识符驻留（`identifiers_` / `astIdent` / `astIntern`）。
3. **Stage 3A-1（`636a1154b`）**：统一 `BasicTypeSpec` 为规范字符串并删除 `lowerTypeSpec`。
4. **Stage 3B（`2e3cd87df`）**：物理删除 `struct Expr`，Parser 直接构建 `ModelExpression`。
5. **Stage 3C-1（`eb2ab821a`）**：物理删除 `NamedWindowDefinition`、`CommonTableExpression`、`Projection`。
6. **Stage 3C-2（`b992a690e`）**：物理删除 `struct TableSource`，Parser 直接构建 `ModelTable`。
7. **Stage 3C-3A（`a9bd2fc41`）**：物理删除 `DdlSyntax`，Parser 直接构建 `ModelDdl`（`model_ddl.cpp` `1,802 → 560` 行）。
8. **Stage 3C-3B（`7ad37b63d`）**：将全部命令与 `Dialect*Syntax` 结构体统一为 `Model*` 类型。
9. **Stage 4（final commit）**：物理删除 `Statement`、`SelectStatement`、`ParseArena`、`Compilation::parseArena_` 与 `src/sql/compiler/parse_arena.hpp`；在 `[16/16]` 门禁 `scripts/check-legacy-ast-boundary.py` 中新增文件消失检查与 `include/quesail/sql/`、`src/sql/compiler/` 硬零禁令（**`0 / 0 / 0`** 收口）。

## 进度监控

随时运行：

```bash
python3 scripts/check-pure-cst-progress.py
```

每波交付均需通过：`quesail-sql-cst-fine-grained`、`17,659 / 17,659` 语法夹具、`172 / 172` SQL CTests、`quesail_desktop_editor` 构建、`check-wave2-shards.py` 及 `bash scripts/check-ui-standards.sh` **16/16**。

### 终局燃尽快照（Wave P10 完成 — Stage 4 终局收口）

- `SyntaxKind`：`327`（目标 `>= 280`）
- `CST span/recordSpan sites`：`>= 1,381` / `153` 文件（较 Wave P1 净增 `+325` 处、`+27` 文件）
- `Files referencing ParseArena`：**`0`**（目标 `0`，`src/sql/compiler/parse_arena.hpp` 已物理删除）
- `model* legacy syntax refs`：**`0`**（目标 `0`）
- `dump/outline arena+bridge`：**`0`**（**100% 清零**）
