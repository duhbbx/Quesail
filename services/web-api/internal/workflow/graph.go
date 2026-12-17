// Package workflow implements React Flow DAG validation, version snapshotting, and runtime routing.
package workflow

import (
	"encoding/json"
	"strings"
)

// NodeKind enumerates supported visual workflow node types.
const (
	NodeStart       = "start"
	NodePolicyCheck = "policy_check"
	NodeCondition   = "condition"
	NodeApproval    = "approval"
	NodeNotify      = "notify"
	NodeExecute     = "execute"
	NodeEnd         = "end"
)

// ApprovalMode defines how multiple approvers on an approval node resolve.
const (
	ApprovalSingle = "single"
	ApprovalAll    = "all" // 会签
	ApprovalAny    = "any" // 或签
)

// Graph represents a React Flow workflow DAG JSON snapshot.
type Graph struct {
	Nodes []Node `json:"nodes"`
	Edges []Edge `json:"edges"`
}

// Node represents a React Flow node.
type Node struct {
	ID       string          `json:"id"`
	Type     string          `json:"type"`
	Position json.RawMessage `json:"position,omitempty"`
	Data     NodeData        `json:"data"`
}

// EffectiveKind returns the normalized node kind from Type or Data.Kind.
func (n Node) EffectiveKind() string {
	k := strings.ToLower(strings.TrimSpace(n.Data.Kind))
	if k == "" {
		k = strings.ToLower(strings.TrimSpace(n.Type))
	}
	if k == "cc_notify" {
		return NodeNotify
	}
	return k
}

// NodeData configures node behavior in the workflow engine.
type NodeData struct {
	Kind          string   `json:"kind,omitempty"`
	Label         string   `json:"label,omitempty"`
	Mode          string   `json:"mode,omitempty"`          // single | all | any
	ApprovalMode  string   `json:"approvalMode,omitempty"`  // frontend alias for Mode
	AssigneeRoles []string `json:"assigneeRoles,omitempty"` // e.g. ["dba", "reviewer"]
	ApproverRoles []string `json:"approverRoles,omitempty"` // frontend alias for AssigneeRoles
	AssigneeUsers []string `json:"assigneeUsers,omitempty"` // specific user IDs
	ProjectOwner  bool     `json:"projectOwner,omitempty"`
	ExecMode      string   `json:"execMode,omitempty"`      // manual | auto | scheduled
	WebhookURL    string   `json:"webhookUrl,omitempty"`    // for notify node
	CCChannel     string   `json:"ccChannel,omitempty"`     // webhook | email
	CCTarget      string   `json:"ccTarget,omitempty"`
	ConditionExpr string   `json:"conditionExpr,omitempty"`
}

// EffectiveMode returns the normalized approval resolution mode.
func (d NodeData) EffectiveMode() string {
	m := strings.ToLower(strings.TrimSpace(d.Mode))
	if m == "" {
		m = strings.ToLower(strings.TrimSpace(d.ApprovalMode))
	}
	if m == "" {
		return ApprovalSingle
	}
	return m
}

// EffectiveAssigneeRoles returns configured approver role codes across canonical and alias fields.
func (d NodeData) EffectiveAssigneeRoles() []string {
	if len(d.AssigneeRoles) > 0 {
		return d.AssigneeRoles
	}
	return d.ApproverRoles
}

// Edge represents a directed transition between React Flow nodes.
type Edge struct {
	ID     string   `json:"id"`
	Source string   `json:"source"`
	Target string   `json:"target"`
	Label  string   `json:"label,omitempty"`
	Data   EdgeData `json:"data,omitempty"`
}

// EdgeData defines condition predicates for exclusive gateway branches.
type EdgeData struct {
	IsDefault      bool     `json:"isDefault,omitempty"`
	EnvTiers       []string `json:"envTiers,omitempty"`
	TicketKinds    []string `json:"ticketKinds,omitempty"`
	RiskLevels     []string `json:"riskLevels,omitempty"`
	RequireDDL     *bool    `json:"requireDdl,omitempty"`
	MinStatements  int      `json:"minStatements,omitempty"`
}

// IsDefaultBranch reports whether an edge acts as the mandatory gateway fallback branch.
func (e Edge) IsDefaultBranch() bool {
	if e.Data.IsDefault {
		return true
	}
	lbl := strings.ToLower(strings.TrimSpace(e.Label))
	return lbl == "default" || lbl == "默认" || lbl == "兜底"
}

// ParseGraph unmarshals a React Flow JSON graph.
func ParseGraph(raw json.RawMessage) (Graph, error) {
	var g Graph
	if len(raw) == 0 {
		return g, nil
	}
	err := json.Unmarshal(raw, &g)
	return g, err
}
