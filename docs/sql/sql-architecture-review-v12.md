# Quesail SQL 编译器与语法架构深度审视及演进蓝图（v12）

> 审视日期：2026-12-24  
> 基线位置：`src/sql/` 共 **553 个文件 / 304,813 LOC**（含 `frontends/` 下 **~118 个文件**），`include/quesail/sql/` 零 Qt 依赖（见 [ADR-0001](../adr/0001-sql-tooling-qt-independence.md)）。  
> 前序基线：[v1 重构路线图](sql-architecture-refactor-roadmap.md)、[v2 路线图](sql-architecture-roadmap-v2.md)、[CST/LSP 横向对比](sql-cst-lsp-architecture-comparison.md)、[v11 路线图](sql-syntax-ide-roadmap-v11.md)。

---

## 一、总体判断与现状基线

Quesail 当前的 SQL 内核底座已经显著超越常规数据库客户端：

- **已落地的核心支柱**：
  - 无损 Green/Red CST（[`syntax_tree.hpp`](../../include/quesail/sql/cst/syntax_tree.hpp)）与紧凑扁平 Arena（[`green_arena.hpp`](../../include/quesail/sql/cst/green_arena.hpp)：32 字节 `FlatGreenToken` + 4 字节 `FlatChildRef`）
  - 块级增量 CST 缓存与语句级依赖失效（[`incremental.hpp`](../../include/quesail/sql/compiler/incremental.hpp)）
  - 声明式方言能力表与动态 JSON 方言插件（[`dialect_spec.hpp`](../../include/quesail/sql/compiler/dialect_spec.hpp)、[`dialect_manifest.hpp`](../../include/quesail/sql/compiler/dialect_manifest.hpp)）
  - 所有权无关语义 IR（[`model_ir.hpp`](../../include/quesail/sql/compiler/model_ir.hpp)）与统一作用域解析（`ScopeResolver`）
  - 方言无关过程式 CFG 与固定点数据流分析（[`procedural_ir.hpp`](../../include/quesail/sql/ir/procedural_ir.hpp)）
  - HEP + Cascades `Memo` 优化器（[`optimizer.hpp`](../../include/quesail/sql/optimizer/optimizer.hpp)）、MCV/Histogram/Partition 统计模型、`ExplainFeedback` 实时校准、本地精确执行器（[`interpreter.cpp`](../../src/sql/optimizer/interpreter.cpp)）
  - 声明式重写规则 DSL（[`rewrite_rule_dsl.hpp`](../../include/quesail/sql/optimizer/rewrite_rule_dsl.hpp)）与 40+ 语义 Lint 规则

### 接入 100+ 方言后暴露的两大全局结构债

1. **「多轨表示」导致的 1 变 5 乘数效应**  
   同一条 SQL 在内核中同时存在 `CST` → `Parser AST` → `Model IR` → `Rel/Rex 优化 IR` 四套表示。每新增一类方言语句，常需同步修改 `frontends/*.cpp`、`ast_stmt_*.hpp`、`dump*.cpp`（`dump.cpp` 3,788 行 / `dump_ddl.cpp` 3,193 行）、`printer*.cpp`（`printer.cpp` 3,056 行 / `printer_ddl.cpp` 3,101 行 / `printer_query.cpp` 3,092 行）及 `model_*.cpp`（`model_select.cpp` 3,572 行 / `model_dml_ddl.cpp` 2,885 行）。
2. **`Dialect::` 枚举判断过度扩散**  
   虽然已建立 `DialectSpec` 与 `DialectManifest`，但 `src/sql/` 内显式 `Dialect::` 引用仍有 **1,649 处**（高频热点：`dialect_capability_traits.cpp` 213 处、`frontends/registry.cpp` 161 处、`operator_catalog.cpp` 100 处、`dialect_spec_table.cpp` 70 处、`dialect_capability_traits_syntax.cpp` 69 处、`dialect_script_traits.cpp` 66 处、`src/sql/script.cpp` 62 处）。外部动态加载的 JSON `DialectManifest` 无法穿透这些静态 `switch (dialect)`。

---

## 二、目标终态架构（v12）

