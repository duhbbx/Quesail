package db

import (
	"database/sql"
	"encoding/json"
)

// RolePermissions defines the 4-layer RBAC matrix serialized into sys_role.perms_json.
type RolePermissions struct {
	Menus        []string          `json:"menus"`
	Capabilities []string          `json:"capabilities"`
	MaskingRules []PiiMaskRuleSpec `json:"maskingRules,omitempty"`
}

// PiiMaskRuleSpec mirrors quesail::PiiMaskRule in C++ core.
type PiiMaskRuleSpec struct {
	ID                string `json:"id"`
	Name              string `json:"name"`
	Kind              string `json:"kind"` // mobile_phone | id_card | email | bank_card | secret_token | custom_regex
	ColumnNamePattern string `json:"columnNamePattern"`
	ValueRegex        string `json:"valueRegex,omitempty"`
	KeepPrefix        int    `json:"keepPrefix"`
	KeepSuffix        int    `json:"keepSuffix"`
	MaskChar          string `json:"maskChar"`
	Enabled           bool   `json:"enabled"`
}

// MemberScope restricts project asset access to specific databases/tables.
type MemberScope struct {
	Databases []string `json:"databases,omitempty"`
	Tables    []string `json:"tables,omitempty"`
}

// User represents sys_user.
type User struct {
	ID            string   `json:"id"`
	Username      string   `json:"username"`
	DisplayName   string   `json:"displayName"`
	Email         string   `json:"email,omitempty"`
	PwHash        string   `json:"-"`
	AuthSource    string   `json:"authSource"`
	IsActive      bool     `json:"isActive"`
	MustResetPw   bool     `json:"mustResetPw"`
	FailAttempts  int      `json:"failAttempts"`
	LockedUntilMs int64    `json:"lockedUntilMs"`
	CreatedMs     int64    `json:"createdMs"`
	UpdatedMs     int64    `json:"updatedMs"`
	RoleIDs       []string `json:"roleIds,omitempty"`
	RoleCodes     []string `json:"roleCodes,omitempty"`
	RoleNames     []string `json:"roleNames,omitempty"`
}

// Role represents sys_role.
type Role struct {
	ID        string          `json:"id"`
	RoleCode  string          `json:"roleCode"`
	RoleName  string          `json:"roleName"`
	IsBuiltin bool            `json:"isBuiltin"`
	Perms     RolePermissions `json:"perms"`
	CreatedMs int64           `json:"createdMs"`
	UpdatedMs int64           `json:"updatedMs"`
}

// UserRole represents sys_user_role.
type UserRole struct {
	ID        string `json:"id"`
	UserID    string `json:"userId"`
	RoleID    string `json:"roleId"`
	ProjectID string `json:"projectId,omitempty"`
	CreatedMs int64  `json:"createdMs"`
}

// Project represents sys_project.
type Project struct {
	ID        string `json:"id"`
	ProjCode  string `json:"projCode"`
	ProjName  string `json:"projName"`
	Remark    string `json:"remark,omitempty"`
	CreatedMs int64  `json:"createdMs"`
}

// ProjectMember represents sys_project_member.
type ProjectMember struct {
	ID        string      `json:"id"`
	ProjectID string      `json:"projectId"`
	UserID    string      `json:"userId"`
	IsOwner   bool        `json:"isOwner"`
	Scope     MemberScope `json:"scope"`
	ExpireMs  int64       `json:"expireMs"`
}

// Asset represents data_asset (secret_blob is NEVER serialized to JSON).
type Asset struct {
	ID            string `json:"id"`
	ProjectID     string `json:"projectId"`
	AssetName     string `json:"assetName"`
	AssetKind     string `json:"assetKind"` // database | ssh | k8s | object_storage
	DriverKey     string `json:"driverKey"` // mysql | postgresql | oracle | ssh ...
	EnvTier       string `json:"envTier"`   // dev | test | staging | prod
	Host          string `json:"host"`
	Port          int    `json:"port"`
	DBName        string `json:"dbName,omitempty"`
	Username      string `json:"username,omitempty"`
	SecretBlob    string `json:"-"`
	HasSecret     bool   `json:"hasSecret"`
	ReadOnly      bool   `json:"readOnly"`
	RecEnabled    int    `json:"recEnabled"` // -1 inherit env, 0 off, 1 on
	NetworkZoneID string `json:"networkZoneId,omitempty"`
	JumpProfileID  string            `json:"jumpProfileId,omitempty"`
	HideEndpoint   bool              `json:"hideEndpoint"`
	EndpointHidden bool              `json:"endpointHidden,omitempty"`
	GrantedScopes  []AssetGrantScope `json:"grantedScopes,omitempty"`
	DriverInfo     any               `json:"driverInfo,omitempty"`
	LastDiag       any               `json:"lastDiag,omitempty"`
	CreatedMs      int64             `json:"createdMs"`
	UpdatedMs      int64             `json:"updatedMs"`
}

// AssetGrantScope summarizes an effective DB/Schema grant attached to an Asset listing.
type AssetGrantScope struct {
	DatabaseName string `json:"databaseName"`
	SchemaName   string `json:"schemaName"`
	AccessMode   string `json:"accessMode"`
	ExpireMs     int64  `json:"expireMs"`
}

