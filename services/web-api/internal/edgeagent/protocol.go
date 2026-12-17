// Package edgeagent implements Quesail's intranet reverse WebSocket tunnel hub,
// standalone agent client, and multiplexed net.Conn / TCP probing primitives.
package edgeagent

import (
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"net"
	"sync"
	"time"
)

// ControlMsg defines JSON TextMessage control frames exchanged over the Edge Agent WebSocket.
type ControlMsg struct {
	Type          string `json:"type"` // open | open_ok | open_err | close | hb | hb_ack
	StreamID      string `json:"streamId,omitempty"`
	TargetHost    string `json:"targetHost,omitempty"`
	TargetPort    int    `json:"targetPort,omitempty"`
	Error         string `json:"error,omitempty"`
	AgentVer      string `json:"agentVer,omitempty"`
	HostName      string `json:"hostName,omitempty"`
	ActiveTunnels int    `json:"activeTunnels,omitempty"`
}

// HashToken computes the lowercase SHA-256 hex digest used to store and verify tokens safely.
func HashToken(raw string) string {
	sum := sha256.Sum256([]byte(raw))
	return hex.EncodeToString(sum[:])
}

// GenerateRandomToken generates a cryptographically random token with the given prefix.
func GenerateRandomToken(prefix string) (string, error) {
	buf := make([]byte, 24)
	if _, err := rand.Read(buf); err != nil {
		return "", err
	}
	return prefix + hex.EncodeToString(buf), nil
}

// encodeDataFrame encodes [2-byte big-endian idLen][streamID][payload].
func encodeDataFrame(streamID string, payload []byte) []byte {
	idBytes := []byte(streamID)
	out := make([]byte, 2+len(idBytes)+len(payload))
	binary.BigEndian.PutUint16(out[:2], uint16(len(idBytes)))
	copy(out[2:2+len(idBytes)], idBytes)
	copy(out[2+len(idBytes):], payload)
	return out
}

func decodeDataFrame(frame []byte) (string, []byte, error) {
	if len(frame) < 2 {
		return "", nil, errors.New("short data frame")
	}
	idLen := int(binary.BigEndian.Uint16(frame[:2]))
	if idLen <= 0 || len(frame) < 2+idLen {
		return "", nil, errors.New("invalid stream id length in data frame")
	}
	return string(frame[2 : 2+idLen]), frame[2+idLen:], nil
}

// tunnelAddr implements net.Addr for a multiplexed reverse-tunnel connection.
type tunnelAddr string

func (a tunnelAddr) Network() string { return "edge-tunnel" }
func (a tunnelAddr) String() string  { return string(a) }

// tunnelConn adapts a multiplexed WebSocket stream to a full non-blocking net.Conn.
type tunnelConn struct {
	streamID string
	remote   string
	writeFn  func(data []byte) error
	closeFn  func()

	mu           sync.Mutex
	buf          bytes.Buffer
	notifyCh     chan struct{}
	closed       bool
	eof          bool
	readDeadline time.Time
}

func newTunnelConn(streamID, remote string, writeFn func(data []byte) error, closeFn func()) *tunnelConn {
	return &tunnelConn{
		streamID: streamID,
		remote:   remote,
		writeFn:  writeFn,
		closeFn:  closeFn,
		notifyCh: make(chan struct{}, 1),
	}
}

func (c *tunnelConn) signal() {
	select {
	case c.notifyCh <- struct{}{}:
	default:
	}
}

func (c *tunnelConn) pushIncoming(p []byte) {
	if len(p) == 0 {
		return
	}
	c.mu.Lock()
	if !c.closed && !c.eof {
		_, _ = c.buf.Write(p)
	}
	c.mu.Unlock()
	c.signal()
}

func (c *tunnelConn) markRemoteEOF() {
	c.mu.Lock()
	c.eof = true
	c.mu.Unlock()
	c.signal()
}

func (c *tunnelConn) Read(p []byte) (int, error) {
	for {
		c.mu.Lock()
		if c.buf.Len() > 0 {
			n, err := c.buf.Read(p)
			c.mu.Unlock()
			return n, err
		}
		if c.closed || c.eof {
			c.mu.Unlock()
			return 0, io.EOF
		}
		dl := c.readDeadline
		c.mu.Unlock()

		if !dl.IsZero() {
			rem := time.Until(dl)
			if rem <= 0 {
				return 0, osTimeoutError{}
			}
			timer := time.NewTimer(rem)
			select {
			case <-c.notifyCh:
				timer.Stop()
			case <-timer.C:
				return 0, osTimeoutError{}
			}
		} else {
			<-c.notifyCh
		}
	}
}

func (c *tunnelConn) Write(p []byte) (int, error) {
	c.mu.Lock()
	closed := c.closed || c.eof
	c.mu.Unlock()
	if closed {
		return 0, net.ErrClosed
	}
	const maxChunk = 32 * 1024
	total := 0
	for len(p) > 0 {
		chunk := p
		if len(chunk) > maxChunk {
			chunk = chunk[:maxChunk]
		}
		if err := c.writeFn(chunk); err != nil {
			return total, err
		}
		total += len(chunk)
		p = p[len(chunk):]
	}
	return total, nil
}

func (c *tunnelConn) Close() error {
	c.mu.Lock()
	already := c.closed
	c.closed = true
	c.mu.Unlock()
	c.signal()
	if !already && c.closeFn != nil {
		c.closeFn()
	}
	return nil
}

func (c *tunnelConn) LocalAddr() net.Addr  { return tunnelAddr("quesail-hub") }
func (c *tunnelConn) RemoteAddr() net.Addr { return tunnelAddr(c.remote) }

func (c *tunnelConn) SetDeadline(t time.Time) error {
	return c.SetReadDeadline(t)
}

func (c *tunnelConn) SetReadDeadline(t time.Time) error {
	c.mu.Lock()
	c.readDeadline = t
	c.mu.Unlock()
	c.signal()
	return nil
}

func (c *tunnelConn) SetWriteDeadline(_ time.Time) error { return nil }

type osTimeoutError struct{}

func (osTimeoutError) Error() string   { return "i/o timeout" }
func (osTimeoutError) Timeout() bool   { return true }
func (osTimeoutError) Temporary() bool { return true }
