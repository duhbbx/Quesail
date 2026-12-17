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
	AccessMode   string `json:"accessMode"`   // read | write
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
	AccessMode     string          `json:"accessMode"`  // read | write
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
	ID             string          `json:"id"`
	EnvTier        string          `json:"envTier"` // dev | test | prod
	WatermarkOn    bool            `json:"watermarkOn"`
	WatermarkText  string          `json:"watermarkText,omitempty"`
	RequireTicket  bool            `json:"requireTicket"`
	AllowDirectDDL bool            `json:"allowDirectDdl"`
	SSHRecDefault  bool            `json:"sshRecDefault"`
	ExportRowCap   int             `json:"exportRowCap"`
	PolicyJSON     json.RawMessage `json:"policy"`
	UpdatedMs      int64           `json:"updatedMs"`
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
	Decision     string `json:"decision"` // approve | reject | transfer | comment
	Remark     string `json:"remark,omitempty"`
	DecidedMs  int64  `json:"decidedMs"`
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
