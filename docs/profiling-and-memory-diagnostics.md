# Quesail 内存监控、多实例共享与性能/泄漏诊断指南

本文档说明 Quesail 内置的**内存监控与火焰图工具**、**多实例协同与并发安全机制**，以及研发/测试环境下的 **CPU 火焰图采样与内存泄漏排查方法**。

---

## 1. 内置「工具 → 内存监控」窗口

从主菜单 **工具 → 内存监控**（`MemoryMonitorDialog`）可非模态打开实时诊断窗口，包含三个标签页：

### 1.1 内存总览
- **Quesail 宿主进程**：显示当前主进程 PID、RSS（常驻物理内存）、macOS 物理占用（PhysFootprint）、虚拟内存以及 Qt/SQLite/GUI 工作区统计。
- **组件内存分布明细**：逐项列出可观测缓存与估算体积：
  - **查询结果缓存**：各个 `QueryPane` 中的结果网格行与预览缓存（来自 `QueryPane::cachedResultBytes()`）。
  - **表数据网格缓存**：各个 `DataPane` 当前加载页的行缓存（`DataPane::cachedDataBytes()`）。
  - **元数据缓存**：`MetadataController` 内存中的数据库快照、对象数与列数估算。
  - **SQL 编辑器文本**：打开的 `QueryPane` 与源码编辑器文档字符占用估算。
  - **导航树节点（估算）**：`NavigationPane::treeItemCount()` 按节点估算占用的内存。
- **共享 JRE / JDBC 网桥进程**：自动在后台线程向本工作区活跃的 JDBC Bridge 发送 `MEMORY_INFO (op 20)`，展示 JVM PID、运行模式（多实例共享守护进程 / 单连接独占）、已用堆 / 提交堆 / `-Xmx` 上限、Non-Heap / Metaspace、线程数、活跃 JDBC 会话数与各 `MemoryPoolMXBean` / `GarbageCollectorMXBean` 明细。
- **可控清理操作**：
  - `释放非活动查询结果缓存`：仅清空非当前标签页、且不在执行中的 `QueryPane` 结果缓存，随后调用 `releaseUnusedProcessMemory()`（macOS `malloc_zone_pressure_relief` / Linux `malloc_trim(0)`）。
  - `清空元数据内存缓存`：清理 `MetadataController` 内存快照；不影响已提交的 SQLite 缓存，随时可按需懒加载恢复。
  - `触发 JRE GC`：在后台线程向共享 JRE 发送 `TRIGGER_GC (op 21)` 执行 `System.gc()`。

### 1.2 火焰图采样
- 支持选择采样目标（当前 **Quesail 主进程** 或 **共享 JRE JVM 进程**）及采样时长（3–30 秒）。
- **macOS**：宿主进程在后台线程调用 `/usr/bin/sample <pid> <seconds> 1 -mayDie`。
- **Linux**：宿主进程在后台线程自动调用 `perf record -F 99 -g -p <pid>` 与 `perf script`，直接解析并渲染火焰图。
- **Windows**：对话框引导使用 `scripts/diagnostics-windows.ps1`、`wpr -start CPU` 或 Visual Studio 诊断工具；JRE 进程可在各平台配合 `jcmd <jvm_pid> JFR.start` / `async-profiler`。
- 采样完成后在原生 `FlameGraphWidget` 中渲染交互式调用栈火焰图：
  - **悬停**：查看完整函数签名、采样次数与 self/inclusive 占比。
  - **点击栈帧**：缩放聚焦该调用子树。
  - **顶部关键字过滤**：高亮匹配字符的栈帧。
  - **导出**：支持导出交互式自包含 HTML 火焰图或 Brendan Gregg `.folded` 栈文件，便于离线分享或归档对比。

### 1.3 开发与泄漏排查
- 汇总当前工作区数据目录、本机环境可直接复制执行的 `sample`、`footprint`、`vmmap`、`leaks`、ASan CMake 构建及 `jcmd` 命令。

---

## 2. 多实例并发与资源共享机制

通过菜单 **文件 → 打开新实例**（快捷键 `Ctrl+Shift+N`）或命令行多次启动（指定同一 `--data-dir` 或默认数据目录）即可同时打开多个 Quesail 窗口实例。