```mermaid
flowchart LR
    Src["SQL / 过程脚本源码"] --> Lex["统一单源多模式词法器<br/>(LUT + MPH + Interner)"]
    Lex --> Split["边界切分模式<br/>(零 Token 分配)"]
    Lex --> Parse["Event-Stream Parser<br/>(Pratt + Clause Hooks + Recovery)"]
    Parse --> Arena["Flat GreenArena<br/>(32B Token / 4B ChildRef)"]
    Arena --> View["零拷贝 Typed CST View"]
    View --> Salsa["Salsa 风格增量语义查询<br/>(Early Cutoff)"]
    Salsa --> Canon["Canonical Typed IR<br/>(Side-Table DialectExt)"]
    Canon --> Doc["Wadler-Lindig Doc IR<br/>(统一格式化 + Printer)"]
    Canon --> Proc["Region + CFG / SSA IR<br/>(RBAR 向量化 + 污点分析)"]
    Canon --> Opt["E-Graph + DPhyp + Memo<br/>(ExplainFeedback + 虚拟索引)"]
    Opt --> Verify["Interpreter 等价性验证器<br/>(Differential Testing)"]
    Proc --> Conv["Hub-and-Spoke 转换<br/>(Typed Rewrite DSL)"]
    Opt --> Conv
    Conv --> Doc
    Pack["Unified Dialect Pack<br/>(静态 Codegen + JSON 热加载)"] -.-> Lex
    Pack -.-> Parse
    Pack -.-> Salsa
    Pack -.-> Doc
    Pack -.-> Conv
```

---

## 三、七大模块深度审视与算法建议

### 1. 词法（Lexer）

- **现状痛点**：
  - 存在「双词法路径」：顶层 [`src/sql/lexer.cpp`](../../src/sql/lexer.cpp) + [`src/sql/script.cpp`](../../src/sql/script.cpp) 负责轻量脚本切分，而编译器内核另有一套 [`src/sql/compiler/lexer.cpp`](../../src/sql/compiler/lexer.cpp)（2,016 行）+ [`lexer_bridge.cpp`](../../src/sql/compiler/lexer_bridge.cpp)（883 行）。在 PostgreSQL `$tag$`、Oracle `q'[...]'`、MySQL `DELIMITER`、Firebird `SET TERM`、ClickHouse 特殊字面量等边界上易漂移。
  - 热路径仍存在运行时 `std::string` 大小写拷贝（`toAsciiUpper`）与哈希表关键字查询。
- **优化与算法**：
  - **单源多模式词法器（Single-Source Dual-Mode Lexer）**：让 `script.cpp` 复用同一套表驱动扫描器的「边界扫描模式」（仅维护引号/注释/定界符状态栈并产出语句切分偏移，不构造 Token 字符串）。
  - **256B 字符分类 LUT + 编译期最小完美哈希（MPH / Trie）+ String Interner**：Token 仅保存 `(offset, len, kind, interned_id)`，关键字判定降至 $O(1)$ 无分支查表，10 MB+ SQL Dump 吞吐预期提升 **3–5×**。
  - **声明式 `LexicalProfile` 表**：将引号风格、嵌套注释、行注释符与批分隔符切换（`DELIMITER` / `SET TERM` / `GO` / `/`）数据化，直接由 `DialectManifest` 驱动。

### 2. 语法（Parser / CST / 多方言前端）

- **现状痛点**：
  - [`syntax_tree.hpp`](../../include/quesail/sql/cst/syntax_tree.hpp) 的 `GreenNode` / `RedNode` 仍以 `std::shared_ptr` + `std::variant` + `std::string` 为主，尚未全面切换至已实现的 [`green_arena.hpp`](../../include/quesail/sql/cst/green_arena.hpp)。
  - `frontends/` 下约 118 个文件中存在大量结构相似的 DDL/管理命令与专属子句（如 `STORAGE(...)`、`WITH (...)`、`DISTRIBUTED BY`、`ENGINE =`）。
