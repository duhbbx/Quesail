package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestSemanticGraphEndpoints(t *testing.T) {
	mockW := &worker.MockClient{
		GraphStatsFn: func(_ context.Context, p worker.GraphStatsRequest) (worker.GraphStatsResponse, error) {
			if p.ProfileID == "" {
				t.Errorf("expected ProfileID to default to assetId")
			}
			return worker.GraphStatsResponse{
				Revision:            7,
				TotalNodes:          12,
				TotalEdges:          9,
				TableCount:          2,
				ViewCount:           1,
				ScriptCount:         3,
				StorageCoveredNodes: 2,
				LookupHits:          15,
			}, nil
		},
		SemanticImpactFn: func(_ context.Context, p worker.SemanticImpactRequest) (worker.SemanticImpactResponse, error) {
			if p.Name != "users" {
				t.Errorf("unexpected target name: %q", p.Name)
			}
			return worker.SemanticImpactResponse{
				GraphRevision:   7,
				TotalAffected:   3,
				ViewCount:       1,
				RoutineCount:    1,
				ScriptCount:     1,
				AffectedNames:   []string{"v_users", "fn_sync", "report.sql"},
				TargetStorage:   worker.SemanticStorageAspectDto{TotalBytes: 4096, EstimatedRows: 100},
			}, nil
		},
		SummarizeEntityFn: func(_ context.Context, p worker.SummarizeEntityRequest) (worker.SummarizeEntityResponse, error) {
			return worker.SummarizeEntityResponse{
				Found:         true,
				GraphRevision: 7,
				Node: worker.SemanticNodeSummaryDto{
					Key:  "p1|users",
					Kind: p.Kind,
					Name: p.Name,
				},
			}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/semantic-graph/stats", token, map[string]any{})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("stats status=%d body=%s", resp.StatusCode, string(raw))
	}
	var stats worker.GraphStatsResponse
	if err := json.Unmarshal(raw, &stats); err != nil {
		t.Fatalf("unmarshal stats: %v", err)
	}
	if stats.ScriptCount != 3 || stats.TableCount != 2 {
		t.Fatalf("unexpected stats: %+v", stats)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/semantic-graph/impact", token, map[string]any{
		"kind": "table",
		"name": "users",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("impact status=%d body=%s", resp.StatusCode, string(raw))
	}
	var impact worker.SemanticImpactResponse
	if err := json.Unmarshal(raw, &impact); err != nil {
		t.Fatalf("unmarshal impact: %v", err)
	}
	if impact.TotalAffected != 3 || impact.ScriptCount != 1 || impact.TargetStorage.TotalBytes != 4096 {
		t.Fatalf("unexpected impact: %+v", impact)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/semantic-graph/summarize", token, map[string]any{
		"kind": "table",
		"name": "users",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("summarize status=%d body=%s", resp.StatusCode, string(raw))
	}
	var sum worker.SummarizeEntityResponse
	if err := json.Unmarshal(raw, &sum); err != nil {
		t.Fatalf("unmarshal summarize: %v", err)
	}
	if !sum.Found || sum.Node.Name != "users" {
		t.Fatalf("unexpected summarize: %+v", sum)
	}
}
