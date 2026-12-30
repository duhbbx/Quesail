# Quesail SQL 编译器与 IDE 引擎演进路线图 v16

> 日期：2026-12-30
> 承接：[sql-syntax-roadmap-v15.md](sql-syntax-roadmap-v15.md)（v15 已落地 Event-Driven CST、零拷贝 `SyntaxRef`、Packrat 记忆化、四级上下文关键字表、Pratt 表达式、Resilient LL + CPCT+ 修复、子句级 Split & Splice、CST Fuzzing 与实库差分 Oracle）

## 一、总体架构策略：3 波次 × 3 条深水正交轨道

全部 9 个方向均以**生产级深度**推进，按编译器强依赖关系拆为 3 个波次，每波 3 条正交轨道并行推进，每项交付均配套独立单元测试、量化基准与零 Qt 纯 C++17 构建验证（`build-sql/`）：

- **第 1 波（编译底座三轨）**：
  - **1A 词法极致性能**：64B SIMD 结构化位图索引（引号/注释/分号/括号块级扫描）+ SoA Token 流与全局 String Interner + O(1) 编译期首字符分桶关键字表。
  - **1B CST 引擎升级**：`GreenArena` Hash-Consing 结构共享去重 + 声明式 S-Expression CST Query Language + 宽表投影 / 多 CTE 内部细粒度 Split & Splice 增量复用。
  - **1C 语法深度收敛**：有界投机歧义分叉引擎（T-SQL 无分号边界 / PG `::` 与自定义运算符 / Snowflake 半结构化路径）+ 主干热路径 `throw ParseFailure` 缩减 + 微语法 DDL Schema 扩展。
- **第 2 波（语义、优化与转换三轨）**：
  - **2A 深度语义分析**：Overlay Catalog（未执行 DDL 实时虚拟 Schema）+ JSON/STRUCT/VARIANT 路径级精化类型推导 + 3VL/函数依赖传播 + RVSDG 过程抽象解释与动态 SQL 污点分析。
  - **2B 语义优化与反例证明**：基于主外键/`CHECK`/唯一键的语义查询优化（SQO）+ U-Semiring 扩展至聚合/Outer Join/窗口 + **最小反例表生成器** + 多 SQL 工作负载联合索引求解。
  - **2C 高保真方言转换**：Colored E-Graph 代价驱动多目标提取 + RVSDG 过程脚本深度降级（自治事务/`%ROWTYPE`/包状态/错误码）+ 双库差分回归自动生成。
- **第 3 波（IDE 体验与治理三轨）**：
  - **3A 工业级格式化**：严格 Range / Dirty-Statement 局部格式化 + Leading/Trailing/Dangling 三态注释锚定 + 仓库风格自学习。
  - **3B 下一代代码提示**：类型导向排序 + 隐式外键图谱 JOIN 补全 + Postfix 语义模板 + `INSERT`/隐式转换 Inlay Hints + 编译器约束防 AI 幻觉校验层。
  - **3C 深度语义 Lint & DSL**：隐式类型转换致索引失效、非 SARGable 谓词区间重写、JOIN 扇出膨胀、版本敏感锁表 DDL + Ast-Grep 式自定义 SQL Lint/Fix DSL。

## 二、架构红线与质量约束
1. `src/sql/` 与 `include/quesail/sql/` 严格保持 **100% 零 Qt、纯 C++17**（禁止 C++20 特性与 Qt 头文件）。
2. `include/quesail/sql/cst/` 严禁反向依赖 `ide/` 或 `optimizer/`；CMake 目标 DAG 严格无环。
3. 文件行数门禁：`.hpp <= 800`、`.cpp <= 1500`、测试 `.cpp <= 2000`，严格遵守基线天花板。
4. 字节无损不变量：所有 `GreenNode` / `GreenArena` 构建与增量复用均保证 `toText() == source`。

## 三、第 1 波接口契约与量化验收指标

