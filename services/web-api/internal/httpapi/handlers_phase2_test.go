package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestPhase2SnapshotReleaseDriftAndArchive(t *testing.T) {
	mock := &worker.MockClient{}
	mock.TableDetailFn = func(ctx context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
		return worker.TableDetailResult{
			Exists: true,
			Columns: json.RawMessage(`[{"name":"id","type":"bigint","primaryKey":true},{"name":"status","type":"varchar(32)"}]`),
		}, nil
	}
	mock.QueryFn = func(ctx context.Context, p worker.QueryParams) (worker.QueryResult, error) {
		sqlUpper := strings.ToUpper(strings.TrimSpace(p.SQL))
		if strings.Contains(sqlUpper, "SELECT COUNT(*)") {
			return worker.QueryResult{Columns: []string{"cnt"}, Rows: [][]any{{int64(2)}}}, nil
		}
		if strings.Contains(sqlUpper, "SELECT * FROM") && strings.Contains(sqlUpper, "ORDERS") {
			return worker.QueryResult{
				Columns: []string{"id", "status"},
				Rows:    [][]any{{int64(101), "PENDING"}, {int64(102), "PENDING"}},
			}, nil
		}
		return worker.QueryResult{AffectedRows: 2}, nil
	}
	mock.SchemaFn = func(ctx context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
		if strings.EqualFold(p.Database, "base_db") {
			return worker.SchemaResult{
				Tables: []worker.SchemaTable{
					{
						Schema: "public",
						Name:   "orders",
						Kind:   "table",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint"},
							{Name: "status", Type: "varchar(32)"},
						},
					},
					{
						Schema: "public",
						Name:   "invoices",
						Kind:   "table",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint"},
						},
					},
				},
			}, nil
		}
		return worker.SchemaResult{
			Tables: []worker.SchemaTable{
				{
					Schema: "public",
					Name:   "orders",
					Kind:   "table",
					Columns: []worker.SchemaColumn{
						{Name: "id", Type: "bigint"},
						{Name: "status", Type: "varchar(64)"},
					},
				},
			},
		}, nil
	}

	ts, _, _ := setupTestServerWithMock(t, mock)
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
		"projectKey": "p2-proj", "projectName": "Phase2 Project", "description": "test",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed: %s", string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	mkAsset := func(name, dbName, envTier string) string {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetKind": "database", "assetName": name,
			"driverKey": "postgresql", "host": "127.0.0.1", "port": 5432, "dbName": dbName,
			"username": "postgres", "password": "secret", "envTier": envTier,
		})
		if r.StatusCode != 201 {
			t.Fatalf("create asset %s failed: %s", name, string(b))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(b, &out)
		return out.Asset.ID
	}

	devAssetID := mkAsset("DevPG", "base_db", "dev")
	prodAssetID := mkAsset("ProdPG", "prod_db", "prod")

	// 1. DML Snapshot + Auto Reverse SQL
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "dml_change",
		"projectId":  projOut.Project.ID,
		"assetId":    prodAssetID,
		"title":      "Update orders status",
		"payload": map[string]any{
			"database": "prod_db",
			"schema":   "public",
			"sql":      "UPDATE public.orders SET status = 'PAID' WHERE id IN (101, 102);",
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit dml ticket failed: %s", string(raw))
	}
	var tktOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve", "remark": "ok",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve ticket failed: %d", resp.StatusCode)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/execute", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("execute ticket failed: %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/snapshots", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list snapshots failed: %s", string(raw))
	}
	var snapRes struct {
		Items []db.TicketDMLSnapshot `json:"items"`
	}
	_ = json.Unmarshal(raw, &snapRes)
	if len(snapRes.Items) != 1 || snapRes.Items[0].RowCount != 2 || !strings.Contains(snapRes.Items[0].RollbackSQL, "UPDATE") {
		t.Fatalf("unexpected snapshot output: %+v", snapRes.Items)
	}

	// 2. Multi-Env Release Pipeline
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/releases", boot.AccessToken, map[string]any{
		"title":      "Add idx on orders",
		"ticketKind": "ddl_change",
		"sqlScript":  "CREATE INDEX idx_orders_status ON public.orders(status);",
		"stages": []map[string]any{
			{"stageName": "Dev", "assetId": devAssetID, "database": "base_db", "schema": "public"},
			{"stageName": "Prod", "assetId": prodAssetID, "database": "prod_db", "schema": "public"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create release failed: %s", string(raw))
	}
	var relOut struct {
		Release db.ReleasePipeline `json:"release"`
	}
	_ = json.Unmarshal(raw, &relOut)
	stage0Tkt := relOut.Release.Stages[0].TicketID
	if stage0Tkt == "" {
		t.Fatalf("expected stage 0 ticket to be created")
	}
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+stage0Tkt+"/approve", boot.AccessToken, map[string]any{"decision": "approve"})
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+stage0Tkt+"/execute", boot.AccessToken, map[string]any{})
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/releases/"+relOut.Release.ID+"/advance", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("advance release failed: %s", string(raw))
	}
	_ = json.Unmarshal(raw, &relOut)
	if relOut.Release.CurStage != 1 || relOut.Release.Stages[1].TicketID == "" {
		t.Fatalf("expected release at stage 1 with ticket, got %+v", relOut.Release)
	}

	// 3. Schema Drift Check
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/schema-drifts", boot.AccessToken, map[string]any{
		"name": "Dev vs Prod Orders", "baselineAssetId": devAssetID, "baselineDb": "base_db", "baselineSchema": "public",
		"targetAssetId": prodAssetID, "targetDb": "prod_db", "targetSchema": "public", "enabled": true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save schema drift failed: %s", string(raw))
	}
	var driftOut struct {
		Item db.SchemaDriftCheck `json:"item"`
	}
	_ = json.Unmarshal(raw, &driftOut)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/schema-drifts/"+driftOut.Item.ID+"/run", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("run schema drift failed: %s", string(raw))
	}
	_ = json.Unmarshal(raw, &driftOut)
	if driftOut.Item.LastState != "drifted" || driftOut.Item.LastDriftCount != 2 {
		t.Fatalf("expected 2 drifts (missing_table invoices + column_type_mismatch status), got %+v", driftOut.Item)
	}

	// 4. Data Archive Job (Dry run & live throttled batch)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/data-archives", boot.AccessToken, map[string]any{
		"name": "Archive old orders", "assetId": devAssetID, "databaseName": "base_db", "schemaName": "public",
		"sourceTable": "orders", "targetTable": "orders_archive", "timeColumn": "created_at",
		"retainDays": 90, "batchSize": 500, "sleepMs": 0, "deleteSource": true, "enabled": true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save data archive failed: %s", string(raw))
	}
	var archOut struct {
		Item db.DataArchiveJob `json:"item"`
	}
	_ = json.Unmarshal(raw, &archOut)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/data-archives/"+archOut.Item.ID+"/run", boot.AccessToken, map[string]any{"dryRun": false})
	if resp.StatusCode != 200 {
		t.Fatalf("run data archive failed: %s", string(raw))
	}
	_ = json.Unmarshal(raw, &archOut)
	if archOut.Item.LastState != "succeeded" || archOut.Item.LastArchivedRows != 2 {
		t.Fatalf("expected succeeded archive of 2 rows, got %+v", archOut.Item)
	}
}
