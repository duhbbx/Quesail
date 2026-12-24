# ADR 0005: Capability-Driven `QueryPane` Surface for Multi-Engine & NoSQL Workloads

- **Status**: Accepted
- **Date**: 2026-12-24

## Context

Quesail supports over 100 database kinds spanning relational SQL, CQL (Cassandra / ScyllaDB), document stores (MongoDB / CouchDB / DynamoDB), search engines (Elasticsearch / OpenSearch / Solr / Meilisearch), vector stores (Qdrant / Milvus / Weaviate / Chroma), graph databases (Neo4j / NebulaGraph), time-series engines (InfluxDB / VictoriaMetrics / TDengine / IoTDB), KV / config registries (Redis / Etcd / ZooKeeper / Consul / Nacos), and message queues (Kafka / RabbitMQ / RocketMQ / Pulsar).

Previously, `QueryPane` accumulated scattered `if (isXxxFamily / driver == DatabaseKind::...)` branches and five separate hardcoded workbench buttons (`searchWorkbench_`, `mongoWorkbench_`, `mqWorkbench_`, `graphWorkbench_`, `olapTsWorkbench_`), causing:
- Dead, greyed-out ACID transaction controls on non-transactional engines.
- Misleading session labels (for example `"HTTP 独立会话"` on native CQL binary connections).
- Redundant `"默认数据库"` / `"默认 Schema"` dropdowns and SQL-only bottom tabs on NoSQL engines.
- Growing friction and regressions every time a new engine was added.

## Decision

1. **Declarative `QuerySurfaceSpec` (`apps/desktop/query_surface_spec.{hpp,cpp}`)**:
   All `QueryPane` chrome, labels, scope slot visibility/placeholders, session bar mode, diagnostic slot (`SqlExplain` / `CqlTrace` / `MongoExplain`), SQL compiler tabs, result surface defaults, cursor paging support, time-series quick bar, template family, and workbench button metadata are computed in one pure descriptor function `querySurfaceSpec(...)`.
2. **Single polymorphic workbench slot (`engineWorkbench_`)**:
   `QueryPane` owns one workbench button whose label, icon, `objectName`, and emitted signal are driven by `QuerySurfaceSpec::workbenchKind`.
3. **Modular sibling helpers & toolbar extensions**:
   - `apps/desktop/query_toolbar_extensions.{hpp,cpp}` owns toolbar surface application and multi-engine command templates.
   - `apps/desktop/query_result_surface.{hpp,cpp}` owns generalized table/document/JSON/tree result switching, LWT notices, and chart tab preference.
   - `apps/desktop/query_pane_*_bar.{hpp,cpp}` hosts optional per-paradigm toolbar controls (CQL consistency, time-series range & auto-refresh).
   - `apps/desktop/nosql_editor_completion.{hpp,cpp}` and `include/quesail/query_cursor_paging.hpp` isolate non-SQL completion and native cursor pagination.
4. **Paradigm-based entrypoint routing**:
   - Resource-oriented engines (`MQ`, `KV / Config`, `Redis`) route `New Query` directly to their dedicated workbenches (`MqWorkbenchPane`, `KvBrowserPane`, `RedisConsole`) unless `forceSqlEditor = true`.
   - Hybrid engines (`Search`, `MongoDB`, `Graph`, `OLAP / Time-Series`) respect the `preferDedicatedWorkbenchOnNewQuery` preference.

## 3-Step Checklist for Adding a New Database Engine

1. Update `querySurfaceSpec(...)` in `apps/desktop/query_surface_spec.cpp` (never add new engine branches or dedicated `*Workbench_` buttons in `query_pane.hpp` / `query_pane.cpp`).
2. Add templates/extensions in `query_toolbar_extensions.cpp` or a dedicated `query_pane_*_bar.{hpp,cpp}` sibling if the engine needs custom toolbar controls, and wire completion/paging in `nosql_editor_completion.cpp` / `query_cursor_paging.cpp`.
3. Add or extend tests so `exhaustiveDatabaseKindSurfaceInvariants()` in `tests/query_surface_spec_test.cpp` passes for the new `DatabaseKind`.

## Consequences & Enforcement

- **Layer 1 (Unit Invariants)**: `QuerySurfaceSpecTest::exhaustiveDatabaseKindSurfaceInvariants()` asserts capability invariants across every `DatabaseKind` in `quesail::allDatabaseKinds()`.
- **Layer 2 (Static Gate)**: `scripts/check-query-surface-boundary.py` runs as `[14/14]` in `scripts/check-ui-standards.sh` with strict ratchet ceilings on `query_pane.hpp` (`0` engine branches / `0` dedicated workbench members) and `query_pane.cpp`.
- **Layer 3 (Documentation)**: This ADR and `docs/adr/README.md`.
- **Layer 4 (Agent & Reviewer Contract)**: Summary rule recorded in `AGENTS.md`.

## Addendum: Multi-Engine Surface Extension (2026-12-24)

The same declarative capability model was extended across the remaining multi-engine desktop surfaces:

1. **`DataSurfaceSpec` & `DataJsonSurfaceWidget` (`apps/desktop/data_surface_spec.{hpp,cpp}`, `apps/desktop/data_pane_json_view.{hpp,cpp}`)**:
   Drives `DataPane` view switching (`TableOnly` vs `TableOrJson` reusing `populateQueryJsonTree`), vector folding via `ResultModel::summarizeVectorCell`, cursor paging indicators, filter/criteria/query labels, page sizes, write-button visibility, and data-tool placement.
2. **`CatalogSurfaceSpec` (`apps/desktop/catalog_surface_spec.{hpp,cpp}`)**:
   Centralizes `QueryScopeSpec`, transaction capability detection, catalog request node kinds, namespace-expand routing in `query_context_controller.cpp`, and `CatalogActivationAction` double-click routing in `NavigationPane::activate`.
3. **Non-SQL Syntax Highlighting (`apps/desktop/nosql_syntax_highlighter.{hpp,cpp}`)**:
   Extracts dedicated highlighters for Cypher, nGQL, PromQL, Flux (with InfluxQL/SQL fallback), Search REST + JSON, MongoDB `$operator` JSON commands, and Redis out of `editor.cpp`.
4. **KV Browser Batch Export & Config Diff (`apps/desktop/kv_browser_export.{hpp,cpp}`)**:
   Adds bounded LCS line diffing and JSON / YAML / Properties batch export to `KvBrowserPane`.
5. **Extended Boundary Ratchets**:
   `scripts/check-query-surface-boundary.py` now also enforces downward-only ceilings on `apps/desktop/data_pane.cpp`, `apps/desktop/query_context_controller.cpp`, and `apps/desktop/navigation_pane.cpp`.
