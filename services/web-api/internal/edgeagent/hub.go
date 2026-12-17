package edgeagent

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/events"
)

type agentConnSession struct {
	agent db.EdgeAgent
	ws    *websocket.Conn

	writeMu sync.Mutex
	mu      sync.Mutex
	closed  bool
	streams map[string]*tunnelConn
	pending map[string]chan error
}

func (s *agentConnSession) sendControl(msg ControlMsg) error {
	raw, err := json.Marshal(msg)
	if err != nil {
		return err
	}
	s.writeMu.Lock()
	defer s.writeMu.Unlock()
	_ = s.ws.SetWriteDeadline(time.Now().Add(10 * time.Second))
	return s.ws.WriteMessage(websocket.TextMessage, raw)
}

func (s *agentConnSession) sendBinaryData(streamID string, payload []byte) error {
	frame := encodeDataFrame(streamID, payload)
	s.writeMu.Lock()
	defer s.writeMu.Unlock()
	_ = s.ws.SetWriteDeadline(time.Now().Add(10 * time.Second))
	return s.ws.WriteMessage(websocket.BinaryMessage, frame)
}

func (s *agentConnSession) activeTunnelCount() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.streams)
}

func (s *agentConnSession) closeAll() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.closed = true
	for id, ch := range s.pending {
		select {
		case ch <- errors.New("edge agent disconnected"):
		default:
		}
		delete(s.pending, id)
	}
	for id, tc := range s.streams {
		tc.markRemoteEOF()
		delete(s.streams, id)
	}
	s.mu.Unlock()
	_ = s.ws.Close()
}

// Hub maintains live reverse WebSocket sessions from Edge Agents organized by Network Zone.
type Hub struct {
	store  *db.Store
	events *events.Hub

	mu       sync.RWMutex
	byAgent  map[string]*agentConnSession
	byZone   map[string][]*agentConnSession
	roundIdx uint64
}

// NewHub constructs an Edge Agent reverse-tunnel Hub.
func NewHub(store *db.Store, eventsHub *events.Hub) *Hub {
	return &Hub{
		store:   store,
		events:  eventsHub,
		byAgent: make(map[string]*agentConnSession),
		byZone:  make(map[string][]*agentConnSession),
	}
}

// ServeAgent registers and runs one authenticated Edge Agent WebSocket connection until disconnect.
func (h *Hub) ServeAgent(ctx context.Context, agent db.EdgeAgent, ws *websocket.Conn, remoteIP string) {
	sess := &agentConnSession{
		agent:   agent,
		ws:      ws,
		streams: make(map[string]*tunnelConn),
		pending: make(map[string]chan error),
	}

	h.register(sess)
	now := time.Now().UnixMilli()
	if h.store != nil {
		_ = h.store.UpdateEdgeAgentHeartbeat(context.Background(), agent.ID, "online", agent.AgentVer, agent.HostName, remoteIP, 0, now)
	}
	h.broadcastAgentEvent("edge_agent.online", agent.ID, agent.ZoneID)

	defer func() {
		sess.closeAll()
		h.unregister(sess)
		if h.store != nil {
			_, _ = h.store.UpdateEdgeAgentState(context.Background(), agent.ID, "offline")
		}
		h.broadcastAgentEvent("edge_agent.offline", agent.ID, agent.ZoneID)
	}()

	_ = ws.SetReadDeadline(time.Now().Add(90 * time.Second))
	for {
		select {
		case <-ctx.Done():
			return
		default:
		}
		msgType, data, err := ws.ReadMessage()
		if err != nil {
			return
		}
		_ = ws.SetReadDeadline(time.Now().Add(90 * time.Second))

		switch msgType {
		case websocket.TextMessage:
			var ctrl ControlMsg
			if json.Unmarshal(data, &ctrl) != nil {
				continue
			}
			switch ctrl.Type {
			case "hb":
				_ = sess.sendControl(ControlMsg{Type: "hb_ack"})
				if h.store != nil {
					_ = h.store.UpdateEdgeAgentHeartbeat(context.Background(), agent.ID, "online", ctrl.AgentVer, ctrl.HostName, remoteIP, sess.activeTunnelCount(), time.Now().UnixMilli())
				}
			case "open_ok":
				sess.mu.Lock()
				ch := sess.pending[ctrl.StreamID]
				delete(sess.pending, ctrl.StreamID)
				sess.mu.Unlock()
				if ch != nil {
					ch <- nil
				}
			case "open_err":
				sess.mu.Lock()
				ch := sess.pending[ctrl.StreamID]
				delete(sess.pending, ctrl.StreamID)
				sess.mu.Unlock()
				if ch != nil {
					msg := strings.TrimSpace(ctrl.Error)
					if msg == "" {
						msg = "edge agent failed to dial target"
					}
					ch <- errors.New(msg)
				}
			case "close":
				sess.mu.Lock()
				tc := sess.streams[ctrl.StreamID]
				delete(sess.streams, ctrl.StreamID)
				sess.mu.Unlock()
				if tc != nil {
					tc.markRemoteEOF()
				}
			}
		case websocket.BinaryMessage:
			streamID, payload, err := decodeDataFrame(data)
			if err != nil {
				continue
			}
			sess.mu.Lock()
			tc := sess.streams[streamID]
			sess.mu.Unlock()
			if tc != nil {
				tc.pushIncoming(payload)
			}
		}
	}
}

