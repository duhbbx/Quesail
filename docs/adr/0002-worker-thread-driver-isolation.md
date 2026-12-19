# ADR 0002: Keep Database Drivers & Network I/O on Worker Threads

- **Status**: Accepted
- **Context**: Database queries, schema introspection, SSH tunnels, and JDBC RPC calls can block indefinitely or fail unpredictably. Running them on the GUI thread freezes the entire desktop application.
- **Decision**: All driver sessions, query execution, metadata fetches, and network work run on dedicated worker threads (or isolated worker subprocesses / JDBC bridge). Worker lambdas must use `QPointer` + `postToGui` (never raw `this`) and wrap bodies in top-level exception guards (`createGuardedThread` / `safeRunWorker`).
- **Consequences**: Preserves GUI responsiveness, prevents use-after-free on tab close, and stops uncaught worker exceptions from terminating the process. Enforced by `scripts/check-thread-safety.py` (`[8/11]`) and `tests/fault_injection_test.cpp`.
