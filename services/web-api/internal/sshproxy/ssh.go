// Package sshproxy implements the WebSocket SSH PTY bridge, streaming SFTP operations,
// and ServerOps command probing backed by sshguard and output-only asciinema recording.
package sshproxy

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"path"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	"github.com/pkg/sftp"
	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/recording"
	"github.com/quesail/quesail/services/web-api/internal/sshguard"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"golang.org/x/crypto/ssh"
)

const maxSessionTailBytes = 32 * 1024

// ActiveSessionInfo summarizes a live SSH PTY session.
type ActiveSessionInfo struct {
	SessionID    string `json:"sessionId"`
	UserID       string `json:"userId"`
	Username     string `json:"username"`
	AssetID      string `json:"assetId"`
	AssetName    string `json:"assetName"`
	EnvTier      string `json:"envTier"`
	StartedMs    int64  `json:"startedMs"`
	BytesSent    int64  `json:"bytesSent"`
	WatcherCount int    `json:"watcherCount"`
}

// ActiveSessionView includes the live session metadata and recent 32KB output tail.
type ActiveSessionView struct {
	ActiveSessionInfo
	RecentOutput string `json:"recentOutput"`
}

// BatchExecResult reports the per-host outcome of ExecBatchCommand.
type BatchExecResult struct {
	AssetID   string `json:"assetId"`
	AssetName string `json:"assetName"`
	EnvTier   string `json:"envTier"`
	Status    string `json:"status"` // ok | blocked | error
	ExitCode  int    `json:"exitCode"`
	Stdout    string `json:"stdout"`
	Stderr    string `json:"stderr"`
	Reason    string `json:"reason,omitempty"`
	ElapsedMs int64  `json:"elapsedMs"`
}

type sshSessionWatcher struct {
	id        string
	username  string
	mode      string // watch | collab
	ch        chan []byte
	done      chan struct{}
	closeOnce sync.Once
}

func (w *sshSessionWatcher) close() {
	if w == nil {
		return
	}
	w.closeOnce.Do(func() {
		close(w.done)
	})
}

type activeSession struct {
	info      ActiveSessionInfo
	cancel    func()
	stdinMu   sync.Mutex
	stdin     io.WriteCloser
	rules     []db.SSHCmdRule
	ownerSend func(wsServerMsg) error
	outMu     sync.Mutex
	tailBuf   []byte
	closed    bool
	watchers  map[string]*sshSessionWatcher
}

func (a *activeSession) writeStdin(data []byte) error {
	a.stdinMu.Lock()
	defer a.stdinMu.Unlock()
	if a.stdin == nil || len(data) == 0 {
		return fmt.Errorf("session stdin unavailable")
	}
	_, err := a.stdin.Write(data)
	return err
}

func (a *activeSession) appendOutput(chunk []byte) {
	if len(chunk) == 0 {
		return
	}
	a.outMu.Lock()
	a.info.BytesSent += int64(len(chunk))
	a.tailBuf = append(a.tailBuf, chunk...)
	if len(a.tailBuf) > maxSessionTailBytes {
		a.tailBuf = append([]byte(nil), a.tailBuf[len(a.tailBuf)-maxSessionTailBytes:]...)
	}
	for _, w := range a.watchers {
		cp := append([]byte(nil), chunk...)
		select {
		case w.ch <- cp:
		default:
		}
	}
	a.outMu.Unlock()
}

func (a *activeSession) addWatcher(id, username, mode string) (*sshSessionWatcher, ActiveSessionInfo, string) {
	a.outMu.Lock()
	defer a.outMu.Unlock()
	if a.closed {
		return nil, a.info, ""
	}
	if a.watchers == nil {
		a.watchers = make(map[string]*sshSessionWatcher)
	}
	w := &sshSessionWatcher{
		id:       id,
		username: username,
		mode:     mode,
		ch:       make(chan []byte, 128),
		done:     make(chan struct{}),
	}
	a.watchers[id] = w
	a.info.WatcherCount = len(a.watchers)
	tail := ""
	if len(a.tailBuf) > 0 {
		tail = string(a.tailBuf)
	}
	return w, a.info, tail
}

func (a *activeSession) removeWatcher(id string) {
	a.outMu.Lock()
	if w, ok := a.watchers[id]; ok {
		delete(a.watchers, id)
		w.close()
	}
	a.info.WatcherCount = len(a.watchers)
	a.outMu.Unlock()
}

func (a *activeSession) closeAllWatchers() {
	a.outMu.Lock()
	a.closed = true
	for id, w := range a.watchers {
		w.close()
		delete(a.watchers, id)
	}
	a.info.WatcherCount = 0
	a.outMu.Unlock()
}

func (a *activeSession) snapshot(withTail bool) (ActiveSessionInfo, string) {
	a.outMu.Lock()
	info := a.info
	var tail string
	if withTail && len(a.tailBuf) > 0 {
		tail = string(a.tailBuf)
	}
	a.outMu.Unlock()
	return info, tail
}

// Service provides SSH PTY WebSocket bridging, SFTP streaming, and ServerOps inspection.
type Service struct {
	store       *db.Store
	vault       *crypto.Vault
	worker      worker.Client
	audit       *audit.Service
	recStorage  recording.RecordingStorage
	maxRecBytes int64
	upgrader    websocket.Upgrader

	mu             sync.Mutex
	activeSessions map[string]*activeSession
}