func (h *Hub) register(sess *agentConnSession) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if prev, ok := h.byAgent[sess.agent.ID]; ok {
		prev.closeAll()
		h.removeFromZoneLocked(prev)
	}
	h.byAgent[sess.agent.ID] = sess
	h.byZone[sess.agent.ZoneID] = append(h.byZone[sess.agent.ZoneID], sess)
}

func (h *Hub) unregister(sess *agentConnSession) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if cur, ok := h.byAgent[sess.agent.ID]; ok && cur == sess {
		delete(h.byAgent, sess.agent.ID)
	}
	h.removeFromZoneLocked(sess)
}

func (h *Hub) removeFromZoneLocked(sess *agentConnSession) {
	list := h.byZone[sess.agent.ZoneID]
	if len(list) == 0 {
		return
	}
	filtered := make([]*agentConnSession, 0, len(list))
	for _, s := range list {
		if s != sess {
			filtered = append(filtered, s)
		}
	}
	if len(filtered) == 0 {
		delete(h.byZone, sess.agent.ZoneID)
	} else {
		h.byZone[sess.agent.ZoneID] = filtered
	}
}

func (h *Hub) broadcastAgentEvent(evType, agentID, zoneID string) {
	if h.events != nil {
		h.events.Broadcast(evType, map[string]any{
			"agentId": agentID,
			"zoneId":  zoneID,
		})
	}
}

// DisconnectAgent closes an active agent WebSocket connection by ID.
func (h *Hub) DisconnectAgent(agentID string) {
	h.mu.RLock()
	sess := h.byAgent[agentID]
	h.mu.RUnlock()
	if sess != nil {
		sess.closeAll()
	}
}

// LiveAgentSnapshot describes real-time hub state for an online Edge Agent.
type LiveAgentSnapshot struct {
	Online        bool `json:"online"`
	ActiveTunnels int  `json:"activeTunnels"`
}

// SnapshotByAgent returns online status and active tunnel counts keyed by agent ID.
func (h *Hub) SnapshotByAgent() map[string]LiveAgentSnapshot {
	h.mu.RLock()
	defer h.mu.RUnlock()
	out := make(map[string]LiveAgentSnapshot, len(h.byAgent))
	for id, s := range h.byAgent {
		out[id] = LiveAgentSnapshot{
			Online:        true,
			ActiveTunnels: s.activeTunnelCount(),
		}
	}
	return out
}

