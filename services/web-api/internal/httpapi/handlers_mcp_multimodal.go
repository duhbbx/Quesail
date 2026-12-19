package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type mcpCursorPage struct {
	columns   []string
	rows      [][]any
	createdMs int64
}

type mcpReadSession struct {
	id        string
	userID    string
	assetID   string
	database  string
	createdMs int64
	touchedMs int64
}

var mcpCursorStore = struct {
	sync.Mutex
	cursors  map[string]mcpCursorPage
	sessions map[string]mcpReadSession
}{
	cursors:  map[string]mcpCursorPage{},
	sessions: map[string]mcpReadSession{},
}

func storeMCPCursor(columns []string, remaining [][]any) string {
	now := time.Now().UnixMilli()
	id := "cur_" + db.NewUUIDv7()
	mcpCursorStore.Lock()
	defer mcpCursorStore.Unlock()
	// Evict stale entries (>5 min) and bound map size.
	cutoff := now - 5*60*1000
	for k, v := range mcpCursorStore.cursors {
		if v.createdMs < cutoff {
			delete(mcpCursorStore.cursors, k)
		}
	}
	if len(mcpCursorStore.cursors) >= 100 {
		for k := range mcpCursorStore.cursors {
			delete(mcpCursorStore.cursors, k)
			if len(mcpCursorStore.cursors) < 80 {
				break
			}
		}
	}
	mcpCursorStore.cursors[id] = mcpCursorPage{columns: columns, rows: remaining, createdMs: now}
	return id
}

func popMCPCursor(id string, pageSize int) (cols []string, rows [][]any, nextCursor string, hasMore bool, ok bool) {
	if pageSize <= 0 || pageSize > 200 {
		pageSize = 50
	}
	mcpCursorStore.Lock()
	defer mcpCursorStore.Unlock()
	pg, exists := mcpCursorStore.cursors[id]
	if !exists || time.Now().UnixMilli()-pg.createdMs > 5*60*1000 {
		delete(mcpCursorStore.cursors, id)
		return nil, nil, "", false, false
	}
	if len(pg.rows) <= pageSize {
		delete(mcpCursorStore.cursors, id)
		return pg.columns, pg.rows, "", false, true
	}
	batch := pg.rows[:pageSize]
	pg.rows = pg.rows[pageSize:]
	mcpCursorStore.cursors[id] = pg
	return pg.columns, batch, id, true, true
}

