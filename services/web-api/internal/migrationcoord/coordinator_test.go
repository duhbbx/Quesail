package migrationcoord

import (
	"testing"
	"time"
)

func TestCoordinatorClaimZoneAffinityAndComplete(t *testing.T) {
	c := NewCoordinator()
	_, err := c.CreateJob(CreateJobRequest{
		JobID:            "job-1",
		AvailabilityMode: ModeOfflineFast,
		Shards: []ShardSpec{
			{ChunkID: "c0", TableKey: "t1", ShardIndex: 0, ZoneHint: "zone-a", EstimatedRows: 1000},
			{ChunkID: "c1", TableKey: "t1", ShardIndex: 1, ZoneHint: "zone-b", EstimatedRows: 1000},
		},
	})
	if err != nil {
		t.Fatalf("CreateJob: %v", err)
	}
	claimed, err := c.ClaimShard(ClaimRequest{JobID: "job-1", WorkerID: "w-b", ZoneID: "zone-b", LeaseSec: 30})
	if err != nil || claimed == nil {
		t.Fatalf("ClaimShard failed: %v, %+v", err, claimed)
	}
	if claimed.ChunkID != "c1" {
		t.Fatalf("expected zone-b shard c1, got %s", claimed.ChunkID)
	}
	job, err := c.Report(ReportRequest{
		JobID: "job-1", ChunkID: "c1", WorkerID: "w-b", Outcome: "completed", MigratedRows: 1000,
	})
	if err != nil {
		t.Fatalf("Report completed: %v", err)
	}
	if job.CompletedShards != 1 || job.PendingShards != 1 {
		t.Fatalf("unexpected counters: %+v", job)
	}
}

func TestCoordinatorLeaseExpirationAndAdaptiveSplit(t *testing.T) {
	base := time.Date(2027, 1, 2, 8, 0, 0, 0, time.UTC)
	now := base
	c := NewCoordinator()
	c.SetClock(func() time.Time { return now })

	_, err := c.CreateJob(CreateJobRequest{
		JobID:            "job-split",
		AvailabilityMode: ModeOfflineFast,
		Shards: []ShardSpec{
			{ChunkID: "s0", TableKey: "orders", ShardIndex: 0, RangeLo: "0", RangeHi: "1000000", EstimatedRows: 1000000},
		},
	})
	if err != nil {
		t.Fatalf("CreateJob: %v", err)
	}
	claimed, _ := c.ClaimShard(ClaimRequest{JobID: "job-split", WorkerID: "w-1", LeaseSec: 10})
	if claimed == nil || claimed.ChunkID != "s0" {
		t.Fatalf("expected s0, got %+v", claimed)
	}
	now = now.Add(15 * time.Second)
	reclaimed, err := c.ReclaimExpiredLeases("job-split")
	if err != nil || reclaimed != 1 {
		t.Fatalf("expected 1 reclaimed lease, got %d (err=%v)", reclaimed, err)
	}
	claimed2, _ := c.ClaimShard(ClaimRequest{JobID: "job-split", WorkerID: "w-2", LeaseSec: 30})
	if claimed2 == nil || claimed2.ChunkID != "s0" {
		t.Fatalf("expected s0 re-claimed by w-2, got %+v", claimed2)
	}
	job, err := c.Report(ReportRequest{
		JobID:    "job-split",
		ChunkID:  "s0",
		WorkerID: "w-2",
		Outcome:  "split",
		SplitLeft: &ShardSpec{
			ChunkID: "s0L", TableKey: "orders", ShardIndex: 0, RangeLo: "0", RangeHi: "500000", EstimatedRows: 500000,
		},
		SplitRight: &ShardSpec{
			ChunkID: "s0R", TableKey: "orders", ShardIndex: 1, RangeLo: "500000", RangeHi: "1000000", EstimatedRows: 500000,
		},
	})
	if err != nil {
		t.Fatalf("Report split: %v", err)
	}
	if job.TotalShards != 2 || job.PendingShards != 2 {
		t.Fatalf("expected 2 pending child shards, got %+v", job)
	}
}

func TestCoordinatorOnlineCutoverFlow(t *testing.T) {
	c := NewCoordinator()
	_, err := c.CreateJob(CreateJobRequest{
		JobID:            "job-cdc",
		AvailabilityMode: ModeOnlineCdcCutover,
		Shards: []ShardSpec{
			{ChunkID: "c0", TableKey: "users", ShardIndex: 0, EstimatedRows: 500},
		},
	})
	if err != nil {
		t.Fatalf("CreateJob: %v", err)
	}
	_, _ = c.ClaimShard(ClaimRequest{JobID: "job-cdc", WorkerID: "w-1", LeaseSec: 60})
	job, err := c.Report(ReportRequest{
		JobID:        "job-cdc",
		ChunkID:      "c0",
		WorkerID:     "w-1",
		Outcome:      "completed",
		MigratedRows: 500,
		LagMetrics:   &CdcLagMetrics{LagMs: 800, EventsPerSecond: 1200},
	})
	if err != nil {
		t.Fatalf("Report: %v", err)
	}
	if job.CutoverState != CutoverCatchingUp && job.CutoverState != CutoverReady {
		t.Fatalf("expected catching_up/ready, got %s", job.CutoverState)
	}
	if _, err := c.TriggerCutover("job-cdc"); err != nil {
		t.Fatalf("TriggerCutover: %v", err)
	}
	job, err = c.AdvanceCutover("job-cdc", CutoverComplete)
	if err != nil || job.Status != "completed" {
		t.Fatalf("AdvanceCutover failed: %+v, err=%v", job, err)
	}
}
