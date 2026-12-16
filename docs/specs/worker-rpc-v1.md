# Quesail Worker RPC Protocol Specification (`v1`)

> **Frozen Baseline (Wave 0)** — Shared contract between Go Control Plane (`services/web-api`) and C++ Resident Execution Engine (`apps/tools/quesail_worker`, `src/core/worker_protocol.cpp`).

## 1. Transport & Framing

- **Transport**: Local Unix Domain Socket (e.g. `/run/quesail/worker.sock`) created with file mode `0600` (owner-only read/write).
- **Frame Format**:
  - `4 bytes`: Big-endian `uint32` payload byte length (`N`, where `2 <= N <= 16 * 1024 * 1024`, i.e., max 16 MiB).
  - `N bytes`: UTF-8 encoded JSON-RPC 2.0 single message (`jsonrpc: "2.0"`).
- **Connection Routing & Concurrency Lanes**:
  - **Fast Lane Pool** (default 8 worker threads): `worker.ping`, `worker.schema`, `worker.policy_check`, `worker.rollback_plan`, `worker.format_sql`, `worker.server_ops_parse`, `worker.cancel`.
  - **Query / Diagnostics Lane Pool** (configurable, default 32 worker threads): `worker.query`, `worker.health_inspect`, `worker.slow_sql`, `worker.db_monitor`, `worker.kill_session`.
- **Database Session Pool Isolation**:
  - Pool key MUST include `(tenantUserId, connectionId, database, readOnly)`. Never share stateful database sessions across different platform users or read-only modes.
  - When `ticketExec == true` on `worker.query`, the worker MUST bypass the session pool and open an exclusive, dedicated short-lived connection that closes immediately upon completion/failure.

---

## 2. Profile & Authentication Payload

Go decrypts stored asset credentials in memory immediately before RPC dispatch; secrets MUST NOT be logged by C++ Worker.

```json
{
  "connectionId": "01941234-...",
  "driver": "postgresql",
  "host": "10.0.1.15",
  "port": 5432,
  "database": "app_prod",
  "user": "readonly_user",
  "password": "<decrypted-transient-only>",
  "environment": "prod",
  "readOnly": true,
  "tlsEnabled": false,
  "sslMode": "prefer",
  "options": {}
}
```
Note: `environment` uses `quesail::connectionEnvironmentKey` (`dev` | `test` | `staging` | `prod` | `""`).

---

## 3. Standard Error Codes

| Code | Name | Meaning |
| --- | --- | --- |
| `-32700` | Parse error | Malformed JSON frame or oversized frame (> 16 MiB) |
| `-32600` | Invalid request | Missing `jsonrpc`/`method`/`id` |
| `-32601` | Method not found | Unknown RPC method |
| `-32602` | Invalid params | Validation failure (missing `profile`, empty SQL, invalid limits) |
| `-32001` | Connection failed | Target database unreachable or authentication failure (never echoes password) |
| `-32002` | Cancelled | Request aborted via `worker.cancel` or socket disconnect |
| `-32003` | Worker busy | Query lane saturated; caller may retry with backoff or fail cleanly |
| `-32004` | Read-only violation | Non-read statement rejected under `readOnly: true` |
| `-32603` | Execution error | Query/DDL runtime error from driver |

---

## 4. Methods

### 4.1 `worker.ping`
- Params: `{}`
- Result: `{ "status": "ok", "version": "0.61.0-dev", "fastWorkers": 8, "queryWorkers": 32, "pooledConnections": 4 }`

### 4.2 `worker.query`
- Params:
```json
{
  "requestId": "req-0194...",
  "tenantUserId": "user-0194...",
  "profile": { "...": "..." },
  "database": "app_prod",
  "sql": "SELECT id, email FROM users WHERE id = 1;",
  "ticketExec": false,
  "limits": {
    "maxRows": 1000,
    "maxBytes": 4194304,
    "maxCellBytes": 65536
  }
}
```
- Result:
```json
{
  "columns": ["id", "email"],
  "columnTypes": ["INT8", "TEXT"],
  "rows": [[1, "alice@example.com"]],
  "affectedRows": 0,
  "elapsedMs": 14,
  "truncated": false,
  "cellTruncated": false,
  "error": ""
}
```

