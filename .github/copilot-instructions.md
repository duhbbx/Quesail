# GitHub Copilot & Coding Agent Instructions

Read and follow [CLAUDE.md](../CLAUDE.md), [CONTRIBUTING.md](../CONTRIBUTING.md), and [docs/release-process.md](../docs/release-process.md) before making changes.

Key rules:
- `main` stays on `X.Y.0-dev` (`QUESAIL_VERSION_SUFFIX="dev"`). Do NOT bump `project(Quesail VERSION ...)` in `CMakeLists.txt` or create `docs/release-<version>.md` in routine feature/fix PRs.
- Use Conventional Commits (`feat(...)`, `fix(...)`, `perf(...)`, `docs:`, `chore:`) for commit messages and PR titles.
- Follow [docs/ui-conventions.md](../docs/ui-conventions.md), [docs/i18n-guide.md](../docs/i18n-guide.md), and [docs/theme-guide.md](../docs/theme-guide.md). Run `bash scripts/check-ui-standards.sh` after any desktop/core UI string or theme edit.
- Keep C++20/Qt6 compatibility along with the Qt 5.15 / C++17 `QUESAIL_WIN7` subset.
- Never commit credentials or secrets; run `python3 scripts/check-staged-secrets.py --all` and `ctest --test-dir build --output-on-failure` before completing work.