// UserAssetGrant represents a fine-grained user access grant bound to an Asset + Database + Schema.
type UserAssetGrant struct {
	ID           string `json:"id"`
	UserID       string `json:"userId"`
	AssetID      string `json:"assetId"`
	AssetName    string `json:"assetName,omitempty"`
	DriverKey    string `json:"driverKey,omitempty"`
	EnvTier      string `json:"envTier,omitempty"`
	DatabaseName string `json:"databaseName"` // "*" or specific DB
	SchemaName   string `json:"schemaName"`   // "*" or specific schema
	AccessMode   string `json:"accessMode"`   // read | write | ddl
	ExpireMs     int64  `json:"expireMs"`     // 0 = permanent
	GrantedBy    string `json:"grantedBy"`
	Remark       string `json:"remark,omitempty"`
	CreatedMs    int64  `json:"createdMs"`
	UpdatedMs    int64  `json:"updatedMs"`
}

// DBAccessRequest represents a free-text user request for database/schema access (reviewed and granted by admin).
type DBAccessRequest struct {
	ID             string          `json:"id"`
	RequestNo      string          `json:"requestNo"`
	ApplicantID    string          `json:"applicantId"`
	ApplicantName  string          `json:"applicantName"`
	ApplicantEmail string          `json:"applicantEmail,omitempty"`
	RequestedScope string          `json:"requestedScope"`
	AccessMode     string          `json:"accessMode"`  // read | write | ddl
	ExpireHours    int             `json:"expireHours"` // 0 = permanent
	Reason         string          `json:"reason"`
	ReqState       string          `json:"reqState"` // pending | approved | rejected | cancelled
	ReviewerID     string          `json:"reviewerId,omitempty"`
	ReviewerName   string          `json:"reviewerName,omitempty"`
	ReviewRemark   string          `json:"reviewRemark,omitempty"`
	GrantedJSON    json.RawMessage `json:"granted,omitempty"`
	CreatedMs      int64           `json:"createdMs"`
	UpdatedMs      int64           `json:"updatedMs"`
	DecidedMs      int64           `json:"decidedMs"`
}

// EnvPolicy represents env_policy.
type EnvPolicy struct {
	ID                 string          `json:"id"`
	EnvTier            string          `json:"envTier"` // dev | test | prod
	WatermarkOn        bool            `json:"watermarkOn"`
	WatermarkText      string          `json:"watermarkText,omitempty"`
	RequireTicket      bool            `json:"requireTicket"`
	AllowDirectDDL     bool            `json:"allowDirectDdl"`
	SSHRecDefault      bool            `json:"sshRecDefault"`
	ExportRowCap       int             `json:"exportRowCap"`
	ForbidSelfApproval bool            `json:"forbidSelfApproval"`
	PolicyJSON         json.RawMessage `json:"policy"`
	UpdatedMs          int64           `json:"updatedMs"`
}

// SSHCmdRule represents ssh_cmd_rule.
type SSHCmdRule struct {
	ID         string `json:"id"`
	RuleName   string `json:"ruleName"`
	Pattern    string `json:"pattern"`
	EnvTier    string `json:"envTier"`    // * | prod | test | dev
	ActionMode string `json:"actionMode"` // block | confirm | warn
	IsEnabled  bool   `json:"isEnabled"`
	Remark     string `json:"remark,omitempty"`
}

// WorkflowTemplate represents workflow_tpl.
type WorkflowTemplate struct {
	ID          string          `json:"id"`
	TplName     string          `json:"tplName"`
	ProjectID   string          `json:"projectId,omitempty"`
	ActiveVerID string          `json:"activeVerId,omitempty"`
	IsEnabled   bool            `json:"isEnabled"`
	MatchJSON   json.RawMessage `json:"match"`
	CreatedMs   int64           `json:"createdMs"`
	UpdatedMs   int64           `json:"updatedMs"`
}

// WorkflowVersion represents workflow_ver.
type WorkflowVersion struct {
	ID        string          `json:"id"`
	TplID     string          `json:"tplId"`
	VerNum    int             `json:"verNum"`
	GraphJSON json.RawMessage `json:"graph"`
	CreatedBy string          `json:"createdBy"`
	CreatedMs int64           `json:"createdMs"`
}

// Ticket represents sql_ticket.
type Ticket struct {
	ID            string          `json:"id"`
	TicketNo      string          `json:"ticketNo"`
	TicketKind    string          `json:"ticketKind"` // ddl_change | dml_change | sql_change | data_export | perm_grant
	ProjectID     string          `json:"projectId"`
	AssetID       string          `json:"assetId"`
	EnvTier       string          `json:"envTier"`
	ApplicantID   string          `json:"applicantId"`
	ApplicantName string          `json:"applicantName,omitempty"`
	AssetName     string          `json:"assetName,omitempty"`
	DriverKey     string          `json:"driverKey,omitempty"`
	WorkflowVerID string          `json:"workflowVerId"`
	CurNodeID     string          `json:"curNodeId,omitempty"`
	TicketState   string          `json:"ticketState"` // pending | approved | rejected | executing | succeeded | failed | rolled_back | cancelled
	RiskLevel     string          `json:"riskLevel"`   // low | medium | high
	Title         string          `json:"title"`
	PayloadJSON   json.RawMessage `json:"payload"`
	PolicyJSON    json.RawMessage `json:"policy,omitempty"`
	RollbackSQL   string          `json:"rollbackSql,omitempty"`
	ExecLogJSON   json.RawMessage `json:"execLog,omitempty"`
	SchedExecMs   int64           `json:"schedExecMs"`
	CreatedMs     int64           `json:"createdMs"`
	UpdatedMs     int64           `json:"updatedMs"`
}

