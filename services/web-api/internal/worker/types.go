// Package worker implements the length-prefixed JSON-RPC 2.0 client and supervisor for C++ quesail-worker.
package worker

import (
	"context"
	"encoding/json"
	"fmt"
)

const MaxFrameBytes = 16 * 1024 * 1024

// Standard JSON-RPC 2.0 & Quesail Worker error codes.
const (
	ErrCodeParseError        = -32700
	ErrCodeInvalidRequest    = -32600
	ErrCodeMethodNotFound    = -32601
	ErrCodeInvalidParams     = -32602
	ErrCodeExecutionError    = -32603
	ErrCodeConnectionFailed  = -32001
	ErrCodeCancelled         = -32002
	ErrCodeWorkerBusy        = -32003
	ErrCodeReadOnlyViolation = -32004
)

// RPCError represents a structured JSON-RPC 2.0 error returned by quesail-worker.
type RPCError struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

func (e *RPCError) Error() string {
	return fmt.Sprintf("worker rpc error %d: %s", e.Code, e.Message)
}

// Profile matches Section 2 of docs/specs/worker-rpc-v1.md.
type Profile struct {
	ConnectionID string            `json:"connectionId"`
	Driver       string            `json:"driver"`
	Host         string            `json:"host"`
	Port         int               `json:"port"`
	Database     string            `json:"database"`
	User         string            `json:"user"`
	Password     string            `json:"password,omitempty"`
	Environment  string            `json:"environment"` // dev | test | staging | prod | ""
	ReadOnly     bool              `json:"readOnly"`
	TLSEnabled   bool              `json:"tlsEnabled"`
	SSLMode      string            `json:"sslMode,omitempty"`
	Options      map[string]string `json:"options,omitempty"`
}

// String redacts transient decrypted credentials.
func (p Profile) String() string {
	return fmt.Sprintf("Profile{conn=%s driver=%s host=%s:%d db=%s env=%s ro=%v}",
		p.ConnectionID, p.Driver, p.Host, p.Port, p.Database, p.Environment, p.ReadOnly)
}

// PingResult is returned by worker.ping.
type PingResult struct {
	Status            string `json:"status"`
	Version           string `json:"version"`
	FastWorkers       int    `json:"fastWorkers"`
	QueryWorkers      int    `json:"queryWorkers"`
	PooledConnections int    `json:"pooledConnections"`
}

// QueryLimits bounds returned rows, bytes, and single-cell size.
type QueryLimits struct {
	MaxRows      int `json:"maxRows"`
	MaxBytes     int `json:"maxBytes"`
	MaxCellBytes int `json:"maxCellBytes"`
}

// QueryParams configures worker.query.
type QueryParams struct {
	RequestID    string      `json:"requestId"`
	TenantUserID string      `json:"tenantUserId"`
	Profile      Profile     `json:"profile"`
	Database     string      `json:"database"`
	SQL          string      `json:"sql"`
	TicketExec   bool        `json:"ticketExec"`
	Limits       QueryLimits `json:"limits"`
}

// QueryResult is returned by worker.query.
type QueryResult struct {
	Columns       []string `json:"columns"`
	ColumnTypes   []string `json:"columnTypes"`
	Rows          [][]any  `json:"rows"`
	AffectedRows  int64    `json:"affectedRows"`
	ElapsedMs     int64    `json:"elapsedMs"`
	Truncated     bool     `json:"truncated"`
	CellTruncated bool     `json:"cellTruncated"`
	Error         string   `json:"error,omitempty"`
}

// SchemaParams configures worker.schema.
type SchemaParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database"`
}

// SchemaColumn describes a column in worker.schema output.
type SchemaColumn struct {
	Name       string `json:"name"`
	Type       string `json:"type"`
	Nullable   bool   `json:"nullable"`
	PrimaryKey bool   `json:"primaryKey"`
}

// SchemaTable describes a table/view in worker.schema output.
type SchemaTable struct {
	Schema  string         `json:"schema"`
	Name    string         `json:"name"`
	Kind    string         `json:"kind"`
	Comment string         `json:"comment"`
	Columns []SchemaColumn `json:"columns"`
}

// SchemaResult is returned by worker.schema.
type SchemaResult struct {
	Databases []string      `json:"databases"`
	Schemas   []string      `json:"schemas"`
	Tables    []SchemaTable `json:"tables"`
}

// PolicyCheckParams configures worker.policy_check.
type PolicyCheckParams struct {
	Driver      string          `json:"driver"`
	Environment string          `json:"environment"`
	SQL         string          `json:"sql"`
	RuleSet     json.RawMessage `json:"ruleSet,omitempty"`
}

// PolicyViolation captures one SQL policy violation.
type PolicyViolation struct {
	StatementIndex   int    `json:"statementIndex"`
	Line             int    `json:"line"`
	RuleID           string `json:"ruleId"`
	StatementPreview string `json:"statementPreview"`
	Reason           string `json:"reason"`
	Action           string `json:"action"` // allow | warn | require_rollback_plan | block
}

// PolicyCheckResult is returned by worker.policy_check.
type PolicyCheckResult struct {
	Allowed              bool              `json:"allowed"`
	RequiresRollbackPlan bool              `json:"requiresRollbackPlan"`
	EffectiveAction      string            `json:"effectiveAction"`
	Summary              string            `json:"summary"`
	Violations           []PolicyViolation `json:"violations"`
}