- **优化与算法**：
  - **Rowan 单轨收敛（Event Stream → `GreenArena` → 零拷贝 Typed View）**：基于已有的 [`parser_events.hpp`](../../include/quesail/sql/cst/parser_events.hpp) 与 [`typed_nodes.hpp`](../../include/quesail/sql/cst/typed_nodes.hpp)，让核心 Parser 输出事件流直接写入 `GreenArena`，AST 退化为 CST 上的轻量指针/索引视图。一次解析同时服务高亮、Outline、格式化、LSP、重构与语义分析。
  - **Pratt Parser + Clause Hook Table**：表达式采用按 `DialectSpec` 覆盖 Binding Power 的 Pratt 解析器；查询与 DDL 主干引入可插拔 Clause Slot（`PREWHERE`、`QUALIFY`、`CONNECT BY`、`SAMPLE`、`MATCH_RECOGNIZE`、`PARTITION BY`），结合通用 [`dialect_ast_parser.hpp`](../../src/sql/compiler/dialect_ast_parser.hpp)，让 **80% 小众方言新语法无需新增 AST 结构体或 Printer 分支**。
  - **Checkpoint + Panic-Mode Follow-Set Recovery**：在语句与子句锚点（`SELECT` / `FROM` / `WHERE` / `GROUP BY` / `;` / `)`）设置同步集合，保障半截 SQL 仍产出完整可补全的 CST。

### 3. 语义分析（Semantic / Scope / Type Inference / Catalog）

- **现状痛点**：
  - [`semantic.cpp`](../../src/sql/compiler/semantic.cpp)（2,458 行）、[`type_inference.cpp`](../../src/sql/compiler/type_inference.cpp)（2,540 行）、[`type_inference_internal.hpp`](../../src/sql/compiler/type_inference_internal.hpp)（2,567 行）、[`script_context_observe.cpp`](../../src/sql/compiler/script_context_observe.cpp)（3,188 行）逻辑高度集中。
  - [`model_ir.hpp`](../../include/quesail/sql/compiler/model_ir.hpp) 中 `ExprDialectPayload` 位掩码给核心 `ModelExpression` 内嵌了 14 个方言专属结构体，持续扩方言会拉大核心 IR 节点体积。
  - [`incremental.hpp`](../../include/quesail/sql/compiler/incremental.hpp) 目前停留在语句级 LRU 缓存，大语句/大包体编辑单行仍会重算整条语句语义。
- **优化与算法**：
  - **Salsa 风格需求驱动增量查询 + Early Cutoff**：将语义阶段拆为纯查询函数：`parse_cst(stmt)` → `symbol_table(stmt)` → `resolve_cte(cte_id)` → `infer_expr_type(expr_id)`。编辑时仅标脏变化子树，若符号签名哈希未变化则截断下游重算，5,000 行脚本可维持 `< 5 ms` LSP 响应。
  - **类型格（Type Lattice）+ 声明式函数签名表**：把硬编码的函数返回类型与重载判断收敛为数据表（支持多态类型变量、变参、`NullPropagation::Strict / Coalesce / AlwaysNonNull` 与 `ImplicitCastCostMatrix`），**一表三用**驱动 Type Inference、LSP `signatureHelp` 与跨方言函数映射。
  - **Side-Table `DialectExt`（ECS 稀疏侧表）**：将 14 个方言专属 payload 移出核心 `ModelExpression`，按 `ExprId` 存入侧表，保持核心 IR 紧凑与缓存友好。

### 4. 格式化（CST Formatter vs AST Printer）

- **现状痛点**：
  - [`cst_formatter_layout.cpp`](../../src/sql/compiler/cst_formatter_layout.cpp)（1,500 行）维护大量布尔状态位（`routineHeader`、`viewBodyOpened`、`firebirdCompoundHeader`、`trinoPrepareHeader`、`proceduralBody` 等），与 1.3 万行 `printer*.cpp` 双轨并存，新方言子句叠加尾注释时易产生状态耦合。
- **优化与算法**：
  - **Wadler–Lindig 代数 Doc IR（Prettier / Biome / Ruff 同款）**：仅需 6 个不可变原语与一套确定性 $O(n)$ 排版器（~250 行），外加统一的 Comment Attachment（前导 / 行尾 / 悬空注释附着规则）。
  - **核心收益**：CST 格式化与 AST/Model 代码生成共享同一个排版后端，130+ 方言自动获得一致的折行、逗号风格、缩进对齐与注释保真能力。

