package workflow

import (
	"slices"
	"strings"
)

// EvalContext supplies ticket attributes used to evaluate condition gateway edges.
type EvalContext struct {
	EnvTier        string
	TicketKind     string
	RiskLevel      string
	HasDDL         bool
	StatementCount int
}

// StepResult describes the workflow position after advancing through non-blocking nodes.
type StepResult struct {
	CurrentNodeID string
	NodeKind      string
	VisitedNodes  []string
	WaitingState  string // pending | approved
	AutoExecute   bool
}

// AdvanceFromStart traverses from the Start node through automatic nodes (policy_check, condition, notify)
// until pausing at an approval node, execute node, or end node.
func AdvanceFromStart(g Graph, eval EvalContext) StepResult {
	for _, n := range g.Nodes {
		if n.EffectiveKind() == NodeStart {
			return advanceFrom(g, n.ID, eval)
		}
	}
	return StepResult{WaitingState: "approved"}
}

// AdvanceAfterNode moves past a completed node (such as an approved approval node).
func AdvanceAfterNode(g Graph, nodeID string, eval EvalContext) StepResult {
	nextID := pickNextNode(g, nodeID, eval)
	if nextID == "" {
		return StepResult{WaitingState: "approved"}
	}
	return advanceFrom(g, nextID, eval)
}

func advanceFrom(g Graph, startNodeID string, eval EvalContext) StepResult {
	nodeMap := make(map[string]Node, len(g.Nodes))
	for _, n := range g.Nodes {
		nodeMap[n.ID] = n
	}

	curID := startNodeID
	var visited []string
	// Safety bound <= len(nodes) on acyclic DAGs.
	for step := 0; step <= len(g.Nodes)+1; step++ {
		n, ok := nodeMap[curID]
		if !ok {
			return StepResult{VisitedNodes: visited, WaitingState: "approved"}
		}
		visited = append(visited, n.ID)
		switch n.EffectiveKind() {
		case NodeApproval:
			return StepResult{
				CurrentNodeID: n.ID,
				NodeKind:      NodeApproval,
				VisitedNodes:  visited,
				WaitingState:  "pending",
			}
		case NodeExecute:
			auto := strings.EqualFold(n.Data.ExecMode, "auto")
			return StepResult{
				CurrentNodeID: n.ID,
				NodeKind:      NodeExecute,
				VisitedNodes:  visited,
				WaitingState:  "approved",
				AutoExecute:   auto,
			}
		case NodeEnd:
			return StepResult{
				CurrentNodeID: n.ID,
				NodeKind:      NodeEnd,
				VisitedNodes:  visited,
				WaitingState:  "approved",
			}
		default:
			// start, policy_check, condition, notify advance automatically.
			nextID := pickNextNode(g, curID, eval)
			if nextID == "" {
				return StepResult{
					CurrentNodeID: curID,
					NodeKind:      n.EffectiveKind(),
					VisitedNodes:  visited,
					WaitingState:  "approved",
				}
			}
			curID = nextID
		}
	}
	return StepResult{VisitedNodes: visited, WaitingState: "approved"}
}

// FindNode returns a node by ID in the graph.
func FindNode(g Graph, nodeID string) (Node, bool) {
	for _, n := range g.Nodes {
		if n.ID == nodeID {
			return n, true
		}
	}
	return Node{}, false
}

func pickNextNode(g Graph, nodeID string, eval EvalContext) string {
	var outs []Edge
	for _, e := range g.Edges {
		if e.Source == nodeID {
			outs = append(outs, e)
		}
	}
	if len(outs) == 0 {
		return ""
	}
	if len(outs) == 1 {
		return outs[0].Target
	}
	var defaultTarget string
	for _, e := range outs {
		if e.IsDefaultBranch() {
			if defaultTarget == "" {
				defaultTarget = e.Target
			}
			continue
		}
		if edgeMatches(e.Data, eval) {
			return e.Target
		}
	}
	if defaultTarget != "" {
		return defaultTarget
	}
	return outs[0].Target
}

// MatchTicketKind reports whether a ticket kind satisfies workflow template or gateway filters.
// Legacy "sql_change" filters match "sql_change", "ddl_change", and "dml_change".
func MatchTicketKind(ruleKinds []string, ticketKind string) bool {
	tk := strings.ToLower(strings.TrimSpace(ticketKind))
	for _, raw := range ruleKinds {
		rk := strings.ToLower(strings.TrimSpace(raw))
		if rk == "" {
			continue
		}
		if rk == tk {
			return true
		}
		if rk == "sql_change" && (tk == "ddl_change" || tk == "dml_change" || tk == "sql_change") {
			return true
		}
	}
	return false
}

func edgeMatches(d EdgeData, eval EvalContext) bool {
	hasConstraint := false
	if len(d.EnvTiers) > 0 {
		hasConstraint = true
		if !slices.ContainsFunc(d.EnvTiers, func(s string) bool { return strings.EqualFold(s, eval.EnvTier) }) {
			return false
		}
	}
	if len(d.TicketKinds) > 0 {
		hasConstraint = true
		if !MatchTicketKind(d.TicketKinds, eval.TicketKind) {
			return false
		}
	}
	if len(d.RiskLevels) > 0 {
		hasConstraint = true
		if !slices.ContainsFunc(d.RiskLevels, func(s string) bool { return strings.EqualFold(s, eval.RiskLevel) }) {
			return false
		}
	}
	if d.RequireDDL != nil {
		hasConstraint = true
		if *d.RequireDDL != eval.HasDDL {
			return false
		}
	}
	if d.MinStatements > 0 {
		hasConstraint = true
		if eval.StatementCount < d.MinStatements {
			return false
		}
	}
	return hasConstraint
}