// TicketApproval represents ticket_approval.
type TicketApproval struct {
	ID         string `json:"id"`
	TicketID   string `json:"ticketId"`
	NodeID     string `json:"nodeId"`
	ApproverID   string `json:"approverId"`
	ApproverName string `json:"approverName,omitempty"`
	Decision     string `json:"decision"` // approve | reject | transfer | comment | cancel
	Remark     string `json:"remark,omitempty"`
	DecidedMs  int64  `json:"decidedMs"`
}

// UserNotification represents user_notification in the unified in-app message center.
type UserNotification struct {
	ID        string `json:"id"`
	UserID    string `json:"userId"`
	Category  string `json:"category"` // ticket_pending | ticket_approved | ticket_rejected | ticket_executed | ticket_failed | ticket_transfer | ticket_comment | ticket_cancelled | access_request
	Severity  string `json:"severity"` // info | success | warning | error
	Title     string `json:"title"`
	Body      string `json:"body,omitempty"`
	RefKind   string `json:"refKind,omitempty"` // ticket | access_request
	RefID     string `json:"refId,omitempty"`
	IsRead    bool   `json:"isRead"`
	CreatedMs int64  `json:"createdMs"`
	ReadMs    int64  `json:"readMs,omitempty"`
}

// InspectSchedule represents inspect_schedule.
type InspectSchedule struct {
	ID         string `json:"id"`
	AssetID    string `json:"assetId"`
	CronExpr   string `json:"cronExpr"`
	IsEnabled  bool   `json:"isEnabled"`
	WebhookURL string `json:"webhookUrl,omitempty"`
	LastRunMs  int64  `json:"lastRunMs"`
	CreatedMs  int64  `json:"createdMs"`
}

// InspectReport represents inspect_report.
type InspectReport struct {
	ID          string          `json:"id"`
	AssetID     string          `json:"assetId"`
	ScheduleID  string          `json:"scheduleId,omitempty"`
	Score       int             `json:"score"`
	SummaryTxt  string          `json:"summary"`
	ReportJSON  json.RawMessage `json:"report"`
	TriggeredBy string          `json:"triggeredBy"`
	CapturedMs  int64           `json:"capturedMs"`
}

// AuditLog represents audit_log.
type AuditLog struct {
	ID         string          `json:"id"`
	UserID     string          `json:"userId,omitempty"`
	Username   string          `json:"username"`
	AssetID    string          `json:"assetId,omitempty"`
	EnvTier    string          `json:"envTier,omitempty"`
	OpKind     string          `json:"opKind"`
	OpAction   string          `json:"opAction"`
	RiskLevel  string          `json:"riskLevel"`
	ClientIP   string          `json:"clientIp,omitempty"`
	DetailJSON json.RawMessage `json:"detail"`
	CreatedMs  int64           `json:"createdMs"`
	ChainSeq   int64           `json:"chainSeq,omitempty"`
	PrevHash   string          `json:"prevHash,omitempty"`
	RowHash    string          `json:"rowHash,omitempty"`
}

// AuditChainBrokenEntry describes a broken link or hash mismatch in audit_log.
type AuditChainBrokenEntry struct {
	ID           string `json:"id"`
	ChainSeq     int64  `json:"chainSeq"`
	Reason       string `json:"reason"`
	ExpectedHash string `json:"expectedHash,omitempty"`
	ActualHash   string `json:"actualHash,omitempty"`
}

// AuditChainVerifyReport summarizes the integrity check of the audit hash chain.
type AuditChainVerifyReport struct {
	Valid         bool                    `json:"valid"`
	CheckedRows   int                     `json:"checkedRows"`
	LegacyRows    int                     `json:"legacyRows"`
	FirstSeq      int64                   `json:"firstSeq"`
	LastSeq       int64                   `json:"lastSeq"`
	LastRowHash   string                  `json:"lastRowHash,omitempty"`
	BrokenEntries []AuditChainBrokenEntry `json:"brokenEntries"`
	VerifiedAtMs  int64                   `json:"verifiedAtMs"`
}

// SSHRecording represents ssh_recording.
type SSHRecording struct {
	ID         string `json:"id"`
	AssetID    string `json:"assetId"`
	UserID     string `json:"userId"`
	EnvTier    string `json:"envTier"`
	StorageKey string `json:"storageKey"`
	FileBytes  int64  `json:"fileBytes"`
	DurationMs int64  `json:"durationMs"`
	Truncated  bool   `json:"truncated"`
	StartedMs  int64  `json:"startedMs"`
	EndedMs    int64  `json:"endedMs"`
}

// SavedQuery represents saved_query (shared/private reusable SQL library item).
type SavedQuery struct {
	ID           string   `json:"id"`
	Title        string   `json:"title"`
	Description  string   `json:"description,omitempty"`
	SQLText      string   `json:"sql"`
	Tags         []string `json:"tags"`
	AssetID      string   `json:"assetId,omitempty"`
	DatabaseName string   `json:"database,omitempty"`
	Visibility   string   `json:"visibility"` // private | team
	CreatedBy    string   `json:"createdBy"`
	UpdatedMs    int64    `json:"updatedMs"`
}

