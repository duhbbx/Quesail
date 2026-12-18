package audit

import (
	"context"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestSIEMForwarderSyslogAndWebhook(t *testing.T) {
	// 1. Ephemeral UDP Syslog receiver
	udpConn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen udp: %v", err)
	}
	defer udpConn.Close()

	syslogCh := make(chan string, 4)
	go func() {
		buf := make([]byte, 4096)
		for {
			_ = udpConn.SetReadDeadline(time.Now().Add(3 * time.Second))
			n, _, rErr := udpConn.ReadFrom(buf)
			if rErr != nil {
				return
			}
			syslogCh <- string(buf[:n])
		}
	}()

	// 2. HTTP Webhook receiver
	var mu sync.Mutex
	var gotAuth string
	var gotBody map[string]any
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		gotAuth = r.Header.Get("Authorization")
		_ = json.NewDecoder(r.Body).Decode(&gotBody)
		mu.Unlock()
		w.WriteHeader(http.StatusAccepted)
	}))
	defer srv.Close()

	fwd := NewSIEMForwarder(SIEMConfig{
		Enabled:        true,
		SyslogEnabled:  true,
		SyslogProtocol: "udp",
		SyslogAddr:     udpConn.LocalAddr().String(),
		SyslogFormat:   "cef",
		WebhookEnabled: true,
		WebhookURL:     srv.URL,
		WebhookToken:   "siem-secret-123",
		MinRiskLevel:   "medium",
		OpKinds:        []string{"ticket"},
	})
	defer fwd.Close()

	lowTicket := db.AuditLog{
		ID:         "aud-1",
		Username:   "alice",
		EnvTier:    "dev",
		OpKind:     "ticket",
		OpAction:   "submit",
		RiskLevel:  "low",
		ClientIP:   "10.0.0.5",
		DetailJSON: json.RawMessage(`{"ticketNo":"T-1"}`),
		CreatedMs:  time.Now().UnixMilli(),
		ChainSeq:   1,
		RowHash:    "abcd",
	}
	if shouldForward(fwd.Config(), lowTicket) {
		t.Fatalf("low risk event should be filtered out when minRiskLevel=medium")
	}

	highTicket := lowTicket
	highTicket.RiskLevel = "high"
	highTicket.OpAction = "execute"
	if !shouldForward(fwd.Config(), highTicket) {
		t.Fatalf("high risk ticket event should pass SIEM filter")
	}

	res := fwd.SendSync(context.Background(), highTicket)
	if res["syslog"] != "ok" || res["webhook"] != "ok" {
		t.Fatalf("expected syslog and webhook ok, got %+v", res)
	}

	select {
	case msg := <-syslogCh:
		if !strings.HasPrefix(msg, "CEF:0|Quesail|") || !strings.Contains(msg, "suser=alice") {
			t.Fatalf("unexpected CEF syslog payload: %q", msg)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("timed out waiting for UDP syslog packet")
	}

	mu.Lock()
	defer mu.Unlock()
	if gotAuth != "Bearer siem-secret-123" {
		t.Fatalf("expected Bearer auth header, got %q", gotAuth)
	}
	if gotBody["source"] != "quesail-audit" {
		t.Fatalf("unexpected webhook body: %+v", gotBody)
	}

	rfc := FormatRFC5424(highTicket)
	if !strings.Contains(rfc, "quesail-web - ticket.execute") {
		t.Fatalf("unexpected RFC5424 message: %q", rfc)
	}
}
