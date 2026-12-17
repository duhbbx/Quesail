package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"html"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
)

func (s *Server) callbackSecretKey() []byte {
	if len(s.cfg.JWTSecret) > 0 {
		return s.cfg.JWTSecret
	}
	return s.cfg.MasterKey
}

func (s *Server) resolveNotifyBaseURL(r *http.Request) string {
	settings := notify.LoadSettings(context.Background(), s.store)
	if strings.TrimSpace(settings.PublicBaseURL) != "" {
		return strings.TrimRight(strings.TrimSpace(settings.PublicBaseURL), "/")
	}
	if r != nil && r.Host != "" {
		scheme := "http"
		if r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https") {
			scheme = "https"
		}
		return scheme + "://" + r.Host
	}
	return ""
}

func (s *Server) notifyTicketAsync(tkt db.Ticket, reason string) {
	if s.store == nil {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
		defer cancel()

		settings := notify.LoadSettings(ctx, s.store)
		baseURL := strings.TrimRight(strings.TrimSpace(settings.PublicBaseURL), "/")

		var payload ticket.Payload
		_ = json.Unmarshal(tkt.PayloadJSON, &payload)

		evKind := "ticket." + reason
		severity := "info"
		title := fmt.Sprintf("[%s] %s", tkt.TicketNo, tkt.Title)
		var actions []notify.CardAction

		switch reason {
		case "created", "rollback_created":
			evKind = "ticket.created"
			if tkt.RiskLevel == "high" || tkt.EnvTier == "prod" {
				severity = "critical"
			} else {
				severity = "warning"
			}
			title = fmt.Sprintf("待审批工单 [%s]: %s", tkt.TicketNo, tkt.Title)
			if tkt.TicketState == "pending" {
				actions = notify.BuildTicketActions(s.callbackSecretKey(), baseURL, tkt.ID)
			}
		case "approved":
			switch tkt.TicketState {
			case "rejected":
				evKind = "ticket.rejected"
				severity = "warning"
				title = fmt.Sprintf("工单已驳回 [%s]: %s", tkt.TicketNo, tkt.Title)
			case "approved":
				evKind = "ticket.approved"
				severity = "success"
				title = fmt.Sprintf("工单已批准 [%s]: %s", tkt.TicketNo, tkt.Title)
			}
		case "executed":
			if tkt.TicketState == "failed" {
				evKind = "ticket.failed"
				severity = "critical"
				title = fmt.Sprintf("工单执行失败 [%s]: %s", tkt.TicketNo, tkt.Title)
			} else {
				evKind = "ticket.executed"
				severity = "success"
				title = fmt.Sprintf("工单执行完成 [%s]: %s", tkt.TicketNo, tkt.Title)
			}
		}

		var fields []notify.EventField
		fields = append(fields, notify.EventField{Label: "环境", Value: firstString(tkt.EnvTier, "-")})
		fields = append(fields, notify.EventField{Label: "数据源", Value: firstString(tkt.AssetName, tkt.AssetID)})
		if payload.Database != "" {
			fields = append(fields, notify.EventField{Label: "数据库", Value: payload.Database})
		}
		fields = append(fields, notify.EventField{Label: "风险等级", Value: tkt.RiskLevel})
		fields = append(fields, notify.EventField{Label: "当前状态", Value: tkt.TicketState})
		if tkt.ApplicantName != "" {
			fields = append(fields, notify.EventField{Label: "申请人", Value: tkt.ApplicantName})
		}

		notify.DispatchEvent(ctx, s.store, notify.EventPayload{
			EventKind:  evKind,
			RefID:      tkt.TicketNo,
			Title:      title,
			Summary:    fmt.Sprintf("工单类型：%s", tkt.TicketKind),
			Severity:   severity,
			SQLSnippet: payload.SQL,
			Fields:     fields,
			Actions:    actions,
		})
	}()
}

