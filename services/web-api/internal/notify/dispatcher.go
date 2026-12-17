// Package notify delivers interactive IM approval cards (Feishu, DingTalk, WeCom, Webhook),
// HMAC-SHA256 signed callback action tokens, and persistent delivery tracking logs.
package notify

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

const SettingKeyNotify = "notify_settings"

// Settings stores platform-wide notification callback & event subscription config.
type Settings struct {
	PublicBaseURL    string   `json:"publicBaseUrl"`
	SubscribedEvents []string `json:"subscribedEvents"`
}

// DefaultSubscribedEvents lists all supported notification event kinds.
var DefaultSubscribedEvents = []string{
	"ticket.created",
	"ticket.approved",
	"ticket.rejected",
	"ticket.executed",
	"ticket.failed",
	"access_request.created",
	"break_glass.activated",
	"break_glass.revoked",
	"break_glass.expired",
	"online_ddl.completed",
	"online_ddl.failed",
}

// DefaultSettings returns out-of-the-box notification delivery settings.
func DefaultSettings() Settings {
	cp := make([]string, len(DefaultSubscribedEvents))
	copy(cp, DefaultSubscribedEvents)
	return Settings{
		PublicBaseURL:    "",
		SubscribedEvents: cp,
	}
}

// CardAction defines a clickable approval/navigation button on an interactive notification card.
type CardAction struct {
	Label    string `json:"label"`
	Decision string `json:"decision,omitempty"` // approve | reject | ""
	Style    string `json:"style,omitempty"`    // primary | danger | default
	TicketID string `json:"ticketId,omitempty"`
	Token    string `json:"token,omitempty"`
	URL      string `json:"url,omitempty"`
}

// EventField displays a structured key-value field in an IM card.
type EventField struct {
	Label string `json:"label"`
	Value string `json:"value"`
}

// EventPayload captures rich context for one platform notification event.
type EventPayload struct {
	EventKind  string       `json:"eventKind"`
	RefID      string       `json:"refId"`
	Title      string       `json:"title"`
	Summary    string       `json:"summary"`
	Severity   string       `json:"severity"` // info | warning | critical | success
	SQLSnippet string       `json:"sqlSnippet,omitempty"`
	Fields     []EventField `json:"fields,omitempty"`
	Actions    []CardAction `json:"actions,omitempty"`
	DetailURL  string       `json:"detailUrl,omitempty"`
}

// ActionTokenClaims holds verified claims from an IM card callback token.
type ActionTokenClaims struct {
	TicketID string `json:"ticketId"`
	Decision string `json:"decision"`
	ExpUnix  int64  `json:"expUnix"`
}

// SignActionToken creates a compact HMAC-SHA256 signed callback token (<payloadB64>.<sigHex>).
func SignActionToken(secret []byte, ticketID, decision string, ttl time.Duration) string {
	if ttl <= 0 {
		ttl = 72 * time.Hour
	}
	claims := ActionTokenClaims{
		TicketID: ticketID,
		Decision: decision,
		ExpUnix:  time.Now().Add(ttl).Unix(),
	}
	raw, _ := json.Marshal(claims)
	payload := base64.RawURLEncoding.EncodeToString(raw)
	sig := computeHMAC(secret, payload)
	return payload + "." + sig
}

// VerifyActionToken validates signature + expiration and extracts callback claims.
func VerifyActionToken(secret []byte, token string) (ActionTokenClaims, error) {
	parts := strings.Split(strings.TrimSpace(token), ".")
	if len(parts) != 2 || parts[0] == "" || parts[1] == "" {
		return ActionTokenClaims{}, errors.New("回调令牌格式无效")
	}
	expected := computeHMAC(secret, parts[0])
	if subtle.ConstantTimeCompare([]byte(expected), []byte(parts[1])) != 1 {
		return ActionTokenClaims{}, errors.New("回调令牌签名校验失败")
	}
	raw, err := base64.RawURLEncoding.DecodeString(parts[0])
	if err != nil {
		return ActionTokenClaims{}, errors.New("回调令牌解码失败")
	}
	var claims ActionTokenClaims
	if err := json.Unmarshal(raw, &claims); err != nil {
		return ActionTokenClaims{}, errors.New("回调令牌载荷解析失败")
	}
	if claims.TicketID == "" || (claims.Decision != "approve" && claims.Decision != "reject") {
		return ActionTokenClaims{}, errors.New("回调令牌操作类型无效")
	}
	if claims.ExpUnix > 0 && time.Now().Unix() > claims.ExpUnix {
		return ActionTokenClaims{}, errors.New("回调令牌已过期，请在 Web 控制台操作")
	}
	return claims, nil
}