// NewService constructs an sshproxy Service.
func NewService(store *db.Store, vault *crypto.Vault, workerClient worker.Client, auditSvc *audit.Service, recStorage recording.RecordingStorage, maxRecBytes int64) *Service {
	if maxRecBytes <= 0 {
		maxRecBytes = recording.DefaultMaxRecordingBytes
	}
	return &Service{
		store:       store,
		vault:       vault,
		worker:      workerClient,
		audit:       auditSvc,
		recStorage:  recStorage,
		maxRecBytes: maxRecBytes,
		upgrader: websocket.Upgrader{
			ReadBufferSize:  8192,
			WriteBufferSize: 8192,
			CheckOrigin:     func(_ *http.Request) bool { return true },
		},
		activeSessions: make(map[string]*activeSession),
	}
}

type jumpProfileSpec struct {
	JumpAssetID string `json:"jumpAssetId"`
	Host        string `json:"host"`
	Port        int    `json:"port"`
	Username    string `json:"username"`
	Password    string `json:"password"`
	PrivateKey  string `json:"privateKey"`
	Passphrase  string `json:"passphrase"`
}

// ValidatePrivateKey checks that a PEM/OpenSSH private key can be parsed with the
// supplied optional passphrase, returning user-facing Chinese guidance on failure.
func ValidatePrivateKey(privateKey, passphrase string) error {
	trimmed := strings.TrimSpace(privateKey)
	if trimmed == "" {
		return nil
	}
	if strings.Contains(trimmed, "PuTTY-User-Key-File") {
		return errors.New("暂不支持 PuTTY (.ppk) 格式私钥，请先转换为 OpenSSH / PEM 格式后导入")
	}
	var err error
	if passphrase != "" {
		_, err = ssh.ParsePrivateKeyWithPassphrase([]byte(trimmed), []byte(passphrase))
	} else {
		_, err = ssh.ParsePrivateKey([]byte(trimmed))
	}
	if err != nil {
		var passErr *ssh.PassphraseMissingError
		if errors.As(err, &passErr) {
			return errors.New("该 SSH 私钥受口令保护，请同时填写私钥口令（Passphrase）")
		}
		return fmt.Errorf("SSH 私钥格式无效或口令不正确，请提供标准 OpenSSH / PEM 私钥: %w", err)
	}
	return nil
}

func buildSSHAuthMethods(password, privateKey, passphrase string) ([]ssh.AuthMethod, error) {
	var authMethods []ssh.AuthMethod
	trimmedKey := strings.TrimSpace(privateKey)
	if trimmedKey != "" {
		var signer ssh.Signer
		var err error
		if passphrase != "" {
			signer, err = ssh.ParsePrivateKeyWithPassphrase([]byte(trimmedKey), []byte(passphrase))
		} else {
			signer, err = ssh.ParsePrivateKey([]byte(trimmedKey))
		}
		if err != nil {
			var passErr *ssh.PassphraseMissingError
			if errors.As(err, &passErr) {
				return nil, errors.New("该 SSH 私钥受口令保护，请在「资产管理 → 编辑」中填写私钥口令（Passphrase）")
			}
			return nil, fmt.Errorf("解析 SSH 私钥失败（请确认提供的是标准 OpenSSH / PEM 私钥及正确口令）: %w", err)
		}
		authMethods = append(authMethods, ssh.PublicKeys(signer))
	}
	if password != "" {
		authMethods = append(authMethods, ssh.Password(password))
	}
	if len(authMethods) == 0 {
		return nil, errors.New("该 SSH 主机尚未配置密码或私钥，请在「资产管理 → 编辑」中填写密码或导入私钥")
	}
	return authMethods, nil
}

func (s *Service) buildSSHClientConfig(asset db.Asset) (*ssh.ClientConfig, string, crypto.SecretBlob, error) {
	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
			return nil, "", sec, fmt.Errorf("无法解密 SSH 凭据（主密钥已变更），请在资产管理中重新填写密码或导入私钥: %w", err)
		}
	}
	authMethods, err := buildSSHAuthMethods(sec.Password, sec.PrivateKey, sec.Passphrase)
	if err != nil {
		return nil, "", sec, err
	}
	port := asset.Port
	if port <= 0 {
		port = 22
	}
	user := asset.Username
	if user == "" {
		user = "root"
	}
	cfg := &ssh.ClientConfig{
		User:            user,
		Auth:            authMethods,
		HostKeyCallback: ssh.InsecureIgnoreHostKey(), // self-hosted intranet assets; TOFU/pinned keys can be layered in options
		Timeout:         8 * time.Second,
	}
	return cfg, net.JoinHostPort(asset.Host, strconv.Itoa(port)), sec, nil
}

// DialSSH connects and authenticates an SSH client using decrypted asset credentials,
// dialing through any configured jump host / bastion first.
func (s *Service) DialSSH(asset db.Asset) (*ssh.Client, error) {
	return s.dialSSHWithVisited(asset, map[string]bool{})
}

