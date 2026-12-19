package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"sync"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestClassifyMongoCommand(t *testing.T) {
	cases := []struct {
		name      string
		payload   string
		wantCmd   string
		wantWrite bool
		wantDDL   bool
	}{
		{"find", `{"find": "orders", "filter": {"status": "PAID"}, "limit": 20}`, "find", false, false},
		{"count", `{"count": "orders", "query": {}}`, "count", false, false},
		{"aggregate_read", `{"aggregate": "orders", "pipeline": [{"$match": {"ok": true}}, {"$limit": 10}], "cursor": {}}`, "aggregate", false, false},
		{"aggregate_out", `{"aggregate": "orders", "pipeline": [{"$match": {"ok": true}}, {"$out": "orders_copy"}], "cursor": {}}`, "aggregate", true, false},
		{"aggregate_merge", `{"aggregate": "orders", "pipeline": [{"$merge": {"into": "summary"}}], "cursor": {}}`, "aggregate", true, false},
		{"insert", `{"insert": "orders", "documents": [{"a": 1}]}`, "insert", true, false},
		{"update", `{"update": "orders", "updates": [{"q": {"_id": 1}, "u": {"$set": {"a": 2}}}]}`, "update", true, false},
		{"delete", `{"delete": "orders", "deletes": [{"q": {"_id": 1}, "limit": 1}]}`, "delete", true, false},
		{"createIndexes", `{"createIndexes": "orders", "indexes": [{"key": {"a": 1}, "name": "idx_a"}]}`, "createindexes", true, true},
		{"drop", `{"drop": "orders"}`, "drop", true, true},
		{"invalid_json", `not-json`, "", true, false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			cmd, isW, isD := classifyMongoCommand(tc.payload)
			if cmd != tc.wantCmd || isW != tc.wantWrite || isD != tc.wantDDL {
				t.Fatalf("classifyMongoCommand(%s) = (%q, %v, %v), want (%q, %v, %v)",
					tc.name, cmd, isW, isD, tc.wantCmd, tc.wantWrite, tc.wantDDL)
			}
		})
	}
}

func TestRedisCommandClassification(t *testing.T) {
	readCases := [][]string{
		{"PING"},
		{"GET", "k1"},
		{"HGETALL", "user:1"},
		{"ZRANGE", "rank", "0", "10", "WITHSCORES"},
		{"SCAN", "0", "MATCH", "*"},
		{"XRANGE", "stream1", "-", "+", "COUNT", "20"},
		{"CONFIG", "GET", "maxmemory"},
		{"INFO", "memory"},
		{"SLOWLOG", "GET", "10"},
	}
	for _, toks := range readCases {
		if isRedisAlwaysBlockedCommand(toks) {
			t.Fatalf("read command %v must not be blocked", toks)
		}
		if !isRedisReadOnlyCommand(toks) {
			t.Fatalf("expected %v to be classified read-only", toks)
		}
	}

	writeCases := [][]string{
		{"SET", "k1", "v1"},
		{"DEL", "k1"},
		{"EXPIRE", "k1", "60"},
		{"HSET", "h1", "f1", "v1"},
		{"LPUSH", "l1", "v1"},
		{"SADD", "s1", "m1"},
		{"ZADD", "z1", "1", "m1"},
		{"XADD", "st1", "*", "a", "1"},
	}
	for _, toks := range writeCases {
		if isRedisAlwaysBlockedCommand(toks) {
			t.Fatalf("normal write %v must not be always-blocked", toks)
		}
		if isRedisReadOnlyCommand(toks) {
			t.Fatalf("expected %v to be classified as write", toks)
		}
	}

	blockedCases := [][]string{
		{"FLUSHALL"},
		{"FLUSHDB"},
		{"SHUTDOWN"},
		{"CONFIG", "SET", "maxmemory", "0"},
		{"DEBUG", "SEGFAULT"},
	}
	for _, toks := range blockedCases {
		if !isRedisAlwaysBlockedCommand(toks) {
			t.Fatalf("expected %v to be always-blocked", toks)
		}
	}
}

