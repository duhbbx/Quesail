package telemetry

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"os"
	"strings"
	"sync"
	"time"
)

const maxRetainedTraces = 200

// Config controls lightweight OpenTelemetry tracing & optional OTLP/HTTP export.
type Config struct {
	Enabled      bool    `json:"enabled"`
	ServiceName  string  `json:"serviceName"`
	OTLPEndpoint string  `json:"otlpEndpoint"`
	SampleRate   float64 `json:"sampleRate"`
}

// SpanRecord represents one completed span along Web -> Go -> quesail-worker -> DB.
type SpanRecord struct {
	TraceID      string            `json:"traceId"`
	SpanID       string            `json:"spanId"`
	ParentSpanID string            `json:"parentSpanId,omitempty"`
	Layer        string            `json:"layer"` // web | go | worker | db
	Name         string            `json:"name"`
	Status       string            `json:"status"` // ok | error
	Error        string            `json:"error,omitempty"`
	StartUnixMs  int64             `json:"startUnixMs"`
	DurationMs   float64           `json:"durationMs"`
	Attributes   map[string]string `json:"attributes,omitempty"`
}

// TraceSummary aggregates spans sharing the same TraceID for waterfall visualization.
type TraceSummary struct {
	TraceID         string       `json:"traceId"`
	RootName        string       `json:"rootName"`
	Status          string       `json:"status"`
	StartedUnixMs   int64        `json:"startedUnixMs"`
	TotalDurationMs float64      `json:"totalDurationMs"`
	Spans           []SpanRecord `json:"spans"`
}

type traceCtxKey struct{}

// TraceCarrier carries active TraceID + current SpanID through context.Context.
type TraceCarrier struct {
	TraceID string
	SpanID  string
}

// WithCarrier attaches traceparent context.
func WithCarrier(ctx context.Context, c TraceCarrier) context.Context {
	return context.WithValue(ctx, traceCtxKey{}, c)
}

// CarrierFromContext retrieves active trace context if any.
func CarrierFromContext(ctx context.Context) (TraceCarrier, bool) {
	if ctx == nil {
		return TraceCarrier{}, false
	}
	c, ok := ctx.Value(traceCtxKey{}).(TraceCarrier)
	return c, ok && c.TraceID != ""
}

// ParseTraceparent parses a W3C traceparent header (`00-<traceId>-<spanId>-<flags>`).
func ParseTraceparent(header string) (TraceCarrier, bool) {
	parts := strings.Split(strings.TrimSpace(header), "-")
	if len(parts) != 4 || len(parts[1]) != 32 || len(parts[2]) != 16 {
		return TraceCarrier{}, false
	}
	return TraceCarrier{TraceID: strings.ToLower(parts[1]), SpanID: strings.ToLower(parts[2])}, true
}

// FormatTraceparent formats a W3C traceparent header value.
func FormatTraceparent(traceID, spanID string) string {
	return "00-" + traceID + "-" + spanID + "-01"
}