func computeHMAC(secret []byte, payload string) string {
	key := secret
	if len(key) == 0 {
		key = []byte("quesail-notify-fallback-key")
	}
	mac := hmac.New(sha256.New, key)
	_, _ = mac.Write([]byte(payload))
	return hex.EncodeToString(mac.Sum(nil))
}

// BuildTicketActions constructs signed Approve/Reject actions and View Detail link for a pending ticket.
func BuildTicketActions(secret []byte, baseURL, ticketID string) []CardAction {
	base := strings.TrimRight(strings.TrimSpace(baseURL), "/")
	approveTok := SignActionToken(secret, ticketID, "approve", 72*time.Hour)
	rejectTok := SignActionToken(secret, ticketID, "reject", 72*time.Hour)

	actionBase := "/api/v1/callbacks/im/action?token="
	detailURL := "/tickets"
	if base != "" {
		actionBase = base + actionBase
		detailURL = base + "/tickets"
	}

	return []CardAction{
		{
			Label:    "批准通过",
			Decision: "approve",
			Style:    "primary",
			TicketID: ticketID,
			Token:    approveTok,
			URL:      actionBase + url.QueryEscape(approveTok),
		},
		{
			Label:    "驳回工单",
			Decision: "reject",
			Style:    "danger",
			TicketID: ticketID,
			Token:    rejectTok,
			URL:      actionBase + url.QueryEscape(rejectTok),
		},
		{
			Label: "查看工单详情",
			Style: "default",
			URL:   detailURL,
		},
	}
}

func feishuHeaderTemplate(severity string) string {
	switch strings.ToLower(severity) {
	case "critical":
		return "red"
	case "warning":
		return "orange"
	case "success":
		return "green"
	default:
		return "blue"
	}
}

// BuildFeishuCard generates a Feishu interactive message card JSON body (with optional webhook v2 signature).
func BuildFeishuCard(ev EventPayload, secret string) map[string]any {
	elements := make([]any, 0, 4)

	var mdLines []string
	if ev.Summary != "" {
		mdLines = append(mdLines, ev.Summary)
	}
	for _, f := range ev.Fields {
		mdLines = append(mdLines, fmt.Sprintf("**%s**: %s", f.Label, f.Value))
	}
	if ev.SQLSnippet != "" {
		snip := ev.SQLSnippet
		if len(snip) > 600 {
			snip = snip[:600] + "\n..."
		}
		mdLines = append(mdLines, "```sql\n"+snip+"\n```")
	}
	if len(mdLines) > 0 {
		elements = append(elements, map[string]any{
			"tag": "div",
			"text": map[string]any{
				"tag":     "lark_md",
				"content": strings.Join(mdLines, "\n"),
			},
		})
	}

	if len(ev.Actions) > 0 {
		btns := make([]any, 0, len(ev.Actions))
		for _, act := range ev.Actions {
			btnType := "default"
			if act.Style == "primary" {
				btnType = "primary"
			} else if act.Style == "danger" {
				btnType = "danger"
			}
			btn := map[string]any{
				"tag": "button",
				"text": map[string]any{
					"tag":     "plain_text",
					"content": act.Label,
				},
				"type": btnType,
			}
			if act.Decision != "" && act.TicketID != "" {
				btn["value"] = map[string]any{
					"ticketId":      act.TicketID,
					"decision":      act.Decision,
					"callbackToken": act.Token,
				}
				if act.URL != "" {
					btn["multi_url"] = map[string]any{
						"url":         act.URL,
						"pc_url":      act.URL,
						"android_url": act.URL,
						"ios_url":     act.URL,
					}
				}
			} else if act.URL != "" {
				btn["url"] = act.URL
			}
			btns = append(btns, btn)
		}
		elements = append(elements, map[string]any{
			"tag":     "action",
			"actions": btns,
		})
	}

	payload := map[string]any{
		"msg_type": "interactive",
		"card": map[string]any{
			"config": map[string]any{
				"wide_screen_mode": true,
				"update_multi":     true,
			},
			"header": map[string]any{
				"template": feishuHeaderTemplate(ev.Severity),
				"title": map[string]any{
					"tag":     "plain_text",
					"content": ev.Title,
				},
			},
			"elements": elements,
		},
	}

	if strings.TrimSpace(secret) != "" {
		ts := strconv.FormatInt(time.Now().Unix(), 10)
		mac := hmac.New(sha256.New, []byte(ts+"\n"+secret))
		payload["timestamp"] = ts
		payload["sign"] = base64.StdEncoding.EncodeToString(mac.Sum(nil))
	}
	return payload
}

