package httpapi

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base32"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"runtime"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// ---------------- NoSQL / MQ Inspector (MongoDB / Kafka / ZooKeeper / ClickHouse) ----------------

func defaultPortForNoSqlMQ(drv string) (kind string, port int) {
	d := strings.ToLower(drv)
	switch {
	case strings.Contains(d, "mongo"):
		return "mongodb", 27017
	case strings.Contains(d, "kafka"):
		return "kafka", 9092
	case strings.Contains(d, "zookeeper") || d == "zk":
		return "zookeeper", 2181
	case strings.Contains(d, "clickhouse"):
		return "clickhouse", 8123
	default:
		return d, 0
	}
}

func isNoSqlReadAction(action string) bool {
	switch strings.ToLower(strings.TrimSpace(action)) {
	case "", "overview", "collections", "topics", "znodes", "tables", "query", "status", "list", "get", "describe":
		return true
	default:
		return false
	}
}

func (s *Server) handleNoSqlMqInspect(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		Action     string `json:"action"` // overview | collections | topics | znodes | tables | query
		Database   string `json:"database"`
		Collection string `json:"collection"`
		Topic      string `json:"topic"`
		Path       string `json:"path"`
		Query      string `json:"query"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.Action == "" {
		req.Action = "overview"
	}
	if !isNoSqlReadAction(req.Action) {
		if asset.EnvTier == "prod" || asset.ReadOnly || !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "nosql_write_blocked", "生产或只读数据源禁止直接执行非只读 NoSQL/MQ 操作 ("+req.Action+")")
			return
		}
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	kind, defPort := defaultPortForNoSqlMQ(asset.DriverKey)
	port := prof.Port
	if port <= 0 {
		port = defPort
	}
	dbName := firstString(req.Database, asset.DBName)

	reachable := false
	var latencyMs int64
	var probeErr string
	var wireDetail string
	items := make([]any, 0)

	if prof.Host != "" && port > 0 {
		addr := net.JoinHostPort(prof.Host, strconv.Itoa(port))
		t0 := time.Now()
		conn, dialErr := net.DialTimeout("tcp", addr, 2*time.Second)
		latencyMs = time.Since(t0).Milliseconds()
		if dialErr != nil {
			probeErr = dialErr.Error()
		} else {
			reachable = true
			if kind == "zookeeper" {
				_ = conn.SetDeadline(time.Now().Add(1500 * time.Millisecond))
				if _, wErr := conn.Write([]byte("ruok\n")); wErr == nil {
					buf := make([]byte, 1024)
					if n, _ := conn.Read(buf); n > 0 {
						wireDetail = strings.TrimSpace(string(buf[:n]))
					}
				}
			}
			_ = conn.Close()

			if kind == "clickhouse" {
				scheme := "http"
				if prof.TLSEnabled {
					scheme = "https"
				}
				chSQL := "SHOW TABLES FORMAT JSON"
				if strings.TrimSpace(req.Query) != "" && isNoSqlReadAction(req.Action) {
					chSQL = req.Query
				}
				u := fmt.Sprintf("%s://%s/?query=%s", scheme, addr, url.QueryEscape(chSQL))
				if code, raw, hErr := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil); hErr == nil && code < 400 {
					var parsed map[string]any
					if json.Unmarshal(raw, &parsed) == nil {
						if data, ok := parsed["data"].([]any); ok {
							items = data
						}
					}
				}
			}
		}
	}

	summary := map[string]any{
		"host":       prof.Host,
		"port":       port,
		"database":   dbName,
		"driver":     asset.DriverKey,
		"kind":       kind,
		"action":     req.Action,
		"reachable":  reachable,
		"latencyMs":  latencyMs,
		"probeError": probeErr,
	}
	if wireDetail != "" {
		summary["wireDetail"] = wireDetail
	}

	resp := map[string]any{
		"kind":       kind,
		"action":     req.Action,
		"reachable":  reachable,
		"latencyMs":  latencyMs,
		"probeError": probeErr,
		"summary":    summary,
		"items":      items,
	}
	switch kind {
	case "mongodb":
		summary["wireProtocol"] = "OP_MSG"
		resp["collections"] = items
	case "kafka":
		summary["protocol"] = "Kafka Binary TCP"
		resp["topics"] = items
	case "zookeeper":
		summary["protocol"] = "ZooKeeper 4-Letter / Jute"
		resp["znodes"] = items
	case "clickhouse":
		summary["protocol"] = "ClickHouse HTTP/Native"
		resp["tables"] = items
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "nosql", "inspect_"+kind, "low", clientIP(r), map[string]any{
		"action":    req.Action,
		"reachable": reachable,
	})
	writeJSON(w, http.StatusOK, resp)
}

// ---------------- Batch SSH Exec & Active Session Management ----------------

func (s *Server) handleBatchSSHExec(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetIDs []string `json:"assetIds"`
		Command  string   `json:"command"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.AssetIDs) == 0 || strings.TrimSpace(req.Command) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "目标主机列表与执行命令不能为空")
		return
	}

	assets := make([]db.Asset, 0, len(req.AssetIDs))
	for _, id := range req.AssetIDs {
		asset, ok := s.loadAuthorizedAsset(w, r, id, "", "")
		if !ok {
			return
		}
		assets = append(assets, asset)
	}

	results := s.ssh.ExecBatchCommand(r.Context(), p.User.ID, p.User.Username, assets, req.Command)
	writeJSON(w, http.StatusOK, map[string]any{
		"command": req.Command,
		"results": results,
	})
}

