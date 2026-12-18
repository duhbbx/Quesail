package events

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// RedisBusStats summarizes the runtime status of the Redis cross-replica PubSub bus.
type RedisBusStats struct {
	Enabled        bool   `json:"enabled"`
	Connected      bool   `json:"connected"`
	Addr           string `json:"addr,omitempty"`
	Channel        string `json:"channel,omitempty"`
	PublishedTotal uint64 `json:"publishedTotal"`
	ReceivedTotal  uint64 `json:"receivedTotal"`
	ErrorsTotal    uint64 `json:"errorsTotal"`
	LastError      string `json:"lastError,omitempty"`
}

type busEnvelope struct {
	SourceNode string          `json:"sourceNode"`
	UserID     string          `json:"userId,omitempty"`
	EventType  string          `json:"eventType"`
	Payload    json.RawMessage `json:"payload,omitempty"`
}

// RedisBus implements cross-replica SSE fan-out over pure-Go RESP2 Redis Pub/Sub without external drivers.
type RedisBus struct {
	addr     string
	password string
	channel  string
	nodeID   string
	hub      *Hub

	outCh     chan busEnvelope
	stopCh    chan struct{}
	doneCh    chan struct{}
	closeOnce sync.Once

	mu        sync.RWMutex
	lastError string
	subConn   net.Conn

	connected      atomic.Bool
	publishedTotal atomic.Uint64
	receivedTotal  atomic.Uint64
	errorsTotal    atomic.Uint64
}

// NewRedisBus creates and starts a Redis PubSub bridge attached to hub.
func NewRedisBus(addr, password, channel, nodeID string, hub *Hub) *RedisBus {
	if strings.TrimSpace(channel) == "" {
		channel = "quesail:events"
	}
	rb := &RedisBus{
		addr:     strings.TrimSpace(addr),
		password: password,
		channel:  strings.TrimSpace(channel),
		nodeID:   nodeID,
		hub:      hub,
		outCh:    make(chan busEnvelope, 512),
		stopCh:   make(chan struct{}),
		doneCh:   make(chan struct{}),
	}
	if hub != nil {
		hub.AttachBus(rb)
	}
	go rb.runSubscriberLoop()
	go rb.runPublisherLoop()
	return rb
}

// Publish enqueues a cross-replica envelope without blocking SSE/HTTP handlers.
func (rb *RedisBus) Publish(userID, eventType string, payload any) {
	if rb == nil || eventType == "" {
		return
	}
	select {
	case <-rb.stopCh:
		return
	default:
	}
	var raw json.RawMessage
	if payload != nil {
		if b, err := json.Marshal(payload); err == nil {
			raw = b
		}
	}
	env := busEnvelope{
		SourceNode: rb.nodeID,
		UserID:     userID,
		EventType:  eventType,
		Payload:    raw,
	}
	select {
	case rb.outCh <- env:
	default:
		rb.errorsTotal.Add(1)
	}
}

// Stats returns a thread-safe snapshot of Redis bus health and throughput counters.
func (rb *RedisBus) Stats() RedisBusStats {
	if rb == nil {
		return RedisBusStats{Enabled: false}
	}
	rb.mu.RLock()
	lastErr := rb.lastError
	rb.mu.RUnlock()
	return RedisBusStats{
		Enabled:        true,
		Connected:      rb.connected.Load(),
		Addr:           rb.addr,
		Channel:        rb.channel,
		PublishedTotal: rb.publishedTotal.Load(),
		ReceivedTotal:  rb.receivedTotal.Load(),
		ErrorsTotal:    rb.errorsTotal.Load(),
		LastError:      lastErr,
	}
}

// Close shuts down subscriber and publisher loops.
func (rb *RedisBus) Close() {
	if rb == nil {
		return
	}
	rb.closeOnce.Do(func() {
		close(rb.stopCh)
		rb.mu.Lock()
		if rb.subConn != nil {
			_ = rb.subConn.Close()
		}
		rb.mu.Unlock()
		select {
		case <-rb.doneCh:
		case <-time.After(2 * time.Second):
		}
	})
}

func (rb *RedisBus) setErr(err error) {
	if err == nil {
		return
	}
	rb.errorsTotal.Add(1)
	rb.mu.Lock()
	rb.lastError = err.Error()
	rb.mu.Unlock()
}

func (rb *RedisBus) dialAndAuth(ctx context.Context) (net.Conn, *bufio.Reader, error) {
	dl := net.Dialer{Timeout: 3 * time.Second}
	conn, err := dl.DialContext(ctx, "tcp", rb.addr)
	if err != nil {
		return nil, nil, err
	}
	r := bufio.NewReader(conn)
	if rb.password != "" {
		if err := writeRESP(conn, "AUTH", rb.password); err != nil {
			_ = conn.Close()
			return nil, nil, err
		}
		if _, err := readRESPValue(r); err != nil {
			_ = conn.Close()
			return nil, nil, err
		}
	}
	return conn, r, nil
}

