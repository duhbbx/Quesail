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
