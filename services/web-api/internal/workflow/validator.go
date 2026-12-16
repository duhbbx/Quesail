package workflow

import (
	"fmt"
	"strings"
)

// ValidationIssue describes a single DAG validation error.
type ValidationIssue struct {
	Code    string `json:"code"`
	NodeID  string `json:"nodeId,omitempty"`
	Message string `json:"message"`
}

// ValidationResult summarizes React Flow DAG validation.
type ValidationResult struct {
	Valid  bool              `json:"valid"`
	Issues []ValidationIssue `json:"issues"`
}

// ValidateGraph enforces acyclicity, Start->End reachability, exclusive gateway default branches,
// and approval node configuration rules before publishing or binding a workflow.
func ValidateGraph(g Graph) ValidationResult {
	var issues []ValidationIssue
	addIssue := func(code, nodeID, msg string) {
		issues = append(issues, ValidationIssue{Code: code, NodeID: nodeID, Message: msg})
	}

	if len(g.Nodes) == 0 {
		addIssue("empty_graph", "", "审批流程图不能为空")
		return ValidationResult{Valid: false, Issues: issues}
	}

	nodeByID := make(map[string]Node, len(g.Nodes))
	var starts []Node
	var ends []Node

	for _, n := range g.Nodes {
		if strings.TrimSpace(n.ID) == "" {
			addIssue("missing_node_id", "", "存在缺少 ID 的节点")
			continue
		}
		if _, dup := nodeByID[n.ID]; dup {
			addIssue("duplicate_node_id", n.ID, fmt.Sprintf("节点 ID 重复: %s", n.ID))
			continue
		}
		nodeByID[n.ID] = n
		kind := n.EffectiveKind()
		switch kind {
		case NodeStart:
			starts = append(starts, n)
		case NodeEnd:
			ends = append(ends, n)
		case NodeApproval:
			mode := strings.ToLower(strings.TrimSpace(n.Data.Mode))
			if mode == "" {
				mode = ApprovalSingle
			}
			if mode != ApprovalSingle && mode != ApprovalAll && mode != ApprovalAny {
				addIssue("invalid_approval_mode", n.ID, fmt.Sprintf("审批节点 %s 模式无效: %s", n.ID, n.Data.Mode))
			}
			if len(n.Data.AssigneeRoles) == 0 && len(n.Data.AssigneeUsers) == 0 && !n.Data.ProjectOwner {
				addIssue("missing_approver", n.ID, fmt.Sprintf("审批节点 %s 未配置审批人或角色", n.ID))
			}
		case NodePolicyCheck, NodeCondition, NodeNotify, NodeExecute:
		default:
			addIssue("unknown_node_type", n.ID, fmt.Sprintf("未知节点类型 %q", n.EffectiveKind()))
		}
	}

	if len(starts) != 1 {
		addIssue("invalid_start_count", "", fmt.Sprintf("流程图必须且只能包含 1 个触发起点节点（当前 %d 个）", len(starts)))
	}
	if len(ends) < 1 {
		addIssue("missing_end_node", "", "流程图至少需要 1 个结束节点")
	}

	outEdges := make(map[string][]Edge, len(g.Nodes))
	inEdges := make(map[string][]Edge, len(g.Nodes))
	inDegree := make(map[string]int, len(g.Nodes))
	for id := range nodeByID {
		inDegree[id] = 0
	}

	for _, e := range g.Edges {
		if _, ok := nodeByID[e.Source]; !ok {
			addIssue("invalid_edge_source", e.Source, fmt.Sprintf("连线起点节点不存在: %s", e.Source))
			continue
		}
		if _, ok := nodeByID[e.Target]; !ok {
			addIssue("invalid_edge_target", e.Target, fmt.Sprintf("连线终点节点不存在: %s", e.Target))
			continue
		}
		if e.Source == e.Target {
			addIssue("self_loop", e.Source, fmt.Sprintf("节点 %s 不能连接自身形成环路", e.Source))
			continue
		}
		outEdges[e.Source] = append(outEdges[e.Source], e)
		inEdges[e.Target] = append(inEdges[e.Target], e)
		inDegree[e.Target]++
	}

	// Cycle detection via Kahn's topological sort.
	queue := make([]string, 0, len(nodeByID))
	for id, deg := range inDegree {
		if deg == 0 {
			queue = append(queue, id)
		}
	}
	visitedTopo := 0
	for len(queue) > 0 {
		cur := queue[0]
		queue = queue[1:]
		visitedTopo++
		for _, e := range outEdges[cur] {
			inDegree[e.Target]--
			if inDegree[e.Target] == 0 {
				queue = append(queue, e.Target)
			}
		}
	}
	if visitedTopo != len(nodeByID) {
		for id, deg := range inDegree {
			if deg > 0 {
				addIssue("cycle_detected", id, fmt.Sprintf("检测到审批流环路，涉及节点 %s", id))
				break
			}
		}
	}

	// Exclusive gateway (condition) must have >=2 outgoing edges and at least 1 default branch.
	for id, n := range nodeByID {
		if n.EffectiveKind() == NodeCondition {
			outs := outEdges[id]
			if len(outs) < 2 {
				addIssue("condition_branch_count", id, fmt.Sprintf("条件分支节点 %s 至少需要 2 条输出分支", id))
			}
			hasDefault := false
			for _, e := range outs {
				if e.IsDefaultBranch() {
					hasDefault = true
					break
				}
			}
			if !hasDefault {
				addIssue("missing_default_branch", id, fmt.Sprintf("条件分支节点 %s 必须包含一条默认/兜底分支", id))
			}
		}
	}

	// Reachability from Start -> every node, and every node -> at least one End.
	if len(starts) == 1 {
		startID := starts[0].ID
		forwardVisited := bfsReach(startID, outEdges)
		for id := range nodeByID {
			if !forwardVisited[id] {
				addIssue("unreachable_node", id, fmt.Sprintf("节点 %s 无法从起点到达", id))
			}
		}
	}
	if len(ends) >= 1 {
		// Reverse BFS from all End nodes.
		revAdj := make(map[string][]Edge, len(nodeByID))
		for id, ins := range inEdges {
			for _, e := range ins {
				revAdj[id] = append(revAdj[id], Edge{Source: id, Target: e.Source})
			}
		}
		canReachEnd := map[string]bool{}
		for _, endNode := range ends {
			vis := bfsReach(endNode.ID, revAdj)
			for k := range vis {
				canReachEnd[k] = true
			}
		}
		for id := range nodeByID {
			if !canReachEnd[id] {
				addIssue("dead_end_node", id, fmt.Sprintf("节点 %s 无法到达任何结束节点", id))
			}
		}
	}

	return ValidationResult{
		Valid:  len(issues) == 0,
		Issues: issues,
	}
}

func bfsReach(start string, adj map[string][]Edge) map[string]bool {
	vis := map[string]bool{start: true}
	q := []string{start}
	for len(q) > 0 {
		cur := q[0]
		q = q[1:]
		for _, e := range adj[cur] {
			if !vis[e.Target] {
				vis[e.Target] = true
				q = append(q, e.Target)
			}
		}
	}
	return vis
}
