// Package inspection implements scheduled & immediate database health inspections,
// slow SQL digests, live session monitoring, and audited session termination.
package inspection

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// CronExpr represents a parsed 5-field cron schedule (min hour dom month dow).
type CronExpr struct {
	mins   [60]bool
	hours  [24]bool
	doms   [32]bool
	months [13]bool
	dows   [7]bool
}

// ParseCron parses a standard 5-field cron expression ("m h dom mon dow").
func ParseCron(expr string) (CronExpr, error) {
	fields := strings.Fields(strings.TrimSpace(expr))
	if len(fields) != 5 {
		return CronExpr{}, fmt.Errorf("cron expression must have 5 fields, got %d", len(fields))
	}
	var c CronExpr
	if err := fillCronField(fields[0], 0, 59, c.mins[:]); err != nil {
		return CronExpr{}, fmt.Errorf("minute field: %w", err)
	}
	if err := fillCronField(fields[1], 0, 23, c.hours[:]); err != nil {
		return CronExpr{}, fmt.Errorf("hour field: %w", err)
	}
	if err := fillCronField(fields[2], 1, 31, c.doms[:]); err != nil {
		return CronExpr{}, fmt.Errorf("day-of-month field: %w", err)
	}
	if err := fillCronField(fields[3], 1, 12, c.months[:]); err != nil {
		return CronExpr{}, fmt.Errorf("month field: %w", err)
	}
	if err := fillCronField(fields[4], 0, 6, c.dows[:]); err != nil {
		return CronExpr{}, fmt.Errorf("day-of-week field: %w", err)
	}
	return c, nil
}

// Matches checks whether t falls on the cron schedule at minute granularity.
func (c CronExpr) Matches(t time.Time) bool {
	return c.mins[t.Minute()] &&
		c.hours[t.Hour()] &&
		c.doms[t.Day()] &&
		c.months[int(t.Month())] &&
		c.dows[int(t.Weekday())]
}

func fillCronField(field string, minVal, maxVal int, dst []bool) error {
	for _, part := range strings.Split(field, ",") {
		part = strings.TrimSpace(part)
		if part == "" {
			return errors.New("empty cron token")
		}
		step := 1
		if slash := strings.IndexByte(part, '/'); slash >= 0 {
			var err error
			step, err = strconv.Atoi(part[slash+1:])
			if err != nil || step <= 0 {
				return fmt.Errorf("invalid step in %q", part)
			}
			part = part[:slash]
		}
		start, end := minVal, maxVal
		if part != "*" {
			if dash := strings.IndexByte(part, '-'); dash >= 0 {
				var err error
				start, err = strconv.Atoi(part[:dash])
				if err != nil {
					return err
				}
				end, err = strconv.Atoi(part[dash+1:])
				if err != nil {
					return err
				}
			} else {
				val, err := strconv.Atoi(part)
				if err != nil {
					return err
				}
				start, end = val, val
			}
		}
		if start < minVal || end > maxVal || start > end {
			return fmt.Errorf("value out of range [%d..%d] in %q", minVal, maxVal, part)
		}
		for v := start; v <= end; v += step {
			dst[v] = true
		}
	}
	return nil
}

// Service manages health inspection schedules, immediate runs, and live DB diagnostics.
type Service struct {
	store      *db.Store
	vault      *crypto.Vault
	worker     worker.Client
	audit      *audit.Service
	httpClient *http.Client
	driversDir string

	mu     sync.Mutex
	cancel context.CancelFunc
	wg     sync.WaitGroup
}

// NewService constructs an inspection and diagnostics Service.
func NewService(store *db.Store, vault *crypto.Vault, workerClient worker.Client, auditSvc *audit.Service) *Service {
	return &Service{
		store:      store,
		vault:      vault,
		worker:     workerClient,
		audit:      auditSvc,
		httpClient: &http.Client{Timeout: 5 * time.Second},
	}
}

// SetDriversDir configures the directory searched for uploaded/managed JDBC JARs.
func (s *Service) SetDriversDir(dir string) {
	s.mu.Lock()
	s.driversDir = dir
	s.mu.Unlock()
}

// StartScheduler starts the cron ticker loop in a background goroutine.
func (s *Service) StartScheduler(parentCtx context.Context) {
	ctx, cancel := context.WithCancel(parentCtx)
	s.mu.Lock()
	s.cancel = cancel
	s.mu.Unlock()
	s.wg.Add(1)
	go func() {
		defer s.wg.Done()
		ticker := time.NewTicker(30 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case now := <-ticker.C:
				s.Tick(ctx, now)
			}
		}
	}()
}

// Stop stops the background cron scheduler and waits for completion.
func (s *Service) Stop() {
	s.mu.Lock()
	c := s.cancel
	s.mu.Unlock()
	if c != nil {
		c()
	}
	s.wg.Wait()
}

// Tick evaluates all enabled schedules against timestamp now.
func (s *Service) Tick(ctx context.Context, now time.Time) {
	schedules, err := s.store.ListInspectSchedules(ctx, true)
	if err != nil {
		return
	}
	curMinuteBucket := now.UTC().Truncate(time.Minute).UnixMilli()
	for _, sc := range schedules {
		cron, err := ParseCron(sc.CronExpr)
		if err != nil {
			continue
		}
		if !cron.Matches(now.UTC()) {
			continue
		}
		if sc.LastRunMs >= curMinuteBucket {
			continue
		}
		_ = s.store.UpdateInspectScheduleLastRun(ctx, sc.ID, now.UnixMilli())
		rep, err := s.RunNow(ctx, sc.AssetID, sc.ID, "scheduler", "")
		if err == nil && sc.WebhookURL != "" && rep.Score < 80 {
			s.sendWebhook(ctx, sc.WebhookURL, rep)
		}
	}
}

