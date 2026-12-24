# Quesail SQL 语法层架构演进路线图 v15

> 日期：2026-12-24
> 承接：[sql-architecture-roadmap-v13.md](sql-architecture-roadmap-v13.md)（v13/v14 全部落地：162/162 SQL CTest PASS、核心非注册表方言分支由 `1,150` 收紧至 **`595`**、192 个构建目标无环）

## 一、当前语法层基线（post-v14）

- **代码体量**：`parser*.cpp + ddl*.cpp + dml.cpp + cst_*.cpp + frontends/*.cpp` 合计 **`70,444` 行**，覆盖 50+ 基础方言与数十种兼容 Profile（如 MariaDB Oracle 模式、OceanBase 双模式、H2 兼容模式、DuckDB、ClickHouse 等）。
- **核心热点文件**：
  - `parser.cpp`（2,659 行）、`ddl.cpp`（1,836 行）、`dml.cpp`（1,749 行）
  - `frontends/spanner.cpp`（1,568）、`frontends/mysql.cpp`（1,549）、`parser_clauses.cpp`（1,500）、`cst_formatter_layout.cpp`（1,500）、`frontends/postgresql.cpp`（1,495）、`frontends/warehouse.cpp`（1,494）
- **现有架构痛点**：
  1. **单继承树复用受限**：`Parser` 虚函数覆写 + 50+ 子类单继承在跨家族混合方言上容易重复实现子句逻辑；
  2. **双解析与桥接漂移**：部分热路径（如 `SqlQueryGraph::analyzeScriptContext`）仍先 `cst::parseSqlCst(...)` 再跑主 `Parser` 编译，`AST` 与 `CST` 旁路拼装导致“AST 认得、CST 格式化/补全不认得”；
  3. **表达式方言特判集中**：各家运算符优先级与会话模式（如 `PIPES_AS_CONCAT`）散落在递归下降分层函数中；
  4. **高歧义括号前瞻与异常回溯**：`(SELECT ...)` vs 行值构造 vs 连接组需要手写前瞻扫描，且出错 `throw ParseFailure` 容易吞掉光标后半句；
  5. **长尾 DDL 重复劳动**：新增一条结构规整的 DDL 仍需分别维护解析、Dump、Printer 与补全期望词。
- **架构红线**：`src/sql/` 与 `include/quesail/sql/` 保持 **100% 零 Qt、纯 C++17**；`include/quesail/sql/cst/` 不得依赖 IDE 或 Optimizer 头文件；保持 CMake 目标 DAG 严格无环。

---

## 二、深入演进的 8 个核心方向

### 1. 组合式语法插件（Grammar Fragment / Clause Mixin Composition）
- 将子句解析能力拆分为正交语法片段（如 `ConnectByClause`、`QualifyClause`、`PrewhereClause`、`JsonTableSource`、`PivotUnpivotClause`、`OracleOuterJoinPlus`）；
- 方言不再通过类单继承组装，而是由声明式 **Feature Bitset + 分发表** 组合挂载，彻底化解混合方言的菱形复用问题。

### 2. 单次解析 Event-Driven CST → 零拷贝 Typed AST 视图（rust-analyzer / Roslyn / SwiftSyntax 范式）
- **线性事件流引擎（`CstEventStream`）**：解析器无异常、单遍发出 `StartNode / Token / MissingToken / Error / FinishNode / Tombstone` 事件，通过 `CstCheckpoint` + `startNodeAt`（forward-parent 链）以 **O(1)** 处理左递归包裹与投机回溯；
- **零宽缺失节点（`SyntaxKind::Missing`）**：出错时原地插入宽度为 `0` 的 `Missing` 节点并挂载诊断，严格保证 `green->toText() == source` 字节无损不变量；
- **零拷贝强类型视图（`SyntaxRef` + `TypedChildRange<T>`）**：基于不可变 `GreenNode *` + 字节偏移 + `std::string_view` 源码切片构造栈上轻量视图，遍历与读取零堆分配、零 `shared_ptr` 拷贝、零字符串拷贝。

### 3. 表驱动 Pratt Parsing（TDOP）统一表达式与运算符优先级
- 以 `(DialectProfile, SessionFlags)` 为键生成绑定力表 `(TokenKind/Op -> {lbp, rbp, PrefixParselet, InfixParselet})`；
- 新增方言运算符（PG 自定义操作符/`::`/`@>`、MySQL `<=>`/`DIV`/`XOR`、ClickHouse `->` Lambda）只需增行，并天然支持按会话模式动态切换 `||` 优先级。

### 4. 有界 Packrat 前瞻记忆化
- 为 `derivedTableAhead()`、`queryAhead()`、`typeSpecAhead()` 等高歧义前瞻探测加装有界记忆表 `(tokenIndex, probeKind) -> {hit, endToken}`；
- 将深层嵌套括号下的最坏 `O(2^n)` 指数回溯封死在 `O(n)`。