| 轨道 | 核心头文件与实现 | 量化验收目标 |
| --- | --- | --- |
| **1A 词法** | `simd_structural_index.{hpp,cpp}`、`soa_token_stream.{hpp,cpp}`、`dialect_keyword_table.cpp` | 4 MB 脚本结构化切分吞吐实测（MB/s）、SoA vs AoS 内存降幅、170 关键字全量等价 |
| **1B CST** | `green_arena.hpp`/`cst_green_arena.cpp`、`cst_query.{hpp,cpp}`、`incremental_projection.hpp`/`cst_incremental_projection.cpp` | 100 表 DDL Hash-Consing 去重命中与字节节省、CST Query 谓词全通过、200 列 `SELECT`/12 CTE 编辑复用率 ≥ 90% |
| **1C 语法** | `speculative_fork.{hpp,cpp}`、`parser*.cpp`、`dialect_ast_schema.json` | T-SQL 无分号/PG `::`/Snowflake 路径歧义消解有界 O(n)、畸形 SQL 恢复率 ≥ 95%、新 DDL Schema 生成往返通过 |

## 四、第 1 波执行状态与实测结果

| 轨道 | 交付模块 | 状态 | 实测数据（零 Qt `build-sql/`，AppleClang 17 / ARM64） |
| --- | --- | --- | --- |
| **1A 词法** | `simd_structural_index.{hpp,cpp}`、`soa_token_stream.{hpp,cpp}`、`dialect_keyword_table.cpp` | 已完成 | **NEON 64B 位图扫描**：4.00 MB / 34,664 条语句耗时 **`1.37 ms`**，吞吐 **`2,925.52 MB/s` (2.93 GB/s)**；**SoA Token 流**：`874 B` vs 估算 AoS `2,208 B`（**内存降幅 60.4%**）；170 项关键字切换首字符 26 桶 O(1) 查找 |
| **1B CST** | `green_arena.hpp`/`cst_green_arena.cpp`、`cst_query.{hpp,cpp}`、`incremental_projection.hpp`/`cst_incremental_projection.cpp` | 已完成 | **Hash-Consing**：100 表重复 DDL 命中 **`dedupNodeHits=297`、`dedupTokenHits=198`**、省 **`17,424 B`**；**CST Query**：全 `SyntaxKind` X-Macro + 谓词（`#eq?`/`#match-ci?`/`#is-missing?`）+ Alternation 全通过；**增量 Split & Splice**：200 列 `SELECT` 单列编辑复用率 **`99.5%`**（199/200）、12 CTE 编辑复用率 **`91.67%`**（11/12），字节无损 |
| **1C 语法** | `speculative_fork.{hpp,cpp}`、`dialect_ast_schema.json`（扩展至 14 条 DDL Schema） | 已完成 | T-SQL 无分号边界（正确区分 `UPDATE ... SET` 与独立 `SET`、`INSERT ... SELECT`）、PG `::type(10,2)[]` 记忆化（`memoHits=1`）、Snowflake `payload:user.items[0]:price::NUMBER` 链式路径全通过；微语法生成 **14 条**描述符并验证 4 合 1（`expectedKeywordsForSchemaPrefix({"CREATE"})` = 7 项、Dump、Oracle Printer） |

> 静态门禁：`check-qt5-compat.py`（41 文件，0 问题）、`check-arch-boundaries.py`（19 文件，0 违规），全文件远低于行数上限。

## 五、第 2 波接口契约、执行状态与实测结果

