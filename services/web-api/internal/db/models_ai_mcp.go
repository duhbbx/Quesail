package db

// MCPToken represents an administrator-issued scoped Bearer token for the Web MCP server.
type MCPToken struct {
	ID              string   `json:"id"`
	Name            string   `json:"name"`
	UserID          string   `json:"userId"`
	Username        string   `json:"username"`
	TokenPrefix     string   `json:"tokenPrefix"`
	TokenHash       string   `json:"-"`
	MaxPermission   string   `json:"maxPermission"` // schema | read_only | data_write | full_access
	AllowedAssetIDs []string `json:"allowedAssetIds"`
	ExpireMs        int64    `json:"expireMs"`
	LastUsedMs      int64    `json:"lastUsedMs"`
	Revoked         bool     `json:"revoked"`
	CreatedBy       string   `json:"createdBy"`
	CreatedMs       int64    `json:"createdMs"`
}

// MCPAuditRecord captures one Web MCP tool invocation or authorization denial.
type MCPAuditRecord struct {
	ID           string `json:"id"`
	Transport    string `json:"transport"`
	ClientName   string `json:"clientName"`
	UserID       string `json:"userId"`
	Username     string `json:"username"`
	TokenID      string `json:"tokenId,omitempty"`
	ToolName     string `json:"toolName"`
	AssetID      string `json:"assetId,omitempty"`
	AssetName    string `json:"assetName,omitempty"`
	DatabaseName string `json:"databaseName,omitempty"`
	Status       string `json:"status"` // ok | denied | error
	Summary      string `json:"summary,omitempty"`
	ElapsedMs    int64  `json:"elapsedMs"`
	CreatedMs    int64  `json:"createdMs"`
}
