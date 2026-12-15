# Contributing to Quesail / 参与贡献指南

感谢对 Quesail 的关注与贡献。无论是人类开发者还是 AI 编程助手，提交代码与 PR 前请遵循以下规范。

---

## 一、开发与 PR 协作约定

1. **PR 标题与提交格式（Conventional Commits）**
   - 推荐 **Squash and merge**，PR 标题将直接用于自动生成更新说明（CI 通过 `.github/workflows/pr-title.yml` 自动校验）：
     - `feat(oracle): support clientless JDBC Thin mode`
     - `fix(grid): preserve column filter selection on refresh`
     - `perf(ai): speed up long-context pruning`
     - `docs:` / `refactor:` / `ci:` / `test:` / `chore:`
2. **禁止在日常 PR 中改动版本号**
   - `main` 分支始终保持开发快照版本（例如 `0.61.0-dev`）。
   - **普通功能、修复或重构 PR 不得修改 `CMakeLists.txt` 中的 `project(Quesail VERSION ...)` / `QUESAIL_VERSION_SUFFIX`，也不得新建 `docs/release-<version>.md`**（由 `pr-title.yml` 自动拦截）。
3. **提交前本地自检**
   ```bash
   cmake -S . -B build -G Ninja && cmake --build build
   ctest --test-dir build --output-on-failure
   bash scripts/check-ui-standards.sh
   python3 scripts/check-staged-secrets.py --all
   ```
   - 界面文案使用简体中文作为源码 Key，多语言和主题规范详见 [docs/ui-conventions.md](docs/ui-conventions.md)、[docs/i18n-guide.md](docs/i18n-guide.md) 与 [docs/theme-guide.md](docs/theme-guide.md)。
   - 绝不在代码、日志或测试夹具中提交真实密码、Token 或凭证。

---

## 二、发版列车规范（Cadence A）

完整流程与一键脚本说明见 **[docs/release-process.md](docs/release-process.md)**：

- **日常开发（`main`）**：保持 `X.Y.0-dev` 快照版本。
- **每周预览版（单周周五）**：运行 `python3 scripts/prepare-release.py --type beta`，发布 `vX.Y.0-beta.N`（自动标为 Pre-release 并进入 `Beta` 更新通道）。
- **每两周正式版（双周周五）**：运行 `python3 scripts/prepare-release.py --type stable`，发布 `vX.Y.0`（`Stable` 通道）并拉出 `release/X.Y` 维护分支，随后运行 `--type next-dev` 将 `main` 推进到 `X.(Y+1).0-dev`。
- **紧急修复（Hotfix）**：先合入 `main`，再 `cherry-pick` 到 `release/X.Y` 并运行 `python3 scripts/prepare-release.py --type hotfix`，发布 `vX.Y.(Z+1)`。
