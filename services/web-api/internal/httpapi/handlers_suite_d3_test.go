package httpapi

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/guac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestSuiteAndDPhase3EndToEnd(t *testing.T) {
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"appdb"},
				Schemas:   []string{"public"},
				Tables: []worker.SchemaTable{
					{
						Schema: "public",
						Name:   "orders",
						Kind:   "table",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint", PrimaryKey: true},
							{Name: "region", Type: "varchar(32)"},
							{Name: "total", Type: "numeric"},
						},
					},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if strings.Contains(p.SQL, "orders") {
				return worker.QueryResult{
					Columns: []string{"region", "total"},
					Rows:    [][]any{{"cn-east", 120}, {"us-west", 85}},
				}, nil
			}
			return worker.QueryResult{Columns: []string{"ok"}, Rows: [][]any{{1}}}, nil
		},
	}

	// Start mock guacd TCP server & mock HashiCorp Vault server
	guacLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock guacd: %v", err)
	}
	defer guacLn.Close()
	go func() {
		for {
			c, aErr := guacLn.Accept()
			if aErr != nil {
				return
			}
			go func(conn net.Conn) {
				defer conn.Close()
				br := bufio.NewReader(conn)
				_, _ = guac.ReadInstruction(br)
				_, _ = io.WriteString(conn, guac.EncodeInstruction("args", "hostname", "port", "username", "password"))
				for {
					instr, rErr := guac.ReadInstruction(br)
					if rErr != nil {
						return
					}
					if len(instr) > 0 && instr[0] == "connect" {
						_, _ = io.WriteString(conn, guac.EncodeInstruction("ready", "$g1"))
						_, _ = io.WriteString(conn, guac.EncodeInstruction("sync", "1"))
					}
				}
			}(c)
		}
	}()

	var vaultMu sync.Mutex
	vaultStore := map[string]map[string]any{}
	vaultSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/v1/sys/health" {
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"initialized":true,"sealed":false}`))
			return
		}
		if r.Header.Get("X-Vault-Token") != "hvs.suite-token" {
			w.WriteHeader(http.StatusForbidden)
			return
		}
		if r.Method == http.MethodPost {
			var body struct {
				Data map[string]any `json:"data"`
			}
			_ = json.NewDecoder(r.Body).Decode(&body)
			vaultMu.Lock()
			vaultStore[r.URL.Path] = body.Data
			vaultMu.Unlock()
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"data":{"version":1}}`))
			return
		}
		vaultMu.Lock()
		d := vaultStore[r.URL.Path]
		vaultMu.Unlock()
		_ = json.NewEncoder(w).Encode(map[string]any{"data": map[string]any{"data": d}})
	}))
	defer vaultSrv.Close()

	ts, srv, _ := setupSuiteServer(t, mockW)
	srv.cfg.GuacdAddr = guacLn.Addr().String()
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "d3_admin", "displayName": "D3 Admin", "email": "d3@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Create SQL asset & RDP bastion asset
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": "proj-default", "assetName": "d3-pg-prod", "assetKind": "database", "driverKey": "postgresql",
		"envTier": "prod", "host": "10.0.2.5", "port": 5432, "dbName": "appdb", "username": "postgres", "password": "pg-secret-password",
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
		"projectId": "proj-default", "assetName": "win-bastion-01", "assetKind": "rdp", "driverKey": "rdp",
		"envTier": "prod", "host": "10.0.2.50", "port": 3389, "username": "Administrator", "password": "rdp-secret-password",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create rdp asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var rdpAssetWrap struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &rdpAssetWrap)
	rdpAsset := rdpAssetWrap.Asset

	// 1. Steganographic Watermark Streaming Export + Decode
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgAsset.ID+"/exports", boot.AccessToken, map[string]any{
		"database": "appdb",
		"format":   "csv",
		"sql":      "SELECT region, total FROM orders",
		"maxRows":  100,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create export failed (%d): %s", resp.StatusCode, string(raw))
	}
	var expWrap struct {
		Job db.ExportJob `json:"job"`
	}
	_ = json.Unmarshal(raw, &expWrap)

	var downloaded []byte
	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) {
		dlReq, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/workbench/exports/"+expWrap.Job.ID+"/download", nil)
		dlReq.Header.Set("Authorization", "Bearer "+boot.AccessToken)
		dlResp, dErr := client.Do(dlReq)
		if dErr == nil {
			b, _ := io.ReadAll(dlResp.Body)
			_ = dlResp.Body.Close()
			if dlResp.StatusCode == 200 {
				downloaded = b
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
	}
	if len(downloaded) == 0 {
		t.Fatalf("export file download timed out")
	}
	_ = os.Setenv("QUESAIL_TEST_DL", "")

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/exports/decode-watermark", boot.AccessToken, map[string]any{
		"text": string(downloaded),
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"verified":true`) || !strings.Contains(string(raw), `"n":"d3_admin"`) {
		t.Fatalf("decode export watermark failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Parameterized Mini BI Reports + Share Link
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/reports", boot.AccessToken, map[string]any{
		"reportName":   "区域订单汇总",
		"assetId":      pgAsset.ID,
		"databaseName": "appdb",
		"sqlText":      "SELECT region, total FROM orders WHERE region = {{region}}",
		"chartKind":    "bar",
		"isShared":     true,
		"params":       []map[string]any{{"name": "region", "kind": "text", "defaultValue": "cn-east"}},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save bi report failed (%d): %s", resp.StatusCode, string(raw))
	}
	var repWrap struct {
		Item db.BIReport `json:"item"`
	}
	_ = json.Unmarshal(raw, &repWrap)
	if repWrap.Item.ShareToken == "" {
		t.Fatalf("expected shareToken on shared BI report")
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/reports/"+repWrap.Item.ID+"/run", boot.AccessToken, map[string]any{
		"params": map[string]any{"region": "us-west"},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "WHERE region = 'us-west'") {
		t.Fatalf("run BI report failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/reports/shared/"+repWrap.Item.ShareToken, boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "区域订单汇总") {
		t.Fatalf("get shared BI report failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 3. Guacamole RDP/VNC Status & WebSocket Mock Relay
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/guac/status", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"reachable":true`) {
		t.Fatalf("guac status check failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/ws-ticket", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("ws ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var wst struct {
		Ticket string `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &wst)

	wsURL := "ws" + strings.TrimPrefix(ts.URL, "http") + "/api/v1/guac/" + rdpAsset.ID + "/ws?ticket=" + url.QueryEscape(wst.Ticket)
	wsConn, _, wErr := websocket.DefaultDialer.Dial(wsURL, nil)
	if wErr != nil {
		t.Fatalf("guac ws dial failed: %v", wErr)
	}
	_, msgBytes, _ := wsConn.ReadMessage()
	if !strings.Contains(string(msgBytes), "ready") {
		t.Fatalf("expected ready instruction over guac ws, got %q", string(msgBytes))
	}
	_ = wsConn.Close()
	time.Sleep(50 * time.Millisecond)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/guac/sessions", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "win-bastion-01") {
		t.Fatalf("guac sessions history check failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 4. Backup Recovery Drill Plan + Sandbox Verification
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/backup-drills/plans", boot.AccessToken, map[string]any{
		"planName":        "核心订单库每日恢复演练",
		"sourceAssetId":   pgAsset.ID,
		"sourceDb":        "appdb",
		"minExpectedRows": 1,
		"intervalHours":   24,
		"enabled":         true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save drill plan failed (%d): %s", resp.StatusCode, string(raw))
	}
	var planWrap struct {
		Item db.BackupDrillPlan `json:"item"`
	}
	_ = json.Unmarshal(raw, &planWrap)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/backup-drills/plans/"+planWrap.Item.ID+"/run-now", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"runState":"passed"`) {
		t.Fatalf("run backup drill failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. External Vault KMS Config + Health + Asset Sync
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/security/kms", boot.AccessToken, map[string]any{
		"enabled":          true,
		"addr":             vaultSrv.URL,
		"mountPath":        "secret",
		"pathPrefix":       "quesail/assets",
		"token":            "hvs.suite-token",
		"syncPamRotations": true,
	})
	if resp.StatusCode != 200 || strings.Contains(string(raw), "hvs.suite-token") || !strings.Contains(string(raw), `"tokenSet":true`) {
		t.Fatalf("save kms config failed or leaked token (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/security/kms/test", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"ok":true`) {
		t.Fatalf("test kms failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/security/kms/sync-asset/"+pgAsset.ID, boot.AccessToken, map[string]any{
		"direction": "push",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"synced":true`) {
		t.Fatalf("push asset secret to Vault failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 6. Terraform HCL Export (zero plaintext secrets!)
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/iac/terraform/export", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `resource \"quesail_asset\"`) {
		t.Fatalf("terraform export failed (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "pg-secret-password") || strings.Contains(string(raw), "rdp-secret-password") {
		t.Fatalf("terraform HCL export must NEVER contain plaintext asset passwords!")
	}
}