func randomHex(nBytes int) string {
	b := make([]byte, nBytes)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

// NewTraceID returns a 16-byte lowercase hex trace ID.
func NewTraceID() string { return randomHex(16) }

// NewSpanID returns an 8-byte lowercase hex span ID.
func NewSpanID() string { return randomHex(8) }

// Tracer records distributed spans across HTTP, Go guard, worker RPC, and target DB execution.
type Tracer struct {
	mu     sync.RWMutex
	cfg    Config
	order  []string
	traces map[string]*TraceSummary
	client *http.Client
}

// NewTracer constructs an OpenTelemetry-compatible lightweight tracer.
func NewTracerFromEnv() *Tracer {
	cfg := Config{
		Enabled:      true,
		ServiceName:  "quesail-web-api",
		OTLPEndpoint: strings.TrimSpace(os.Getenv("QUESAIL_OTLP_ENDPOINT")),
		SampleRate:   1.0,
	}
	return &Tracer{
		cfg:    cfg,
		traces: make(map[string]*TraceSummary),
		client: &http.Client{Timeout: 3 * time.Second},
	}
}

func (t *Tracer) GetConfig() Config {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.cfg
}

func (t *Tracer) SetConfig(cfg Config) Config {
	if strings.TrimSpace(cfg.ServiceName) == "" {
		cfg.ServiceName = "quesail-web-api"
	}
	if cfg.SampleRate <= 0 || cfg.SampleRate > 1 {
		cfg.SampleRate = 1.0
	}
	t.mu.Lock()
	t.cfg = cfg
	t.mu.Unlock()
	return cfg
}

// StartSpan starts a child span under ctx (or a new root trace) and returns the child context + finish callback.
func (t *Tracer) StartSpan(ctx context.Context, layer, name string, attrs map[string]string) (context.Context, func(status string, errMsg string)) {
	if t == nil {
		return ctx, func(string, string) {}
	}
	cfg := t.GetConfig()
	if !cfg.Enabled {
		return ctx, func(string, string) {}
	}
	parent, hasParent := CarrierFromContext(ctx)
	traceID := parent.TraceID
	if !hasParent || traceID == "" {
		traceID = NewTraceID()
	}
	spanID := NewSpanID()
	childCtx := WithCarrier(ctx, TraceCarrier{TraceID: traceID, SpanID: spanID})
	start := time.Now()
	return childCtx, func(status string, errMsg string) {
		if status == "" {
			if errMsg != "" {
				status = "error"
			} else {
				status = "ok"
			}
		}
		dur := float64(time.Since(start).Microseconds()) / 1000.0
		rec := SpanRecord{
			TraceID:      traceID,
			SpanID:       spanID,
			ParentSpanID: parent.SpanID,
			Layer:        layer,
			Name:         name,
			Status:       status,
			Error:        errMsg,
			StartUnixMs:  start.UnixMilli(),
			DurationMs:   dur,
			Attributes:   attrs,
		}
		t.recordSpan(rec)
		if cfg.OTLPEndpoint != "" {
			go t.exportOTLP(cfg, rec)
		}
	}
}

func (t *Tracer) recordSpan(rec SpanRecord) {
	t.mu.Lock()
	defer t.mu.Unlock()
	tr, ok := t.traces[rec.TraceID]
	if !ok {
		if len(t.order) >= maxRetainedTraces {
			evict := t.order[0]
			t.order = t.order[1:]
			delete(t.traces, evict)
		}
		tr = &TraceSummary{
			TraceID:       rec.TraceID,
			RootName:      rec.Name,
			Status:        rec.Status,
			StartedUnixMs: rec.StartUnixMs,
		}
		t.order = append(t.order, rec.TraceID)
		t.traces[rec.TraceID] = tr
	}
	tr.Spans = append(tr.Spans, rec)
	if rec.ParentSpanID == "" {
		tr.RootName = rec.Name
		if rec.DurationMs > tr.TotalDurationMs {
			tr.TotalDurationMs = rec.DurationMs
		}
	}
	endOffset := float64(rec.StartUnixMs-tr.StartedUnixMs) + rec.DurationMs
	if endOffset > tr.TotalDurationMs {
		tr.TotalDurationMs = endOffset
	}
	if rec.Status == "error" {
		tr.Status = "error"
	}
}

func (t *Tracer) exportOTLP(cfg Config, rec SpanRecord) {
	payload := map[string]any{
		"resourceSpans": []map[string]any{
			{
				"resource": map[string]any{
					"attributes": []map[string]any{
						{"key": "service.name", "value": map[string]any{"stringValue": cfg.ServiceName}},
					},
				},
				"scopeSpans": []map[string]any{
					{
						"scope": map[string]any{"name": "quesail.tracer"},
						"spans": []map[string]any{
							{
								"traceId":           rec.TraceID,
								"spanId":            rec.SpanID,
								"parentSpanId":      rec.ParentSpanID,
								"name":              rec.Name,
								"startTimeUnixNano": rec.StartUnixMs * 1_000_000,
								"endTimeUnixNano":   rec.StartUnixMs*1_000_000 + int64(rec.DurationMs*1_000_000),
							},
						},
					},
				},
			},
		},
	}
	raw, _ := json.Marshal(payload)
	req, err := http.NewRequest(http.MethodPost, cfg.OTLPEndpoint, bytes.NewReader(raw))
	if err != nil {
		return
	}
	req.Header.Set("Content-Type", "application/json")
	resp, err := t.client.Do(req)
	if err == nil && resp != nil {
		_ = resp.Body.Close()
	}
}

// ListRecentTraces returns newest-first trace summaries with optional filter on span name or traceId.
func (t *Tracer) ListRecentTraces(limit int, filter string) []TraceSummary {
	if t == nil {
		return nil
	}
	if limit <= 0 || limit > maxRetainedTraces {
		limit = 50
	}
	kw := strings.ToLower(strings.TrimSpace(filter))
	t.mu.RLock()
	defer t.mu.RUnlock()
	out := make([]TraceSummary, 0, limit)
	for i := len(t.order) - 1; i >= 0 && len(out) < limit; i-- {
		tr := t.traces[t.order[i]]
		if tr == nil {
			continue
		}
		if kw != "" && !strings.Contains(strings.ToLower(tr.TraceID+tr.RootName), kw) {
			continue
		}
		spansCopy := make([]SpanRecord, len(tr.Spans))
		copy(spansCopy, tr.Spans)
		cp := *tr
		cp.Spans = spansCopy
		out = append(out, cp)
	}
	return out
}