// MigrationOptions configures cross-database background migration execution.
type MigrationOptions struct {
	IncludeDDL     bool `json:"includeDdl"`
	IncludeData    bool `json:"includeData"`
	DeferIndexesFK bool `json:"deferIndexesFk"`
	DryRun         bool `json:"dryRun"`
	MaxRowsPerTbl  int  `json:"maxRowsPerTable"`
}

// MigrationJob represents migration_job (server-side persisted cross-DB migration job).
type MigrationJob struct {
	ID            string           `json:"id"`
	JobName       string           `json:"jobName"`
	SourceAssetID string           `json:"sourceAssetId"`
	TargetAssetID string           `json:"targetAssetId"`
	SourceDB      string           `json:"sourceDb,omitempty"`
	TargetDB      string           `json:"targetDb,omitempty"`
	Tables        []string         `json:"tables"`
	Options       MigrationOptions `json:"options"`
	JobState      string           `json:"jobState"` // queued | running | completed | failed
	TotalTables   int              `json:"totalTables"`
	DoneTables    int              `json:"doneTables"`
	TotalRows     int64            `json:"totalRows"`
	MigratedRows  int64            `json:"migratedRows"`
	ProgressPct   int              `json:"progressPct"`
	Logs          []string         `json:"logs"`
	GeneratedSQL  string           `json:"generatedSql,omitempty"`
	ErrorMsg      string           `json:"errorMsg,omitempty"`
	CreatedBy     string           `json:"createdBy"`
	CreatedMs     int64            `json:"createdMs"`
	UpdatedMs     int64            `json:"updatedMs"`
}

// ExportJob represents export_job (server-side async masked query export task).
type ExportJob struct {
	ID           string `json:"id"`
	AssetID      string `json:"assetId"`
	DatabaseName string `json:"database,omitempty"`
	Format       string `json:"format"` // csv | jsonl | sql
	SQLText      string `json:"sql"`
	FilePath     string `json:"filePath,omitempty"`
	RowCount     int64  `json:"rowCount"`
	MaskCount    int    `json:"maskCount"`
	Status       string `json:"status"` // pending | running | completed | failed
	ErrorMsg     string `json:"errorMsg,omitempty"`
	CreatedBy    string `json:"createdBy"`
	CreatedMs    int64  `json:"createdMs"`
	UpdatedMs    int64  `json:"updatedMs"`
}

// ScheduledSQLJob represents scheduled_sql_job (cron-based scheduled SQL task).
type ScheduledSQLJob struct {
	ID           string `json:"id"`
	JobName      string `json:"jobName"`
	AssetID      string `json:"assetId"`
	DatabaseName string `json:"database,omitempty"`
	CronExpr     string `json:"cronExpr"`
	SQLText      string `json:"sql"`
	ChannelID    string `json:"channelId,omitempty"`
	Enabled      bool   `json:"enabled"`
	LastRunMs    int64  `json:"lastRunMs"`
	LastStatus   string `json:"lastStatus,omitempty"`
	LastSummary  string `json:"lastSummary,omitempty"`
	CreatedBy    string `json:"createdBy"`
	CreatedMs    int64  `json:"createdMs"`
}

// NotificationChannel represents notification_channel (webhook delivery target).
type NotificationChannel struct {
	ID          string `json:"id"`
	ChannelName string `json:"channelName"`
	ChannelType string `json:"channelType"` // feishu | dingtalk | wecom | webhook
	WebhookURL  string `json:"webhookUrl"`
	SecretToken string `json:"secretToken,omitempty"`
	Enabled     bool   `json:"enabled"`
	CreatedMs   int64  `json:"createdMs"`
}

// UserMFA represents user_mfa (encrypted TOTP MFA configuration per user).
type UserMFA struct {
	UserID     string `json:"userId"`
	SecretBlob string `json:"-"`
	Enabled    bool   `json:"enabled"`
	UpdatedMs  int64  `json:"updatedMs"`
}

// TicketSchedule represents ticket_schedule (maintenance-window scheduled ticket execution).
type TicketSchedule struct {
	TicketID    string `json:"ticketId"`
	ScheduledMs int64  `json:"scheduledMs"`
	WindowLabel string `json:"windowLabel,omitempty"`
	Status      string `json:"status"` // scheduled | executing | succeeded | failed | cancelled
	ErrorMsg    string `json:"errorMsg,omitempty"`
	ScheduledBy string `json:"scheduledBy"`
	UpdatedMs   int64  `json:"updatedMs"`
}

