package worker

import "context"

// ServerOutputLine represents one DBMS_OUTPUT / RAISE NOTICE / PRINT line returned by worker.query.
type ServerOutputLine struct {
	Line    int    `json:"line"`
	Channel string `json:"channel"`
	Text    string `json:"text"`
}

// SQLTextEdit is one byte/character edit range within a Quick Fix.
type SQLTextEdit struct {
	Begin       int    `json:"begin"`
	End         int    `json:"end"`
	Replacement string `json:"replacement"`
}

// SQLQuickFix attaches a one-click fix suggestion to a diagnostic.
type SQLQuickFix struct {
	ID          string        `json:"id"`
	Title       string        `json:"title"`
	IsPreferred bool          `json:"isPreferred,omitempty"`
	Edits       []SQLTextEdit `json:"edits"`
}

// ExportDictionaryParams configures worker.export_dictionary.
type ExportDictionaryParams struct {
	TenantUserID string  `json:"tenantUserId,omitempty"`
	Profile      Profile `json:"profile"`
	Database     string  `json:"database,omitempty"`
	Schema       string  `json:"schema,omitempty"`
}

// ExportDictionaryResult returns an offline interactive HTML data dictionary.
type ExportDictionaryResult struct {
	HTML          string `json:"html"`
	Scope         string `json:"scope"`
	TableCount    int    `json:"tableCount"`
	ServerVersion string `json:"serverVersion"`
}

// FullTextSearchParams configures worker.fulltext_search.
type FullTextSearchParams struct {
	TenantUserID       string   `json:"tenantUserId,omitempty"`
	Profile            Profile  `json:"profile"`
	Database           string   `json:"database,omitempty"`
	Schema             string   `json:"schema,omitempty"`
	Tables             []string `json:"tables,omitempty"`
	Query              string   `json:"query"`
	Mode               string   `json:"mode,omitempty"`
	CaseSensitive      bool     `json:"caseSensitive,omitempty"`
	ColumnScope        string   `json:"columnScope,omitempty"`
	MaxMatchesPerTable int      `json:"maxMatchesPerTable,omitempty"`
	MaxTotalMatches    int      `json:"maxTotalMatches,omitempty"`
	MaxColumnsPerTable int      `json:"maxColumnsPerTable,omitempty"`
}

// FullTextMatch describes one matching cell from a cross-table full-text search.
type FullTextMatch struct {
	Schema     string `json:"schema"`
	Table      string `json:"table"`
	Column     string `json:"column"`
	Value      string `json:"value"`
	RowSummary string `json:"rowSummary"`
	PreviewSQL string `json:"previewSql"`
}

// FullTextSearchResult is returned by worker.fulltext_search.
type FullTextSearchResult struct {
	Matches       []FullTextMatch `json:"matches"`
	TablesScanned int             `json:"tablesScanned"`
	TablesMatched int             `json:"tablesMatched"`
	Truncated     bool            `json:"truncated"`
	Cancelled     bool            `json:"cancelled"`
	Warnings      []string        `json:"warnings,omitempty"`
}

// RenameNamespaceParams configures worker.rename_namespace_plan and worker.rename_namespace_execute.
type RenameNamespaceParams struct {
	TenantUserID           string  `json:"tenantUserId,omitempty"`
	Profile                Profile `json:"profile"`
	Kind                   string  `json:"kind"`
	OldName                string  `json:"oldName"`
	NewName                string  `json:"newName"`
	Strategy               string  `json:"strategy,omitempty"`
	TerminateSessions      bool    `json:"terminateSessions,omitempty"`
	RewriteReferences      bool    `json:"rewriteReferences"`
	StripDefiner           bool    `json:"stripDefiner"`
	MigrateGrants          bool    `json:"migrateGrants"`
	DropOldAfterVerify     bool    `json:"dropOldAfterVerify,omitempty"`
	LockWaitTimeoutSeconds int     `json:"lockWaitTimeoutSeconds,omitempty"`
	Confirmed              bool    `json:"confirmed,omitempty"`
}

// NamespaceRewriteDiff summarizes one rewritten dependent object SQL diff.
type NamespaceRewriteDiff struct {
	ObjectKind   string `json:"objectKind"`
	ObjectName   string `json:"objectName"`
	Replacements int    `json:"replacements"`
	Diff         string `json:"diff"`
}

