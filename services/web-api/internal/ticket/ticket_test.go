package ticket

import (
	"context"
	"encoding/json"
	"path/filepath"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

func TestTicketLifecycleAllOfApprovalIsolatedExecAndRollback(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "tkt.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "pw"})

	dbaRole, _ := st.GetRoleByCode(ctx, "dba")
	revRole, _ := st.GetRoleByCode(ctx, "reviewer")
	admin, _ := st.BootstrapSuperAdmin(ctx, "admin", "Admin", "", "h")
	dba1, _ := st.CreateUser(ctx, db.User{Username: "dba1", DisplayName: "DBA1", IsActive: true}, []string{dbaRole.ID})
	rev1, _ := st.CreateUser(ctx, db.User{Username: "rev1", DisplayName: "REV1", IsActive: true}, []string{revRole.ID})

	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	asset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "prod-db", AssetKind: "database", DriverKey: "mysql",
		EnvTier: "prod", Host: "10.0.0.1", Port: 3306, DBName: "app", Username: "app", SecretBlob: sec,
	})

	// Publish a 2-approver ALL-OF workflow.
	g := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "s", Type: workflow.NodeStart},
			{ID: "appr", Type: workflow.NodeApproval, Data: workflow.NodeData{Mode: workflow.ApprovalAll, AssigneeUsers: []string{dba1.ID, rev1.ID}}},
			{ID: "exec", Type: workflow.NodeExecute, Data: workflow.NodeData{ExecMode: "manual"}},
			{ID: "e", Type: workflow.NodeEnd},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "s", Target: "appr"},
			{ID: "e2", Source: "appr", Target: "exec"},
			{ID: "e3", Source: "exec", Target: "e"},
		},
	}
	rawG, _ := json.Marshal(g)
	tpl, _, _ := st.SaveWorkflowDraft(ctx, db.WorkflowTemplate{TplName: "AllOf", ProjectID: proj.ID, IsEnabled: true}, rawG, admin.ID)
	_, err = st.PublishWorkflowVersion(ctx, tpl.ID, rawG, admin.ID)
	if err != nil {
		t.Fatalf("PublishWorkflowVersion: %v", err)
	}

	var sawTicketExec bool
	mockW := &worker.MockClient{
		PolicyCheckFn: func(_ context.Context, _ worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true, RequiresRollbackPlan: true, EffectiveAction: "require_rollback_plan"}, nil
		},
		RollbackPlanFn: func(_ context.Context, _ worker.RollbackPlanParams) (worker.RollbackPlanResult, error) {
			return worker.RollbackPlanResult{Supported: true, Reversible: true, RollbackSQL: "UPDATE users SET status = 1 WHERE id = 1;"}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if p.Profile.ReadOnly {
				return worker.QueryResult{Columns: []string{"cnt"}, Rows: [][]any{{1}}, ElapsedMs: 2}, nil
			}
			if !p.TicketExec {
				t.Fatalf("ticket execution MUST set ticketExec=true")
			}
			sawTicketExec = true
			return worker.QueryResult{AffectedRows: 1, ElapsedMs: 5}, nil
		},
	}

	svc := NewService(st, vault, mockW, audit.NewService(st))
	tkt, err := svc.Submit(ctx, admin, SubmitRequest{
		TicketKind: "sql_change", ProjectID: proj.ID, AssetID: asset.ID, Title: "Update user status",
		WorkflowTplID: tpl.ID, Payload: Payload{SQL: "UPDATE users SET status = 0 WHERE id = 1;"},
	}, "127.0.0.1")
	if err != nil {
		t.Fatalf("Submit: %v", err)
	}
	if tkt.TicketState != "pending" || tkt.RollbackSQL == "" {
		t.Fatalf("unexpected submitted ticket: %+v", tkt)
	}

	// Subscribe to SSE before execute.
	_, evCh, unsub := svc.Broker.Subscribe(tkt.ID)
	defer unsub()

	// First approval (dba1): still pending because mode is ALL.
	after1, err := svc.Approve(ctx, tkt.ID, dba1, ApproveRequest{Decision: "approve", Remark: "lgtm"}, "127.0.0.1")
	if err != nil || after1.TicketState != "pending" {
		t.Fatalf("expected still pending after 1/2 all-of approval, got %+v err=%v", after1, err)
	}
	// Second approval (rev1): advances to approved.
	after2, err := svc.Approve(ctx, tkt.ID, rev1, ApproveRequest{Decision: "approve", Remark: "ok"}, "127.0.0.1")
	if err != nil || after2.TicketState != "approved" {
		t.Fatalf("expected approved after 2/2 all-of approval, got %+v err=%v", after2, err)
	}

	// Execute with isolated ticketExec=true.
	executed, err := svc.Execute(ctx, tkt.ID, dba1, "127.0.0.1")
	if err != nil || executed.TicketState != "succeeded" || !sawTicketExec {
		t.Fatalf("Execute failed: state=%s sawTicketExec=%v err=%v", executed.TicketState, sawTicketExec, err)
	}

	// Verify SSE events emitted.
	ev := <-evCh
	if ev.Event != "statement_start" {
		t.Fatalf("expected statement_start SSE event, got %s", ev.Event)
	}

	// Create linked rollback ticket.
	rbTkt, err := svc.CreateRollbackTicket(ctx, tkt.ID, admin, "127.0.0.1")
	if err != nil {
		t.Fatalf("CreateRollbackTicket: %v", err)
	}
	if rbTkt.ID == tkt.ID || rbTkt.TicketKind != "sql_change" {
		t.Fatalf("unexpected rollback ticket: %+v", rbTkt)
	}
}