// SensitiveColumnTag represents sensitive_column_tag (column classification & dynamic masking policy).
type SensitiveColumnTag struct {
	ID             string   `json:"id"`
	AssetID        string   `json:"assetId"`
	AssetName      string   `json:"assetName,omitempty"`
	DatabaseName   string   `json:"databaseName"`
	SchemaName     string   `json:"schemaName"`
	TableName      string   `json:"tableName"`
	ColumnName     string   `json:"columnName"`
	Category       string   `json:"category"`       // phone | id_card | email | bank_card | credential | name | address | financial | custom
	SensitivityLvl string   `json:"sensitivityLvl"` // P1 | P2 | P3 | P4
	MaskAlgo       string   `json:"maskAlgo"`       // phone | email | id_card | bank_card | name | keep_ends | redact_full | hash_sha256 | nullify
	KeepPrefix     int      `json:"keepPrefix"`
	KeepSuffix     int      `json:"keepSuffix"`
	ExemptRoles    []string `json:"exemptRoles"`
	DetectSource   string   `json:"detectSource"` // auto_scan | sample_scan | manual
	Confidence     int      `json:"confidence"`
	Enabled        bool     `json:"enabled"`
	Remark         string   `json:"remark,omitempty"`
	UpdatedBy      string   `json:"updatedBy"`
	UpdatedMs      int64    `json:"updatedMs"`
}

// BreakGlassSession represents break_glass_session (time-bound emergency elevation window).
type BreakGlassSession struct {
	ID           string `json:"id"`
	SessionNo    string `json:"sessionNo"`
	UserID       string `json:"userId"`
	Username     string `json:"username"`
	AssetID      string `json:"assetId"`
	AssetName    string `json:"assetName,omitempty"`
	DriverKey    string `json:"driverKey,omitempty"`
	EnvTier      string `json:"envTier,omitempty"`
	DatabaseName string `json:"databaseName"`
	SchemaName   string `json:"schemaName"`
	AccessScope  string `json:"accessScope"` // comma-separated: write, ddl, unmask
	IncidentRef  string `json:"incidentRef"`
	Reason       string `json:"reason"`
	SessionState string `json:"sessionState"` // active | revoked | expired
	ReviewState  string `json:"reviewState"`  // pending | reviewed
	ReviewerID   string `json:"reviewerId,omitempty"`
	ReviewerName string `json:"reviewerName,omitempty"`
	ReviewNote   string `json:"reviewNote,omitempty"`
	MFAVerified  bool   `json:"mfaVerified"`
	StartedMs    int64  `json:"startedMs"`
	ExpireMs     int64  `json:"expireMs"`
	EndedMs      int64  `json:"endedMs"`
	ReviewedMs   int64  `json:"reviewedMs"`
}

// NotificationDeliveryLog represents notification_delivery_log (webhook/IM delivery trace).
type NotificationDeliveryLog struct {
	ID             string `json:"id"`
	ChannelID      string `json:"channelId"`
	ChannelName    string `json:"channelName"`
	ChannelType    string `json:"channelType"`
	EventKind      string `json:"eventKind"`
	RefID          string `json:"refId,omitempty"`
	Title          string `json:"title"`
	DeliveryState  string `json:"deliveryState"` // sent | failed
	HTTPCode       int    `json:"httpCode"`
	LatencyMs      int64  `json:"latencyMs"`
	ErrorMsg       string `json:"errorMsg,omitempty"`
	PayloadPreview string `json:"payloadPreview,omitempty"`
	CreatedMs      int64  `json:"createdMs"`
}

// OnlineDDLJob represents online_ddl_job (gh-ost / pt-osc / native online DDL run).
type OnlineDDLJob struct {
	ID           string   `json:"id"`
	TicketID     string   `json:"ticketId,omitempty"`
	AssetID      string   `json:"assetId"`
	AssetName    string   `json:"assetName,omitempty"`
	DatabaseName string   `json:"databaseName"`
	TableName    string   `json:"tableName"`
	AlterSQL     string   `json:"alterSql"`
	DDLTool      string   `json:"ddlTool"`  // gh-ost | pt-osc | native_online
	JobState     string   `json:"jobState"` // pending | running | paused | cutting_over | succeeded | failed | aborted
	ProgressPct  int      `json:"progressPct"`
	CopiedRows   int64    `json:"copiedRows"`
	TotalRows    int64    `json:"totalRows"`
	EtaSec       int      `json:"etaSec"`
	Throttled    bool     `json:"throttled"`
	MaxLoad      string   `json:"maxLoad,omitempty"`
	CriticalLoad string   `json:"criticalLoad,omitempty"`
	ChunkSize    int      `json:"chunkSize"`
	CutoverMode  string   `json:"cutoverMode"` // auto | manual
	SocketPath   string   `json:"socketPath,omitempty"`
	CmdPreview   string   `json:"cmdPreview,omitempty"`
	Logs         []string `json:"logs"`
	ErrorMsg     string   `json:"errorMsg,omitempty"`
	CreatedBy    string   `json:"createdBy"`
	CreatedMs    int64    `json:"createdMs"`
	UpdatedMs    int64    `json:"updatedMs"`
}

// WireProxyToken represents wire_proxy_token (zero-password ephemeral database proxy credential).
type WireProxyToken struct {
	ID           string `json:"id"`
	TokenPrefix  string `json:"tokenPrefix"`
	TokenHash    string `json:"-"`
	UserID       string `json:"userId"`
	Username     string `json:"username"`
	AssetID      string `json:"assetId"`
	AssetName    string `json:"assetName,omitempty"`
	DriverKey    string `json:"driverKey,omitempty"`
	EnvTier      string `json:"envTier,omitempty"`
	DatabaseName string `json:"databaseName"`
	AccessMode   string `json:"accessMode"`   // read | write
	ProtocolKind string `json:"protocolKind"` // postgresql | mysql | redis | tcp
	TokenState   string `json:"tokenState"`   // active | revoked | expired
	ExpireMs     int64  `json:"expireMs"`
	ConnCount    int    `json:"connCount"`
	LastUsedMs   int64  `json:"lastUsedMs"`
	CreatedMs    int64  `json:"createdMs"`
}

