package db

import "encoding/json"

// ERModelProject represents a persisted .qmodel offline ER engineering project.
type ERModelProject struct {
	ID           string          `json:"id"`
	ModelName    string          `json:"modelName"`
	DriverKey    string          `json:"driverKey"`
	DatabaseName string          `json:"databaseName"`
	SchemaName   string          `json:"schemaName"`
	Description  string          `json:"description"`
	VersionNo    int             `json:"versionNo"`
	ModelJSON    json.RawMessage `json:"modelJson"`
	CreatedBy    string          `json:"createdBy"`
	CreatedMs    int64           `json:"createdMs"`
	UpdatedMs    int64           `json:"updatedMs"`
}

// ERModelSnapshot stores an immutable historical snapshot of a .qmodel project for version diffing.
type ERModelSnapshot struct {
	ID        string          `json:"id"`
	ModelID   string          `json:"modelId"`
	VersionNo int             `json:"versionNo"`
	Note      string          `json:"note"`
	ModelJSON json.RawMessage `json:"modelJson"`
	CreatedBy string          `json:"createdBy"`
	CreatedMs int64           `json:"createdMs"`
}

// OrgSyncRun records one IM/directory organization synchronization execution and offboarding revocations.
type OrgSyncRun struct {
	ID              string `json:"id"`
	Provider        string `json:"provider"`
	TriggerMode     string `json:"triggerMode"`
	TotalFetched    int    `json:"totalFetched"`
	CreatedUsers    int    `json:"createdUsers"`
	UpdatedUsers    int    `json:"updatedUsers"`
	DisabledUsers   int    `json:"disabledUsers"`
	RevokedGrants   int    `json:"revokedGrants"`
	RevokedSessions int    `json:"revokedSessions"`
	Status          string `json:"status"`
	Detail          string `json:"detail"`
	ActorUsername   string `json:"actorUsername"`
	CreatedMs       int64  `json:"createdMs"`
}

// JITRevocationLog records automatic or manual expiration + session termination of a Break-Glass JIT grant.
type JITRevocationLog struct {
	ID             string `json:"id"`
	SessionID      string `json:"sessionId"`
	SessionNo      string `json:"sessionNo"`
	UserID         string `json:"userId"`
	Username       string `json:"username"`
	AssetID        string `json:"assetId"`
	AssetName      string `json:"assetName"`
	Reason         string `json:"reason"`
	KilledSessions int    `json:"killedSessions"`
	KillDetails    string `json:"killDetails"`
	RevokedBy      string `json:"revokedBy"`
	RevokedMs      int64  `json:"revokedMs"`
}

// AIOpsIncidentReport persists an automated fault attribution run and read-only remediation draft.
type AIOpsIncidentReport struct {
	ID             string          `json:"id"`
	AssetID        string          `json:"assetId"`
	AssetName      string          `json:"assetName"`
	TriggerKind    string          `json:"triggerKind"`
	Severity       string          `json:"severity"`
	Summary        string          `json:"summary"`
	RootCausesJSON json.RawMessage `json:"rootCauses"`
	DraftsJSON     json.RawMessage `json:"mitigationDrafts"`
	EvidenceJSON   json.RawMessage `json:"evidence"`
	CreatedBy      string          `json:"createdBy"`
	CreatedMs      int64           `json:"createdMs"`
}
