# Quesail 0.59.55

## License Activation File Workflow & Signer Enhancements

### Offline Activation Request & License File End-to-End Flow
- **Export Activation Request File (`.qreq`)**: `LicenseDialog` now exports a structured `.qreq` JSON file containing the hardware-bound `QREQ-1-...` request token, machine fingerprint, hostname, platform/architecture, app version, and UTC timestamp, with one-click directory reveal (`打开所在目录`) and clipboard copy.
- **Drag-and-Drop & Pre-Activation Inspection (`.qlic`)**: `LicenseDialog` accepts `.qlic` file selection and drag-and-drop, running non-mutating `inspectLicense()` verification via the new `QuesailMigrationProApiV1::license_inspect` C ABI hook to preview customer, plan, seats, expiry, features, and machine-match status before activating. Also fixed raw path insertion into the token edit box.
- **Resilient Token & Envelope Extraction**: `pro/common/license_core.cpp` cleanly parses bare `QSL1.<payload>.<signature>` tokens, line-wrapped tokens, UTF-8 BOMs, `#` comment-header `.qlic` files, and JSON envelopes, writes canonical single-line credentials atomically with restrictive `0600` POSIX permissions, and supports build-time public key injection via `-DQUESAIL_PRO_LICENSE_PUBKEY_HEX=...`.
- **Active License Backup & Deactivation Receipt Files (`.qdeact`)**: Added backup `.qlic` export for active installations, confirmation before revoking, and saving structured `.qdeact` deactivation receipt files alongside clipboard copy.
- **App-Wide License Storage & Integration**: Unified `ProRuntime::setDefaultDataDirectory()` and `ProRuntime::defaultLicenseStorageDir()` across `MainWindow`, `ApplicationHelp`, `DataTransferPane`, and `TeamSyncDialog`; added license edition row in `关于 Quesail` and `.qlic` file open / CLI handling in `apps/desktop/main.cpp`.

### Admin Signer CLI (`quesail-license-signer`)
- Added `--request-file <request.qreq>` support to `--sign` alongside `--format <qlic|raw|json>`.
- Added `--inspect <file.qreq|file.qlic|file.qdeact>` and `--verify <file.qlic> --pubkey <pub_hex_file>` subcommands.