func (h *Hub) pickSession(zoneID string) (*agentConnSession, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	list := h.byZone[zoneID]
	if len(list) == 0 {
		return nil, fmt.Errorf("网络区域 %q 当前没有在线的 Edge Agent", zoneID)
	}
	h.roundIdx++
	return list[int(h.roundIdx)%len(list)], nil
}

// DialAgent dials targetHost:targetPort through one specific Edge Agent ID.
func (h *Hub) DialAgent(ctx context.Context, agentID, targetHost string, targetPort int) (net.Conn, error) {
	h.mu.RLock()
	sess := h.byAgent[agentID]
	h.mu.RUnlock()
	if sess == nil {
		return nil, fmt.Errorf("Edge Agent %s 当前不在线", agentID)
	}
	return h.dialThroughSession(ctx, sess, targetHost, targetPort)
}

// DialZone dials targetHost:targetPort through an online Edge Agent assigned to zoneID.
func (h *Hub) DialZone(ctx context.Context, zoneID, targetHost string, targetPort int) (net.Conn, error) {
	sess, err := h.pickSession(zoneID)
	if err != nil {
		return nil, err
	}
	return h.dialThroughSession(ctx, sess, targetHost, targetPort)
}

func (h *Hub) dialThroughSession(ctx context.Context, sess *agentConnSession, targetHost string, targetPort int) (net.Conn, error) {
	streamID := db.NewUUIDv7()
	remoteAddr := net.JoinHostPort(targetHost, strconv.Itoa(targetPort))

	readyCh := make(chan error, 1)
	tc := newTunnelConn(
		streamID,
		remoteAddr,
		func(data []byte) error {
			return sess.sendBinaryData(streamID, data)
		},
		func() {
			sess.mu.Lock()
			delete(sess.streams, streamID)
			sess.mu.Unlock()
			_ = sess.sendControl(ControlMsg{Type: "close", StreamID: streamID})
		},
	)

	sess.mu.Lock()
	if sess.closed {
		sess.mu.Unlock()
		return nil, errors.New("edge agent session closed")
	}
	sess.pending[streamID] = readyCh
	sess.streams[streamID] = tc
	sess.mu.Unlock()

	if err := sess.sendControl(ControlMsg{
		Type:       "open",
		StreamID:   streamID,
		TargetHost: targetHost,
		TargetPort: targetPort,
	}); err != nil {
		sess.mu.Lock()
		delete(sess.pending, streamID)
		delete(sess.streams, streamID)
		sess.mu.Unlock()
		return nil, err
	}

	dialCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()

	select {
	case err := <-readyCh:
		if err != nil {
			sess.mu.Lock()
			delete(sess.streams, streamID)
			sess.mu.Unlock()
			return nil, err
		}
		return tc, nil
	case <-dialCtx.Done():
		sess.mu.Lock()
		delete(sess.pending, streamID)
		delete(sess.streams, streamID)
		sess.mu.Unlock()
		_ = sess.sendControl(ControlMsg{Type: "close", StreamID: streamID})
		return nil, fmt.Errorf("通过 Edge Agent 连接 %s 超时", remoteAddr)
	}
}

// ProbeZone tests TCP reachability to an intranet host:port via the zone's online Edge Agent.
func (h *Hub) ProbeZone(ctx context.Context, zoneID, host string, port int) (bool, int64, string) {
	t0 := time.Now()
	conn, err := h.DialZone(ctx, zoneID, host, port)
	lat := time.Since(t0).Milliseconds()
	if err != nil {
		return false, lat, err.Error()
	}
	_ = conn.Close()
	return true, lat, ""
}

// ProbeAgent tests TCP reachability via one specific Edge Agent.
func (h *Hub) ProbeAgent(ctx context.Context, agentID, host string, port int) (bool, int64, string) {
	t0 := time.Now()
	conn, err := h.DialAgent(ctx, agentID, host, port)
	lat := time.Since(t0).Milliseconds()
	if err != nil {
		return false, lat, err.Error()
	}
	_ = conn.Close()
	return true, lat, ""
}
