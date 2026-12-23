# Quesail 发版与协作规范（Cadence A）

Quesail 采用 **固定发版列车（Release Train / Cadence A）**，日常主干开发不再消耗正式版本号，同时确保每周预览、每两周大版本以及随时紧急修复均有清晰的自动化流程。

---

## 一、版本号策略（SemVer + Snapshot）

| 场景 | Git 分支 | `CMakeLists.txt` 版本 / 后缀 | 对外版本号 / Tag | 客户端更新通道 |
|---|---|---|---|---|
| **日常开发** | `main` | `VERSION X.Y.0` + `QUESAIL_VERSION_SUFFIX="dev"` | `X.Y.0-dev` | 不推送（仅供开发 / PR 校验） |
| **每周预览版（单周周五）** | `main` | `VERSION X.Y.0` + `QUESAIL_VERSION_SUFFIX="beta.N"` | `vX.Y.0-beta.N`（GitHub Pre-release） | `Beta` 通道 |
| **每两周正式版（双周周五）** | `main` → `release/X.Y` | `VERSION X.Y.0` + `QUESAIL_VERSION_SUFFIX=""` | `vX.Y.0` | `Stable` 通道 |
| **紧急修复包（Hotfix）** | `release/X.Y` | `VERSION X.Y.(Z+1)` + `QUESAIL_VERSION_SUFFIX=""` | `vX.Y.(Z+1)` | `Stable` 通道加急推送 |

- **数字三段号（`coreVersionString()` / CMake `PROJECT_VERSION`）** 始终保持纯数字 `X.Y.Z`（`Z < 100`），用于 macOS `CFBundleShortVersionString`、Windows 安装包和 Linux `.deb`/`.rpm`。
- **完整版本号（`versionString()`）** 在开发或预发布期自动拼接后缀（如 `0.61.0-dev`、`0.61.0-beta.1`），正式版无后缀（`0.61.0`）。
- 普通功能/修复 PR **禁止**修改 `CMakeLists.txt` 中的版本号或后缀（由 `.github/workflows/pr-title.yml` 自动拦截）。

---

## 二、PR 与提交规范（自动生成 Release Notes 的基础）

所有合入 `main` 的 PR 标题和直接提交须遵循 **Conventional Commits**：

```text
<type>(<optional-scope>): <summary>
```

常用类型：
- `feat(...)`：新功能（归入 **新功能 / Features**）
- `fix(...)` / `hotfix(...)`：问题修复（归入 **问题修复 / Bug Fixes**）
- `perf(...)`：性能优化（归入 **性能优化 / Performance**）
- `feat!(...)` / `fix!(...)`：破坏性/重大变更（归入 **非兼容变更 / Breaking Changes**）
- `docs:` / `refactor:` / `chore:`：文档、重构、维护（部分归入 **其他改进**，`ci:` / `test:` / `style:` / `chore(release):` 自动从用户更新说明中过滤）

---

## 三、标准发版操作流程

### 1. 第 1 周周五：发布每周 Beta 预览版（`vX.Y.0-beta.1`）

```bash
python3 scripts/prepare-release.py --type beta
# 1. 审阅并按需润色生成的 docs/release-X.Y.0-beta.1.md 顶部“重点更新”
git add CMakeLists.txt docs/release-X.Y.0-beta.1.md
git commit -m "chore(release): prepare vX.Y.0-beta.1"
git tag vX.Y.0-beta.1
git push origin HEAD vX.Y.0-beta.1
```

推送 Tag 后，`.github/workflows/release.yml` 会自动：
1. 校验 Tag、`CMakeLists.txt` 版本/后缀与 `docs/release-*.md` 是否一致；
2. 构建全平台桌面端包与 Portable 免安装包；
3. 自动标注为 GitHub **Pre-release**，生成下载矩阵、`SHA256SUMS.txt` 与 `"channel": "beta"` 的 `quesail-release-manifest.json`。

### 2. 第 2 周周五：发布每两周正式版（`vX.Y.0`）

```bash
python3 scripts/prepare-release.py --type stable
# 1. 审阅并润色生成的 docs/release-X.Y.0.md（默认汇总自上个正式版以来的全部提交）
git add CMakeLists.txt docs/release-X.Y.0.md
git commit -m "chore(release): prepare vX.Y.0"
git tag vX.Y.0
git branch release/X.Y vX.Y.0
git push origin HEAD vX.Y.0 release/X.Y

# 2. 立即把 main 切到下一个开发快照周期（例如 0.62.0-dev）
python3 scripts/prepare-release.py --type next-dev
git add CMakeLists.txt
git commit -m "chore(release): start X.(Y+1).0-dev snapshot"
git push origin HEAD
```

### 3. 随时发布紧急修复包（Hotfix `vX.Y.Z`）

当线上正式版发现严重问题需要绕过 `main` 未完成功能单独发布补丁时：

```bash
# 1. 先在 main 上提交或合并修复 PR，拿到修复 commit SHA
git switch release/X.Y
git cherry-pick <fix-commit-sha>

# 2. 生成增量补丁版本与 Release Note
python3 scripts/prepare-release.py --type hotfix
git add CMakeLists.txt docs/release-X.Y.1.md
git commit -m "chore(release): prepare vX.Y.1"
git tag vX.Y.1
git push origin release/X.Y vX.Y.1
```

