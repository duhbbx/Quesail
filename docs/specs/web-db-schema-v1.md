# Quesail Web Platform Business Database Schema Specification (`v1`)

> **Frozen Baseline (Wave 0)** — Cross-engine DDL & persistence rules targeting **MySQL 8.0+**, **PostgreSQL 13+**, **Oracle 19c+ (`go-ora`)**, and **SQLite (`modernc.org/sqlite` WAL)**.

## 1. Cross-Engine Portability Rules (Mandatory)

1. **Primary Keys**: Application-generated 36-char UUIDv7 (`CHAR(36)` or `VARCHAR(36)`). No `AUTO_INCREMENT`, `SERIAL`, or `SEQUENCE`.
2. **Identifiers**: All table, column, index, and constraint names MUST be `<= 30` lowercase ASCII characters (`[a-z0-9_]`), avoiding SQL reserved words across MySQL/PostgreSQL/Oracle/SQLite (`user`, `order`, `comment`, `level`, `size`, `mode`, `date`, `type`, `status` replaced with prefixed/specific names like `sys_user`, `sql_ticket`, `remark`, `risk_level`, `file_bytes`, `op_mode`, `ticket_state`, `asset_kind`).
3. **Strings & NULLs**: Optional strings store `NULL` (not `''`), because Oracle converts `''` to `NULL`. Never mark a column `NOT NULL DEFAULT ''`.
4. **Large Payloads (`TEXT` / `CLOB`)**: SQL text, workflow graph JSON, audit payloads, and inspection findings use dialect large-text types (`LONGTEXT` MySQL / `TEXT` PG+SQLite / `CLOB` Oracle). Large-text columns MUST NEVER appear in `WHERE`, `ORDER BY`, `GROUP BY`, `DISTINCT`, or unique constraints.
5. **Booleans & Timestamps**:
   - Booleans use `SMALLINT` (`0` = false, `1` = true).
   - Timestamps use `BIGINT` / `NUMBER(19)` UTC epoch milliseconds (`*_ms`).
6. **Encryption at Rest**: Sensitive secrets (`secret_blob` on `data_asset`) MUST be stored as AES-256-GCM ciphertext (`v1:<base64-nonce>:<base64-ciphertext-tag>`).

---

## 2. Tables (`17` Core Tables)

### `schema_migrations`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `version_id` | `VARCHAR(32)` PK | e.g. `0001_initial_v1` |
| `applied_ms` | `BIGINT` NOT NULL | UTC ms |

### `sys_user`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `username` | `VARCHAR(64)` UNIQUE NOT NULL | Login identifier |
| `display_name` | `VARCHAR(128)` NOT NULL | Display name |
| `email` | `VARCHAR(128)` NULL | Email |
| `pw_hash` | `VARCHAR(255)` NULL | Argon2id PHC string (null for external IdP users) |
| `auth_source` | `VARCHAR(24)` NOT NULL | `local` / `ldap` / `oidc` |
| `is_active` | `SMALLINT` NOT NULL | `1` or `0` |
| `must_reset_pw` | `SMALLINT` NOT NULL | First-login reset |
| `fail_attempts` | `INTEGER` NOT NULL | Brute-force lock counter |
| `locked_until_ms` | `BIGINT` NOT NULL | `0` if unlocked |
| `created_ms` | `BIGINT` NOT NULL | UTC ms |
| `updated_ms` | `BIGINT` NOT NULL | UTC ms |

### `sys_role`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `role_code` | `VARCHAR(48)` UNIQUE NOT NULL | `super_admin`, `dba`, `reviewer`, `developer`, `auditor`, or custom |
| `role_name` | `VARCHAR(64)` NOT NULL | Label |
| `is_builtin` | `SMALLINT` NOT NULL | Built-in roles cannot be deleted |
| `perms_json` | `TEXT/CLOB` NOT NULL | Menu, capability & masking rule matrix JSON |
| `created_ms` | `BIGINT` NOT NULL | UTC ms |
| `updated_ms` | `BIGINT` NOT NULL | UTC ms |