// BuildDingTalkCard builds a DingTalk ActionCard payload and optionally signs the webhook URL.
func BuildDingTalkCard(ev EventPayload, webhookURL, secret string) (targetURL string, payload map[string]any) {
	targetURL = webhookURL
	if strings.TrimSpace(secret) != "" {
		ts := strconv.FormatInt(time.Now().UnixMilli(), 10)
		stringToSign := ts + "\n" + secret
		mac := hmac.New(sha256.New, []byte(secret))
		_, _ = mac.Write([]byte(stringToSign))
		sign := url.QueryEscape(base64.StdEncoding.EncodeToString(mac.Sum(nil)))
		sep := "?"
		if strings.Contains(targetURL, "?") {
			sep = "&"
		}
		targetURL = fmt.Sprintf("%s%stimestamp=%s&sign=%s", targetURL, sep, ts, sign)
	}

	var md []string
	md = append(md, "### "+ev.Title)
	if ev.Summary != "" {
		md = append(md, ev.Summary)
	}
	for _, f := range ev.Fields {
		md = append(md, fmt.Sprintf("- **%s**: %s", f.Label, f.Value))
	}
	if ev.SQLSnippet != "" {
		snip := ev.SQLSnippet
		if len(snip) > 500 {
			snip = snip[:500] + "\n..."
		}
		md = append(md, "```sql\n"+snip+"\n```")
	}

	var btns []map[string]string
	for _, act := range ev.Actions {
		if act.URL != "" {
			btns = append(btns, map[string]string{
				"title":     act.Label,
				"actionURL": act.URL,
			})
		}
	}
	if len(btns) == 0 && ev.DetailURL != "" {
		btns = append(btns, map[string]string{
			"title":     "前往 Quesail 处理",
			"actionURL": ev.DetailURL,
		})
	}

	if len(btns) > 0 {
		payload = map[string]any{
			"msgtype": "actionCard",
			"actionCard": map[string]any{
				"title":          ev.Title,
				"text":           strings.Join(md, "\n\n"),
				"btnOrientation": "1",
				"btns":           btns,
			},
		}
		return targetURL, payload
	}

	payload = map[string]any{
		"msgtype": "markdown",
		"markdown": map[string]any{
			"title": ev.Title,
			"text":  strings.Join(md, "\n\n"),
		},
	}
	return targetURL, payload
}

// BuildWeComCard builds a WeCom markdown notification with embedded clickable signed action links.
func BuildWeComCard(ev EventPayload) map[string]any {
	var lines []string
	lines = append(lines, "### "+ev.Title)
	if ev.Summary != "" {
		lines = append(lines, "> "+ev.Summary)
	}
	for _, f := range ev.Fields {
		lines = append(lines, fmt.Sprintf("> **%s**: %s", f.Label, f.Value))
	}
	if ev.SQLSnippet != "" {
		snip := ev.SQLSnippet
		if len(snip) > 400 {
			snip = snip[:400] + " ..."
		}
		lines = append(lines, "\n```\n"+snip+"\n```")
	}
	if len(ev.Actions) > 0 {
		var links []string
		for _, act := range ev.Actions {
			if act.URL != "" {
				links = append(links, fmt.Sprintf("[%s](%s)", act.Label, act.URL))
			}
		}
		if len(links) > 0 {
			lines = append(lines, "\n快捷操作: "+strings.Join(links, " | "))
		}
	}
	return map[string]any{
		"msgtype": "markdown",
		"markdown": map[string]any{
			"content": strings.Join(lines, "\n"),
		},
	}
}

// BuildWebhookEnvelope builds a structured JSON webhook event body for custom receivers.
func BuildWebhookEnvelope(ev EventPayload) map[string]any {
	return map[string]any{
		"event":     ev.EventKind,
		"refId":     ev.RefID,
		"title":     ev.Title,
		"summary":   ev.Summary,
		"severity":  ev.Severity,
		"sql":       ev.SQLSnippet,
		"fields":    ev.Fields,
		"actions":   ev.Actions,
		"timestamp": time.Now().UnixMilli(),
	}
}

// LoadSettings retrieves notify_settings from sys_setting or returns defaults.
func LoadSettings(ctx context.Context, store *db.Store) Settings {
	def := DefaultSettings()
	if store == nil {
		return def
	}
	raw, err := store.GetSetting(ctx, SettingKeyNotify)
	if err != nil || strings.TrimSpace(raw) == "" {
		return def
	}
	var s Settings
	if json.Unmarshal([]byte(raw), &s) != nil {
		return def
	}
	if s.SubscribedEvents == nil {
		s.SubscribedEvents = def.SubscribedEvents
	}
	return s
}

