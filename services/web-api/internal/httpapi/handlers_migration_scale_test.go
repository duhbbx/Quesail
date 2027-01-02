package httpapi

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/migrationcoord"
)

func TestDistributedMigrationHandlersLifecycle(t *testing.T) {
	srv := &Server{migCoord: migrationcoord.NewCoordinator()}

	createBody, _ := json.Marshal(migrationcoord.CreateJobRequest{
		JobID:            "dist-1",
		AvailabilityMode: migrationcoord.ModeOnlineCdcCutover,
		Shards: []migrationcoord.ShardSpec{
			{ChunkID: "c0", TableKey: "orders", ShardIndex: 0, EstimatedRows: 1000},
		},
	})
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodPost, "/api/v1/migrations/distributed/jobs", bytes.NewReader(createBody))
	srv.handleCreateDistributedMigrationJob(rec, req)
	if rec.Code != http.StatusCreated {
		t.Fatalf("expected 201, got %d: %s", rec.Code, rec.Body.String())
	}

	claimBody, _ := json.Marshal(migrationcoord.ClaimRequest{JobID: "dist-1", WorkerID: "edge-1", LeaseSec: 30})
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/v1/migrations/distributed/workers/claim", bytes.NewReader(claimBody))
	srv.handleClaimDistributedMigrationShard(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("claim expected 200, got %d: %s", rec.Code, rec.Body.String())
	}

	reportBody, _ := json.Marshal(migrationcoord.ReportRequest{
		JobID:        "dist-1",
		ChunkID:      "c0",
		WorkerID:     "edge-1",
		Outcome:      "completed",
		MigratedRows: 1000,
		LagMetrics:   &migrationcoord.CdcLagMetrics{LagMs: 500, EventsPerSecond: 800},
	})
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/v1/migrations/distributed/workers/report", bytes.NewReader(reportBody))
	srv.handleReportDistributedMigrationShard(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("report expected 200, got %d: %s", rec.Code, rec.Body.String())
	}

	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/v1/migrations/distributed/jobs/dist-1/cutover", nil)
	req.SetPathValue("jobId", "dist-1")
	srv.handleTriggerDistributedMigrationCutover(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("cutover expected 200, got %d: %s", rec.Code, rec.Body.String())
	}
}
