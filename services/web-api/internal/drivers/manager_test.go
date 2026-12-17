package drivers

import (
	"os"
	"path/filepath"
	"testing"
)

func TestWorkerBinaryDriverInspection(t *testing.T) {
	t.Setenv("PATH", t.TempDir())
	driversDir := t.TempDir()

	// Without quesail-mongo-worker present, mongodb must report missing_worker rather than ready.
	info := InspectDriverForAsset(driversDir, "database", "mongodb")
	if info.HasDriver || info.Status != "missing_worker" {
		t.Fatalf("expected mongodb to report missing_worker when binary is absent, got %+v", info)
	}

	// Place a mock executable under driversDir/workers/quesail-mongo-worker -> should become ready.
	workersDir := filepath.Join(driversDir, "workers")
	if err := os.MkdirAll(workersDir, 0o755); err != nil {
		t.Fatalf("mkdir workers: %v", err)
	}
	mockBin := filepath.Join(workersDir, "quesail-mongo-worker")
	if err := os.WriteFile(mockBin, []byte("#!/bin/sh\nexit 0\n"), 0o755); err != nil {
		t.Fatalf("write mock worker: %v", err)
	}

	infoReady := InspectDriverForAsset(driversDir, "database", "mongodb")
	if !infoReady.HasDriver || infoReady.Status != "ready" || infoReady.JarName != "quesail-mongo-worker" {
		t.Fatalf("expected mongodb ready after placing worker binary, got %+v", infoReady)
	}
}