func (s *Service) dialSSHWithVisited(asset db.Asset, visited map[string]bool) (*ssh.Client, error) {
	if asset.ID != "" {
		if visited[asset.ID] {
			return nil, fmt.Errorf("circular jump host reference for asset %s", asset.ID)
		}
		visited[asset.ID] = true
	}
	if len(visited) > 4 {
		return nil, errors.New("jump host chain exceeds maximum depth of 4")
	}

	targetCfg, targetAddr, sec, err := s.buildSSHClientConfig(asset)
	if err != nil {
		return nil, err
	}

	jumpRaw := strings.TrimSpace(asset.JumpProfileID)
	if jumpRaw == "" && sec.Options != nil {
		jumpRaw = strings.TrimSpace(sec.Options["jumpProfile"])
	}
	if jumpRaw == "" {
		return ssh.Dial("tcp", targetAddr, targetCfg)
	}

	var bastionClient *ssh.Client
	if strings.HasPrefix(jumpRaw, "{") {
		var jp jumpProfileSpec
		if err := json.Unmarshal([]byte(jumpRaw), &jp); err != nil {
			return nil, fmt.Errorf("parse jump profile JSON: %w", err)
		}
		if jp.JumpAssetID != "" {
			if s.store == nil {
				return nil, errors.New("store not configured for jumpAssetId lookup")
			}
			bastionAsset, err := s.store.GetAssetByID(context.Background(), jp.JumpAssetID)
			if err != nil {
				return nil, fmt.Errorf("lookup jump asset %s: %w", jp.JumpAssetID, err)
			}
			bastionClient, err = s.dialSSHWithVisited(bastionAsset, visited)
			if err != nil {
				return nil, fmt.Errorf("dial jump asset %s: %w", jp.JumpAssetID, err)
			}
		} else if jp.Host != "" {
			authMethods, err := buildSSHAuthMethods(jp.Password, jp.PrivateKey, jp.Passphrase)
			if err != nil {
				return nil, fmt.Errorf("inline jump auth: %w", err)
			}
			bPort := jp.Port
			if bPort <= 0 {
				bPort = 22
			}
			bUser := jp.Username
			if bUser == "" {
				bUser = "root"
			}
			bCfg := &ssh.ClientConfig{
				User:            bUser,
				Auth:            authMethods,
				HostKeyCallback: ssh.InsecureIgnoreHostKey(),
				Timeout:         8 * time.Second,
			}
			bastionClient, err = ssh.Dial("tcp", net.JoinHostPort(jp.Host, strconv.Itoa(bPort)), bCfg)
			if err != nil {
				return nil, fmt.Errorf("dial inline jump host: %w", err)
			}
		}
	} else {
		if s.store == nil {
			return nil, errors.New("store not configured for jumpProfileId lookup")
		}
		bastionAsset, err := s.store.GetAssetByID(context.Background(), jumpRaw)
		if err != nil {
			return nil, fmt.Errorf("lookup jump asset %s: %w", jumpRaw, err)
		}
		bastionClient, err = s.dialSSHWithVisited(bastionAsset, visited)
		if err != nil {
			return nil, fmt.Errorf("dial jump asset %s: %w", jumpRaw, err)
		}
	}

	if bastionClient == nil {
		return ssh.Dial("tcp", targetAddr, targetCfg)
	}

	proxiedConn, err := bastionClient.Dial("tcp", targetAddr)
	if err != nil {
		_ = bastionClient.Close()
		return nil, fmt.Errorf("bastion dial %s: %w", targetAddr, err)
	}
	ncc, chans, reqs, err := ssh.NewClientConn(proxiedConn, targetAddr, targetCfg)
	if err != nil {
		_ = proxiedConn.Close()
		_ = bastionClient.Close()
		return nil, fmt.Errorf("proxied ssh handshake %s: %w", targetAddr, err)
	}
	targetClient := ssh.NewClient(ncc, chans, reqs)
	go func() {
		_ = targetClient.Wait()
		_ = bastionClient.Close()
	}()
	return targetClient, nil
}

// ListActiveSessions returns metadata for all currently connected SSH PTY sessions.
func (s *Service) ListActiveSessions() []ActiveSessionInfo {
	s.mu.Lock()
	items := make([]*activeSession, 0, len(s.activeSessions))
	for _, as := range s.activeSessions {
		items = append(items, as)
	}
	s.mu.Unlock()

	out := make([]ActiveSessionInfo, 0, len(items))
	for _, as := range items {
		info, _ := as.snapshot(false)
		out = append(out, info)
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].StartedMs > out[j].StartedMs
	})
	return out
}

// WatchSession returns metadata and the recent 32KB output tail for an active session.
func (s *Service) WatchSession(sessionID string) (ActiveSessionView, bool) {
	s.mu.Lock()
	as, ok := s.activeSessions[sessionID]
	s.mu.Unlock()
	if !ok {
		return ActiveSessionView{}, false
	}
	info, tail := as.snapshot(true)
	return ActiveSessionView{
		ActiveSessionInfo: info,
		RecentOutput:      tail,
	}, true
}

