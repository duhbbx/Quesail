package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"regexp"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/datamask"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

var safeIdentRe = regexp.MustCompile(`^[A-Za-z0-9_$\-]+$`)

func extractRoleCodes(p *rbac.Principal) []string {
	if p == nil {
		return nil
	}
	if len(p.User.RoleCodes) > 0 {
		return p.User.RoleCodes
	}
	out := make([]string, 0, len(p.Roles))
	for _, r := range p.Roles {
		if r.RoleCode != "" {
			out = append(out, r.RoleCode)
		}
	}
	return out
}

// applyDynamicMasking applies asset-level SensitiveColumnTag policies + role-level PiiMaskRuleSpec rules,
// bypassing masking when the user holds an active Break-Glass 'unmask' session for this asset.
func (s *Server) applyDynamicMasking(
	ctx context.Context,
	p *rbac.Principal,
	asset db.Asset,
	dbName string,
	schemaName string,
	columns []string,
	rows [][]any,
) ([][]any, int, []string, string) {
	if len(columns) == 0 || len(rows) == 0 {
		return rows, 0, nil, ""
	}
	var tags []db.SensitiveColumnTag
	if s.store != nil {
		tags, _ = s.store.ListEnabledSensitiveTagsByAsset(ctx, asset.ID)
	}
	unmaskGrant := false
	breakGlassNo := ""
	if p != nil {
		if sess, ok := s.activeBreakGlassFor(ctx, p.User.ID, asset.ID, dbName, schemaName, "unmask"); ok {
			unmaskGrant = true
			breakGlassNo = sess.SessionNo
		}
	}
	var roleRules []db.PiiMaskRuleSpec
	var roleCodes []string
	isSuper := false
	if p != nil {
		roleRules = p.MaskingRules
		roleCodes = extractRoleCodes(p)
		isSuper = p.IsSuperAdmin
	}
	masked, cnt, cols := datamask.MaskResultSet(columns, rows, roleRules, tags, roleCodes, isSuper, unmaskGrant)
	return masked, cnt, cols, breakGlassNo
}