func TestAnalyzeImpactInsertValuesCount(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "impact.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()
	vault, _ := crypto.NewVault(make([]byte, 32))
	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	asset, err := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "pg-orders", AssetKind: "database", DriverKey: "postgresql", EnvTier: "prod", DBName: "orders",
	})
	if err != nil {
		t.Fatalf("CreateAsset: %v", err)
	}

	svc := NewService(st, vault, &worker.MockClient{}, audit.NewService(st))
	sqlText := `INSERT INTO public.orders (id, order_no, user_id, customer_phone, email, status, amount_cents, meta_json, created_at) 
VALUES (1001, 'order_no_1', '张强', '13879249310', 'user_1_912@example.com', 'PAID', 795, '{"seq":1,"source":"quesail-datagen","ok":false}', '2026-12-12 00:15:58');`

	rep, err := svc.AnalyzeImpact(ctx, "u-1", asset, "orders", "public", sqlText)
	if err != nil {
		t.Fatalf("AnalyzeImpact: %v", err)
	}
	if rep.TotalAffectedRows != 1 || len(rep.Statements) != 1 {
		t.Fatalf("expected 1 affected row and 1 statement, got %+v", rep)
	}
	stImp := rep.Statements[0]
	if stImp.Kind != "insert" || stImp.AffectedRows != 1 || stImp.EstimationMode != "values_count" || stImp.RiskWarning != "" {
		t.Fatalf("unexpected insert statement impact: %+v", stImp)
	}
}

