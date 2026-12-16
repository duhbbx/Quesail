package workflow

import "testing"

func TestValidateGraphRules(t *testing.T) {
	valid := Graph{
		Nodes: []Node{
			{ID: "s", Type: NodeStart},
			{ID: "c", Type: NodeCondition},
			{ID: "a1", Type: NodeApproval, Data: NodeData{Mode: ApprovalAll, AssigneeRoles: []string{"dba"}}},
			{ID: "a2", Type: NodeApproval, Data: NodeData{Mode: ApprovalSingle, AssigneeRoles: []string{"reviewer"}}},
			{ID: "e", Type: NodeEnd},
		},
		Edges: []Edge{
			{ID: "e1", Source: "s", Target: "c"},
			{ID: "e2", Source: "c", Target: "a1", Data: EdgeData{EnvTiers: []string{"prod"}}},
			{ID: "e3", Source: "c", Target: "a2", Data: EdgeData{IsDefault: true}},
			{ID: "e4", Source: "a1", Target: "e"},
			{ID: "e5", Source: "a2", Target: "e"},
		},
	}
	if res := ValidateGraph(valid); !res.Valid {
		t.Fatalf("expected valid DAG, got issues: %+v", res.Issues)
	}

	// Cycle detection.
	cyclic := Graph{
		Nodes: []Node{
			{ID: "s", Type: NodeStart},
			{ID: "a1", Type: NodeApproval, Data: NodeData{AssigneeRoles: []string{"dba"}}},
			{ID: "a2", Type: NodeApproval, Data: NodeData{AssigneeRoles: []string{"reviewer"}}},
			{ID: "e", Type: NodeEnd},
		},
		Edges: []Edge{
			{ID: "1", Source: "s", Target: "a1"},
			{ID: "2", Source: "a1", Target: "a2"},
			{ID: "3", Source: "a2", Target: "a1"},
			{ID: "4", Source: "a2", Target: "e"},
		},
	}
	resCycle := ValidateGraph(cyclic)
	if resCycle.Valid {
		t.Fatalf("expected cyclic graph to fail validation")
	}

	// Missing default branch on exclusive gateway.
	noDefault := Graph{
		Nodes: []Node{
			{ID: "s", Type: NodeStart},
			{ID: "c", Type: NodeCondition},
			{ID: "a1", Type: NodeApproval, Data: NodeData{AssigneeRoles: []string{"dba"}}},
			{ID: "a2", Type: NodeApproval, Data: NodeData{AssigneeRoles: []string{"reviewer"}}},
			{ID: "e", Type: NodeEnd},
		},
		Edges: []Edge{
			{ID: "1", Source: "s", Target: "c"},
			{ID: "2", Source: "c", Target: "a1", Data: EdgeData{EnvTiers: []string{"prod"}}},
			{ID: "3", Source: "c", Target: "a2", Data: EdgeData{EnvTiers: []string{"test"}}},
			{ID: "4", Source: "a1", Target: "e"},
			{ID: "5", Source: "a2", Target: "e"},
		},
	}
	resNoDef := ValidateGraph(noDefault)
	if resNoDef.Valid {
		t.Fatalf("expected missing default branch to fail validation")
	}

	// Unreachable orphan node.
	orphan := valid
	orphan.Nodes = append(orphan.Nodes, Node{ID: "orphan", Type: NodeNotify})
	if res := ValidateGraph(orphan); res.Valid {
		t.Fatalf("expected unreachable node to fail validation")
	}

	// Evaluator routes prod to a1 and dev to fallback a2.
	prodStep := AdvanceFromStart(valid, EvalContext{EnvTier: "prod"})
	if prodStep.CurrentNodeID != "a1" || prodStep.WaitingState != "pending" {
		t.Fatalf("unexpected prod step: %+v", prodStep)
	}
	devStep := AdvanceFromStart(valid, EvalContext{EnvTier: "dev"})
	if devStep.CurrentNodeID != "a2" || devStep.WaitingState != "pending" {
		t.Fatalf("unexpected dev fallback step: %+v", devStep)
	}
}