func (s *Server) handleListSensitiveColumns(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 200)
	enabledOnly := r.URL.Query().Get("enabledOnly") == "true"
	items, err := s.store.ListSensitiveColumnTags(r.Context(), db.SensitiveColumnFilter{
		AssetID:        r.URL.Query().Get("assetId"),
		Category:       r.URL.Query().Get("category"),
		SensitivityLvl: r.URL.Query().Get("sensitivityLvl"),
		EnabledOnly:    enabledOnly,
		Keyword:        r.URL.Query().Get("keyword"),
		Limit:          limit,
		Offset:         offset,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func quoteIdentByDriver(driverKey, ident string) string {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	switch {
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb"):
		return "`" + strings.ReplaceAll(ident, "`", "``") + "`"
	default:
		return `"` + strings.ReplaceAll(ident, `"`, `""`) + `"`
	}
}

func (s *Server) scanAssetSensitiveColumns(
	ctx context.Context,
	tenantUserID string,
	updatedBy string,
	asset db.Asset,
	database string,
	sampleRows int,
	maxSampleTables int,
	forceOverwrite bool,
	autoEnable bool,
) (scannedTables int, scannedCols int, createdCnt int, updatedCnt int, discovered []db.SensitiveColumnTag, err error) {
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		return 0, 0, 0, 0, nil, err
	}
	targetDB := firstString(database, asset.DBName)
	schemaRes, err := s.worker.Schema(ctx, worker.SchemaParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: tenantUserID,
		Profile:      prof,
		Database:     targetDB,
		ForceRefresh: true,
	})
	if err != nil {
		return 0, 0, 0, 0, nil, err
	}
	if sampleRows < 0 {
		sampleRows = 0
	}
	if sampleRows > 20 {
		sampleRows = 20
	}
	if maxSampleTables <= 0 || maxSampleTables > 30 {
		maxSampleTables = 15
	}
	profRO := prof
	profRO.ReadOnly = true
	discovered = make([]db.SensitiveColumnTag, 0)

	for _, tbl := range schemaRes.Tables {
		if len(tbl.Columns) == 0 {
			continue
		}
		scannedTables++

		samplesByCol := map[string][]string{}
		if sampleRows > 0 && scannedTables <= maxSampleTables && safeIdentRe.MatchString(tbl.Name) {
			var qCols []string
			var rawCols []string
			for _, c := range tbl.Columns {
				if len(rawCols) >= 24 {
					break
				}
				if safeIdentRe.MatchString(c.Name) {
					rawCols = append(rawCols, c.Name)
					qCols = append(qCols, quoteIdentByDriver(asset.DriverKey, c.Name))
				}
			}
			if len(qCols) > 0 {
				tblRef := quoteIdentByDriver(asset.DriverKey, tbl.Name)
				if tbl.Schema != "" && safeIdentRe.MatchString(tbl.Schema) {
					tblRef = quoteIdentByDriver(asset.DriverKey, tbl.Schema) + "." + tblRef
				} else if targetDB != "" && safeIdentRe.MatchString(targetDB) && (strings.Contains(strings.ToLower(asset.DriverKey), "mysql") || strings.Contains(strings.ToLower(asset.DriverKey), "tidb")) {
					tblRef = quoteIdentByDriver(asset.DriverKey, targetDB) + "." + tblRef
				}
				sampleSQL := fmt.Sprintf("SELECT %s FROM %s LIMIT %d", strings.Join(qCols, ", "), tblRef, sampleRows)
				if qRes, qErr := s.worker.Query(ctx, worker.QueryParams{
					RequestID:    db.NewUUIDv7(),
					TenantUserID: tenantUserID,
					Profile:      profRO,
					Database:     targetDB,
					SQL:          sampleSQL,
					Limits:       worker.QueryLimits{MaxRows: sampleRows, MaxBytes: 512 * 1024, MaxCellBytes: 4096},
				}); qErr == nil && qRes.Error == "" {
					for cIdx, cName := range qRes.Columns {
						for _, row := range qRes.Rows {
							if cIdx < len(row) && row[cIdx] != nil {
								samplesByCol[strings.ToLower(cName)] = append(samplesByCol[strings.ToLower(cName)], fmt.Sprintf("%v", row[cIdx]))
							}
						}
					}
				}
			}
		}

		for _, col := range tbl.Columns {
			scannedCols++
			finding, ok := datamask.ClassifyColumn(col.Name, col.Type, samplesByCol[strings.ToLower(col.Name)])
			if !ok {
				continue
			}
			saved, isNew, uErr := s.store.UpsertSensitiveColumnTag(ctx, db.SensitiveColumnTag{
				AssetID:        asset.ID,
				DatabaseName:   targetDB,
				SchemaName:     tbl.Schema,
				TableName:      tbl.Name,
				ColumnName:     col.Name,
				Category:       finding.Category,
				SensitivityLvl: finding.SensitivityLvl,
				MaskAlgo:       finding.MaskAlgo,
				KeepPrefix:     finding.KeepPrefix,
				KeepSuffix:     finding.KeepSuffix,
				ExemptRoles:    []string{"super_admin"},
				DetectSource:   finding.DetectSource,
				Confidence:     finding.Confidence,
				Enabled:        autoEnable,
				Remark:         finding.Remark,
				UpdatedBy:      updatedBy,
			}, forceOverwrite)
			if uErr == nil {
				if isNew {
					createdCnt++
				} else {
					updatedCnt++
				}
				discovered = append(discovered, saved)
			}
		}
	}
	return scannedTables, scannedCols, createdCnt, updatedCnt, discovered, nil
}

