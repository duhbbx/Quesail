# Quesail 0.59.76

## 全生命周期数据库迁移 AI Agent（Phase 1 → Phase 2 → Phase 3）

### Phase 1：任务绑定共享记忆（L1–L3）与受控自动修复闭环
- 新增 `MigrationMemoryStore`（[migration_memory.hpp](include/quesail/migration_memory.hpp)、[migration_memory.cpp](src/core/migration_memory.cpp)），实现 `L1` 任务事实与全局决策、`L2` 已验证改写经验与 `L3` 失败重试轨迹的 `QSaveFile` 原子持久化（`<taskDir>/<taskId>.memory.json`），支持暂停、中断恢复与单表重迁共享上下文，删除任务时同步清理，归档任务锁定只读。
- 引入按 Token 预算控制与 `SchemaRagIndex` 召回的上下文装配器（`buildMigrationPromptContext()`），防止长周期迁移时上下文无限膨胀。
- 新增 `MigrationAgent`（[migration_agent.hpp](include/quesail/migration_agent.hpp)、[migration_agent.cpp](src/core/migration_agent.cpp)）失败聚类诊断与默认 **L2 受控自动修复（`GuardedAutoHeal`）**闭环：同类报错聚为一簇，代表对象修复后自动沉淀 `L2` 规则，同簇其余对象零额外模型调用批量自愈；执行前强制经过静态安全护栏（拦截高危全局 DDL、跨表误删、纯注释 SQL、`Skippable` 物理特性及重复失败 SQL）与本地 `quesail_sql_frontend` 目标方言语法预检，单对象按 `maxAutoRetryRounds` 有界重试（默认 2 轮）。
- 在跨库迁移工作台（[migration_copilot_panel.hpp](apps/desktop/migration_copilot_panel.hpp)、[migration_copilot_panel.cpp](apps/desktop/migration_copilot_panel.cpp)、[data_transfer_pane.cpp](apps/desktop/data_transfer_pane.cpp)）新增可折叠右侧「迁移 AI 副驾驶」抽屉与「任务共享记忆检查器」，支持在 `受控自动修复 / 半自动确认 / 仅分析建议` 之间切换、透明管理 `L1`–`L4` 记忆及基于记忆自由追问。

### Phase 2：S1–S3 画像评估、S7 校验归因、S8 报告增强与脱敏抽样
- **S1–S3 画像深度评估与一键应用策略**：新增 `analyzeMigrationAssessmentWithAi()` 与 `applyMigrationStrategyPatch()`，分析字符集宽度膨胀、循环外键、触发器与 LOB 大字段风险并生成预检修复 SQL/操作建议；一键应用后同步更新 `ColumnLengthPolicy`、`MigrationExecutionOptions` 与 `L1` 决策记忆。
- **S7 迁移后校验差异归因**：新增 `analyzeMigrationVerificationDiffsWithAi()`，自动区分时间微秒尾零（如 `.000000`）、数值末尾零、`CHAR` 尾随空格与 Oracle/达梦空串-NULL 兼容假阳性差异与真实值/缺失行差异，生成双端核对 SQL。
- **S8 AI 报告总结嵌入 HTML / PDF / Word**：扩展 `MigrationTaskReport`（[migration_engine.hpp](include/quesail/migration_engine.hpp)）、JSON 存取（[migration_task.cpp](src/core/migration_task.cpp)）、[migration_engine.cpp](src/core/migration_engine.cpp) 与 [migration_report_dashboard.cpp](apps/desktop/migration_report_dashboard.cpp)，新增 `generateMigrationReportAiSummary()` 与 `attachAiSummaryToReport()`，将健康结论、遗留风险、上线前检查清单及针对已跳过列存储索引（如 CCI）的查询优化建议自动写入 HTML、PDF 与 `.docx` 报告。
- **受控最小必要源库抽样**：新增 `sanitizeMigrationSampleRows()` 与 `inspectMigrationSourceSample()`，默认严格禁用源库样本读取；仅当显式开启 `allowSampleInspect` 时允许只读抽取并硬性封顶 5 行，经 `defaultPiiMaskingConfig()` 及凭证字段脱敏后使用。

### Phase 3：工作区级 L4 跨任务方言知识库与自进化沉淀
- 实现工作区级 `<dataDir>/migration_kb.json`（`saveMigrationKnowledgeBase` / `loadMigrationKnowledgeBase`、`upsertKnowledgeBaseRule` / `setKnowledgeBaseRuleEnabled` / `removeKnowledgeBaseRule`、`queryKnowledgeBaseRulesForDialects`）与 JSON 导入导出（`exportMigrationKnowledgeBaseToFile` / `importMigrationKnowledgeBaseFromFile`）。
- 新增 `desensitizeTextForL4Rule()` 与 `abstractL2RuleToL4KbRule()`，在 L2 规则沉淀至 L4 时自动剥离业务 Schema、对象名、单引号字面量、邮箱、手机号与口令密钥为标准占位符（`<SCHEMA>`、`<OBJECT>`、`'<LITERAL>'`、`<EMAIL>`、`<NUMBER>`、`<SECRET>`、`***`）。
- 新增 `mountKnowledgeBaseRulesIntoTaskMemory()` 与 `applyKnowledgeBaseToMigrationPlan()`，新建或加载同方言组合迁移任务时在零失败重试前自动预优化匹配对象 DDL，并将 `L4` 先验注入 `buildMigrationPromptContext()`；同步在记忆检查器新增「沉淀至 L4 知识库」（含人工审校窗）与「L4 跨任务方言知识库」管理标签页。

### 测试覆盖
- 新增 [tests/migration_agent_test.cpp](tests/migration_agent_test.cpp)（`quesail-migration-agent`），覆盖 Phase 1–3 共 16 项自动化测试并全部通过。
