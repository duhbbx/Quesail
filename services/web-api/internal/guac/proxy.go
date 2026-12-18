// Package guac implements the Apache Guacamole wire protocol codec, guacd handshake,
// and active graphical session registry for browser-based RDP/VNC bastion access.
package guac

import (
	"bufio"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// EncodeInstruction encodes a list of UTF-8 elements as a Guacamole wire instruction.
// Format: <len>.<elem>,<len>.<elem>;
func EncodeInstruction(args ...string) string {
	var b strings.Builder
	for i, a := range args {
		if i > 0 {
			b.WriteByte(',')
		}
		b.WriteString(strconv.Itoa(len(a)))
		b.WriteByte('.')
		b.WriteString(a)
	}
	b.WriteByte(';')
	return b.String()
}

// ReadInstruction reads one complete Guacamole instruction ending with ';'.
func ReadInstruction(r *bufio.Reader) ([]string, error) {
	var args []string
	for {
		lenStr, err := readUntil(r, '.')
		if err != nil {
			return nil, err
		}
		n, err := strconv.Atoi(strings.TrimSpace(lenStr))
		if err != nil || n < 0 || n > 4*1024*1024 {
			return nil, fmt.Errorf("invalid guac element length %q", lenStr)
		}
		buf := make([]byte, n)
		if _, err := io.ReadFull(r, buf); err != nil {
			return nil, err
		}
		args = append(args, string(buf))
		delim, err := r.ReadByte()
		if err != nil {
			return nil, err
		}
		if delim == ';' {
			return args, nil
		}
		if delim != ',' {
			return nil, fmt.Errorf("unexpected guac delimiter %q", delim)
		}
	}
}

func readUntil(r *bufio.Reader, sep byte) (string, error) {
	var b strings.Builder
	for {
		c, err := r.ReadByte()
		if err != nil {
			return "", err
		}
		if c == sep {
			return b.String(), nil
		}
		if b.Len() > 16 {
			return "", fmt.Errorf("guac length prefix overflow")
		}
		b.WriteByte(c)
	}
}

// ConnectParams specifies target protocol and server parameters sent to guacd during handshake.
type ConnectParams struct {
	Protocol string
	Hostname string
	Port     int
	Username string
	Password string
	Domain   string
	Width    int
	Height   int
	DPI      int
}

// DialAndHandshake connects to guacd and completes select -> args -> size/audio/video/image/connect -> ready.
func DialAndHandshake(addr string, p ConnectParams, timeout time.Duration) (net.Conn, *bufio.Reader, string, error) {
	if strings.TrimSpace(addr) == "" {
		addr = "127.0.0.1:4822"
	}
	if timeout <= 0 {
		timeout = 6 * time.Second
	}
	conn, err := net.DialTimeout("tcp", addr, timeout)
	if err != nil {
		return nil, nil, "", fmt.Errorf("连接 guacd (%s) 失败: %w", addr, err)
	}
	_ = conn.SetDeadline(time.Now().Add(timeout))

	proto := strings.ToLower(strings.TrimSpace(p.Protocol))
	if proto != "vnc" {
		proto = "rdp"
	}
	if _, err := io.WriteString(conn, EncodeInstruction("select", proto)); err != nil {
		_ = conn.Close()
		return nil, nil, "", err
	}

	br := bufio.NewReaderSize(conn, 64*1024)
	argInstr, err := ReadInstruction(br)
	if err != nil || len(argInstr) == 0 || argInstr[0] != "args" {
		_ = conn.Close()
		return nil, nil, "", fmt.Errorf("guacd 握手异常，期望 args 指令: %v %w", argInstr, err)
	}

	w := p.Width
	if w <= 0 {
		w = 1280
	}
	h := p.Height
	if h <= 0 {
		h = 800
	}
	dpi := p.DPI
	if dpi <= 0 {
		dpi = 96
	}
	_, _ = io.WriteString(conn, EncodeInstruction("size", strconv.Itoa(w), strconv.Itoa(h), strconv.Itoa(dpi)))
	_, _ = io.WriteString(conn, EncodeInstruction("audio"))
	_, _ = io.WriteString(conn, EncodeInstruction("video"))
	_, _ = io.WriteString(conn, EncodeInstruction("image", "image/png", "image/jpeg"))

	connectArgs := make([]string, len(argInstr))
	connectArgs[0] = "connect"
	for i := 1; i < len(argInstr); i++ {
		paramName := argInstr[i]
		connectArgs[i] = resolveGuacArgValue(paramName, p)
	}
	if _, err := io.WriteString(conn, EncodeInstruction(connectArgs...)); err != nil {
		_ = conn.Close()
		return nil, nil, "", err
	}

	readyInstr, err := ReadInstruction(br)
	if err != nil || len(readyInstr) == 0 || readyInstr[0] != "ready" {
		_ = conn.Close()
		return nil, nil, "", fmt.Errorf("guacd 未返回 ready 指令: %v %w", readyInstr, err)
	}
	_ = conn.SetDeadline(time.Time{})
	connID := ""
	if len(readyInstr) > 1 {
		connID = readyInstr[1]
	}
	return conn, br, connID, nil
}

func resolveGuacArgValue(name string, p ConnectParams) string {
	switch name {
	case "hostname":
		return p.Hostname
	case "port":
		if p.Port > 0 {
			return strconv.Itoa(p.Port)
		}
		if strings.EqualFold(p.Protocol, "vnc") {
			return "5900"
		}
		return "3389"
	case "username":
		return p.Username
	case "password":
		return p.Password
	case "domain":
		return p.Domain
	case "security":
		return "any"
	case "ignore-cert":
		return "true"
	default:
		return ""
	}
}

// ActiveSessionSnapshot is a lock-free serializable view of an active graphical session.
type ActiveSessionSnapshot struct {
	SessionID string `json:"sessionId"`
	AssetID   string `json:"assetId"`
	AssetName string `json:"assetName"`
	Protocol  string `json:"protocol"`
	UserID    string `json:"userId"`
	Username  string `json:"username"`
	StartedMs int64  `json:"startedMs"`
	BytesIn   int64  `json:"bytesIn"`
	BytesOut  int64  `json:"bytesOut"`
}

// ActiveSession tracks a live browser-to-guacd relay session.
type ActiveSession struct {
	SessionID string
	AssetID   string
	AssetName string
	Protocol  string
	UserID    string
	Username  string
	StartedMs int64
	cancel    func()
	bytesIn   atomic.Int64
	bytesOut  atomic.Int64
}

// AddBytesIn increments inbound browser-to-guacd counters.
func (s *ActiveSession) AddBytesIn(n int64) { s.bytesIn.Add(n) }

// AddBytesOut increments outbound guacd-to-browser counters.
func (s *ActiveSession) AddBytesOut(n int64) { s.bytesOut.Add(n) }

// Counts returns current bytes in & out.
func (s *ActiveSession) Counts() (int64, int64) {
	return s.bytesIn.Load(), s.bytesOut.Load()
}

// Registry tracks active graphical sessions on this control plane node.
type Registry struct {
	mu       sync.RWMutex
	sessions map[string]*ActiveSession
}

// NewRegistry initializes a graphical session registry.
func NewRegistry() *Registry {
	return &Registry{sessions: make(map[string]*ActiveSession)}
}

// Register registers a live graphical session.
func (r *Registry) Register(s *ActiveSession) {
	r.mu.Lock()
	r.sessions[s.SessionID] = s
	r.mu.Unlock()
}

// Unregister removes a session from the active registry.
func (r *Registry) Unregister(id string) {
	r.mu.Lock()
	delete(r.sessions, id)
	r.mu.Unlock()
}

// Terminate forcefully cancels an active graphical session.
func (r *Registry) Terminate(id string) bool {
	r.mu.RLock()
	s, ok := r.sessions[id]
	r.mu.RUnlock()
	if !ok {
		return false
	}
	if s.cancel != nil {
		s.cancel()
	}
	return true
}

// SetCancel sets the cancellation callback used by Terminate.
func (s *ActiveSession) SetCancel(fn func()) { s.cancel = fn }

// List returns snapshots of all currently active graphical sessions.
func (r *Registry) List() []ActiveSessionSnapshot {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]ActiveSessionSnapshot, 0, len(r.sessions))
	for _, s := range r.sessions {
		out = append(out, ActiveSessionSnapshot{
			SessionID: s.SessionID,
			AssetID:   s.AssetID,
			AssetName: s.AssetName,
			Protocol:  s.Protocol,
			UserID:    s.UserID,
			Username:  s.Username,
			StartedMs: s.StartedMs,
			BytesIn:   s.bytesIn.Load(),
			BytesOut:  s.bytesOut.Load(),
		})
	}
	return out
}
