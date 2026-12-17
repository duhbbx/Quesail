// Package wireproxy implements protocol-aware zero-password TCP proxy listeners
// for PostgreSQL, MySQL, and Redis, authenticating developers via short-lived
// tokens, injecting Vault credentials only on the server side, enforcing read-only
// policies, routing through Edge Agents when configured, and recording full audits.
package wireproxy

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"regexp"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
)

// Config specifies listener bind addresses for each Wire Proxy protocol.
type Config struct {
	PGAddr    string
	MySQLAddr string
	RedisAddr string
}

// ActiveSession summarizes a live client tunnel connected through the Wire Proxy.
type ActiveSession struct {
	ID           string `json:"id"`
	Protocol     string `json:"protocol"`
	TokenID      string `json:"tokenId"`
	Username     string `json:"username"`
	AssetID      string `json:"assetId"`
	AssetName    string `json:"assetName"`
	Database     string `json:"database"`
	AccessMode   string `json:"accessMode"`
	ClientAddr   string `json:"clientAddr"`
	StartedMs    int64  `json:"startedMs"`
	CommandCount int64  `json:"commandCount"`
}

// ListenerStatus describes the live status of one protocol listener.
type ListenerStatus struct {
	Protocol   string `json:"protocol"`
	ListenAddr string `json:"listenAddr"`
	Active     bool   `json:"active"`
	Error      string `json:"error,omitempty"`
}

// DialAssetFunc overrides outbound upstream dialing (e.g. via Edge Agent for private zones).
type DialAssetFunc func(ctx context.Context, asset db.Asset, host string, port int) (net.Conn, error)

// Service hosts protocol-aware TCP proxy listeners and active session tracking.
type Service struct {
	store     *db.Store
	vault     *crypto.Vault
	audit     *audit.Service
	dialAsset DialAssetFunc

	mu         sync.Mutex
	listeners  map[string]net.Listener
	statusMap  map[string]ListenerStatus
	sessions   map[string]*liveProxySession
	wg         sync.WaitGroup
	stopCtx    context.Context
	stopCancel context.CancelFunc
}

type liveProxySession struct {
	meta     ActiveSession
	cmdCount atomic.Int64
	closeFn  func()
}

// NewService constructs a Wire Proxy Service.
func NewService(store *db.Store, vault *crypto.Vault, auditSvc *audit.Service, dialAsset DialAssetFunc) *Service {
	if dialAsset == nil {
		dialAsset = func(ctx context.Context, _ db.Asset, host string, port int) (net.Conn, error) {
			d := net.Dialer{Timeout: 6 * time.Second}
			return d.DialContext(ctx, "tcp", net.JoinHostPort(host, fmt.Sprintf("%d", port)))
		}
	}
	return &Service{
		store:     store,
		vault:     vault,
		audit:     auditSvc,
		dialAsset: dialAsset,
		listeners: make(map[string]net.Listener),
		statusMap: make(map[string]ListenerStatus),
		sessions:  make(map[string]*liveProxySession),
	}
}

// Start binds configured TCP listeners non-fatally (port conflicts log warnings and stay visible in Status).
func (s *Service) Start(ctx context.Context, cfg Config) {
	s.stopCtx, s.stopCancel = context.WithCancel(ctx)
	specs := []struct {
		proto string
		addr  string
		serve func(context.Context, net.Conn)
	}{
		{"postgresql", strings.TrimSpace(cfg.PGAddr), s.servePGConn},
		{"mysql", strings.TrimSpace(cfg.MySQLAddr), s.serveMySQLConn},
		{"redis", strings.TrimSpace(cfg.RedisAddr), s.serveRedisConn},
	}

	for _, sp := range specs {
		if sp.addr == "" {
			s.setStatus(sp.proto, ListenerStatus{Protocol: sp.proto, ListenAddr: "", Active: false, Error: "disabled"})
			continue
		}
		ln, err := net.Listen("tcp", sp.addr)
		if err != nil {
			log.Printf("wireproxy %s listen %s failed: %v", sp.proto, sp.addr, err)
			s.setStatus(sp.proto, ListenerStatus{Protocol: sp.proto, ListenAddr: sp.addr, Active: false, Error: err.Error()})
			continue
		}
		actualAddr := ln.Addr().String()
		s.mu.Lock()
		s.listeners[sp.proto] = ln
		s.mu.Unlock()
		s.setStatus(sp.proto, ListenerStatus{Protocol: sp.proto, ListenAddr: actualAddr, Active: true})

		s.wg.Add(1)
		go s.acceptLoop(sp.proto, ln, sp.serve)
	}
}

// Close closes all proxy listeners and active sessions.
func (s *Service) Close() {
	if s.stopCancel != nil {
		s.stopCancel()
	}
	s.mu.Lock()
	for _, ln := range s.listeners {
		_ = ln.Close()
	}
	for _, sess := range s.sessions {
		if sess.closeFn != nil {
			sess.closeFn()
		}
	}
	s.mu.Unlock()
	s.wg.Wait()
}

