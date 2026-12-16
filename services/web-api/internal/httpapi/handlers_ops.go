package httpapi

import (
	"errors"
	"net/http"
	"strconv"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/inspection"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/recording"
	"github.com/quesail/quesail/services/web-api/internal/sshguard"
)

func (s *Server) handleListInspectSchedules(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListInspectSchedules(r.Context(), false)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveInspectSchedule(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req db.InspectSchedule
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if _, err := inspection.ParseCron(req.CronExpr); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_cron", "Cron 表达式无效: "+err.Error())
		return
	}
	if _, ok := s.loadAuthorizedAsset(w, r, req.AssetID, "", ""); !ok {
		return
	}
	saved, err := s.store.SaveInspectSchedule(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, req.AssetID, "", "inspect", "save_schedule", "low", clientIP(r), map[string]any{"cron": saved.CronExpr})
	writeJSON(w, http.StatusCreated, map[string]any{"schedule": saved})
}

func (s *Server) handleRunInspection(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	rep, err := s.inspection.RunNow(r.Context(), asset.ID, "", actor.User.ID, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadGateway, "inspection_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"report": rep})
}

func (s *Server) handleListInspectReports(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 50)
	items, err := s.store.ListInspectReports(r.Context(), r.URL.Query().Get("assetId"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSlowSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	limit, _ := parseLimitOffset(r, 50)
	res, err := s.inspection.SlowSQL(r.Context(), asset.ID, p.User.ID, limit)
	if err != nil {
		writeError(w, http.StatusBadGateway, "slow_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleDBMonitor(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	res, err := s.inspection.Monitor(r.Context(), asset.ID, p.User.ID)
	if err != nil {
		writeError(w, http.StatusBadGateway, "monitor_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleKillSession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	sessionID := r.PathValue("sessionId")
	res, err := s.inspection.KillSession(r.Context(), asset.ID, sessionID, p.User.ID, p.User.Username, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadGateway, "kill_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleSSHPresets(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, sshguard.BuiltinPresets())
}

func (s *Server) handleSSHTerminal(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	s.ssh.ServeTerminalWS(w, r, asset, p.User, clientIP(r))
}

func (s *Server) handleSSHCommandCheck(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		Command string `json:"command"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	rules, err := s.store.ListSSHCmdRules(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, sshguard.Evaluate(asset.EnvTier, req.Command, rules))
}

func (s *Server) handleSFTPList(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	entries, err := s.ssh.ListSFTP(r.Context(), asset, r.URL.Query().Get("path"), p.User, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadGateway, "sftp_list_failed", err.Error())
		return
	}
	if len(entries) == 0 {
		writeJSON(w, http.StatusOK, map[string]any{"entries": []any{}})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"entries": entries})
}

func (s *Server) handleSFTPDownload(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	remotePath := r.URL.Query().Get("path")
	if remotePath == "" {
		writeError(w, http.StatusBadRequest, "missing_path", "缺少文件路径参数")
		return
	}
	if err := s.ssh.DownloadSFTP(r.Context(), asset, remotePath, w, p.User, clientIP(r)); err != nil {
		writeError(w, http.StatusBadGateway, "sftp_download_failed", err.Error())
		return
	}
}

func (s *Server) handleSFTPUpload(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	remotePath := r.URL.Query().Get("path")
	if err := r.ParseMultipartForm(32 << 20); err == nil {
		if mpPath := r.FormValue("path"); mpPath != "" {
			remotePath = mpPath
		}
		file, hdr, err := r.FormFile("file")
		if err == nil {
			defer file.Close()
			if remotePath == "" {
				remotePath = hdr.Filename
			}
			n, upErr := s.ssh.UploadSFTP(r.Context(), asset, remotePath, file, p.User, clientIP(r))
			if upErr != nil {
				writeError(w, http.StatusBadGateway, "sftp_upload_failed", upErr.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"uploadedBytes": n, "path": remotePath})
			return
		}
	}
	if remotePath == "" {
		writeError(w, http.StatusBadRequest, "missing_path", "缺少上传目标路径")
		return
	}
	defer r.Body.Close()
	n, err := s.ssh.UploadSFTP(r.Context(), asset, remotePath, r.Body, p.User, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadGateway, "sftp_upload_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"uploadedBytes": n, "path": remotePath})
}

func (s *Server) handleServerOpsInspect(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	kind := r.URL.Query().Get("kind")
	if kind == "" {
		kind = "processes"
	}
	res, err := s.ssh.InspectServer(r.Context(), asset, kind, p.User, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadGateway, "server_ops_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleListRecordings(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 50)
	items, err := s.store.ListSSHRecordings(r.Context(), r.URL.Query().Get("assetId"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetRecordingCast(w http.ResponseWriter, r *http.Request) {
	rec, err := s.store.GetSSHRecording(r.Context(), r.PathValue("recordingId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "录屏记录不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	rc, err := s.recStorage.OpenReader(r.Context(), rec.StorageKey)
	if err != nil {
		writeError(w, http.StatusNotFound, "recording_file_missing", err.Error())
		return
	}
	defer rc.Close()

	plain, err := recording.ReadCastPlaintext(rc)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decompress_failed", err.Error())
		return
	}
	w.Header().Set("Content-Type", "application/x-asciicast")
	w.Header().Set("Content-Length", strconv.Itoa(len(plain)))
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(plain)
}

func (s *Server) handleListAuditLogs(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 50)
	q := r.URL.Query()
	var fromMs, toMs int64
	if v, err := strconv.ParseInt(q.Get("fromMs"), 10, 64); err == nil {
		fromMs = v
	}
	if v, err := strconv.ParseInt(q.Get("toMs"), 10, 64); err == nil {
		toMs = v
	}
	items, err := s.audit.Search(r.Context(), db.AuditFilter{
		UserID:    q.Get("userId"),
		Username:  q.Get("username"),
		AssetID:   q.Get("assetId"),
		OpKind:    q.Get("opKind"),
		RiskLevel: q.Get("riskLevel"),
		ClientIP:  q.Get("clientIp"),
		FromMs:    fromMs,
		ToMs:      toMs,
		Limit:     limit,
		Offset:    offset,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}
