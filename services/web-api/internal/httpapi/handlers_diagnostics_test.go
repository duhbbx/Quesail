package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestDiagnosticsInspectionReportDTO(t *testing.T) {
	mockW := &worker.MockClient{
		HealthInspectFn: func(_ context.Context, p worker.HealthInspectParams) (worker.HealthInspectResult, error) {
			return worker.HealthInspectResult{
				ConnectionID:   p.Profile.ConnectionID,
				ConnectionName: "Demo DB",
				Driver:         p.Profile.Driver,
				Score:          88,
				Summary:        "整体健康状况良好",
				Findings: []worker.InspectionFinding{
					{
						Category:       "performance",
						Severity:       "warning",
						Title:          "存在慢查询",
						Detail:         "平均耗时超过 500ms",
						Recommendation: "补充联合索引",
						MetricValue:    "620ms",
					},
				},
			}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/inspections/"+devAssetID+"/run", adminTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("run inspection failed (%d): %s", resp.StatusCode, string(raw))
	}
	var runOut struct {
		Report struct {
			ID         string                     `json:"id"`
			AssetID    string                     `json:"assetId"`
			AssetName  string                     `json:"assetName"`
			Score      int                        `json:"score"`
			Summary    string                     `json:"summary"`
			SummaryTxt string                     `json:"summaryTxt"`
			Findings   []worker.InspectionFinding `json:"findings"`
		} `json:"report"`
	}
	if err := json.Unmarshal(raw, &runOut); err != nil {
		t.Fatalf("decode run response failed: %v (%s)", err, string(raw))
	}
	if runOut.Report.Findings == nil || len(runOut.Report.Findings) != 1 {
		t.Fatalf("expected top-level findings slice of length 1, got %s", string(raw))
	}
	if runOut.Report.SummaryTxt != "整体健康状况良好" || runOut.Report.AssetName == "" {
		t.Fatalf("expected summaryTxt and assetName populated, got %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/inspections/reports", adminTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("list inspection reports failed (%d): %s", resp.StatusCode, string(raw))
	}
	var listOut struct {
		Items []struct {
			ID         string                     `json:"id"`
			AssetName  string                     `json:"assetName"`
			SummaryTxt string                     `json:"summaryTxt"`
			Findings   []worker.InspectionFinding `json:"findings"`
		} `json:"items"`
	}
	if err := json.Unmarshal(raw, &listOut); err != nil {
		t.Fatalf("decode list response failed: %v (%s)", err, string(raw))
	}
	if len(listOut.Items) == 0 || listOut.Items[0].Findings == nil || len(listOut.Items[0].Findings) != 1 {
		t.Fatalf("expected listed report with top-level findings, got %s", string(raw))
	}
	if listOut.Items[0].SummaryTxt != "整体健康状况良好" || listOut.Items[0].AssetName == "" {
		t.Fatalf("expected listed report summaryTxt and assetName, got %s", string(raw))
	}
}
