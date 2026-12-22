package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestP0SyncQueryExportAndMigrationParams(t *testing.T) {
	var (
		capturedQuery   worker.QueryParams
		capturedExport  worker.ExportResultParams
		capturedPlan    worker.MigrationPlanParams
		capturedExecute worker.MigrationExecuteParams
	)
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			capturedQuery = p
			return worker.QueryResult{
				Columns:          []string{"v"},
				ColumnTypes:      []string{"integer"},
				Rows:             [][]any{{2}},
				FailedStatements: 1,
				Error:            "第 2 条语句失败：no such table",
				ResultSets: []worker.QueryResultSet{
					{Columns: []string{"v"}, Rows: [][]any{{1}}},
					{Error: "no such table"},
					{Columns: []string{"v"}, Rows: [][]any{{2}}},
				},
			}, nil
		},
		ExportResultFn: func(_ context.Context, p worker.ExportResultParams) (worker.ExportResultResult, error) {
			capturedExport = p
			return worker.ExportResultResult{
				Content:  "UEsDBAo=",
				Encoding: "base64",
				MimeType: "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
				RowCount: int64(len(p.Rows)),
			}, nil
		},
		MigrationHooks: worker.MockMigrationHooks{
			MigrationPlanFn: func(_ context.Context, p worker.MigrationPlanParams) (worker.MigrationPlanResult, error) {
				capturedPlan = p
				return worker.MigrationPlanResult{TaskID: "plan-1"}, nil
			},
			MigrationExecuteFn: func(_ context.Context, p worker.MigrationExecuteParams) (worker.MigrationExecuteResult, error) {
				capturedExecute = p
				return worker.MigrationExecuteResult{DryRun: p.DryRun, GeneratedSQL: "-- ok"}, nil
			},
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, tgtID := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// 1. continueOnError forwarding & failedStatements response
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/query", token, map[string]any{
		"sql":             "SELECT 1; SELECT * FROM missing; SELECT 2;",
		"continueOnError": true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("workbench query failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !capturedQuery.ContinueOnError {
		t.Fatalf("expected ContinueOnError=true, got false")
	}
	var qOut struct {
		Result worker.QueryResult `json:"result"`
	}
	if err := json.Unmarshal(raw, &qOut); err != nil {
		t.Fatalf("decode query response: %v", err)
	}
	if qOut.Result.FailedStatements != 1 || qOut.Result.Error == "" || len(qOut.Result.ResultSets) != 3 {
		t.Fatalf("unexpected query result payload: %+v", qOut.Result)
	}

	// 2. export-result sheetName / xlsxHeaderMode / columnComments forwarding
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/export-result", token, map[string]any{
		"format":    "xlsx",
		"sheetName": "Orders",
		"columns":   []string{"id", "name"},
		"rows":      [][]any{{1, "Alice"}},
		"options": map[string]any{
			"xlsxHeaderMode":            "two_row",
			"columnComments":            []string{"主键", "名称"},
			"escapeSpreadsheetFormulas": true,
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("export-result failed (%d): %s", resp.StatusCode, string(raw))
	}
	if capturedExport.SheetName != "Orders" ||
		capturedExport.Options.XlsxHeaderMode != "two_row" ||
		len(capturedExport.Options.ColumnComments) != 2 ||
		capturedExport.Options.ColumnComments[0] != "主键" ||
		!capturedExport.Options.EscapeSpreadsheetFormula {
		t.Fatalf("unexpected captured export params: %+v", capturedExport)
	}

	// 3. migration plan & execute emulateSequencesWithTable forwarding
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/plan", token, map[string]any{
		"sourceAssetId":             srcID,
		"targetAssetId":             tgtID,
		"sourceSchemas":             []string{"APP"},
		"targetSchema":              "public",
		"emulateSequencesWithTable": true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("migration plan failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !capturedPlan.EmulateSequencesWithTable {
		t.Fatalf("expected MigrationPlanParams.EmulateSequencesWithTable=true")
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/execute", token, map[string]any{
		"sourceAssetId":             srcID,
		"targetAssetId":             tgtID,
		"sourceSchemas":             []string{"APP"},
		"targetSchema":              "public",
		"dryRun":                    true,
		"emulateSequencesWithTable": true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("migration execute failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !capturedExecute.EmulateSequencesWithTable {
		t.Fatalf("expected MigrationExecuteParams.EmulateSequencesWithTable=true")
	}
}
