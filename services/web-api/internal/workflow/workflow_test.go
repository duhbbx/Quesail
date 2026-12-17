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

func TestTicketKindBranchRouting(t *testing.T) {
	g := Graph{
		Nodes: []Node{
			{ID: "s", Type: NodeStart},
			{ID: "c", Type: NodeCondition},
			{ID: "ddl-ap", Type: NodeApproval, Data: NodeData{Label: "DDL 架构师会签", Mode: ApprovalAll, AssigneeRoles: []string{"dba"}}},
			{ID: "dml-ap", Type: NodeApproval, Data: NodeData{Label: "DML 复核", Mode: ApprovalSingle, AssigneeRoles: []string{"reviewer"}}},
			{ID: "fallback", Type: NodeApproval, Data: NodeData{Label: "默认审批", Mode: ApprovalSingle, AssigneeRoles: []string{"reviewer"}}},
			{ID: "e", Type: NodeEnd},
		},
		Edges: []Edge{
			{ID: "e1", Source: "s", Target: "c"},
			{ID: "e2", Source: "c", Target: "ddl-ap", Data: EdgeData{TicketKinds: []string{"ddl_change"}}},
			{ID: "e3", Source: "c", Target: "dml-ap", Data: EdgeData{TicketKinds: []string{"dml_change"}}},
			{ID: "e4", Source: "c", Target: "fallback", Data: EdgeData{IsDefault: true}},
			{ID: "e5", Source: "ddl-ap", Target: "e"},
			{ID: "e6", Source: "dml-ap", Target: "e"},
			{ID: "e7", Source: "fallback", Target: "e"},
		},
	}
	if res := ValidateGraph(g); !res.Valid {
		t.Fatalf("expected valid DDL/DML routing DAG, got issues: %+v", res.Issues)
	}
	if step := AdvanceFromStart(g, EvalContext{EnvTier: "prod", TicketKind: "ddl_change"}); step.CurrentNodeID != "ddl-ap" {
		t.Fatalf("expected ddl_change -> ddl-ap, got %+v", step)
	}
	if step := AdvanceFromStart(g, EvalContext{EnvTier: "prod", TicketKind: "dml_change"}); step.CurrentNodeID != "dml-ap" {
		t.Fatalf("expected dml_change -> dml-ap, got %+v", step)
	}
	if step := AdvanceFromStart(g, EvalContext{EnvTier: "prod", TicketKind: "data_export"}); step.CurrentNodeID != "fallback" {
		t.Fatalf("expected data_export -> fallback, got %+v", step)
	}
	if !MatchTicketKind([]string{"sql_change"}, "ddl_change") || !MatchTicketKind([]string{"sql_change"}, "dml_change") {
		t.Fatalf("legacy sql_change matcher must match both ddl_change and dml_change")
	}
	if MatchTicketKind([]string{"ddl_change"}, "dml_change") {
		t.Fatalf("ddl_change matcher must not match dml_change")
	}
}

func TestAllBuiltInPresetsValidateAndRoute(t *testing.T) {
	presets := BuiltInPresets()
	if len(presets) != 6 {
		t.Fatalf("expected 6 built-in presets, got %d", len(presets))
	}
	var router Graph
	for _, p := range presets {
		res := ValidateGraph(p.Graph)
		if !res.Valid {
			t.Fatalf("built-in preset %q (%s) failed DAG validation: %+v", p.Key, p.Name, res.Issues)
		}
		if p.Key == "preset_enterprise_conditional_router" {
			router = p.Graph
		}
	}
	if len(router.Nodes) == 0 {
		t.Fatalf("enterprise conditional router preset missing")
	}
	if step := AdvanceFromStart(router, EvalContext{EnvTier: "prod", TicketKind: "ddl_change", RiskLevel: "high"}); step.CurrentNodeID != "appr-ddl" {
		t.Fatalf("expected enterprise router ddl_change -> appr-ddl, got %+v", step)
	}
	if step := AdvanceFromStart(router, EvalContext{EnvTier: "prod", TicketKind: "dml_change", RiskLevel: "high"}); step.CurrentNodeID != "appr-dml-1" {
		t.Fatalf("expected enterprise router high dml_change -> appr-dml-1, got %+v", step)
	}
	if step := AdvanceFromStart(router, EvalContext{EnvTier: "prod", TicketKind: "dml_change", RiskLevel: "low"}); step.CurrentNodeID != "appr-std" {
		t.Fatalf("expected enterprise router low dml_change -> appr-std, got %+v", step)
	}
}

func TestFrontendNodeAliasesValidate(t *testing.T) {
	g := Graph{
		Nodes: []Node{
			{ID: "s", Type: "quesailNode", Data: NodeData{Kind: "start", Label: "起点"}},
			{ID: "a", Type: "quesailNode", Data: NodeData{Kind: "approval", Label: "或签审批", ApprovalMode: ApprovalAny, ApproverRoles: []string{"dba", "reviewer"}}},
			{ID: "cc", Type: "quesailNode", Data: NodeData{Kind: "cc_notify", Label: "Webhook抄送", CCChannel: "webhook"}},
			{ID: "e", Type: "quesailNode", Data: NodeData{Kind: "end", Label: "结束"}},
		},
		Edges: []Edge{
			{ID: "e1", Source: "s", Target: "a"},
			{ID: "e2", Source: "a", Target: "cc"},
			{ID: "e3", Source: "cc", Target: "e"},
		},
	}
	if res := ValidateGraph(g); !res.Valid {
		t.Fatalf("expected frontend alias graph to validate, got issues: %+v", res.Issues)
	}
}