// TotalWatcherCount returns the total number of active bastion watch/collaboration WebSocket clients.
func (s *Service) TotalWatcherCount() int {
	if s == nil {
		return 0
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	total := 0
	for _, as := range s.activeSessions {
		info, _ := as.snapshot(false)
		total += info.WatcherCount
	}
	return total
}

// ServeWatchWS streams real-time PTY output (and optional sshguard-protected collaborative input) for a live session.
func (s *Service) ServeWatchWS(w http.ResponseWriter, r *http.Request, sessionID string, observer db.User, mode string, clientIP string) {
	if mode != "collab" {
		mode = "watch"
	}
	s.mu.Lock()
	as, ok := s.activeSessions[sessionID]
	s.mu.Unlock()
	if !ok {
		http.Error(w, "活跃 SSH 会话不存在或已结束", http.StatusNotFound)
		return
	}

	wsConn, err := s.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	defer wsConn.Close()

	watcherID := db.NewUUIDv7()
	watcher, info, recentTail := as.addWatcher(watcherID, observer.Username, mode)
	if watcher == nil {
		_ = wsConn.WriteJSON(map[string]any{"type": "closed", "message": "目标 SSH 会话已结束"})
		return
	}
	defer as.removeWatcher(watcherID)

	if s.audit != nil {
		action := "watch_open"
		risk := "medium"
		if mode == "collab" {
			action = "collab_open"
			risk = "high"
		}
		_ = s.audit.Record(context.Background(), observer.ID, observer.Username, info.AssetID, info.EnvTier, "ssh_cmd", action, risk, clientIP, map[string]any{
			"sessionId":  sessionID,
			"targetUser": info.Username,
			"assetName":  info.AssetName,
			"mode":       mode,
		})
	}

	if as.ownerSend != nil {
		msgText := fmt.Sprintf("管理员 %s 已进入实时旁观", observer.Username)
		if mode == "collab" {
			msgText = fmt.Sprintf("管理员 %s 已加入协同控制", observer.Username)
		}
		_ = as.ownerSend(wsServerMsg{Type: "notice", Message: msgText})
	}

	var wsWriteMu sync.Mutex
	sendJSON := func(v any) error {
		wsWriteMu.Lock()
		defer wsWriteMu.Unlock()
		return wsConn.WriteJSON(v)
	}

	if err := sendJSON(map[string]any{
		"type":         "init",
		"session":      info,
		"recentOutput": recentTail,
		"mode":         mode,
	}); err != nil {
		return
	}

	clientDone := make(chan struct{})
	go func() {
		defer close(clientDone)
		var lineBuf strings.Builder
		for {
			_, raw, err := wsConn.ReadMessage()
			if err != nil {
				return
			}
			var msg wsClientMsg
			if err := json.Unmarshal(raw, &msg); err != nil {
				continue
			}
			switch msg.Type {
			case "ping":
				_ = sendJSON(map[string]any{"type": "pong"})
			case "input":
				if mode != "collab" || msg.Data == "" {
					continue
				}
				// Guard collaborative pasted multi-line or Enter-terminated commands.
				if strings.Contains(msg.Data, "\n") || (strings.Contains(msg.Data, "\r") && len(msg.Data) > 2) {
					res := sshguard.Evaluate(info.EnvTier, msg.Data, as.rules)
					if res.Decision == sshguard.DecisionBlock || res.Decision == sshguard.DecisionConfirm {
						_ = sendJSON(map[string]any{
							"type":    "blocked",
							"message": fmt.Sprintf("协同输入被高危命令策略拦截: %s", res.MatchedLine),
						})
						lineBuf.Reset()
						continue
					}
				}
				if strings.ContainsAny(msg.Data, "\r\n") && lineBuf.Len() > 0 {
					candidate := lineBuf.String()
					res := sshguard.Evaluate(info.EnvTier, candidate, as.rules)
					if res.Decision == sshguard.DecisionBlock || res.Decision == sshguard.DecisionConfirm {
						_ = sendJSON(map[string]any{
							"type":    "blocked",
							"message": fmt.Sprintf("协同命令被高危策略拦截: %s", candidate),
						})
						_ = as.writeStdin([]byte{0x15})
						lineBuf.Reset()
						continue
					}
					if s.audit != nil {
						_ = s.audit.Record(context.Background(), observer.ID, observer.Username, info.AssetID, info.EnvTier, "ssh_cmd", "collab_input", "high", clientIP, map[string]any{
							"sessionId":  sessionID,
							"targetUser": info.Username,
							"command":    candidate,
						})
					}
					lineBuf.Reset()
				} else {
					updateLineBuf(&lineBuf, msg.Data)
				}
				if wErr := as.writeStdin([]byte(msg.Data)); wErr != nil {
					_ = sendJSON(map[string]any{"type": "error", "message": wErr.Error()})
				}
			}
		}
	}()

	for {
		select {
		case <-clientDone:
			return
		case <-watcher.done:
			_ = sendJSON(map[string]any{"type": "closed", "message": "目标 SSH 会话已结束"})
			return
		case chunk := <-watcher.ch:
			if len(chunk) > 0 {
				if err := sendJSON(map[string]any{"type": "output", "data": string(chunk)}); err != nil {
					return
				}
			}
		}
	}
}

// TerminateSession forcefully closes an active SSH PTY session and records an audit event.
func (s *Service) TerminateSession(sessionID, actor string) bool {
	s.mu.Lock()
	as, ok := s.activeSessions[sessionID]
	if ok {
		delete(s.activeSessions, sessionID)
	}
	s.mu.Unlock()
	if !ok {
		return false
	}
	as.closeAllWatchers()
	info, _ := as.snapshot(false)
	if as.cancel != nil {
		as.cancel()
	}
	if s.audit != nil {
		_ = s.audit.Record(context.Background(), "", actor, info.AssetID, info.EnvTier, "ssh_cmd", "terminate_session", "high", "", map[string]any{
			"sessionId":  sessionID,
			"targetUser": info.Username,
			"assetName":  info.AssetName,
		})
	}
	return true
}

// ExecBatchCommand runs a command concurrently (max 8 hosts) across assets, enforcing sshguard per host.
func (s *Service) ExecBatchCommand(ctx context.Context, userID, username string, assets []db.Asset, command string) []BatchExecResult {
	results := make([]BatchExecResult, len(assets))
	if len(assets) == 0 {
		return results
	}
	var rules []db.SSHCmdRule
	if s.store != nil {
		rules, _ = s.store.ListSSHCmdRules(ctx)
	}

	sem := make(chan struct{}, 8)
	var wg sync.WaitGroup

	for i, asset := range assets {
		i, asset := i, asset
		wg.Add(1)
		go func() {
			defer wg.Done()
			sem <- struct{}{}
			defer func() { <-sem }()

			started := time.Now()
			res := BatchExecResult{
				AssetID:   asset.ID,
				AssetName: asset.AssetName,
				EnvTier:   asset.EnvTier,
			}

			guardRes := sshguard.Evaluate(asset.EnvTier, command, rules)
			if guardRes.Decision == sshguard.DecisionBlock || guardRes.Decision == sshguard.DecisionConfirm {
				reason := "命令被高危安全规则拦截 (" + guardRes.Decision + ")"
				if guardRes.MatchedRule != nil && guardRes.MatchedRule.RuleName != "" {
					reason = guardRes.MatchedRule.RuleName + " (" + guardRes.Decision + ")"
				}
				res.Status = "blocked"
				res.ExitCode = -1
				res.Reason = reason
				res.ElapsedMs = time.Since(started).Milliseconds()
				if s.audit != nil {
					_ = s.audit.Record(context.Background(), userID, username, asset.ID, asset.EnvTier, "ssh_cmd", "batch_exec_blocked", "high", "", map[string]any{
						"command": command,
						"rule":    guardRes.MatchedRule,
					})
				}
				results[i] = res
				return
			}

			hostCtx, cancel := context.WithTimeout(ctx, 20*time.Second)
			defer cancel()

			client, err := s.DialSSH(asset)
			if err != nil {
				res.Status = "error"
				res.ExitCode = -1
				res.Reason = err.Error()
				res.ElapsedMs = time.Since(started).Milliseconds()
				results[i] = res
				return
			}
			defer client.Close()

			sess, err := client.NewSession()
			if err != nil {
				res.Status = "error"
				res.ExitCode = -1
				res.Reason = err.Error()
				res.ElapsedMs = time.Since(started).Milliseconds()
				results[i] = res
				return
			}
			defer sess.Close()

			done := make(chan struct{})
			go func() {
				select {
				case <-hostCtx.Done():
					_ = sess.Close()
					_ = client.Close()
				case <-done:
				}
			}()

			out, runErr := sess.CombinedOutput(command)
			close(done)

			const maxOut = 256 * 1024
			if len(out) > maxOut {
				out = out[:maxOut]
			}
			res.Stdout = string(out)
			res.ElapsedMs = time.Since(started).Milliseconds()

			if runErr != nil {
				res.Status = "error"
				res.ExitCode = -1
				var exitErr *ssh.ExitError
				if errors.As(runErr, &exitErr) {
					res.ExitCode = exitErr.ExitStatus()
				}
				res.Stderr = runErr.Error()
				res.Reason = runErr.Error()
			} else {
				res.Status = "ok"
				res.ExitCode = 0
			}

			if s.audit != nil {
				risk := "medium"
				if strings.EqualFold(asset.EnvTier, "prod") {
					risk = "high"
				}
				_ = s.audit.Record(context.Background(), userID, username, asset.ID, asset.EnvTier, "ssh_cmd", "batch_exec", risk, "", map[string]any{
					"command":  command,
					"status":   res.Status,
					"exitCode": res.ExitCode,
				})
			}
			results[i] = res
		}()
	}

	wg.Wait()
	return results
}

type wsClientMsg struct {
	Type    string `json:"type"` // input | resize | confirm_cmd | ping
	Data    string `json:"data,omitempty"`
	Cols    int    `json:"cols,omitempty"`
	Rows    int    `json:"rows,omitempty"`
	Command string `json:"command,omitempty"`
	Reason  string `json:"reason,omitempty"`
}

type wsServerMsg struct {
	Type        string               `json:"type"` // output | guard | error | ready | pong
	Data        string               `json:"data,omitempty"`
	Decision    string               `json:"decision,omitempty"`
	Command     string               `json:"command,omitempty"`
	MatchedLine string               `json:"matchedLine,omitempty"`
	Rule        *sshguard.MatchedRule `json:"rule,omitempty"`
	Message     string               `json:"message,omitempty"`
	RecordingOn bool                 `json:"recordingOn,omitempty"`
}

// ServeTerminalWS upgrades the request to a WebSocket SSH PTY bridge with sshguard and output-only recording.
func (s *Service) ServeTerminalWS(w http.ResponseWriter, r *http.Request, asset db.Asset, user db.User, clientIP string) {
	wsConn, err := s.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	defer wsConn.Close()

	cols := parseIntDefault(r.URL.Query().Get("cols"), 100)
	rows := parseIntDefault(r.URL.Query().Get("rows"), 32)

	sshClient, err := s.DialSSH(asset)
	if err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: "SSH 连接失败: " + err.Error()})
		return
	}
	defer sshClient.Close()

	session, err := sshClient.NewSession()
	if err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: "创建 SSH 会话失败: " + err.Error()})
		return
	}
	defer session.Close()

	if err := session.RequestPty("xterm-256color", rows, cols, ssh.TerminalModes{
		ssh.ECHO:          1,
		ssh.TTY_OP_ISPEED: 14400,
		ssh.TTY_OP_OSPEED: 14400,
	}); err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: "申请 PTY 失败: " + err.Error()})
		return
	}

	stdinPipe, err := session.StdinPipe()
	if err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: err.Error()})
		return
	}
	stdoutPipe, err := session.StdoutPipe()
	if err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: err.Error()})
		return
	}
	stderrPipe, err := session.StderrPipe()
	if err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: err.Error()})
		return
	}

	if err := session.Shell(); err != nil {
		_ = wsConn.WriteJSON(wsServerMsg{Type: "error", Message: "启动 Shell 失败: " + err.Error()})
		return
	}

	// Determine whether asciinema recording is active based on asset override or env policy.
	recEnabled := asset.RecEnabled == 1
	if asset.RecEnabled == -1 {
		if pol, err := s.store.GetEnvPolicy(r.Context(), asset.EnvTier); err == nil {
			recEnabled = pol.SSHRecDefault
		} else {
			recEnabled = strings.EqualFold(asset.EnvTier, "prod")
		}
	}

	var castWriter *recording.CastWriter
	var recKey string
	if recEnabled && s.recStorage != nil {
		recID := db.NewUUIDv7()
		recKey = time.Now().UTC().Format("2006/01/02") + "/" + recID + ".cast.gz"
		if sink, err := s.recStorage.OpenWriter(context.Background(), recKey); err == nil {
			cw, err := recording.NewCastWriter(sink, cols, rows, s.maxRecBytes, func() {
				_ = s.audit.Record(context.Background(), user.ID, user.Username, asset.ID, asset.EnvTier, "ssh_cmd", "recording_truncated", "medium", clientIP, map[string]any{
					"storageKey": recKey,
					"maxBytes":   s.maxRecBytes,
				})
			})
			if err == nil {
				castWriter = cw
				defer func() {
					stats, _ := castWriter.Close()
					_, _ = s.store.CreateSSHRecording(context.Background(), db.SSHRecording{
						ID:         recID,
						AssetID:    asset.ID,
						UserID:     user.ID,
						EnvTier:    asset.EnvTier,
						StorageKey: recKey,
						FileBytes:  stats.FileBytes,
						DurationMs: stats.DurationMs,
						Truncated:  stats.Truncated,
						StartedMs:  stats.StartedMs,
						EndedMs:    stats.EndedMs,
					})
				}()
			} else {
				_ = sink.Close()
			}
		}
	}

	rules, _ := s.store.ListSSHCmdRules(context.Background())

	var wsWriteMu sync.Mutex
	sendWS := func(msg wsServerMsg) error {
		wsWriteMu.Lock()
		defer wsWriteMu.Unlock()
		return wsConn.WriteJSON(msg)
	}

	sessionRegID := db.NewUUIDv7()
	var closeOnce sync.Once
	sessEntry := &activeSession{
		info: ActiveSessionInfo{
			SessionID: sessionRegID,
			UserID:    user.ID,
			Username:  user.Username,
			AssetID:   asset.ID,
			AssetName: asset.AssetName,
			EnvTier:   asset.EnvTier,
			StartedMs: time.Now().UnixMilli(),
		},
		stdin:     stdinPipe,
		rules:     rules,
		ownerSend: sendWS,
		watchers:  make(map[string]*sshSessionWatcher),
		cancel: func() {
			closeOnce.Do(func() {
				_ = session.Close()
				_ = sshClient.Close()
			})
		},
	}
	s.mu.Lock()
	s.activeSessions[sessionRegID] = sessEntry
	s.mu.Unlock()
	defer func() {
		sessEntry.closeAllWatchers()
		s.mu.Lock()
		delete(s.activeSessions, sessionRegID)
		s.mu.Unlock()
	}()

	_ = s.audit.Record(context.Background(), user.ID, user.Username, asset.ID, asset.EnvTier, "ssh_cmd", "session_open", "low", clientIP, map[string]any{
		"recordingOn": castWriter != nil,
		"sessionId":   sessionRegID,
	})

	_ = sendWS(wsServerMsg{Type: "ready", RecordingOn: castWriter != nil})

	var altScreen atomicBool
	pumpOutput := func(rd io.Reader) {
		buf := make([]byte, 4096)
		for {
			n, err := rd.Read(buf)
			if n > 0 {
				chunk := buf[:n]
				sessEntry.appendOutput(chunk)
				if bytes.Contains(chunk, []byte("\x1b[?1049h")) || bytes.Contains(chunk, []byte("\x1b[?47h")) {
					altScreen.set(true)
				}
				if bytes.Contains(chunk, []byte("\x1b[?1049l")) || bytes.Contains(chunk, []byte("\x1b[?47l")) {
					altScreen.set(false)
				}
				if castWriter != nil {
					_ = castWriter.WriteOutput(chunk)
				}
				if wErr := sendWS(wsServerMsg{Type: "output", Data: string(chunk)}); wErr != nil {
					return
				}
			}
			if err != nil {
				return
			}
		}
	}

	go pumpOutput(stdoutPipe)
	go pumpOutput(stderrPipe)

	var lineBuf strings.Builder

	for {
		_, raw, err := wsConn.ReadMessage()
		if err != nil {
			break
		}
		var msg wsClientMsg
		if err := json.Unmarshal(raw, &msg); err != nil {
			msg = wsClientMsg{Type: "input", Data: string(raw)}
		}
		switch msg.Type {
		case "ping":
			_ = sendWS(wsServerMsg{Type: "pong"})
		case "resize":
			if msg.Cols > 0 && msg.Rows > 0 {
				_ = session.WindowChange(msg.Rows, msg.Cols)
			}
		case "confirm_cmd":
			if msg.Command != "" {
				_ = s.audit.Record(context.Background(), user.ID, user.Username, asset.ID, asset.EnvTier, "ssh_cmd", "confirm_exec", "high", clientIP, map[string]any{
					"command": msg.Command,
					"reason":  msg.Reason,
				})
				_ = sessEntry.writeStdin([]byte(msg.Command + "\r"))
			}
		case "input":
			if msg.Data == "" {
				continue
			}
			// Skip guard line buffering while remote TUI (vim/top/less) is in alternate screen mode.
			if altScreen.get() {
				_ = sessEntry.writeStdin([]byte(msg.Data))
				continue
			}

			// Multi-line paste check.
			if strings.Contains(msg.Data, "\n") || (strings.Contains(msg.Data, "\r") && len(msg.Data) > 2) {
				res := sshguard.Evaluate(asset.EnvTier, msg.Data, rules)
				if res.Decision == sshguard.DecisionBlock || res.Decision == sshguard.DecisionConfirm {
					_ = s.audit.Record(context.Background(), user.ID, user.Username, asset.ID, asset.EnvTier, "ssh_cmd", "guard_"+res.Decision, "high", clientIP, map[string]any{
						"command": msg.Data,
						"rule":    res.MatchedRule,
					})
					_ = sendWS(wsServerMsg{
						Type:        "guard",
						Decision:    res.Decision,
						Command:     msg.Data,
						MatchedLine: res.MatchedLine,
						Rule:        res.MatchedRule,
					})
					lineBuf.Reset()
					continue
				}
			}

			// Single-line / interactive keystroke handling: check command right before forwarding Enter.
			if strings.ContainsAny(msg.Data, "\r\n") && lineBuf.Len() > 0 {
				candidate := lineBuf.String()
				res := sshguard.Evaluate(asset.EnvTier, candidate, rules)
				if res.Decision == sshguard.DecisionBlock || res.Decision == sshguard.DecisionConfirm {
					_ = s.audit.Record(context.Background(), user.ID, user.Username, asset.ID, asset.EnvTier, "ssh_cmd", "guard_"+res.Decision, "high", clientIP, map[string]any{
						"command": candidate,
						"rule":    res.MatchedRule,
					})
					_ = sendWS(wsServerMsg{
						Type:        "guard",
						Decision:    res.Decision,
						Command:     candidate,
						MatchedLine: res.MatchedLine,
						Rule:        res.MatchedRule,
					})
					// Clear remote line buffer with Ctrl+U so user doesn't accidentally run blocked prefix.
					_ = sessEntry.writeStdin([]byte{0x15})
					lineBuf.Reset()
					continue
				}
				if res.Decision == sshguard.DecisionWarn {
					_ = sendWS(wsServerMsg{Type: "guard", Decision: sshguard.DecisionWarn, Command: candidate, Rule: res.MatchedRule})
				}
				lineBuf.Reset()
			} else {
				updateLineBuf(&lineBuf, msg.Data)
			}
			_ = sessEntry.writeStdin([]byte(msg.Data))
		}
	}
}

