// Package events implements an in-process per-user and broadcast PubSub hub
// powering Quesail's unified /api/v1/events/stream SSE channel.
package events

import (
	"fmt"
	"sync"
	"sync/atomic"
	"time"
)

// Event represents a typed server-push notification delivered over SSE.
type Event struct {
	ID          string `json:"id"`
	Type        string `json:"type"`
	TimestampMs int64  `json:"ts"`
	Payload     any    `json:"payload,omitempty"`
}

type subscriber struct {
	userID       string
	isSuperAdmin bool
	ch           chan Event
}

// ExternalBus distributes SSE events across multiple quesail-web replicas (e.g., via Redis PubSub).
type ExternalBus interface {
	Publish(userID, eventType string, payload any)
}

// Hub manages active SSE subscribers keyed by authenticated user ID.
type Hub struct {
	mu   sync.RWMutex
	subs map[uint64]*subscriber
	seq  atomic.Uint64
	bus  ExternalBus
}

// AttachBus attaches an optional cross-replica event bus onto this Hub.
func (h *Hub) AttachBus(bus ExternalBus) {
	if h == nil {
		return
	}
	h.mu.Lock()
	h.bus = bus
	h.mu.Unlock()
}

// NewHub constructs an empty EventHub.
func NewHub() *Hub {
	return &Hub{
		subs: make(map[uint64]*subscriber),
	}
}

// SubscriberCount returns the number of active SSE subscribers connected to this node.
func (h *Hub) SubscriberCount() int {
	if h == nil {
		return 0
	}
	h.mu.RLock()
	n := len(h.subs)
	h.mu.RUnlock()
	return n
}

// Subscribe registers a listener for userID and returns a buffered channel plus an unsubscribe func.
func (h *Hub) Subscribe(userID string, isSuperAdmin bool) (<-chan Event, func()) {
	subID := h.seq.Add(1)
	sub := &subscriber{
		userID:       userID,
		isSuperAdmin: isSuperAdmin,
		ch:           make(chan Event, 64),
	}
	h.mu.Lock()
	h.subs[subID] = sub
	h.mu.Unlock()

	var once sync.Once
	cancel := func() {
		once.Do(func() {
			h.mu.Lock()
			delete(h.subs, subID)
			h.mu.Unlock()
		})
	}
	return sub.ch, cancel
}

func (h *Hub) nextEvent(eventType string, payload any) Event {
	now := time.Now().UnixMilli()
	id := h.seq.Add(1)
	return Event{
		ID:          fmt.Sprintf("%d-%d", now, id),
		Type:        eventType,
		TimestampMs: now,
		Payload:     payload,
	}
}

func trySend(ch chan Event, ev Event) {
	select {
	case ch <- ev:
	default:
		// Drop oldest unread event to keep channel responsive without blocking publishers.
		select {
		case <-ch:
		default:
		}
		select {
		case ch <- ev:
		default:
		}
	}
}

// PublishToUser delivers an event to every active SSE stream belonging to userID (and forwards to external bus if attached).
func (h *Hub) PublishToUser(userID, eventType string, payload any) {
	h.PublishLocalToUser(userID, eventType, payload)
	if h == nil || userID == "" || eventType == "" {
		return
	}
	h.mu.RLock()
	bus := h.bus
	h.mu.RUnlock()
	if bus != nil {
		bus.Publish(userID, eventType, payload)
	}
}

// PublishLocalToUser delivers an event only to in-process subscribers for userID.
func (h *Hub) PublishLocalToUser(userID, eventType string, payload any) {
	if h == nil || userID == "" || eventType == "" {
		return
	}
	ev := h.nextEvent(eventType, payload)
	h.mu.RLock()
	defer h.mu.RUnlock()
	for _, sub := range h.subs {
		if sub.userID == userID {
			trySend(sub.ch, ev)
		}
	}
}

// Broadcast delivers an event to all active SSE subscribers (and forwards to external bus if attached).
func (h *Hub) Broadcast(eventType string, payload any) {
	h.BroadcastLocal(eventType, payload)
	if h == nil || eventType == "" {
		return
	}
	h.mu.RLock()
	bus := h.bus
	h.mu.RUnlock()
	if bus != nil {
		bus.Publish("", eventType, payload)
	}
}

// BroadcastLocal delivers an event only to local in-process subscribers.
func (h *Hub) BroadcastLocal(eventType string, payload any) {
	if h == nil || eventType == "" {
		return
	}
	ev := h.nextEvent(eventType, payload)
	h.mu.RLock()
	defer h.mu.RUnlock()
	for _, sub := range h.subs {
		trySend(sub.ch, ev)
	}
}

// ConnectedUser returns the deduplicated connected users and whether any subscriber is superadmin.
type ConnectedUser struct {
	UserID       string
	IsSuperAdmin bool
}

// ConnectedUsers returns all currently subscribed distinct users.
func (h *Hub) ConnectedUsers() []ConnectedUser {
	h.mu.RLock()
	defer h.mu.RUnlock()
	seen := make(map[string]int, len(h.subs))
	out := make([]ConnectedUser, 0, len(h.subs))
	for _, sub := range h.subs {
		if sub.userID == "" {
			continue
		}
		if idx, exists := seen[sub.userID]; exists {
			if sub.isSuperAdmin {
				out[idx].IsSuperAdmin = true
			}
			continue
		}
		seen[sub.userID] = len(out)
		out = append(out, ConnectedUser{
			UserID:       sub.userID,
			IsSuperAdmin: sub.isSuperAdmin,
		})
	}
	return out
}
