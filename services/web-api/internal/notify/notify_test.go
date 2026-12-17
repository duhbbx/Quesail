package notify

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestActionTokenSignVerifyAndTamper(t *testing.T) {
	secret := []byte("super-secret-signing-key")
	tok := SignActionToken(secret, "tkt-123", "approve", time.Hour)
	claims, err := VerifyActionToken(secret, tok)
	if err != nil {
		t.Fatalf("expected valid token, got err: %v", err)
	}
	if claims.TicketID != "tkt-123" || claims.Decision != "approve" {
		t.Fatalf("unexpected claims: %+v", claims)
	}

	if _, err := VerifyActionToken([]byte("wrong-key"), tok); err == nil {
		t.Fatalf("expected wrong key to reject token")
	}
	tampered := tok + "0"
	if _, err := VerifyActionToken(secret, tampered); err == nil {
		t.Fatalf("expected tampered signature to fail")
	}
}

func TestDispatchEventCardsAndDeliveryLogs(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "notify.db"))
	if err != nil {
		t.Fatalf("open db: %v", err)
	}
	defer st.Close()

	var mu sync.Mutex
	var received []map[string]any
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var body map[string]any
		_ = json.NewDecoder(r.Body).Decode(&body)
		mu.Lock()
		received = append(received, body)
		mu.Unlock()
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte(`{"ok":true}`))
	}))
	defer srv.Close()

	_, err = st.UpsertNotificationChannel(ctx, db.NotificationChannel{
		ChannelName: "Feishu Test",
		ChannelType: "feishu",
		WebhookURL:  srv.URL + "/feishu",
		SecretToken: "feishu-sec",
		Enabled:     true,
	})
	if err != nil {
		t.Fatalf("create feishu channel: %v", err)
	}
	_, err = st.UpsertNotificationChannel(ctx, db.NotificationChannel{
		ChannelName: "DingTalk Test",
		ChannelType: "dingtalk",
		WebhookURL:  srv.URL + "/dingtalk",
		SecretToken: "dt-sec",
		Enabled:     true,
	})
	if err != nil {
		t.Fatalf("create dingtalk channel: %v", err)
	}

	ev := EventPayload{
		EventKind:  "ticket.created",
		RefID:      "TKT-001",
		Title:      "生产 DDL 变更待审批",
		Summary:    "alice 提交了 orders 表加索引变更",
		Severity:   "critical",
		SQLSnippet: "ALTER TABLE orders ADD INDEX idx_status (status);",
		Fields:     []EventField{{Label: "环境", Value: "prod"}, {Label: "预计影响", Value: "12000 行"}},
		Actions:    BuildTicketActions([]byte("key"), "http://localhost:8080", "tkt-001"),
	}

	logs := DispatchEvent(ctx, st, ev)
	if len(logs) != 2 {
		t.Fatalf("expected 2 delivery logs, got %d", len(logs))
	}
	for _, l := range logs {
		if l.DeliveryState != "sent" || l.HTTPCode != 200 {
			t.Fatalf("expected sent HTTP 200 log, got %+v", l)
		}
	}

	mu.Lock()
	defer mu.Unlock()
	if len(received) != 2 {
		t.Fatalf("expected 2 webhook calls, got %d", len(received))
	}
	foundFeishu, foundDingTalk := false, false
	for _, body := range received {
		if body["msg_type"] == "interactive" && body["sign"] != nil {
			foundFeishu = true
		}
		if body["msgtype"] == "actionCard" {
			raw, _ := json.Marshal(body)
			if strings.Contains(string(raw), "/api/v1/callbacks/im/action?token=") {
				foundDingTalk = true
			}
		}
	}
	if !foundFeishu || !foundDingTalk {
		t.Fatalf("missing expected Feishu(%v) or DingTalk(%v) interactive payload", foundFeishu, foundDingTalk)
	}

	persisted, err := st.ListNotificationDeliveryLogs(ctx, "", 20, 0)
	if err != nil || len(persisted) != 2 {
		t.Fatalf("expected 2 persisted delivery logs, got len=%d err=%v", len(persisted), err)
	}
}
