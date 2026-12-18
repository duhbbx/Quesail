// Package worker implements the length-prefixed JSON-RPC 2.0 client and supervisor for C++ quesail-worker.
package worker

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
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

// RejectsClientReadOnlyFlag reports whether the C++ worker connection validator
// rejects client-side readOnly=true for this driver because it has no session-level
// READ ONLY toggle and expects server-side account privileges instead.
func RejectsClientReadOnlyFlag(driverKey string) bool {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	for _, kw := range []string{
		"mongo", "documentdb",
		"clickhouse", "tdengine", "cnosdb", "databend",
		"trino", "presto", "nebula", "iotdb",
		"cassandra", "scylla", "hive", "spark",
		"dameng", "db2", "h2", "hsqldb", "derby",
		"snowflake", "bigquery", "iris", "ignite",
		"spanner", "oceanbase_oracle", "generic_jdbc", "manual_jdbc",
		"informix", "teradata", "sybase", "sap", "impala",
	} {
		if strings.Contains(d, kw) {
			return true
		}
	}
	return false
}

// EffectiveReadOnly returns the readOnly flag safe to pass to quesail-worker for
// the given driverKey while preserving server-side Go control-plane guards.
func EffectiveReadOnly(driverKey string, wantReadOnly bool) bool {
	return wantReadOnly && !RejectsClientReadOnlyFlag(driverKey)
}

type profileAlias Profile

// MarshalJSON normalizes ReadOnly so drivers whose worker validator rejects
// client-side readOnly=true never fail read operations before reaching the engine.
func (p Profile) MarshalJSON() ([]byte, error) {
	alias := profileAlias(p)
	alias.ReadOnly = EffectiveReadOnly(p.Driver, p.ReadOnly)
	return json.Marshal(alias)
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
	Schema       string      `json:"schema,omitempty"`
	SQL          string      `json:"sql"`
	TicketExec   bool        `json:"ticketExec"`
	Limits       QueryLimits `json:"limits"`
}

// QueryResultSet captures a single result set inside a multi-statement query response.
type QueryResultSet struct {
	Columns       []string `json:"columns"`
	ColumnTypes   []string `json:"columnTypes"`
	Rows          [][]any  `json:"rows"`
	AffectedRows  int64    `json:"affectedRows"`
	ElapsedMs     int64    `json:"elapsedMs"`
	Truncated     bool     `json:"truncated"`
	CellTruncated bool     `json:"cellTruncated"`
	Error         string   `json:"error,omitempty"`
}

// QueryResult is returned by worker.query.
type QueryResult struct {
	Columns       []string         `json:"columns"`
	ColumnTypes   []string         `json:"columnTypes"`
	Rows          [][]any          `json:"rows"`
	ResultSets    []QueryResultSet `json:"resultSets,omitempty"`
	AffectedRows  int64            `json:"affectedRows"`
	ElapsedMs     int64            `json:"elapsedMs"`
	Truncated     bool             `json:"truncated"`
	CellTruncated bool             `json:"cellTruncated"`
	Error         string           `json:"error,omitempty"`
}

// SchemaParams configures worker.schema.
type SchemaParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database"`
	ForceRefresh bool    `json:"forceRefresh,omitempty"`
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
	Cached    bool          `json:"cached,omitempty"`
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

// CatalogNode mirrors quesail::CatalogNode in C++ core.
type CatalogNode struct {
	Kind            string         `json:"kind"`
	Name            string         `json:"name"`
	Database        string         `json:"database,omitempty"`
	Schema          string         `json:"schema,omitempty"`
	Object          string         `json:"object,omitempty"`
	Key             string         `json:"key,omitempty"`
	Detail          string         `json:"detail,omitempty"`
	Comment         string         `json:"comment,omitempty"`
	Expandable      bool           `json:"expandable"`
	Health          string         `json:"health,omitempty"`
	TableProperties map[string]any `json:"tableProperties,omitempty"`
}