// RenameNamespacePlanResult is returned by worker.rename_namespace_plan.
type RenameNamespacePlanResult struct {
	Strategy            string                 `json:"strategy"`
	StrategyLabel       string                 `json:"strategyLabel"`
	StrategyDescription string                 `json:"strategyDescription"`
	CanProceed          bool                   `json:"canProceed"`
	Blocked             bool                   `json:"blocked"`
	TargetExists        bool                   `json:"targetExists"`
	IsProtected         bool                   `json:"isProtected"`
	IsReadOnly          bool                   `json:"isReadOnly"`
	ActiveSessions      int                    `json:"activeSessions"`
	TableCount          int                    `json:"tableCount"`
	ViewCount           int                    `json:"viewCount"`
	RoutineCount        int                    `json:"routineCount"`
	TriggerCount        int                    `json:"triggerCount"`
	EventCount          int                    `json:"eventCount"`
	Warnings            []string               `json:"warnings"`
	Blockers            []string               `json:"blockers"`
	SchemaBoundObjects  []string               `json:"schemaBoundObjects"`
	PreviewSQLs         []string               `json:"previewSqls"`
	PostRenameHints     []string               `json:"postRenameHints"`
	ChangePlanSQL       string                 `json:"changePlanSql"`
	Rewrites            []NamespaceRewriteDiff `json:"rewrites"`
	Error               string                 `json:"error,omitempty"`
}

// NamespaceRenameStep captures one execution step from worker.rename_namespace_execute.
type NamespaceRenameStep struct {
	Stage        string `json:"stage"`
	ObjectName   string `json:"objectName"`
	Succeeded    bool   `json:"succeeded"`
	Warning      bool   `json:"warning"`
	RowsVerified int64  `json:"rowsVerified"`
	Message      string `json:"message"`
	SQL          string `json:"sql"`
}

// RenameNamespaceExecuteResult is returned by worker.rename_namespace_execute.
type RenameNamespaceExecuteResult struct {
	Succeeded           bool                  `json:"succeeded"`
	Partial             bool                  `json:"partial"`
	OldNamespaceDropped bool                  `json:"oldNamespaceDropped"`
	StrategyUsed        string                `json:"strategyUsed"`
	TablesVerified      int                   `json:"tablesVerified"`
	ObjectsMigrated     int                   `json:"objectsMigrated"`
	ReferencesRewritten int                   `json:"referencesRewritten"`
	FailedSteps         int                   `json:"failedSteps"`
	ElapsedMs           int64                 `json:"elapsedMs"`
	Summary             string                `json:"summary"`
	RollbackSQLs        []string              `json:"rollbackSqls"`
	Steps               []NamespaceRenameStep `json:"steps"`
}

// ColumnImpactSQLDoc supplies an external SQL file (e.g., from Git/saved queries) for column impact analysis.
type ColumnImpactSQLDoc struct {
	Path string `json:"path"`
	SQL  string `json:"sql"`
}

// ColumnImpactParams configures worker.column_impact.
type ColumnImpactParams struct {
	TenantUserID    string               `json:"tenantUserId,omitempty"`
	ConnectionID    string               `json:"connectionId,omitempty"`
	Driver          string               `json:"driver"`
	Database        string               `json:"database,omitempty"`
	Schema          string               `json:"schema,omitempty"`
	Table           string               `json:"table"`
	Column          string               `json:"column"`
	ChangeKind      string               `json:"changeKind,omitempty"`
	ProposedNewName string               `json:"proposedNewName,omitempty"`
	ExtraSQLDocs    []ColumnImpactSQLDoc `json:"extraSqlDocs,omitempty"`
}

// ColumnImpactSite describes one direct SQL/DB reference to a changed column.
type ColumnImpactSite struct {
	File    string `json:"file"`
	Line    int    `json:"line"`
	Kind    string `json:"kind"`
	Snippet string `json:"snippet"`
}

// ColumnImpactEdge describes one downstream lineage edge affected by a column change.
type ColumnImpactEdge struct {
	Source     string `json:"source"`
	Target     string `json:"target"`
	ObjectName string `json:"objectName"`
	Depth      int    `json:"depth"`
}

// ColumnImpactResult is returned by worker.column_impact.
type ColumnImpactResult struct {
	Schema          string             `json:"schema"`
	Table           string             `json:"table"`
	Column          string             `json:"column"`
	DirectCount     int                `json:"directCount"`
	TransitiveCount int                `json:"transitiveCount"`
	DirectSites     []ColumnImpactSite `json:"directSites"`
	DownstreamEdges []ColumnImpactEdge `json:"downstreamEdges"`
	Summary         string             `json:"summary"`
}