func TestWorkerProfileMarshalReadOnly(t *testing.T) {
	mongoProf := worker.Profile{Driver: "mongodb", ReadOnly: true}
	rawMongo, err := json.Marshal(mongoProf)
	if err != nil {
		t.Fatalf("marshal mongo profile: %v", err)
	}
	if !strings.Contains(string(rawMongo), `"readOnly":false`) {
		t.Fatalf("expected mongodb Profile to marshal readOnly:false, got %s", string(rawMongo))
	}

	pgProf := worker.Profile{Driver: "postgresql", ReadOnly: true}
	rawPG, err := json.Marshal(pgProf)
	if err != nil {
		t.Fatalf("marshal postgresql profile: %v", err)
	}
	if !strings.Contains(string(rawPG), `"readOnly":true`) {
		t.Fatalf("expected postgresql Profile to marshal readOnly:true, got %s", string(rawPG))
	}
}

func TestMongoAndRedisGovernanceProdVsDevAudit(t *testing.T) {
	var (
		qMu          sync.Mutex
		capturedArgs []worker.QueryParams
	)
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			qMu.Lock()
			capturedArgs = append(capturedArgs, p)
			qMu.Unlock()
			return worker.QueryResult{
				Columns:     []string{"document"},
				ColumnTypes: []string{"json"},
				Rows:        [][]any{{`{"ok":1}`}},
				ElapsedMs:   5,
			}, nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "dev_writer",
		"roleName": "Dev Writer",
		"perms": map[string]any{
			"menus":        []string{"workbench", "tickets"},
			"capabilities": []string{"query:read", "query:write_direct", "ticket:submit_sql"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev1", "displayName": "Dev One", "email": "dev1@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var userOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev1", "password": "DevStrong!2026",
	})
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "p1", "projName": "Proj 1",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	createAsset := func(name, driver, env, dbName string, port int) db.Asset {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetName": name, "assetKind": "database",
			"driverKey": driver, "envTier": env, "host": "127.0.0.1", "port": port, "dbName": dbName,
		})
		if r.StatusCode != 201 {
			t.Fatalf("create asset %s failed (%d): %s", name, r.StatusCode, string(b))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(b, &out)
		return out.Asset
	}

	mongoProd := createAsset("mongo-prod", "mongodb", "prod", "appdb", 27017)
	mongoDev := createAsset("mongo-dev", "mongodb", "dev", "admin", 27017)
	redisProd := createAsset("redis-prod", "redis", "prod", "0", 6379)
	redisDev := createAsset("redis-dev", "redis", "dev", "0", 6379)

	// Grant dev1 write on prod (prod policy still blocks direct write), write on mongo-dev.test, read on redis-dev.
	for _, g := range []map[string]any{
		{"assetId": mongoProd.ID, "databaseName": "appdb", "schemaName": "*", "accessMode": "write"},
		{"assetId": mongoDev.ID, "databaseName": "test", "schemaName": "*", "accessMode": "write"},
		{"assetId": redisProd.ID, "databaseName": "*", "schemaName": "*", "accessMode": "write"},
		{"assetId": redisDev.ID, "databaseName": "*", "schemaName": "*", "accessMode": "read"},
	} {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+userOut.User.ID+"/grants", boot.AccessToken, g)
		if r.StatusCode != 201 {
			t.Fatalf("grant failed (%d): %s", r.StatusCode, string(b))
		}
	}

	// 1) Prod MongoDB allows find & listIndexes with Profile.ReadOnly=false (C++ worker rejects client readOnly=true),
	//    and still blocks insert / createIndexes with 403 ticket_required.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoProd.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      `{"find": "orders", "limit": 10}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on prod mongo find, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoProd.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      `{"listIndexes": "orders"}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on prod mongo listIndexes, got %d: %s", resp.StatusCode, string(raw))
	}
	qMu.Lock()
	for _, qp := range capturedArgs {
		if qp.Profile.ReadOnly {
			qMu.Unlock()
			t.Fatalf("expected MongoDB read query to pass Profile.ReadOnly=false to worker, got %+v", qp.Profile)
		}
	}
	qMu.Unlock()

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoProd.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      `{"insert": "orders", "documents": [{"a": 1}]}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 blocking direct insert on prod mongo, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoProd.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      `{"createIndexes": "orders", "indexes": [{"key": {"a": 1}, "name": "idx_a"}]}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 blocking direct createIndexes on prod mongo, got %d: %s", resp.StatusCode, string(raw))
	}

	// 2) Dev MongoDB listIndexes passes Profile.ReadOnly=false, write allows on granted "test" and records audit log.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "test",
		"sql":      `{"listIndexes": "orders"}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on dev mongo listIndexes, got %d: %s", resp.StatusCode, string(raw))
	}
	qMu.Lock()
	lastDevRead := capturedArgs[len(capturedArgs)-1]
	qMu.Unlock()
	if lastDevRead.Profile.ReadOnly {
		t.Fatalf("expected dev MongoDB listIndexes to pass Profile.ReadOnly=false, got %+v", lastDevRead.Profile)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "test",
		"sql":      `{"insert": "orders", "documents": [{"a": 1}]}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on dev mongo insert, got %d: %s", resp.StatusCode, string(raw))
	}
	logs, err := st.ListAuditLogs(context.Background(), db.AuditFilter{AssetID: mongoDev.ID, Limit: 10})
	if err != nil {
		t.Fatalf("ListAuditLogs: %v", err)
	}
	if len(logs) == 0 || logs[0].OpKind != "mongodb" || logs[0].OpAction != "mongo_insert" {
		t.Fatalf("expected mongodb mongo_insert audit log, got %+v", logs)
	}

	// 3) Prod Redis blocks SET/DEL/EXPIRE; Dev blocks FLUSHALL always; Dev read-only grant blocks SET.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+redisProd.ID+"/redis/command", devTok.AccessToken, map[string]any{
		"db":      0,
		"command": "EXPIRE user:1 60",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on prod redis EXPIRE, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+redisDev.ID+"/redis/command", boot.AccessToken, map[string]any{
		"db":      0,
		"command": "FLUSHALL",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 always blocking FLUSHALL, got %d: %s", resp.StatusCode, string(raw))
	}
	for _, switchCmd := range []string{"SELECT 2", "SWAPDB 0 1"} {
		resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+redisDev.ID+"/redis/command", boot.AccessToken, map[string]any{
			"db":      0,
			"command": switchCmd,
		})
		if resp.StatusCode != 403 || !strings.Contains(string(raw), "redis_db_switch_blocked") {
			t.Fatalf("expected 403 redis_db_switch_blocked for %q, got %d: %s", switchCmd, resp.StatusCode, string(raw))
		}
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+redisDev.ID+"/redis/command", devTok.AccessToken, map[string]any{
		"db":      0,
		"command": "SET k1 v1",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on dev redis write for read-only grant, got %d: %s", resp.StatusCode, string(raw))
	}
}