### 5. Resilient LL 动态恢复集 + 局部 CPCT+ 最小代价修复
- 每个解析函数向下透传外层期望的闭合/子句起始 FOLLOW 集合，出错时不抛异常、不盲吞 token，原地发出 `Missing` 节点，目标半成品 SQL 有效节点保留率 `>= 90%`；
- 在报错窗口（前后 ~8 个 token）做有界 BFS 搜索最小插入/删除修复序列（CPCT+），直接转化为高置信度 Quick-Fix。

### 6. 子句/表达式级细粒度增量重解析（Wagner–Graham / Tree-sitter）
- 在现有语句 / `BEGIN..END` / CTE / Package Member 块级增量复用之上，进一步支持单条 500+ 行复杂 `SELECT` 内的 **Clause/Expression Split & Splice**：沿编辑路径自顶向下拆分，未编辑兄弟子树以 `O(1)` 指针复用。

### 7. 四级上下文关键字完美哈希表 + 长尾 DDL 微语法 DSL 代码生成
- 借鉴 PostgreSQL `kwlist.h`，用编译期 `constexpr` 完美哈希表 + 4 级位图（`Unreserved` / `ColNameKeyword` / `TypeFuncNameKeyword` / `Reserved`）实现 `O(1)` 上下文关键字判定；
- 升级 `dialect_ast_schema.json` + `scripts/gen-dialect-ast-schema.py` 为微语法 DSL，一份声明同时生成 **表驱动 Parser + 规范 Dump + 目标方言 Printer + 补全期望词表**。

### 8. GreenNode CST 感知变异 Fuzzing + 实库差分 Oracle
- 在 `GreenNode` 上做子树替换、删减、括号包裹与随机前缀截断，验证永不崩溃、局部作用域可恢复与 `parse(format(sql))` 幂等收敛；
- 利用本地容器库（PG/MySQL/Oracle/SQLServer/DM/Cassandra/DuckDB）做差分 Oracle，自动发现语法放过或误报差异。

---

## 三、分档优先级路线图

| 档位 | 项目 | 核心收益 |
| --- | --- | --- |
| **近期（高 ROI）** | **v15 Phase A**：Event-Driven CST（`CstEventStream` + `Checkpoint` + `Missing`）+ 零拷贝 `SyntaxRef` Typed AST 视图 + `SqlQueryGraph` 单遍解析消重 | 立刻消除 `SqlQueryGraph` 双解析并奠定统一树底座 |
| **近期（低风险）** | 有界 Packrat 前瞻记忆化 + 四级上下文关键字表 + 微语法 DSL 四合一代码生成 | 防嵌套括号回溯卡死；减少关键字冲突与 DDL 样板代码 |
| **中期（体验质变）** | Pratt 表达式解析器 + Resilient LL 动态恢复集 + 局部 CPCT+ 错误修复 | 大幅收口表达式特判，提升半成品 SQL 补全/大纲/Quick-Fix 质量 |
| **长期（架构终局）** | 组合式 Clause Mixin + 子句/表达式级细粒度增量 + 50+ 前端逐步退场旧 `ASTContext` + CST Fuzzing / 差分 Oracle | 支撑 100+ 方言与千行单语句零卡顿编辑 |

---

## 四、v15 Phase A 本轮落地范围与边界说明

### 本轮直接交付（Phase A）
1. **文档**：沉淀本路线图并接入 [README.md](README.md)。
2. **`SyntaxKind::Missing`**：在 `include/quesail/sql/cst/syntax_tree.hpp` 与 `src/sql/compiler/cst_syntax_tree.cpp` 增加零宽缺失节点支持。
3. **线性事件驱动 CST 构建器**：新增 `include/quesail/sql/cst/event_builder.hpp` 与 `src/sql/compiler/cst_event_builder.cpp`（隶属 `quesail_sql_syntax`），提供 `CstEventStream`（`startNode` / `startNodeAt` / `checkpoint` / `token` / `missingToken` / `error` / `finishNode` / `abandon`）与 O(n) 栈机构建器 `buildGreenTreeFromEvents(...)`。
4. **零拷贝 Typed AST 视图层**：新增 `include/quesail/sql/cst/zero_copy_ast.hpp` 与 `src/sql/compiler/cst_zero_copy_ast.cpp`（隶属 `quesail_sql_syntax`），提供值语义 `SyntaxRef`、`ChildRange`、`TypedChildRange<T>` 及 21 个零拷贝 SQL 强类型视图（`ScriptRef` / `StatementRef` / `WithClauseRef` / `CteRef` / `SelectClauseRef` / `FromClauseRef` / `JoinClauseRef` / `WhereClauseRef` / `GroupByClauseRef` / `HavingClauseRef` / `OrderByClauseRef` / `LimitClauseRef` / `CreateTableRef` / `ColumnDefRef` / `BinaryExprRef` / `UnaryExprRef` / `FunctionCallRef` / `CaseExprRef` / `QualifiedNameRef` / `SelectItemRef` / `MissingNodeRef`）。
5. **实时热路径消除双解析**：升级 `SqlQueryGraph::analyzeScriptContext(...)`（`query_graph.{hpp,cpp}`）改走 `cst::parseSqlCstWithMainParser(...)` 单遍产出 `Compilation + GreenNode CST`，并暴露 `QueryGraphStats::singlePassCstParses`。
6. **测试覆盖**：新增 `tests/sql/cst_event_zero_copy_ast_test.cpp` 验证左递归 `startNodeAt`、投机 `abandon`、零宽 `MissingToken` 字节无损、**源码指针地址零拷贝证明**与 `SqlQueryGraph` 单遍解析计数。

