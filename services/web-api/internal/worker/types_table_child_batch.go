package worker

// TableChildBatchParams configures worker.table_child_batch.
type TableChildBatchParams struct {
	RequestID    string   `json:"requestId,omitempty"`
	TenantUserID string   `json:"tenantUserId,omitempty"`
	Profile      Profile  `json:"profile"`
	Database     string   `json:"database,omitempty"`
	Schema       string   `json:"schema,omitempty"`
	Table        string   `json:"table"`
	Kind         string   `json:"kind"` // "index" | "foreignKey"
	Names        []string `json:"names"`
	Action       string   `json:"action"` // "ddl_create" | "ddl_alter" | "ddl_drop" | "drop"
}

// TableChildBatchResult is returned by worker.table_child_batch.
type TableChildBatchResult struct {
	OK         bool     `json:"ok"`
	Action     string   `json:"action"`
	Kind       string   `json:"kind"`
	Table      string   `json:"table"`
	Count      int      `json:"count,omitempty"`
	SQL        string   `json:"sql,omitempty"`
	Removed    []string `json:"removed,omitempty"`
	RolledBack bool     `json:"rolledBack,omitempty"`
	Error      string   `json:"error,omitempty"`
}