func init() {
	extra := []mcpToolSpec{
		{
			Name: "quesail_open_session", Group: "session", Title: "打开只读会话",
			Description: "为多轮探查创建只读会话 ID（15 分钟 TTL），配合 quesail_query 游标分页使用。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"database":   map[string]any{"type": "string"},
			}, "connection"),
		},
		{
			Name: "quesail_close_session", Group: "session", Title: "关闭只读会话",
			Description: "显式释放之前通过 quesail_open_session 创建的会话。",
			RequiredPermission: "schema", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"sessionId": map[string]any{"type": "string"},
			}, "sessionId"),
		},
		{
			Name: "quesail_redis_scan", Group: "redis", Title: "扫描 Redis 键",
			Description: "使用 SCAN 非阻塞扫描指定 DB 与匹配模式的键（只读）。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"db":         map[string]any{"type": "integer"},
				"pattern":    map[string]any{"type": "string"},
				"limit":      map[string]any{"type": "integer"},
			}, "connection"),
		},
		{
			Name: "quesail_redis_get", Group: "redis", Title: "读取 Redis 键值",
			Description: "读取指定键的类型、TTL 与只读内容（支持 string/hash/list/set/zset）。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"db":         map[string]any{"type": "integer"},
				"key":        map[string]any{"type": "string"},
			}, "connection", "key"),
		},
		{
			Name: "quesail_redis_info", Group: "redis", Title: "查看 Redis 服务器信息",
			Description: "返回 Redis INFO 摘要（版本、内存、连接数等只读指标）。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"section":    map[string]any{"type": "string"},
			}, "connection"),
		},
		{
			Name: "quesail_mongo_collections", Group: "mongo", Title: "列出 MongoDB 集合",
			Description: "通过 C++ quesail-worker 读取指定 MongoDB 库的集合列表。",
			RequiredPermission: "schema", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"database":   map[string]any{"type": "string"},
			}, "connection"),
		},
		{
			Name: "quesail_mongo_find", Group: "mongo", Title: "查询 MongoDB 文档",
			Description: "只读查询 MongoDB 集合文档，受行数上限与动态脱敏保护。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"database":   map[string]any{"type": "string"},
				"collection": map[string]any{"type": "string"},
				"filter":     map[string]any{"type": "string"},
				"limit":      map[string]any{"type": "integer"},
			}, "connection", "collection"),
		},
		{
			Name: "quesail_mongo_aggregate", Group: "mongo", Title: "执行 MongoDB 只读聚合",
			Description: "执行 MongoDB 聚合管道（自动拦截 $out / $merge 写入阶段）。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"database":   map[string]any{"type": "string"},
				"collection": map[string]any{"type": "string"},
				"pipeline":   map[string]any{"type": "string"},
			}, "connection", "collection", "pipeline"),
		},
		{
			Name: "quesail_ssh_ls", Group: "ssh", Title: "浏览 SSH 远程目录",
			Description: "通过 SFTP 列出远程主机指定目录文件（只读）。",
			RequiredPermission: "schema", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"path":       map[string]any{"type": "string"},
			}, "connection"),
		},
		{
			Name: "quesail_ssh_read", Group: "ssh", Title: "读取 SSH 远程文件",
			Description: "通过 SFTP 只读读取文本文件（上限 64 KB）。",
			RequiredPermission: "read_only", ReadOnlyHint: true,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"path":       map[string]any{"type": "string"},
			}, "connection", "path"),
		},
		{
			Name: "quesail_ssh_exec", Group: "ssh", Title: "执行 SSH 远程命令",
			Description: "复用 ssh_cmd_rule 高危命令拦截与审计；需完全访问权限与写前确认。",
			RequiredPermission: "full_access", HighRisk: true, ReadOnlyHint: false,
			InputSchema: objSchema(map[string]any{
				"connection": map[string]any{"type": "string"},
				"command":    map[string]any{"type": "string"},
				"confirmed":  map[string]any{"type": "boolean"},
			}, "connection", "command"),
		},
	}
	mcpToolCatalog = append(mcpToolCatalog, extra...)
}

type boundedBufWriter struct {
	hdr  http.Header
	buf  bytes.Buffer
	code int
	cap  int
}

func (b *boundedBufWriter) Header() http.Header         { return b.hdr }
func (b *boundedBufWriter) WriteHeader(statusCode int)  { b.code = statusCode }
func (b *boundedBufWriter) Write(p []byte) (int, error) {
	rem := b.cap - b.buf.Len()
	if rem > 0 {
		if len(p) > rem {
			b.buf.Write(p[:rem])
		} else {
			b.buf.Write(p)
		}
	}
	return len(p), nil
}

func mcpArgInt(args map[string]any, key string, defVal int) int {
	v, ok := args[key]
	if !ok || v == nil {
		return defVal
	}
	var out int
	if b, err := json.Marshal(v); err == nil && json.Unmarshal(b, &out) == nil {
		return out
	}
	return defVal
}