推送到 `release/X.Y` 会自动触发全平台 CI 校验，推送 `vX.Y.1` Tag 会自动发布到 `Stable` 更新通道。

---

## 四、CI 构建模式（Fast CI vs Full Release）

为兼顾日常 PR / 提交反馈速度与全平台发版覆盖率，`.github/workflows/build.yml` 区分两种构建矩阵：

| 模式 | 触发场景 | 构建目标 |
|---|---|---|
| **Fast CI** | 日常 `push` 到 `main`、`pull_request`、`workflow_dispatch (mode=fast)` | `UI/i18n/theme`、`macOS Arm`、`Windows 11 x64`、`Windows 7 x64 (Qt 5.15)`、`Linux ubuntu x64` |
| **Full Release** | 发版工作流 `release.yml`、`release/*` 分支推送、`workflow_dispatch (mode=full)` | 全量 14 平台目标（其中 `Win10/Win11` 共用一次 MSVC 编译产出双端安装包与驱动组件），均启用 `ccache` / `sccache` 缓存 |

- **仅修改文档时的快速跳过**：当 PR 或提交仅改动 `docs/**`、根目录 `*.md`、`.github/release.yml` 等非代码文件时，`ui-standards` 与 `secret-scan` 仍会正常执行，重型 C++ 编译与数据库集成测试会自动跳过。
- **手动触发全平台验证**：可在 GitHub Actions `Desktop builds` 手动选择 `mode=full`（默认）进行全平台回归。

---

## 五、离线驱动与 Full-OSS 免安装包

`Tagged Release` 会在 `publish-release` 阶段自动从 Maven Central 拉取并校验 10 个开源协议 JDBC 驱动，附带输出 `Quesail-<ver>-Drivers-Offline-OSS.tar.gz`，以及内置对应平台 JRE + Redis + 10 个开源 JDBC 驱动的开箱离线包 `Win11-x64-Full-OSS-Portable.zip`、`Win7-x64-Full-OSS-Portable.zip`、`Linux-x86_64-Full-OSS-Portable.tar.gz` 与 `Linux-aarch64-Full-OSS-Portable.tar.gz`（标准安装包与普通 Portable 仍保持 JRE 独立按需下载）。需要内网全量 16 驱动（含 Oracle / DB2 / 达梦 / 金仓 / GaussDB / IRIS）的离线包或自制 Portable 时，请使用 `scripts/bundle-offline-drivers.py`，详见 [docs/offline-drivers.md](offline-drivers.md)。

---

## 六、独立 Worker 组件版本号规范（方案 A）

所有剥离出主包的 7 个独立 Worker（`duckdb`、`mongo`、`cassandra`、`kafka`、`zookeeper`、`nebula`、`servicebus`）使用独立的 SemVer 版本号，不再跟随主程序 `0.x` 版本递增：

- **单一真相源**：[`apps/tools/worker-versions.json`](../apps/tools/worker-versions.json)。CMake 主程序构建（`cmake/QuesailWorkerVersions.cmake`）、打包脚本（`scripts/package-driver-components.py`）和独立发版流水线（`.github/workflows/release-components.yml`）均统一读取该文件。
- **号段与起步版本**：统一从 **`1.0.0`** 起步，严格高于早期随主程序发布的 `0.63.x`，避免客户端 `QVersionNumber::compare` 发生版本倒挂。
  - **PATCH**（`1.0.0 → 1.0.1`）：bug 修复、安全补丁、依赖小版本升级
  - **MINOR**（`1.0.0 → 1.1.0`）：新增能力（`capabilities`）或升级底层引擎 SDK（如 DuckDB `1.2.2 → 1.3.0`），通信协议仍兼容当前 `pN`
  - **MAJOR**（`1.x → 2.0.0`）：不兼容协议变更（须同步提升 `protocolVersion`，如 `p1 → p2`）
- **协议兼容桶**：`components-manifest.json` 按 `p<protocolVersion>` 分桶；旧版主程序只选择 `[minProtocolVersion, targetProtocolVersion]` 内的最高兼容桶，且合并时开启 `--skip-older` 防止误降级。
- **单独发版示例**：
  ```bash
  # 1. 更新 apps/tools/worker-versions.json 中对应 worker 的 version（例如 duckdb -> 1.0.1）
  git add apps/tools/worker-versions.json
  git commit -m "chore(worker): bump duckdb worker to 1.0.1"
  git tag worker-duckdb-v1.0.1
  git push origin HEAD worker-duckdb-v1.0.1

  # 或手动触发全部/单个 worker 独立发版（version 默认 auto 读取 worker-versions.json）
  gh workflow run release-components.yml -f worker=duckdb
  gh workflow run release-components.yml -f worker=all
  ```
- **客户端更新判定**：对于 `major >= 1` 的独立 Worker，客户端不再用主程序版本号推断本地 Worker 是否过期，统一以远端 `components-latest/components-manifest.json` 为准（旧 `0.x` Worker 仍保留兼容性升级提示）。