func TestDevExplicitWriteGrantAndApplicantTicketVisibility(t *testing.T) {
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{
				Columns:     []string{"document"},
				ColumnTypes: []string{"json"},
				Rows:        [][]any{{`{"ok":1}`}},
				ElapsedMs:   3,
			}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Role WITHOUT query:write_direct capability (simulating built-in developer role).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "dev_scoped",
		"roleName": "Scoped Dev",
		"perms": map[string]any{
			"menus":        []string{"workbench", "tickets"},
			"capabilities": []string{"query:read", "ticket:submit_sql"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev2", "displayName": "张三开发", "email": "dev2@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var userOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev2", "password": "DevStrong!2026",
	})
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "p-scoped", "projName": "Scoped Proj",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	createAsset := func(name, env string) db.Asset {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetName": name, "assetKind": "database",
			"driverKey": "mongodb", "envTier": env, "host": "127.0.0.1", "port": 27017, "dbName": "admin",
		})
		if r.StatusCode != 201 {
			t.Fatalf("create asset failed (%d): %s", r.StatusCode, string(b))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(b, &out)
		return out.Asset
	}

	mongoDev := createAsset("OrbStack MongoDB 8 (Local)", "dev")
	mongoProd := createAsset("Prod Mongo", "prod")

	// Grant ONLY user_asset_grant (NO project_member):
	// - write on dev DB "test"
	// - read on dev DB "readonly_db"
	// - write on prod DB "appdb" (prod policy must still block direct writes!)
	for _, g := range []map[string]any{
		{"assetId": mongoDev.ID, "databaseName": "test", "schemaName": "*", "accessMode": "write"},
		{"assetId": mongoDev.ID, "databaseName": "readonly_db", "schemaName": "*", "accessMode": "read"},
		{"assetId": mongoProd.ID, "databaseName": "appdb", "schemaName": "*", "accessMode": "write"},
	} {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+userOut.User.ID+"/grants", boot.AccessToken, g)
		if r.StatusCode != 201 {
			t.Fatalf("grant failed (%d): %s", r.StatusCode, string(b))
		}
	}

	// 1. Explicit dev write grant enables direct insert even without query:write_direct capability!
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "test",
		"sql":      `{"insert": "aaaa", "documents": [{"name": "ok"}]}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected dev explicit write grant to allow direct insert, got %d: %s", resp.StatusCode, string(raw))
	}

	// 2. Explicit dev read-only grant still blocks insert (403).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "readonly_db",
		"sql":      `{"insert": "aaaa", "documents": [{"name": "no"}]}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on read-only DB grant, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Prod asset still blocks direct insert (403) even with write grant.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+mongoProd.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      `{"insert": "aaaa", "documents": [{"name": "prod"}]}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on prod direct insert, got %d: %s", resp.StatusCode, string(raw))
	}

	// 4. Scoped user submits ticket and must see it in /tickets & /tickets?mine=true with applicantName, assetName, and valid default graph positions!
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devTok.AccessToken, map[string]any{
		"ticketKind": "sql_change",
		"assetId":    mongoDev.ID,
		"title":      "MongoDB 插入文档 test.aaaa",
		"payload": map[string]any{
			"database": "test",
			"sql":      `{"insert": "aaaa", "documents": [{"k": 1}]}`,
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var createdOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &createdOut)
	if createdOut.Ticket.ApplicantName != "张三开发" || createdOut.Ticket.AssetName != "OrbStack MongoDB 8 (Local)" {
		t.Fatalf("expected enriched applicantName & assetName on created ticket, got %+v", createdOut.Ticket)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets", devTok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), createdOut.Ticket.ID) || !strings.Contains(string(raw), "张三开发") || !strings.Contains(string(raw), "OrbStack MongoDB 8 (Local)") {
		t.Fatalf("expected applicant to see enriched own ticket in list (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets?mine=true", devTok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), createdOut.Ticket.ID) {
		t.Fatalf("expected ?mine=true to include own ticket (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/"+createdOut.Ticket.ID, devTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("expected applicant GET ticket detail 200, got %d: %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"x":`) || !strings.Contains(string(raw), `"y":`) {
		t.Fatalf("expected default workflow graph nodes to include coordinates, got %s", string(raw))
	}
}

