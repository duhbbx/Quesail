# Quesail 发布、CI 门禁与验收指南

本文档汇总发布前检查、GitHub Branch Protection Required Status Checks、签名 Tag 发布流程、运行时日志/崩溃落盘位置以及无 Qt 干净环境的手动验收标准。

## 1. Git 提交前与本地 Git Hook 检查

启用仓库内置 pre-commit 钩子（每次提交自动执行密钥扫描与 UI/i18n/主题门禁）：

```sh
git config core.hooksPath .githooks
```

提交前手工复核建议：
- `git status` 与 `git diff --cached` 确认未包含 `*.pem`、`*.key`、`.env`、`*.sqlite*` 或真实数据库密码/连接串。
- 本地全量扫描：`python3 scripts/check-staged-secrets.py --all && bash scripts/check-ui-standards.sh`。

## 2. GitHub Branch Protection Required Status Checks

建议在仓库 `Settings → Branches → Branch protection rules (main)` 中勾选以下 Required Status Checks（名称与 workflow job `name:` 一致）：

- `UI, i18n & theme standards`（`.github/workflows/build.yml`）
- `Secret Guard & Manifest Scripts`（`.github/workflows/quality-security.yml`）
- `Cppcheck Static Analysis`（`.github/workflows/quality-security.yml`）
- `Live PostgreSQL, MySQL & ODBC Integration`（`.github/workflows/quality-security.yml`）
- `Linux ubuntu x64` / `macOS Arm` / `Windows 11 x64`（`.github/workflows/build.yml`）

首次启用分支保护后，建议开启一个测试 PR 故意制造一次编译/测试失败，确认 GitHub PR 合入按钮被阻止后再关闭测试 PR。

## 3. 运行时日志分级、权限与崩溃报告目录

- 日志目录：`<data-dir>/logs/`（默认工作区由 `quesail::defaultWorkspaceDirectory()` 确定；可通过 `--data-dir <path>` 覆盖）。
  - 主日志：`quesail.log`，支持单文件上限轮转（`quesail.log.1` ~ `quesail.log.5`）。
  - 日志级别：通过环境变量 `QUESAIL_LOG_LEVEL` 设置（`debug` / `info` / `warn` / `error`，默认 `info`），运行期可通过 `quesail::setLogLevel()` 动态调整。
  - 日志与目录权限：创建时强制设为当前用户独占（POSIX `0700` 目录 / `0600` 文件），且所有数据库密码、连接串口令、`Bearer` Token 与显式注册密钥均会替换为 `[redacted]`。
- 崩溃报告：`crash-report.log` 落盘于同目录 `<data-dir>/logs/crash-report.log`，POSIX 捕获 `SIGSEGV` / `SIGABRT` / `SIGFPE` / `SIGILL` / `SIGBUS` 并写入版本号与栈回溯；Windows 写入异常代码与地址。

## 4. 带注释 Tag 发布与 Release Notes 规范

1. 在 `CMakeLists.txt` 升级 `VERSION X.Y.Z` 并编写 `docs/release-X.Y.Z.md`。
2. `docs/release-X.Y.Z.md` 必须包含「未测试边界 / Known Untested Boundaries」小节，明确说明已验证环境与未覆盖边界，避免宽泛宣称「支持所有数据库/所有发行版」。
3. 创建带注释的 Git Tag 并推送触发 `.github/workflows/release.yml`（先通过校验与全平台构建/CTest 门禁，再生成 `.sha256`、`SHA256SUMS.txt`、`quesail-release-manifest.json` 并发布 Release）：

```sh
git tag -a vX.Y.Z -m "Quesail X.Y.Z"
git push origin vX.Y.Z
```

## 5. 发布前无 Qt 干净机器 / 容器手动验收清单

在未预装 Qt 开发环境的干净目标机或容器中下载对应平台产物，依次执行以下验证：

1. **安装与校验和**：使用 `sha256sum -c <asset>.sha256`（macOS `shasum -a 256 -c`、Windows `Get-FileHash -Algorithm SHA256`）校验产物完整性，确认包内可正常启动（无需宿主机安装 Qt）。
2. **连接与查询链路**：按 `README.md` / `README.zh-CN.md` 创建连接 → 执行 `SELECT 1;` 与参数化查询 → 断开连接。
3. **错误密码隐私检查**：故意输入错误密码尝试连接，确认 UI 报错提示清晰可读，且检查 `<data-dir>/logs/quesail.log` 与标准错误输出中均**不出现明文密码**。
4. **文档一致性核对**：确认 `README.md` / `README.zh-CN.md` 中的构建命令、配置/日志路径及产物命名与 Release 页面实际文件一致。
