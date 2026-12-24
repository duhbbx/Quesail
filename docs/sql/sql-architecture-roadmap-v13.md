# Quesail SQL 编译器架构演进路线图 v13

> 日期：2026-12-24
> 承接：[sql-architecture-review-v12.md](sql-architecture-review-v12.md)（Step 0 + Phase A/B/C 已全部落地并通过 158/158 SQL CTest 与 15/15 门禁）

## 一、当前基线（post-v12）

- **核心非注册表方言分支棘轮**：`1,116` 处（89 个文件，已从 `1,150` 收紧 34 处），受 [check-sql-dialect-boundary.py](../../scripts/check-sql-dialect-boundary.py) 约束（`scripts/check-ui-standards.sh` 第 `[15/15]` 项）。
- **核心代码体量热点**：`51,573` 行（`parser.cpp` / `semantic.cpp` / `type_inference*.cpp` / `cst_formatter_*.cpp` / `printer*.cpp` / `dump*.cpp` / `conversion*.cpp`），Top 5 方言分支热点为：
  1. `src/sql/compiler/conversion.cpp`（148）
  2. `src/sql/compiler/parser.cpp`（86）
  3. `src/sql/compiler/parser_clauses.cpp`（43）
  4. `src/sql/compiler/type_inference.cpp`（43）
  5. `src/sql/script.cpp`（39）
- **约束红线**：`src/sql/` 与 `include/quesail/sql/` 保持 **100% 零 Qt、纯 C++17**；严格保持 `quesail_sql_syntax -> quesail_sql_sema -> quesail_sql_ir -> { quesail_sql_optimizer, quesail_sql_ide } -> quesail_sql_lint -> quesail_sql_lsp -> quesail_sql_c` 无环分层 DAG，且 `include/quesail/sql/cst/` 不得依赖 IDE 或 Optimizer 头文件。

---

## 二、现代编译器与数据库前端算法选型

| 领域 | 算法 / 范式 | 解决痛点 | v13 落点 |
| --- | --- | --- | --- |
| 词法与脚本切分 | **SWAR 8 字节并行预扫描**（零严格别名 UB 的 `std::memcpy` 掩码） | 大型 dump 脚本（10MB+）空白/引号/分隔符逐字节扫描慢 | P0.1：`lexical_rules.cpp` + `script.cpp` |
| 函数类型系统 | **表驱动签名 + 返回类型规则求值** | `type_inference_calls.cpp` 重复维护 `if/else` | P0.2：`function_signatures.{hpp,cpp}` |
| 美观打印与格式化 | **Wadler–Lindig Doc IR**（`Group`/`Indent`/`IfBreak`/`Fill`/`LineSuffix`） | AST 打印与 CST 格式化双套排版逻辑漂移 | P0.3：`doc_printer.{hpp,cpp}` |
| 等价验证 | **常量引导 Witness 合成**（从 AST 提取 `c-1/c/c+1` 与字符串常量） | 通用固定池难以命中 `WHERE amt > 42`、`status = 'shipped'` 等业务边界 | P1.1：`equivalence_verifier.cpp` |
| 类型与空值证明 | **双向类型推导 + 流敏感 `IS NOT NULL` 窄化** | 参数 `?`/`$1` 期望类型不准；`WHERE col IS NOT NULL` 后仍标 `Nullable` | P1.2：`flow_type_analysis.{hpp,cpp}` |
| 过程化 SSA | **Braun et al. (2013) 按需最小 SSA**（含 Trivial Phi 自动消除） | 朴素块级 Phi 对分支内未修改变量产生大量冗余节点 | P1.3：`procedural_advanced_analysis.cpp` + `QSQL054`/`QSQL055` |
| 增量语义缓存 | **Salsa 2022 三级 `InputDurability` + 修订时钟** | 高频编辑 SQL 时重复校验低频变更的 `Catalog`/`DialectSpec` 依赖 | P2.1：`incremental.{hpp,cpp}` |
| CST 冷数据内存 | **Hot LRU → Flat `GreenArena` 冷区压缩回填** | 多标签长脚本下 LRU 淘汰直接丢失已解析子树 | P2.2：`cst_green_cache.cpp` + `CompactGreenStore` |
| 方言 AST 扩展 | **TableGen 风格 Schema 描述与代码生成** | `dump*.cpp`（11k+ 行）纯手工序列化样板膨胀 | P2.3：`dialect_ast_schema.json` + `scripts/gen-dialect-ast-schema.py` |

---

## 三、分阶段路线与验收标准