### 4.3 `worker.schema`
- Params: `{ "requestId": "...", "tenantUserId": "...", "profile": { ... }, "database": "..." }`
- Result:
```json
{
  "databases": ["app_prod"],
  "schemas": ["public"],
  "tables": [
    {
      "schema": "public",
      "name": "users",
      "kind": "table",
      "comment": "",
      "columns": [{ "name": "id", "type": "bigint", "nullable": false, "primaryKey": true }]
    }
  ]
}
```

### 4.4 `worker.policy_check`
Maps directly to `quesail::evaluateSqlPolicy`.
- Params:
```json
{
  "driver": "postgresql",
  "environment": "prod",
  "sql": "DELETE FROM orders;",
  "ruleSet": { "maxWriteStatementsPerRun": 50, "rules": [] }
}
```
- Result:
```json
{
  "allowed": false,
  "requiresRollbackPlan": true,
  "effectiveAction": "block",
  "summary": "...",
  "violations": [
    {
      "statementIndex": 0,
      "line": 1,
      "ruleId": "dml_without_where",
      "statementPreview": "DELETE FROM orders;",
      "reason": "...",
      "action": "block"
    }
  ]
}
```

### 4.5 `worker.rollback_plan`
Maps directly to `quesail::PreChangeRollbackPlan`.
- Params: `{ "driver": "mysql", "schema": "app", "sql": "UPDATE users SET status = 0 WHERE id = 1;" }`
- Result:
```json
{
  "supported": true,
  "reversible": true,
  "operation": "UPDATE",
  "targetTable": "app.users",
  "snapshotBackupSql": "SELECT * FROM `app`.`users` WHERE id = 1;",
  "affectedPreviewSql": "SELECT COUNT(*) FROM `app`.`users` WHERE id = 1;",
  "rollbackSql": "-- ...",
  "warnings": []
}
```

### 4.6 `worker.format_sql`
- Params: `{ "driver": "postgresql", "sql": "select a,b from t where x=1" }`
- Result: `{ "formattedSql": "SELECT a,\n  b\nFROM t\nWHERE x = 1;" }`

### 4.7 `worker.health_inspect`
Maps directly to `quesail::runDatabaseHealthInspection`.
- Params: `{ "requestId": "...", "tenantUserId": "...", "profile": { ... } }`
- Result:
```json
{
  "connectionId": "...",
  "connectionName": "...",
  "driver": "mysql",
  "capturedAtUtcIso": "2026-12-16T10:00:00Z",
  "score": 88,
  "summary": "...",
  "findings": [
    {
      "category": "performance",
      "severity": "warning",
      "title": "...",
      "detail": "...",
      "recommendation": "...",
      "metricValue": "92.3%"
    }
  ]
}
```

### 4.8 `worker.db_monitor` & `worker.slow_sql`
- `worker.db_monitor` Params: `{ "requestId": "...", "tenantUserId": "...", "profile": { ... } }`
- Result matches `quesail::DbMonitorSnapshot`:
  `metrics` (`activeConnections`, `activeQueries`, `qpsEstimate`, `bufferHitRatio`, `blockedSessions`, `capturedAtUtcMs`), `sessions` (`sessionId`, `user`, `host`, `database`, `command`, `state`, `durationMs`, `waitEvent`, `blockingSessionId`, `sqlText`), `lockEdges`, `slowQueries`.
- `worker.slow_sql` Params: `{ "requestId": "...", "tenantUserId": "...", "profile": { ... }, "limit": 50 }`
- Result: `{ "entries": [{ "sqlDigest": "...", "execCount": 120, "totalTimeMs": 45210.5, "maxTimeMs": 1205.2, "rowsExamined": 900000 }] }`.

### 4.9 `worker.kill_session`
- Params: `{ "requestId": "...", "tenantUserId": "...", "profile": { ... }, "sessionId": "1042" }`
- Result: `{ "killed": true, "message": "session terminated" }`

### 4.10 `worker.server_ops_parse`
Reuses `quesail::server_tools` parsers on raw command output fetched by Go over SSH.
- Params: `{ "kind": "processes|systemd|docker|nginx|frp|dns|firewall|python", "rawOutput": "..." }`
- Result: `{ "kind": "...", "summary": { ... }, "items": [ ... ], "diagnostics": [ ... ] }`

### 4.11 `worker.cancel`
- Params: `{ "requestId": "req-0194..." }`
- Result: `{ "cancelled": true }`