// EdgeAgent represents edge_agent (reverse WebSocket intranet gateway node).
type EdgeAgent struct {
	ID            string `json:"id"`
	AgentName     string `json:"agentName"`
	ZoneID        string `json:"zoneId"`
	TokenHash     string `json:"-"`
	AgentState    string `json:"agentState"` // offline | online | disabled
	AgentVer      string `json:"agentVer,omitempty"`
	HostName      string `json:"hostName,omitempty"`
	RemoteIP      string `json:"remoteIp,omitempty"`
	ActiveTunnels int    `json:"activeTunnels"`
	LastHBMs      int64  `json:"lastHbMs"`
	Remark        string `json:"remark,omitempty"`
	CreatedMs     int64  `json:"createdMs"`
	UpdatedMs     int64  `json:"updatedMs"`
}

// TicketDMLSnapshot captures pre-change rows and exact reverse SQL for UPDATE/DELETE tickets.
type TicketDMLSnapshot struct {
	ID           string `json:"id"`
	TicketID     string `json:"ticketId"`
	AssetID      string `json:"assetId"`
	DatabaseName string `json:"databaseName,omitempty"`
	SchemaName   string `json:"schemaName,omitempty"`
	TableName    string `json:"tableName"`
	Operation    string `json:"operation"` // UPDATE | DELETE
	RowCount     int    `json:"rowCount"`
	SnapshotBlob string `json:"-"`
	RollbackSQL  string `json:"rollbackSql"`
	CreatedMs    int64  `json:"createdMs"`
}

// ReleaseStage represents one environment step in a multi-environment ReleasePipeline.
type ReleaseStage struct {
	StageIndex  int    `json:"stageIndex"`
	StageName   string `json:"stageName"`
	EnvTier     string `json:"envTier"`
	AssetID     string `json:"assetId"`
	AssetName   string `json:"assetName,omitempty"`
	Database    string `json:"database,omitempty"`
	Schema      string `json:"schema,omitempty"`
	TicketID    string `json:"ticketId,omitempty"`
	TicketNo    string `json:"ticketNo,omitempty"`
	StageState  string `json:"stageState"` // pending | active | succeeded | failed | skipped
	ExecutedMs  int64  `json:"executedMs,omitempty"`
}

// ReleasePipeline coordinates multi-environment sequential SQL rollout.
type ReleasePipeline struct {
	ID           string         `json:"id"`
	ReleaseNo    string         `json:"releaseNo"`
	Title        string         `json:"title"`
	Description  string         `json:"description,omitempty"`
	TicketKind   string         `json:"ticketKind"`
	SQLScript    string         `json:"sqlScript"`
	Stages       []ReleaseStage `json:"stages"`
	CurStage     int            `json:"curStage"`
	ReleaseState string         `json:"releaseState"` // running | completed | failed | aborted
	CreatedBy    string         `json:"createdBy"`
	CreatedMs    int64          `json:"createdMs"`
	UpdatedMs    int64          `json:"updatedMs"`
}

// SchemaDriftDiff captures a single structural discrepancy between baseline and target schemas.
type SchemaDriftDiff struct {
	Kind        string `json:"kind"` // missing_table | extra_table | missing_column | extra_column | column_type_mismatch | nullable_mismatch
	Table       string `json:"table"`
	Column      string `json:"column,omitempty"`
	BaselineVal string `json:"baselineVal,omitempty"`
	TargetVal   string `json:"targetVal,omitempty"`
	Detail      string `json:"detail"`
}

// SchemaDriftCheck stores configuration and latest comparison results for structural drift monitoring.
type SchemaDriftCheck struct {
	ID              string            `json:"id"`
	Name            string            `json:"name"`
	BaselineAssetID string            `json:"baselineAssetId"`
	BaselineDB      string            `json:"baselineDb,omitempty"`
	BaselineSchema  string            `json:"baselineSchema,omitempty"`
	TargetAssetID   string            `json:"targetAssetId"`
	TargetDB        string            `json:"targetDb,omitempty"`
	TargetSchema    string            `json:"targetSchema,omitempty"`
	CronExpr        string            `json:"cronExpr,omitempty"`
	NotifyChannelID string            `json:"notifyChannelId,omitempty"`
	Enabled         bool              `json:"enabled"`
	LastState       string            `json:"lastState"` // clean | drifted | error | never
	LastDriftCount  int               `json:"lastDriftCount"`
	Diffs           []SchemaDriftDiff `json:"diffs"`
	LastRunMs       int64             `json:"lastRunMs"`
	CreatedBy       string            `json:"createdBy"`
	CreatedMs       int64             `json:"createdMs"`
	UpdatedMs       int64             `json:"updatedMs"`
}