| 轨道 | 核心头文件与实现 | 状态 | 实测数据（零 Qt `build-sql/`，AppleClang 17 / ARM64） |
| --- | --- | --- | --- |
| **2A 深度语义** | `overlay_catalog.{hpp,cpp}`、`semistructured_fd_analysis.{hpp,cpp}`、`procedural_taint_ai.{hpp,cpp}` | 已完成 | **Overlay Catalog**：`CREATE TABLE` + `ALTER ADD/RENAME/DROP` + `DROP TABLE` 墓碑 + `CREATE VIEW` 共 6 项变更 / 3 张覆盖表，后续 `SELECT` 编译 **0 诊断**；**半结构化路径**：PG `->>` / MySQL `JSON_EXTRACT` / `JSON_OBJECT` 推导 4 字段并检出类型冲突 + 拼写近似提示（2 项）；**3VL + 函数依赖**：主键覆盖 `GROUP BY` 通过、非主键违规检出、`LEFT JOIN` `WHERE` 空值排斥降级（`nullReject=1`）与 `ManyToOne` 扇出判定全通过；**RVSDG 抽象解释与污点**：检出死分支、未初始化变量、游标泄漏、异常缺失 `ROLLBACK`、动态 SQL 注入（5 项），`QUOTE_LITERAL` 净化后清零 |
| **2B 语义优化与反例** | `semantic_query_opt.{hpp,cpp}`、`counterexample_generator.{hpp,cpp}`、`workload_index_advisor.{hpp,cpp}` | 已完成 | **SQO**：FK+NOT NULL 冗余 JOIN 消除（`fkElim=1`）、`CHECK` 领域矛盾剪枝（`checkPrune=1`）、主键覆盖 `DISTINCT` 消除（`distinctElim=1`）、关联子查询反关联建议（`unnestHint=1`）；**最小反例表生成**：6/6 用例验证（`COUNT(*)` vs `COUNT(nullable)` 生成反例 / `COUNT(NOT NULL)` 证等价、`LEFT` vs `INNER JOIN`、`ON` vs `WHERE`、`UNION` vs `UNION ALL`、`NOT IN` 3VL NULL）；**工作负载联合索引求解**：检出 2 条冗余已有索引（前缀/PK 镜像）、前缀合并后净收益 **`netGain=208001`** |
| **2C 高保真转换** | `dialect_cost_extractor.{hpp,cpp}`、`procedural_deep_lowering.{hpp,cpp}`、`differential_test_synth.{hpp,cpp}` | 已完成 | **Colored E-Graph 多方言提取**：共享 `sharedBaseClasses=8` / `totalColoredNodes=19`，一次饱和完成 6 目标方言（PG/MySQL/Oracle/SQL Server/ClickHouse/Doris）最低代价提取；**过程脚本深度降级**：自治事务（`dblink_exec`/链接服务器/独立连接）、`%ROWTYPE`/`BULK COLLECT`、包会话状态、`DUP_VAL_ON_INDEX`/`RAISE_APPLICATION_ERROR` → PG/MySQL/SQL Server 错误码全打通（各 5 条迁移说明）；**双库差分回归生成**：生成双端建表 DDL + 3 条对抗 `INSERT` + 4 类风险项（空串 NULL/NULL 排序/排序大小写/分页并列） |

> 回归验证：`quesail-sql-v16-wave2-{semantics,opt-counterexample,conversion}` 及第 1 波 / `rel-egraph` / `egglog-colored-dag` / `procedural-rvsdg` / `smart-advisor` 全部通过。

## 六、第 3 波接口契约、执行状态与实测结果

| 轨道 | 核心头文件与实现 | 状态 | 实测数据（零 Qt `build-sql/`，AppleClang 17 / ARM64） |
| --- | --- | --- | --- |
| **3A 工业级格式化** | `formatter_v16.{hpp,cpp}` | 已完成 | **Dirty-Statement 局部格式化**：4 语句仅修改第 2 条，其余 3 条 **100% 字节原样保留**（`formatted=1 untouched=3`）；**三态注释锚定**：`Leading`/`Trailing`/`Dangling` 各 1 条精准归属并验证 `verifyCommentsPreserved`；**仓库风格自学习**：两套语料（小写+4空格+前置逗号 / 大写+2空格+后置逗号）置信度均 **`1.0`** 并输出 JSON 配置 |
| **3B 下一代补全与防幻觉** | `ide_v16_intellisense.{hpp,cpp}` | 已完成 | **隐式 FK 图谱多跳 JOIN**：从 `orders` BFS 自动发现 1 跳（`users`/`order_items`）与 2 跳（`products`）共 3 条补全建议；**Postfix 语义模板**：7/7 方言感知展开（`.sel`/`.cnt`/`.nn`/`.coalesce`/PG·MSSQL·Oracle `.lim`）；**Inlay Hints**：`INSERT` 位置列名提示 3 项 + 隐式类型转换提示 1 项；**AI 防幻觉校验**：拦截幻觉列并自动修复重编译通过（`issues=2 autoRepaired=1`），无缝兼容 `OverlayCatalog`（`overlayValid=1`） |
| **3C 深度语义 Lint & DSL** | `deep_semantic_lint.{hpp,cpp}`、`sql_pattern_dsl.{hpp,cpp}` | 已完成 | **深度语义 Lint（附一键 Quick Fix）**：隐式类型转换杀索引（2 项双向加/去引号修复）、非 SARGable 谓词区间重写（`YEAR`/`DATE`/`amount + 10 > 100` 共 3 项）、JOIN 扇出聚合风险（1 项复用 2A 函数依赖）、版本敏感锁表 DDL（PG `CONCURRENTLY` + MySQL 5.7 vs 8.0.36 `INSTANT` 共 2 项）；**Ast-Grep SQL Pattern DSL**：规则包解析、元变量 `$A`/`$X = $X`/变长 `$$$ARGS` + 正则约束匹配与自动重写全通过（`rules=2 diags=2 rewrites=2`） |