func (s *Server) notifyAccessRequestAsync(req db.DBAccessRequest) {
	if s.store == nil {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
		defer cancel()
		notify.DispatchEvent(ctx, s.store, notify.EventPayload{
			EventKind: "access_request.created",
			RefID:     req.RequestNo,
			Title:     fmt.Sprintf("新的库权限申请 [%s]", req.RequestNo),
			Summary:   fmt.Sprintf("%s 申请 [%s] (%s)：%s", req.ApplicantName, req.RequestedScope, req.AccessMode, req.Reason),
			Severity:  "info",
			Fields: []notify.EventField{
				{Label: "申请人", Value: req.ApplicantName},
				{Label: "权限级别", Value: req.AccessMode},
				{Label: "申请范围", Value: req.RequestedScope},
			},
		})
	}()
}

func (s *Server) handleGetNotifySettings(w http.ResponseWriter, r *http.Request) {
	settings := notify.LoadSettings(r.Context(), s.store)
	writeJSON(w, http.StatusOK, map[string]any{
		"settings":        settings,
		"supportedEvents": notify.DefaultSubscribedEvents,
	})
}

func (s *Server) handleSaveNotifySettings(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req notify.Settings
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.PublicBaseURL = strings.TrimRight(strings.TrimSpace(req.PublicBaseURL), "/")
	if req.SubscribedEvents == nil {
		req.SubscribedEvents = []string{}
	}
	raw, _ := json.Marshal(req)
	if err := s.store.SetSetting(r.Context(), notify.SettingKeyNotify, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "governance", "save_notify_settings", "medium", clientIP(r), req)
	writeJSON(w, http.StatusOK, map[string]any{"settings": req})
}

