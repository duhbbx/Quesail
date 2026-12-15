# Quesail AI Development Guidelines

Read and follow [AGENTS.md](AGENTS.md) in full before modifying any code.

For desktop UI, SQL editor, internationalization, and theme work, also follow:
- [docs/ui-conventions.md](docs/ui-conventions.md) — UI interaction, i18n DO/DON'T rules, and theme token rules
- [docs/i18n-guide.md](docs/i18n-guide.md) — 8-language × 13-module JSON packs, `UiAutoTranslator`, `.arg()` wrapping, and `scripts/extract-i18n.py`
- [docs/theme-guide.md](docs/theme-guide.md) — Token-driven JSON themes (`light`, `dark`, `light-yellow`, `light-green`, `theme-schema.json`)

Before concluding any UI, theme, or user-facing string change, run:

```bash
bash scripts/check-ui-standards.sh
```

## Release & Versioning Rules (Cadence A)

Follow [docs/release-process.md](docs/release-process.md):
- `main` stays on its current development snapshot (`X.Y.0-dev` via `QUESAIL_VERSION_SUFFIX="dev"`). Routine feature/fix commits and PRs MUST NOT bump `project(Quesail VERSION ...)` in `CMakeLists.txt`, change `QUESAIL_VERSION_SUFFIX`, or add `docs/release-<version>.md`.
- PR titles and commit messages must use Conventional Commits (`feat(...)`, `fix(...)`, `perf(...)`, `docs:`, `chore:`) so release notes generate cleanly.
- Formal releases run via `scripts/prepare-release.py` and the tagged workflow:
  - Weekly Friday preview: `vX.Y.0-beta.N` (GitHub Pre-release / `Beta` channel)
  - Bi-weekly Friday stable: `vX.Y.0` + `release/X.Y` branch (`Stable` channel), then advance `main` to `X.(Y+1).0-dev`
  - Emergency patch: cherry-pick to `release/X.Y` and release `vX.Y.Z` (`Stable` channel)