### 2.1 连接配置、设置与状态并发安全
- 工作区锁 `harbor.lock` 不再阻塞副实例启动；所有实例在 `<data-dir>/instances/instance-<pid>.lock` 注册各自活跃锁。
- **只有主实例（持有 `harbor.lock`）**负责 MCP/Agent 本地 `QLocalServer`、`OperationMonitor` 以及关闭时保存默认会话标签；副实例以“新实例”模式打开，关闭时不会覆盖主实例会话。
- `WorkspaceSessionStore::save(..., pruneOrphanDrafts)` 在多实例同时运行时跳过清理外部 SQL 草稿，避免误删其他实例正在编辑的大脚本草稿。
- `MainWindow` 在窗口激活（`QEvent::WindowActivate`）时检查 `connections` 文档 SHA-256 摘要，若有变化则自动热重载连接树，同时保留当前进程内已连接会话的运行态密码。

### 2.2 SQLite 并发写保护（`LocalStore` 与 `MetadataStore`）
- 提高 `sqlite3_busy_timeout` 至 **10,000 ms**，并配合 `retryBusy()` 指数退避重试，避免多实例同时写入连接配置或元数据缓存时触发 `SQLITE_BUSY`。
- 若 `user_version` 与 `journal_mode=wal` 已初始化且表结构完整，打开数据库时跳过多余的 `PRAGMA` 与 DDL 写锁，使纯读启动零阻塞。
- 批量写操作（`MetadataStore::replace` / `invalidate` / `removeProfile` 等）使用 `BEGIN IMMEDIATE` 抢占写事务并对异常路径使用 `!sqlite3_get_autocommit()` 安全回滚。

### 2.3 共享 JRE / JDBC 守护进程（`Bridge.java --serve`）
- 配置 `setJdbcSharedDirectory(dataDir)` 后，同一 Quesail 版本/驱动包指纹共用 `<data-dir>/jdbc-bridge-<hash>.json`（`0600` 权限，包含回环端口与 32 字节安全握手口令 `QSJ1`）。
- 首次需要 JDBC 驱动时通过 `QLockFile` 原子拉起后台 Java 守护进程（无客户端连接且空闲超过 60 秒后自动退出），其余 Quesail 实例直接复用同一 JVM。
- 每个客户端连接拥有独立的 `ClientChannel`、`requests` 请求映射与 `ownedSessions` 集合：任一客户端关闭或异常断开时仅销毁和回滚其自身持有的 JDBC 会话，不影响同一 JVM 上其他实例的连接。

---

## 3. 命令行 / 开发环境 CPU 火焰图流程

### 3.1 跨平台能力总览
| 能力 / 模块 | macOS | Linux | Windows（含 Win7 Qt 5.15） |
| --- | --- | --- | --- |
| 宿主/JRE 进程物理内存 & 虚拟内存 | `task_info` / `proc_pid_rusage` / `malloc_zone_statistics` | `/proc/<pid>/status` | `GetProcessMemoryInfo`（`Psapi`） |
| 主动归还闲置堆内存 | `malloc_zone_pressure_relief` | `malloc_trim(0)`（glibc） | `_heapmin()` + `EmptyWorkingSet` |
| 工作区组件拆分 + JRE Pool/GC 监控 | 支持 | 支持 | 支持 |
| 应用多开 / SQLite WAL / 共享 JRE 守护进程 | 支持 | 支持 | 支持 |
| **内存监控 → 内置火焰图采样** | 原生调用 `/usr/bin/sample` | 原生调用 `perf record` + `perf script` | 提示使用 `wpr` / `diagnostics-windows.ps1` |
| CLI 火焰图与泄漏工具 | `scripts/profile-flamegraph.sh` / `check-memory-leaks.sh` | `scripts/profile-flamegraph.sh` / `check-memory-leaks.sh`（`perf` + `valgrind`/ASan） | `scripts/diagnostics-windows.ps1` + `/fsanitize=address` |

### 3.2 macOS / Linux 一键火焰图脚本
```bash
# 采样正在运行的 quesail 进程 10 秒并打开火焰图 HTML（macOS 使用 sample，Linux 自动使用 perf）
./scripts/profile-flamegraph.sh --seconds 10 --open

# 指定 PID 与输出文件
./scripts/profile-flamegraph.sh --pid <PID> --seconds 15 --output /tmp/quesail-cpu.html
```
脚本将生成 `.folded` 栈文件和自包含 `.html` 火焰图，并在终端打印 Self-Time Top 15 热点函数。