// Status returns all protocol listener statuses.
func (s *Service) Status() []ListenerStatus {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]ListenerStatus, 0, len(s.statusMap))
	for _, proto := range []string{"postgresql", "mysql", "redis"} {
		if st, ok := s.statusMap[proto]; ok {
			out = append(out, st)
		}
	}
	return out
}

// Addr returns the live bound address for a protocol (useful when listening on :0 in tests).
func (s *Service) Addr(proto string) string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.statusMap[proto].ListenAddr
}

// ListActiveSessions lists all currently open Wire Proxy client sessions.
func (s *Service) ListActiveSessions() []ActiveSession {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]ActiveSession, 0, len(s.sessions))
	for _, sess := range s.sessions {
		m := sess.meta
		m.CommandCount = sess.cmdCount.Load()
		out = append(out, m)
	}
	return out
}

// TerminateSession forcefully closes a live proxy session by ID.
func (s *Service) TerminateSession(id string) bool {
	s.mu.Lock()
	sess, ok := s.sessions[id]
	s.mu.Unlock()
	if !ok || sess.closeFn == nil {
		return false
	}
	sess.closeFn()
	return true
}

func (s *Service) setStatus(proto string, st ListenerStatus) {
	s.mu.Lock()
	s.statusMap[proto] = st
	s.mu.Unlock()
}

func (s *Service) acceptLoop(proto string, ln net.Listener, serve func(context.Context, net.Conn)) {
	defer s.wg.Done()
	for {
		conn, err := ln.Accept()
		if err != nil {
			if s.stopCtx != nil && s.stopCtx.Err() != nil {
				return
			}
			if errors.Is(err, net.ErrClosed) {
				return
			}
			continue
		}
		go func(c net.Conn) {
			defer c.Close()
			serve(s.stopCtx, c)
		}(conn)
	}
}

type authorizedSession struct {
	token      db.WireProxyToken
	asset      db.Asset
	secret     crypto.SecretBlob
	targetDB   string
	readOnly   bool
	breakGlass string
	live       *liveProxySession
}

func (s *Service) authenticateAndDial(ctx context.Context, rawToken, protocol string, clientConn net.Conn) (*authorizedSession, net.Conn, error) {
	tokVal := strings.TrimSpace(rawToken)
	if tokVal == "" {
		return nil, nil, errors.New("缺少代理访问令牌")
	}
	if s.store == nil {
		return nil, nil, errors.New("store unavailable")
	}

	tok, err := s.store.GetWireProxyTokenByHash(ctx, edgeagent.HashToken(tokVal))
	if err != nil {
		return nil, nil, errors.New("无效的代理访问令牌")
	}
	now := time.Now().UnixMilli()
	if tok.TokenState != "active" {
		return nil, nil, errors.New("代理访问令牌已吊销或已失效")
	}
	if tok.ExpireMs > 0 && tok.ExpireMs <= now {
		return nil, nil, errors.New("代理访问令牌已过期")
	}
	if !protocolMatches(tok.ProtocolKind, protocol) {
		return nil, nil, fmt.Errorf("令牌协议 (%s) 与当前端口 (%s) 不匹配", tok.ProtocolKind, protocol)
	}

	asset, err := s.store.GetAssetByID(ctx, tok.AssetID)
	if err != nil {
		return nil, nil, errors.New("关联数据源资产不存在")
	}

	var sec crypto.SecretBlob
	if asset.SecretBlob != "" && s.vault != nil {
		if dErr := s.vault.DecryptJSON(asset.SecretBlob, &sec); dErr != nil {
			return nil, nil, fmt.Errorf("解密上游数据源凭据失败: %w", dErr)
		}
	}

	readOnly := tok.AccessMode != "write" || asset.ReadOnly || asset.EnvTier == "prod"
	breakGlassNo := ""
	if readOnly && !asset.ReadOnly {
		if bgs, bErr := s.store.ListActiveBreakGlassForUserAsset(ctx, tok.UserID, asset.ID, now); bErr == nil {
			for _, bg := range bgs {
				if strings.Contains(strings.ToLower(bg.AccessScope), "write") || strings.Contains(strings.ToLower(bg.AccessScope), "ddl") {
					readOnly = false
					breakGlassNo = bg.SessionNo
					break
				}
			}
		}
	}

	port := asset.Port
	if port <= 0 {
		switch protocol {
		case "postgresql":
			port = 5432
		case "mysql":
			port = 3306
		case "redis":
			port = 6379
		}
	}

	upstream, err := s.dialAsset(ctx, asset, asset.Host, port)
	if err != nil {
		return nil, nil, fmt.Errorf("连接上游数据源失败: %w", err)
	}

	_ = s.store.TouchWireProxyToken(ctx, tok.ID, now)
	targetDB := strings.TrimSpace(tok.DatabaseName)
	if targetDB == "" {
		targetDB = strings.TrimSpace(asset.DBName)
	}

	sessID := db.NewUUIDv7()
	live := &liveProxySession{
		meta: ActiveSession{
			ID:         sessID,
			Protocol:   protocol,
			TokenID:    tok.ID,
			Username:   tok.Username,
			AssetID:    asset.ID,
			AssetName:  asset.AssetName,
			Database:   targetDB,
			AccessMode: mapReadWrite(readOnly),
			ClientAddr: clientConn.RemoteAddr().String(),
			StartedMs:  now,
		},
		closeFn: func() {
			_ = clientConn.Close()
			_ = upstream.Close()
		},
	}

	s.mu.Lock()
	s.sessions[sessID] = live
	s.mu.Unlock()

	if s.audit != nil {
		_ = s.audit.Record(ctx, tok.UserID, tok.Username, asset.ID, asset.EnvTier, "wire_proxy", "proxy_connect_"+protocol, "medium", clientIPOnly(clientConn), map[string]any{
			"tokenPrefix":  tok.TokenPrefix,
			"accessMode":   live.meta.AccessMode,
			"database":     targetDB,
			"breakGlassNo": breakGlassNo,
		})
	}

	return &authorizedSession{
		token:      tok,
		asset:      asset,
		secret:     sec,
		targetDB:   targetDB,
		readOnly:   readOnly,
		breakGlass: breakGlassNo,
		live:       live,
	}, upstream, nil
}

