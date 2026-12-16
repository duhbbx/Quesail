package inspection

import (
	"context"
	"path/filepath"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestCronAndHealthInspection(t *testing.T) {
	cron, err := ParseCron("*/15 2 * * 1-5")
	if err != nil {
		t.Fatalf("ParseCron: %v", err)
	}
	// Wednesday 2026-12-16 02:30 UTC matches.
	tMatch := time.Date(2026, 12, 16, 2, 30, 0, 0, time.UTC)
	if !cron.Matches(tMatch) {
		t.Fatalf("expected cron to match %s", tMatch)
	}
	// Sunday does not match 1-5.
	tNoMatch := time.Date(2026, 12, 20, 2, 30, 0, 0, time.UTC)
	if cron.Matches(tNoMatch) {
		t.Fatalf("expected cron not to match Sunday %s", tNoMatch)
	}

	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "insp.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "dbpass"})
	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "p", ProjName: "P"}, nil)
	asset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "prod-mysql", AssetKind: "database", DriverKey: "mysql",
		EnvTier: "prod", Host: "127.0.0.1", Port: 3306, Username: "root", SecretBlob: sec,
	})

	mockW := &worker.MockClient{
		HealthInspectFn: func(_ context.Context, p worker.HealthInspectParams) (worker.HealthInspectResult, error) {
			if p.Profile.Password != "dbpass" {
				t.Fatalf("expected decrypted password passed to worker")
			}
			return worker.HealthInspectResult{Score: 88, Summary: "good health"}, nil
		},
	}
	svc := NewService(st, vault, mockW, audit.NewService(st))

	_, err = st.SaveInspectSchedule(ctx, db.InspectSchedule{
		AssetID: asset.ID, CronExpr: "30 2 * * *", IsEnabled: true,
	})
	if err != nil {
		t.Fatalf("SaveInspectSchedule: %v", err)
	}
	svc.Tick(ctx, tMatch)

	reports, err := st.ListInspectReports(ctx, asset.ID, 10, 0)
	if err != nil || len(reports) != 1 || reports[0].Score != 88 {
		t.Fatalf("expected 1 report with score 88, got %+v (err=%v)", reports, err)
	}
}