### P0 — 新底座接入热路径（立即降债与提速）

1. **P0.1 SWAR 加速切分接入 `src/sql/script.cpp`**
   - 在 `lexical_rules.{hpp,cpp}` 添加 `skipPlainAsciiSwar` 与声明式 `supportsFastSimpleScriptSplit(DialectProfile)`（不在 `script.cpp` 新增任何裸 `Dialect::` 分支）。
   - `splitScript` 在 `cursor == nullptr` 且支持快路径时直接走零 `Token` 分配扫描，遇到过程块/客户端命令/`SET MODE`/`SET TERM` 自动无损回退。
   - **验收**：500 语句脚本快慢路径字节级 100% 一致，所有既有词法/脚本单测通过。
2. **P0.2 声明式函数签名类型求值**
   - 在 `function_signatures.{hpp,cpp}` 新增 `inferCallTypeFromRegistry(upperName, family, argTypes)`，统一评估 `ReturnTypeRule` 与 `NullPropagation` 并校验 `minArgs`/`maxArgs`。
   - **验收**：覆盖 `COALESCE`/`NULLIF`/`COUNT`/`SUM`/`LENGTH`/`SUBSTRING`/`LOWER`/`REGEXP_LIKE`/`CURRENT_TIMESTAMP`/`ABS`/`SQRT` 及参数个数不匹配回退。
3. **P0.3 `DocArena` AST 查询美化打印器**
   - 新增 `include/quesail/sql/compiler/doc_printer.hpp` + `src/sql/compiler/doc_printer.cpp`（隶属 `quesail_sql_ide`，零裸 `Dialect::` 分支，全由 `dialectSpecFor(profile)` 驱动）。
   - 支持 CTE、JOIN、WHERE、GROUP BY、HAVING、ORDER BY 与多方言分页（`LIMIT/OFFSET`、`OFFSET ... FETCH NEXT`、`TOP`），窄宽（40 列）自动折行、宽屏（140 列）紧凑单行。
   - **验收**：`quesail-sql-doc-printer` 通过且输出可被再次解析。

### P1 — 语义安全与 IDE 精度跃升

1. **P1.1 常量引导 Witness 合成**
   - 在 `EquivalenceVerifier` 中遍历原始与改写 AST，提取整型常量 `c` 的 `{c-1, c, c+1}` 与字符串常量（及 ASCII 大小写变体）注入 witness 行，抓出 `> 42` vs `>= 42`、`= 777` vs `= 778`、`= 'shipped'` vs `= 'pending'` 等边界差异并附带反例。
2. **P1.2 双向期望类型推导 + 流敏感 `IS NOT NULL` 窄化**
   - 新增 `include/quesail/sql/compiler/flow_type_analysis.hpp` + `src/sql/compiler/flow_type_analysis.cpp`（隶属 `quesail_sql_sema`）。
   - `analyzeFlowNullability`：在 3VL 下从 `WHERE` 与内连接 `ON` 合取项识别 `IS NOT NULL` / `NOT (x IS NULL)` / 严格比较 / `IN` / `BETWEEN` / `LIKE` 证明非空列并窄化投影可空性。
   - `inferBidirectionalExpectedTypes`：从比较右值、`CASE` 分支、`FunctionSignatureRegistry` 参数签名自顶向下回传期望类型给 `?`/`$1`/`NULL`。
3. **P1.3 Braun et al. (2013) 最小 SSA 与 `QSQL054`/`QSQL055` 上线**
   - 升级 `buildProceduralSsa(cfg)` 使用 Braun 按需构造 + `tryRemoveTrivialPhi`，记录 `trivialPhisEliminated`。
   - 将 RBAR 游标循环与动态 SQL 污点规则编号迁移至不冲突的 **`QSQL054`**（`lint.proc_rbar_cursor_loop`）与 **`QSQL055`**（`lint.proc_dynamic_sql_taint`），注册进 `LintRuleRegistry` 并接入 `analyzeProceduralFlow(...)`（尊重 `LintOptions::disabledRules` 与行内抑制）。

### P2 — 面向 200+ 方言的长期可扩展性

1. **P2.1 Salsa 2022 三级 `InputDurability` 修订时钟**
   - 在 `IncrementalCompileCache` 引入 `InputDurability { Low, Medium, High }`、`currentRevision()`、`bumpDurability(...)` 与 `durabilityFastSkips`，高频编辑 `Low` 缓冲区时不干扰 `Medium`/`High` 已验证缓存项。