func (s *Server) handleListActiveSSHSessions(w http.ResponseWriter, r *http.Request) {
	items := s.ssh.ListActiveSessions()
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleWatchSSHSession(w http.ResponseWriter, r *http.Request) {
	view, ok := s.ssh.WatchSession(r.PathValue("sessionId"))
	if !ok {
		writeError(w, http.StatusNotFound, "not_found", "活跃 SSH 会话不存在或已结束")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"session": view})
}

func (s *Server) handleWatchSSHSessionWS(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	mode := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("mode")))
	if mode != "collab" {
		mode = "watch"
	}
	if mode == "collab" && !p.IsSuperAdmin && !p.HasCapability("server_ops:control") {
		writeError(w, http.StatusForbidden, "forbidden", "协同接管 SSH 会话需要 server_ops:control 权限")
		return
	}
	s.ssh.ServeWatchWS(w, r, r.PathValue("sessionId"), p.User, mode, clientIP(r))
}

func (s *Server) handleTerminateSSHSession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !s.requireSensitiveOpMFA(w, r, p, "强断 SSH 会话") {
		return
	}
	if !s.ssh.TerminateSession(r.PathValue("sessionId"), p.User.Username) {
		writeError(w, http.StatusNotFound, "not_found", "活跃 SSH 会话不存在或已结束")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"terminated": true})
}

// ---------------- Pure-Go RFC 6238 TOTP MFA ----------------

func generateTOTPForStep(secret string, step int64) (string, error) {
	clean := strings.ToUpper(strings.TrimSpace(secret))
	clean = strings.ReplaceAll(clean, " ", "")
	key, err := base32.StdEncoding.WithPadding(base32.NoPadding).DecodeString(clean)
	if err != nil {
		key, err = base32.StdEncoding.DecodeString(clean)
		if err != nil {
			return "", fmt.Errorf("invalid base32 TOTP secret: %w", err)
		}
	}
	var msg [8]byte
	binary.BigEndian.PutUint64(msg[:], uint64(step))
	mac := hmac.New(sha1.New, key)
	_, _ = mac.Write(msg[:])
	sum := mac.Sum(nil)
	offset := sum[len(sum)-1] & 0x0f
	binCode := (uint32(sum[offset]&0x7f) << 24) |
		(uint32(sum[offset+1]) << 16) |
		(uint32(sum[offset+2]) << 8) |
		uint32(sum[offset+3])
	return fmt.Sprintf("%06d", binCode%1000000), nil
}

