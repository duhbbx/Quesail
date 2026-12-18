package httpapi

import (
	"context"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/guac"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

var guacWSUpgrader = websocket.Upgrader{
	Subprotocols:    []string{"guacamole"},
	ReadBufferSize:  64 * 1024,
	WriteBufferSize: 64 * 1024,
	CheckOrigin:     func(r *http.Request) bool { return true },
}

func (s *Server) guacdAddr() string {
	return firstString(strings.TrimSpace(s.cfg.GuacdAddr), "127.0.0.1:4822")
}

func (s *Server) handleGuacStatus(w http.ResponseWriter, r *http.Request) {
	addr := s.guacdAddr()
	reachable := false
	errMsg := ""
	c, err := net.DialTimeout("tcp", addr, 800*time.Millisecond)
	if err != nil {
		errMsg = err.Error()
	} else {
		reachable = true
		_ = c.Close()
	}
	activeCount := 0
	if s.guacReg != nil {
		activeCount = len(s.guacReg.List())
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"guacdAddr":      addr,
		"reachable":      reachable,
		"activeSessions": activeCount,
		"error":          errMsg,
	})
}

func (s *Server) handleListGuacSessions(w http.ResponseWriter, r *http.Request) {
	limit, _ := strconv.Atoi(strings.TrimSpace(r.URL.Query().Get("limit")))
	history, err := s.store.ListGuacSessions(r.Context(), limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_guac_sessions_failed", err.Error())
		return
	}
	var active []guac.ActiveSessionSnapshot
	if s.guacReg != nil {
		active = s.guacReg.List()
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"active": active,
		"items":  history,
	})
}

func (s *Server) handleTerminateGuacSession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("sessionId"))
	if s.guacReg == nil || !s.guacReg.Terminate(id) {
		writeError(w, http.StatusNotFound, "session_not_found", "未找到运行中的图形会话")
		return
	}
	_ = s.store.EndGuacSession(r.Context(), id, "terminated", "管理员强断图形会话 ("+p.User.Username+")", 0, 0)
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "guac", "terminate_guac_session", "high", clientIP(r), map[string]any{
			"sessionId": id,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"terminated": true})
}

func (s *Server) handleGuacWS(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	proto := strings.ToLower(firstString(asset.AssetKind, asset.DriverKey))
	if strings.Contains(proto, "vnc") || strings.EqualFold(asset.DriverKey, "vnc") {
		proto = "vnc"
	} else {
		proto = "rdp"
	}
	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
			writeError(w, http.StatusInternalServerError, "decrypt_failed", "解密目标主机凭据失败")
			return
		}
	}
	width, _ := strconv.Atoi(r.URL.Query().Get("width"))
	height, _ := strconv.Atoi(r.URL.Query().Get("height"))

	guacConn, guacReader, connID, err := guac.DialAndHandshake(s.guacdAddr(), guac.ConnectParams{
		Protocol: proto,
		Hostname: asset.Host,
		Port:     asset.Port,
		Username: asset.Username,
		Password: sec.Password,
		Domain:   sec.Options["domain"],
		Width:    width,
		Height:   height,
		DPI:      96,
	}, 6*time.Second)
	if err != nil {
		writeError(w, http.StatusBadGateway, "guacd_connect_failed", err.Error())
		return
	}

	wsConn, err := guacWSUpgrader.Upgrade(w, r, nil)
	if err != nil {
		_ = guacConn.Close()
		return
	}

	sessionID := db.NewUUIDv7()
	ctx, cancel := context.WithCancel(r.Context())
	active := &guac.ActiveSession{
		SessionID: sessionID,
		AssetID:   asset.ID,
		AssetName: asset.AssetName,
		Protocol:  proto,
		UserID:    p.User.ID,
		Username:  p.User.Username,
		StartedMs: time.Now().UnixMilli(),
	}
	active.SetCancel(cancel)
	if s.guacReg != nil {
		s.guacReg.Register(active)
	}
	_, _ = s.store.CreateGuacSession(context.Background(), db.GuacSession{
		ID:        sessionID,
		AssetID:   asset.ID,
		AssetName: asset.AssetName,
		Protocol:  proto,
		UserID:    p.User.ID,
		Username:  p.User.Username,
		ClientIP:  clientIP(r),
		Status:    "active",
		StartedMs: active.StartedMs,
	})
	if s.audit != nil {
		_ = s.audit.Record(context.Background(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "guac", "open_"+proto, "high", clientIP(r), map[string]any{
			"sessionId": sessionID,
			"guacConn":  connID,
			"protocol":  proto,
		})
	}

	var wsMu sync.Mutex
	writeWS := func(instr string) error {
		wsMu.Lock()
		defer wsMu.Unlock()
		return wsConn.WriteMessage(websocket.TextMessage, []byte(instr))
	}
	// Send initial ready instruction back to browser Guacamole client.
	_ = writeWS(guac.EncodeInstruction("ready", firstString(connID, sessionID)))

	closeReason := "normal_close"
	var once sync.Once
	shutdown := func(reason string) {
		once.Do(func() {
			closeReason = reason
			cancel()
			_ = guacConn.Close()
			_ = wsConn.Close()
		})
	}

	// guacd -> browser
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		for {
			args, rErr := guac.ReadInstruction(guacReader)
			if rErr != nil {
				shutdown("guacd_eof")
				return
			}
			encoded := guac.EncodeInstruction(args...)
			active.AddBytesOut(int64(len(encoded)))
			if wErr := writeWS(encoded); wErr != nil {
				shutdown("ws_write_error")
				return
			}
		}
	}()

	// browser -> guacd
	go func() {
		<-ctx.Done()
		_ = guacConn.Close()
		_ = wsConn.Close()
	}()
	for {
		_, msg, rErr := wsConn.ReadMessage()
		if rErr != nil {
			shutdown("client_disconnect")
			break
		}
		active.AddBytesIn(int64(len(msg)))
		if _, wErr := guacConn.Write(msg); wErr != nil {
			shutdown("guacd_write_error")
			break
		}
	}
	wg.Wait()

	if s.guacReg != nil {
		s.guacReg.Unregister(sessionID)
	}
	bIn, bOut := active.Counts()
	state := "closed"
	if strings.Contains(closeReason, "error") {
		state = "error"
	}
	_ = s.store.EndGuacSession(context.Background(), sessionID, state, closeReason, bIn, bOut)
}
