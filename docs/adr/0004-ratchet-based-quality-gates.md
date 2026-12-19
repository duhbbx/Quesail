# ADR 0004: Ratchet-Based Quality Gates Over Big-Bang Rewrites

- **Status**: Accepted
- **Context**: Quesail has a large, active multi-platform codebase. Turning on strict global limits all at once for file lengths, compiler warnings, header include fan-out, and code coverage would stall feature delivery with disruptive mega-refactors.
- **Decision**: Use baseline ratchet gates: legacy files are recorded at their current ceiling and must never regress; new files start clean; improvements tighten the baseline via `--ratchet`.
- **Consequences**: Guarantees continuous monotonic improvement with zero churn to unrelated modules. Applied to file line limits (`scripts/check-file-line-limits.py`), coverage (`scripts/check-coverage.py`), compiler warnings (`scripts/check-compiler-warnings.py`), and include fan-out (`scripts/check-include-fanout.py`).