func verifyTOTPCode(secret, code string, now time.Time) bool {
	trimmed := strings.TrimSpace(code)
	if len(trimmed) != 6 {
		return false
	}
	curStep := now.Unix() / 30
	for _, delta := range []int64{-1, 0, 1} {
		step := curStep + delta
		if step < 0 {
			continue
		}
		expected, err := generateTOTPForStep(secret, step)
		if err == nil && subtle.ConstantTimeCompare([]byte(expected), []byte(trimmed)) == 1 {
			return true
		}
	}
	return false
}

func (s *Server) handleMFAStatus(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeJSON(w, http.StatusOK, map[string]any{
			"enabled":    false,
			"configured": false,
		})
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"enabled":    mfa.Enabled,
		"configured": mfa.SecretBlob != "",
		"updatedMs":  mfa.UpdatedMs,
	})
}

func (s *Server) handleMFASetup(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	rawSecret := make([]byte, 20)
	if _, err := rand.Read(rawSecret); err != nil {
		writeError(w, http.StatusInternalServerError, "rand_failed", err.Error())
		return
	}
	secret := base32.StdEncoding.WithPadding(base32.NoPadding).EncodeToString(rawSecret)
	encBlob, err := s.vault.Encrypt([]byte(secret))
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
		return
	}
	if _, err := s.store.UpsertUserMFA(r.Context(), db.UserMFA{
		UserID:     p.User.ID,
		SecretBlob: encBlob,
		Enabled:    false,
	}); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	issuer := "Quesail"
	otpauthURL := fmt.Sprintf("otpauth://totp/%s:%s?secret=%s&issuer=%s&algorithm=SHA1&digits=6&period=30",
		url.PathEscape(issuer),
		url.PathEscape(p.User.Username),
		secret,
		url.QueryEscape(issuer),
	)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "auth", "mfa_setup", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusOK, map[string]any{
		"secret":     secret,
		"otpauthUrl": otpauthURL,
		"issuer":     issuer,
		"account":    p.User.Username,
	})
}

