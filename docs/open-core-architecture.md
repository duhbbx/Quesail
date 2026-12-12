# Quesail Open-Core Architecture & Commercial Licensing Design

Quesail adopts a **single private monorepo (`pro/` isolation) + public mirror & prebuilt SDK distribution (Plan 2)** model so daily engineering keeps single-repo ergonomics while proprietary compiler IR, document watermarking, migration scaling, and collaboration gates stay compiled in closed-source dynamic libraries.

## 1. Closed-Source Shared Libraries & Pure C ABI (`include/quesail/pro_abi/quesail_pro_abi.h`)

All proprietary logic compiles behind hidden-visibility shared libraries exporting **only one C bootstrap function** each (`quesail_*_bootstrap`):

| Library | Bootstrap Symbol / Role | Capabilities & Commercial Enforcement |
| :--- | :--- | :--- |
| `quesail_doc_export` | `quesail_doc_export_bootstrap` | Renders A4 PDF and Word `.docx` reports. Automatically embeds a diagonal watermark when unlicensed **and** page count exceeds `max_free_pages` (100 pages for general documents/reports; 50 pages for migration assessment reports). |
| `quesail_sql_engine` | `quesail_sql_engine_bootstrap` | Pure C++17 (zero Qt) wrapper over `quesail_sql_frontend` + `quesail_sql_optimizer`. Exposes JSON/text C ABI for script diagnostics, smart completion, SQL outline, formatting, and cross-dialect SQL conversion without exposing AST or semantic IR classes. |
| `quesail_migration_pro` | `quesail_migration_pro_bootstrap` | Provides Ed25519 offline/online license management, pre-flight & live S5 migration metering (**>100 tables** returns `4001`; **>500 MB** returns `4002`), and commercial collaboration gating (`"collab"` returns `4000` when unlicensed). |
| `pro/sql/*` & `quesail_migration_ir` | Proprietary compiler, IR & optimizer SDK | Houses all SQL grammar parsers, AST/IR, semantic analyzers, Calcite-style optimizer, SQL dialect converters, cross-database migration IR, grammar audit/probe scripts (`pro/scripts/`), and SQL compiler CLI/tests (`pro/tools/sql_cli/`, `pro/tests/sql/`) inside `pro/`. Compiled privately and shipped as prebuilt binaries in `PREBUILT` SDK archives. |

Lightweight lexical highlighting (`src/sql/lexer.cpp`), basic script statement splitting (`src/sql/script.cpp`), database drivers, UI views, and pure C ABI headers remain in the open-source tree.

## 2. Host Attestation & Standalone Reuse Mitigation (`pro/common/host_guard.*`)

- Hidden symbol visibility (`-fvisibility=hidden -fvisibility-inlines-hidden`) plus `--strip` removes internal symbols.
- Each `*_bootstrap` validates `QUESAIL_PRO_ABI_VERSION`, current PID, and salted SHA-256 handshake `nonce_tag`, issuing opaque mutex-tracked session pointers.
- Release builds enable `QUESAIL_PRO_STRICT_HOST_SIGNATURE=ON` to enforce macOS Apple code-signature Bundle ID (`app.quesail.database`) verification and injection env checks (`DYLD_INSERT_LIBRARIES` / `LD_PRELOAD`).

## 3. Offline / Online Ed25519 Licensing (`pro/common/license_core.*`)

- Token format: `QSL1.<base64url(payload_json)>.<base64url(ed25519_sig)>` verified inside the dynamic libraries via OpenSSL `EVP_PKEY_ED25519`.
- **Machine binding**: Offline tokens bind to a salted SHA-256 fingerprint derived from stable hardware UUIDs (`IOPlatformUUID` on macOS, `MachineGuid` on Windows, `/etc/machine-id` on Linux), exposed as a machine request code `QREQ-1-...`.
- **Time & anti-rollback protection**: Enforces `not_before <= now <= expires_at` and persists an HMAC-authenticated monotonic UTC watermark (`.quesail_pro_clock.dat`) to detect >24h backward system clock tampering.
- **Seat revocation / offline transfer**: `deactivate` removes local credentials, records the revoked `lic_id` locally so backups cannot be replayed, and issues a deactivation receipt `QDEACT-1-...` for portal seat reclamation.
- **Admin CLI**: `pro/tools/quesail_license_signer.cpp` (`quesail-license-signer --keygen` / `--sign`) is built strictly in local private mode and excluded from distributed application bundles.

## 4. Build Modes (`cmake/QuesailProSdk.cmake`)

- `AUTO` (default): uses `pro/` (or sibling `../quesail-pro`) when present (`LOCAL`); otherwise falls back to `PREBUILT`.
- `PREBUILT`: fetches platform binaries (`cmake/pro_sdk_manifest.json`) verified by SHA-256 (or `-DQUESAIL_PRO_ARCHIVE=<path>` offline) without needing private source access.
- `OFF`: builds pure open-source mode cleanly without closed-source binaries.