func (s *Server) executeMCPMultimodalTool(
	ctx context.Context,
	r *http.Request,
	authCtx mcpAuthContext,
	pol MCPPolicyConfig,
	asset db.Asset,
	dbName string,
	toolName string,
	args map[string]any,
	record func(status, summary string),
	fail func(status, code, msg string) (map[string]any, bool),
) (map[string]any, bool, bool) {
	p := authCtx.principal

	switch toolName {
	case "quesail_open_session":
		sid := "sess_" + db.NewUUIDv7()
		now := time.Now().UnixMilli()
		mcpCursorStore.Lock()
		mcpCursorStore.sessions[sid] = mcpReadSession{
			id: sid, userID: p.User.ID, assetID: asset.ID, database: dbName, createdMs: now, touchedMs: now,
		}
		mcpCursorStore.Unlock()
		record("ok", "opened session "+sid)
		return map[string]any{"ok": true, "sessionId": sid, "ttlSeconds": 900}, false, true

	case "quesail_redis_scan", "quesail_redis_get", "quesail_redis_info":
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			return failAndHandled(fail("error", "PROFILE_ERROR", err.Error()))
		}
		redisDB := mcpArgInt(args, "db", 0)
		if toolName == "quesail_redis_info" {
			section := firstString(mcpArgStr(args, "section"), "server")
			reply, err := redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "INFO", section)
			if err != nil {
				return failAndHandled(fail("error", "REDIS_ERROR", err.Error()))
			}
			record("ok", "redis info "+section)
			return map[string]any{"ok": true, "section": section, "info": fmt.Sprint(reply)}, false, true
		}
		if toolName == "quesail_redis_scan" {
			pattern := firstString(mcpArgStr(args, "pattern"), "*")
			limit := mcpArgInt(args, "limit", 50)
			if limit <= 0 || limit > 150 {
				limit = 50
			}
			conn, rd, err := dialRedis(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled)
			if err != nil {
				return failAndHandled(fail("error", "REDIS_CONNECT_ERROR", err.Error()))
			}
			defer conn.Close()
			if _, err := conn.Write(encodeRESPCommand("SCAN", "0", "MATCH", pattern, "COUNT", strconv.Itoa(limit))); err != nil {
				return failAndHandled(fail("error", "REDIS_ERROR", err.Error()))
			}
			rawVal, err := readRESPValue(rd, 0)
			if err != nil {
				return failAndHandled(fail("error", "REDIS_ERROR", err.Error()))
			}
			keys := make([]string, 0)
			if arr, ok := rawVal.([]any); ok && len(arr) >= 2 {
				if kArr, ok := arr[1].([]any); ok {
					for _, k := range kArr {
						keys = append(keys, fmt.Sprint(k))
					}
				}
			}
			record("ok", fmt.Sprintf("scan keys=%d", len(keys)))
			return map[string]any{"ok": true, "db": redisDB, "pattern": pattern, "keys": keys, "count": len(keys)}, false, true
		}
		key := mcpArgStr(args, "key")
		if key == "" {
			return failAndHandled(fail("error", "MISSING_ARG", "key 不能为空"))
		}
		typeVal, err := redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "TYPE", key)
		if err != nil {
			return failAndHandled(fail("error", "REDIS_ERROR", err.Error()))
		}
		ttlVal, _ := redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "TTL", key)
		tStr := strings.ToLower(fmt.Sprint(typeVal))
		var val any
		switch tStr {
		case "string":
			val, _ = redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "GET", key)
		case "hash":
			val, _ = redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "HGETALL", key)
		case "list":
			val, _ = redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "LRANGE", key, "0", "99")
		case "set":
			val, _ = redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "SMEMBERS", key)
		case "zset":
			val, _ = redisExecSingle(ctx, prof.Host, prof.Port, prof.User, prof.Password, redisDB, prof.TLSEnabled, "ZRANGE", key, "0", "99", "WITHSCORES")
		}
		record("ok", "redis get "+key)
		return map[string]any{"ok": true, "key": key, "type": tStr, "ttl": ttlVal, "value": val}, false, true

	case "quesail_mongo_collections", "quesail_mongo_find", "quesail_mongo_aggregate":
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			return failAndHandled(fail("error", "PROFILE_ERROR", err.Error()))
		}
		if dbName != "" {
			prof.Database = dbName
		}
		prof.ReadOnly = true
		if toolName == "quesail_mongo_collections" {
			res, err := s.worker.Schema(ctx, worker.SchemaParams{
				RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof, Database: dbName,
			})
			if err != nil {
				return failAndHandled(fail("error", "WORKER_ERROR", err.Error()))
			}
			cols := make([]string, 0, len(res.Tables))
			for _, t := range res.Tables {
				cols = append(cols, t.Name)
			}
			record("ok", fmt.Sprintf("mongo collections=%d", len(cols)))
			return map[string]any{"ok": true, "database": dbName, "collections": cols}, false, true
		}
		col := mcpArgStr(args, "collection")
		if col == "" {
			return failAndHandled(fail("error", "MISSING_ARG", "collection 不能为空"))
		}
		var cmd string
		if toolName == "quesail_mongo_find" {
			filter := firstString(mcpArgStr(args, "filter"), "{}")
			lim := mcpArgInt(args, "limit", 20)
			if lim <= 0 || lim > pol.MaxRows {
				lim = minInt(20, pol.MaxRows)
			}
			cmd = fmt.Sprintf(`{"find": %q, "filter": %s, "limit": %d}`, col, filter, lim)
		} else {
			pipeline := firstString(mcpArgStr(args, "pipeline"), "[]")
			low := strings.ToLower(pipeline)
			if strings.Contains(low, "$out") || strings.Contains(low, "$merge") {
				return failAndHandled(fail("denied", "MONGO_WRITE_STAGE_BLOCKED", "只读聚合禁止使用 $out / $merge 写入阶段"))
			}
			cmd = fmt.Sprintf(`{"aggregate": %q, "pipeline": %s, "cursor": {"batchSize": %d}}`, col, pipeline, minInt(50, pol.MaxRows))
		}
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof, Database: dbName, SQL: cmd,
			Limits: worker.QueryLimits{MaxRows: pol.MaxRows, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
		})
		if err != nil {
			return failAndHandled(fail("error", "WORKER_ERROR", err.Error()))
		}
		if res.Error != "" {
			return failAndHandled(fail("error", "MONGO_QUERY_ERROR", res.Error))
		}
		masked := 0
		if pol.MaskSensitiveResults {
			res.Rows, masked, _, _ = s.applyDynamicMasking(ctx, p, asset, dbName, "", res.Columns, res.Rows)
		}
		record("ok", fmt.Sprintf("%s rows=%d", toolName, len(res.Rows)))
		return map[string]any{"ok": true, "columns": res.Columns, "rows": res.Rows, "rowCount": len(res.Rows), "maskedCells": masked}, false, true

	case "quesail_ssh_ls", "quesail_ssh_read", "quesail_ssh_exec":
		if s.ssh == nil {
			return failAndHandled(fail("error", "SSH_UNAVAILABLE", "SSH 服务未启用"))
		}
		if toolName == "quesail_ssh_ls" {
			remotePath := firstString(mcpArgStr(args, "path"), ".")
			entries, err := s.ssh.ListSFTP(ctx, asset, remotePath, p.User, clientIP(r))
			if err != nil {
				return failAndHandled(fail("error", "SSH_SFTP_ERROR", err.Error()))
			}
			record("ok", fmt.Sprintf("ssh ls %s (%d)", remotePath, len(entries)))
			return map[string]any{"ok": true, "path": remotePath, "entries": entries}, false, true
		}
		if toolName == "quesail_ssh_read" {
			remotePath := mcpArgStr(args, "path")
			if remotePath == "" {
				return failAndHandled(fail("error", "MISSING_ARG", "path 不能为空"))
			}
			bw := &boundedBufWriter{hdr: http.Header{}, cap: 64 * 1024}
			if err := s.ssh.DownloadSFTP(ctx, asset, remotePath, bw, p.User, clientIP(r)); err != nil {
				return failAndHandled(fail("error", "SSH_READ_ERROR", err.Error()))
			}
			record("ok", "ssh read "+remotePath)
			return map[string]any{"ok": true, "path": remotePath, "content": bw.buf.String(), "bytes": bw.buf.Len()}, false, true
		}
		// quesail_ssh_exec
		if pol.RequireWriteConfirmation {
			if confirmed, _ := args["confirmed"].(bool); !confirmed {
				return failAndHandled(fail("denied", "WRITE_CONFIRMATION_REQUIRED", "SSH 命令执行需携带 confirmed=true 确认"))
			}
		}
		cmd := mcpArgStr(args, "command")
		if cmd == "" {
			return failAndHandled(fail("error", "MISSING_ARG", "command 不能为空"))
		}
		results := s.ssh.ExecBatchCommand(ctx, p.User.ID, p.User.Username, []db.Asset{asset}, cmd)
		if len(results) == 0 {
			return failAndHandled(fail("error", "SSH_EXEC_ERROR", "未返回执行结果"))
		}
		okExec := results[0].Status == "ok"
		statusStr := "ok"
		if !okExec {
			statusStr = results[0].Status
			if statusStr == "" {
				statusStr = "error"
			}
		}
		record(statusStr, "ssh exec exit="+strconv.Itoa(results[0].ExitCode))
		return map[string]any{"ok": okExec, "result": results[0]}, !okExec, true
	}

	return nil, false, false
}

func failAndHandled(res map[string]any, isErr bool) (map[string]any, bool, bool) {
	return res, isErr, true
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
