# Quesail SQL 语法 / 语义 / IR / 优化 / 转换架构重构路线图

> 文档定位：记录当前 SQL 编译器、优化器、转换器与迁移 SQL 引擎的真实架构基线，定义 Phase 0 至 Phase 5 的目标终态、分阶段改造工程清单与量化验收标准。

---

## 一、现状诊断与基线指标

基于仓库当前状态（分支起点 `main`）统计：

- **代码规模**：`src/sql/` 共 **357 个文件、210,741 LOC**；`include/quesail/sql/` 共 **36 个文件、11,050 LOC**。
- **回归安全网**：[tests/sql/syntax/](file:///Users/a9/Projects/Quesail/tests/sql/syntax) 共 **772 个语法用例**，另配有词法/类型/补全/转换/优化/解释器/元数据/迁移等 CTest 测试套。
- **独立边界**：`src/sql/compiler` 与 `src/sql/optimizer` 严格保持纯 C++17、零 Qt 依赖（`AUTOMOC OFF`），可由 `quesail-sql` CLI 与单测独立构建验证。

### 五层现状真实评估

| 层次 | 主要资产 | 核心优点 | 主要结构债 |
|---|---|---|---|
| **语法层** | [parser.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/parser.cpp) (3,359 LOC)、[lexer.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/lexer.cpp) (2,040 LOC)、[frontends/](file:///Users/a9/Projects/Quesail/src/sql/compiler/frontends) (99 文件 / 36,423 LOC) | 覆盖 51 个 `Dialect` 与 84 个 `SqlExtension`，内置预算/栈深度/取消防爆，772 个语法测试扎实 | 1) Fail-Fast 无语句内错误恢复（仅顶层 1 处 `catch`）；2) [compiler.hpp](file:///Users/a9/Projects/Quesail/include/quesail/sql/compiler/compiler.hpp) 单头文件 **7,824 行**（434 `struct`、479 `enum class`）被 **238 个 `.cpp`** 传递包含；3) [parser.hpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/parser.hpp) 含 **125 个虚函数**且基类反向包含方言头；4) 存在两套 Lexer（`src/sql/compiler/lexer.cpp` vs [src/sql/lexer.cpp](file:///Users/a9/Projects/Quesail/src/sql/lexer.cpp)，被 88 个上层文件调用） |
| **语义层** | [script_context.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/script_context.cpp) (8,455 LOC)、[type_inference.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/type_inference.cpp) (7,493 LOC)、[semantic.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/semantic.cpp) (3,524 LOC)、[routine_semantic.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/routine_semantic.cpp) (3,066 LOC) | 坚持「未知不臆造」原则；`TypeContext` Arena/Interning 建模完整；支持跨语句脚本状态与多种过程语言 | 1) 新旧两套类型并存：`ValueType`（全仓 64 文件 856 处引用）与 `TypeId`/`SqlType` 双轨维护推理规则；2) 核心文件过度巨型化（8,455 / 7,493 LOC），大量方言函数与提升规则散落于过程式分支 |
| **IR 层** | Syntax AST + `ModelProgram` + `LogicalPlan`/`PhysicalPlan` + [migration_ir.hpp](file:///Users/a9/Projects/Quesail/include/quesail/migration_ir.hpp) | `ModelProgram` 与 `LogicalPlan` 采用扁平 Arena + 1-based ID，所有权清晰、可精准内存记账 | 1) 全仓存在 **4 套割裂 IR**；2) `ModelExpression`（104 行 65+ 字段）与 `Statement`（215 行）直接内嵌大量冷门方言字段；3) `RelNode` 缺少独立 `RexNode`，重写被死绑在只读 `ModelProgram`；4) [migration_ir.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_ir.cpp)（2,197 LOC）内含 **147 处 `QRegularExpression`**，未接入编译器 AST |
| **优化层** | [hep.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/hep.cpp) (5,161 LOC)、[memo.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/memo.cpp) (4,497 LOC)、[rel_metadata.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/rel_metadata.cpp) (1,741 LOC)、[interpreter.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/interpreter.cpp) (4,230 LOC)、[plan_sql.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/plan_sql.cpp) (1,720 LOC) | 类 Calcite Hep（60 条规则）+ Memo 搜索；可证明不变量与估算严格隔离；本地 27 位精确数值解释器落地实用 | 1) `plan_sql.cpp` **仅支持原生 PostgreSQL 只读 SELECT**，其它主流库拿不到重写 SQL；2) `memo.cpp` 用字符串 `digests`/`TraitKey` 做等价类与 Trait 索引；3) `rel_metadata` 与 [column_lineage.cpp](file:///Users/a9/Projects/Quesail/src/core/column_lineage.cpp) 血缘双轨；4) [materialized_view.cpp](file:///Users/a9/Projects/Quesail/src/sql/optimizer/materialized_view.cpp) 未接入桌面端 |
| **转换层** | [conversion.cpp](file:///Users/a9/Projects/Quesail/src/sql/compiler/conversion.cpp) (5,939 LOC)、[migration_engine_sql.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine_sql.cpp) (4,089 LOC) | `convertSql` 走「源绑定 → 语义降级 → 打印 → 目标二次 `compile()` 复验」，绝不静默吐错 | 1) `convertSql` 全有或全无过于严格且扩展覆盖有限；2) 迁移引擎仅调用 1 次 `convertSql`，其余退回 41 处 + 147 处正则；3) M×N 组合判断散落在转换与打印机中 |

---

## 二、目标终态架构与工程约束

```mermaid
flowchart LR
    SQL["SQL / Script 源码"] --> Lex["统一词法层<br/>Single Core Lexer"]
    Lex --> Parse["可恢复语法层<br/>Parser + Clause Recovery<br/>+ Dialect Hook Tables"]
    Parse --> AST["精简语法 AST<br/>Core AST + Dialect Payload"]
    AST --> Sem["统一语义与单一类型层<br/>Name/Scope + Single SqlType"]
    Sem --> MIR["精简语义 IR<br/>ModelProgram + Side-Table 扩展"]

    MIR --> Opt["优化层<br/>RelNode + 独立 RexNode<br/>+ TraitSet/Memo + RelMetadata"]
    Opt --> PlanSQL["多方言反生成<br/>Multi-Dialect Plan-to-SQL"]
    Opt --> Interp["本地执行器<br/>Interpreter / Federated"]

    MIR --> Conv["统一分级转换引擎<br/>Strict / BestEffortAnnotated"]
    Conv --> Emit["目标方言 Emitter<br/>+ 二次语法复验"]
    Conv --> Mig["跨库迁移引擎<br/>收编原 147 处正则"]
```

### 不可违背的工程底线
1. **绝不用 ANTLR / Bison 重写语法层**：保住手写递归下降对上下文关键字的处理和 772 个语法回归资产。
2. **保持 `src/sql/` 纯 C++17、零 Qt 依赖**，不把桌面 UI/数据库会话逻辑引入编译器与优化器。
3. **坚持语义诚实原则**：「未知」即 `Unknown`，`Strict` 模式绝不静默误转；`BestEffortAnnotated` 必须对每处降级/未转换输出明确 `Disposition` 与 `SourceRange`。
4. **客户端优化器定位清晰**：聚焦逻辑改写（Hep + 多方言 `Plan-to-SQL`）、静态诊断（`Advice`）与本地执行（`Interpreter`），不在客户端离线 CBO 物理代价公式上过度内卷。
5. **小步快跑、逐阶段独立提交**：每个 Phase 完成后全量构建并跑通 CTest，不留半成品断档。

---

## 三、分阶段重构规划（Phase 0 → Phase 5）

### Phase 0：头文件分层拆分与巨型编译单元切片
- [x] **0.1 分层拆分 `compiler.hpp`**：按 `source.hpp` → `dialect.hpp` → `ast_expr.hpp` → `ast_stmt.hpp` → `catalog.hpp` → `model_ir.hpp` 拆分，精简 `compiler.hpp` 为顶部 API + umbrella；收窄只用到 `dialect.hpp` / `source.hpp` 的轻量头与源文件包含。
- [x] **0.2 物理切片超大 `.cpp`**：将 `script_context.cpp`（8,455 行）拆分为基础解析/查询、脚本观察（`script_context_observe.cpp`）和方言扩展观察（`script_context_dialects.cpp`）；将 `type_inference.cpp`（7,493 行）拆分为规则辅助（`type_inference_rules.cpp`）、核心推理（`type_inference.cpp`）与调用重载推理（`type_inference_calls.cpp`）。
- **验收标准**：`compiler.hpp` 正文 < 150 行；所有新建头文件可独立编译；全量 CTest 100% 通过。

### Phase 1：词法与语义单轨化（消灭双 Lexer 与 `inferModelTypes` 双轨）
- [x] **1.1 统一词法层**：抽出零 AST 依赖的 `include/quesail/sql/lexical_rules.hpp` + `src/sql/compiler/lexical_rules.cpp`（统一各 dialect 词法标志与注释/Dollar-Quote/引号/多字符算子扫描），重构 `src/sql/lexer.cpp` 为薄适配层并复用至 `src/sql/compiler/lexer.cpp`。
- [x] **1.2 退役 `inferModelTypes` 并单轨化语义类型推导**：将 `inferModelTypes` 独有的 fallback 规则迁入 `TypeInferenceEngine`，彻底删除 `inferModelTypes`；将 `inferSqlTypes` 改为按根语句增量运行于 `script.observe(...)` 之前（配合 `Lowering::refreshDerivedTableDefinition` 与 `syncDerivedOutputTables`），由 `SqlType` 通过 `valueCategory(type)` 统一同步导出 `ModelExpression::type`（消除前后端各自猜类型通道；结构体字段清理并入 Phase 2 瘦身）。
- [x] **1.3 数据驱动算子返回规则目录**：在 `operator_catalog.hpp` 新增 `OperatorResultRule`（`Unknown`/`Fixed`/`FromFirst`/`Common`/`CommonFromSecond`）与 `OperatorInfo::resultRule()`，收敛 `type_inference_calls.cpp` 内建函数返回类型推导。
- **验收标准**：双份 `inferModelTypes` 逻辑归零；词法核心规则收敛单轨；`quesail-sql-*` 10/10 与全量 CTest/UI 测试通过。

### Phase 2：核心 IR 瘦身（Side-Table 方言扩展机制）
- [x] **2.1 提纯核心 `ModelExpression` / `Statement` 字段**：保留跨方言公共语义热字段。
- [x] **2.2 引入稀疏 Side-Table / `DialectPayload`**：将 Oracle 集合/宏、ClickHouse Tuple/Substitution、Redshift SUPER、Trino Row、DuckDB Lambda、Firebird Charset 等方言私有状态抽离为按需索引的分组扩展槽。
- [x] **2.3 同步瘦身消费者检查**：为 `dump` / `printer` / `conversion` 提供统一的扩展检查钩子，防止漏判未知方言载荷。
- **验收标准**：`ModelExpression` 结构体字段数量显著下降（目标 ≤ 20 个核心字段）；内存与回归测试全部通过。

### Phase 3：语法层容错升级与前端继承扁平化
- [x] **3.1 三层错误恢复（Parser Recovery）**：在脚本语句分隔符、SELECT 子句边界（`SELECT/FROM/WHERE/GROUP/HAVING/WINDOW/QUALIFY/ORDER/LIMIT`）与括号/逗号列表引入同步恢复，输出 `ExprKind::Error` 占位节点而非整句丢弃。
- [x] **3.2 多诊断收集与补全联动**：允许单条语法错误语句输出多处精确红线，并让 `completion` 直接利用错误恢复后的 `FROM`/别名上下文，清理脆弱补丁。
- [x] **3.3 拆解 125 个虚函数的 `Parser` 基类**：抽取静态 `DialectCapabilities` 位图与特性表，将方言差异收敛为组合式小型 Parser Hook 接口（Stmt / Expr / Ddl / Type），解除 `parser.cpp` 对具体方言头的反向依赖。
- **验收标准**：错误恢复与补全测试新增覆盖坏语法场景；`Parser` 虚函数数量大幅压降（目标 < 35）；772+ 语法回归全绿。

### Phase 4：打通分级转换与迁移引擎（终结 147 处正则双轨）
- [x] **4.1 引入转换双模式与节点 Disposition**：`convertSql` 支持 `Strict`（现有全校验等价模式）与 `BestEffortAnnotated`（单句/单子句无法等价时保留锚点注释与诊断继续产出，绝不整脚本返回空）。
- [x] **4.2 建立 M → Canonical → N 两段转换**：标准表达（`CASE`/`COALESCE`/`LimitOffset`/标识符/类型）统一归一化，再按目标方言能力表适配发射。
- [x] **4.3 分批收编 `migration_ir.cpp` 正则解析**：先用 `compile()`/`ddl` AST 替换 View / Index / Sequence 解析（干掉过半正则），再用 `compileRoutine()` 替换 Trigger / Routine Header & Body，最后复用类型系统替换 Default 表达式映射。
- [x] **验收标准**：`migration_ir.cpp` 实质性正则解析逻辑迁入编译器前端；`BestEffortAnnotated` 与全套迁移测试（`quesail-migration-v2` / `quesail-migration-agent`）通过。

### Phase 5：优化器 `RexNode` 化、多方言回写与产品闭环
- [x] **5.1 引入独立 `RexNode` 表达式 Arena**：使 `LogicalPlan` 可自由构造/化简/折叠表达式，不再受限于只读 `ModelProgram`。
- [x] **5.2 抽象 `OptimizerDialectPolicy` 解除 PG 硬编码**：覆盖 PostgreSQL、MySQL/MariaDB、Oracle、SQL Server、SQLite 五大主力方言语义。
- [x] **5.3 升级 `plan_sql.cpp` 支持多方言 SQL 反生成**：让 Hep 逻辑改写成果在五大主力方言上都能产出可执行/可审阅的等价改写 SQL，并在桌面端闭环使用。
- [x] **5.4 结构化 Memo（`RelDigest` + 强类型 `TraitSet`/Enforcer）与孤岛收敛**：替代字符串 digest；将 `src/core/column_lineage.cpp` 对齐至 `RelMetadataQuery::columnOrigins`；明确集成或归位 `materialized_view.cpp`。
- [x] **验收标准**：新增多方言 `plan_sql` 与 `RexNode` 测试全绿，桌面端优化与血缘链路打通。

---

## 四、各阶段实测推进记录

> 本节在每个 Phase 完成后补充真实可验证的文件变化、代码行数据与 CTest 通过结果。

- **起点基线（分支 `refactor/sql-compiler-stack`）**：`src/sql/` 357 文件 / 210,741 LOC；`compiler.hpp` 7,824 LOC；`script_context.cpp` 8,455 LOC；`type_inference.cpp` 7,493 LOC。
- **Phase 0（已完成）**：
  - 头文件拆分：`compiler.hpp`（7,824 → **90 LOC**），拆出 `source.hpp`（94）、`dialect.hpp`（375）、`ast_expr.hpp`（1,254）、`ast_stmt.hpp`（4,915）、`catalog.hpp`（558）、`model_ir.hpp`（597），全部支持独立编译；收窄 `dialect_features.hpp`、`operator_catalog.hpp`、`literal_facts.hpp`、`extremum.hpp`、`oracle_null_functions.hpp`、`formatter.hpp`、`outline.hpp`、`script_context.hpp`、`alias_references.hpp` 等 9 处轻量头包含（并同步更新 `scripts/audit-sql-grammar-candidates.py` 读取 `source.hpp`）。
  - 巨型 TU 切片：`script_context.cpp`（8,455 → `script_context_internal.hpp` 1,329 + `script_context.cpp` 2,391 + `script_context_observe.cpp` 4,069 + `script_context_dialects.cpp` 706）；`type_inference.cpp`（7,493 → `type_inference_internal.hpp` 2,564 + `type_inference_rules.cpp` 918 + `type_inference_calls.cpp` 1,670 + `type_inference.cpp` 2,457）。
  - 验证结果：全量构建（1041/1041）0 错误通过；除 `quesail-ui` 因 CTest 硬 240s 超时（独立执行 `quesail-ui-tests` 共 328 passed, 0 failed, 14 skipped, 237.4s）外，70/70 CTest 全部通过；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 1（已完成）**：
  - 统一词法规则层：新增 `include/quesail/sql/lexical_rules.hpp` + `src/sql/compiler/lexical_rules.cpp`，重构 `src/sql/lexer.cpp`（摆脱 `compiler.hpp` 依赖并复用 `lexical::*`）及 `src/sql/compiler/lexer.cpp`（复用 `scanBlockComment`）；新增客户端 `CoreTest` 与编译器 `unifiedLexerRulesParity` 校验。
  - 退役双轨类型推断与目录化：`operator_catalog.hpp` 新增 `OperatorResultRule`；删除 `semantic.cpp` / `parser.hpp` / `model_select.cpp` 中的 `inferModelTypes`，在 `type_inference.cpp` / `type_inference_calls.cpp` 中按根语句增量执行 `inferSqlTypes` 并同步视图与衍生表定义；新增 `phase1TypeCategoryParity` 校验。
  - 验证结果：`quesail-sql-*` 10/10 通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（167.3s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 2（已完成）**：
  - 核心 IR / AST 大型字段间接化：新增 `include/quesail/sql/compiler/ir_box.hpp`（`CopyableBox<T>` / `IndirectOptional<T>`，8 字节深拷贝语义），收缩 `TableSource`（1,864 B → **784 B**）、`Statement`（19,768 B → **3,032 B**）、`ModelTable`（2,000 B → **912 B**）、`ModelStatement`（22,872 B → **3,880 B**）。
  - 稀疏方言扩展载荷与消费者收敛：提纯 `ModelExpression`（88 字段 / 1,344 B → **19 核心热字段 / 240 B**），引入惰性分组 `ModelExpressionExt`（272 B，普通 SQL 表达式 `ext == nullptr` 零分配）及 `ExprDialectPayload` 掩码与 `dialectPayloadMask()` / `hasDialectPayloadOutside()` / `firstDialectPayloadName()` / `forEachDialectPayload()` 统一钩子，收敛 `dump` / `printer` / `conversion` 检查并迁移 ~990 处冷字段调用点；新增 `phase2IrSlimmingAndPayloads` 回归校验。
  - 验证结果：全量构建 0 错误通过；`quesail-sql-*` 10/10 通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（167.9s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 3（已完成）**：
  - 三层错误恢复与多诊断收集：新增 `ExprKind::Error`、`Statement::recovered` 与 `Compilation::recoveredStatements`（保持 `Compilation::statements` 严格承载完整语句）；在语句分隔符、SELECT 子句边界（`projections` / `FROM` / `PREWHERE` / `WHERE` / `GROUP BY` / `HAVING` / `QUALIFY` / `WINDOW` / `ORDER BY` / `queryTail`）与括号逗号参数列表实现受预算约束的同步恢复；新增 `phase3ParserRecoveryAndMultiDiagnostics` 校验。
  - 补全作用域联动：新增 `Completer::recoveredAstScope`（含 CTE 列推导与 `JOIN ON` 子树/左到右 `FROM` 可见性边界），优先消费错误恢复后的部分 AST 作用域；新增 4 组断句补全回归测试。
  - `Parser` 虚继承扁平化与头文件解耦：新增 `parser_hooks.hpp`（`DialectCapabilities` + `ParserStmtHooks`/`ParserQueryHooks`/`ParserExprHooks`/`ParserDdlHooks`/`ParserTypeHooks` 函数指针表）与 `parser_dialect_bridge.cpp`，将 `Parser` 虚函数由 **125 → 21**，扁平迁移 `frontends.hpp` 104 组扩展覆写，并移除 `parser.cpp` 全部 9 个具体方言头反向依赖。
  - 验证结果：全量构建（1043/1043）0 错误通过；`quesail-sql-*` 10/10 通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过（46.21s）；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（169.4s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 4（已完成）**：
  - 分级转换双模式：在 `conversion.hpp` / `conversion.cpp` 新增 `ConversionMode::Strict` 与 `ConversionMode::BestEffortAnnotated`、`ConversionDisposition`、`ConvertedStatementOutcome`（记录每条语句的处置结论与诊断），支持按语句降级/手工注释锚点保留（自动转义嵌套 `*/`）并维持 `Strict` 默认原子语义；新增 `tests/sql/conversion_test.cpp` 回归用例。
  - M → Canonical → N 两段标准化：新增 `src/sql/compiler/conversion_canonical.hpp`，收敛 `TargetDialectCapabilities` / `CanonicalPaginationStyle` 与 `canonicalizeCrossDialectExpressions()`（在 `lowerTarget()` 统一归一跨方言表达式如 SQLite `IFNULL` → `COALESCE`）。
  - 迁移引擎收编与正则清零：`src/core/migration_ir.cpp` 全面切换至编译器 AST（`sql::compiler::compile`）+ `sql::lex()` `LexView` 词法流及安全 UTF-8 `ByteEdit`（View / Sequence / Trigger / Routine Header & Body / CustomType / DefaultExpr），彻底移除 `#include <QRegularExpression>`，正则计数由 **133 → 0**；`src/core/migration_engine_sql.cpp` 在严格转换失败后接入 `BestEffortAnnotated` 诊断透传与多语句局部降级支持，并补齐 `core_migration.json` 8 语种词条（`23607 / 23607` 100% 覆盖）。
  - 验证结果：全量构建（990/990）0 错误通过；`quesail-migration-*` 与 `quesail-sql-*` 12/12 通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过（50.19s）；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（166.9s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 5（已完成）**：
  - 独立 `RexNode` 表达式 Arena：新增 `include/quesail/sql/optimizer/rex.hpp` + `src/sql/optimizer/rex.cpp`（`RexArena::add` / `lowerModelExpression` / `simplify` / `structurallyEqual` / `renderSql`），支持常量折叠（64 位安全整数算术、`NULL IS NULL`）、布尔代数化简与合取去重、`CASE WHEN TRUE/FALSE` 与 `COALESCE(NULL, ...)` 剪枝；`optimizer.hpp` / `optimizer.cpp` 新增 `RelNode::rexPredicates`、`LogicalPlan::rex` 与 `buildLogicalPlan()`。
  - 多方言策略与 `plan_sql` / 桌面闭环：新增 `include/quesail/sql/optimizer/dialect_policy.hpp` + `src/sql/optimizer/dialect_policy.cpp`（`OptimizerDialectPolicy`，覆盖 PostgreSQL / MySQL & MariaDB / SQLite / Oracle / SQL Server 标识符引用、分页、空值排序、CTE 关键字、`DUAL`/`VALUES` 与 `database` 2 段限定符策略），升级 `plan_sql.hpp` / `plan_sql.cpp` 与 `apps/desktop/sql_optimization.cpp`（打通五大方言桌面端「计划 SQL」并补齐 8 语种 `tools.json`，`23609 / 23609` 100% 覆盖）。
  - 结构化 Memo 与血缘收敛：`src/sql/optimizer/memo.cpp` 用结构化 `RelDigest` / `RelDigestHash`、`OrderTrait` / `TraitKey` 与 `JoinGraphKey` 取代全部字符串 `digest` / trait / 签名拼接；`src/core/column_lineage.cpp` 新增 `enrichWithRelMetadata()` 对齐 `buildLogicalPlan()` + `RelMetadataQuery::columnOrigins`；`tests/sql/optimizer_test.cpp` 与 `tests/column_lineage_test.cpp` 新增 `RexNode`、五大方言重编译及血缘校验用例。
  - 验证结果：`quesail-sql-*` 与 `quesail-column-lineage` 11/11 通过；全量构建（988/988）0 错误通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过（50.40s）；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（167.0s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 6A & 6B（已完成）**：
  - Phase 6A（`RexArena` 逻辑化简引擎与 `Hep` 深层改写）：升级 `rex.hpp` / `rex.cpp`（`RexKind::InList`、`RexSimplifyContext` 含 `nonNullInputs` / `inputTypes` / `unknownAsFalse`、32 位溢出安全下推、Dameng/Oracle 空串 nullability 保护、`BETWEEN` / `IN` 下推与 5 遍定点化简：De Morgan 与比较取反下推、非空元数据折叠、Sargable 整数算术移项与 `YEAR()` / `DATE()` 闰年安全半开区间改写、CNF 公共因子提取 / 吸收律 / `OR` 等值链归约为 `IN`、常量等值传播 + 精确 `Int64` `RangeSet` 区间收缩）；在 `hep.cpp` 新增 `HepRule::RexSimplify`（含派生表/投影计算表达式内联下推），在 `memo.cpp` 对齐 `rexPredicates` 常量剪枝与 PG 重载保护，补齐 8 语种 `core_query.json`（`23610 / 23610` 100% 覆盖）。
  - Phase 6B（物理 `OrderTrait` 方向性、高级 `IndexScan`、多方言 `Calc` 与建议增强）：在 `optimizer.hpp` 新增 `OrderKey`、`IndexStatistics::includeColumns` 与 `PhysicalNode::{orderKeys, indexOnly, backwardIndexScan, indexSeekColumns, indexResidualPredicates}` 并接入 `dump.cpp` 与 `apps/desktop/sql_optimization.cpp`；升级 `memo.cpp` `OrderTrait` 为强类型方向与 `NULL` 序匹配，支持逆序 `IndexScan` 消除 `ORDER BY ... DESC` 排序、基于 `rexPredicates` + `predicates` 的多列组合索引前缀定位、基于 `columns ∪ includeColumns` 顺序叶页 I/O 估算的 `Index Only Scan`；在 `calc.cpp` 以 `supportsPlanSqlGeneration()` 解耦多方言 `Calc` 融合，并在 `advice.cpp` 增加无范围键时的 `ORDER BY` 复合索引后缀及投影 `INCLUDE` 覆盖提示。
  - 验证结果：全量构建（990/990）0 错误通过；全量 CTest（`-E "^quesail-ui$"`）70/70 通过（50.47s，含新增 Phase 6A/6B `quesail-sql-optimizer` 与 `quesail-postgres`）；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（168.8s）；`bash scripts/check-ui-standards.sh` 8/8 通过。
- **Phase 7 & 8（已完成）**：
  - 7A（FK/索引目录元数据与智能 JOIN/排序补全）：扩展 `MetadataForeignKey` / `TableDefinition::{foreignKeys, indexPrefixes}` 与四大关系库外键批量采集，实现 `JOIN ... ON` 多跳外键等值推荐、类型匹配/索引前缀/MRU 补全排序加权（同步更新 `tests/core_test.cpp` SQLite 批量元数据采集计数 `5 → 6`）。
  - 7B（SQL 函数签名提示与桌面浮层）：新增 `include/quesail/sql/compiler/signature_help.hpp` + `src/sql/compiler/signature_help.cpp`，支持内置与目录重载签名解析、`INSERT INTO tbl(c1, c2) VALUES (...)` 参数位映射，以及无焦点抢占 `SqlSignaturePopup`（`Alt+Up/Down` 重载切换）。
  - 7C（诊断分级、语义悬浮、CTE/别名跳转与 Quick-Fix 引擎）：扩展 `Diagnostic::{severity, related, quickFixes}`，新增 `symbol_info.hpp/.cpp`（语义悬浮与符号出现位置）与 `quick_fix.hpp/.cpp`（`SELECT *` 展开、`= NULL` 转 `IS NULL`、限定模糊列等 5 类快速修复），接入桌面端 `DiagnosticCard` 修复按钮、`Alt+Enter` 触发与 `F12` 定义跳转，并补齐 8 语种词条（`23613 / 23613` 100% 覆盖）。
  - Phase 8（优化器静态 SQL Lint、`RexSimplify` 内联改写与血缘悬浮）：新增 `include/quesail/sql/optimizer/lint.hpp` + `src/sql/optimizer/lint.cpp`（覆盖无 `WHERE` DML、隐式 `CROSS JOIN`、非 Sargable 谓词/年份函数、`OR` 等值链归约 `IN`、常量过滤、`SELECT *` 等静态规则，基于 `RexArena::simplify` + `renderSql` 生成内联 Quick-Fix，并完善 `RexKind::Or` Pass 4 `InList` 连续归约），接入 `formatColumnLineage()` 字段悬浮血缘提示、`SqlDiagnosticController`/`SqlEditor` 静态 Lint 开关与多严重度波浪线/装订线主题渲染（仅使用 `activeThemeSpec().colors` / `.editor`）。
  - 验证结果：全量 CTest（`-E "^quesail-ui$"`）71/71 通过（46.27s，含新增 `quesail-sql-lint`、`quesail-sql-optimizer`、`quesail-sql-completion` 与 `quesail-core`）；独立 `quesail-ui-tests` 328 passed / 0 failed / 14 skipped（169.2s）；`bash scripts/check-ui-standards.sh` 8/8 通过（`23613 / 23613` 100% 覆盖，0 主题/线程/Qt5.15 违规）。
