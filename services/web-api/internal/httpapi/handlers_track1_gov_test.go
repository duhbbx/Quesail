package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestTrack1GovernanceLastMileEndToEnd(t *testing.T) {
	mockW := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			return worker.ObjectSourceResult{
				Exists:   true,
				Kind:     p.Node.Kind,
				Database: p.Node.Database,
				Schema:   p.Node.Schema,
				Name:     firstString(p.Node.Object, p.Node.Name),
				SQL:      "CREATE OR REPLACE VIEW public.v_orders AS SELECT id FROM orders;",
			}, nil
		},
		TableDetailFn: func(_ context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{
				Exists:  true,
				DDL:     "CREATE TABLE public.orders (id BIGINT PRIMARY KEY);",
				Columns: json.RawMessage(`[{"name":"id","type":"bigint","primaryKey":true}]`),
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{Columns: []string{"cnt"}, Rows: [][]any{{int64(5)}}, AffectedRows: 1, ElapsedMs: 3}, nil
		},
	}

	ts, srv, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	// 1. Bootstrap super_admin (approverA), create approverB (dba delegate) and devUser (submitter).
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "gov_admin", "displayName": "Gov Admin", "email": "govadmin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Publish a workflow approving via super_admin
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName":   "Track1 Gov Flow",
		"isEnabled": true,
		"match":     map[string]any{"envTiers": []string{"dev", "prod"}},
		"graph": map[string]any{
			"nodes": []map[string]any{
				{"id": "n_start", "type": "start", "data": map[string]any{"label": "提交"}},
				{"id": "n_app", "type": "approval", "data": map[string]any{"label": "管理员审批", "approverRoles": []string{"super_admin"}}},
				{"id": "n_end", "type": "end", "data": map[string]any{"label": "完成"}},
			},
			"edges": []map[string]any{
				{"id": "e1", "source": "n_start", "target": "n_app"},
				{"id": "e2", "source": "n_app", "target": "n_end"},
			},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create workflow failed (%d): %s", resp.StatusCode, string(raw))
	}
	var wfResp struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wfResp)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wfResp.Template.ID+"/publish", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("publish workflow failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Create delegate user (has ticket:approve role via dba) & developer user
	dbaRole, _ := st.GetRoleByCode(context.Background(), "dba")
	devRole, _ := st.GetRoleByCode(context.Background(), "developer")
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "gov_delegate", "displayName": "Gov Delegate", "email": "del@quesail.io", "password": "DelPass123!", "mustResetPw": false, "roleIds": []string{dbaRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create delegate failed (%d): %s", resp.StatusCode, string(raw))
	}
	var delUserWrap struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &delUserWrap)
	delUser := delUserWrap.User
	_, _ = st.UpsertProjectMember(context.Background(), db.ProjectMember{ProjectID: "proj-default", UserID: delUser.ID})

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "gov_dev", "displayName": "Gov Dev", "email": "dev@quesail.io", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devUserWrap struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUserWrap)
	devUser := devUserWrap.User
	_, _ = st.UpsertProjectMember(context.Background(), db.ProjectMember{ProjectID: "proj-default", UserID: devUser.ID})

	delTok := testLoginToken(t, client, ts.URL, "gov_delegate", "DelPass123!")
	devTok := testLoginToken(t, client, ts.URL, "gov_dev", "DevPass123!")

	// Create PG dev asset & Redis dev asset
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": "proj-default", "assetName": "gov-pg-dev", "assetKind": "database", "driverKey": "postgresql",
		"envTier": "dev", "host": "127.0.0.1", "port": 5432, "dbName": "appdb", "username": "postgres", "password": "pw",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create pg asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var pgAssetWrap struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &pgAssetWrap)
	pgAsset := pgAssetWrap.Asset

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": "proj-default", "assetName": "gov-redis-dev", "assetKind": "database", "driverKey": "redis",
		"envTier": "dev", "host": "127.0.0.1", "port": 6379, "dbName": "0",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create redis asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var redisAssetWrap struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &redisAssetWrap)
	redisAsset := redisAssetWrap.Asset

	// 2. Test Governance Policy PUT/GET + Quick Reject Reasons
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/tickets/governance-policy", boot.AccessToken, map[string]any{
		"pendingSlaHours":    12,
		"approvedValidHours": 48,
		"autoExpireApproved": true,
		"escalationRoleCode": "super_admin",
		"quickRejectReasons": []string{"需要先备份快照", "语法风险需拆分"},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("put governance policy failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/governance-policy", devTok, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "需要先备份快照") {
		t.Fatalf("get governance policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 3. Test Approver Delegation: gov_admin delegates to gov_delegate
	now := time.Now().UnixMilli()
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/delegations", boot.AccessToken, map[string]any{
		"delegateId": delUser.ID,
		"startMs":    now - 60000,
		"endMs":      now + 3600000,
		"reason":     "休假代理",
		"enabled":    true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("create delegation failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 4. Test NoSQL Impact Preview for Redis
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/impact-preview", devTok, map[string]any{
		"assetId":  redisAsset.ID,
		"database": "0",
		"sql":      "SET session:user:42 active\nDEL cache:stale:item",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "session:user:42") {
		t.Fatalf("redis impact preview failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. Submit 2 SQL DDL tickets by devUser, batch-approve them via delegateUser (verifies proxy + batch!)
	var tkt1ID, tkt2ID string
	for i := 0; i < 2; i++ {
		resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devTok, map[string]any{
			"ticketKind": "ddl_change",
			"projectId":  "proj-default",
			"assetId":    pgAsset.ID,
			"title":      "DDL View Replace #" + string(rune('1'+i)),
			"payload": map[string]any{
				"sql":      "CREATE OR REPLACE VIEW public.v_orders AS SELECT id, status FROM orders;",
				"database": "appdb",
				"schema":   "public",
			},
		})
		if resp.StatusCode != 201 {
			t.Fatalf("submit ticket %d failed (%d): %s", i, resp.StatusCode, string(raw))
		}
		var tktWrap struct {
			Ticket db.Ticket `json:"ticket"`
		}
		_ = json.Unmarshal(raw, &tktWrap)
		if i == 0 {
			tkt1ID = tktWrap.Ticket.ID
		} else {
			tkt2ID = tktWrap.Ticket.ID
		}
	}

	_, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/env-policies", boot.AccessToken, map[string]any{
		"envTier":        "dev",
		"watermarkOn":    false,
		"requireTicket":  false,
		"allowDirectDdl": true,
		"exportRowCap":   5000,
		"forbidSelfApproval": true,
	})

	// Verify SoD: admin submits self ticket and tries batch-approve -> should fail item in batch
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "ddl_change",
		"projectId":  "proj-default",
		"assetId":    pgAsset.ID,
		"title":      "Self Submit SoD Check",
		"payload":    map[string]any{"sql": "CREATE TABLE public.sod_tmp (id int);", "database": "appdb", "schema": "public"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("self submit failed (%d): %s", resp.StatusCode, string(raw))
	}
	var selfTktWrap struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &selfTktWrap)
	selfTkt := selfTktWrap.Ticket

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/batch-approve", boot.AccessToken, map[string]any{
		"ticketIds": []string{selfTkt.ID},
		"decision":  "approve",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"failedCount":1`) {
		t.Fatalf("expected SoD rejection for self ticket in batch-approve (%d): %s", resp.StatusCode, string(raw))
	}

	// Delegate approves devUser's 2 tickets in batch!
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/batch-approve", delTok, map[string]any{
		"ticketIds": []string{tkt1ID, tkt2ID},
		"decision":  "approve",
		"remark":    "代理批量放行",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"succeededCount":2`) {
		t.Fatalf("delegate batch-approve failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 6. Execute tkt1 -> auto runs PostCheck; verify PostCheck populated and trigger manual PostCheck
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt1ID+"/execute", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("execute ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), "postCheck") {
		t.Fatalf("expected auto postCheck in execute payload, got: %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt1ID+"/post-check", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"status"`) {
		t.Fatalf("manual post-check failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 7. Create exact-object rollback ticket from tkt1 (BeforeDDL exists!)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt1ID+"/rollback", devTok, map[string]any{
		"mode": "exact_object",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("exact rollback ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var rbTktWrap struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &rbTktWrap)
	rbTkt := rbTktWrap.Ticket
	if !strings.Contains(string(rbTkt.PayloadJSON), "v_orders") {
		t.Fatalf("expected exact object rollback SQL restoring v_orders, got: %s", string(rbTkt.PayloadJSON))
	}
	_ = srv
}

func testLoginToken(t *testing.T, client *http.Client, baseURL, username, password string) string {
	t.Helper()
	resp, raw := doJSON(t, client, http.MethodPost, baseURL+"/api/v1/auth/login", "", map[string]any{
		"username": username, "password": password,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login %s failed (%d): %s", username, resp.StatusCode, string(raw))
	}
	var out struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &out)
	return out.AccessToken
}
