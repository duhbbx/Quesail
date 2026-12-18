package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/telemetry"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) telemetryMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if s.tracer == nil || strings.HasPrefix(r.URL.Path, "/api/v1/events/stream") {
			next.ServeHTTP(w, r)
			return
		}
		ctx := r.Context()
		if carrier, ok := telemetry.ParseTraceparent(r.Header.Get("traceparent")); ok {
			ctx = telemetry.WithCarrier(ctx, carrier)
		}
		spanCtx, finish := s.tracer.StartSpan(ctx, "web", r.Method+" "+r.URL.Path, map[string]string{
			"http.method": r.Method,
			"http.path":   r.URL.Path,
		})
		if carrier, ok := telemetry.CarrierFromContext(spanCtx); ok {
			w.Header().Set("traceparent", telemetry.FormatTraceparent(carrier.TraceID, carrier.SpanID))
		}
		rec := &metricsResponseRecorder{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(rec, r.WithContext(spanCtx))
		status := "ok"
		errMsg := ""
		if rec.status >= 500 {
			status = "error"
			errMsg = strconv.Itoa(rec.status)
		}
		finish(status, errMsg)
	})
}

func (s *Server) handleListTelemetryTraces(w http.ResponseWriter, r *http.Request) {
	limit := 50
	if raw := strings.TrimSpace(r.URL.Query().Get("limit")); raw != "" {
		if v, err := strconv.Atoi(raw); err == nil && v > 0 && v <= 200 {
			limit = v
		}
	}
	filter := r.URL.Query().Get("q")
	writeJSON(w, http.StatusOK, map[string]any{
		"config": s.tracer.GetConfig(),
		"items":  s.tracer.ListRecentTraces(limit, filter),
	})
}

func (s *Server) handleGetTelemetryConfig(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"config": s.tracer.GetConfig()})
}

func (s *Server) handlePutTelemetryConfig(w http.ResponseWriter, r *http.Request) {
	var cfg telemetry.Config
	if err := decodeJSON(r, &cfg); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	saved := s.tracer.SetConfig(cfg)
	writeJSON(w, http.StatusOK, map[string]any{"config": saved})
}

type monitorSessionItem struct {
	SessionID  string `json:"sessionId"`
	ID         string `json:"id"`
	User       string `json:"user"`
	State      string `json:"state"`
	Host       string `json:"host"`
	DurationMs int64  `json:"durationMs"`
	SQLText    string `json:"sqlText"`
	SQL        string `json:"sql"`
}

// onBreakGlassExpired terminates active DB sessions associated with an expired JIT grant and records a revocation log.
func (s *Server) onBreakGlassExpired(ctx context.Context, ended db.BreakGlassSession, revokedBy string) db.JITRevocationLog {
	killed := 0
	var killedIDs []string

	if s.store != nil && s.worker != nil && s.inspection != nil && ended.AssetID != "" {
		if asset, err := s.store.GetAssetByID(ctx, ended.AssetID); err == nil {
			if prof, pErr := s.inspection.BuildWorkerProfile(asset); pErr == nil {
				monCtx, cancel := context.WithTimeout(ctx, 5*time.Second)
				defer cancel()
				mon, mErr := s.worker.DBMonitor(monCtx, worker.DBMonitorParams{
					RequestID:    db.NewUUIDv7(),
					TenantUserID: ended.UserID,
					Profile:      prof,
				})
				if mErr == nil && len(mon.Sessions) > 0 {
					var sessions []monitorSessionItem
					if json.Unmarshal(mon.Sessions, &sessions) == nil {
						for _, sess := range sessions {
							sid := firstString(sess.SessionID, sess.ID)
							if sid == "" {
								continue
							}
							stateLower := strings.ToLower(sess.State)
							if stateLower == "idle" || stateLower == "sleep" {
								continue
							}
							if strings.EqualFold(sess.User, ended.Username) || strings.EqualFold(sess.User, prof.User) {
								if kRes, kErr := s.worker.KillSession(monCtx, worker.KillSessionParams{
									RequestID:    db.NewUUIDv7(),
									TenantUserID: ended.UserID,
									Profile:      prof,
									SessionID:    sid,
								}); kErr == nil && kRes.Killed {
									killed++
									killedIDs = append(killedIDs, sid)
								}
							}
						}
					}
				}
			}
		}
	}

	logItem := db.JITRevocationLog{
		SessionID:      ended.ID,
		SessionNo:      ended.SessionNo,
		UserID:         ended.UserID,
		Username:       ended.Username,
		AssetID:        ended.AssetID,
		AssetName:      ended.AssetName,
		Reason:         firstString(ended.Reason, "限时提权到期自动回收"),
		KilledSessions: killed,
		KillDetails:    strings.Join(killedIDs, ","),
		RevokedBy:      firstString(revokedBy, "jit-reaper"),
		RevokedMs:      time.Now().UnixMilli(),
	}
	if s.store != nil {
		if saved, err := s.store.RecordJITRevocation(ctx, logItem); err == nil {
			logItem = saved
		}
	}
	if s.events != nil {
		s.events.Broadcast("jit.expired", logItem)
	}
	return logItem
}

func (s *Server) handleReapExpiredJIT(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	now := time.Now().UnixMilli()
	expiredBGs, err := s.store.ListExpiredActiveBreakGlass(r.Context(), now)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	out := make([]db.JITRevocationLog, 0, len(expiredBGs))
	for _, sess := range expiredBGs {
		if ended, eErr := s.store.EndBreakGlassSession(r.Context(), sess.ID, "expired", now); eErr == nil {
			rev := s.onBreakGlassExpired(r.Context(), ended, actor.User.Username)
			out = append(out, rev)
			s.pushBreakGlassEvent(ended, "expired")
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"reaped": len(out), "items": out})
}

func (s *Server) handleListJITRevocations(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListJITRevocations(r.Context(), 50)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}
