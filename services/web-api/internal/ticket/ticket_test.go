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