// CatalogParams configures worker.catalog.
type CatalogParams struct {
	RequestID    string       `json:"requestId"`
	TenantUserID string       `json:"tenantUserId"`
	Profile      Profile      `json:"profile"`
	Node         *CatalogNode `json:"node,omitempty"`
	ForceRefresh bool         `json:"forceRefresh,omitempty"`
}

// CatalogResult is returned by worker.catalog.
type CatalogResult struct {
	ServerVersion string        `json:"serverVersion"`
	Truncated     bool          `json:"truncated"`
	Nodes         []CatalogNode `json:"nodes"`
	Cached        bool          `json:"cached,omitempty"`
}

// TableDetailParams configures worker.table_detail.
type TableDetailParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database"`
	Schema       string  `json:"schema"`
	Table        string  `json:"table"`
	Kind         string  `json:"kind,omitempty"`
}

// TableDetailResult is returned by worker.table_detail.
type TableDetailResult struct {
	Definition     json.RawMessage `json:"definition"`
	DDL            string          `json:"ddl"`
	Columns        json.RawMessage `json:"columns"`
	Objects        json.RawMessage `json:"objects"`
	Partitions     json.RawMessage `json:"partitions"`
	Comment        string          `json:"comment"`
	Engine         string          `json:"engine"`
	Charset        string          `json:"charset"`
	Collation      string          `json:"collation"`
	Tablespace     string          `json:"tablespace"`
	PrimaryKeyName string          `json:"primaryKeyName"`
	Exists         bool            `json:"exists"`
}

// TableDDLPreviewParams configures worker.table_ddl_preview.
type TableDDLPreviewParams struct {
	Profile Profile         `json:"profile"`
	Before  json.RawMessage `json:"before"`
	After   json.RawMessage `json:"after"`
}

// TableDDLPreviewResult is returned by worker.table_ddl_preview.
type TableDDLPreviewResult struct {
	Statements []string `json:"statements"`
	PreviewSQL string   `json:"previewSql"`
}

// ObjectSourceParams configures worker.object_source.
type ObjectSourceParams struct {
	RequestID    string      `json:"requestId"`
	TenantUserID string      `json:"tenantUserId"`
	Profile      Profile     `json:"profile"`
	Node         CatalogNode `json:"node"`
}

// ObjectSourceResult is returned by worker.object_source.
type ObjectSourceResult struct {
	Exists     bool            `json:"exists"`
	Kind       string          `json:"kind"`
	Name       string          `json:"name"`
	Schema     string          `json:"schema"`
	Database   string          `json:"database"`
	SQL        string          `json:"sql"`
	SQLMode    string          `json:"sqlMode"`
	Parameters json.RawMessage `json:"parameters,omitempty"`
}

// TableDataParams configures worker.table_data.
type TableDataParams struct {
	RequestID        string          `json:"requestId"`
	TenantUserID     string          `json:"tenantUserId"`
	Profile          Profile         `json:"profile"`
	Database         string          `json:"database"`
	Schema           string          `json:"schema"`
	Table            string          `json:"table"`
	Kind             string          `json:"kind,omitempty"`
	PageSize         int             `json:"pageSize"`
	Offset           int             `json:"offset"`
	FilterExpression string          `json:"filterExpression,omitempty"`
	Filters          json.RawMessage `json:"filters,omitempty"`
	Order            json.RawMessage `json:"order,omitempty"`
}

// TableDataResult is returned by worker.table_data.
type TableDataResult struct {
	Columns           []string `json:"columns"`
	ColumnTypes       []string `json:"columnTypes"`
	Rows              [][]any  `json:"rows"`
	HasMore           bool     `json:"hasMore"`
	Editable          bool     `json:"editable"`
	ReadOnlyReason    string   `json:"readOnlyReason"`
	PrimaryKeyColumns    []string          `json:"primaryKeyColumns"`
	ProtectedColumns     map[string]string `json:"protectedColumns,omitempty"`
	AutoIncrementColumns []string          `json:"autoIncrementColumns,omitempty"`
	Versions             []string          `json:"versions,omitempty"`
	ElapsedMs         int64    `json:"elapsedMs"`
	Truncated         bool     `json:"truncated"`
	CellTruncated     bool     `json:"cellTruncated"`
	Error             string   `json:"error,omitempty"`
}

