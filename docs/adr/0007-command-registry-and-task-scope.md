# ADR 0007: Unified `CommandRegistry` & `TaskScope` Structured Concurrency

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

1. Desktop panes and dialogs independently duplicate `QThread::create` / `createGuardedThread` + `quint64 requestSeq_` + `quesail::Cancellation` + `~Pane() { wait(5000); }` boilerplate (~87 sites across `apps/desktop/`). This creates risks of blocking the GUI thread on tab/window close, unbounded thread creation under rapid user interaction, missed `setBusy(false)` updates after cancellation, and inconsistent error handling.
2. `MainWindow` currently coordinates 70+ commands across menus, toolbars, context menus, Command Palette, and Agent tools via scattered `QAction` / slot wiring spread across 30+ `main_window_*.cpp` files.

## Decision

1. **Structured Concurrency via `quesail::ui::TaskScope` (`apps/desktop/task_scope.{hpp,cpp}`)**:
   - Every pane or dialog that launches stateless, one-shot, or latest-wins background work owns a child `TaskScope` instead of raw `QThread` handles, manual sequence counters, and destructor `wait(...)` calls.
   - Work executes on bounded `TaskLane` pools configured with `quesail::sql::compiler::workerStackBytes` stack size and 30 s idle expiry:
     - `TaskLane::Metadata`: max 2 threads
     - `TaskLane::QueryAux`: max 4 threads
     - `TaskLane::BackgroundProbe`: max 2 threads
   - `runLatest<ResultT>(key, lane, category, work, onUi[, onError])` automatically supersedes prior work on the same `key`, validates both sequence and cancellation on the GUI thread before delivering `onUi` or `onError`, routes progress updates safely through `TaskContext::postProgress(...)`, and cancels all active tokens in `~TaskScope()` without blocking the GUI thread.
   - Long-lived stateful driver sessions (`DbWorker` / `QueryPane` execution sessions) remain on dedicated worker threads per [ADR-0002](0002-worker-thread-driver-isolation.md); `TaskScope` governs stateless / one-shot / latest-wins async operations.
2. **`CommandRegistry` & `MainWindow` Freeze (M1.2 follow-up)**:
   - Introduce a single `CommandRegistry` describing each command once (`id`, label, shortcut, availability predicate, handler, AI-callable metadata) to drive menus, Command Palette, shortcuts, and Agent tools from one source of truth.
   - Freeze new ad-hoc `MainWindow` slots and member variables while existing commands migrate incrementally.

## Consequences & Enforcement

- **Safety & Hygiene**: Built directly on `quesail::ui::startGuardedRunnable`, `safeRunWorker`, and `postToGui` (`apps/desktop/background_job.hpp`), satisfying `scripts/check-thread-safety.py` (no raw `this` captures, guarded exceptions) and avoiding `wait(...)` stalls on widget destruction.
- **Reference Pilots**: `DatabaseStoragePane` and `FullTextDataSearchPane` serve as the initial migrated reference implementations before rolling `TaskScope` out to remaining panes.
- **Trade-off**: Because `~TaskScope()` cancels cooperatively without blocking, worker lambdas must capture only copied values or `QPointer`s—never raw references to destroyed UI objects.