func updateLineBuf(buf *strings.Builder, chunk string) {
	for _, r := range chunk {
		switch r {
		case '\r', '\n', 0x03, 0x15: // enter, ctrl-c, ctrl-u
			buf.Reset()
		case 0x7f, 0x08: // backspace
			s := buf.String()
			if len(s) > 0 {
				rs := []rune(s)
				buf.Reset()
				buf.WriteString(string(rs[:len(rs)-1]))
			}
		default:
			if r >= 0x20 {
				buf.WriteRune(r)
			}
		}
	}
}

type atomicBool struct {
	mu sync.Mutex
	v  bool
}

func (a *atomicBool) set(b bool) {
	a.mu.Lock()
	a.v = b
	a.mu.Unlock()
}

func (a *atomicBool) get() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.v
}

// SFTPEntry represents a remote directory item returned by /api/v1/sftp/{assetId}/list.
type SFTPEntry struct {
	Name       string `json:"name"`
	Path       string `json:"path"`
	IsDir      bool   `json:"isDir"`
	Size       int64  `json:"size"`
	Mode       string `json:"mode"`
	ModifiedMs int64  `json:"modifiedMs"`
}

// ListSFTP lists remote directory entries over SFTP.
func (s *Service) ListSFTP(ctx context.Context, asset db.Asset, remotePath string, user db.User, clientIP string) ([]SFTPEntry, error) {
	if remotePath == "" {
		remotePath = "."
	}
	client, err := s.DialSSH(asset)
	if err != nil {
		return nil, err
	}
	defer client.Close()

	sc, err := sftp.NewClient(client)
	if err != nil {
		return nil, err
	}
	defer sc.Close()

	cleanPath := path.Clean(remotePath)
	infos, err := sc.ReadDir(cleanPath)
	if err != nil {
		return nil, err
	}
	out := make([]SFTPEntry, 0, len(infos))
	for _, info := range infos {
		out = append(out, SFTPEntry{
			Name:       info.Name(),
			Path:       path.Join(cleanPath, info.Name()),
			IsDir:      info.IsDir(),
			Size:       info.Size(),
			Mode:       info.Mode().String(),
			ModifiedMs: info.ModTime().UnixMilli(),
		})
	}
	_ = s.audit.Record(ctx, user.ID, user.Username, asset.ID, asset.EnvTier, "sftp", "list", "low", clientIP, map[string]any{
		"path":  cleanPath,
		"count": len(out),
	})
	return out, nil
}