### 5. 过程脚本（Procedural Scripts / Routines / Procedural IR）

- **现状痛点**：
  - 已有高质量方言无关 [`procedural_ir.hpp`](../../include/quesail/sql/ir/procedural_ir.hpp)（`ProceduralCfg` + 固定点可达性、初始化、活性、游标泄漏分析），但仍停留在「只读静态诊断」，跨方言过程转换依然主要落在 AST/Model 层。
- **优化与算法**：
  - **结构化 Region IR + 按需 CFG/SSA 视图（借鉴 MLIR `scf` + `cf`）**：高层保留 `Block` / `IfRegion` / `LoopRegion` / `ExceptionRegion` / `CursorRegion` 以确保输出可读的目标代码（避免满屏 `GOTO`）；底层按需构建 CFG + 轻量 SSA（Cytron / Braun）承载类型传播、定值追踪与事务边界分析。
  - **RBAR 游标转集合（Cursor-to-Set / Loop Lifting）**：针对 Oracle/达梦 → PG/MySQL/TiDB 迁移的性能杀手（`FOR r IN (SELECT ...) LOOP UPDATE/INSERT ... END LOOP`），在 `ProceduralCfg` 上做循环不变式与跨迭代依赖判定（Loop-Carried Dependency Check），满足条件时建议或自动改写为单条 `MERGE` / `UPDATE ... FROM`。
  - **过程内动态 SQL 污点分析（Intra-Procedural Taint Analysis）**：沿 CFG 追踪外部参数是否未经绑定直接拼接进 `EXECUTE IMMEDIATE` / `EXEC(@sql)`，在桌面端诊断与 Web 变更工单预检中自动标记注入风险。

### 6. 跨方言转换（Conversion & Rewrite Rule DSL）

- **现状痛点**：
  - [`conversion.cpp`](../../src/sql/compiler/conversion.cpp)（3,062 行）+ [`conversion_matrix.cpp`](../../src/sql/compiler/conversion_matrix.cpp)（1,412 行）虽已引入 Canonical Matrix，但仍残留部分源/目标对硬编码逻辑。
  - [`rewrite_rule_dsl.hpp`](../../include/quesail/sql/optimizer/rewrite_rule_dsl.hpp) 目前仅支持词法/语法级匹配，缺少类型与可空性守卫，面对 `Oracle '' == NULL`、`a || b`（NULL 传播差异）、`DATE + 1`（天 vs 数值）等语义陷阱容易误改。
- **优化与算法**：
  - **星型架构（Hub-and-Spoke Canonical IR）**：`Source → Canonical Typed IR`（$O(N)$）→ `Semantic Normalization & Portable Lowering`（`CONNECT BY` → Recursive CTE、序列模拟、`MINUS` → `EXCEPT`、空串/NULL 语义补齐）→ `Target Emitter`（$O(N)$），彻底终结 $O(N^2)$ 组合爆炸。
  - **Typed Pattern-Matching Rewrite DSL（借鉴 GritQL / Semgrep）**：给规则增加 `where:` 类型/可空性/方言特性谓词，并自动附带 `FidelityRiskLevel`（`Exact` / `SemanticDiff` / `Emulated` / `ManualReview`）。

### 7. 查询优化（Optimizer: HEP + Cascades Memo + Cost Model + Interpreter）

- **现状痛点**：
  - HEP + Cascades `Memo` + `RelMetadataQuery` + `MCV/Histogram` + `ExplainFeedback` + `Interpreter` 已超过 1.2 万行，但 Cascades 在多表 Join 与关联子查询下容易遭遇 Phase Ordering 耦合与搜索空间膨胀。
  - 客户端/治理平台优化器的核心价值不是替代服务端执行，而是 **「语义等价 SQL 重写 + 虚拟索引推荐 + 实测 EXPLAIN 偏差归因」**。
