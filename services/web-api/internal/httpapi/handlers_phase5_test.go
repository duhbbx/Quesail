package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestPhase5DistLockHaStatusAndMetrics(t *testing.T) {
	ts, store, _ := setupTestServerWithMock(t, &worker.MockClient{})
	client := ts.Client()
	ctx := context.Background()

	// 1. Distributed lease lock contention & expiry behavior
	okA, err := store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", "node-a", 5000)
	if err != nil || !okA {
		t.Fatalf("expected node-a to acquire lock, ok=%v err=%v", okA, err)
	}
	okB, err := store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", "node-b", 5000)
	if err != nil || okB {
		t.Fatalf("expected node-b rejected while node-a holds lease, ok=%v err=%v", okB, err)
	}
	okARenew, err := store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", "node-a", 5000)
	if err != nil || !okARenew {
		t.Fatalf("expected node-a to renew own lock, ok=%v err=%v", okARenew, err)
	}
	if err := store.ReleaseDistLock(ctx, "scheduler:ticket_exec", "node-a"); err != nil {
		t.Fatalf("release lock failed: %v", err)
	}
	okBAfterRelease, err := store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", "node-b", 50)
	if err != nil || !okBAfterRelease {
		t.Fatalf("expected node-b to acquire after release, ok=%v err=%v", okBAfterRelease, err)
	}
	time.Sleep(80 * time.Millisecond)
	okATakeover, err := store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", "node-a", 5000)
	if err != nil || !okATakeover {
		t.Fatalf("expected node-a to take over expired lock, ok=%v err=%v", okATakeover, err)
	}

	// 2. Bootstrap & query /api/v1/system/ha-status
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("bootstrap failed: %d %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/system/ha-status", boot.AccessToken, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("ha-status failed: %d %s", resp.StatusCode, string(raw))
	}
	var haOut struct {
		NodeID         string `json:"nodeId"`
		DBDriver       string `json:"dbDriver"`
		Goroutines     int    `json:"goroutines"`
		DistLocks      []any  `json:"distLocks"`
	}
	_ = json.Unmarshal(raw, &haOut)
	if haOut.NodeID == "" || haOut.DBDriver == "" || haOut.Goroutines <= 0 || len(haOut.DistLocks) == 0 {
		t.Fatalf("unexpected ha-status output: %+v", haOut)
	}

	// 3. Check /metrics contains new Phase 5 metrics
	resp, metricsBody := doJSON(t, client, http.MethodGet, ts.URL+"/metrics", "", nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("/metrics failed: %d", resp.StatusCode)
	}
	mStr := string(metricsBody)
	if !strings.Contains(mStr, "quesail_events_subscribers") || !strings.Contains(mStr, "quesail_cluster_active_locks") {
		t.Fatalf("missing Phase 5 Prometheus metrics in:\n%s", mStr)
	}
}
