# Quesail 0.63.1

> **Hotfix / 紧急修复版** · Released `2026-12-23` · Based on `v0.63.0`

## 重点更新 / Highlights

- **DuckDB 全功能补齐**：新增 Lakehouse / 多 Catalog / `ATTACH` & `DETACH` 管理、MotherDuck 云端连接与文件加密支持、`EXPLAIN ANALYZE` 执行计划、查询异步软取消（`duckdb_interrupt`）与实时进度反馈、`GEOMETRY` WKT 自动投影、嵌套类型 JSON 详情检查器，以及可筛选表格化的扩展（Extensions）与 Secret 管理界面（`3d3d5a5ef`）。
- **独立 Worker 全面解耦与主包瘦身**：新增零 Qt 纯 C++17 `quesail-duckdb-worker`；统一 Go Worker（MongoDB / Cassandra / Kafka / ZooKeeper / NebulaGraph / Azure Service Bus）异步软取消与协议握手；将全部 7 个外部 Worker 移出 macOS / Linux / Windows 桌面主安装包，改由「驱动与运行时」按需下载安装（`3d3d5a5ef`）。
- **独立组件清单与离线升级可靠性**：引入按协议代际（`p1`/`p2`...）分桶的 `components-manifest.json`（含 URL 白名单与可选 Ed25519 验签）及独立 5 平台发布流 `.github/workflows/release-components.yml`；支持本地 `.tar.gz` / `.tgz` / `.zip` 离线导入与更新；替换组件前自动执行二进制 `--info` 校验、断开占用连接并带退避重试与原子回滚（`3d3d5a5ef`）。
- **驱动下载稳定性修复**：下载校验改为直连 `.sha256` sidecar → `SHA256SUMS.txt` → GitHub API 兜底，规避未认证 API 限流并修复失败后的校验提示状态（`3d3d5a5ef`）。

## 新功能 / Features

- **duckdb,drivers**: complete DuckDB suite and decoupled standalone worker lifecycle (`3d3d5a5ef`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.63.0...v0.63.1
