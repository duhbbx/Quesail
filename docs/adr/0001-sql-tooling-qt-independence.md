# ADR 0001: Keep SQL Language Tooling Independent from Qt

- **Status**: Accepted
- **Context**: Quesail's SQL compiler, CST, formatter, optimizer, linter, and LSP server are reused across the Qt desktop app, standalone CLI (`quesail-cli` / `quesail-sql`), fuzzers, and web/tooling targets (`QUESAIL_COMPILER_ONLY=ON`).
- **Decision**: Modules under `include/quesail/sql/` and `src/sql/` must remain pure C++17 with zero Qt dependencies, and `src/core/`, `src/drivers/`, and `include/quesail/` must remain free of Qt Widgets UI headers.
- **Consequences**: Enables standalone compiler builds, fast libFuzzer runs without Qt, and clean architecture layering. Enforced automatically by `scripts/check-arch-boundaries.py` (`[10/11]` in `scripts/check-ui-standards.sh`).