func TestCreateAndFilterDDLDMLTicketsHTTP(t *testing.T) {
	mockW := &worker.MockClient{
		PolicyCheckFn: func(_ context.Context, _ worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true, EffectiveAction: "allow"}, nil
		},
		RollbackPlanFn: func(_ context.Context, _ worker.RollbackPlanParams) (worker.RollbackPlanResult, error) {
			return worker.RollbackPlanResult{Supported: false}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "core", "projName": "Core",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "pg-prod", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "127.0.0.1", "port": 5432,
		"dbName": "app", "username": "postgres",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "ddl_change",
		"projectId":  projOut.Project.ID,
		"assetId":    assetOut.Asset.ID,
		"title":      "新增用户表字段",
		"payload":    map[string]any{"sql": "ALTER TABLE users ADD COLUMN nick VARCHAR(64);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit ddl_change failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "dml_change",
		"projectId":  projOut.Project.ID,
		"assetId":    assetOut.Asset.ID,
		"title":      "更新用户昵称",
		"payload":    map[string]any{"sql": "UPDATE users SET nick = 'ok' WHERE id = 1;"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit dml_change failed (%d): %s", resp.StatusCode, string(raw))
	}

	var listOut struct {
		Items []db.Ticket `json:"items"`
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets?kind=ddl_change", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("filter ddl_change failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &listOut)
	if len(listOut.Items) != 1 || listOut.Items[0].TicketKind != "ddl_change" {
		t.Fatalf("expected 1 ddl_change item, got %+v", listOut.Items)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets?kind=dml_change", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("filter dml_change failed (%d): %s", resp.StatusCode, string(raw))
	}
	listOut.Items = nil
	_ = json.Unmarshal(raw, &listOut)
	if len(listOut.Items) != 1 || listOut.Items[0].TicketKind != "dml_change" {
		t.Fatalf("expected 1 dml_change item, got %+v", listOut.Items)
	}
}

func TestWorkflowPresetsListAndApplyHTTP(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, &worker.MockClient{})
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workflows/presets", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list workflow presets failed (%d): %s", resp.StatusCode, string(raw))
	}
	var presetsOut struct {
		Items []struct {
			Key       string `json:"key"`
			Installed bool   `json:"installed"`
			NodeCount int    `json:"nodeCount"`
		} `json:"items"`
	}
	_ = json.Unmarshal(raw, &presetsOut)
	if len(presetsOut.Items) != 6 {
		t.Fatalf("expected 6 presets, got %d (%s)", len(presetsOut.Items), string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/presets/apply", boot.AccessToken, map[string]any{
		"presetKey": "preset_prod_ddl_strict_all",
		"publish":   true,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("apply preset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var applyOut struct {
		Template db.WorkflowTemplate `json:"template"`
		Version  db.WorkflowVersion  `json:"version"`
	}
	_ = json.Unmarshal(raw, &applyOut)
	if applyOut.Template.ActiveVerID == "" || !applyOut.Template.IsEnabled || applyOut.Version.VerNum != 1 {
		t.Fatalf("expected published active template, got tpl=%+v ver=%+v", applyOut.Template, applyOut.Version)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/presets/apply", boot.AccessToken, map[string]any{
		"applyAll": true,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("applyAll presets failed (%d): %s", resp.StatusCode, string(raw))
	}
	var allOut struct {
		Created []db.WorkflowTemplate `json:"created"`
		Skipped []string              `json:"skipped"`
	}
	_ = json.Unmarshal(raw, &allOut)
	if len(allOut.Created) != 5 || len(allOut.Skipped) != 1 {
		t.Fatalf("expected 5 created & 1 skipped on applyAll, got created=%d skipped=%v", len(allOut.Created), allOut.Skipped)
	}
}

func TestDevOnlyDDLGrantRequestAndEnforcement(t *testing.T) {
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{AffectedRows: 1, ElapsedMs: 2}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "core", "projName": "Core",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	mkAsset := func(name, env string) db.Asset {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetName": name, "assetKind": "database",
			"driverKey": "postgresql", "envTier": env, "host": "127.0.0.1", "port": 5432,
			"dbName": "app", "username": "postgres",
		})
		if r.StatusCode != 201 {
			t.Fatalf("create asset %s failed (%d): %s", name, r.StatusCode, string(b))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(b, &out)
		return out.Asset
	}
	pgDev := mkAsset("pg-dev", "dev")
	pgTest := mkAsset("pg-test", "test")

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "dev_ddl_test",
		"roleName": "Dev DDL Test",
		"perms": map[string]any{
			"menus":        []string{"workbench", "tickets"},
			"capabilities": []string{"query:read", "ticket:submit_sql", "ticket:submit_perm"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev_ddl", "displayName": "DDL开发者", "email": "dev_ddl@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var userOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev_ddl", "password": "DevStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login dev failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	// 1. Developer submits free-text access request for DDL permission.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/access-requests", devTok.AccessToken, map[string]any{
		"requestedScope": "app.public 开发环境需要建表和改表",
		"accessMode":     "ddl",
		"expireHours":    168,
		"reason":         "新功能需求建表联调",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit ddl access request failed (%d): %s", resp.StatusCode, string(raw))
	}
	var reqOut struct {
		Request db.DBAccessRequest `json:"request"`
	}
	_ = json.Unmarshal(raw, &reqOut)
	if reqOut.Request.AccessMode != "ddl" {
		t.Fatalf("expected accessMode=ddl, got %q", reqOut.Request.AccessMode)
	}

	// 2. Granting ddl on test (non-dev) asset MUST fail with 400 ddl_grant_dev_only.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/access-requests/"+reqOut.Request.ID+"/review", boot.AccessToken, map[string]any{
		"decision": "approve",
		"grants": []map[string]any{
			{"assetId": pgTest.ID, "databaseName": "app", "schemaName": "public", "accessMode": "ddl"},
		},
	})
	if resp.StatusCode != 400 || !strings.Contains(string(raw), "ddl_grant_dev_only") {
		t.Fatalf("expected 400 ddl_grant_dev_only for test asset, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Grant write (not ddl) on dev asset -> DML INSERT allowed (200), DDL ALTER TABLE blocked (403 grant_ddl_required).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+userOut.User.ID+"/grants", boot.AccessToken, map[string]any{
		"assetId": pgDev.ID, "databaseName": "app", "schemaName": "public", "accessMode": "write",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("grant dev write failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "app", "schema": "public", "sql": "INSERT INTO t VALUES (1);",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected write grant to allow INSERT on dev, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "app", "schema": "public", "sql": "ALTER TABLE t ADD COLUMN c INT;",
	})
	if resp.StatusCode != 403 || !strings.Contains(string(raw), "grant_ddl_required") {
		t.Fatalf("expected 403 grant_ddl_required when only write granted, got %d: %s", resp.StatusCode, string(raw))
	}

	// 4. Approve ddl access request on dev asset -> both ALTER TABLE (200) and INSERT (200) succeed.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/access-requests/"+reqOut.Request.ID+"/review", boot.AccessToken, map[string]any{
		"decision": "approve",
		"grants": []map[string]any{
			{"assetId": pgDev.ID, "databaseName": "app", "schemaName": "public", "accessMode": "ddl"},
		},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve dev ddl access request failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "app", "schema": "public", "sql": "ALTER TABLE t ADD COLUMN c INT;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected dev ddl grant to allow ALTER TABLE, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "app", "schema": "public", "sql": "INSERT INTO t VALUES (2);",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected dev ddl grant to also allow INSERT, got %d: %s", resp.StatusCode, string(raw))
	}
}

