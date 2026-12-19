package httpapi

import (
	"context"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

// QueryGuardConfig controls per-tenant/per-asset concurrency quotas and slow-query circuit breaking.
type QueryGuardConfig struct {
	Enabled              bool `json:"enabled"`
	MaxConcurrentTenant  int  `json:"maxConcurrentPerTenant"`
	MaxConcurrentAsset   int  `json:"maxConcurrentPerAsset"`
	SlowThresholdMs      int  `json:"slowThresholdMs"`
	BreakerTripCount     int  `json:"breakerTripCount"`
	BreakerWindowSec     int  `json:"breakerWindowSec"`
	BreakerCooldownSec   int  `json:"breakerCooldownSec"`
}

func defaultQueryGuardConfig() QueryGuardConfig {
	return QueryGuardConfig{
		Enabled:             true,
		MaxConcurrentTenant: 8,
		MaxConcurrentAsset:  16,
		SlowThresholdMs:     10000,
		BreakerTripCount:    5,
		BreakerWindowSec:    60,
		BreakerCooldownSec:  30,
	}
}

type assetBreakerState struct {
	inFlight    int
	slowEvents  []int64
	state       string // closed | open | half_open
	openUntilMs int64
	trippedCnt  int64
	lastReason  string
}

// QueryConcurrencyGuard enforces tenant/asset concurrency quotas and per-asset slow-query circuit breaking.
type QueryConcurrencyGuard struct {
	mu           sync.Mutex
	cfg          QueryGuardConfig
	tenantActive map[string]int
	assetStates  map[string]*assetBreakerState
	rejectedCnt  int64
	trippedCnt   int64
}

func NewQueryConcurrencyGuard() *QueryConcurrencyGuard {
	return &QueryConcurrencyGuard{
		cfg:          defaultQueryGuardConfig(),
		tenantActive: make(map[string]int),
		assetStates:  make(map[string]*assetBreakerState),
	}
}

func (g *QueryConcurrencyGuard) GetConfig() QueryGuardConfig {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.cfg
}

func (g *QueryConcurrencyGuard) SetConfig(cfg QueryGuardConfig) QueryGuardConfig {
	if cfg.MaxConcurrentTenant <= 0 {
		cfg.MaxConcurrentTenant = 8
	}
	if cfg.MaxConcurrentAsset <= 0 {
		cfg.MaxConcurrentAsset = 16
	}
	if cfg.SlowThresholdMs <= 0 {
		cfg.SlowThresholdMs = 10000
	}
	if cfg.BreakerTripCount <= 0 {
		cfg.BreakerTripCount = 5
	}
	if cfg.BreakerWindowSec <= 0 {
		cfg.BreakerWindowSec = 60
	}
	if cfg.BreakerCooldownSec <= 0 {
		cfg.BreakerCooldownSec = 30
	}
	g.mu.Lock()
	g.cfg = cfg
	g.mu.Unlock()
	return cfg
}

func (g *QueryConcurrencyGuard) ResetAsset(assetID string) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if st, ok := g.assetStates[assetID]; ok {
		st.slowEvents = nil
		st.state = "closed"
		st.openUntilMs = 0
		st.lastReason = ""
	}
}

