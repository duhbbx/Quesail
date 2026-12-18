package httpapi

import (
	"net/http"
	"os"
	"runtime"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/events"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleGetHaStatus(w http.ResponseWriter, r *http.Request) {
	hostname, _ := os.Hostname()
	driverName := string(s.store.Dialect())
	haReady := s.store.Dialect() != db.DialectSQLite

	var sseSubscribers int
	if s.events != nil {
		sseSubscribers = s.events.SubscriberCount()
	}
	var activeSSH int
	if s.ssh != nil {
		activeSSH = len(s.ssh.ListActiveSessions())
	}
	var poolStats worker.PoolStats
	if sp, ok := s.worker.(worker.StatsProvider); ok {
		poolStats = sp.Stats()
	}
	locks, _ := s.store.ListDistLocks(r.Context())
	if locks == nil {
		locks = []db.DistLock{}
	}
	redisStats := events.RedisBusStats{Enabled: false}
	if s.redisBus != nil {
		redisStats = s.redisBus.Stats()
	}
	storageBackend := firstString(strings.ToLower(strings.TrimSpace(s.cfg.StorageBackend)), "local")

	writeJSON(w, http.StatusOK, map[string]any{
		"nodeId":            s.nodeID,
		"hostname":          hostname,
		"dbDriver":          driverName,
		"haReady":           haReady,
		"storageBackend":    storageBackend,
		"s3Bucket":          s.cfg.S3Bucket,
		"redisBus":          redisStats,
		"uptimeSec":         time.Since(s.startedAt).Seconds(),
		"goroutines":        runtime.NumGoroutine(),
		"sseSubscribers":    sseSubscribers,
		"activeSshSessions": activeSSH,
		"workerPool":        poolStats,
		"distLocks":         locks,
	})
}

func (s *Server) handleAcquireDistLock(w http.ResponseWriter, r *http.Request) {
	var req struct {
		LockKey string `json:"lockKey"`
		TTLMs   int64  `json:"ttlMs"`
		OwnerID string `json:"ownerId"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	key := strings.TrimSpace(req.LockKey)
	if key == "" {
		key = "cluster:manual-probe"
	}
	owner := firstString(strings.TrimSpace(req.OwnerID), s.nodeID)
	ok, err := s.store.TryAcquireDistLock(r.Context(), key, owner, req.TTLMs)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "lock_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"lockKey":  key,
		"ownerId":  owner,
		"acquired": ok,
	})
}