- **优化与算法**：
  - **轻量 E-Graph（Equality Saturation，`egg` 算法）**：用于 `Rex` 表达式化简、谓词下推、德摩根展开、物化视图改写与冗余 Join 消除。Union-Find + Hashconsing 仅需 ~400–600 行，彻底消除规则顺序依赖并免疫交换律/结合律死循环，最终按 `CostModel` 全局最小代价萃取。
  - **DPhyp 多表 Join 顺序分析**：采用 Moerkotte & Neumann 的 DPhyp + 冲突规则（TES）精确处理 `LEFT` / `FULL` / `SEMI` / `ANTI JOIN` 的合法重排空间。
  - **What-If 虚拟索引推荐器**：复用现有 `IndexStatistics`、`MCV/Histogram`、`RelMetadataQuery` 与 `ExplainFeedback`，枚举候选复合索引（等值列 → 排序/分组列 → 范围列 → `INCLUDE` 覆盖列），用预算受限的贪心/背包求解器输出代价降幅最大的推荐索引组合。

---

## 四、5 个高 ROI 创新杀手锏与 C++17 核心设计草图

> 以下所有设计草图均遵守仓库 `QUESAIL_WIN7`（C++17 兼容、零 Qt 依赖）硬约束。

### 创新 1：基于 `Interpreter` 的 SQL 等价性自动验证器（Differential Equivalence Verifier）

直接复用 3,404 行的 [`interpreter.cpp`](../../src/sql/optimizer/interpreter.cpp)，在 **异构迁移 / 优化改写 / AI SQL 审查** 时自动生成 20–50 组含边界值（`NULL`、空串 `''`、重复键、零值、边界日期）的内存测试表，对比原 SQL 与改写 SQL 的多集输出：

```cpp
struct EquivalenceCase {
  std::string label;                  // e.g. "null_join_keys", "empty_string_boundary"
  std::vector<InMemoryTable> fixture; // 合成边界数据
};

struct EquivalenceVerdict {
  enum class Status { Equivalent, Mismatch, UnsupportedDialectFeature };
  Status status = Status::UnsupportedDialectFeature;
  std::size_t casesExecuted = 0;
  std::string failingCaseLabel;
  std::string diffSummary;            // 首个不一致用例的差异行摘要
};
```

### 创新 2：统一「单一事实源」方言能力包（Unified Dialect Pack）

将分散在 `dialect_capability_traits.cpp`、`dialect_spec_table.cpp`、`operator_catalog.cpp`、`completion_dialects.cpp`、`type_inference_calls.cpp` 中的声明收敛为同构 Schema：内置方言在构建期由 Python 代码生成静态 `constexpr` 表（零运行期开销），第三方/私有方言继续通过 `DialectManifest` JSON 热加载。

### 创新 3：Wadler–Lindig Doc IR 原语草图

```cpp
enum class DocKind : std::uint8_t {
  Text, Line, SoftLine, HardLine, Group, Indent, Concat, IfBreak
};

struct DocNode {
  DocKind kind = DocKind::Text;
  std::uint32_t textId = 0;   // String Interner ID
  std::uint32_t first = 0;    // 子节点区间或主分支 ID
  std::uint32_t second = 0;   // 备用分支 ID (IfBreak) 或长度
  std::int16_t indent = 0;
  bool flatBreaks = false;
};
```

### 创新 4：轻量 E-Graph（Equality Saturation）骨架

```cpp
using EClassId = std::uint32_t;

struct ENode {
  std::uint16_t op = 0;                // RexOp 或归一化算子编码
  std::uint32_t payload = 0;           // 常量/列引用 Interned ID
  std::vector<EClassId> children;      // 规范化（Union-Find root）子节点
};

struct EClass {
  std::vector<ENode> nodes;
  std::optional<double> minCost;
  std::uint32_t bestNodeIndex = 0;
};
```

### 创新 5：RBAR 游标转集合（Cursor-to-Set）准入条件

