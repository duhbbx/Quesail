// Package audit provides tamper-evident hash-chained audit logging and async SIEM forwarding.
package audit

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// SIEMConfig controls external Syslog and HTTP Webhook audit event streaming.
type SIEMConfig struct {
	Enabled        bool     `json:"enabled"`
	SyslogEnabled  bool     `json:"syslogEnabled"`
	SyslogProtocol string   `json:"syslogProtocol"` // udp | tcp
	SyslogAddr     string   `json:"syslogAddr"`     // host:port
	SyslogFormat   string   `json:"syslogFormat"`   // rfc5424 | cef
	WebhookEnabled bool     `json:"webhookEnabled"`
	WebhookURL     string   `json:"webhookUrl"`
	WebhookToken   string   `json:"webhookToken,omitempty"`
	MinRiskLevel   string   `json:"minRiskLevel"` // low | medium | high
	OpKinds        []string `json:"opKinds"`      // empty = all
}

// SIEMStats reports runtime counters for external SIEM delivery.
type SIEMStats struct {
	SentTotal    uint64 `json:"sentTotal"`
	FailedTotal  uint64 `json:"failedTotal"`
	DroppedTotal uint64 `json:"droppedTotal"`
	LastSentMs   int64  `json:"lastSentMs"`
	LastError    string `json:"lastError,omitempty"`
}

// SIEMForwarder asynchronously streams persisted audit logs to Syslog (RFC 5424 / CEF) and Webhook sinks.
type SIEMForwarder struct {
	mu      sync.RWMutex
	cfg     SIEMConfig
	lastErr string

	queue      chan db.AuditLog
	stopCh     chan struct{}
	doneCh     chan struct{}
	closeOnce  sync.Once
	httpClient *http.Client

	sentTotal    atomic.Uint64
	failedTotal  atomic.Uint64
	droppedTotal atomic.Uint64
	lastSentMs   atomic.Int64
}

// NewSIEMForwarder creates and starts a background SIEM forwarder worker.
func NewSIEMForwarder(cfg SIEMConfig) *SIEMForwarder {
	f := &SIEMForwarder{
		cfg:    normalizeSIEMConfig(cfg),
		queue:  make(chan db.AuditLog, 1024),
		stopCh: make(chan struct{}),
		doneCh: make(chan struct{}),
		httpClient: &http.Client{
			Timeout: 5 * time.Second,
		},
	}
	go f.run()
	return f
}

func normalizeSIEMConfig(cfg SIEMConfig) SIEMConfig {
	proto := strings.ToLower(strings.TrimSpace(cfg.SyslogProtocol))
	if proto != "tcp" {
		proto = "udp"
	}
	cfg.SyslogProtocol = proto
	fmtStr := strings.ToLower(strings.TrimSpace(cfg.SyslogFormat))
	if fmtStr != "cef" {
		fmtStr = "rfc5424"
	}
	cfg.SyslogFormat = fmtStr
	minRisk := strings.ToLower(strings.TrimSpace(cfg.MinRiskLevel))
	if minRisk != "medium" && minRisk != "high" {
		minRisk = "low"
	}
	cfg.MinRiskLevel = minRisk
	if cfg.OpKinds == nil {
		cfg.OpKinds = []string{}
	}
	return cfg
}

// Config returns a copy of the active SIEM configuration.
func (f *SIEMForwarder) Config() SIEMConfig {
	if f == nil {
		return normalizeSIEMConfig(SIEMConfig{})
	}
	f.mu.RLock()
	cfg := f.cfg
	cfg.OpKinds = append([]string(nil), f.cfg.OpKinds...)
	f.mu.RUnlock()
	return cfg
}

// UpdateConfig hot-reloads SIEM configuration safely.
func (f *SIEMForwarder) UpdateConfig(cfg SIEMConfig) {
	if f == nil {
		return
	}
	f.mu.Lock()
	f.cfg = normalizeSIEMConfig(cfg)
	f.mu.Unlock()
}