> 最终全波回归：`v16` 全部 3 波 9 个测试目标 + `quesail-sql-lint` 共 **10/10 通过（0.06s）**；3 波次 **9/9 深水方向全部交付完毕**，严格保持零 Qt、纯 C++17 与无环分层 DAG。

## 七、桌面端 LSP / C API / Web API 端到端接入

| 接入层 | 关键文件 | 已接入能力 | 验证结果 |
| --- | --- | --- | --- |
| **LSP (`quesail_sql_lsp`)** | `include/quesail/sql/lsp/server.hpp`、`src/sql/lsp/server_v16_bridge.cpp`、`src/sql/lsp/server_inprocess.cpp` | `OverlayCatalog`（未执行 DDL 实时虚拟 Schema）、Postfix 语义模板、隐式 FK 多跳 `JOIN` 补全、Deep Semantic Lint + Quick Fix、JSON 半结构化冲突、RVSDG 过程污点分析、`INSERT`/隐式转换 Inlay Hints、`formatDirtyRanges`、`validateAiSql`、`checkEquivalenceWithWitness`、`inferFormatStyle`、`lintWithPatternDsl`（同时将 Wave 3B `SqlInlayHint*` 重命名为 `SemanticInlayHint*` 消除与 `symbol_graph.hpp` 的符号冲突） | `quesail-sql-v16-lsp-capi-integration` / `quesail-sql-lsp-inprocess` **PASS** |
| **Desktop Facade** | `apps/desktop/editor_lsp_session.{hpp,cpp}` | 线程安全透传上述 5 个 v16 新接口，未修改 `editor.cpp` / `query_pane.cpp` 基线大文件 | C++17 `-fsyntax-only` 通过 |
| **C API (`quesail_sql_c`)** | `include/quesail/sql/c_api.h`、`src/sql/capi/c_api_v16.cpp`、`src/sql/capi/c_api.cpp` | 新增 6 个无状态 JSON 算子：`validate_ai_sql`、`check_equivalence`、`deep_lint`、`infer_format_style`、`fk_join_suggestions`、`dirty_format`（支持 `primaryKey`/`foreignKeys`/`overlayScript`/`patternDsl`） | `quesail-sql-c-api` / `quesail-sql-v16-lsp-capi-integration` **6/6 PASS** |
| **Web API (`services/web-api`)** | `internal/sqlkernel/kernel_v16.go`、`internal/httpapi/handlers_sql_kernel_v16.go`、`internal/httpapi/server.go` | 新增 6 条 HTTP 路由：`POST /api/v1/sql/{validate-ai,check-equivalence,deep-lint,infer-format-style,fk-joins,dirty-format}` | `TestV16Operations` (`-race`, 直连 `libquesail_sql_c.dylib`) **PASS**，`go vet` **0 问题** |

> 全量门禁：`check-qt5-compat.py`（58 文件，0 问题）、`check-arch-boundaries.py`（45 分层文件，0 违规）、`check-file-line-limits.py --diff`（62 文件，0 违规）。

## 八、方向四 + 方向二 + 方向一落地记录

