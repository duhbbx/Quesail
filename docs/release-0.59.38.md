# Quesail 0.59.38

Cross-platform and legacy Qt 5.15 (`QUESAIL_WIN7`) improvements for memory diagnostics, flame graph profiling, and developer tooling:

- **Windows Build & Heap Reclamation**: Linked `Psapi` for `quesail_core` on Windows (`GetProcessMemoryInfo`) and implemented `releaseUnusedProcessMemory()` on Windows via `_heapmin()` and `EmptyWorkingSet(GetCurrentProcess())`.
- **Qt 5.15 (`QUESAIL_WIN7`) Compatibility**: Replaced Qt 6-only `QJsonValue::toInteger()` calls in the JDBC shared daemon client and tests with `toVariant().toLongLong()`, switched character literals from `u';'` / `u':'` / `u'\n'` to `QLatin1Char`, and guarded `FlameGraphWidget` mouse event coordinates (`position()` / `globalPosition()` vs `localPos()` / `globalPos()`).
- **Built-In Linux `perf` Flame Graph Support**: Added `parseLinuxPerfScriptOutput()` and Linux `perf record -F 99 -g` + `perf script` capture inside `captureProcessCpuProfile()`, allowing in-app Flame Graph profiling on both macOS (`/usr/bin/sample`) and Linux (`perf`).
- **OS-Aware Diagnostics Guide & CLI Scripts**: Updated `MemoryMonitorDialog` diagnostics commands per OS (macOS / Linux / Windows), extended `scripts/profile-flamegraph.sh` for Linux `perf` and `xdg-open`, enhanced `scripts/check-memory-leaks.sh` for Linux `/proc/smaps_rollup`, `pmap`, and `valgrind`/ASan, added `scripts/diagnostics-windows.ps1`, and documented the full cross-platform capability matrix in [docs/profiling-and-memory-diagnostics.md](profiling-and-memory-diagnostics.md).

## 简体中文

完善内存诊断、火焰图采样与泄漏排查工具链的跨平台支持及 Qt 5.15（`QUESAIL_WIN7`）兼容性：

- **Windows 链接与闲置内存释放**：在 `CMakeLists.txt` 的 Windows 分支补充链接 `Psapi`（供 `GetProcessMemoryInfo` 使用），并为 `releaseUnusedProcessMemory()` 补充 Windows `_heapmin()` 与 `EmptyWorkingSet` 实现。
- **Qt 5.15（`QUESAIL_WIN7`）兼容**：移除共享 JDBC 守护进程与测试中的 Qt 6 专属 `toInteger()` 调用，将字符字面量统一为 `QLatin1Char`，并为 `FlameGraphWidget` 鼠标坐标增加 Qt 5 / Qt 6 条件编译分支。
- **Linux 内置 `perf` 火焰图采样**：新增 `parseLinuxPerfScriptOutput()` 与 `captureProcessCpuProfile()` 的 Linux `perf record -F 99 -g` + `perf script` 采样解析路径，实现 macOS 与 Linux 双平台进程内原生火焰图采样。
- **多平台 CLI 工具与指南**：`MemoryMonitorDialog` 的排查命令标签页改为按 macOS / Linux / Windows 分别生成原生命令；扩展 `scripts/profile-flamegraph.sh` 与 `scripts/check-memory-leaks.sh` 的 Linux `perf` / `smaps_rollup` / `pmap` / `valgrind` 支持；新增 Windows 诊断脚本 `scripts/diagnostics-windows.ps1` 并补充 [docs/profiling-and-memory-diagnostics.md](profiling-and-memory-diagnostics.md) 跨平台能力矩阵。
