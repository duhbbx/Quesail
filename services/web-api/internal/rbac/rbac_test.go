package rbac

import (
	"context"
	"path/filepath"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestFourLayerRBACAndDynamicMasking(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "rbac.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	authSvc := auth.NewService(st, []byte("secret-1234567890"), time.Minute, time.Hour, 5, time.Minute)
	enforcer := NewEnforcer(st, authSvc)

	devRole, err := st.GetRoleByCode(ctx, "developer")
	if err != nil {
		t.Fatalf("GetRoleByCode: %v", err)
	}
	devHash, _ := auth.HashPassword("DevPass123!")
	devUser, err := st.CreateUser(ctx, db.User{
		Username: "dev1", DisplayName: "Dev One", PwHash: devHash, IsActive: true,
	}, []string{devRole.ID})
	if err != nil {
		t.Fatalf("CreateUser: %v", err)
	}

	p, err := enforcer.LoadPrincipal(ctx, devUser.ID)
	if err != nil {
		t.Fatalf("LoadPrincipal: %v", err)
	}
	if !p.HasCapability("query:read") || p.HasCapability("users:manage") {
		t.Fatalf("unexpected capability check for developer")
	}

	proj, err := st.CreateProject(ctx, db.Project{ProjCode: "p1", ProjName: "Proj 1"}, []db.ProjectMember{
		{
			UserID: devUser.ID,
			Scope:  db.MemberScope{Databases: []string{"app_*"}, Tables: []string{"orders", "users_*"}},
		},
	})
	if err != nil {
		t.Fatalf("CreateProject: %v", err)
	}
	asset := db.Asset{ID: "a1", ProjectID: proj.ID, AssetName: "pg", EnvTier: "prod"}

	ok, err := enforcer.CanAccessAsset(ctx, p, asset, "app_prod", "orders")
	if err != nil || !ok {
		t.Fatalf("expected asset access allowed for app_prod.orders (ok=%v err=%v)", ok, err)
	}
	ok, err = enforcer.CanAccessAsset(ctx, p, asset, "billing_db", "orders")
	if err != nil || ok {
		t.Fatalf("expected asset access denied for billing_db")
	}

	// Expired JIT grant denies access.
	_, err = st.UpsertProjectMember(ctx, db.ProjectMember{
		ProjectID: proj.ID, UserID: devUser.ID, ExpireMs: time.Now().Add(-time.Minute).UnixMilli(),
	})
	if err != nil {
		t.Fatalf("UpsertProjectMember: %v", err)
	}
	ok, err = enforcer.CanAccessAsset(ctx, p, asset, "app_prod", "orders")
	if err != nil || ok {
		t.Fatalf("expected expired JIT access denied")
	}

	// Layer 4 dynamic PII masking.
	cols := []string{"id", "mobile_phone", "email", "notes"}
	rows := [][]any{{1, "13812345678", "alice@example.com", "normal"}}
	masked, count := MaskQueryRows(cols, rows, p.MaskingRules)
	if count != 2 {
		t.Fatalf("expected 2 masked cells, got %d", count)
	}
	if masked[0][1] != "138****5678" {
		t.Fatalf("unexpected phone mask: %v", masked[0][1])
	}
	if masked[0][2] != "al***@example.com" {
		t.Fatalf("unexpected email mask: %v", masked[0][2])
	}
	if masked[0][3] != "normal" {
		t.Fatalf("non-PII column should remain untouched: %v", masked[0][3])
	}
}