### 明确留待 Phase B/C 渐进迁移（不做高风险大爆炸重写）
- 将 `parser*.cpp` / `ddl*.cpp` / `dml.cpp` 及 50+ `frontends/*.cpp`（70,444 行）从旧 `ASTContext` / `throw ParseFailure` 逐子句迁移到 `CstEventStream` + Resilient LL，将在 Phase B/C 按子句分批推进并由现有 160+ SQL CTest 全程护航。

---

## 五、完整 5 轮演进执行状态与验收结果

| 轮次 | 阶段内容 | 状态与本地提交 | 实测验收结果（零 Qt `build-sql/`） |
| --- | --- | --- | --- |
| **Phase A** | Event-Driven CST（`CstEventStream` + `Checkpoint`/`startNodeAt` + `Missing`）+ 零拷贝 `SyntaxRef` + `SqlQueryGraph` 单遍消重 | 已完成 `7217c4136` | `163/163` SQL CTest PASS；`SyntaxRef` 源码指针零拷贝通过；`singlePassCstParses >= 1` |
| **Round 1**（Phase B） | **B1** 有界 Packrat 前瞻记忆化 + **B2** 四级上下文关键字表 + **B3** 4 合 1 微语法 DDL DSL | 已完成 `af66ef1fa` | `164/164` PASS；60 层括号 **`1 ms`**、`memoHits=1`；170 项编译期有序关键字表，`parser.cpp` **`2659 → 2485`**；8/8 DDL 往返 + 实测 `completeSql` 返回 schema 期望词 |
| **Round 2**（Phase C） | 表驱动 **Pratt Parsing（TDOP）** 表达式引擎 + `ScopedExprEventSink` 事件流直出 | 已完成 `cc03fc3e5` | `165/165` PASS；支持动态 `PIPES_AS_CONCAT`（`||`: OR 10 ↔ CONCAT 80）与方言操作符表，直出 `BinaryExpression`/`UnaryExpression` 事件 |
| **Round 3**（Phase D） | **D1** Resilient LL 动态恢复集 + **D2** 局部 CPCT+ 修复 + **D3** 高频只读消费者切换零拷贝 `SyntaxRef` | 已完成 `1041ba738` | `166/166` PASS；D1 畸形查询 **`5/5`（100%）** 子句保留 + `missing=2` + 字节无损；D2 实测 `computeSqlQuickFixes` 自动修复 3/4 语法错（漏逗号例为 PG 合法别名）；D3 `scope_resolver` / `symbol_graph` / `outline` 接入 `SyntaxRef` |
| **Round 4**（Phase E） | **E1** 8 个跨家族 Clause Mixin 抽离 + **E2** 单条 `SELECT` 子句级 Split & Splice 增量复用 | 已完成 `83226b548` | `167/167` PASS；8 大 Mixin 接入 `dialect_clause_mixins.cpp` & `dml.cpp`；500 行长 `SELECT` 编辑 `WHERE` 实测 **`7/8`（`87.5%`）** 子句 `GreenNode*` 指针零拷贝复用（`innerReused=7, innerReparsed=1`） |
| **Round 5**（Phase F） | **F1** GreenNode CST 变异 Fuzzing + **F2** 实库差分 Oracle 脚本 | 本轮完成 | `168/168` PASS；F1 **`244`** 个变异用例 **`68 ms`** 全通过（零崩溃 + 字节无损 + 格式化幂等）；F2 `scripts/diff-oracle-sql-syntax.py --dry-run` **`10` 用例 `0` 差异**（仅显式指定本地测试容器时连库，绝不自动连用户库） |

> [!NOTE]
> `parser.hpp` 维持基线 `1313` 行、`scope_resolver.cpp` 维持 `1500` 行、`dml.cpp` 由 `1749` 降至 `1745` 行；CMake SQL 目标 DAG 扩展至 **198 个目标、0 环**，核心非注册表方言分支维持 **`595`** 处（84 文件），全仓 `check-ui-standards.sh` **15/15 PASS**。

### 明确划为长期演进项（不在上述 5 轮一次性承诺内）
1. **彻底删除旧 `ASTContext`**：耦合 `model_select`/`model_ddl`/`type_inference`/`dump`/`printer`/`conversion` 等 10 万+ 行代码，需按季度分批下线；
2. **全量改写全部 50+ 小众方言前端（35,000+ 行）**：前 5 轮聚焦主力 8–10 个方言 + 主干 `Parser`（覆盖 90%+ 场景），其余小众方言保持测试通过、按需渐进迁移。