// Acquire checks breaker state & concurrency quotas and returns a release callback recording latency/errors.
func (g *QueryConcurrencyGuard) Acquire(tenantID, assetID string) (release func(durMs int64, timedOut bool, errMsg string), code int, reason string) {
	if g == nil {
		return func(int64, bool, string) {}, http.StatusOK, ""
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	if !g.cfg.Enabled {
		return func(int64, bool, string) {}, http.StatusOK, ""
	}
	now := time.Now().UnixMilli()
	st, ok := g.assetStates[assetID]
	if !ok {
		st = &assetBreakerState{state: "closed"}
		g.assetStates[assetID] = st
	}
	if st.state == "open" {
		if now < st.openUntilMs {
			g.rejectedCnt++
			return nil, http.StatusServiceUnavailable, "慢查询熔断器处于开启状态，请稍后重试或调整 SQL"
		}
		st.state = "half_open"
	}
	if tenantID != "" && g.tenantActive[tenantID] >= g.cfg.MaxConcurrentTenant {
		g.rejectedCnt++
		return nil, http.StatusTooManyRequests, "当前租户并发查询已达配额上限，请稍后再试"
	}
	if assetID != "" && st.inFlight >= g.cfg.MaxConcurrentAsset {
		g.rejectedCnt++
		return nil, http.StatusTooManyRequests, "目标数据源并发查询已达配额上限，请稍后再试"
	}
	if tenantID != "" {
		g.tenantActive[tenantID]++
	}
	st.inFlight++

	released := false
	return func(durMs int64, timedOut bool, errMsg string) {
		g.mu.Lock()
		defer g.mu.Unlock()
		if released {
			return
		}
		released = true
		if tenantID != "" && g.tenantActive[tenantID] > 0 {
			g.tenantActive[tenantID]--
		}
		if st.inFlight > 0 {
			st.inFlight--
		}
		isSlow := timedOut || durMs >= int64(g.cfg.SlowThresholdMs)
		if isSlow {
			cutoff := time.Now().UnixMilli() - int64(g.cfg.BreakerWindowSec)*1000
			kept := st.slowEvents[:0]
			for _, ts := range st.slowEvents {
				if ts >= cutoff {
					kept = append(kept, ts)
				}
			}
			kept = append(kept, time.Now().UnixMilli())
			st.slowEvents = kept
			if len(st.slowEvents) >= g.cfg.BreakerTripCount || st.state == "half_open" {
				st.state = "open"
				st.openUntilMs = time.Now().UnixMilli() + int64(g.cfg.BreakerCooldownSec)*1000
				st.trippedCnt++
				st.lastReason = firstString(errMsg, "慢查询或超时触发熔断")
				g.trippedCnt++
			}
		} else if st.state == "half_open" {
			st.state = "closed"
			st.slowEvents = nil
			st.lastReason = ""
		}
	}, http.StatusOK, ""
}

type AssetBreakerSnapshot struct {
	AssetID     string `json:"assetId"`
	InFlight    int    `json:"inFlight"`
	State       string `json:"state"`
	RecentSlow  int    `json:"recentSlowCount"`
	OpenUntilMs int64  `json:"openUntilMs"`
	TrippedCnt  int64  `json:"trippedCount"`
	LastReason  string `json:"lastReason,omitempty"`
}

func (g *QueryConcurrencyGuard) Snapshot() map[string]any {
	g.mu.Lock()
	defer g.mu.Unlock()
	assets := make([]AssetBreakerSnapshot, 0, len(g.assetStates))
	now := time.Now().UnixMilli()
	cutoff := now - int64(g.cfg.BreakerWindowSec)*1000
	for id, st := range g.assetStates {
		recent := 0
		for _, ts := range st.slowEvents {
			if ts >= cutoff {
				recent++
			}
		}
		state := st.state
		if state == "open" && now >= st.openUntilMs {
			state = "half_open"
		}
		assets = append(assets, AssetBreakerSnapshot{
			AssetID:     id,
			InFlight:    st.inFlight,
			State:       state,
			RecentSlow:  recent,
			OpenUntilMs: st.openUntilMs,
			TrippedCnt:  st.trippedCnt,
			LastReason:  st.lastReason,
		})
	}
	return map[string]any{
		"config":        g.cfg,
		"tenantActive":  g.tenantActive,
		"assets":        assets,
		"totalRejected": g.rejectedCnt,
		"totalTripped":  g.trippedCnt,
	}
}

func (s *Server) withQueryGuard(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if s.queryGuard == nil {
			next(w, r)
			return
		}
		actor, _ := rbac.FromContext(r.Context())
		tenantID := ""
		if actor != nil {
			tenantID = actor.User.ID
		}
		assetID := r.PathValue("assetId")
		release, code, reason := s.queryGuard.Acquire(tenantID, assetID)
		if code != http.StatusOK {
			errCode := "query_quota_exceeded"
			if code == http.StatusServiceUnavailable {
				errCode = "query_circuit_open"
			}
			writeError(w, code, errCode, reason)
			return
		}
		ctx, endSpan := s.tracer.StartSpan(r.Context(), "go", "go.query_guard", map[string]string{"assetId": assetID})
		s.observeUEBAQuery(ctx, actor, assetID)
		r = s.applyRLSToQueryRequest(r, actor, assetID)
		rec := &metricsResponseRecorder{ResponseWriter: w, status: http.StatusOK}
		start := time.Now()
		next(rec, r.WithContext(ctx))
		durMs := time.Since(start).Milliseconds()
		timedOut := rec.status == http.StatusGatewayTimeout || strings.Contains(http.StatusText(rec.status), "Timeout")
		status := "ok"
		errMsg := ""
		if rec.status >= 500 {
			status = "error"
			errMsg = http.StatusText(rec.status)
		}
		endSpan(status, errMsg)
		release(durMs, timedOut, errMsg)
	}
}

func (s *Server) handleGetStabilityGuard(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.queryGuard.Snapshot())
}

func (s *Server) handlePutStabilityGuardConfig(w http.ResponseWriter, r *http.Request) {
	var cfg QueryGuardConfig
	if err := decodeJSON(r, &cfg); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	saved := s.queryGuard.SetConfig(cfg)
	writeJSON(w, http.StatusOK, map[string]any{"config": saved})
}

func (s *Server) handleResetStabilityGuardAsset(w http.ResponseWriter, r *http.Request) {
	assetID := r.PathValue("assetId")
	s.queryGuard.ResetAsset(assetID)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "assetId": assetID})
}

// Keep unused context reference avoided if needed.
var _ context.Context
