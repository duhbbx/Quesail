package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
)

func (s *Server) registerEdgeTopologyRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/edge/topology", s.rbac.Middleware("policies:manage", s.handleGetEdgeTopology))
	mux.HandleFunc("POST /api/v1/edge/zones/{zoneId}/failover-test", s.rbac.Middleware("policies:manage", s.handleEdgeZoneFailoverTest))
}

func (s *Server) handleGetEdgeTopology(w http.ResponseWriter, r *http.Request) {
	stored, err := s.store.ListEdgeAgents(r.Context(), "")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var liveNodes []edgeagent.ZoneNodeStatus
	if s.edgeHub != nil {
		liveNodes = s.edgeHub.TopologyNodes()
	}
	liveByID := make(map[string]edgeagent.ZoneNodeStatus, len(liveNodes))
	for _, n := range liveNodes {
		liveByID[n.AgentID] = n
	}

	zoneGroups := make(map[string][]map[string]any)
	for _, a := range stored {
		n, isOnline := liveByID[a.ID]
		health := "offline"
		if isOnline {
			health = n.HealthState
		}
		entry := map[string]any{
			"agentId":       a.ID,
			"agentName":     a.AgentName,
			"zoneId":        a.ZoneID,
			"parentZone":    n.ParentZone,
			"mtlsEnabled":   n.MTLSEnabled,
			"online":        isOnline,
			"healthState":   health,
			"activeTunnels": n.ActiveTunnels,
			"failures":      n.Failures,
			"lastSeenMs":    a.LastHBMs,
			"remoteIp":      a.RemoteIP,
			"agentVer":      a.AgentVer,
		}
		zoneGroups[a.ZoneID] = append(zoneGroups[a.ZoneID], entry)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"zones": zoneGroups,
		"nodes": liveNodes,
	})
}

func (s *Server) handleEdgeZoneFailoverTest(w http.ResponseWriter, r *http.Request) {
	var req struct {
		FallbackZones []string `json:"fallbackZones"`
		Host          string   `json:"host"`
		Port          int      `json:"port"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	zoneID := strings.TrimSpace(r.PathValue("zoneId"))
	host := firstString(strings.TrimSpace(req.Host), "127.0.0.1")
	port := req.Port
	if port <= 0 {
		port = 5432
	}
	zones := append([]string{zoneID}, req.FallbackZones...)
	conn, hops, err := s.edgeHub.DialZoneWithFailover(r.Context(), zones, host, port)
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":    false,
			"error": err.Error(),
			"hops":  hops,
		})
		return
	}
	_ = conn.Close()
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":   true,
		"hops": hops,
	})
}