在 `ProceduralCfg` 中判定一段 `FOR r IN (SELECT ...) LOOP <body_stmts> END LOOP` 是否可安全向量化为单条 `UPDATE ... FROM` / `MERGE`：
1. 循环体内仅含确定性 DML（无 `COMMIT`/`ROLLBACK`/动态 SQL/外部副作用调用）；
2. 不存在对当前目标表的跨迭代读取依赖（Loop-Carried Dependency）；
3. 游标驱动查询可无损投影出主键/唯一匹配键；
4. 若循环内含 `IF cond THEN UPDATE ... ELSE INSERT ... END IF`，则直接映射为标准 `MERGE`。

---

## 五、分阶段渐进演进路线（不推倒重来）

| 阶段 | 核心工程项 | 量化验收目标 |
| --- | --- | --- |
| **P0（低风险、立竿见影降债）** | 1. 落地 Wadler–Lindig **Doc IR** 排版后端，先替换 `cst_formatter_layout.cpp` 布尔状态机；<br>2. 抽离 `type_inference_calls.cpp` 为声明式函数签名表，复用于补全与 `signatureHelp`；<br>3. 统一 `src/sql/lexer.cpp` 与 `src/sql/compiler/lexer.cpp` 的底层扫描状态机 | 格式化与词法边界回归测试 100% 通过；消除双词法漂移 Bug；新方言格式化代码量显著下降 |
| **P1（核心差异化能力跃升）** | 1. 上线基于 `interpreter.cpp` 的 **Differential Equivalence Verifier**（接入迁移工作台、Rewrite DSL 与 AI 审查）；<br>2. 为 `RewriteRulePack` 补充类型与可空性 `where:` 守卫；<br>3. 引入轻量 **E-Graph**（接管 `Rex` 化简/MV 改写）+ **What-If 虚拟索引推荐** | 迁移改写与 AI SQL 可输出自动验证通过率与边界反例；常见 `Rex`/Join 改写不再受规则顺序影响 |
| **P2（面向 200+ 方言的终极扩展性）** | 1. 推进 **Event → Flat GreenArena → Typed CST View** 单轨化，逐步瘦身 `dump*.cpp` / `printer*.cpp`；<br>2. 引入 **Salsa 风格增量语义查询**（Early Cutoff）；<br>3. 升级 `ProceduralCfg` 为 **Region IR + SSA**，落地 RBAR 游标转集合与动态 SQL 污点分析 | 5,000 行脚本 LSP 单次编辑响应 `< 5 ms`；新增方言插件无需改动核心 `switch (dialect)`；`src/sql/` 文件行数门禁持续收紧 |

### 统一验证门禁

每个阶段均须在零 Qt 独立构建下通过：

```sh
cmake -S . -B build-sql -G Ninja -DQUESAIL_COMPILER_ONLY=ON
cmake --build build-sql --parallel
ctest --test-dir build-sql --output-on-failure
python3 scripts/check-arch-boundaries.py
python3 scripts/check-qt5-compat.py
python3 scripts/check-file-line-limits.py
```

---

## 六、落地进展（2026-12-24：Step 0 + Phase A / B / C）