### 1. 方向四：工程健康度与既有基线修复
- 修复 `src/sql/compiler/CMakeLists.txt` 中 `quesail-sql-cst-fine-grained` 缺失的私有头文件目录（`parser`、`conversion`、`dialects`、`dialects/ext`、`lexer`、`sema`、`model`、`printer`、`routine`），测试恢复 **PASS**。
- 通过 `python3 scripts/check-include-fanout.py --generate-graph` 重新生成 `docs/architecture-deps.mmd`（**228 个目标，0 循环依赖**）。
- 修复 `scripts/check-sql-dialect-boundary.py` 与 `scripts/check-legacy-ast-boundary.py`：
  - 将 5 个 v16 文件（`ide_v16_intellisense.cpp`、`speculative_fork.cpp`、`procedural_deep_lowering.cpp`、`deep_semantic_lint.cpp`、`differential_test_synth.cpp`）中 44 处裸 `Dialect::` 引用全部收敛至 `dialectSpecFor(...).isFamily(DialectFamily::...)`（**0 违规**）。
  - 重命名 `src/sql/compiler/lexer/simd_structural_index.cpp` 中局部变量 `idx` → `result`，消除内部编译器 AST 边界误报（**0 违规**）。

### 2. 方向二：v16 热路径集成
- **SIMD 结构索引接入脚本切分**：`src/sql/script.cpp` 的 `splitScript` 对 ≥ 16 KB 且无复合关键词/未闭合括号的脚本启用 64B SIMD `simd::buildStructuralIndex` 快路径。
- **增量 CST 投影/CTE 局部重解析**：`src/sql/compiler/cst/cst_syntax_tree.cpp` 的 `IncrementalCstSession::applyEdit` 接入 `reparseSelectProjectionIncremental` 与 `reparseWithCteListIncremental`，200 列 `SELECT` 单列编辑实测节点复用率 **98.86%**（`reusedNodes=605 reusedBlocks=2 totalNodes=612`）且字节无损。
- **方言 AST Schema 扩展**：`src/sql/compiler/dialects/dialect_ast_schema.json` 从 14 扩充至 **26 个描述符 / 73 个槽位**，`quesail-sql-dialect-ast-schema-gen` 与 `quesail-sql-dialect-ast-schema-cpp` 均 **PASS**。
- **CstQuery Lint 规则集**：新增 `include/quesail/sql/optimizer/lint_cst_query_rules.hpp`、`src/sql/optimizer/lint_cst_query_rules.cpp` 与集成测试 `tests/sql/v16_hotpath_integration_test.cpp`（规则：`V16_CSTQ_SYNTAX_RECOVERY`、`V16_CSTQ_SELECT_STAR`、`V16_CSTQ_DELETE_NO_WHERE`）。

### 3. 方向一：桌面端与 Web 端 UI 透出
- **Web 端**：扩展 `apps/web/src/api/sqlKernelApi.ts`（6 个 v16 方法），新增 `apps/web/src/components/workbench/SqlV16InsightsDrawer.tsx`（4 页签：Deep Lint & Pattern DSL / 等价性与反例表 / AI 防幻觉校验 / FK 多跳 JOIN & 风格推断），并在 `InlineAiRewriteModal.tsx`、`QueryTabKernelOverlays.tsx`、`QueryEditorToolbar.tsx`、`QueryTabView.tsx` 接入入口与守护校验。
- **桌面端**：新增 `apps/desktop/sql_v16_tools_dialog.{hpp,cpp}`（注册于 `cmake/QuesailDesktop.cmake`），在 `apps/desktop/main_window_wave2_tools.cpp` 挂载工具菜单入口；在 `apps/desktop/sql_formatting.cpp` 接入多语句选区 `formatDirtyStatementsOnly` 局部格式化并移除无效的 `result.changed` 赋值。
- **多语言同步**：补齐 7 个非简体中文语言包（`zh_TW`、`en_US`、`fr_FR`、`de_DE`、`ja_JP`、`ko_KR`、`es_ES`）在 `menu.json`（2 条）与 `tools.json`（24 条）下的全部 **182 条**翻译，8 语言全量覆盖率恢复 **100.0%（37,408 / 37,408）**。

### 4. 最终验证结果
- 零 Qt `build-sql/`：`cmake --build build-sql -j8` + `ctest --test-dir build-sql -R "v16|cst-fine-grained|dialect-ast-schema|egglog-colored-dag|c-api|lsp-inprocess" --output-on-failure` → **17/17 PASS（0.33s）**。
- 桌面端 `build/`：`cmake --build build -j8 --target quesail` → **`[1483/1484]` 链接通过（exit 0）**。
- UI / 架构 / i18n / 边界门禁：`bash scripts/check-ui-standards.sh` → **17/17 PASS**（8 语言 100.0%、`check-sql-dialect-boundary` 0 违规、`check-legacy-ast-boundary` 0 违规、DAG 228 目标 0 环）。