func TestDDLDMLSubdividedTicketWorkflowAndFilter(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "ddldml.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "pw"})
	admin, _ := st.BootstrapSuperAdmin(ctx, "admin", "Admin", "", "h")
	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	asset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "prod-pg", AssetKind: "database", DriverKey: "postgresql",
		EnvTier: "prod", Host: "10.0.0.2", Port: 5432, DBName: "app", Username: "app", SecretBlob: sec,
	})

	mkGraph := func(nodeID, label string) json.RawMessage {
		g := workflow.Graph{
			Nodes: []workflow.Node{
				{ID: "s", Type: workflow.NodeStart},
				{ID: nodeID, Type: workflow.NodeApproval, Data: workflow.NodeData{Label: label, Mode: workflow.ApprovalSingle, AssigneeUsers: []string{admin.ID}}},
				{ID: "exec", Type: workflow.NodeExecute, Data: workflow.NodeData{ExecMode: "manual"}},
				{ID: "e", Type: workflow.NodeEnd},
			},
			Edges: []workflow.Edge{
				{ID: "e1", Source: "s", Target: nodeID},
				{ID: "e2", Source: nodeID, Target: "exec"},
				{ID: "e3", Source: "exec", Target: "e"},
			},
		}
		raw, _ := json.Marshal(g)
		return raw
	}

	ddlRaw := mkGraph("ddl-node", "DDL 架构审批")
	ddlTpl, _, _ := st.SaveWorkflowDraft(ctx, db.WorkflowTemplate{
		TplName: "DDL 专属审批流", IsEnabled: true, MatchJSON: json.RawMessage(`{"ticketKinds":["ddl_change"]}`),
	}, ddlRaw, admin.ID)
	ddlVer, err := st.PublishWorkflowVersion(ctx, ddlTpl.ID, ddlRaw, admin.ID)
	if err != nil {
		t.Fatalf("publish ddl workflow: %v", err)
	}

	dmlRaw := mkGraph("dml-node", "数据变更审批")
	dmlTpl, _, _ := st.SaveWorkflowDraft(ctx, db.WorkflowTemplate{
		TplName: "DML 专属审批流", IsEnabled: true, MatchJSON: json.RawMessage(`{"ticketKinds":["dml_change"]}`),
	}, dmlRaw, admin.ID)
	dmlVer, err := st.PublishWorkflowVersion(ctx, dmlTpl.ID, dmlRaw, admin.ID)
	if err != nil {
		t.Fatalf("publish dml workflow: %v", err)
	}

	mockW := &worker.MockClient{
		PolicyCheckFn: func(_ context.Context, _ worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true, EffectiveAction: "allow"}, nil
		},
		RollbackPlanFn: func(_ context.Context, p worker.RollbackPlanParams) (worker.RollbackPlanResult, error) {
			return worker.RollbackPlanResult{Supported: true, Reversible: true, RollbackSQL: "DELETE FROM users WHERE id = 99;"}, nil
		},
	}

	svc := NewService(st, vault, mockW, audit.NewService(st))
	ddlTkt, err := svc.Submit(ctx, admin, SubmitRequest{
		TicketKind: "ddl_change",
		ProjectID:  proj.ID,
		AssetID:    asset.ID,
		Title:      "新增订单索引",
		Payload:    Payload{SQL: "CREATE INDEX idx_orders_user ON orders(user_id);"},
	}, "127.0.0.1")
	if err != nil {
		t.Fatalf("submit ddl_change: %v", err)
	}
	if ddlTkt.WorkflowVerID != ddlVer.ID || ddlTkt.CurNodeID != "ddl-node" || ddlTkt.RiskLevel != "high" {
		t.Fatalf("unexpected ddl ticket routing/risk: %+v (want ver=%s node=ddl-node risk=high)", ddlTkt, ddlVer.ID)
	}

	dmlTkt, err := svc.Submit(ctx, admin, SubmitRequest{
		TicketKind: "dml_change",
		ProjectID:  proj.ID,
		AssetID:    asset.ID,
		Title:      "订正订单状态",
		Payload:    Payload{SQL: "-- CREATE TABLE hint in comment only\nUPDATE orders SET status = 'PAID' WHERE id = 1;"},
	}, "127.0.0.1")
	if err != nil {
		t.Fatalf("submit dml_change: %v", err)
	}
	if dmlTkt.WorkflowVerID != dmlVer.ID || dmlTkt.CurNodeID != "dml-node" {
		t.Fatalf("unexpected dml ticket routing: %+v (want ver=%s node=dml-node)", dmlTkt, dmlVer.ID)
	}
	if containsDDL("-- CREATE TABLE comment\nUPDATE orders SET status = 'PAID' WHERE id = 1;") {
		t.Fatalf("containsDDL must ignore SQL keywords inside leading comments")
	}

	ddlOnly, err := st.ListTickets(ctx, db.TicketFilter{Kind: "ddl_change"})
	if err != nil || len(ddlOnly) != 1 || ddlOnly[0].ID != ddlTkt.ID {
		t.Fatalf("expected 1 ddl_change ticket, got %+v err=%v", ddlOnly, err)
	}
	dmlOnly, err := st.ListTickets(ctx, db.TicketFilter{Kind: "dml_change"})
	if err != nil || len(dmlOnly) != 1 || dmlOnly[0].ID != dmlTkt.ID {
		t.Fatalf("expected 1 dml_change ticket, got %+v err=%v", dmlOnly, err)
	}
	allChange, err := st.ListTickets(ctx, db.TicketFilter{Kind: "sql_change"})
	if err != nil || len(allChange) != 2 {
		t.Fatalf("expected legacy sql_change filter to include both ddl and dml (2), got %d err=%v", len(allChange), err)
	}

	rbTkt, err := svc.CreateRollbackTicket(ctx, dmlTkt.ID, admin, "127.0.0.1")
	if err != nil {
		t.Fatalf("CreateRollbackTicket: %v", err)
	}
	if rbTkt.TicketKind != "dml_change" {
		t.Fatalf("expected rollback from dml_change to keep dml_change, got %s", rbTkt.TicketKind)
	}
}