2. **P2.2 `BlockGreenCache` 冷区自动压缩回填**
   - 在 `BlockGreenCache` 内嵌 `CompactGreenStore`：热 LRU 淘汰时无损压缩进 `GreenArena`，未命中时按需解压晋升回热区，暴露 `coldCompactedBlocks` / `coldArenaBytes` / `coldHits` 指标。
3. **P2.3 Schema 驱动 `DialectAst` 描述器生成器**
   - 新增 `src/sql/compiler/dialect_ast_schema.json` 与 `scripts/gen-dialect-ast-schema.py`（支持 `--check` 与 `--emit-header`），并纳入 CTest `quesail-sql-dialect-ast-schema-gen`。

---

## 四、落地验证记录（2026-12-24）

- 零 Qt 独立构建（`build-sql`）：**`160 / 160` 全部 PASS**（耗时 `21.03s`），临时目录已清理。
- 完整构建（`build/`）：全部 8 个 SQL 共享库（`quesail_sql_syntax/sema/ir/optimizer/ide/lint/lsp/c`）与 `quesail_desktop_editor` 编译链接通过；`tests/column_type_spec_test.cpp` 存在工作区既有无关改动编译错误（未触碰）。
- `bash scripts/check-ui-standards.sh`：**`15 / 15` 全部 PASS**。
- 棘轮变化：
  - `scripts/sql-dialect-boundary-baseline.json`：保持 **`1,116`**（89 文件，本轮零新增裸 `Dialect::` / `isXxx()` 分支）；
  - `scripts/file-line-limits-baseline.json`：额外收紧 **1** 个历史文件；
  - `docs/architecture-deps.mmd`：同步至 **`190` targets / `0` cycles**。

---

## 五、后续闭环交付（v14 — Phase 0–3，2026-12-24）

- **热路径接线（Phase 1）**：
  - `type_inference_calls.cpp` 接入 `inferCallTypeFromRegistry(...)` 声明式兜底（且净行数收紧）；
  - `completion_provider_expected_type.cpp` 接入 `findFunctionSignature(...)` 用于参数期望类型与函数候选返回类型排序；
  - `SqlQueryGraph`（`query_graph.{hpp,cpp}`）接入 `InputDurability`（`Low`/`Medium`/`High`）修订时钟、`durabilityFastSkips` 及 `BlockGreenCache` 冷区压缩指标透传（桌面端 `ensureEditorQueryGraph` 自动受益）；
  - `apps/desktop/sql_optimization.cpp` 在 CST 格式化失败时接入 `printQueryWithDocIr(...)` 兜底预览。
- **方言边界收敛与 Schema 驱动 Dump（Phase 2）**：
  - 迁出 `type_inference.cpp`、`parser_clauses.cpp`、`conversion_ddl_rewrite.cpp`、`conversion_matrix.cpp`、`context.cpp`、`joins.cpp`、`script.cpp`、`grouping.cpp` 的大量裸方言分支，基线从 `1,116 → 862 → 595`（84 个文件，较最初 `1,150` 减少 **-48.3%**）。
  - 升级 `scripts/gen-dialect-ast-schema.py` 生成扁平 `kDialectAstSlots` / `kDialectAstKeywords` 与 `findDialectAstStatement(...)`，新增 `dialect_ast_schema_dump.{hpp,cpp}` 并通过 `quesail-sql-dialect-ast-schema-cpp` 校验（零增长 `dump.cpp`）。
- **桌面闭环、E-Graph、Quick-Fix 与基准回归（Phase 3）**：
  - `apps/desktop/sql_optimization.cpp`：虚拟索引建议支持一键复制 `CREATE INDEX` DDL（按钮 + 双击，`Qt::UserRole + 2` 保留跳行功能）；`planSql` 自动挂载后台 `verifySqlEquivalence` 主题色状态徽章（`success`/`danger`/`muted`）。
  - `rex_algebra.cpp`：在 `isEGraphSafeSubtree(...)` 保守守卫下将 `simplifyRexWithEGraph(...)` 接入 `simplifyConjunctsAlgebra(...)`。
  - `procedural_advanced_analysis.cpp` + `procedural_flow.cpp`：为 `QSQL054` / `QSQL055` 附加可执行 `QuickFix` 引导注释并透传 `quickFixes`。
  - 新增 `tests/sql/perf_regression_bench_test.cpp`（CTest `quesail-sql-perf-regression-bench`）覆盖 500 语句 SWAR 快扫与 `SqlQueryGraph` 增量/冷区压缩回归。