func (s *Server) handleScanSensitiveColumns(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID        string `json:"assetId"`
		Database       string `json:"database"`
		SampleRows     int    `json:"sampleRows"`
		MaxSampleTbls  int    `json:"maxSampleTables"`
		ForceOverwrite bool   `json:"forceOverwrite"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AssetID) == "" {
		writeError(w, http.StatusBadRequest, "missing_asset", "请选择需要扫描的数据源")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), req.AssetID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "数据源资产不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	scannedTables, scannedCols, createdCnt, updatedCnt, discovered, err := s.scanAssetSensitiveColumns(
		r.Context(), actor.User.ID, actor.User.Username, asset, req.Database, req.SampleRows, req.MaxSampleTbls, req.ForceOverwrite, true,
	)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_schema_failed", enrichWorkerError(asset, err))
		return
	}

	targetDB := firstString(req.Database, asset.DBName)
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "governance", "sensitive_scan", "medium", clientIP(r), map[string]any{
		"database":      targetDB,
		"scannedTables": scannedTables,
		"scannedCols":   scannedCols,
		"found":         len(discovered),
		"created":       createdCnt,
		"updated":       updatedCnt,
	})
	if s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"assetId": asset.ID, "found": len(discovered)})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"scannedTables": scannedTables,
		"scannedCols":   scannedCols,
		"found":         len(discovered),
		"created":       createdCnt,
		"updated":       updatedCnt,
		"items":         discovered,
	})
}

const piiAutoScanConfigKey = "pii_auto_scan_config"

// PIIAutoScanConfig controls periodic automated PII discovery across SQL assets.
type PIIAutoScanConfig struct {
	Enabled         bool     `json:"enabled"`
	IntervalHours   int      `json:"intervalHours"`
	AssetIDs        []string `json:"assetIds"`
	SampleRows      int      `json:"sampleRows"`
	MaxSampleTables int      `json:"maxSampleTables"`
	AutoEnableMask  bool     `json:"autoEnableMask"`
	LastRunMs       int64    `json:"lastRunMs"`
	LastRunSummary  string   `json:"lastRunSummary,omitempty"`
	LastNewCount    int      `json:"lastNewCount"`
}

func defaultPIIAutoScanConfig() PIIAutoScanConfig {
	return PIIAutoScanConfig{
		Enabled:         false,
		IntervalHours:   24,
		AssetIDs:        []string{},
		SampleRows:      5,
		MaxSampleTables: 15,
		AutoEnableMask:  false,
	}
}

func (s *Server) loadPIIAutoScanConfig(ctx context.Context) PIIAutoScanConfig {
	cfg := defaultPIIAutoScanConfig()
	raw, err := s.store.GetSetting(ctx, piiAutoScanConfigKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &cfg)
	}
	if cfg.IntervalHours <= 0 {
		cfg.IntervalHours = 24
	}
	if cfg.SampleRows < 0 {
		cfg.SampleRows = 0
	}
	if cfg.SampleRows > 20 {
		cfg.SampleRows = 20
	}
	if cfg.MaxSampleTables <= 0 || cfg.MaxSampleTables > 30 {
		cfg.MaxSampleTables = 15
	}
	if cfg.AssetIDs == nil {
		cfg.AssetIDs = []string{}
	}
	return cfg
}

func (s *Server) savePIIAutoScanConfig(ctx context.Context, cfg PIIAutoScanConfig) error {
	b, _ := json.Marshal(cfg)
	return s.store.SetSetting(ctx, piiAutoScanConfigKey, string(b))
}

func (s *Server) handleGetSensitiveSchedule(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"config": s.loadPIIAutoScanConfig(r.Context())})
}

func (s *Server) handleSaveSensitiveSchedule(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	prev := s.loadPIIAutoScanConfig(r.Context())
	var req PIIAutoScanConfig
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.IntervalHours <= 0 {
		req.IntervalHours = 24
	}
	if req.SampleRows < 0 {
		req.SampleRows = 0
	}
	if req.SampleRows > 20 {
		req.SampleRows = 20
	}
	if req.MaxSampleTables <= 0 || req.MaxSampleTables > 30 {
		req.MaxSampleTables = 15
	}
	if req.AssetIDs == nil {
		req.AssetIDs = []string{}
	}
	req.LastRunMs = prev.LastRunMs
	req.LastRunSummary = prev.LastRunSummary
	req.LastNewCount = prev.LastNewCount
	if err := s.savePIIAutoScanConfig(r.Context(), req); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "governance", "update_sensitive_schedule", "medium", clientIP(r), req)
	writeJSON(w, http.StatusOK, map[string]any{"config": req})
}

func isSQLLikeDriver(driverKey string) bool {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	for _, nonSQL := range []string{"redis", "mongo", "elastic", "kafka", "rocketmq", "rabbitmq", "nacos", "consul", "etcd"} {
		if strings.Contains(d, nonSQL) {
			return false
		}
	}
	return true
}

func (s *Server) executeScheduledPIIScan(ctx context.Context, actorID, actorName string) (PIIAutoScanConfig, int, int, int) {
	cfg := s.loadPIIAutoScanConfig(ctx)
	assets, err := s.store.ListAssets(ctx, nil, "")
	if err != nil {
		return cfg, 0, 0, 0
	}
	filterSet := map[string]bool{}
	for _, id := range cfg.AssetIDs {
		if trimmed := strings.TrimSpace(id); trimmed != "" {
			filterSet[trimmed] = true
		}
	}
	scannedAssets := 0
	totalFound := 0
	totalNew := 0
	failedAssets := 0
	for _, a := range assets {
		if a.AssetKind != "database" || !isSQLLikeDriver(a.DriverKey) {
			continue
		}
		if len(filterSet) > 0 && !filterSet[a.ID] {
			continue
		}
		scannedAssets++
		_, _, createdCnt, _, discovered, sErr := s.scanAssetSensitiveColumns(
			ctx, actorID, actorName, a, a.DBName, cfg.SampleRows, cfg.MaxSampleTables, false, cfg.AutoEnableMask,
		)
		if sErr != nil {
			failedAssets++
			continue
		}
		totalFound += len(discovered)
		totalNew += createdCnt
	}
	now := time.Now().UnixMilli()
	cfg.LastRunMs = now
	cfg.LastNewCount = totalNew
	cfg.LastRunSummary = fmt.Sprintf("扫描 %d 个 SQL 资产，识别 %d 个敏感字段，新增 %d 项（失败 %d 个）", scannedAssets, totalFound, totalNew, failedAssets)
	_ = s.savePIIAutoScanConfig(ctx, cfg)
	if s.audit != nil {
		_ = s.audit.Record(ctx, actorID, actorName, "", "", "governance", "sensitive_scheduled_scan", "medium", "scheduler", map[string]any{
			"scannedAssets": scannedAssets,
			"totalFound":    totalFound,
			"totalNew":      totalNew,
			"failedAssets":  failedAssets,
		})
	}
	if totalNew > 0 && s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"scheduled": true, "newCount": totalNew})
	}
	if totalNew > 0 && s.store != nil {
		activeOnly := true
		if users, uErr := s.store.ListUsers(ctx, "", &activeOnly, 200, 0); uErr == nil {
			for _, u := range users {
				princ, pErr := s.rbac.LoadPrincipal(ctx, u.ID)
				if pErr == nil && (princ.IsSuperAdmin || princ.HasCapability("policies:manage")) {
					s.createAndPushNotification(ctx, db.UserNotification{
						UserID:   u.ID,
						Category: "sensitive_scan",
						Severity: "info",
						Title:    "发现新增敏感 PII 字段",
						Body:     fmt.Sprintf("定时 PII 巡检新增识别 %d 个疑似敏感字段，请及时核对并确认脱敏策略。", totalNew),
						RefKind:  "sensitive_scan",
					})
				}
			}
		}
	}
	return cfg, scannedAssets, totalFound, totalNew
}

func (s *Server) runScheduledPIIScanIfDue(ctx context.Context) {
	if s == nil || s.store == nil || s.worker == nil {
		return
	}
	cfg := s.loadPIIAutoScanConfig(ctx)
	if !cfg.Enabled {
		return
	}
	intervalMs := int64(cfg.IntervalHours) * 3600 * 1000
	if time.Now().UnixMilli()-cfg.LastRunMs < intervalMs {
		return
	}
	s.executeScheduledPIIScan(ctx, "system-pii-scanner", "system-scheduler")
}

func (s *Server) handleRunSensitiveScheduleNow(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	cfg, scannedAssets, totalFound, totalNew := s.executeScheduledPIIScan(r.Context(), actor.User.ID, actor.User.Username)
	writeJSON(w, http.StatusOK, map[string]any{
		"config":        cfg,
		"scannedAssets": scannedAssets,
		"found":         totalFound,
		"created":       totalNew,
	})
}

func (s *Server) handleBatchEnableSensitiveColumns(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		IDs     []string `json:"ids"`
		Enabled bool     `json:"enabled"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.IDs) == 0 {
		writeJSON(w, http.StatusOK, map[string]any{"updated": 0})
		return
	}
	updated := 0
	for _, id := range req.IDs {
		tag, err := s.store.GetSensitiveColumnTagByID(r.Context(), id)
		if err != nil {
			continue
		}
		tag.Enabled = req.Enabled
		tag.UpdatedBy = actor.User.Username
		if _, err := s.store.UpdateSensitiveColumnTag(r.Context(), tag); err == nil {
			updated++
		}
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "governance", "batch_toggle_sensitive_tags", "medium", clientIP(r), map[string]any{
		"count":   updated,
		"enabled": req.Enabled,
	})
	if updated > 0 && s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"updated": updated})
	}
	writeJSON(w, http.StatusOK, map[string]any{"updated": updated})
}