func isSubscribed(settings Settings, eventKind string) bool {
	if eventKind == "" || eventKind == "test.card" || eventKind == "test.ping" {
		return true
	}
	if len(settings.SubscribedEvents) == 0 {
		return true
	}
	for _, ev := range settings.SubscribedEvents {
		if strings.EqualFold(strings.TrimSpace(ev), eventKind) || ev == "*" {
			return true
		}
	}
	return false
}

// SendToChannel delivers one EventPayload to a single NotificationChannel and records a delivery log if store != nil.
func SendToChannel(ctx context.Context, store *db.Store, ch db.NotificationChannel, ev EventPayload) db.NotificationDeliveryLog {
	targetURL := ch.WebhookURL
	var payload map[string]any
	switch strings.ToLower(strings.TrimSpace(ch.ChannelType)) {
	case "feishu":
		payload = BuildFeishuCard(ev, ch.SecretToken)
	case "dingtalk":
		targetURL, payload = BuildDingTalkCard(ev, ch.WebhookURL, ch.SecretToken)
	case "wecom":
		payload = BuildWeComCard(ev)
	default:
		payload = BuildWebhookEnvelope(ev)
	}

	raw, _ := json.Marshal(payload)
	preview := string(raw)
	if len(preview) > 1500 {
		preview = preview[:1500] + "..."
	}

	t0 := time.Now()
	logEntry := db.NotificationDeliveryLog{
		ID:             db.NewUUIDv7(),
		ChannelID:      ch.ID,
		ChannelName:    ch.ChannelName,
		ChannelType:    ch.ChannelType,
		EventKind:      ev.EventKind,
		RefID:          ev.RefID,
		Title:          ev.Title,
		DeliveryState:  "sent",
		PayloadPreview: preview,
		CreatedMs:      t0.UnixMilli(),
	}

	req, err := http.NewRequestWithContext(ctx, http.MethodPost, targetURL, bytes.NewReader(raw))
	if err != nil {
		logEntry.DeliveryState = "failed"
		logEntry.ErrorMsg = err.Error()
		logEntry.LatencyMs = time.Since(t0).Milliseconds()
		if store != nil {
			_, _ = store.CreateNotificationDeliveryLog(ctx, logEntry)
		}
		return logEntry
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("X-Quesail-Event", ev.EventKind)
	if ch.SecretToken != "" {
		req.Header.Set("X-Quesail-Signature", "sha256="+computeHMAC([]byte(ch.SecretToken), string(raw)))
	}

	client := &http.Client{Timeout: 5 * time.Second}
	resp, err := client.Do(req)
	logEntry.LatencyMs = time.Since(t0).Milliseconds()
	if err != nil {
		logEntry.DeliveryState = "failed"
		logEntry.ErrorMsg = err.Error()
	} else {
		defer resp.Body.Close()
		logEntry.HTTPCode = resp.StatusCode
		bodyBytes, _ := io.ReadAll(io.LimitReader(resp.Body, 1024))
		if resp.StatusCode >= 300 {
			logEntry.DeliveryState = "failed"
			logEntry.ErrorMsg = fmt.Sprintf("HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(bodyBytes)))
		}
	}

	if store != nil {
		_, _ = store.CreateNotificationDeliveryLog(ctx, logEntry)
	}
	return logEntry
}

// DispatchEvent sends ev concurrently to all enabled NotificationChannels if subscribed.
func DispatchEvent(ctx context.Context, store *db.Store, ev EventPayload) []db.NotificationDeliveryLog {
	if store == nil {
		return nil
	}
	settings := LoadSettings(ctx, store)
	if !isSubscribed(settings, ev.EventKind) {
		return nil
	}
	channels, err := store.ListNotificationChannels(ctx)
	if err != nil || len(channels) == 0 {
		return nil
	}

	var enabled []db.NotificationChannel
	for _, ch := range channels {
		if ch.Enabled && strings.TrimSpace(ch.WebhookURL) != "" {
			enabled = append(enabled, ch)
		}
	}
	if len(enabled) == 0 {
		return nil
	}

	logs := make([]db.NotificationDeliveryLog, len(enabled))
	var wg sync.WaitGroup
	for i, ch := range enabled {
		wg.Add(1)
		go func(idx int, c db.NotificationChannel) {
			defer wg.Done()
			cctx, cancel := context.WithTimeout(ctx, 6*time.Second)
			defer cancel()
			logs[idx] = SendToChannel(cctx, store, c, ev)
		}(i, ch)
	}
	wg.Wait()
	return logs
}
