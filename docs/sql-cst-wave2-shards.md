# SQL CST 统一路线 Wave 2 — 10 分片并发执行手册

> 契约冻结基线：Wave 1（`origin/main` `949fe3174` 之上）。
> 机器校验清单：[wave2-shards.json](../scripts/wave2-shards.json) · 校验脚本：[check-wave2-shards.py](../scripts/check-wave2-shards.py)

## 1. 冻结契约（Wave 2 期间禁止任何分片修改）

以下 10 个共享文件在 Wave 1 冻结，确保 10 个并发 Agent 零头文件冲突：

- `include/quesail/sql/cst/syntax_tree.hpp`（已冻结 15 个通用/命令/类型/过程体 `SyntaxKind`）
- `include/quesail/sql/cst/zero_copy_ast.hpp`（已冻结 16 个零拷贝 `SyntaxRef` 视图）
- `include/quesail/sql/compiler/compiler.hpp`
- `include/quesail/sql/compiler/conversion.hpp`
- `include/quesail/sql/compiler/routine_decl_meta.hpp`
- `include/quesail/sql/compiler/conversion_report.hpp`
- `src/sql/compiler/parser.hpp`
- `src/sql/compiler/cst_syntax_tree.cpp`
- `src/sql/compiler/cst_parser_events.cpp`
- `src/sql/compiler/cst_zero_copy_ast.cpp`

> 如有必须新增的公共接口或 `SyntaxKind`，先回总控走一次契约微调并重新 rebase 所有分片，严禁在分片内私自改写冻结文件。

## 2. 10 分片互斥分工表（共 152 文件 / 96,334 行，0 重叠）

| ID | 分片名 | 层级 | 文件数 | 行数 | 目标职责 | 独立验收命令 |
|---:|---|---|---:|---:|---|---|
| 1 | `frontends-a` | A | 30 | 13,586 | 方言前端批次 A 发射细粒度 `DialectClause`/`DialectStatement`/`OptionClause`/`TypeSpec` | `./build-sql/src/sql/compiler/quesail-sql-syntax-tests tests/sql/syntax` |
| 2 | `frontends-b` | A | 30 | 11,955 | 方言前端批次 B 发射细粒度 CST 事件 | 同上 |
| 3 | `frontends-c` | A | 29 | 13,128 | 方言前端批次 C 发射细粒度 CST 事件 | 同上 |
| 4 | `frontends-d` | A | 18 | 7,241 | 方言前端批次 D 发射细粒度 CST 事件 | 同上 |
| 5 | `parser-query` | A | 9 | 7,310 | 主 `Parser` 查询/表达式/JOIN/时间子句完整无损 CST 发射 | `ctest -R '^quesail-sql-(syntax\|cst-fine-grained\|cst-direct-parity-bench)$'` |
| 6 | `parser-dml-ddl` | A | 5 | 6,474 | 主 `Parser` DML/DDL/MERGE 补齐 `ConflictClause`/`MergeActionClause`/`TruncateClause`/`TypeSpec`/`OptionClause` | 同上 |
| 7 | `model-select-dml` | B | 6 | 12,243 | `model_select*`/`model_expr`/`model_dml_ddl` 改直接消费零拷贝 `SyntaxRef` | `ctest -L sql -E '^quesail-sql-conversion-diff$' -j8` |
| 8 | `model-ddl-dialect` | B | 8 | 8,335 | `model.cpp`/`model_ddl*`/`model_dialect_statements`/`model_syntax_bridge`/`dump.cpp`/`ide_outline_bridge.cpp` 改消费 `SyntaxRef` 并清零 legacy AST 引用 | `ctest -R '^quesail-sql-(foundation\|outline\|cst-fine-grained)$'` |
| 9 | `routine-parser` | C | 9 | 6,728 | 全部过程体解析器补齐 `RoutineHeader`/`VarDecl`/`ReturnStatement`/`AssignStatement`/`CallStatement`/`EmbeddedSqlStatement` CST 事件 | `ctest -R '^quesail-sql-(conversion\|completion-provider\|outline\|cst-fine-grained)$'` |
| 10 | `routine-sema-emit-bridges` | C | 8 | 9,334 | `routine_semantic*`/`routine_emit`/`routine_printer`/`conversion_internal`/`query_inspection`/`ide_routine_bridge` 迁离 `RoutineAst` | `ctest -L sql -E '^quesail-sql-conversion-diff$' -j8` |

## 3. 并发执行与 3 层合流顺序

1. **隔离原则**：每个分片独立建立 `~/Library/Caches/quesail-builds/wave2-shard-<id>-<name>` worktree（绝不触碰主工作区）。
2. **文件边界校验**：每次提交前执行 `python3 scripts/check-wave2-shards.py` 并确认 `git diff --name-only` 仅包含本分片 `files`。
3. **分批合流顺序**：
   - 先合 **Tier A**（Shard 1–6，无损细粒度 CST 发射）→ 跑全量 `17,659` 夹具 + `173` SQL CTests + `16/16` 门禁。
   - 再合 **Tier B**（Shard 7–8，统一 `model_*` 消费 `SyntaxRef`）→ 同上全量回归。
   - 最后合 **Tier C**（Shard 9–10，过程体去 `RoutineAst`）→ 同上全量回归。
4. **Wave 3（Phase K5 物理删壳）**：在 Tier A/B/C 全部合流且 `[16/16]` 归零后，物理删除 `ASTContext`、`Compilation::ast/statements/recoveredStatements`、`RoutineAst`、`DirectCstParser` 双轨胶水，收口为真单引擎。