func (rb *RedisBus) runPublisherLoop() {
	var conn net.Conn
	var r *bufio.Reader
	defer func() {
		if conn != nil {
			_ = conn.Close()
		}
	}()
	for {
		select {
		case <-rb.stopCh:
			return
		case env := <-rb.outCh:
			body, err := json.Marshal(env)
			if err != nil {
				rb.setErr(err)
				continue
			}
			for attempt := 0; attempt < 2; attempt++ {
				if conn == nil {
					ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
					conn, r, err = rb.dialAndAuth(ctx)
					cancel()
					if err != nil {
						rb.setErr(err)
						conn = nil
						continue
					}
				}
				_ = conn.SetWriteDeadline(time.Now().Add(2 * time.Second))
				if err = writeRESP(conn, "PUBLISH", rb.channel, string(body)); err == nil {
					_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
					_, err = readRESPValue(r)
				}
				if err != nil {
					_ = conn.Close()
					conn = nil
					r = nil
					rb.setErr(err)
					continue
				}
				rb.publishedTotal.Add(1)
				break
			}
		}
	}
}

func (rb *RedisBus) runSubscriberLoop() {
	defer close(rb.doneCh)
	for {
		select {
		case <-rb.stopCh:
			return
		default:
		}
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		conn, r, err := rb.dialAndAuth(ctx)
		cancel()
		if err != nil {
			rb.connected.Store(false)
			rb.setErr(err)
			select {
			case <-rb.stopCh:
				return
			case <-time.After(2 * time.Second):
				continue
			}
		}

		rb.mu.Lock()
		rb.subConn = conn
		rb.mu.Unlock()

		if err := writeRESP(conn, "SUBSCRIBE", rb.channel); err != nil {
			rb.connected.Store(false)
			rb.setErr(err)
			_ = conn.Close()
			continue
		}
		rb.connected.Store(true)
		rb.mu.Lock()
		rb.lastError = ""
		rb.mu.Unlock()

		for {
			select {
			case <-rb.stopCh:
				_ = conn.Close()
				return
			default:
			}
			_ = conn.SetReadDeadline(time.Now().Add(30 * time.Second))
			val, rErr := readRESPValue(r)
			if rErr != nil {
				var ne net.Error
				if errors.As(rErr, &ne) && ne.Timeout() {
					continue
				}
				rb.connected.Store(false)
				rb.setErr(rErr)
				_ = conn.Close()
				break
			}
			arr, ok := val.([]string)
			if !ok || len(arr) < 3 || !strings.EqualFold(arr[0], "message") {
				continue
			}
			var env busEnvelope
			if json.Unmarshal([]byte(arr[2]), &env) != nil || env.EventType == "" {
				continue
			}
			// Ignore events emitted by this very node because Hub already dispatched them locally.
			if env.SourceNode == rb.nodeID {
				continue
			}
			rb.receivedTotal.Add(1)
			var payloadVal any
			if len(env.Payload) > 0 {
				var dec any
				if json.Unmarshal(env.Payload, &dec) == nil {
					payloadVal = dec
				}
			}
			if rb.hub != nil {
				if env.UserID != "" {
					rb.hub.PublishLocalToUser(env.UserID, env.EventType, payloadVal)
				} else {
					rb.hub.BroadcastLocal(env.EventType, payloadVal)
				}
			}
		}
	}
}

func writeRESP(w io.Writer, args ...string) error {
	var b strings.Builder
	fmt.Fprintf(&b, "*%d\r\n", len(args))
	for _, a := range args {
		fmt.Fprintf(&b, "$%d\r\n%s\r\n", len(a), a)
	}
	_, err := w.Write([]byte(b.String()))
	return err
}

func readRESPValue(r *bufio.Reader) (any, error) {
	line, err := r.ReadString('\n')
	if err != nil {
		return nil, err
	}
	line = strings.TrimRight(line, "\r\n")
	if len(line) == 0 {
		return nil, errors.New("empty RESP line")
	}
	switch line[0] {
	case '+', ':':
		return line[1:], nil
	case '-':
		return nil, errors.New(line[1:])
	case '$':
		n, err := strconv.Atoi(line[1:])
		if err != nil || n < 0 {
			return "", err
		}
		buf := make([]byte, n+2)
		if _, err := io.ReadFull(r, buf); err != nil {
			return nil, err
		}
		return string(buf[:n]), nil
	case '*':
		cnt, err := strconv.Atoi(line[1:])
		if err != nil || cnt < 0 {
			return nil, err
		}
		arr := make([]string, 0, cnt)
		for i := 0; i < cnt; i++ {
			v, err := readRESPValue(r)
			if err != nil {
				return nil, err
			}
			arr = append(arr, fmt.Sprintf("%v", v))
		}
		return arr, nil
	default:
		return line, nil
	}
}
