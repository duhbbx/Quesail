// Package migrationcoord implements Quesail's distributed billion-scale
// migration shard coordinator with lease-based claiming, worker heartbeats,
// adaptive skewed-shard splitting, and online CDC cutover state tracking.
package migrationcoord

import "time"

// AvailabilityMode mirrors quesail::MigrationAvailabilityMode.
type AvailabilityMode string

const (
	ModeOfflineFast        AvailabilityMode = "offline_fast"
	ModeConsistentSnapshot AvailabilityMode = "consistent_snapshot"
	ModeOnlineCdcCutover   AvailabilityMode = "online_cdc_cutover"
)

// ExecutionTopology mirrors quesail::MigrationExecutionTopology.
type ExecutionTopology string

const (
	TopologyLocalInProcess     ExecutionTopology = "local_in_process"
	TopologyRemoteEdgeWorker   ExecutionTopology = "remote_edge_worker"
	TopologyDistributedCluster ExecutionTopology = "distributed_cluster"
	TopologyObjectStorageStage ExecutionTopology = "object_storage_stage"
)

// ShardState represents the lifecycle state of a single migration shard.
type ShardState string

const (
	ShardPending   ShardState = "pending"
	ShardClaimed   ShardState = "claimed"
	ShardCompleted ShardState = "completed"
	ShardFailed    ShardState = "failed"
	ShardSplit     ShardState = "split"
)

// CutoverState tracks the online zero-downtime cutover state machine.
type CutoverState string

const (
	CutoverFullLoad          CutoverState = "full_load"
	CutoverCatchingUp        CutoverState = "catching_up"
	CutoverReady             CutoverState = "ready_for_cutover"
	CutoverQuiescing         CutoverState = "quiescing"
	CutoverDraining          CutoverState = "draining_final_events"
	CutoverAdvancingSequence CutoverState = "advancing_sequences"
	CutoverVerified          CutoverState = "verified"
	CutoverComplete          CutoverState = "cutover_complete"
	CutoverFailed            CutoverState = "failed"
)

// ObjectStageConfig configures S3/OSS/MinIO staging for analytical/cloud targets.
type ObjectStageConfig struct {
	Endpoint string `json:"endpoint,omitempty"`
	Bucket   string `json:"bucket,omitempty"`
	Prefix   string `json:"prefix,omitempty"`
	Format   string `json:"format,omitempty"`
}

// ShardSpec defines a single shard unit assigned to workers.
type ShardSpec struct {
	ChunkID       string     `json:"chunkId"`
	TableKey      string     `json:"tableKey"`
	ShardIndex    int        `json:"shardIndex"`
	ZoneHint      string     `json:"zoneHint,omitempty"`
	SplitColumn   string     `json:"splitColumn,omitempty"`
	RangeLo       string     `json:"rangeLo,omitempty"`
	RangeHi       string     `json:"rangeHi,omitempty"`
	PredicateSQL  string     `json:"predicateSql,omitempty"`
	EstimatedRows int64      `json:"estimatedRows"`
	MigratedRows  int64      `json:"migratedRows"`
	State         ShardState `json:"state"`
	WorkerID      string     `json:"workerId,omitempty"`
	LeaseUntil    time.Time  `json:"leaseUntil,omitempty"`
	Retries       int        `json:"retries"`
	MaxRetries    int        `json:"maxRetries"`
	SrcDigest     uint64     `json:"srcDigest,omitempty"`
	DstDigest     uint64     `json:"dstDigest,omitempty"`
	LastError     string     `json:"lastError,omitempty"`
	UpdatedAt     time.Time  `json:"updatedAt"`
}

// CdcLagMetrics carries live CDC catch-up telemetry reported by edge workers.
type CdcLagMetrics struct {
	LagMs           int64  `json:"lagMs"`
	EventsPerSecond int64  `json:"eventsPerSecond"`
	CursorPosition  string `json:"cursorPosition,omitempty"`
}

// WorkerInfo records a live worker node registered with the coordinator.
type WorkerInfo struct {
	WorkerID      string    `json:"workerId"`
	ZoneID        string    `json:"zoneId,omitempty"`
	Capacity      int       `json:"capacity"`
	ActiveShards  int       `json:"activeShards"`
	LastHeartbeat time.Time `json:"lastHeartbeat"`
}

// DistributedJob is the top-level coordinator record for a migration job.
type DistributedJob struct {
	JobID             string            `json:"jobId"`
	SourceProfileID   string            `json:"sourceProfileId"`
	TargetProfileID   string            `json:"targetProfileId"`
	AvailabilityMode  AvailabilityMode  `json:"availabilityMode"`
	ExecutionTopology ExecutionTopology `json:"executionTopology"`
	SnapshotToken     string            `json:"snapshotToken,omitempty"`
	CutoverState      CutoverState      `json:"cutoverState"`
	LagMetrics        CdcLagMetrics     `json:"lagMetrics"`
	ObjectStage       ObjectStageConfig `json:"objectStage,omitempty"`
	Status            string            `json:"status"` // running | completed | failed | cancelled
	TotalShards       int               `json:"totalShards"`
	PendingShards     int               `json:"pendingShards"`
	ClaimedShards     int               `json:"claimedShards"`
	CompletedShards   int               `json:"completedShards"`
	FailedShards      int               `json:"failedShards"`
	TotalMigratedRows int64             `json:"totalMigratedRows"`
	CreatedAt         time.Time         `json:"createdAt"`
	UpdatedAt         time.Time         `json:"updatedAt"`
}

// CreateJobRequest creates a new distributed migration job and its initial shards.
type CreateJobRequest struct {
	JobID             string            `json:"jobId"`
	SourceProfileID   string            `json:"sourceProfileId"`
	TargetProfileID   string            `json:"targetProfileId"`
	AvailabilityMode  AvailabilityMode  `json:"availabilityMode"`
	ExecutionTopology ExecutionTopology `json:"executionTopology"`
	SnapshotToken     string            `json:"snapshotToken,omitempty"`
	ObjectStage       ObjectStageConfig `json:"objectStage,omitempty"`
	Shards            []ShardSpec       `json:"shards"`
}

// ClaimRequest asks the coordinator for the next eligible shard lease.
type ClaimRequest struct {
	JobID      string `json:"jobId"`
	WorkerID   string `json:"workerId"`
	ZoneID     string `json:"zoneId,omitempty"`
	LeaseSec   int    `json:"leaseSec,omitempty"`
	Capacity   int    `json:"capacity,omitempty"`
}

// ReportRequest updates shard progress, completion, failure, or skew-split request.
type ReportRequest struct {
	JobID        string        `json:"jobId"`
	ChunkID      string        `json:"chunkId"`
	WorkerID     string        `json:"workerId"`
	Outcome      string        `json:"outcome"` // progress | completed | failed | renew | split
	MigratedRows int64         `json:"migratedRows"`
	SrcDigest    uint64        `json:"srcDigest,omitempty"`
	DstDigest    uint64        `json:"dstDigest,omitempty"`
	LeaseSec     int           `json:"leaseSec,omitempty"`
	ErrorMsg     string        `json:"errorMsg,omitempty"`
	LagMetrics   *CdcLagMetrics `json:"lagMetrics,omitempty"`
	SplitLeft    *ShardSpec    `json:"splitLeft,omitempty"`
	SplitRight   *ShardSpec    `json:"splitRight,omitempty"`
}