// DataCommitParams configures worker.data_commit.
type DataCommitParams struct {
	RequestID    string          `json:"requestId"`
	TenantUserID string          `json:"tenantUserId"`
	Profile      Profile         `json:"profile"`
	Database     string          `json:"database"`
	Schema       string          `json:"schema"`
	Table        string          `json:"table"`
	Kind         string          `json:"kind,omitempty"`
	PreviewOnly  bool            `json:"previewOnly"`
	Changes      json.RawMessage `json:"changes"`
}

// DataCommitResult is returned by worker.data_commit.
type DataCommitResult struct {
	Inserted   int      `json:"inserted"`
	Updated    int      `json:"updated"`
	Deleted    int      `json:"deleted"`
	RolledBack bool     `json:"rolledBack"`
	PreviewSQL string   `json:"previewSql"`
	Statements []string `json:"statements"`
	Error      string   `json:"error,omitempty"`
}

// ExplainParams configures worker.explain.
type ExplainParams struct {
	RequestID    string  `json:"requestId"`
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database"`
	Schema       string  `json:"schema"`
	SQL          string  `json:"sql"`
	Analyze      bool    `json:"analyze"`
}

// ExplainResult is returned by worker.explain.
type ExplainResult struct {
	Columns     []string `json:"columns"`
	ColumnTypes []string `json:"columnTypes"`
	Rows        [][]any  `json:"rows"`
	PlanText    string   `json:"planText"`
	ElapsedMs   int64    `json:"elapsedMs"`
	Error       string   `json:"error,omitempty"`
}

// DiagnoseSQLParams configures worker.diagnose_sql.
type DiagnoseSQLParams struct {
	Driver           string   `json:"driver"`
	Database         string   `json:"database"`
	Schema           string   `json:"schema"`
	SQL              string   `json:"sql"`
	TenantUserID     string   `json:"tenantUserId,omitempty"`
	ConnectionID     string   `json:"connectionId,omitempty"`
	Profile          *Profile `json:"profile,omitempty"`
	CollectIfMissing bool     `json:"collectIfMissing,omitempty"`
}

// SQLDiagnostic describes one lexical/syntax diagnostic item.
type SQLDiagnostic struct {
	Severity  string `json:"severity"`
	Line      int    `json:"line"`
	Column    int    `json:"column"`
	EndLine   int    `json:"endLine"`
	EndColumn int    `json:"endColumn"`
	Message   string `json:"message"`
	Code      string `json:"code"`
}

// SQLStatementSummary summarizes one parsed SQL statement.
type SQLStatementSummary struct {
	Index   int      `json:"index"`
	Line    int      `json:"line"`
	Kind    string   `json:"kind"`
	State   string   `json:"state"`
	Objects []string `json:"objects"`
}

// DiagnoseSQLResult is returned by worker.diagnose_sql.
type DiagnoseSQLResult struct {
	Diagnostics        []SQLDiagnostic       `json:"diagnostics"`
	Statements         []SQLStatementSummary `json:"statements"`
	MetadataFresh      bool                  `json:"metadataFresh"`
	CatalogObjectCount int                   `json:"catalogObjectCount"`
}

// CompleteSQLParams configures worker.complete_sql.
type CompleteSQLParams struct {
	Driver           string   `json:"driver"`
	Database         string   `json:"database"`
	Schema           string   `json:"schema"`
	SQL              string   `json:"sql"`
	Cursor           int      `json:"cursor"`
	MaxItems         int      `json:"maxItems,omitempty"`
	Automatic        bool     `json:"automatic,omitempty"`
	TenantUserID     string   `json:"tenantUserId,omitempty"`
	ConnectionID     string   `json:"connectionId,omitempty"`
	Profile          *Profile `json:"profile,omitempty"`
	CollectIfMissing bool     `json:"collectIfMissing,omitempty"`
}