// DownloadSFTP streams a remote file directly to w without buffering in memory.
func (s *Service) DownloadSFTP(ctx context.Context, asset db.Asset, remotePath string, w http.ResponseWriter, user db.User, clientIP string) error {
	client, err := s.DialSSH(asset)
	if err != nil {
		return err
	}
	defer client.Close()

	sc, err := sftp.NewClient(client)
	if err != nil {
		return err
	}
	defer sc.Close()

	f, err := sc.Open(path.Clean(remotePath))
	if err != nil {
		return err
	}
	defer f.Close()

	info, err := f.Stat()
	if err == nil {
		w.Header().Set("Content-Length", strconv.FormatInt(info.Size(), 10))
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s"`, path.Base(remotePath)))
	n, err := io.Copy(w, f)
	_ = s.audit.Record(ctx, user.ID, user.Username, asset.ID, asset.EnvTier, "sftp", "download", "medium", clientIP, map[string]any{
		"path":  remotePath,
		"bytes": n,
	})
	return err
}

// UploadSFTP streams an incoming reader to a remote SFTP path without buffering in memory.
func (s *Service) UploadSFTP(ctx context.Context, asset db.Asset, remotePath string, r io.Reader, user db.User, clientIP string) (int64, error) {
	client, err := s.DialSSH(asset)
	if err != nil {
		return 0, err
	}
	defer client.Close()

	sc, err := sftp.NewClient(client)
	if err != nil {
		return 0, err
	}
	defer sc.Close()

	clean := path.Clean(remotePath)
	f, err := sc.Create(clean)
	if err != nil {
		return 0, err
	}
	n, copyErr := io.Copy(f, r)
	closeErr := f.Close()
	_ = s.audit.Record(ctx, user.ID, user.Username, asset.ID, asset.EnvTier, "sftp", "upload", "medium", clientIP, map[string]any{
		"path":  clean,
		"bytes": n,
	})
	return n, errors.Join(copyErr, closeErr)
}

// InspectServer runs a ServerOps probe command over SSH and delegates parsing to C++ worker.server_ops_parse.
func (s *Service) InspectServer(ctx context.Context, asset db.Asset, kind string, user db.User, clientIP string) (worker.ServerOpsParseResult, error) {
	cmd, err := serverProbeCommand(kind)
	if err != nil {
		return worker.ServerOpsParseResult{}, err
	}
	client, err := s.DialSSH(asset)
	if err != nil {
		return worker.ServerOpsParseResult{}, err
	}
	defer client.Close()

	sess, err := client.NewSession()
	if err != nil {
		return worker.ServerOpsParseResult{}, err
	}
	defer sess.Close()

	out, err := sess.CombinedOutput(cmd)
	if err != nil && len(out) == 0 {
		return worker.ServerOpsParseResult{}, fmt.Errorf("remote probe %s failed: %w", kind, err)
	}
	// Bound raw probe output to 2 MiB.
	if len(out) > 2*1024*1024 {
		out = out[:2*1024*1024]
	}
	res, err := s.worker.ServerOpsParse(ctx, worker.ServerOpsParseParams{
		Kind:      kind,
		RawOutput: string(out),
	})
	_ = s.audit.Record(ctx, user.ID, user.Username, asset.ID, asset.EnvTier, "server_ops", "inspect_"+kind, "low", clientIP, map[string]any{
		"kind": kind,
	})
	return res, err
}

func serverProbeCommand(kind string) (string, error) {
	switch strings.ToLower(strings.TrimSpace(kind)) {
	case "processes":
		return "ps auxww", nil
	case "systemd":
		return "systemctl list-units --type=service --all --no-pager --no-legend", nil
	case "docker":
		return "docker ps -a --format '{{.ID}}\t{{.Names}}\t{{.Image}}\t{{.Status}}\t{{.Ports}}'", nil
	case "nginx":
		return "nginx -T 2>&1 || cat /etc/nginx/nginx.conf", nil
	case "frp":
		return "cat /etc/frp/frps.toml /etc/frp/frpc.toml /etc/frp/frps.ini 2>/dev/null || true", nil
	case "dns":
		return "cat /etc/resolv.conf; echo '---HOSTS---'; cat /etc/hosts", nil
	case "firewall":
		return "ufw status verbose 2>/dev/null || firewall-cmd --list-all 2>/dev/null || iptables -S 2>/dev/null || true", nil
	case "python":
		return "which python3 python; python3 --version 2>&1; python3 -m pip list --format=columns 2>/dev/null || true", nil
	default:
		return "", fmt.Errorf("unsupported server-ops kind: %s", kind)
	}
}

func parseIntDefault(s string, def int) int {
	if n, err := strconv.Atoi(strings.TrimSpace(s)); err == nil && n > 0 {
		return n
	}
	return def
}
