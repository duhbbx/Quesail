package httpapi

import (
	"encoding/json"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestQueryProfileAndDriftEndpoints(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, &worker.MockClient{})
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

	// Unauthenticated must be rejected
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/query/profile", "", map[string]any{
		"columns": []string{"a"}, "rows": [][]any{{1}},
	})
	if resp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected 401 without token, got %d", resp.StatusCode)
	}

	// Profile endpoint with numeric outliers, dirty whitespace, empty/null mix, constant, all_null
	profileReq := map[string]any{
		"title":       "orders_sample",
		"columns":     []string{"amount", "status", "note", "empty_col"},
		"columnTypes": []string{"numeric", "text", "text", "text"},
		"rows": [][]any{
			{10, "paid", "ok", nil},
			{12, "paid", " ok ", nil},
			{11, "paid", "", nil},
			{13, "paid", "   ", nil},
			{12, "paid", nil, nil},
			{11, "paid", "done", nil},
			{12, "paid", "done", nil},
			{1000, "paid", "done", nil},
		},
		"topLimit":      5,
		"histogramBins": 8,
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/query/profile", boot.AccessToken, profileReq)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("profile failed (%d): %s", resp.StatusCode, string(raw))
	}
	var report DatasetProfileReportDTO
	if err := json.Unmarshal(raw, &report); err != nil {
		t.Fatalf("decode profile: %v", err)
	}
	if report.SampledRows != 8 || report.ColumnCount != 4 {
		t.Fatalf("unexpected report counts: %+v", report)
	}
	if !strings.Contains(report.Markdown, "orders_sample") || !strings.Contains(report.CSV, "amount") {
		t.Fatalf("expected markdown & csv summaries")
	}

	// Check amount has outlier flag
	hasOutlier := false
	for _, f := range report.Columns[0].QualityFlags {
		if f.Code == "outliers" {
			hasOutlier = true
		}
	}
	if !hasOutlier {
		t.Fatalf("expected outliers alert on amount, got %+v", report.Columns[0].QualityFlags)
	}

	// Check status has constant flag
	hasConst := false
	for _, f := range report.Columns[1].QualityFlags {
		if f.Code == "constant" {
			hasConst = true
		}
	}
	if !hasConst {
		t.Fatalf("expected constant alert on status, got %+v", report.Columns[1].QualityFlags)
	}

	// Check note has empty_null_mix & dirty_whitespace
	hasMix, hasSpace := false, false
	for _, f := range report.Columns[2].QualityFlags {
		if f.Code == "empty_null_mix" {
			hasMix = true
		}
		if f.Code == "dirty_whitespace" {
			hasSpace = true
		}
	}
	if !hasMix || !hasSpace {
		t.Fatalf("expected empty_null_mix and dirty_whitespace on note, got %+v", report.Columns[2].QualityFlags)
	}

	// Check empty_col has all_null critical flag
	if report.Columns[3].InferredKind != "all_null" || report.Columns[3].MaxSeverity != "critical" {
		t.Fatalf("expected all_null critical on empty_col, got %+v", report.Columns[3])
	}

	// Profile diff endpoint
	diffReq := map[string]any{
		"left": map[string]any{
			"title":   "yesterday",
			"columns": []string{"amount", "status", "legacy"},
			"rows": [][]any{
				{10, "paid", "x"},
				{12, "paid", "x"},
				{11, "pending", "x"},
			},
		},
		"right": map[string]any{
			"title":   "today",
			"columns": []string{"amount", "status", "extra"},
			"rows": [][]any{
				{50, "failed", "y"},
				{60, "failed", nil},
				{55, "failed", "y"},
			},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/query/profile-diff", boot.AccessToken, diffReq)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("profile-diff failed (%d): %s", resp.StatusCode, string(raw))
	}
	var diff DatasetProfileDiffDTO
	if err := json.Unmarshal(raw, &diff); err != nil {
		t.Fatalf("decode profile-diff: %v", err)
	}
	if diff.AddedCount != 1 || diff.RemovedCount != 1 || diff.DriftedCount < 1 {
		t.Fatalf("unexpected diff counts: %+v", diff)
	}
	if !strings.Contains(diff.Markdown, "数据") {
		t.Fatalf("expected markdown diff report")
	}
}