func (s *Server) handleMFAVerify(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Code string `json:"code"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	if errors.Is(err, db.ErrNotFound) || mfa.SecretBlob == "" {
		writeError(w, http.StatusBadRequest, "mfa_not_configured", "请先初始化 MFA 密钥")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	secretBytes, err := s.vault.Decrypt(mfa.SecretBlob)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if !verifyTOTPCode(string(secretBytes), req.Code, time.Now()) {
		writeError(w, http.StatusBadRequest, "invalid_totp", "动态验证码无效或已过期")
		return
	}
	mfa.Enabled = true
	if _, err := s.store.UpsertUserMFA(r.Context(), mfa); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "auth", "mfa_verify_enable", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusOK, map[string]any{
		"enabled":  true,
		"verified": true,
	})
}

func (s *Server) handleMFADisable(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Code string `json:"code"`
	}
	_ = decodeJSON(r, &req)

	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeJSON(w, http.StatusOK, map[string]any{"enabled": false})
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if mfa.Enabled && strings.TrimSpace(req.Code) != "" {
		secretBytes, err := s.vault.Decrypt(mfa.SecretBlob)
		if err != nil || !verifyTOTPCode(string(secretBytes), req.Code, time.Now()) {
			writeError(w, http.StatusBadRequest, "invalid_totp", "动态验证码无效")
			return
		}
	}
	mfa.Enabled = false
	if _, err := s.store.UpsertUserMFA(r.Context(), mfa); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "auth", "mfa_disable", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusOK, map[string]any{"enabled": false})
}

// ---------------- Notification Channels ----------------

func (s *Server) handleListNotificationChannels(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListNotificationChannels(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleUpsertNotificationChannel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.NotificationChannel
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.ChannelType = strings.ToLower(strings.TrimSpace(req.ChannelType))
	if req.ChannelType == "" {
		req.ChannelType = "webhook"
	}
	switch req.ChannelType {
	case "feishu", "dingtalk", "wecom", "webhook":
	default:
		writeError(w, http.StatusBadRequest, "invalid_channel_type", "不支持的通知渠道类型")
		return
	}
	if strings.TrimSpace(req.ChannelName) == "" || strings.TrimSpace(req.WebhookURL) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "渠道名称与 Webhook URL 不能为空")
		return
	}
	saved, err := s.store.UpsertNotificationChannel(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "upsert_notification_channel", "medium", clientIP(r), map[string]any{
		"channelId":   saved.ID,
		"channelType": saved.ChannelType,
	})
	writeJSON(w, http.StatusCreated, map[string]any{"item": saved})
}

func (s *Server) handleDeleteNotificationChannel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("channelId")
	if err := s.store.DeleteNotificationChannel(r.Context(), id); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "通知渠道不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "delete_notification_channel", "medium", clientIP(r), map[string]any{"channelId": id})
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleTestNotificationChannel(w http.ResponseWriter, r *http.Request) {
	ch, err := s.store.GetNotificationChannel(r.Context(), r.PathValue("channelId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "通知渠道不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if err := dispatchNotification(r.Context(), ch, "Quesail 测试通知", "这是一条来自 Quesail 控制平面的测试通知。"); err != nil {
		writeError(w, http.StatusBadGateway, "webhook_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func dispatchNotification(ctx context.Context, ch db.NotificationChannel, title, body string) error {
	var payload map[string]any
	switch strings.ToLower(strings.TrimSpace(ch.ChannelType)) {
	case "feishu":
		payload = map[string]any{
			"msg_type": "text",
			"content": map[string]string{
				"text": title + "\n" + body,
			},
		}
		if ch.SecretToken != "" {
			ts := strconv.FormatInt(time.Now().Unix(), 10)
			mac := hmac.New(sha256.New, []byte(ts+"\n"+ch.SecretToken))
			payload["timestamp"] = ts
			payload["sign"] = base64.StdEncoding.EncodeToString(mac.Sum(nil))
		}
	case "dingtalk":
		payload = map[string]any{
			"msgtype": "markdown",
			"markdown": map[string]string{
				"title": title,
				"text":  "### " + title + "\n\n" + body,
			},
		}
	case "wecom":
		payload = map[string]any{
			"msgtype": "markdown",
			"markdown": map[string]string{
				"content": "### " + title + "\n" + body,
			},
		}
	default:
		payload = map[string]any{
			"title":     title,
			"body":      body,
			"timestamp": time.Now().UnixMilli(),
		}
	}

	raw, err := json.Marshal(payload)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, ch.WebhookURL, bytes.NewReader(raw))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	if ch.SecretToken != "" {
		req.Header.Set("X-Quesail-Token", ch.SecretToken)
	}
	client := &http.Client{Timeout: 5 * time.Second}
	resp, err := client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode >= 300 {
		return fmt.Errorf("webhook returned status %d", resp.StatusCode)
	}
	return nil
}

// ---------------- Ticket Maintenance Window Scheduling ----------------

func (s *Server) handleGetTicketSchedule(w http.ResponseWriter, r *http.Request) {
	ticketID := r.PathValue("ticketId")
	if _, err := s.store.GetTicketByID(r.Context(), ticketID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	ts, err := s.store.GetTicketSchedule(r.Context(), ticketID)
	if errors.Is(err, db.ErrNotFound) {
		writeJSON(w, http.StatusOK, map[string]any{"scheduled": false, "ticketId": ticketID})
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"scheduled": true, "schedule": ts})
}

func (s *Server) handleScheduleTicket(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	ticketID := r.PathValue("ticketId")
	tkt, err := s.store.GetTicketByID(r.Context(), ticketID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var req struct {
		ScheduledMs int64  `json:"scheduledMs"`
		WindowLabel string `json:"windowLabel"`
		Status      string `json:"status"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	status := strings.ToLower(strings.TrimSpace(req.Status))
	if status == "" {
		status = "scheduled"
	}
	if status != "cancelled" && req.ScheduledMs <= 0 {
		writeError(w, http.StatusBadRequest, "invalid_schedule", "scheduledMs 必须为有效时间戳")
		return
	}
	if status == "scheduled" && tkt.TicketState != "approved" && tkt.TicketState != "pending" {
		writeError(w, http.StatusConflict, "invalid_ticket_state", "当前工单状态不可设置定时执行窗口")
		return
	}

	saved, err := s.store.UpsertTicketSchedule(r.Context(), db.TicketSchedule{
		TicketID:    ticketID,
		ScheduledMs: req.ScheduledMs,
		WindowLabel: req.WindowLabel,
		Status:      status,
		ScheduledBy: p.User.Username,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, tkt.AssetID, tkt.EnvTier, "ticket", "schedule_window", "medium", clientIP(r), map[string]any{
		"ticketId":    ticketID,
		"scheduledMs": saved.ScheduledMs,
		"windowLabel": saved.WindowLabel,
		"status":      saved.Status,
	})
	writeJSON(w, http.StatusOK, map[string]any{"schedule": saved})
}

func (s *Server) startTicketScheduler() {
	if s.store == nil || s.ticket == nil {
		return
	}
	go func() {
		ticker := time.NewTicker(2 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-s.bgCtx.Done():
				return
			case <-ticker.C:
				s.processDueTicketSchedules(s.bgCtx)
			}
		}
	}()
}