// CompletionItem represents a single compiler-backed SQL completion candidate.
type CompletionItem struct {
	Label      string `json:"label"`
	InsertText string `json:"insertText"`
	Detail     string `json:"detail"`
	Kind       string `json:"kind"`
	Comment    string `json:"comment,omitempty"`
	Priority   int    `json:"priority"`
	From       int    `json:"from"`
	To         int    `json:"to"`
	Cursor     int    `json:"cursor,omitempty"`
	Selection  int    `json:"selection,omitempty"`
}

// CompleteSQLResult is returned by worker.complete_sql.
type CompleteSQLResult struct {
	From          int              `json:"from"`
	To            int              `json:"to"`
	MetadataFresh bool             `json:"metadataFresh"`
	ParsedScope   bool             `json:"parsedScope"`
	Suppressed    bool             `json:"suppressed"`
	Truncated     bool             `json:"truncated,omitempty"`
	Items         []CompletionItem `json:"items"`
}

// WarmMetadataParams configures worker.warm_metadata.
type WarmMetadataParams struct {
	TenantUserID string  `json:"tenantUserId"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database"`
	Schema       string  `json:"schema,omitempty"`
	ForceRefresh bool    `json:"forceRefresh,omitempty"`
}

// WarmMetadataResult is returned by worker.warm_metadata.
type WarmMetadataResult struct {
	Ready         bool                `json:"ready"`
	FromCache     bool                `json:"fromCache"`
	Database      string              `json:"database"`
	Schema        string              `json:"schema"`
	ServerVersion string              `json:"serverVersion"`
	ObjectCount   int                 `json:"objectCount"`
	TableCount    int                 `json:"tableCount"`
	RoutineCount  int                 `json:"routineCount"`
	RefreshedAtMs int64               `json:"refreshedAtMs"`
	Tables        map[string][]string `json:"tables"`
}

// InvalidateMetadataParams configures worker.invalidate_metadata.
type InvalidateMetadataParams struct {
	TenantUserID string `json:"tenantUserId,omitempty"`
	ConnectionID string `json:"connectionId"`
	Database     string `json:"database,omitempty"`
}

// InvalidateMetadataResult is returned by worker.invalidate_metadata.
type InvalidateMetadataResult struct {
	Invalidated int `json:"invalidated"`
}

// SymbolInfoParams configures worker.symbol_info.
type SymbolInfoParams struct {
	Driver           string   `json:"driver"`
	Database         string   `json:"database"`
	Schema           string   `json:"schema"`
	SQL              string   `json:"sql"`
	Cursor           int      `json:"cursor"`
	Symbol           string   `json:"symbol,omitempty"`
	TenantUserID     string   `json:"tenantUserId,omitempty"`
	ConnectionID     string   `json:"connectionId,omitempty"`
	Profile          *Profile `json:"profile,omitempty"`
	CollectIfMissing bool     `json:"collectIfMissing,omitempty"`
}

// SymbolColumn describes a column returned in SymbolInfoResult.
type SymbolColumn struct {
	Name       string `json:"name"`
	Type       string `json:"type"`
	PrimaryKey bool   `json:"primaryKey"`
	Comment    string `json:"comment,omitempty"`
}

// SymbolInfoResult is returned by worker.symbol_info.
type SymbolInfoResult struct {
	Found      bool           `json:"found"`
	Kind       string         `json:"kind"`
	Schema     string         `json:"schema,omitempty"`
	Name       string         `json:"name"`
	TableName  string         `json:"tableName,omitempty"`
	Detail     string         `json:"detail,omitempty"`
	Comment    string         `json:"comment,omitempty"`
	Columns    []SymbolColumn `json:"columns,omitempty"`
	Signature  string         `json:"signature,omitempty"`
	TargetKind string         `json:"targetKind,omitempty"`
	From       int            `json:"from"`
	To         int            `json:"to"`
}

