# Quesail SQL 平台架构评估：对比 `rowan`、Biome、`cstree` 与 JetBrains PSI

> 版本基线：`feat/sql-platform-v5`（Phase 31–34 落地后评估）  
> 目标：以工程真实性为准则，评估 Quesail 当前 SQL CST、语义引擎、LSP Server 与桌面端 IDE 闭环的真实完整度，并与业界代表性无损语法树/IDE 平台（rust-analyzer `rowan`/`salsa`、`biome_rowan`、`cstree`、JetBrains PSI）进行横向对比，给出可落地的补强与演进路线。

---

## 1. 总体评估结论

按「内核能力 vs 基础设施 vs 桌面端闭环」三层拆解，Quesail 当前并非单一分数，而是呈现明显的**“领域语义强、底层 CST 轻、端到端接线待补齐”**特征：

| 层次 | 评分（10 分制） | 真实状态说明 |
| :--- | :---: | :--- |
| **SQL 多方言编译 + 类型推导 + 优化器 + 转换 + Lint 规则引擎** | **8.5 / 10** | 覆盖数十种 SQL 方言，具备独立 IR、`RexArena` / `Memo` 优化、跨方言 SQL 转换及 40 条优化器联动 Lint 规则（`QSQL001`–`QSQL040`）与 SARIF 2.1.0 输出，是项目最强护城河。 |
| **CST 引擎底座（对比 `rowan` / `biome_rowan` / `cstree`）** | **5.0 / 10** | 满足 100% 字节无损、Trivia 附着、Red/Green 分离、表达式级细化节点与 2000 用例增量 Fuzz 测试；但与主 `Parser -> AST` 双轨并存，尚无字符串驻留、`GreenNodeCache` 子树去重、Fixed-Slot 布局或 CST 无损改写 API。 |
| **零 Qt C++17 SQL LSP Server（`SqlLspServer`）** | **6.0 / 10** | 已覆盖 `initialize`、`didOpen`/`didChange`、补全、Hover、签名帮助、跳转、引用、重命名、CodeAction、格式化、折叠、SelectionRange、DocumentSymbol、InlayHint 与 stdio `Content-Length` 传输；初始版本每次修改均重建 CST 会话、缺少 Auto-DDL Catalog 覆盖、`semanticTokens`、`workspace/symbol` 及增量配置响应。 |
| **桌面端 IDE 闭环（对比 DataGrip）** | **5.5 / 10** | Phase 31 已接入 CST 面包屑、选区格式化、增量扩大选区与 Lint 规则 JSON 配置；但编辑器内嵌提示绘制存在早退缺陷、尚未接入 `computeSqlInlayHints` 语义提示、未持久复用 `IncrementalCstSession`，且工作区 `SqlWorkspaceStubIndex`（跨标签查找引用 / 影响面 / 跨文件重命名）缺少桌面端 UI 入口。 |

---

## 2. 横向对比：`Quesail v5` vs `rowan` / `biome_rowan` / `cstree` / JetBrains PSI