// RollbackPlanParams configures worker.rollback_plan.
type RollbackPlanParams struct {
	Driver string `json:"driver"`
	Schema string `json:"schema"`
	SQL    string `json:"sql"`
}

// RollbackPlanResult is returned by worker.rollback_plan.
type RollbackPlanResult struct {
	Supported          bool     `json:"supported"`
	Reversible         bool     `json:"reversible"`
	Operation          string   `json:"operation"`
	TargetTable        string   `json:"targetTable"`
	SnapshotBackupSQL  string   `json:"snapshotBackupSql"`
	AffectedPreviewSQL string   `json:"affectedPreviewSql"`
	RollbackSQL        string   `json:"rollbackSql"`
	Warnings           []string `json:"warnings"`
}

// FormatSQLParams configures worker.format_sql.
type FormatSQLParams struct {
	Driver string `json:"driver"`
	SQL    string `json:"sql"`
}

// FormatSQLResult is returned by worker.format_sql.
type FormatSQLResult struct {
	FormattedSQL string `json:"formattedSql"`
}

// HealthInspectParams configures worker.health_inspect.
type HealthInspectParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
}

// InspectionFinding matches HealthInspectionFinding in worker-rpc-v1.md.
type InspectionFinding struct {
	Category       string `json:"category"`
	Severity       string `json:"severity"`
	Title          string `json:"title"`
	Detail         string `json:"detail"`
	Recommendation string `json:"recommendation"`
	MetricValue    string `json:"metricValue"`
}

// HealthInspectResult is returned by worker.health_inspect.
type HealthInspectResult struct {
	ConnectionID     string              `json:"connectionId"`
	ConnectionName   string              `json:"connectionName"`
	Driver           string              `json:"driver"`
	CapturedAtUtcIso string              `json:"capturedAtUtcIso"`
	Score            int                 `json:"score"`
	Summary          string              `json:"summary"`
	Findings         []InspectionFinding `json:"findings"`
}

// DBMonitorParams configures worker.db_monitor.
type DBMonitorParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
}

// DBMonitorResult mirrors quesail::DbMonitorSnapshot.
type DBMonitorResult struct {
	Metrics     json.RawMessage `json:"metrics"`
	Sessions    json.RawMessage `json:"sessions"`
	LockEdges   json.RawMessage `json:"lockEdges"`
	SlowQueries json.RawMessage `json:"slowQueries"`
}

// SlowSQLParams configures worker.slow_sql.
type SlowSQLParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Limit        int     `json:"limit"`
}

// SlowSQLEntry describes an aggregated slow SQL digest.
type SlowSQLEntry struct {
	SQLDigest    string  `json:"sqlDigest"`
	ExecCount    int64   `json:"execCount"`
	TotalTimeMs  float64 `json:"totalTimeMs"`
	MaxTimeMs    float64 `json:"maxTimeMs"`
	RowsExamined int64   `json:"rowsExamined"`
}

// SlowSQLResult is returned by worker.slow_sql.
type SlowSQLResult struct {
	Entries []SlowSQLEntry `json:"entries"`
}

// KillSessionParams configures worker.kill_session.
type KillSessionParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	SessionID    string  `json:"sessionId"`
}

// KillSessionResult is returned by worker.kill_session.
type KillSessionResult struct {
	Killed  bool   `json:"killed"`
	Message string `json:"message"`
}

// ServerOpsParseParams configures worker.server_ops_parse.
type ServerOpsParseParams struct {
	Kind      string `json:"kind"` // processes|systemd|docker|nginx|frp|dns|firewall|python
	RawOutput string `json:"rawOutput"`
}

// ServerOpsParseResult is returned by worker.server_ops_parse.
type ServerOpsParseResult struct {
	Kind        string          `json:"kind"`
	Summary     json.RawMessage `json:"summary"`
	Items       json.RawMessage `json:"items"`
	Diagnostics json.RawMessage `json:"diagnostics"`
}

// Client defines the RPC interface to C++ quesail-worker (implemented by UDSClient and test mocks).
type Client interface {
	Ping(ctx context.Context) (PingResult, error)
	Query(ctx context.Context, p QueryParams) (QueryResult, error)
	Schema(ctx context.Context, p SchemaParams) (SchemaResult, error)
	PolicyCheck(ctx context.Context, p PolicyCheckParams) (PolicyCheckResult, error)
	RollbackPlan(ctx context.Context, p RollbackPlanParams) (RollbackPlanResult, error)
	FormatSQL(ctx context.Context, p FormatSQLParams) (FormatSQLResult, error)
	HealthInspect(ctx context.Context, p HealthInspectParams) (HealthInspectResult, error)
	DBMonitor(ctx context.Context, p DBMonitorParams) (DBMonitorResult, error)
	SlowSQL(ctx context.Context, p SlowSQLParams) (SlowSQLResult, error)
	KillSession(ctx context.Context, p KillSessionParams) (KillSessionResult, error)
	ServerOpsParse(ctx context.Context, p ServerOpsParseParams) (ServerOpsParseResult, error)
	Cancel(ctx context.Context, requestID string) (bool, error)
}
