# Quesail 0.59.35

Quesail now includes a built-in **Memory Monitor & Flame Graph** diagnostic dialog under `Tools -> 内存监控`, full **multi-instance support** (`File -> 打开新实例`, `Ctrl+Shift+N`) with shared connection profiles, WAL/retry-hardened SQLite metadata stores, and a shared JRE JDBC bridge daemon (`Bridge.java --serve`), plus developer profiling and leak-checking CLI helpers.

- **Memory Monitor (`Tools -> 内存监控`)**: Inspects Quesail host process RSS/footprint/virtual memory, breaks down workspace caches (query results, data grids, metadata snapshots, open editors, and navigation tree items), queries live JRE heap/non-heap/pool/GC telemetry off the GUI thread, and offers targeted cleanup controls (`释放非活动查询结果`, `清理元数据缓存`, `触发 JRE GC`, `释放闲置堆内存`).
- **Interactive CPU Flame Graph**: Captures macOS `/usr/bin/sample` CPU stacks in the background, renders a zoomable/searchable native flame graph, and exports standalone HTML flame graphs and `.folded` stack files.
- **Multi-Instance & Resource Sharing**: Launches secondary windows against the same workspace (`instance-<pid>.lock`), shares a single JRE JVM daemon with per-client session and request isolation, hardens `LocalStore` and `MetadataStore` SQLite transactions for concurrent access, protects in-flight SQL drafts across instances, and reloads shared connection changes on window activation.
- **Dev/Test Profiling & Leak Tooling**: Adds `scripts/profile-flamegraph.sh`, `scripts/check-memory-leaks.sh`, and [docs/profiling-and-memory-diagnostics.md](profiling-and-memory-diagnostics.md).

## 简体中文

本次版本新增内置 **内存监控与火焰图** 诊断窗口（**工具 → 内存监控**）、完整的 **应用多开与资源共享** 能力（**文件 → 打开新实例**，`Ctrl+Shift+N`）以及开发/测试环境下的性能与内存泄漏排查脚本。

- **内存监控（工具 → 内存监控）**：展示 Quesail 主进程物理/虚拟内存与各工作区模块（查询结果缓存、表数据网格缓存、元数据快照缓存、SQL 编辑器文本、导航树节点）估算占用；在后台线程读取共享 JRE JVM 的堆/非堆/内存池与 GC 指标，并提供按需清理非活动查询结果、清空元数据内存缓存、触发 JRE GC 与释放闲置堆内存操作。
- **内置 CPU 火焰图**：在后台线程采集 `/usr/bin/sample` 调用栈并在原生交互式火焰图控件中展示，支持栈帧点击缩放、关键字高亮过滤以及导出独立 HTML 火焰图与 `.folded` 折叠栈文件。
- **多实例协同与并发加固**：通过非阻塞 `harbor.lock` 与 `instances/instance-<pid>.lock` 支持多窗口多开；多个实例自动复用同一个 JRE 守护进程（按客户端连接隔离请求与 JDBC 会话，空闲 60 秒自动退出），强化 `LocalStore` 与 `MetadataStore` 的 SQLite `busy_timeout`/退避重试与 `BEGIN IMMEDIATE` 事务安全，并在窗口激活时自动同步共享连接列表。
- **研发与测试工具**：新增 `scripts/profile-flamegraph.sh`、`scripts/check-memory-leaks.sh` 及诊断指南 [docs/profiling-and-memory-diagnostics.md](profiling-and-memory-diagnostics.md)。
