# Quesail 0.59.73 Release Notes

## New Features

1. **Configurable CSV `NULL` Export Text (`ExportOptions::csvNullText`)**
   - CSV result exports now default `NULL` cells to empty strings instead of literal `\N`.
   - Callers can override `ExportOptions::csvNullText` (or set the `quesailCsvNullText` widget property) when explicit markers such as `NULL` or `\N` are needed.

2. **Horizontal Mouse Wheel Scrolling for Tab Bars**
   - Added overflow-aware wheel scrolling to `WorkspaceTabBar` and `QueryPane::resultTabs` via `handleTabBarWheelEvent`, allowing users to scroll horizontally across overflowing tab strips without switching the active tab.

3. **Data Import Wizard Primary-Key Upsert Conflict Mode**
   - Added `ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey` (`按主键更新 (Upsert)`) alongside error and duplicate-ignore strategies.
   - Generates and executes native `ON DUPLICATE KEY UPDATE` (MySQL / MariaDB / TiDB / OceanBase) and `ON CONFLICT (...) DO UPDATE SET ...` (PostgreSQL / SQLite / DuckDB / PG-family) statements using mapped table primary keys, with explicit feedback when no primary key is mapped or a dialect lacks native upsert syntax.

4. **SVG, PNG, and HTML Export for Estimated Execution Plans**
   - Added `estimatedPlanSvg`, `estimatedPlanHtml`, and `EstimatedPlanView::renderPlanPng` so execution plans can be exported as vector SVG diagrams, high-DPI PNG images, self-contained HTML reports, or JSON.

5. **Oracle & OceanBase Oracle Partition Metadata Viewer**
   - Added `TablePartitionInfo`, `oceanBaseOraclePartitionMetadataSql`, and `readOraclePartitionDetails` querying `ALL_TAB_PARTITIONS` and `ALL_PART_TABLES`.
   - `TablePane` now presents a dedicated read-only **分区** tab displaying partition name, position, partitioning/subpartitioning strategy, boundary `HIGH_VALUE`, tablespace, and estimated row counts when inspecting partitioned tables.

6. **OpenAI Responses API Prompt Cache Key**
   - Added `AiModelRequest::promptCacheKey` and wired `responsesBody` to transmit `prompt_cache_key` per AI assistant conversation session to improve prompt cache hit rates.

## Bug Fixes & Compatibility

7. **Suppress Auto-Completion on Single-Letter Token + Space**
   - Added `SqlEditor::shouldAutoTriggerCompletionOnSpace` so typing a single-letter table alias followed by space (such as `SELECT * FROM users t `) no longer pops up unwanted auto-completion suggestions.

8. **Preserve PgBouncer Logical Database Alias**
   - Added `effectivePostgresDatabaseName` and `ensureConfiguredPostgresDatabaseListed` so PostgreSQL / PgBouncer connections keep the configured logical database name (such as `current`) in the navigation tree instead of substituting or failing against physical backend database names.

9. **Show Leader Broker Endpoint in Kafka Consumer Group Lag**
   - Added `formatKafkaBrokerEndpoint` and enriched `KafkaDatabase::lag` to resolve cluster partition leaders and display the `Leader Broker` host/IP and port alongside topic, partition, offsets, and lag.

10. **Persist MQTT Subscribed Topics per Connection**
    - Added `loadSavedMqttTopics`, `saveMqttTopics`, `addSavedMqttTopic`, and `removeSavedMqttTopic`, merged persisted filters under `mqttTopics` catalog nodes, and exposed **添加持久订阅 Topic** and **移除已保存订阅** context actions.

11. **Opt-In Grid Column Order Persistence**
    - Column drag-and-drop reordering in table/result grids now remains session-local by default without auto-saving; added explicit **保存当前列顺序** and **重置列顺序** actions (`saveGridColumnOrder`, `applySavedGridColumnOrder`, `resetGridColumnOrder`).

12. **ShenTong (`Oscar`) Schema & Table Import Support**
    - Added import/table creation actions (`ImportTable`, `ExportTable`, `NewTable`) on non-system `schema` and `tables` catalog nodes for ShenTong (`DatabaseKind::Oscar`), alongside verified `table` import actions while preserving system-schema guards.