// BuildWorkerProfile decrypts asset credentials in memory into a worker.Profile.
func (s *Service) BuildWorkerProfile(asset db.Asset) (worker.Profile, error) {
	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
			return worker.Profile{}, fmt.Errorf("无法解密该连接的加密凭据（主密钥已变更），请在资产管理中点击「编辑」重新填写并保存密码: %w", err)
		}
	}
	s.mu.Lock()
	driversDir := s.driversDir
	s.mu.Unlock()
	opts := drivers.ApplyInstalledJarOption(driversDir, asset.DriverKey, sec.Options)
	sslMode := strings.TrimSpace(sec.Options["sslMode"])
	return worker.Profile{
		ConnectionID: asset.ID,
		Driver:       asset.DriverKey,
		Host:         asset.Host,
		Port:         asset.Port,
		Database:     asset.DBName,
		User:         asset.Username,
		Password:     sec.Password,
		Environment:  asset.EnvTier,
		ReadOnly:     worker.EffectiveReadOnly(asset.DriverKey, asset.ReadOnly),
		TLSEnabled:   sslMode == "require" || sslMode == "verify-ca" || sslMode == "verify-full",
		SSLMode:      sslMode,
		Options:      opts,
	}, nil
}

// RunNow executes an immediate database health inspection via worker.health_inspect.
func (s *Service) RunNow(ctx context.Context, assetID, scheduleID, triggeredBy, clientIP string) (db.InspectReport, error) {
	asset, err := s.store.GetAssetByID(ctx, assetID)
	if err != nil {
		return db.InspectReport{}, err
	}
	prof, err := s.BuildWorkerProfile(asset)
	if err != nil {
		return db.InspectReport{}, err
	}
	res, err := s.worker.HealthInspect(ctx, worker.HealthInspectParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: triggeredBy,
		Profile:      prof,
	})
	if err != nil {
		return db.InspectReport{}, err
	}
	raw, _ := json.Marshal(res)
	summary := res.Summary
	if len(summary) > 500 {
		summary = summary[:500]
	}
	rep, err := s.store.CreateInspectReport(ctx, db.InspectReport{
		AssetID:     asset.ID,
		ScheduleID:  scheduleID,
		Score:       res.Score,
		SummaryTxt:  summary,
		ReportJSON:  raw,
		TriggeredBy: triggeredBy,
		CapturedMs:  time.Now().UnixMilli(),
	})
	if err != nil {
		return db.InspectReport{}, err
	}
	_ = s.audit.Record(ctx, triggeredBy, triggeredBy, asset.ID, asset.EnvTier, "inspect", "health_inspect", "low", clientIP, map[string]any{
		"reportId": rep.ID,
		"score":    rep.Score,
	})
	return rep, nil
}

// SlowSQL queries slow SQL digests via worker.slow_sql.
func (s *Service) SlowSQL(ctx context.Context, assetID, userID string, limit int) (worker.SlowSQLResult, error) {
	asset, err := s.store.GetAssetByID(ctx, assetID)
	if err != nil {
		return worker.SlowSQLResult{}, err
	}
	prof, err := s.BuildWorkerProfile(asset)
	if err != nil {
		return worker.SlowSQLResult{}, err
	}
	if limit <= 0 {
		limit = 50
	}
	return s.worker.SlowSQL(ctx, worker.SlowSQLParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		Limit:        limit,
	})
}

// Monitor fetches live DB metrics, sessions, and blocking tree via worker.db_monitor.
func (s *Service) Monitor(ctx context.Context, assetID, userID string) (worker.DBMonitorResult, error) {
	asset, err := s.store.GetAssetByID(ctx, assetID)
	if err != nil {
		return worker.DBMonitorResult{}, err
	}
	prof, err := s.BuildWorkerProfile(asset)
	if err != nil {
		return worker.DBMonitorResult{}, err
	}
	return s.worker.DBMonitor(ctx, worker.DBMonitorParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
	})
}

// KillSession terminates a blocking session via worker.kill_session and logs a high-risk audit event.
func (s *Service) KillSession(ctx context.Context, assetID, sessionID, userID, username, clientIP string) (worker.KillSessionResult, error) {
	asset, err := s.store.GetAssetByID(ctx, assetID)
	if err != nil {
		return worker.KillSessionResult{}, err
	}
	prof, err := s.BuildWorkerProfile(asset)
	if err != nil {
		return worker.KillSessionResult{}, err
	}
	res, err := s.worker.KillSession(ctx, worker.KillSessionParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		SessionID:    sessionID,
	})
	_ = s.audit.Record(ctx, userID, username, asset.ID, asset.EnvTier, "inspect", "kill_session", "high", clientIP, map[string]any{
		"sessionId": sessionID,
		"killed":    res.Killed,
		"error":     fmt.Sprint(err),
	})
	return res, err
}

func (s *Service) sendWebhook(ctx context.Context, url string, rep db.InspectReport) {
	payload, _ := json.Marshal(map[string]any{
		"event":   "health_inspection_alert",
		"assetId": rep.AssetID,
		"score":   rep.Score,
		"summary": rep.SummaryTxt,
	})
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, url, bytes.NewReader(payload))
	if err != nil {
		return
	}
	req.Header.Set("Content-Type", "application/json")
	resp, err := s.httpClient.Do(req)
	if err == nil {
		_ = resp.Body.Close()
	}
}