// DataArchiveJob configures throttled archival and cleanup of historical table rows.
type DataArchiveJob struct {
	ID               string `json:"id"`
	Name             string `json:"name"`
	AssetID          string `json:"assetId"`
	DatabaseName     string `json:"databaseName,omitempty"`
	SchemaName       string `json:"schemaName,omitempty"`
	SourceTable      string `json:"sourceTable"`
	TargetTable      string `json:"targetTable"`
	TimeColumn       string `json:"timeColumn"`
	RetainDays       int    `json:"retainDays"`
	ExtraWhere       string `json:"extraWhere,omitempty"`
	BatchSize        int    `json:"batchSize"`
	SleepMs          int    `json:"sleepMs"`
	DeleteSource     bool   `json:"deleteSource"`
	CronExpr         string `json:"cronExpr,omitempty"`
	Enabled          bool   `json:"enabled"`
	LastState        string `json:"lastState"` // succeeded | dry_run | failed | never
	LastArchivedRows int64  `json:"lastArchivedRows"`
	LastDeletedRows  int64  `json:"lastDeletedRows"`
	LastError        string `json:"lastError,omitempty"`
	LastRunMs        int64  `json:"lastRunMs"`
	CreatedBy        string `json:"createdBy"`
	CreatedMs        int64  `json:"createdMs"`
	UpdatedMs        int64  `json:"updatedMs"`
}

// DataAccessPolicy defines row-level WHERE predicates and column-level denial rules.
type DataAccessPolicy struct {
	ID            string   `json:"id"`
	Name          string   `json:"name"`
	AssetID       string   `json:"assetId,omitempty"`
	DatabaseName  string   `json:"databaseName,omitempty"`
	SchemaName    string   `json:"schemaName,omitempty"`
	TableName     string   `json:"tableName,omitempty"`
	SubjectType   string   `json:"subjectType"` // role | user
	SubjectID     string   `json:"subjectId"`
	DeniedColumns []string `json:"deniedColumns"`
	RowFilterExpr string   `json:"rowFilterExpr,omitempty"`
	Enabled       bool     `json:"enabled"`
	CreatedBy     string   `json:"createdBy"`
	CreatedMs     int64    `json:"createdMs"`
	UpdatedMs     int64    `json:"updatedMs"`
}

// DistLock represents a lease row in sys_dist_lock used to coordinate HA replicas.
type DistLock struct {
	LockKey      string `json:"lockKey"`
	OwnerID      string `json:"ownerId"`
	LeaseUntilMs int64  `json:"leaseUntilMs"`
	UpdatedMs    int64  `json:"updatedMs"`
}

// GitOpsRepo represents a configured GitHub/GitLab SQL repository binding.
type GitOpsRepo struct {
	ID               string `json:"id"`
	RepoName         string `json:"repoName"`
	Provider         string `json:"provider"` // github | gitlab
	RepoURL          string `json:"repoUrl,omitempty"`
	TargetBranch     string `json:"targetBranch"`
	SQLPathGlob      string `json:"sqlPathGlob"`
	AssetID          string `json:"assetId"`
	AssetName        string `json:"assetName,omitempty"`
	DatabaseName     string `json:"databaseName,omitempty"`
	SchemaName       string `json:"schemaName,omitempty"`
	WebhookSecret    string `json:"webhookSecret,omitempty"`
	WebhookSecretSet bool   `json:"webhookSecretSet,omitempty"`
	CommentAPIToken  string `json:"commentApiToken,omitempty"`
	CommentTokenSet  bool   `json:"commentTokenSet,omitempty"`
	AutoCreateTicket bool   `json:"autoCreateTicket"`
	Enabled          bool   `json:"enabled"`
	CreatedMs        int64  `json:"createdMs"`
	UpdatedMs        int64  `json:"updatedMs"`
}

// GitOpsRun records one GitOps PR check or merge auto-ticket execution.
type GitOpsRun struct {
	ID           string          `json:"id"`
	RepoID       string          `json:"repoId"`
	RepoName     string          `json:"repoName"`
	EventType    string          `json:"eventType"` // pull_request | merge | simulate
	Branch       string          `json:"branch,omitempty"`
	CommitSHA    string          `json:"commitSha,omitempty"`
	PRNumber     string          `json:"prNumber,omitempty"`
	ActorName    string          `json:"actorName,omitempty"`
	FilesCount   int             `json:"filesCount"`
	PolicyStatus string          `json:"policyStatus"` // passed | warning | blocked
	Summary      string          `json:"summary"`
	ReportJSON   json.RawMessage `json:"report,omitempty"`
	TicketID     string          `json:"ticketId,omitempty"`
	TicketNo     string          `json:"ticketNo,omitempty"`
	CreatedMs    int64           `json:"createdMs"`
}

// PamRotationPolicy controls periodic automated password rotation for a database or SSH account.
type PamRotationPolicy struct {
	ID             string `json:"id"`
	AssetID        string `json:"assetId"`
	AssetName      string `json:"assetName,omitempty"`
	DriverKey      string `json:"driverKey,omitempty"`
	EnvTier        string `json:"envTier,omitempty"`
	AccountName    string `json:"accountName"`
	RotationDays   int    `json:"rotationDays"`
	PasswordLength int    `json:"passwordLength"`
	KickSessions   bool   `json:"kickSessions"`
	Enabled        bool   `json:"enabled"`
	LastRotatedMs  int64  `json:"lastRotatedMs"`
	LastStatus     string `json:"lastStatus,omitempty"`
	LastError      string `json:"lastError,omitempty"`
	NextDueMs      int64  `json:"nextDueMs"`
	CreatedMs      int64  `json:"createdMs"`
	UpdatedMs      int64  `json:"updatedMs"`
}