| 对比维度 | `rowan`（rust-analyzer） | `biome_rowan`（Biome） | `cstree`（`rowan` fork） | JetBrains PSI（DataGrip） | **Quesail（v5 基线）** |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **CST 与 AST 的关系** | **单树统一**：Parser 直接产 CST，Typed AST 为零成本指针包装（`cast()`） | **单树 + 固定槽位（Slot）**：所有子节点按语法位置占槽，缺失节点显式占位，$O(1)$ 访问 | **单树统一**：Red/Green 统一模型，面向语言工具复用 | **单树双向绑定**：`ASTNode` 与 `PsiElement` 1:1 映射，支持懒解析 Stub | **双轨并存**：主编译器走 `Parser -> AST -> Model IR`（丢弃 Trivia）；`cst_syntax_tree.cpp` 基于 `lex()` 单独构建 43 类 `SyntaxKind` 的无损树 |
| **文法建模深度** | 全语言完整递归下降 CST（所有表达式、模式、类型、语句） | 全语言完整 CST + 专用 `Bogus` 错误恢复节点 | 完整语法 CST | 全语言 CST + SQL 方言注入（Language Injection） | 语句、核心子句（`WITH`/`SELECT`/`FROM`/`JOIN`/`WHERE`/`GROUP BY`/`HAVING`/`WINDOW`/`ORDER BY`/`LIMIT`/`RETURNING`/DDL/DML）+ 6 类表达式节点（`SelectItemList`/`SelectItem`/`FunctionCall`/`ArgumentList`/`CaseExpression`/`BinaryExpression`），复杂表达式树/DDL 约束子树尚浅 |
| **内存布局与共享** | DST 单块连续堆分配 + `GreenNodeCache` 子树哈希去重 | Slot 紧凑布局 + Trivia 内嵌 Token 内部存储 | `NodeCache` + `Lasso` 全局字符串驻留（32-bit `Spur`） | 轻量 AST + 磁盘序列化 Stub + 软引用（`SoftReference`）按需回收 | 每个 `GreenNode` 持有 `shared_ptr` + `std::vector<variant>`，每个 `GreenToken` 单独持有 `text`、`value` 与 `GreenTrivia` 字符串；无全局字符串驻留与节点池去重 |
| **无损树改写 API** | 提供 `SyntaxNode::replace_with`、`SyntaxEditor` | 极强：`BatchMutation` 直接修改不可变树并自动保留注释、生成最小 `TextEdit` | 支持不可变子树重建 | 极强：`PsiElement.replace/add/delete` 自动维护缩进、空白与引用一致性 | **无树改写 API**：`RedNode` 为只读视图，QuickFix / Rename / Format 仍基于字节 `SourceRange` 手工构造 `TextEdit` |
| **增量解析与计算图** | 块级局部重解析 + **`salsa` 响应式查询引擎**（Early Cutoff，改函数体不重算外部语义） | 增量树 + 单遍扫描 Lint/Format | 缓存节点复用 | `ReparseableElementType` 局部重解析 + `CachedValuesManager` 依赖追踪 | 语句级前后缀 `GreenNode` hash 复用（`IncrementalCstSession`，40 语句改 1 条复用 39/40）；语句内部整条重解析，无 `salsa` 级跨查询语义缓存 |
| **跨文件索引与重构** | `salsa` + Workspace Crate/Module 符号表 + 跨文件查找引用与重命名 | 项目级模块依赖图 | 不内置跨文件索引 | **磁盘持久化 Stub Index**（百万行 SQL 项目不打开文件即可秒搜）+ 冲突检测向导 | 内存态 `SqlWorkspaceStubIndex`（上限 512 文档），支持按文本哈希增量跳过、`findUsages`、`analyzeImpact`、`computeWorkspaceRename`，尚无持久化与冲突交互向导 |
| **SQL 领域深度 & LSP** | 不含 SQL 语义 | 不含 SQL 语义 | 不含 SQL 语义 | 强 SQL 方言库 + Schema 关联 + Refactoring | **优势显著**：几十种数据库方言 + 真实 Catalog 类型推导 + 优化器联动 Lint（40 规则）+ SARIF 2.1.0；LSP 已搭好 14 个核心方法 |

---

## 3. 当前 5 大核心差距剖析

1. **CST 与主编译器 Parser 仍是双轨（最大架构债）**  
   `rowan`/`biome_rowan`/`PSI` 的核心复利来自于“解析一次，格式化/折叠/语义/重构全复用同一棵无损树”。当前 Quesail 无法从 `cst::RedNode` 直接零成本转换为语义 AST/IR 节点，导致复杂表达式层级与部分方言特有 DDL 需要在两端分别维护。