func TestNormalizeTableDataCommitChanges(t *testing.T) {
	raw := json.RawMessage(`[
		{"op":"insert","values":{"CUSTOMER_ID":1,"FULL_NAME":"Alice"}},
		{"op":"update","primaryKey":{"CUSTOMER_ID":2},"originalRow":{"CUSTOMER_ID":2,"FULL_NAME":"Bob"},"values":{"FULL_NAME":"Bobby"}},
		{"op":"delete","primaryKey":{"CUSTOMER_ID":3}},
		{"state":"modified","original":{"CUSTOMER_ID":4},"values":{"FULL_NAME":"Keep"}}
	]`)
	out := normalizeTableDataCommitChanges(raw)
	var got []map[string]any
	if err := json.Unmarshal(out, &got); err != nil {
		t.Fatalf("unmarshal normalized changes failed: %v", err)
	}
	if len(got) != 4 {
		t.Fatalf("expected 4 items, got %d", len(got))
	}
	if got[0]["state"] != "inserted" {
		t.Fatalf("expected insert->inserted, got %v", got[0]["state"])
	}
	if got[1]["state"] != "modified" {
		t.Fatalf("expected update->modified, got %v", got[1]["state"])
	}
	orig1, _ := got[1]["original"].(map[string]any)
	if orig1["FULL_NAME"] != "Bob" || orig1["CUSTOMER_ID"] == nil {
		t.Fatalf("expected merged original on update, got %+v", got[1]["original"])
	}
	if got[2]["state"] != "deleted" {
		t.Fatalf("expected delete->deleted, got %v", got[2]["state"])
	}
	orig2, _ := got[2]["original"].(map[string]any)
	if orig2["CUSTOMER_ID"] == nil {
		t.Fatalf("expected primaryKey copied to original on delete, got %+v", got[2]["original"])
	}
	if got[3]["state"] != "modified" {
		t.Fatalf("expected canonical state preserved, got %v", got[3]["state"])
	}
}