| 阶段 | 已交付模块 | 对应单测（CTest） |
| --- | --- | --- |
| **Step 0** | `scripts/check-sql-dialect-boundary.py` + `scripts/sql-dialect-boundary-baseline.json`（接入 `scripts/check-ui-standards.sh` `[15/15]`）；棘轮基线已从 **1150 → 1116**（减少 34 处裸 `Dialect::` / `isXxx()` 分支） | `scripts/check-sql-dialect-boundary.py` |
| **Phase A1（Doc IR）** | 公共头 `include/quesail/sql/cst/doc_ir.hpp` + `src/sql/compiler/cst_formatter_doc.{hpp,cpp}`：新增 `IfBreak` / `Fill` / `LineSuffix` / `HardLineLiteral` / `join`，以及迭代式 `computeFlatWidths` 预计算（消除深嵌套 `Group` 时的栈拷贝） | `quesail-sql-doc-ir` |
| **Phase A2（词法单源与零分配切分）** | `include/quesail/sql/lexical_rules.hpp` + `src/sql/compiler/lexical_rules.cpp`：256 字节 `kAsciiCharClass` 查找表 + 零 `Token` 分配的 `scanSimpleStatementBoundaries(...)`；通过 `src/sql/script_lines.hpp` 合并 `src/sql/lexer.cpp` 与 `src/sql/script.cpp` 中重复的 `toCompilerProfile`（净删 40 行） | `quesail-sql-lexical-fast-scan` |
| **Phase A3（声明式函数签名表）** | `include/quesail/sql/compiler/function_signatures.hpp` + `src/sql/compiler/function_signatures.cpp`：集中管理函数签名、参数、`ReturnTypeRule`、`NullPropagation`、方言族掩码及跨方言规范名映射；`src/sql/compiler/signature_help.cpp` 改为复用该表（净删 164 行硬编码分支） | `quesail-sql-function-signatures` |
| **Phase B1（差分等价验证）** | `include/quesail/sql/optimizer/equivalence_verifier.hpp` + `src/sql/optimizer/equivalence_verifier.cpp`：基于 `interpreter.cpp` 自动合成边界 witness 行（`NULL`、`''`、0、负数、重复键与未匹配连接键），对比改写前后多重集/有序输出并给出反例 | `quesail-sql-equivalence-verifier` |
| **Phase B2（带类型守卫的 Rewrite DSL）** | 扩展 `include/quesail/sql/optimizer/rewrite_rule_dsl.hpp` + `src/sql/optimizer/rewrite_rule_dsl.cpp`：新增 `FidelityRiskLevel`（`exact`/`semantic_diff`/`emulated`/`manual_review`）、`where` 类型/非空/目标特性/`emptyStringIsNull` 守卫、`previewRewriteRulePackWithContext` / `applyRewriteRulePackWithContext` 与 `builtinMigrationRewritePack()` | `quesail-sql-rewrite-dsl-typed` |
| **Phase B3（轻量 E-Graph & What-If 索引顾问）** | `include/quesail/sql/optimizer/rex_egraph.{hpp}` / `src/sql/optimizer/rex_egraph.cpp`（并查集 + Hashconsing 等式饱和、交换律、吸收律、德摩根律、整数常量折叠与代价提取）；`include/quesail/sql/optimizer/virtual_index_advisor.hpp` / `src/sql/optimizer/virtual_index_advisor.cpp`（基于 `DefaultCostModel` 的等值优先+范围/排序+`INCLUDE` 预算推荐） | `quesail-sql-rex-egraph-advisor` |
| **Phase C1（Flat `GreenArena` 压缩存储）** | 扩展 `include/quesail/sql/cst/green_arena.hpp` + `src/sql/compiler/cst_green_arena.cpp`：新增 `countFlatTokens`、`CompactBlockStats` 与线程安全有界 `CompactGreenStore`（无损文本重建与按需解压） | `quesail-sql-green-arena-compact` |
| **Phase C2（Salsa 风格 Early Cutoff）** | 扩展 `include/quesail/sql/compiler/incremental.hpp` + `src/sql/compiler/incremental.cpp`：新增 `StatementSignature`、`computeStatementSignature` 与 `updateProducerAndCheckCutoff(...)`，在生产者输出签名哈希未变时保留下游缓存并统计 `earlyCutoffHits` | `quesail-sql-incremental-early-cutoff` |
| **Phase C3（Region IR / SSA / RBAR / 污点分析）** | 新增 `include/quesail/sql/optimizer/procedural_advanced_analysis.hpp` + `src/sql/optimizer/procedural_advanced_analysis.cpp`：提供结构化 `ProceduralRegionTree`、轻量 SSA Phi/Def-Use 图、RBAR 游标转集合检测（`QSQL045`）与过程内动态 SQL 污点分析（`QSQL046`，识别 `QUOTE_LITERAL`/`QUOTE_IDENT`/`DBMS_ASSERT`/`QUOTENAME` 与绑定参数 `USING`） | `quesail-sql-procedural-region-ssa-taint` |

- 零 Qt 独立构建验证：`build-sql` 全量 **157 / 157** SQL CTest 全部通过（耗时 11.76s）。
- 行数门禁棘轮：`scripts/file-line-limits-baseline.json` 自动收紧 **2** 个历史文件。
- 架构依赖图：`docs/architecture-deps.mmd` 已重新生成（188 targets，0 cycles）。