func (s *Server) handleListNotifyDeliveries(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 100)
	items, err := s.store.ListNotificationDeliveryLogs(r.Context(), r.URL.Query().Get("channelId"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleTestNotificationCard(w http.ResponseWriter, r *http.Request) {
	ch, err := s.store.GetNotificationChannel(r.Context(), r.PathValue("channelId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "通知渠道不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	baseURL := s.resolveNotifyBaseURL(r)
	sampleEv := notify.EventPayload{
		EventKind:  "test.card",
		RefID:      "TKT-TEST-CARD",
		Title:      "Quesail 交互式审批卡片测试",
		Summary:    "验证卡片样式、字段排版与签名审批按钮是否可达",
		Severity:   "warning",
		SQLSnippet: "ALTER TABLE public.orders ADD COLUMN remark VARCHAR(128);",
		Fields: []notify.EventField{
			{Label: "环境", Value: "prod"},
			{Label: "风险等级", Value: "medium"},
		},
		Actions: notify.BuildTicketActions(s.callbackSecretKey(), baseURL, "test-ticket-preview"),
	}
	logEntry := notify.SendToChannel(r.Context(), s.store, ch, sampleEv)
	if logEntry.DeliveryState != "sent" {
		writeError(w, http.StatusBadGateway, "webhook_failed", firstString(logEntry.ErrorMsg, "测试卡片发送失败"))
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "delivery": logEntry})
}

// resolveIMApprover picks an active user matching operatorEmail/Name or falls back to a super_admin/approver.
func (s *Server) resolveIMApprover(ctx context.Context, operatorHint string) db.User {
	users, err := s.store.ListUsers(ctx, "", nil, 100, 0)
	if err == nil {
		hint := strings.ToLower(strings.TrimSpace(operatorHint))
		if hint != "" {
			for _, u := range users {
				if u.IsActive && (strings.EqualFold(u.Email, hint) || strings.EqualFold(u.Username, hint) || strings.EqualFold(u.DisplayName, hint)) {
					return u
				}
			}
		}
		for _, u := range users {
			if !u.IsActive {
				continue
			}
			for _, rc := range u.RoleCodes {
				if rc == "super_admin" || rc == "dba" {
					return u
				}
			}
		}
		if len(users) > 0 {
			return users[0]
		}
	}
	return db.User{ID: "im-callback", Username: firstString(operatorHint, "im-callback"), DisplayName: "IM 审批回调"}
}

func (s *Server) executeSignedIMDecision(ctx context.Context, tokenStr, remark, operatorHint, sourceIP string) (db.Ticket, notify.ActionTokenClaims, error) {
	claims, err := notify.VerifyActionToken(s.callbackSecretKey(), tokenStr)
	if err != nil {
		return db.Ticket{}, notify.ActionTokenClaims{}, err
	}
	actor := s.resolveIMApprover(ctx, operatorHint)
	note := strings.TrimSpace(remark)
	if note == "" {
		note = "通过 IM 交互卡片回调"
	} else {
		note = "IM 回调：" + note
	}
	updated, err := s.ticket.Approve(ctx, claims.TicketID, actor, ticket.ApproveRequest{
		Decision: claims.Decision,
		Remark:   note,
	}, sourceIP)
	if err != nil {
		return db.Ticket{}, claims, err
	}
	single := []db.Ticket{updated}
	s.enrichTickets(ctx, single)
	updated = single[0]
	s.pushTicketEvents(updated, "approved")
	_ = s.audit.Record(ctx, actor.ID, actor.Username, updated.AssetID, updated.EnvTier, "ticket", "im_callback_"+claims.Decision, "medium", sourceIP, map[string]any{
		"ticketId":     updated.ID,
		"ticketNo":     updated.TicketNo,
		"operatorHint": operatorHint,
		"remark":       note,
	})
	return updated, claims, nil
}

func (s *Server) handleFeishuCallback(w http.ResponseWriter, r *http.Request) {
	var raw map[string]any
	if err := decodeJSON(r, &raw); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	// Feishu challenge handshake
	if tp, _ := raw["type"].(string); tp == "url_verification" {
		ch, _ := raw["challenge"].(string)
		writeJSON(w, http.StatusOK, map[string]any{"challenge": ch})
		return
	}

	actionMap, _ := raw["action"].(map[string]any)
	valMap, _ := actionMap["value"].(map[string]any)
	tok, _ := valMap["callbackToken"].(string)
	if tok == "" {
		writeError(w, http.StatusBadRequest, "missing_callback_token", "缺少签名的 callbackToken")
		return
	}

	operatorHint := ""
	if opMap, ok := raw["operator"].(map[string]any); ok {
		operatorHint, _ = opMap["open_id"].(string)
	}
	if opID, ok := raw["open_id"].(string); ok && opID != "" {
		operatorHint = opID
	}

	updated, claims, err := s.executeSignedIMDecision(r.Context(), tok, "", operatorHint, clientIP(r))
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{
			"toast": map[string]any{"type": "error", "content": err.Error()},
		})
		return
	}

	resultEv := notify.EventPayload{
		EventKind: "ticket." + claims.Decision,
		RefID:     updated.TicketNo,
		Title:     fmt.Sprintf("已由 IM 卡片处理 [%s]: %s", updated.TicketNo, updated.Title),
		Summary:   fmt.Sprintf("处理结果：**%s**（当前状态：%s）", claims.Decision, updated.TicketState),
		Severity:  "success",
		Fields: []notify.EventField{
			{Label: "环境", Value: updated.EnvTier},
			{Label: "数据源", Value: firstString(updated.AssetName, updated.AssetID)},
		},
	}
	writeJSON(w, http.StatusOK, notify.BuildFeishuCard(resultEv, ""))
}

func (s *Server) handleDingTalkWeComCallback(w http.ResponseWriter, r *http.Request) {
	var req struct {
		CallbackToken string `json:"callbackToken"`
		Remark        string `json:"remark"`
		Operator      string `json:"operator"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	updated, claims, err := s.executeSignedIMDecision(r.Context(), req.CallbackToken, req.Remark, req.Operator, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadRequest, "callback_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":       true,
		"decision": claims.Decision,
		"ticket":   updated,
	})
}

func (s *Server) handleIMActionConfirmPage(w http.ResponseWriter, r *http.Request) {
	tok := r.URL.Query().Get("token")
	claims, err := notify.VerifyActionToken(s.callbackSecretKey(), tok)
	if err != nil {
		renderActionHTML(w, http.StatusBadRequest, "回调令牌无效", err.Error(), "", false, "")
		return
	}
	detail, gErr := s.ticket.GetDetail(r.Context(), claims.TicketID)
	if gErr != nil {
		renderActionHTML(w, http.StatusNotFound, "工单不存在", "未找到对应的审批工单，请登录 Quesail 控制台查看。", "", false, "")
		return
	}
	s.enrichTicketDetail(r.Context(), &detail)
	actionLabel := "批准通过"
	if claims.Decision == "reject" {
		actionLabel = "驳回工单"
	}
	summary := fmt.Sprintf("工单 %s（%s / 环境：%s / 当前状态：%s）",
		detail.Ticket.TicketNo, detail.Ticket.Title, detail.Ticket.EnvTier, detail.Ticket.TicketState)
	canAct := detail.Ticket.TicketState == "pending"
	renderActionHTML(w, http.StatusOK, "确认执行 IM 审批动作："+actionLabel, summary, tok, canAct, actionLabel)
}

func (s *Server) handleIMActionSubmit(w http.ResponseWriter, r *http.Request) {
	var tok, remark string
	ct := strings.ToLower(r.Header.Get("Content-Type"))
	if strings.Contains(ct, "application/json") {
		var body struct {
			Token  string `json:"token"`
			Remark string `json:"remark"`
		}
		if err := decodeJSON(r, &body); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
		tok, remark = body.Token, body.Remark
	} else {
		_ = r.ParseForm()
		tok = r.FormValue("token")
		remark = r.FormValue("remark")
	}

	updated, claims, err := s.executeSignedIMDecision(r.Context(), tok, remark, "", clientIP(r))
	wantsJSON := strings.Contains(r.Header.Get("Accept"), "application/json") || strings.Contains(ct, "application/json")
	if err != nil {
		if wantsJSON {
			writeError(w, http.StatusBadRequest, "callback_failed", err.Error())
			return
		}
		renderActionHTML(w, http.StatusBadRequest, "审批操作未成功", err.Error(), "", false, "")
		return
	}
	if wantsJSON {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "decision": claims.Decision, "ticket": updated})
		return
	}
	renderActionHTML(w, http.StatusOK, "审批处理成功", fmt.Sprintf("工单 %s 当前状态：%s", updated.TicketNo, updated.TicketState), "", false, "")
}

func renderActionHTML(w http.ResponseWriter, status int, title, bodyText, token string, showForm bool, submitLabel string) {
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.WriteHeader(status)
	formHTML := ""
	if showForm {
		formHTML = fmt.Sprintf(`
<form method="POST" action="/api/v1/callbacks/im/action" style="margin-top:16px">
  <input type="hidden" name="token" value="%s" />
  <label style="display:block;font-size:13px;margin-bottom:6px">处理备注 (可选)</label>
  <input type="text" name="remark" placeholder="填写审批意见" style="width:100%%;padding:8px 10px;border:1px solid #d9d9d9;border-radius:6px;box-sizing:border-box;margin-bottom:12px" />
  <button type="submit" style="background:#1677ff;color:#fff;border:none;padding:9px 18px;border-radius:6px;cursor:pointer;font-size:14px">%s</button>
</form>`, html.EscapeString(token), html.EscapeString(submitLabel))
	}
	_, _ = fmt.Fprintf(w, `<!doctype html>
<html lang="zh-CN">
<head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>%s - Quesail</title></head>
<body style="font-family:-apple-system,BlinkMacSystemFont,Segoe UI,Roboto,sans-serif;background:#f5f7fa;margin:0;padding:32px 16px">
  <div style="max-width:520px;margin:40px auto;background:#fff;border:1px solid #e5e7eb;border-radius:10px;padding:24px">
    <h2 style="margin:0 0 10px;font-size:18px;color:#111827">%s</h2>
    <p style="margin:0;font-size:14px;line-height:1.6;color:#374151">%s</p>
    %s
    <div style="margin-top:18px;font-size:12px;color:#6b7280"><a href="/tickets" style="color:#1677ff;text-decoration:none">打开 Quesail 工单中心</a></div>
  </div>
</body>
</html>`, html.EscapeString(title), html.EscapeString(title), html.EscapeString(bodyText), formHTML)
}