### `sys_user_role`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `user_id` | `VARCHAR(36)` NOT NULL | Indexed (`idx_ur_user`) |
| `role_id` | `VARCHAR(36)` NOT NULL | Indexed (`idx_ur_role`) |
| `project_id` | `VARCHAR(36)` NULL | NULL = global assignment |
| `created_ms` | `BIGINT` NOT NULL | UTC ms |

### `sys_project`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `proj_code` | `VARCHAR(48)` UNIQUE NOT NULL | Project slug |
| `proj_name` | `VARCHAR(128)` NOT NULL | Display name |
| `remark` | `VARCHAR(512)` NULL | Description |
| `created_ms` | `BIGINT` NOT NULL | UTC ms |

### `sys_project_member`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `project_id` | `VARCHAR(36)` NOT NULL | `idx_pm_proj` |
| `user_id` | `VARCHAR(36)` NOT NULL | `idx_pm_user` |
| `is_owner` | `SMALLINT` NOT NULL | Project owner flag |
| `scope_json` | `TEXT/CLOB` NULL | Database/table wildcard & expiry overrides |
| `expire_ms` | `BIGINT` NOT NULL | `0` = permanent; `>0` = JIT expiry |

### `data_asset`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `project_id` | `VARCHAR(36)` NOT NULL | `idx_asset_proj` |
| `asset_name` | `VARCHAR(128)` NOT NULL | Connection label |
| `asset_kind` | `VARCHAR(24)` NOT NULL | `database` / `ssh` / `k8s` / `object_storage` |
| `driver_key` | `VARCHAR(48)` NOT NULL | e.g. `mysql`, `postgresql`, `oracle`, `ssh` |
| `env_tier` | `VARCHAR(16)` NOT NULL | `dev` / `test` / `staging` / `prod` |
| `host` | `VARCHAR(255)` NOT NULL | Hostname/IP |
| `port` | `INTEGER` NOT NULL | TCP port |
| `db_name` | `VARCHAR(128)` NULL | Default database/schema |
| `username` | `VARCHAR(128)` NULL | Auth username |
| `secret_blob` | `TEXT/CLOB` NULL | AES-256-GCM ciphertext JSON (password/key/passphrase) |
| `read_only` | `SMALLINT` NOT NULL | Default read-only guard |
| `rec_enabled` | `SMALLINT` NOT NULL | Explicit SSH asciinema recording override (`-1`=inherit env) |
| `network_zone_id` | `VARCHAR(36)` NULL | Reserved Phase 2 Edge Agent zone |
| `jump_profile_id` | `VARCHAR(36)` NULL | Reserved Phase 2 Jump Host Pool |
| `created_ms` | `BIGINT` NOT NULL | UTC ms |
| `updated_ms` | `BIGINT` NOT NULL | UTC ms |

### `env_policy`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `env_tier` | `VARCHAR(16)` UNIQUE NOT NULL | `dev` / `test` / `prod` |
| `watermark_on` | `SMALLINT` NOT NULL | `1` for `prod` by default |
| `watermark_text` | `VARCHAR(128)` NULL | Prefix override |
| `require_ticket` | `SMALLINT` NOT NULL | Force writes via ticket in workbench |
| `allow_direct_ddl` | `SMALLINT` NOT NULL | Direct DDL allowed flag |
| `ssh_rec_default` | `SMALLINT` NOT NULL | Default asciinema recording ON (`prod`=1) |
| `export_row_cap` | `INTEGER` NOT NULL | Direct export row limit without ticket |
| `policy_json` | `TEXT/CLOB` NOT NULL | `SqlPolicyRuleSet` & SSH guard mode config |
| `updated_ms` | `BIGINT` NOT NULL | UTC ms |