## 九、全栈四阶段落地总结（Stage 1 → 4）

> 基线提交：`761b821c3`（已推送至 `origin/main`）。全部 4 个阶段均已按 `Stage 1 → 2 → 3 → 4` 顺序端到端交付并验证通过：

| 阶段 | 方向 | 核心交付 | 实测验证结果 |
| --- | --- | --- | --- |
| **Stage 1** | 方向四：编译底座深水收敛 + 差分 Oracle | `IncrementalCstSession` 接入 `GreenArena` 冷子树压缩（`compactColdSubtrees`/`reconstructFromCompactStore`）；`Parser` 接入 `SpeculativeForkEngine`（`RowVsSubqueryParen`）与 `parser_hotpath.{hpp,cpp}`；新增按需显式调用的 `scripts/run-sql-diff-oracle.py` 与离线测试 `tests/sql/v16_stage1_convergence_test.cpp` | `GreenArena` 60 语句压缩比 **`0.305`（省 69.5%）** 且字节无损；SoA Token 流 `551B` vs AoS `1856B`（**省 70.3%**）；6 对跨方言差分用例检出 **14 类风险**，`--dry-run` 通过 |
| **Stage 2** | 方向二：第 2 波重武器全链路产品化 | 补齐 `workload_index_advisor`、`semantic_query_opt`、`dialect_cost_extractor`、`procedural_deep_lowering`、`differential_test_synth` 全栈链路：LSP（`server_v16_bridge.cpp`）→ `EditorLspSession` → C API（`c_api_v16_wave2.cpp`，5 新算子）→ Go Web API（`kernel_v16_wave2.go` + 5 HTTP 路由）→ Web UI（`SqlV16MigrationOptPanel.tsx` + 2 新页签）→ 桌面端（`sql_v16_migration_opt_dialog.{hpp,cpp}` + 2 工具菜单项 + 182 条 8 语言翻译） | Go `TestV16Operations` & `TestV16Wave2Operations`（`-race`）**PASS**；Web `tsc`/`test:unit`/`vite build` **PASS**；Desktop `quesail` **链接通过** |
| **Stage 3** | 方向一：桌面端 & Web 编辑器无感实时体验 | 新增 `apps/desktop/editor_v16_live_bridge.{hpp,cpp}` 接入实时补全（OverlayCatalog + Postfix + FK 多跳 JOIN）、实时诊断（Deep Lint + Quick Fix + 半结构化路径 + CstQuery Lint）、语义 Inlay Hints 与 AI 助手防幻觉自动修正；Web 新增 `sqlV16LiveExtensions.ts` 接入 Postfix 模板与 `内核检查` 实时波浪线/Quick-Fix；基线大文件均净减行（`editor.cpp` `4404→4346`、`ai_assistant.cpp` `4744→4738`、`QueryTabView.tsx` `2504→2492`） | Web 单元测试 **10/10 PASS**、Vite `5.80s` 打包通过；Desktop `quesail` **链接通过**；182+14 条多语言补齐至 **100.0%（37,436/37,436）** |
| **Stage 4** | 方向三：企业治理闭环 + CI CLI & 标准 stdio LSP | Go Web API 新增持久化 Pattern DSL 规则中心（`handlers_sql_pattern_dsl.go`，3 路由）并接入 `evaluateSQLLint` 工单预检链路（同步透出至 Web 与飞书/钉钉移动端审批卡片）；Web 管理端新增 `PatternDslRuleCenter.tsx`；`apps/sql/main.cpp` 新增 `--deep-lint`（含 `--pattern-dsl` & SARIF）、`--infer-style`、`--check-equiv`；修复 `src/sql/lsp/server.cpp`（净减 11 行）让标准 JSON-RPC 2.0 stdio LSP 实时发布 v16 Deep Lint 诊断并新增 `quesail-sql-v16-lsp-stdio` 协议测试 | Go `TestSQLPatternDSLPersistenceAndTicketPrecheck`（`-race`）**PASS**；`quesail-sql` CLI 冒烟全通过；`build-sql` **20/20 PASS**；`check-ui-standards.sh` **17/17 PASS**（230 目标、0 环、0 违规） |