// ChangeExpiredPasswordParams configures worker.change_expired_password.
type ChangeExpiredPasswordParams struct {
	TenantUserID    string  `json:"tenantUserId,omitempty"`
	Profile         Profile `json:"profile"`
	OldPassword     string  `json:"oldPassword"`
	NewPassword     string  `json:"newPassword"`
	ConfirmPassword string  `json:"confirmPassword"`
}

// ChangeExpiredPasswordResult is returned by worker.change_expired_password.
type ChangeExpiredPasswordResult struct {
	Supported bool   `json:"supported"`
	Succeeded bool   `json:"succeeded"`
	Cancelled bool   `json:"cancelled"`
	Error     string `json:"error,omitempty"`
}

// BatchObjectSQLParams configures worker.batch_object_sql.
type BatchObjectSQLParams struct {
	TenantUserID string   `json:"tenantUserId,omitempty"`
	Profile      Profile  `json:"profile"`
	Schema       string   `json:"schema,omitempty"`
	ObjectKind   string   `json:"objectKind"`
	Action       string   `json:"action"`
	Names        []string `json:"names"`
}

// BatchObjectSQLResult is returned by worker.batch_object_sql.
type BatchObjectSQLResult struct {
	CombinedSQL string   `json:"combinedSql"`
	Statements  []string `json:"statements"`
	Count       int      `json:"count"`
}

// ProfileTabularPayload holds rows/columns for worker.profile_result.
type ProfileTabularPayload struct {
	Columns     []string `json:"columns"`
	ColumnTypes []string `json:"columnTypes,omitempty"`
	Rows        [][]any  `json:"rows"`
}

// ProfileResultParams configures worker.profile_result.
type ProfileResultParams struct {
	Columns         []string               `json:"columns"`
	ColumnTypes     []string               `json:"columnTypes,omitempty"`
	Rows            [][]any                `json:"rows"`
	CompareBaseline *ProfileTabularPayload `json:"compareBaseline,omitempty"`
}

// ProfileResultResponse is returned by worker.profile_result.
type ProfileResultResponse struct {
	TotalRows           int64            `json:"totalRows"`
	SampledRows         int64            `json:"sampledRows"`
	ColumnCount         int              `json:"columnCount"`
	AvgFillRatePercent  float64          `json:"avgFillRatePercent"`
	AlertColumnCount    int              `json:"alertColumnCount"`
	HighNullColumnCount int              `json:"highNullColumnCount"`
	OutlierColumnCount  int              `json:"outlierColumnCount"`
	ElapsedMs           int64            `json:"elapsedMs"`
	Columns             []map[string]any `json:"columns"`
	Drift               map[string]any   `json:"drift,omitempty"`
}

// ConvertProceduralParams configures worker.convert_procedural.
type ConvertProceduralParams struct {
	SourceDialect string `json:"sourceDialect"`
	TargetDialect string `json:"targetDialect"`
	SQL           string `json:"sql"`
}

// ConvertProceduralAudit captures one RVSDG state audit item.
type ConvertProceduralAudit struct {
	Code      string `json:"code"`
	Message   string `json:"message"`
	Line      int    `json:"line"`
	IsWarning bool   `json:"isWarning"`
}

// ConvertProceduralResult is returned by worker.convert_procedural.
type ConvertProceduralResult struct {
	OK           bool                     `json:"ok"`
	ConvertedSQL string                   `json:"convertedSql"`
	Audits       []ConvertProceduralAudit `json:"audits"`
	Notes        []string                 `json:"notes"`
}

// WebSyncClient is an optional interface implemented by UDSClient (and test mocks)
// for P0/P1/P2 Desktop-to-Web parity RPCs without breaking existing Client mocks.
type WebSyncClient interface {
	ExportDictionary(ctx context.Context, p ExportDictionaryParams) (ExportDictionaryResult, error)
	FullTextSearch(ctx context.Context, p FullTextSearchParams) (FullTextSearchResult, error)
	RenameNamespacePlan(ctx context.Context, p RenameNamespaceParams) (RenameNamespacePlanResult, error)
	RenameNamespaceExecute(ctx context.Context, p RenameNamespaceParams) (RenameNamespaceExecuteResult, error)
	ColumnImpact(ctx context.Context, p ColumnImpactParams) (ColumnImpactResult, error)
	ChangeExpiredPassword(ctx context.Context, p ChangeExpiredPasswordParams) (ChangeExpiredPasswordResult, error)
	BatchObjectSQL(ctx context.Context, p BatchObjectSQLParams) (BatchObjectSQLResult, error)
	ProfileResult(ctx context.Context, p ProfileResultParams) (ProfileResultResponse, error)
	ConvertProcedural(ctx context.Context, p ConvertProceduralParams) (ConvertProceduralResult, error)
	ScanPII(ctx context.Context, p ScanPIIParams) (ScanPIIResult, error)
	ObjectStorageOp(ctx context.Context, p ObjectStorageOpParams) (ObjectStorageOpResult, error)
	VectorOp(ctx context.Context, p VectorOpParams) (VectorOpResult, error)
}