func (s *Service) closeLiveSession(auth *authorizedSession, upstream net.Conn) {
	if upstream != nil {
		_ = upstream.Close()
	}
	if auth != nil && auth.live != nil {
		s.mu.Lock()
		delete(s.sessions, auth.live.meta.ID)
		s.mu.Unlock()
	}
}

func (s *Service) auditCommand(auth *authorizedSession, clientConn net.Conn, cmdText string, blocked bool) {
	if auth == nil || s.audit == nil {
		return
	}
	auth.live.cmdCount.Add(1)
	action := "proxy_exec_" + auth.live.meta.Protocol
	risk := "low"
	if blocked {
		action = "proxy_blocked_write"
		risk = "high"
	} else if auth.breakGlass != "" {
		risk = "critical"
	}
	snip := strings.TrimSpace(cmdText)
	if len(snip) > 500 {
		snip = snip[:500] + "..."
	}
	_ = s.audit.Record(context.Background(), auth.token.UserID, auth.token.Username, auth.asset.ID, auth.asset.EnvTier, "wire_proxy", action, risk, clientIPOnly(clientConn), map[string]any{
		"command":      snip,
		"blocked":      blocked,
		"accessMode":   auth.live.meta.AccessMode,
		"breakGlassNo": auth.breakGlass,
	})
}

func clientIPOnly(c net.Conn) string {
	if c == nil || c.RemoteAddr() == nil {
		return ""
	}
	h, _, err := net.SplitHostPort(c.RemoteAddr().String())
	if err == nil {
		return h
	}
	return c.RemoteAddr().String()
}

func protocolMatches(tokenProto, listenerProto string) bool {
	tp := strings.ToLower(strings.TrimSpace(tokenProto))
	lp := strings.ToLower(strings.TrimSpace(listenerProto))
	if tp == "" || tp == lp || tp == "tcp" {
		return true
	}
	if tp == "postgres" && lp == "postgresql" {
		return true
	}
	return false
}

func mapReadWrite(readOnly bool) string {
	if readOnly {
		return "read"
	}
	return "write"
}

var (
	mutatingSQLRe = regexp.MustCompile(`(?is)^\s*(?:--[^\n]*\n|/\*[\s\S]*?\*/|\s)*(INSERT|UPDATE|DELETE|REPLACE|MERGE|TRUNCATE|CREATE|ALTER|DROP|RENAME|GRANT|REVOKE|LOCK|CALL|EXEC|COPY)\b`)
	selectIntoRe  = regexp.MustCompile(`(?is)\bSELECT\b[\s\S]*\bINTO\s+(?:OUTFILE|DUMPFILE|[A-Za-z_])`)
)

// IsMutatingSQL determines whether a SQL statement performs DML writes, DDL, or privilege mutations.
func IsMutatingSQL(sql string) bool {
	trimmed := strings.TrimSpace(sql)
	if trimmed == "" {
		return false
	}
	if mutatingSQLRe.MatchString(trimmed) {
		return true
	}
	// Multi-statement guard: inspect each semicolon-separated clause conservatively.
	parts := strings.Split(trimmed, ";")
	for _, p := range parts {
		sub := strings.TrimSpace(p)
		if sub == "" {
			continue
		}
		if mutatingSQLRe.MatchString(sub) || selectIntoRe.MatchString(sub) {
			return true
		}
	}
	return false
}

// relayBidirectional copies bytes until either side returns EOF or error.
func relayBidirectional(a, b net.Conn) {
	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		_, _ = io.Copy(b, a)
		_ = b.SetReadDeadline(time.Now())
	}()
	go func() {
		defer wg.Done()
		_, _ = io.Copy(a, b)
		_ = a.SetReadDeadline(time.Now())
	}()
	wg.Wait()
}