func (s *Server) handleUpsertSensitiveColumn(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req db.SensitiveColumnTag
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AssetID) == "" || strings.TrimSpace(req.TableName) == "" || strings.TrimSpace(req.ColumnName) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "数据源、表名与字段名不能为空")
		return
	}
	req.DetectSource = "manual"
	if req.Confidence <= 0 {
		req.Confidence = 100
	}
	req.UpdatedBy = actor.User.Username
	saved, created, err := s.store.UpsertSensitiveColumnTag(r.Context(), req, true)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, req.AssetID, "", "governance", "upsert_sensitive_tag", "medium", clientIP(r), map[string]any{
		"table":  saved.TableName,
		"column": saved.ColumnName,
		"algo":   saved.MaskAlgo,
	})
	if s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"assetId": saved.AssetID})
	}
	status := http.StatusOK
	if created {
		status = http.StatusCreated
	}
	writeJSON(w, status, map[string]any{"item": saved})
}

func (s *Server) handleUpdateSensitiveColumn(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	id := r.PathValue("tagId")
	existing, err := s.store.GetSensitiveColumnTagByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "敏感字段策略不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var req struct {
		Category       *string  `json:"category"`
		SensitivityLvl *string  `json:"sensitivityLvl"`
		MaskAlgo       *string  `json:"maskAlgo"`
		KeepPrefix     *int     `json:"keepPrefix"`
		KeepSuffix     *int     `json:"keepSuffix"`
		ExemptRoles    []string `json:"exemptRoles"`
		Enabled        *bool    `json:"enabled"`
		Remark         *string  `json:"remark"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.Category != nil {
		existing.Category = *req.Category
	}
	if req.SensitivityLvl != nil {
		existing.SensitivityLvl = *req.SensitivityLvl
	}
	if req.MaskAlgo != nil {
		existing.MaskAlgo = *req.MaskAlgo
	}
	if req.KeepPrefix != nil {
		existing.KeepPrefix = *req.KeepPrefix
	}
	if req.KeepSuffix != nil {
		existing.KeepSuffix = *req.KeepSuffix
	}
	if req.ExemptRoles != nil {
		existing.ExemptRoles = req.ExemptRoles
	}
	if req.Enabled != nil {
		existing.Enabled = *req.Enabled
	}
	if req.Remark != nil {
		existing.Remark = *req.Remark
	}
	existing.DetectSource = "manual"
	existing.UpdatedBy = actor.User.Username

	updated, err := s.store.UpdateSensitiveColumnTag(r.Context(), existing)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	if s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"assetId": updated.AssetID})
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": updated})
}

func (s *Server) handleDeleteSensitiveColumn(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	id := r.PathValue("tagId")
	if err := s.store.DeleteSensitiveColumnTag(r.Context(), id); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "敏感字段策略不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "governance", "delete_sensitive_tag", "medium", clientIP(r), map[string]any{"tagId": id})
	if s.events != nil {
		s.events.Broadcast("sensitive.updated", map[string]any{"tagId": id})
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handlePreviewSensitiveMask(w http.ResponseWriter, r *http.Request) {
	var req struct {
		MaskAlgo   string   `json:"maskAlgo"`
		KeepPrefix int      `json:"keepPrefix"`
		KeepSuffix int      `json:"keepSuffix"`
		Samples    []string `json:"samples"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	type previewRow struct {
		Raw    string `json:"raw"`
		Masked string `json:"masked"`
	}
	results := make([]previewRow, 0, len(req.Samples))
	for _, sample := range req.Samples {
		results = append(results, previewRow{
			Raw:    sample,
			Masked: datamask.MaskValue(sample, req.MaskAlgo, req.KeepPrefix, req.KeepSuffix, "*"),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": results})
}
