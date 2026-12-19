package db

// AIGlossaryEntry stores team business metrics, table notes, and SQL conventions for RAG injection.
type AIGlossaryEntry struct {
	ID         string `json:"id"`
	Term       string `json:"term"`
	Aliases    string `json:"aliases,omitempty"`
	Category   string `json:"category"` // metric | table_note | sql_rule | term
	Definition string `json:"definition"`
	SQLSnippet string `json:"sqlSnippet,omitempty"`
	AssetID    string `json:"assetId,omitempty"` // empty = global
	Tags       string `json:"tags,omitempty"`
	Enabled    bool   `json:"enabled"`
	CreatedBy  string `json:"createdBy"`
	UpdatedMs  int64  `json:"updatedMs"`
	CreatedMs  int64  `json:"createdMs"`
}

// MCPTokenGuard stores CIDR allowlist and per-minute rate limits for an MCP token.
type MCPTokenGuard struct {
	TokenID      string   `json:"tokenId"`
	AllowedCIDRs []string `json:"allowedCidrs"`
	RateLimitRPM int      `json:"rateLimitRpm"`
}