func (s *Server) processDueTicketSchedules(ctx context.Context) {
	if ctx.Err() != nil || s.store == nil || s.ticket == nil {
		return
	}
	if ok, err := s.store.TryAcquireDistLock(ctx, "scheduler:ticket_exec", firstString(s.nodeID, "node-local"), 4000); err != nil || !ok {
		return
	}
	defer s.sweepTicketGovernanceSLA(ctx)
	due, err := s.store.ListDueTicketSchedules(ctx, time.Now().UnixMilli())
	if err != nil || len(due) == 0 {
		return
	}
	for _, ts := range due {
		tkt, err := s.store.GetTicketByID(ctx, ts.TicketID)
		if err != nil || tkt.TicketState != "approved" {
			continue
		}
		ts.Status = "executing"
		_, _ = s.store.UpsertTicketSchedule(ctx, ts)

		execActor := db.User{ID: tkt.ApplicantID, Username: firstString(ts.ScheduledBy, "scheduler")}
		if u, uErr := s.store.GetUserByUsername(ctx, ts.ScheduledBy); uErr == nil {
			execActor = u
		}
		_, execErr := s.ticket.Execute(ctx, tkt.ID, execActor, "scheduler")
		if execErr != nil {
			ts.Status = "failed"
			ts.ErrorMsg = execErr.Error()
		} else {
			ts.Status = "succeeded"
			ts.ErrorMsg = ""
		}
		_, _ = s.store.UpsertTicketSchedule(ctx, ts)
	}
}

// ---------------- Desktop Sync Bundle ----------------

func (s *Server) handleDesktopSyncBundle(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	projIDs, err := s.rbac.AccessibleProjectIDs(r.Context(), p)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	assets := make([]db.Asset, 0)
	if p.IsSuperAdmin || len(projIDs) > 0 {
		loaded, err := s.store.ListAssets(r.Context(), projIDs, "")
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		for _, a := range loaded {
			a.SecretBlob = "" // never export secrets or encrypted credential blobs
			a = sanitizeAssetForPrincipal(a, p)
			assets = append(assets, a)
		}
	}
	envPolicies, err := s.store.ListEnvPolicies(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	savedQueries, err := s.store.ListSavedQueries(r.Context(), p.User.Username)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"version":      "1",
		"exportedAtMs": time.Now().UnixMilli(),
		"assets":       assets,
		"envPolicies":  envPolicies,
		"savedQueries": savedQueries,
		"preferences":  s.loadPlatformPreferences(r.Context()),
	})
}

