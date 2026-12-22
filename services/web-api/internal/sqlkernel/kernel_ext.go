package sqlkernel

import (
	"encoding/json"
	"fmt"
)

// RegisterDialectManifestResponse matches quesail_sql_register_dialect_manifest JSON output.
type RegisterDialectManifestResponse struct {
	OK         bool   `json:"ok"`
	ABIVersion uint32 `json:"abiVersion,omitempty"`
	ID         string `json:"id,omitempty"`
	Registered bool   `json:"registered,omitempty"`
	Error      string `json:"error,omitempty"`
}

// ApplyRewritePackRequest specifies inputs for quesail_sql_apply_rewrite_pack.
type ApplyRewritePackRequest struct {
	SourceDialect string `json:"sourceDialect"`
	TargetDialect string `json:"targetDialect"`
	SQL           string `json:"sql"`
	RulePackJSON  string `json:"rulePackJson"`
}

// RewriteAppliedEdit describes one rewrite edit applied by the rule pack engine.
type RewriteAppliedEdit struct {
	Begin       int    `json:"begin"`
	End         int    `json:"end"`
	Replacement string `json:"replacement"`
	RuleID      string `json:"ruleId"`
	Title       string `json:"title"`
	Priority    int    `json:"priority"`
	Note        string `json:"note"`
}

// RewriteSkippedConflict describes an overlapping rule edit skipped during conflict resolution.
type RewriteSkippedConflict struct {
	Begin             int    `json:"begin"`
	End               int    `json:"end"`
	RuleID            string `json:"ruleId"`
	Title             string `json:"title"`
	ConflictingRuleID string `json:"conflictingRuleId"`
	Reason            string `json:"reason"`
}

// ApplyRewritePackResponse matches quesail_sql_apply_rewrite_pack JSON output.
type ApplyRewritePackResponse struct {
	OK               bool                     `json:"ok"`
	ABIVersion       uint32                   `json:"abiVersion,omitempty"`
	SourceDialect    string                   `json:"sourceDialect,omitempty"`
	TargetDialect    string                   `json:"targetDialect,omitempty"`
	RewrittenSQL     string                   `json:"rewrittenSql,omitempty"`
	AppliedEdits     []RewriteAppliedEdit     `json:"appliedEdits,omitempty"`
	SkippedConflicts []RewriteSkippedConflict `json:"skippedConflicts,omitempty"`
	Diagnostics      []Diagnostic             `json:"diagnostics,omitempty"`
	Error            string                   `json:"error,omitempty"`
}

// RegisterDialectManifest parses and registers a custom JSON dialect manifest into DialectRegistry.
func (c *Client) RegisterDialectManifest(manifestJSON string) (*RegisterDialectManifestResponse, error) {
	if !c.Available() {
		return nil, ErrUnavailable
	}
	raw, err := registerDialectManifestNative(manifestJSON)
	if err != nil {
		return nil, err
	}
	var resp RegisterDialectManifestResponse
	if err := json.Unmarshal(raw, &resp); err != nil {
		return nil, fmt.Errorf("sqlkernel: invalid register_dialect_manifest JSON: %w", err)
	}
	return &resp, nil
}

// ApplyRewritePack applies a declarative rewrite rule pack JSON conflict-free across dialects.
func (c *Client) ApplyRewritePack(req ApplyRewritePackRequest) (*ApplyRewritePackResponse, error) {
	if !c.Available() {
		return nil, ErrUnavailable
	}
	raw, err := applyRewritePackNative(req.SourceDialect, req.TargetDialect, req.SQL, req.RulePackJSON)
	if err != nil {
		return nil, err
	}
	var resp ApplyRewritePackResponse
	if err := json.Unmarshal(raw, &resp); err != nil {
		return nil, fmt.Errorf("sqlkernel: invalid apply_rewrite_pack JSON: %w", err)
	}
	return &resp, nil
}