// ScanPIIParams configures worker.scan_pii.
type ScanPIIParams struct {
	TenantUserID       string  `json:"tenantUserId,omitempty"`
	Profile            Profile `json:"profile"`
	Schema             string  `json:"schema,omitempty"`
	SampleRowsPerTable int     `json:"sampleRowsPerTable,omitempty"`
	MaxTables          int     `json:"maxTables,omitempty"`
	ScanPII            bool    `json:"scanPii"`
	ScanSecrets        bool    `json:"scanSecrets"`
	CustomRegex        string  `json:"customRegex,omitempty"`
	CustomRuleLabel    string  `json:"customRuleLabel,omitempty"`
}

// PIIFinding describes one redacted sensitive-column finding.
type PIIFinding struct {
	Schema         string   `json:"schema"`
	Table          string   `json:"table"`
	Column         string   `json:"column"`
	FindingKind    string   `json:"findingKind"`
	FindingLabel   string   `json:"findingLabel"`
	RiskLevel      string   `json:"riskLevel"`
	RiskLabel      string   `json:"riskLabel"`
	MatchedRows    int64    `json:"matchedRows"`
	SampledRows    int64    `json:"sampledRows"`
	HitRate        float64  `json:"hitRate"`
	MaskedSamples  []string `json:"maskedSamples"`
	RemediationSQL string   `json:"remediationSql"`
}

// ScanPIIResult is returned by worker.scan_pii.
type ScanPIIResult struct {
	Database        string       `json:"database"`
	Schema          string       `json:"schema"`
	TablesScanned   int          `json:"tablesScanned"`
	ColumnsScanned  int          `json:"columnsScanned"`
	RowsSampled     int64        `json:"rowsSampled"`
	CriticalCount   int          `json:"criticalCount"`
	HighCount       int          `json:"highCount"`
	MediumCount     int          `json:"mediumCount"`
	LowCount        int          `json:"lowCount"`
	Findings        []PIIFinding `json:"findings"`
	BatchMaskingSQL string       `json:"batchMaskingSql"`
	Markdown        string       `json:"markdown"`
	Warnings        []string     `json:"warnings,omitempty"`
	Cancelled       bool         `json:"cancelled"`
	Error           string       `json:"error,omitempty"`
}

// ObjectStorageOpParams configures worker.object_storage_op.
type ObjectStorageOpParams struct {
	TenantUserID string  `json:"tenantUserId,omitempty"`
	Profile      Profile `json:"profile"`
	Action       string  `json:"action"`
	Bucket       string  `json:"bucket,omitempty"`
	Prefix       string  `json:"prefix,omitempty"`
	Key          string  `json:"key,omitempty"`
	MaxKeys      int     `json:"maxKeys,omitempty"`
}

// ObjectStorageOpResult is returned by worker.object_storage_op.
type ObjectStorageOpResult struct {
	Bucket    string           `json:"bucket,omitempty"`
	Prefix    string           `json:"prefix,omitempty"`
	Key       string           `json:"key,omitempty"`
	Buckets   []map[string]any `json:"buckets,omitempty"`
	Entries   []map[string]any `json:"entries,omitempty"`
	Size      int64            `json:"size,omitempty"`
	Preview   string           `json:"preview,omitempty"`
	DuckDBSQL string           `json:"duckdbSql,omitempty"`
	Truncated bool             `json:"truncated,omitempty"`
	Status    int              `json:"status"`
}

// VectorOpParams configures worker.vector_op.
type VectorOpParams struct {
	TenantUserID string         `json:"tenantUserId,omitempty"`
	Profile      Profile        `json:"profile"`
	Action       string         `json:"action"`
	Collection   string         `json:"collection,omitempty"`
	TopK         int            `json:"topK,omitempty"`
	Command      map[string]any `json:"command,omitempty"`
	CommandText  string         `json:"commandText,omitempty"`
}

// VectorOpResult is returned by worker.vector_op.
type VectorOpResult struct {
	Status    int              `json:"status"`
	Columns   []string         `json:"columns,omitempty"`
	Rows      [][]any          `json:"rows,omitempty"`
	RowCount  int              `json:"rowCount,omitempty"`
	Templates []map[string]any `json:"templates,omitempty"`
	Error     string           `json:"error,omitempty"`
}