// ---------------- Prometheus Metrics ----------------

func (s *Server) handlePrometheusMetrics(w http.ResponseWriter, r *http.Request) {
	var activeSSH, sshWatchers int
	if s.ssh != nil {
		activeSSH = len(s.ssh.ListActiveSessions())
		sshWatchers = s.ssh.TotalWatcherCount()
	}
	var exportCount int64
	var migrationCount int64
	ticketStateCounts := map[string]int{
		"pending": 0, "approved": 0, "rejected": 0, "succeeded": 0, "failed": 0, "cancelled": 0,
	}
	var sensitiveTagCount int
	if s.store != nil {
		exportCount, _ = s.store.CountExportJobs(r.Context())
		migrationCount, _ = s.store.CountMigrationJobs(r.Context())
		if tkts, tErr := s.store.ListTickets(r.Context(), db.TicketFilter{Limit: 2000}); tErr == nil {
			for _, tk := range tkts {
				ticketStateCounts[tk.TicketState]++
			}
		}
		if tags, sErr := s.store.ListSensitiveColumnTags(r.Context(), db.SensitiveColumnFilter{Limit: 2000}); sErr == nil {
			sensitiveTagCount = len(tags)
		}
	}
	httpReqs := s.httpRequests.Load()
	http2xx := s.httpStatus2xx.Load()
	http3xx := s.httpStatus3xx.Load()
	http4xx := s.httpStatus4xx.Load()
	http5xx := s.httpStatus5xx.Load()
	httpDurSumSec := float64(s.httpDurationMsSum.Load()) / 1000.0
	goroutines := runtime.NumGoroutine()
	uptimeSec := time.Since(s.startedAt).Seconds()

	w.Header().Set("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	var b strings.Builder
	fmt.Fprintf(&b, "# HELP quesail_http_requests_total Total HTTP requests handled by quesail-web.\n")
	fmt.Fprintf(&b, "# TYPE quesail_http_requests_total counter\n")
	fmt.Fprintf(&b, "quesail_http_requests_total %d\n", httpReqs)
	fmt.Fprintf(&b, "# HELP quesail_http_responses_total HTTP responses grouped by status class.\n")
	fmt.Fprintf(&b, "# TYPE quesail_http_responses_total counter\n")
	fmt.Fprintf(&b, "quesail_http_responses_total{class=\"2xx\"} %d\n", http2xx)
	fmt.Fprintf(&b, "quesail_http_responses_total{class=\"3xx\"} %d\n", http3xx)
	fmt.Fprintf(&b, "quesail_http_responses_total{class=\"4xx\"} %d\n", http4xx)
	fmt.Fprintf(&b, "quesail_http_responses_total{class=\"5xx\"} %d\n", http5xx)
	fmt.Fprintf(&b, "# HELP quesail_http_request_duration_seconds_sum Cumulative HTTP request handling duration in seconds.\n")
	fmt.Fprintf(&b, "# TYPE quesail_http_request_duration_seconds_sum counter\n")
	fmt.Fprintf(&b, "quesail_http_request_duration_seconds_sum %.3f\n", httpDurSumSec)

	fmt.Fprintf(&b, "# HELP quesail_active_ssh_sessions Number of currently active SSH PTY sessions.\n")
	fmt.Fprintf(&b, "# TYPE quesail_active_ssh_sessions gauge\n")
	fmt.Fprintf(&b, "quesail_active_ssh_sessions %d\n", activeSSH)
	fmt.Fprintf(&b, "# HELP quesail_active_ssh_watchers Number of active bastion SSH live-watch/collab WebSocket sessions.\n")
	fmt.Fprintf(&b, "# TYPE quesail_active_ssh_watchers gauge\n")
	fmt.Fprintf(&b, "quesail_active_ssh_watchers %d\n", sshWatchers)
	fmt.Fprintf(&b, "# HELP quesail_go_goroutines Number of goroutines that currently exist.\n")
	fmt.Fprintf(&b, "# TYPE quesail_go_goroutines gauge\n")
	fmt.Fprintf(&b, "quesail_go_goroutines %d\n", goroutines)
	fmt.Fprintf(&b, "# HELP quesail_process_uptime_seconds Process uptime in seconds.\n")
	fmt.Fprintf(&b, "# TYPE quesail_process_uptime_seconds gauge\n")
	fmt.Fprintf(&b, "quesail_process_uptime_seconds %.3f\n", uptimeSec)
	fmt.Fprintf(&b, "# HELP quesail_export_jobs_total Total persisted export jobs.\n")
	fmt.Fprintf(&b, "# TYPE quesail_export_jobs_total gauge\n")
	fmt.Fprintf(&b, "quesail_export_jobs_total %d\n", exportCount)
	fmt.Fprintf(&b, "# HELP quesail_migration_jobs_total Total persisted migration jobs.\n")
	fmt.Fprintf(&b, "# TYPE quesail_migration_jobs_total gauge\n")
	fmt.Fprintf(&b, "quesail_migration_jobs_total %d\n", migrationCount)
	fmt.Fprintf(&b, "# HELP quesail_sensitive_column_tags_total Total discovered or configured PII column tags.\n")
	fmt.Fprintf(&b, "# TYPE quesail_sensitive_column_tags_total gauge\n")
	fmt.Fprintf(&b, "quesail_sensitive_column_tags_total %d\n", sensitiveTagCount)

	fmt.Fprintf(&b, "# HELP quesail_tickets_by_state Persisted change tickets grouped by current state.\n")
	fmt.Fprintf(&b, "# TYPE quesail_tickets_by_state gauge\n")
	for st, cnt := range ticketStateCounts {
		fmt.Fprintf(&b, "quesail_tickets_by_state{state=%q} %d\n", st, cnt)
	}

	if s.audit != nil {
		lowCnt, medCnt, highCnt := s.audit.RiskCounts()
		fmt.Fprintf(&b, "# HELP quesail_audit_events_total Audit events recorded since process start by risk level.\n")
		fmt.Fprintf(&b, "# TYPE quesail_audit_events_total counter\n")
		fmt.Fprintf(&b, "quesail_audit_events_total{risk=\"low\"} %d\n", lowCnt)
		fmt.Fprintf(&b, "quesail_audit_events_total{risk=\"medium\"} %d\n", medCnt)
		fmt.Fprintf(&b, "quesail_audit_events_total{risk=\"high\"} %d\n", highCnt)
		if fwd := s.audit.SIEMForwarder(); fwd != nil {
			ss := fwd.Stats()
			fmt.Fprintf(&b, "# HELP quesail_siem_events_sent_total Total audit events successfully pushed to external SIEM sinks.\n")
			fmt.Fprintf(&b, "# TYPE quesail_siem_events_sent_total counter\n")
			fmt.Fprintf(&b, "quesail_siem_events_sent_total %d\n", ss.SentTotal)
			fmt.Fprintf(&b, "# HELP quesail_siem_events_failed_total Total failed SIEM delivery attempts.\n")
			fmt.Fprintf(&b, "# TYPE quesail_siem_events_failed_total counter\n")
			fmt.Fprintf(&b, "quesail_siem_events_failed_total %d\n", ss.FailedTotal)
			fmt.Fprintf(&b, "# HELP quesail_siem_events_dropped_total Total audit events dropped due to full SIEM queue.\n")
			fmt.Fprintf(&b, "# TYPE quesail_siem_events_dropped_total counter\n")
			fmt.Fprintf(&b, "quesail_siem_events_dropped_total %d\n", ss.DroppedTotal)
		}
	}

	var sseSubs int
	if s.events != nil {
		sseSubs = s.events.SubscriberCount()
	}
	fmt.Fprintf(&b, "# HELP quesail_events_subscribers Active SSE event stream subscribers on this node.\n")
	fmt.Fprintf(&b, "# TYPE quesail_events_subscribers gauge\n")
	fmt.Fprintf(&b, "quesail_events_subscribers %d\n", sseSubs)

	if s.redisBus != nil {
		rs := s.redisBus.Stats()
		connVal := 0
		if rs.Connected {
			connVal = 1
		}
		fmt.Fprintf(&b, "# HELP quesail_redis_bus_connected Whether the Redis cross-replica event bus is connected (1/0).\n")
		fmt.Fprintf(&b, "# TYPE quesail_redis_bus_connected gauge\n")
		fmt.Fprintf(&b, "quesail_redis_bus_connected %d\n", connVal)
		fmt.Fprintf(&b, "# HELP quesail_redis_bus_published_total Total SSE events published to Redis Pub/Sub.\n")
		fmt.Fprintf(&b, "# TYPE quesail_redis_bus_published_total counter\n")
		fmt.Fprintf(&b, "quesail_redis_bus_published_total %d\n", rs.PublishedTotal)
		fmt.Fprintf(&b, "# HELP quesail_redis_bus_received_total Total remote-node SSE events received from Redis Pub/Sub.\n")
		fmt.Fprintf(&b, "# TYPE quesail_redis_bus_received_total counter\n")
		fmt.Fprintf(&b, "quesail_redis_bus_received_total %d\n", rs.ReceivedTotal)
		fmt.Fprintf(&b, "# HELP quesail_redis_bus_errors_total Total Redis Pub/Sub transport or codec errors.\n")
		fmt.Fprintf(&b, "# TYPE quesail_redis_bus_errors_total counter\n")
		fmt.Fprintf(&b, "quesail_redis_bus_errors_total %d\n", rs.ErrorsTotal)
	}

	var activeLocks int
	if s.store != nil {
		if locks, err := s.store.ListDistLocks(r.Context()); err == nil {
			nowMs := time.Now().UnixMilli()
			for _, lk := range locks {
				if lk.LeaseUntilMs >= nowMs {
					activeLocks++
				}
			}
		}
	}
	fmt.Fprintf(&b, "# HELP quesail_cluster_active_locks Active distributed lease locks held in control plane.\n")
	fmt.Fprintf(&b, "# TYPE quesail_cluster_active_locks gauge\n")
	fmt.Fprintf(&b, "quesail_cluster_active_locks %d\n", activeLocks)

	if sp, ok := s.worker.(worker.StatsProvider); ok {
		ps := sp.Stats()
		for _, ln := range ps.Lanes {
			connVal := 0
			if ln.Connected {
				connVal = 1
			}
			fmt.Fprintf(&b, "quesail_worker_lane_connected{lane=%q} %d\n", ln.Name, connVal)
			fmt.Fprintf(&b, "quesail_worker_lane_inflight{lane=%q} %d\n", ln.Name, ln.InFlight)
			fmt.Fprintf(&b, "quesail_worker_lane_calls_total{lane=%q} %d\n", ln.Name, ln.TotalCalls)
			fmt.Fprintf(&b, "quesail_worker_lane_errors_total{lane=%q} %d\n", ln.Name, ln.TotalErrors)
			fmt.Fprintf(&b, "quesail_worker_lane_reconnects_total{lane=%q} %d\n", ln.Name, ln.Reconnects)
		}
	}
	_, _ = io.WriteString(w, b.String())
}