// Stats returns a thread-safe snapshot of SIEM delivery counters.
func (f *SIEMForwarder) Stats() SIEMStats {
	if f == nil {
		return SIEMStats{}
	}
	f.mu.RLock()
	lastErr := f.lastErr
	f.mu.RUnlock()
	return SIEMStats{
		SentTotal:    f.sentTotal.Load(),
		FailedTotal:  f.failedTotal.Load(),
		DroppedTotal: f.droppedTotal.Load(),
		LastSentMs:   f.lastSentMs.Load(),
		LastError:    lastErr,
	}
}

// Close flushes stop signals and waits briefly for the background worker to exit.
func (f *SIEMForwarder) Close() {
	if f == nil {
		return
	}
	f.closeOnce.Do(func() {
		close(f.stopCh)
		select {
		case <-f.doneCh:
		case <-time.After(2 * time.Second):
		}
	})
}

func riskRank(lvl string) int {
	switch strings.ToLower(strings.TrimSpace(lvl)) {
	case "high":
		return 3
	case "medium":
		return 2
	default:
		return 1
	}
}

func shouldForward(cfg SIEMConfig, entry db.AuditLog) bool {
	if !cfg.Enabled || (!cfg.SyslogEnabled && !cfg.WebhookEnabled) {
		return false
	}
	if riskRank(entry.RiskLevel) < riskRank(cfg.MinRiskLevel) {
		return false
	}
	if len(cfg.OpKinds) > 0 {
		matched := false
		for _, k := range cfg.OpKinds {
			if strings.EqualFold(strings.TrimSpace(k), entry.OpKind) {
				matched = true
				break
			}
		}
		if !matched {
			return false
		}
	}
	return true
}

// Enqueue non-blockingly submits an audit entry to the SIEM delivery queue.
func (f *SIEMForwarder) Enqueue(entry db.AuditLog) {
	if f == nil {
		return
	}
	cfg := f.Config()
	if !shouldForward(cfg, entry) {
		return
	}
	select {
	case <-f.stopCh:
		return
	default:
	}
	select {
	case f.queue <- entry:
	default:
		f.droppedTotal.Add(1)
	}
}

func (f *SIEMForwarder) run() {
	defer close(f.doneCh)
	for {
		select {
		case <-f.stopCh:
			return
		case entry := <-f.queue:
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			_ = f.sendWithConfig(ctx, f.Config(), entry)
			cancel()
		}
	}
}

// SendSync immediately delivers an audit entry to configured sinks (used by admin test & tests).
func (f *SIEMForwarder) SendSync(ctx context.Context, entry db.AuditLog) map[string]string {
	cfg := f.Config()
	return f.sendWithConfig(ctx, cfg, entry)
}

func (f *SIEMForwarder) sendWithConfig(ctx context.Context, cfg SIEMConfig, entry db.AuditLog) map[string]string {
	outcomes := make(map[string]string)
	if !cfg.SyslogEnabled && !cfg.WebhookEnabled {
		outcomes["status"] = "no_sink_enabled"
		return outcomes
	}
	if cfg.SyslogEnabled {
		if strings.TrimSpace(cfg.SyslogAddr) == "" {
			outcomes["syslog"] = "error: empty syslogAddr"
			f.recordFailure("empty syslogAddr")
		} else if err := f.sendSyslog(ctx, cfg, entry); err != nil {
			outcomes["syslog"] = "error: " + err.Error()
			f.recordFailure(err.Error())
		} else {
			outcomes["syslog"] = "ok"
			f.recordSuccess()
		}
	}
	if cfg.WebhookEnabled {
		if strings.TrimSpace(cfg.WebhookURL) == "" {
			outcomes["webhook"] = "error: empty webhookUrl"
			f.recordFailure("empty webhookUrl")
		} else if err := f.sendWebhook(ctx, cfg, entry); err != nil {
			outcomes["webhook"] = "error: " + err.Error()
			f.recordFailure(err.Error())
		} else {
			outcomes["webhook"] = "ok"
			f.recordSuccess()
		}
	}
	return outcomes
}

func (f *SIEMForwarder) recordSuccess() {
	f.sentTotal.Add(1)
	f.lastSentMs.Store(time.Now().UnixMilli())
	f.mu.Lock()
	f.lastErr = ""
	f.mu.Unlock()
}

func (f *SIEMForwarder) recordFailure(errMsg string) {
	f.failedTotal.Add(1)
	f.mu.Lock()
	f.lastErr = errMsg
	f.mu.Unlock()
}

