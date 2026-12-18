package httpapi

import (
	"errors"
	"fmt"
	"net"
	"net/http"
	"strings"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/wireproxy"
)

var edgeWSUpgrader = websocket.Upgrader{
	CheckOrigin: func(r *http.Request) bool { return true },
}

func resolveProtocolForDriver(driverKey string) (string, int) {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	switch {
	case strings.Contains(d, "postgres") || d == "pg":
		return "postgresql", 15432
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb"):
		return "mysql", 13306
	case strings.Contains(d, "redis"):
		return "redis", 16379
	default:
		return "", 0
	}
}

func extractListenPort(listenAddr string, fallback int) int {
	if listenAddr == "" {
		return fallback
	}
	_, portStr, err := net.SplitHostPort(listenAddr)
	if err == nil && portStr != "" {
		var p int
		if _, sErr := fmt.Sscanf(portStr, "%d", &p); sErr == nil && p > 0 {
			return p
		}
	}
	return fallback
}

func (s *Server) handleWireProxyStatus(w http.ResponseWriter, r *http.Request) {
	var listeners []wireproxy.ListenerStatus
	var activeSessions int
	if s.wireProxy != nil {
		listeners = s.wireProxy.Status()
		activeSessions = len(s.wireProxy.ListActiveSessions())
	} else {
		listeners = []wireproxy.ListenerStatus{}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"listeners":      listeners,
		"activeSessions": activeSessions,
	})
}

func (s *Server) handleListWireProxyTokens(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	limit, offset := parseLimitOffset(r, 100)
	isAdmin := p.IsSuperAdmin || p.HasCapability("policies:manage") || p.HasCapability("audit:read")
	userFilter := r.URL.Query().Get("userId")
	if !isAdmin || r.URL.Query().Get("mine") == "true" {
		userFilter = p.User.ID
	}
	items, err := s.store.ListWireProxyTokens(r.Context(), userFilter, r.URL.Query().Get("assetId"), r.URL.Query().Get("state"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleCreateWireProxyToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID     string `json:"assetId"`
		Database    string `json:"database"`
		AccessMode  string `json:"accessMode"`  // read | write
		ExpireHours int    `json:"expireHours"` // 1..168
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.Database, "")
	if !ok {
		return
	}
	proto, defProxyPort := resolveProtocolForDriver(asset.DriverKey)
	if proto == "" {
		writeError(w, http.StatusBadRequest, "unsupported_proxy_driver", fmt.Sprintf("零密码 Wire Proxy 当前支持 PostgreSQL / MySQL / MariaDB / TiDB / Redis，暂不支持 %s", asset.DriverKey))
		return
	}

	mode := strings.ToLower(strings.TrimSpace(req.AccessMode))
	if mode != "write" {
		mode = "read"
	}
	if mode == "write" {
		envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
		_, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, firstString(req.Database, asset.DBName), "", "write")
		if !hasBG {
			if asset.ReadOnly || envPol.RequireTicket {
				writeError(w, http.StatusForbidden, "write_token_blocked", "生产或只读资产不可签发直连写权限代理令牌（仅限只读或开启紧急通道）")
				return
			}
			canW, errCode, errMsg := s.rbac.CanDirectWriteAssetScope(r.Context(), p, asset, firstString(req.Database, asset.DBName), "")
			if !canW {
				writeError(w, http.StatusForbidden, errCode, errMsg)
				return
			}
		}
	}

	expHours := req.ExpireHours
	if expHours <= 0 {
		expHours = 4
	}
	if expHours > 168 {
		expHours = 168
	}
	rawTok, err := edgeagent.GenerateRandomToken("qsp_")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "rand_failed", err.Error())
		return
	}
	now := time.Now().UnixMilli()
	targetDB := firstString(strings.TrimSpace(req.Database), asset.DBName)

	saved, err := s.store.CreateWireProxyToken(r.Context(), db.WireProxyToken{
		TokenPrefix:  rawTok[:12],
		TokenHash:    edgeagent.HashToken(rawTok),
		UserID:       p.User.ID,
		Username:     p.User.Username,
		AssetID:      asset.ID,
		DatabaseName: targetDB,
		AccessMode:   mode,
		ProtocolKind: proto,
		TokenState:   "active",
		ExpireMs:     now + int64(expHours)*3600*1000,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}

	hostHeader := r.Host
	proxyHost := "127.0.0.1"
	if h, _, splitErr := net.SplitHostPort(hostHeader); splitErr == nil && h != "" {
		proxyHost = h
	} else if hostHeader != "" {
		proxyHost = hostHeader
	}
	proxyPort := defProxyPort
	if s.wireProxy != nil {
		proxyPort = extractListenPort(s.wireProxy.Addr(proto), defProxyPort)
	}

	var cliSnippet string
	switch proto {
	case "postgresql":
		cliSnippet = fmt.Sprintf("PGPASSWORD=%s psql -h %s -p %d -U %s -d %s", rawTok, proxyHost, proxyPort, p.User.Username, firstString(targetDB, "postgres"))
	case "mysql":
		cliSnippet = fmt.Sprintf("mysql -h %s -P %d -u %s %s", proxyHost, proxyPort, rawTok, targetDB)
	case "redis":
		cliSnippet = fmt.Sprintf("redis-cli -h %s -p %d -a %s", proxyHost, proxyPort, rawTok)
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "wire_proxy", "issue_proxy_token", "medium", clientIP(r), map[string]any{
		"tokenPrefix": saved.TokenPrefix,
		"protocol":    proto,
		"accessMode":  mode,
		"expireHours": expHours,
	})

	writeJSON(w, http.StatusCreated, map[string]any{
		"token":      saved,
		"rawToken":   rawTok, // shown once at creation time
		"proxyHost":  proxyHost,
		"proxyPort":  proxyPort,
		"cliSnippet": cliSnippet,
	})
}

func (s *Server) handleRevokeWireProxyToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("tokenId")
	tok, err := s.store.GetWireProxyTokenByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "代理令牌不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	isAdmin := p.IsSuperAdmin || p.HasCapability("policies:manage")
	if tok.UserID != p.User.ID && !isAdmin {
		writeError(w, http.StatusForbidden, "forbidden", "无权吊销他人的代理令牌")
		return
	}
	if err := s.store.RevokeWireProxyToken(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "revoke_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, tok.AssetID, tok.EnvTier, "wire_proxy", "revoke_proxy_token", "medium", clientIP(r), map[string]any{
		"tokenPrefix": tok.TokenPrefix,
	})
	writeJSON(w, http.StatusOK, map[string]any{"revoked": true})
}

func (s *Server) handleListWireProxySessions(w http.ResponseWriter, r *http.Request) {
	items := []wireproxy.ActiveSession{}
	if s.wireProxy != nil {
		items = s.wireProxy.ListActiveSessions()
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleTerminateWireProxySession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("sessionId")
	if s.wireProxy == nil || !s.wireProxy.TerminateSession(id) {
		writeError(w, http.StatusNotFound, "not_found", "活跃代理会话不存在")
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "wire_proxy", "terminate_proxy_session", "high", clientIP(r), map[string]any{"sessionId": id})
	writeJSON(w, http.StatusOK, map[string]any{"terminated": true})
}

// ---------------- Intranet Edge Agent Management & Reverse WS Tunnel ----------------

func (s *Server) handleEdgeAgentConnectWS(w http.ResponseWriter, r *http.Request) {
	if s.edgeHub == nil {
		writeError(w, http.StatusServiceUnavailable, "edge_unavailable", "Edge Agent Hub 未启动")
		return
	}
	tok := strings.TrimSpace(strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer "))
	if tok == "" {
		tok = strings.TrimSpace(r.URL.Query().Get("token"))
	}
	if tok == "" {
		writeError(w, http.StatusUnauthorized, "missing_token", "缺少 Edge Agent 鉴权令牌")
		return
	}
	agent, err := s.store.GetEdgeAgentByTokenHash(r.Context(), edgeagent.HashToken(tok))
	if err != nil {
		writeError(w, http.StatusUnauthorized, "invalid_token", "无效的 Edge Agent 令牌")
		return
	}
	if agent.AgentState == "disabled" {
		writeError(w, http.StatusForbidden, "agent_disabled", "该 Edge Agent 已被管理员禁用")
		return
	}

	agent.AgentVer = firstString(strings.TrimSpace(r.Header.Get("X-Quesail-Agent-Version")), agent.AgentVer)
	agent.HostName = firstString(strings.TrimSpace(r.Header.Get("X-Quesail-Host-Name")), agent.HostName)
	edgeagent.RecordAgentMetadata(agent.ID, strings.TrimSpace(r.Header.Get("X-Quesail-Parent-Zone")), r.TLS != nil && len(r.TLS.PeerCertificates) > 0)

	ws, err := edgeWSUpgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	s.edgeHub.ServeAgent(s.bgCtx, agent, ws, clientIP(r))
}

func (s *Server) handleListEdgeAgents(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListEdgeAgents(r.Context(), r.URL.Query().Get("zoneId"))
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	live := map[string]edgeagent.LiveAgentSnapshot{}
	if s.edgeHub != nil {
		live = s.edgeHub.SnapshotByAgent()
	}
	for i := range items {
		if snap, ok := live[items[i].ID]; ok && snap.Online {
			items[i].AgentState = "online"
			items[i].ActiveTunnels = snap.ActiveTunnels
		} else if items[i].AgentState == "online" {
			items[i].AgentState = "offline"
			items[i].ActiveTunnels = 0
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleCreateEdgeAgent(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AgentName string `json:"agentName"`
		ZoneID    string `json:"zoneId"`
		Remark    string `json:"remark"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AgentName) == "" || strings.TrimSpace(req.ZoneID) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "节点名称与网络区域 ZoneID 不能为空")
		return
	}
	rawTok, err := edgeagent.GenerateRandomToken("qsa_")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "rand_failed", err.Error())
		return
	}
	created, err := s.store.CreateEdgeAgent(r.Context(), db.EdgeAgent{
		AgentName:  strings.TrimSpace(req.AgentName),
		ZoneID:     strings.TrimSpace(req.ZoneID),
		TokenHash:  edgeagent.HashToken(rawTok),
		AgentState: "offline",
		Remark:     strings.TrimSpace(req.Remark),
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "governance", "create_edge_agent", "high", clientIP(r), map[string]any{
		"agentId": created.ID,
		"zoneId":  created.ZoneID,
	})
	wsBase := strings.Replace(s.resolveNotifyBaseURL(r), "https://", "wss://", 1)
	wsBase = strings.Replace(wsBase, "http://", "ws://", 1)
	cmdSnippet := fmt.Sprintf("quesail-agent --server %s/api/v1/edge/connect --zone %s --token %s", wsBase, created.ZoneID, rawTok)
	writeJSON(w, http.StatusCreated, map[string]any{
		"agent":          created,
		"rawToken":       rawTok,
		"installCommand": cmdSnippet,
	})
}

func (s *Server) handleRotateEdgeAgentToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("agentId")
	rawTok, err := edgeagent.GenerateRandomToken("qsa_")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "rand_failed", err.Error())
		return
	}
	updated, err := s.store.UpdateEdgeAgentTokenHash(r.Context(), id, edgeagent.HashToken(rawTok))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "Edge Agent 不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	if s.edgeHub != nil {
		s.edgeHub.DisconnectAgent(id)
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "governance", "rotate_edge_agent_token", "high", clientIP(r), map[string]any{"agentId": id})
	wsBase := strings.Replace(s.resolveNotifyBaseURL(r), "https://", "wss://", 1)
	wsBase = strings.Replace(wsBase, "http://", "ws://", 1)
	writeJSON(w, http.StatusOK, map[string]any{
		"agent":          updated,
		"rawToken":       rawTok,
		"installCommand": fmt.Sprintf("quesail-agent --server %s/api/v1/edge/connect --zone %s --token %s", wsBase, updated.ZoneID, rawTok),
	})
}

func (s *Server) handleUpdateEdgeAgentState(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("agentId")
	var req struct {
		AgentState string `json:"agentState"` // offline | disabled
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	st := strings.ToLower(strings.TrimSpace(req.AgentState))
	if st != "disabled" {
		st = "offline"
	}
	updated, err := s.store.UpdateEdgeAgentState(r.Context(), id, st)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "Edge Agent 不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	if st == "disabled" && s.edgeHub != nil {
		s.edgeHub.DisconnectAgent(id)
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "governance", "update_edge_agent_state", "high", clientIP(r), map[string]any{"agentId": id, "state": st})
	writeJSON(w, http.StatusOK, map[string]any{"agent": updated})
}

func (s *Server) handleDeleteEdgeAgent(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("agentId")
	if s.edgeHub != nil {
		s.edgeHub.DisconnectAgent(id)
	}
	if err := s.store.DeleteEdgeAgent(r.Context(), id); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "Edge Agent 不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "governance", "delete_edge_agent", "high", clientIP(r), map[string]any{"agentId": id})
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleProbeViaEdgeAgent(w http.ResponseWriter, r *http.Request) {
	if s.edgeHub == nil {
		writeError(w, http.StatusServiceUnavailable, "edge_unavailable", "Edge Agent Hub 未启动")
		return
	}
	id := r.PathValue("agentId")
	var req struct {
		Host string `json:"host"`
		Port int    `json:"port"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Host) == "" || req.Port <= 0 || req.Port > 65535 {
		writeError(w, http.StatusBadRequest, "invalid_target", "请输入有效的内网目标主机与端口")
		return
	}
	ok, latencyMs, probeErr := s.edgeHub.ProbeAgent(r.Context(), id, strings.TrimSpace(req.Host), req.Port)
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":        ok,
		"latencyMs": latencyMs,
		"error":     probeErr,
	})
}