// PamRotationLog records an immutable password rotation attempt without ever storing secrets.
type PamRotationLog struct {
	ID             string `json:"id"`
	PolicyID       string `json:"policyId"`
	AssetID        string `json:"assetId"`
	AssetName      string `json:"assetName,omitempty"`
	AccountName    string `json:"accountName"`
	Status         string `json:"status"` // succeeded | failed
	Verified       bool   `json:"verified"`
	KickedSessions int    `json:"kickedSessions"`
	TriggeredBy    string `json:"triggeredBy"`
	Message        string `json:"message,omitempty"`
	RotatedMs      int64  `json:"rotatedMs"`
}

// BIReport represents a saved parameterized Mini BI report dashboard card.
type BIReport struct {
	ID              string          `json:"id"`
	ReportName      string          `json:"reportName"`
	Description     string          `json:"description,omitempty"`
	AssetID         string          `json:"assetId"`
	AssetName       string          `json:"assetName,omitempty"`
	DatabaseName    string          `json:"databaseName,omitempty"`
	SchemaName      string          `json:"schemaName,omitempty"`
	SQLText         string          `json:"sqlText"`
	ParamsJSON      json.RawMessage `json:"params"`
	ChartKind       string          `json:"chartKind"` // bar | line | area | pie | kpi | table
	ChartConfigJSON json.RawMessage `json:"chartConfig"`
	RefreshSec      int             `json:"refreshSec"`
	IsShared        bool            `json:"isShared"`
	ShareToken      string          `json:"shareToken,omitempty"`
	CreatedBy       string          `json:"createdBy"`
	CreatedMs       int64           `json:"createdMs"`
	UpdatedMs       int64           `json:"updatedMs"`
}

// GuacSession records one browser graphical bastion session (RDP/VNC via guacd).
type GuacSession struct {
	ID          string `json:"id"`
	AssetID     string `json:"assetId"`
	AssetName   string `json:"assetName"`
	Protocol    string `json:"protocol"` // rdp | vnc
	UserID      string `json:"userId"`
	Username    string `json:"username"`
	ClientIP    string `json:"clientIp,omitempty"`
	Status      string `json:"status"` // active | closed | terminated | error
	StartedMs   int64  `json:"startedMs"`
	EndedMs     int64  `json:"endedMs"`
	BytesIn     int64  `json:"bytesIn"`
	BytesOut    int64  `json:"bytesOut"`
	CloseReason string `json:"closeReason,omitempty"`
}

// BackupDrillPlan configures automated periodic backup restore & verification drills.
type BackupDrillPlan struct {
	ID              string `json:"id"`
	PlanName        string `json:"planName"`
	SourceAssetID   string `json:"sourceAssetId"`
	SourceAssetName string `json:"sourceAssetName,omitempty"`
	TargetAssetID   string `json:"targetAssetId,omitempty"`
	TargetAssetName string `json:"targetAssetName,omitempty"`
	SourceDB        string `json:"sourceDb,omitempty"`
	SourceSchema    string `json:"sourceSchema,omitempty"`
	DrillKind       string `json:"drillKind"` // sandbox_sqlite | target_asset
	VerifySQL       string `json:"verifySql,omitempty"`
	MinExpectedRows int    `json:"minExpectedRows"`
	IntervalHours   int    `json:"intervalHours"`
	Enabled         bool   `json:"enabled"`
	LastRunMs       int64  `json:"lastRunMs"`
	LastState       string `json:"lastState,omitempty"`
	LastRtoMs       int64  `json:"lastRtoMs"`
	NextDueMs       int64  `json:"nextDueMs"`
	CreatedMs       int64  `json:"createdMs"`
	UpdatedMs       int64  `json:"updatedMs"`
}

// BackupDrillRun stores an immutable backup recovery drill execution proof and RTO metrics.
type BackupDrillRun struct {
	ID             string          `json:"id"`
	PlanID         string          `json:"planId"`
	PlanName       string          `json:"planName"`
	SourceAssetID  string          `json:"sourceAssetId"`
	TargetAssetID  string          `json:"targetAssetId,omitempty"`
	RunState       string          `json:"runState"` // passed | failed
	RestoreMs      int64           `json:"restoreMs"`
	VerifyMs       int64           `json:"verifyMs"`
	RtoMs          int64           `json:"rtoMs"`
	TablesRestored int             `json:"tablesRestored"`
	RowsVerified   int64           `json:"rowsVerified"`
	TriggeredBy    string          `json:"triggeredBy"`
	Summary        string          `json:"summary,omitempty"`
	ReportJSON     json.RawMessage `json:"report,omitempty"`
	StartedMs      int64           `json:"startedMs"`
	FinishedMs     int64           `json:"finishedMs"`
}

func nullStr(s string) sql.NullString {
	if s == "" {
		return sql.NullString{}
	}
	return sql.NullString{String: s, Valid: true}
}

func boolToSmallInt(b bool) int {
	if b {
		return 1
	}
	return 0
}

func rawJSONOr(b json.RawMessage, fallback string) string {
	if len(b) == 0 {
		return fallback
	}
	return string(b)
}
