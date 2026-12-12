# Quesail 0.59.52

Implements the Open-Core Plan 2 modular architecture separating proprietary SQL compiler/IR, PDF/Word document watermarking, migration scaling/metering, and team collaboration into closed-source shared libraries behind a pure C ABI and Ed25519 offline/online licensing:

- **Pure C ABI & Dynamic Runtime Loader (`include/quesail/pro_abi/quesail_pro_abi.h`, `include/quesail/pro_runtime.hpp`, `src/core/pro_runtime.cpp`)**:
  - Added versioned C ABI vtables (`QuesailDocExportApiV1`, `QuesailSqlEngineApiV1`, `QuesailMigrationProApiV1`) with single-bootstrap entrypoints, PID + salted SHA-256 host handshake, and opaque session validation.
  - Added `QLibrary` loader resolving libraries cleanly from bundle `Contents/Frameworks` (macOS), app dir (Windows), `../lib` (Linux), or `pro_libs` (build/test).
- **Private `pro/` Modules (`pro/common/`, `pro/doc_export/`, `pro/sql_engine/`, `pro/migration_pro/`, `pro/tools/`)**:
  - `quesail_doc_export`: A4 PDF and genuine OOXML Word (`.docx`) exporters embedding diagonal watermarks automatically when unlicensed exports exceed 100 pages (50 pages for migration assessment reports).
  - `quesail_sql_engine`: Zero-Qt shared library wrapping `quesail_sql_frontend` + `quesail_sql_optimizer` for diagnostics, completion, outline, formatting, and cross-dialect SQL conversion without exposing AST/IR internals.
  - `quesail_migration_pro` + Ed25519 License Kernel: enforces free-tier limits (`<= 100` tables, `<= 500 MB` planned & live S5 cumulative bytes, `collab` gate), hardware UUID binding (`QREQ-1-...`), monotonic HMAC clock anti-rollback, and offline deactivation receipts (`QDEACT-1-...`).
  - Built private admin tool `quesail-license-signer` (`--keygen` / `--sign`) excluded from user app bundles.
- **Desktop Integration, Packaging & CI (`apps/desktop/license_dialog.*`, `apps/desktop/migration_report_pdf.*`, `apps/desktop/data_transfer_pane.cpp`, `apps/desktop/main_window.cpp`, `cmake/QuesailProSdk.cmake`, `.github/workflows/release-pro-sdk.yml`)**:
  - Added `许可证与商业版激活` (`LicenseDialog`) in the Help menu, Word `.docx` report export buttons in Data Transfer, proactive Page 2 limit badges, and collaboration entitlement prompts.
  - Configured `AUTO` / `LOCAL` / `PREBUILT` / `OFF` CMake modes, `macdeployqt` bundling in `scripts/package-macos.sh`, SDK binary release workflow, and sanitized public mirror export (`scripts/sync-public-mirror.sh`).

## 简体中文

落地 Open-Core 方案二架构，将核心 SQL 编译/IR 引擎、PDF/Word 文档导出与水印、大数据迁移限额计费以及团队协作拆分为闭源动态链接库，通过纯 C ABI 与 Ed25519 离线/在线授权体系与开源桌面端对接：

- **纯 C ABI 与运行时动态加载器（[quesail_pro_abi.h](file:///Users/a9/Projects/Quesail/include/quesail/pro_abi/quesail_pro_abi.h)、[pro_runtime.hpp](file:///Users/a9/Projects/Quesail/include/quesail/pro_runtime.hpp)、[pro_runtime.cpp](file:///Users/a9/Projects/Quesail/src/core/pro_runtime.cpp)）**：
  - 定义 `quesail_doc_export`、`quesail_sql_engine`、`quesail_migration_pro` 三大动态库的纯 C 单入口引导协议与进程握手鉴权，屏蔽非官方独立复用。
- **私有 `pro/` 闭源模块与签名工具（[pro/CMakeLists.txt](file:///Users/a9/Projects/Quesail/pro/CMakeLists.txt)）**：
  - **文档导出动态库（`quesail_doc_export`）**：支持导出 A4 PDF 与原生 `.docx` Word 文档；未授权且超过 100 页（迁移评估报告超过 50 页）时在库内部直接写入斜向半透明水印。
  - **SQL 解析动态库（`quesail_sql_engine`）**：纯 C++17 零 Qt 依赖，隐藏编译器 AST 与 IR 内部结构，仅通过 JSON/文本接口提供诊断、补全、大纲、格式化与方言转换。
  - **迁移限额与授权内核（`quesail_migration_pro`）**：强制执行免费版单次 ≤ 100 张表、≤ 500 MB（含 S5 实时传输累计字节监控）及团队协作 `"collab"` 授权拦截（错误码 `4000`–`4002`）；提供 Ed25519 离线激活（`QREQ-1-...` → `QSL1....`）、HMAC 单调时钟防回拨与离线解绑回执（`QDEACT-1-...`）。
- **桌面端界面、全平台打包与双仓发布流（[license_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/license_dialog.cpp)、[QuesailProSdk.cmake](file:///Users/a9/Projects/Quesail/cmake/QuesailProSdk.cmake)、[release-pro-sdk.yml](file:///Users/a9/Projects/Quesail/.github/workflows/release-pro-sdk.yml)、[sync-public-mirror.sh](file:///Users/a9/Projects/Quesail/scripts/sync-public-mirror.sh)）**：
  - 「帮助」菜单新增「许可证与商业版激活」对话框，迁移工作台新增评估/总结报告 Word 导出及选表页超限前置提醒，团队工作区同步接入商业版授权校验。
  - 支持 `LOCAL / PREBUILT / OFF` 构建模式与私有主仓裁剪同步公开仓脚本，确保公开仓拉取源码可自动获取预编译库打出完整 Artifact 而零源码泄露。