2. **内存分配密度尚非 `cstree` / `biome_rowan` 级别**  
   日常 100KB 级 SQL 脚本在 `IncrementalCstSession` 下响应仅 `~0.23 ms`，但面对 `10MB+` 的大型 DDL dump，全 `std::string` + `shared_ptr` 树会比 `StringInterner + Arena + NodeCache` 方案占用更多堆内存。
3. **已有内核增量与工作区能力在 LSP 与桌面端“未接通或被旁路”**  
   - LSP 在 `didChange` 中每次重建 `IncrementalCstSession` 而非调用 `applyEdit()`，白白退化为全量重解析；
   - LSP 缺少 Auto-DDL Catalog 自动汇聚、`semanticTokens`、`workspace/symbol` 与 `$/cancelRequest` 处理；
   - 桌面端 `SqlEditor::paintEvent` 在 `diagnostics_.isEmpty()` 时直接 `return`，导致无诊断时内嵌 Inlay Hints 无法绘制；且 `SqlWorkspaceStubIndex` 尚未通过右键菜单和对话框暴露给用户。
4. **缺乏 `salsa` 式的语义早期截断（Early Cutoff）缓存**  
   目前每次编辑仍对活动脚本重新运行 `compile()` 与 `lintSql()`；尽管单脚本耗时低，但在超多语句脚本交互下不如语句级语义记忆化理想。
5. **缺少类似 Biome `BatchMutation` 的无损树改写器**  
   目前 QuickFix 与跨文件 Rename 由各自模块手工计算 `SourceRange`；若引入基于 CST 的 `CstEditor` 事务改写器，所有重构都将自动继承注释保留与最小 Diff 能力。

---

## 4. 分阶段演进路线

### 阶段 A：v5.1 立即补齐（补强 LSP + 打通桌面端全链路闭环）
1. **LSP Server 强化**：
   - 切为 LSP `TextDocumentSyncKind.Incremental`（`change: 2`），在 `OpenDocument` 持久持有 `IncrementalCstSession` 并在 `didChange` 时调用 `applyEdit()`；
   - 增加 `loadSchemaSql` 与 CLI `--schema`，并自动索引打开文档中的 `CREATE TABLE` / `CREATE VIEW` / `CREATE MATERIALIZED VIEW` 汇聚进 `effectiveCatalog_`；
   - 实现 `textDocument/semanticTokens/full`、`workspace/symbol`、`$/cancelRequest` 与 `workspace/didChangeConfiguration`。
2. **桌面端全链路接通**：
   - 修复 `SqlEditor::paintEvent` 在无诊断时跳过 Inlay Hints 绘制的早退 bug，并接入 `compiler::computeSqlInlayHints` 语义提示；
   - 在 `SqlEditor` 中持久维护 `IncrementalCstSession`（通过 `contentsChange` 调用 `applyEdit()`），让 CST 面包屑与扩大选区直接复用增量 CST；
   - 新增工作区引用与影响分析对话框（基于 `SqlWorkspaceStubIndex` + `apps/desktop/components.hpp`），通过右键与 `Alt+F7` 串联全部已打开 `QueryPane`/`SourcePane` 标签页，支持读取/写入/DDL/视图依赖分类浏览、跨标签跳转及安全重命名。

### 阶段 B：v6 CST 内核深度升级（对标 `cstree` + `biome_rowan`）
1. 引入无锁/有界 `StringInterner` 与基于内容哈希的 `GreenNodeCache`（显著压缩大型 DDL 树内存）。
2. 为高频父节点引入 Slot 位置映射与专用 `CstEditor`（`replaceNode` / `insertBefore` / `removeNode` -> 自动生成最小 `TextEdit`）。
3. 深化运算符优先级、`JOIN`、窗口帧与 DDL 列约束子树，并与主前端节点建立 `SyntaxPtr` 双向锚定。
4. 在关键编辑路径引入基于语句哈希的 `CompilationCache`（轻量 `salsa` 模式），实现跨语句语义 Early Cutoff。