### `ssh_cmd_rule`
| Column | Logical Type | Notes |
| --- | --- | --- |
| `id` | `VARCHAR(36)` PK | UUIDv7 |
| `rule_name` | `VARCHAR(96)` NOT NULL | Rule label |
| `pattern` | `VARCHAR(255)` NOT NULL | RE2 regex matched against command/paste |
| `env_tier` | `VARCHAR(16)` NOT NULL | `*`, `prod`, `test`, `dev` |
| `action_mode` | `VARCHAR(16)` NOT NULL | `block` / `confirm` / `warn` |
| `is_enabled` | `SMALLINT` NOT NULL | Active flag |
| `remark` | `VARCHAR(255)` NULL | Explanation shown in prompt |

### `workflow_tpl` & `workflow_ver`
- `workflow_tpl`: `id` (PK), `tpl_name`, `project_id` (NULL=global), `active_ver_id` (NULL until published), `is_enabled` (`SMALLINT`), `match_json` (`TEXT/CLOB` env/type/risk matchers), `created_ms`, `updated_ms`.
- `workflow_ver`: `id` (PK), `tpl_id` (`idx_wfv_tpl`), `ver_num` (`INTEGER`), `graph_json` (`TEXT/CLOB` React Flow nodes + edges snapshot), `created_by`, `created_ms`.

### `sql_ticket` & `ticket_approval`
- `sql_ticket`: `id` (PK), `ticket_no` (`VARCHAR(32)` UNIQUE), `ticket_kind` (`sql_change` / `data_export` / `perm_grant`), `project_id`, `asset_id`, `env_tier`, `applicant_id`, `workflow_ver_id` (immutable snapshot), `cur_node_id`, `ticket_state` (`pending` / `approved` / `rejected` / `executing` / `succeeded` / `failed` / `rolled_back` / `cancelled`), `risk_level` (`low` / `medium` / `high`), `title` (`VARCHAR(200)`), `payload_json` (`TEXT/CLOB` SQL/export/perm details), `policy_json` (`TEXT/CLOB` guard report), `rollback_sql` (`TEXT/CLOB`), `exec_log_json` (`TEXT/CLOB`), `sched_exec_ms` (`BIGINT`), `created_ms`, `updated_ms`.
- `ticket_approval`: `id` (PK), `ticket_id` (`idx_ta_tkt`), `node_id`, `approver_id`, `decision` (`approve` / `reject` / `transfer` / `comment`), `remark` (`VARCHAR(512)`), `decided_ms` (`BIGINT`).

### `inspect_schedule` & `inspect_report`
- `inspect_schedule`: `id` (PK), `asset_id` (`idx_is_asset`), `cron_expr` (`VARCHAR(64)`), `is_enabled`, `webhook_url` (`VARCHAR(512)` NULL), `last_run_ms`, `created_ms`.
- `inspect_report`: `id` (PK), `asset_id` (`idx_ir_asset`), `schedule_id` NULL, `score` (`INTEGER` 0–100), `summary_txt` (`VARCHAR(512)`), `report_json` (`TEXT/CLOB`), `triggered_by`, `captured_ms` (`BIGINT` `idx_ir_time`).

### `audit_log` & `ssh_recording`
- `audit_log`: `id` (PK), `user_id` (`idx_aud_user`), `username`, `asset_id` NULL, `env_tier` NULL, `op_kind` (`login` / `query` / `ticket` / `ssh_cmd` / `sftp` / `rbac` / `inspect` / `server_ops`), `op_action`, `risk_level`, `client_ip` (`VARCHAR(64)`), `detail_json` (`TEXT/CLOB`), `created_ms` (`BIGINT` `idx_aud_time`).
- `ssh_recording`: `id` (PK), `asset_id` (`idx_rec_asset`), `user_id`, `env_tier`, `storage_key` (`VARCHAR(255)`), `file_bytes` (`BIGINT`), `duration_ms` (`BIGINT`), `truncated` (`SMALLINT`), `started_ms` (`BIGINT`), `ended_ms` (`BIGINT`).
