package migrationcoord

import (
	"errors"
	"sort"
	"sync"
	"time"
)

var (
	// ErrJobNotFound is returned when a jobId is unknown.
	ErrJobNotFound = errors.New("distributed migration job not found")
	// ErrShardNotFound is returned when a chunkId is unknown for a job.
	ErrShardNotFound = errors.New("migration shard not found")
	// ErrInvalidTransition is returned for disallowed cutover state transitions.
	ErrInvalidTransition = errors.New("invalid cutover state transition")
)

type jobEntry struct {
	job    DistributedJob
	shards map[string]*ShardSpec
	order  []string
}

// Coordinator manages distributed migration jobs, shard leases, heartbeats,
// adaptive splits, expired lease recovery, and cutover state transitions.
type Coordinator struct {
	mu      sync.Mutex
	jobs    map[string]*jobEntry
	workers map[string]*WorkerInfo
	nowFn   func() time.Time
}

// NewCoordinator constructs an in-memory thread-safe distributed coordinator.
func NewCoordinator() *Coordinator {
	return &Coordinator{
		jobs:    make(map[string]*jobEntry),
		workers: make(map[string]*WorkerInfo),
		nowFn:   time.Now,
	}
}

// SetClock overrides the clock used for lease calculations (useful for tests).
func (c *Coordinator) SetClock(fn func() time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if fn != nil {
		c.nowFn = fn
	}
}

