package db

import "encoding/json"

// AIChatSession stores one user's persisted AI workbench conversation.
type AIChatSession struct {
	ID           string          `json:"id"`
	UserID       string          `json:"userId"`
	Username     string          `json:"username"`
	Title        string          `json:"title"`
	AssetID      string          `json:"assetId,omitempty"`
	AssetName    string          `json:"assetName,omitempty"`
	DatabaseName string          `json:"database,omitempty"`
	SchemaName   string          `json:"schema,omitempty"`
	ModelID      string          `json:"modelId,omitempty"`
	MessagesJSON json.RawMessage `json:"messages"`
	UpdatedMs    int64           `json:"updatedMs"`
	CreatedMs    int64           `json:"createdMs"`
}

// AIChatAudit tracks usage, fallback, redaction, and estimated token volume of AI calls.
type AIChatAudit struct {
	ID              string `json:"id"`
	UserID          string `json:"userId"`
	Username        string `json:"username"`
	ModelID         string `json:"modelId,omitempty"`
	ModelName       string `json:"modelName,omitempty"`
	AssetID         string `json:"assetId,omitempty"`
	AssetName       string `json:"assetName,omitempty"`
	Mode            string `json:"mode"`
	Status          string `json:"status"` // ok | fallback | builtin | error
	FallbackFrom    string `json:"fallbackFrom,omitempty"`
	RedactedCount   int    `json:"redactedCount"`
	EstPromptTokens int    `json:"estPromptTokens"`
	EstOutputTokens int    `json:"estOutputTokens"`
	ElapsedMs       int64  `json:"elapsedMs"`
	CreatedMs       int64  `json:"createdMs"`
}