func TestSQLLintHTTPAndGlobalHistory(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. GET default rules
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sql-lint/rules", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get sql-lint rules failed (%d): %s", resp.StatusCode, string(raw))
	}
	var rulesOut struct {
		Rules   []map[string]any `json:"rules"`
		CanEdit bool             `json:"canEdit"`
	}
	if err := json.Unmarshal(raw, &rulesOut); err != nil || len(rulesOut.Rules) < 8 || !rulesOut.CanEdit {
		t.Fatalf("unexpected sql-lint rules response: %s", string(raw))
	}

	// 2. Test sandbox against SQL with SELECT * and UPDATE without WHERE
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/sql-lint/test", boot.AccessToken, map[string]any{
		"sql":     "SELECT * FROM orders;\nUPDATE orders SET status = 'PAID';",
		"envTier": "prod",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("test sql-lint failed (%d): %s", resp.StatusCode, string(raw))
	}
	var testOut struct {
		Blocked    bool             `json:"blocked"`
		ErrorCount int              `json:"errorCount"`
		Violations []map[string]any `json:"violations"`
	}
	_ = json.Unmarshal(raw, &testOut)
	if !testOut.Blocked || testOut.ErrorCount == 0 || len(testOut.Violations) < 2 {
		t.Fatalf("expected prod sql-lint test to block and report violations, got: %s", string(raw))
	}

	// 3. Global workbench history returns 200 JSON items
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/history?limit=20", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"items"`) {
		t.Fatalf("global workbench history failed (%d): %s", resp.StatusCode, string(raw))
	}
}