func (f *SIEMForwarder) sendSyslog(ctx context.Context, cfg SIEMConfig, entry db.AuditLog) error {
	var msg string
	if cfg.SyslogFormat == "cef" {
		msg = FormatCEF(entry)
	} else {
		msg = FormatRFC5424(entry)
	}
	dl := net.Dialer{Timeout: 3 * time.Second}
	conn, err := dl.DialContext(ctx, cfg.SyslogProtocol, strings.TrimSpace(cfg.SyslogAddr))
	if err != nil {
		return err
	}
	defer conn.Close()
	_ = conn.SetWriteDeadline(time.Now().Add(3 * time.Second))
	if cfg.SyslogProtocol == "tcp" && !strings.HasSuffix(msg, "\n") {
		msg += "\n"
	}
	_, err = conn.Write([]byte(msg))
	return err
}

func (f *SIEMForwarder) sendWebhook(ctx context.Context, cfg SIEMConfig, entry db.AuditLog) error {
	payload := map[string]any{
		"source":    "quesail-audit",
		"timestamp": time.UnixMilli(entry.CreatedMs).UTC().Format(time.RFC3339Nano),
		"event":     entry,
	}
	body, err := json.Marshal(payload)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, strings.TrimSpace(cfg.WebhookURL), bytes.NewReader(body))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("User-Agent", "Quesail-SIEM-Forwarder/1.0")
	if tok := strings.TrimSpace(cfg.WebhookToken); tok != "" {
		req.Header.Set("Authorization", "Bearer "+tok)
	}
	resp, err := f.httpClient.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 4096))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return fmt.Errorf("webhook returned HTTP %d", resp.StatusCode)
	}
	return nil
}

// FormatRFC5424 renders an AuditLog in RFC 5424 Syslog wire format.
func FormatRFC5424(a db.AuditLog) string {
	sev := 6 // informational
	switch strings.ToLower(a.RiskLevel) {
	case "high":
		sev = 3 // error/high risk
	case "medium":
		sev = 4 // warning
	}
	pri := 13*8 + sev // local/security-audit facility 13
	ts := time.UnixMilli(a.CreatedMs).UTC().Format(time.RFC3339)
	msgID := a.OpKind + "." + a.OpAction
	detailText := string(a.DetailJSON)
	if len(detailText) > 512 {
		detailText = detailText[:512]
	}
	return fmt.Sprintf(`<%d>1 %s quesail quesail-web - %s [quesail@49999 seq="%d" user="%s" env="%s" risk="%s" ip="%s" hash="%s"] %s`,
		pri, ts, msgID, a.ChainSeq, safeSyslogVal(a.Username), safeSyslogVal(a.EnvTier),
		safeSyslogVal(a.RiskLevel), safeSyslogVal(a.ClientIP), safeSyslogVal(a.RowHash), detailText)
}

// FormatCEF renders an AuditLog in ArcSight Common Event Format (CEF:0).
func FormatCEF(a db.AuditLog) string {
	sev := 3
	switch strings.ToLower(a.RiskLevel) {
	case "high":
		sev = 9
	case "medium":
		sev = 6
	}
	sig := safeCEFHeader(a.OpKind + ":" + a.OpAction)
	return fmt.Sprintf("CEF:0|Quesail|QuesailWeb|1.0|%s|%s|%d|suser=%s src=%s cs1Label=EnvTier cs1=%s cs2Label=RowHash cs2=%s cn1Label=ChainSeq cn1=%d rt=%d",
		sig, sig, sev, safeCEFVal(a.Username), safeCEFVal(a.ClientIP), safeCEFVal(a.EnvTier), safeCEFVal(a.RowHash), a.ChainSeq, a.CreatedMs)
}

func safeSyslogVal(v string) string {
	v = strings.ReplaceAll(v, `"`, `'`)
	v = strings.ReplaceAll(v, `]`, `)`)
	if strings.TrimSpace(v) == "" {
		return "-"
	}
	return v
}

func safeCEFHeader(v string) string {
	return strings.ReplaceAll(strings.ReplaceAll(v, "|", `\|`), "\n", " ")
}

func safeCEFVal(v string) string {
	return strings.ReplaceAll(strings.ReplaceAll(v, "=", `\=`), "\n", " ")
}