// OptimizeSQLParams configures worker.optimize_sql.
type OptimizeSQLParams struct {
	Driver       string   `json:"driver"`
	Database     string   `json:"database"`
	Schema       string   `json:"schema"`
	SQL          string   `json:"sql"`
	TenantUserID string   `json:"tenantUserId,omitempty"`
	ConnectionID string   `json:"connectionId,omitempty"`
	Profile      *Profile `json:"profile,omitempty"`
}

// OptimizeAdvice describes one optimization recommendation.
type OptimizeAdvice struct {
	Title  string `json:"title"`
	Detail string `json:"detail"`
	Line   int    `json:"line"`
}

// OptimizeSQLResult is returned by worker.optimize_sql.
type OptimizeSQLResult struct {
	OK           bool             `json:"ok"`
	ElapsedMs    int64            `json:"elapsedMs"`
	BaselineCost float64          `json:"baselineCost"`
	BestCost     float64          `json:"bestCost"`
	RulesApplied []string         `json:"rulesApplied"`
	Advice       []OptimizeAdvice `json:"advice"`
	PlanReport   string           `json:"planReport"`
	Diagnostics  []SQLDiagnostic  `json:"diagnostics"`
}

// ConvertSQLParams configures worker.convert_sql.
type ConvertSQLParams struct {
	SourceDriver string   `json:"sourceDriver"`
	TargetDriver string   `json:"targetDriver"`
	Database     string   `json:"database"`
	Schema       string   `json:"schema"`
	SQL          string   `json:"sql"`
	TenantUserID string   `json:"tenantUserId,omitempty"`
	ConnectionID string   `json:"connectionId,omitempty"`
	Profile      *Profile `json:"profile,omitempty"`
}

// ConversionChange captures one converted statement diff.
type ConversionChange struct {
	Statement int    `json:"statement"`
	Before    string `json:"before"`
	After     string `json:"after"`
}

// ConvertSQLResult is returned by worker.convert_sql.
type ConvertSQLResult struct {
	OK              bool               `json:"ok"`
	TargetValidated bool               `json:"targetValidated"`
	SourceDialect   string             `json:"sourceDialect"`
	TargetDialect   string             `json:"targetDialect"`
	ConvertedSQL    string             `json:"convertedSql"`
	Notes           []string           `json:"notes"`
	Changes         []ConversionChange `json:"changes"`
	Diagnostics     []SQLDiagnostic    `json:"diagnostics"`
}

// Client defines the RPC interface to C++ quesail-worker (implemented by UDSClient and test mocks).
type Client interface {
	Ping(ctx context.Context) (PingResult, error)
	Query(ctx context.Context, p QueryParams) (QueryResult, error)
	Schema(ctx context.Context, p SchemaParams) (SchemaResult, error)
	Catalog(ctx context.Context, p CatalogParams) (CatalogResult, error)
	TableDetail(ctx context.Context, p TableDetailParams) (TableDetailResult, error)
	TableDDLPreview(ctx context.Context, p TableDDLPreviewParams) (TableDDLPreviewResult, error)
	ObjectSource(ctx context.Context, p ObjectSourceParams) (ObjectSourceResult, error)
	TableData(ctx context.Context, p TableDataParams) (TableDataResult, error)
	DataCommit(ctx context.Context, p DataCommitParams) (DataCommitResult, error)
	Explain(ctx context.Context, p ExplainParams) (ExplainResult, error)
	DiagnoseSQL(ctx context.Context, p DiagnoseSQLParams) (DiagnoseSQLResult, error)
	CompleteSQL(ctx context.Context, p CompleteSQLParams) (CompleteSQLResult, error)
	WarmMetadata(ctx context.Context, p WarmMetadataParams) (WarmMetadataResult, error)
	InvalidateMetadata(ctx context.Context, p InvalidateMetadataParams) (InvalidateMetadataResult, error)
	SymbolInfo(ctx context.Context, p SymbolInfoParams) (SymbolInfoResult, error)
	OptimizeSQL(ctx context.Context, p OptimizeSQLParams) (OptimizeSQLResult, error)
	ConvertSQL(ctx context.Context, p ConvertSQLParams) (ConvertSQLResult, error)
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