### 3.3 阅读火焰图的要点
- **X 轴宽度**：表示该函数（及其子调用）在采样期间占用的 CPU 时间比例，越宽消耗越高（不代表调用先后顺序）。
- **Y 轴深度**：自下而上为调用栈方向，最顶层平顶（Plateau）代表真正在消耗 CPU 的叶子函数（Self Time）。
- **重点排查目标**：宽平顶出现在 `QTreeWidgetItem`、`QSortFilterProxyModel`、正则表达式解析或主线程同步 I/O 上，通常说明 UI 线程阻塞或无谓重建。

### 3.4 Xcode Instruments / Linux `perf` / Windows WPR / JVM `jcmd`
- **Xcode Instruments**：运行 Time Profiler 附加 `quesail` 进程，可按线程过滤区分 GUI 主线程、`QueryWorker` 与 `DataReadLane`。
- **Linux `perf`**：
  ```bash
  perf record -F 999 -g -p <PID> -- sleep 10
  perf script | stackcollapse-perf.pl | flamegraph.pl > quesail-linux.svg
  ```
- **Windows WPR / WPA**：
  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\diagnostics-windows.ps1 -ProcessId <PID> -ProfileSeconds 10
  ```
- **JVM 内部分析**：
  ```bash
  jcmd <JVM_PID> VM.native_memory summary
  jcmd <JVM_PID> GC.heap_info
  jcmd <JVM_PID> JFR.start duration=30s filename=/tmp/quesail-jre.jfr
  ```

---

## 4. 内存泄漏检测与研发排查工具

### 4.1 便捷检查脚本（`scripts/check-memory-leaks.sh` & `scripts/diagnostics-windows.ps1`）
```bash
# 1) 检查运行中进程的物理内存分布、区域与泄漏（macOS: footprint/vmmap/leaks；Linux: /proc/status/smaps_rollup/pmap）
./scripts/check-memory-leaks.sh --pid <PID>

# 2) 运行单测并检测泄漏（macOS: MallocStackLogging + leaks；Linux: valgrind 或 ASan/LSan 引导）
./scripts/check-memory-leaks.sh --test ./build/tests/quesail-core --functions memoryDiagnosticsProcessAndFlameGraphParsing

# 3) 配置并编译 AddressSanitizer + UndefinedBehaviorSanitizer 构建目录（macOS / Linux）
./scripts/check-memory-leaks.sh --asan-build build-asan
```
Windows PowerShell：
```powershell
powershell -ExecutionPolicy Bypass -File scripts\diagnostics-windows.ps1 -ProcessId <PID> -JrePid <JRE_PID>
powershell -ExecutionPolicy Bypass -File scripts\diagnostics-windows.ps1 -AsanGuide
```

### 4.2 ASan + LSan 运行完整测试集
```bash
QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=halt_on_error=0:detect_leaks=1 \
  ctest --test-dir build-asan --output-on-failure
```
若需重点排查 macOS 长运行后的隐藏堆增长：
1. 在桌面打开 **内存监控**，记录基线 RSS、工作区各项缓存字节数及 JRE 堆已用量。
2. 重复执行「打开查询标签 → 执行大结果查询 → 关闭标签」5–10 次后再次刷新。
3. 执行 `释放非活动查询结果缓存` / `清空元数据内存缓存` / `触发 JRE GC`。
4. 若组件缓存归零但 `footprint` / `vmmap` 中的 `MALLOC_LARGE` 或 `MALLOC_NANO` 持续单调上涨，使用 `leaks <PID>` 或 Instruments **Leaks / Allocations（Mark Generation）** 定位未释放对象。

### 4.3 Qt / C++ 常见内存陷阱自查
- **无父对象的堆分配控件或 Worker**：非模态对话框未设置父对象或未配置 `Qt::WA_DeleteOnClose`，应优先使用 `QPointer` 复用单实例或指定父 `QWidget`。
- **异步取消后回调延迟销毁**：`DataPane` 或 `QueryPane` 已关闭时，后台 `QueryService` 结果到达前必须校验 `QPointer` 或在析构前取消未完成任务。
- **JDBC Bridge 孤立会话**：通过 `--serve` 模式运行的 `Bridge.java` 会依赖 `ClientChannel` 断开回收 `ownedSessions`；若在单元测试直接通过自定义 socket 测试，务必关闭连接或发送 `Close` 请求。