func TestFilterPendingForUserPresetWorkflow(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "preset_pending.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "pw"})
	dbaRole, _ := st.GetRoleByCode(ctx, "dba")
	devRole, _ := st.GetRoleByCode(ctx, "developer")
	admin, _ := st.BootstrapSuperAdmin(ctx, "admin", "Admin", "", "h")
	dbaUser, _ := st.CreateUser(ctx, db.User{Username: "dba_user", DisplayName: "DBA", IsActive: true}, []string{dbaRole.ID})
	devUser, _ := st.CreateUser(ctx, db.User{Username: "dev_user", DisplayName: "Dev", IsActive: true}, []string{devRole.ID})

	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	asset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "dev-pg", AssetKind: "database", DriverKey: "postgresql",
		EnvTier: "dev", Host: "10.0.0.1", Port: 5432, DBName: "app", Username: "app", SecretBlob: sec,
	})

	presets := workflow.BuiltInPresets()
	rawG, _ := json.Marshal(presets[0].Graph)
	tpl, _, _ := st.SaveWorkflowDraft(ctx, db.WorkflowTemplate{TplName: presets[0].Name, ProjectID: proj.ID, IsEnabled: true}, rawG, admin.ID)
	if _, err := st.PublishWorkflowVersion(ctx, tpl.ID, rawG, admin.ID); err != nil {
		t.Fatalf("PublishWorkflowVersion: %v", err)
	}

	svc := NewService(st, vault, &worker.MockClient{}, audit.NewService(st))
	tkt, err := svc.Submit(ctx, devUser, SubmitRequest{
		TicketKind:    "ddl_change",
		ProjectID:     proj.ID,
		AssetID:       asset.ID,
		Title:         "Add user index",
		WorkflowTplID: tpl.ID,
		Payload:       Payload{SQL: "CREATE INDEX idx_u ON users(name);"},
	}, "127.0.0.1")
	if err != nil {
		t.Fatalf("Submit: %v", err)
	}

	pendingAdmin, err := svc.FilterPendingForUser(ctx, []db.Ticket{tkt}, admin.ID, true)
	if err != nil || len(pendingAdmin) != 1 {
		t.Fatalf("expected super admin to see 1 pending preset ticket, got %d err=%v", len(pendingAdmin), err)
	}
	pendingDBA, err := svc.FilterPendingForUser(ctx, []db.Ticket{tkt}, dbaUser.ID, false)
	if err != nil || len(pendingDBA) != 1 {
		t.Fatalf("expected dba role user to see 1 pending preset ticket, got %d err=%v", len(pendingDBA), err)
	}
	pendingDev, err := svc.FilterPendingForUser(ctx, []db.Ticket{tkt}, devUser.ID, false)
	if err != nil || len(pendingDev) != 0 {
		t.Fatalf("expected developer not to see pending approval task, got %d err=%v", len(pendingDev), err)
	}
}