// CreateJob registers a distributed migration job and its initial shards.
func (c *Coordinator) CreateJob(req CreateJobRequest) (DistributedJob, error) {
	if req.JobID == "" {
		return DistributedJob{}, errors.New("jobId is required")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	now := c.nowFn().UTC()
	mode := req.AvailabilityMode
	if mode == "" {
		mode = ModeOfflineFast
	}
	topo := req.ExecutionTopology
	if topo == "" {
		topo = TopologyDistributedCluster
	}
	entry := &jobEntry{
		job: DistributedJob{
			JobID:             req.JobID,
			SourceProfileID:   req.SourceProfileID,
			TargetProfileID:   req.TargetProfileID,
			AvailabilityMode:  mode,
			ExecutionTopology: topo,
			SnapshotToken:     req.SnapshotToken,
			CutoverState:      CutoverFullLoad,
			ObjectStage:       req.ObjectStage,
			Status:            "running",
			CreatedAt:         now,
			UpdatedAt:         now,
		},
		shards: make(map[string]*ShardSpec, len(req.Shards)),
		order:  make([]string, 0, len(req.Shards)),
	}
	for _, s := range req.Shards {
		if s.ChunkID == "" {
			continue
		}
		cp := s
		cp.State = ShardPending
		if cp.MaxRetries <= 0 {
			cp.MaxRetries = 3
		}
		cp.UpdatedAt = now
		if _, dup := entry.shards[cp.ChunkID]; !dup {
			entry.order = append(entry.order, cp.ChunkID)
		}
		entry.shards[cp.ChunkID] = &cp
	}
	c.recomputeCountersLocked(entry, now)
	c.jobs[req.JobID] = entry
	return entry.job, nil
}

// RegisterWorker updates or creates a worker registration record.
func (c *Coordinator) RegisterWorker(workerID, zoneID string, capacity int) WorkerInfo {
	c.mu.Lock()
	defer c.mu.Unlock()
	now := c.nowFn().UTC()
	if capacity <= 0 {
		capacity = 4
	}
	w, ok := c.workers[workerID]
	if !ok {
		w = &WorkerInfo{WorkerID: workerID}
		c.workers[workerID] = w
	}
	w.ZoneID = zoneID
	w.Capacity = capacity
	w.LastHeartbeat = now
	return *w
}

// ClaimShard assigns the next available shard using zone-affinity preference.
func (c *Coordinator) ClaimShard(req ClaimRequest) (*ShardSpec, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[req.JobID]
	if !ok {
		return nil, ErrJobNotFound
	}
	now := c.nowFn().UTC()
	c.reclaimExpiredLocked(entry, now)

	capVal := req.Capacity
	if capVal <= 0 {
		capVal = 4
	}
	w, exists := c.workers[req.WorkerID]
	if !exists {
		w = &WorkerInfo{WorkerID: req.WorkerID, ZoneID: req.ZoneID, Capacity: capVal}
		c.workers[req.WorkerID] = w
	}
	w.LastHeartbeat = now
	if req.ZoneID != "" {
		w.ZoneID = req.ZoneID
	}

	leaseSec := req.LeaseSec
	if leaseSec <= 0 {
		leaseSec = 60
	}

	var best *ShardSpec
	var fallback *ShardSpec
	for _, id := range entry.order {
		s := entry.shards[id]
		if s == nil || s.State != ShardPending {
			continue
		}
		if req.ZoneID != "" && s.ZoneHint == req.ZoneID {
			best = s
			break
		}
		if fallback == nil {
			fallback = s
		}
	}
	chosen := best
	if chosen == nil {
		chosen = fallback
	}
	if chosen == nil {
		return nil, nil
	}
	chosen.State = ShardClaimed
	chosen.WorkerID = req.WorkerID
	chosen.LeaseUntil = now.Add(time.Duration(leaseSec) * time.Second)
	chosen.UpdatedAt = now
	w.ActiveShards++
	c.recomputeCountersLocked(entry, now)
	cp := *chosen
	return &cp, nil
}

// Report handles progress, completion, failure retry, lease renewal, or adaptive split.
func (c *Coordinator) Report(req ReportRequest) (DistributedJob, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[req.JobID]
	if !ok {
		return DistributedJob{}, ErrJobNotFound
	}
	now := c.nowFn().UTC()
	if req.LagMetrics != nil {
		entry.job.LagMetrics = *req.LagMetrics
		if entry.job.CutoverState == CutoverCatchingUp && req.LagMetrics.LagMs <= 2000 {
			entry.job.CutoverState = CutoverReady
		}
	}
	s, ok := entry.shards[req.ChunkID]
	if !ok {
		return DistributedJob{}, ErrShardNotFound
	}

	leaseSec := req.LeaseSec
	if leaseSec <= 0 {
		leaseSec = 60
	}
	switch req.Outcome {
	case "renew":
		if s.State == ShardClaimed && s.WorkerID == req.WorkerID {
			s.LeaseUntil = now.Add(time.Duration(leaseSec) * time.Second)
		}
	case "progress":
		if req.MigratedRows > s.MigratedRows {
			s.MigratedRows = req.MigratedRows
		}
		s.LeaseUntil = now.Add(time.Duration(leaseSec) * time.Second)
	case "completed":
		s.State = ShardCompleted
		s.MigratedRows = req.MigratedRows
		s.SrcDigest = req.SrcDigest
		s.DstDigest = req.DstDigest
		s.LeaseUntil = time.Time{}
		s.LastError = ""
		c.decrementWorkerActiveLocked(s.WorkerID)
	case "failed":
		s.Retries++
		s.LastError = req.ErrorMsg
		s.LeaseUntil = time.Time{}
		c.decrementWorkerActiveLocked(s.WorkerID)
		if s.Retries < s.MaxRetries {
			s.State = ShardPending
			s.WorkerID = ""
		} else {
			s.State = ShardFailed
		}
	case "split":
		if req.SplitLeft == nil || req.SplitRight == nil || req.SplitLeft.ChunkID == "" || req.SplitRight.ChunkID == "" {
			return DistributedJob{}, errors.New("splitLeft and splitRight with chunkIds are required")
		}
		c.decrementWorkerActiveLocked(s.WorkerID)
		s.State = ShardSplit
		s.LeaseUntil = time.Time{}
		for _, child := range []*ShardSpec{req.SplitLeft, req.SplitRight} {
			cp := *child
			cp.State = ShardPending
			cp.WorkerID = ""
			if cp.MaxRetries <= 0 {
				cp.MaxRetries = s.MaxRetries
			}
			cp.UpdatedAt = now
			if _, exists := entry.shards[cp.ChunkID]; !exists {
				entry.order = append(entry.order, cp.ChunkID)
			}
			entry.shards[cp.ChunkID] = &cp
		}
	default:
		return DistributedJob{}, errors.New("unsupported report outcome: " + req.Outcome)
	}
	s.UpdatedAt = now
	c.recomputeCountersLocked(entry, now)
	return entry.job, nil
}

// ReclaimExpiredLeases re-queues shards whose owning worker lease has expired.
func (c *Coordinator) ReclaimExpiredLeases(jobID string) (int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[jobID]
	if !ok {
		return 0, ErrJobNotFound
	}
	now := c.nowFn().UTC()
	reclaimed := c.reclaimExpiredLocked(entry, now)
	c.recomputeCountersLocked(entry, now)
	return reclaimed, nil
}

// TriggerCutover initiates the online zero-downtime cutover state transition.
func (c *Coordinator) TriggerCutover(jobID string) (DistributedJob, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[jobID]
	if !ok {
		return DistributedJob{}, ErrJobNotFound
	}
	if entry.job.AvailabilityMode != ModeOnlineCdcCutover {
		return DistributedJob{}, ErrInvalidTransition
	}
	if entry.job.CutoverState != CutoverReady && entry.job.CutoverState != CutoverCatchingUp {
		return DistributedJob{}, ErrInvalidTransition
	}
	entry.job.CutoverState = CutoverDraining
	entry.job.UpdatedAt = c.nowFn().UTC()
	return entry.job, nil
}

// AdvanceCutover moves the cutover state forward explicitly.
func (c *Coordinator) AdvanceCutover(jobID string, next CutoverState) (DistributedJob, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[jobID]
	if !ok {
		return DistributedJob{}, ErrJobNotFound
	}
	entry.job.CutoverState = next
	if next == CutoverComplete {
		entry.job.Status = "completed"
	} else if next == CutoverFailed {
		entry.job.Status = "failed"
	}
	entry.job.UpdatedAt = c.nowFn().UTC()
	return entry.job, nil
}

// GetJobStatus returns a snapshot of the job and its ordered shards.
func (c *Coordinator) GetJobStatus(jobID string) (DistributedJob, []ShardSpec, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.jobs[jobID]
	if !ok {
		return DistributedJob{}, nil, ErrJobNotFound
	}
	c.reclaimExpiredLocked(entry, c.nowFn().UTC())
	c.recomputeCountersLocked(entry, c.nowFn().UTC())
	shards := make([]ShardSpec, 0, len(entry.order))
	for _, id := range entry.order {
		if s := entry.shards[id]; s != nil {
			shards = append(shards, *s)
		}
	}
	sort.SliceStable(shards, func(i, j int) bool {
		if shards[i].ShardIndex != shards[j].ShardIndex {
			return shards[i].ShardIndex < shards[j].ShardIndex
		}
		return shards[i].ChunkID < shards[j].ChunkID
	})
	return entry.job, shards, nil
}

func (c *Coordinator) decrementWorkerActiveLocked(workerID string) {
	if w, ok := c.workers[workerID]; ok && w.ActiveShards > 0 {
		w.ActiveShards--
	}
}

func (c *Coordinator) reclaimExpiredLocked(entry *jobEntry, now time.Time) int {
	reclaimed := 0
	for _, id := range entry.order {
		s := entry.shards[id]
		if s == nil || s.State != ShardClaimed {
			continue
		}
		if !s.LeaseUntil.IsZero() && now.After(s.LeaseUntil) {
			c.decrementWorkerActiveLocked(s.WorkerID)
			s.State = ShardPending
			s.WorkerID = ""
			s.LeaseUntil = time.Time{}
			s.Retries++
			s.UpdatedAt = now
			reclaimed++
		}
	}
	return reclaimed
}

func (c *Coordinator) recomputeCountersLocked(entry *jobEntry, now time.Time) {
	var total, pending, claimed, completed, failed int
	var migrated int64
	for _, id := range entry.order {
		s := entry.shards[id]
		if s == nil || s.State == ShardSplit {
			continue
		}
		total++
		migrated += s.MigratedRows
		switch s.State {
		case ShardPending:
			pending++
		case ShardClaimed:
			claimed++
		case ShardCompleted:
			completed++
		case ShardFailed:
			failed++
		}
	}
	entry.job.TotalShards = total
	entry.job.PendingShards = pending
	entry.job.ClaimedShards = claimed
	entry.job.CompletedShards = completed
	entry.job.FailedShards = failed
	entry.job.TotalMigratedRows = migrated
	entry.job.UpdatedAt = now

	if failed > 0 && pending == 0 && claimed == 0 {
		entry.job.Status = "failed"
	} else if total > 0 && completed == total {
		if entry.job.AvailabilityMode == ModeOnlineCdcCutover {
			if entry.job.CutoverState == CutoverFullLoad {
				entry.job.CutoverState = CutoverCatchingUp
			}
		} else {
			entry.job.Status = "completed"
		}
	}
}
