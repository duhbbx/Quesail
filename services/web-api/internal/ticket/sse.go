package ticket

import (
	"encoding/json"
	"sync"
)

// ProgressEvent is streamed over SSE to clients watching /api/v1/tickets/{ticketId}/events.
type ProgressEvent struct {
	Event string          `json:"event"` // statement_start | statement_done | completed | failed
	Data  json.RawMessage `json:"data"`
}

// SSEBroker manages live per-ticket execution event subscribers and recent history replay.
type SSEBroker struct {
	mu        sync.RWMutex
	subs      map[string]map[chan ProgressEvent]struct{}
	history   map[string][]ProgressEvent
	onPublish func(ticketID, eventName string, data json.RawMessage)
}

// SetOnPublish registers an optional hook invoked whenever an event is published.
func (b *SSEBroker) SetOnPublish(fn func(ticketID, eventName string, data json.RawMessage)) {
	b.mu.Lock()
	b.onPublish = fn
	b.mu.Unlock()
}

// NewSSEBroker constructs an SSEBroker.
func NewSSEBroker() *SSEBroker {
	return &SSEBroker{
		subs:    make(map[string]map[chan ProgressEvent]struct{}),
		history: make(map[string][]ProgressEvent),
	}
}

// Publish emits an event to all subscribers watching ticketID and buffers up to 200 events for replay.
func (b *SSEBroker) Publish(ticketID, eventName string, payload any) {
	raw, _ := json.Marshal(payload)
	ev := ProgressEvent{Event: eventName, Data: raw}

	b.mu.Lock()
	hist := b.history[ticketID]
	if len(hist) < 200 {
		b.history[ticketID] = append(hist, ev)
	}
	for ch := range b.subs[ticketID] {
		select {
		case ch <- ev:
		default:
		}
	}
	hook := b.onPublish
	b.mu.Unlock()
	if hook != nil {
		hook(ticketID, eventName, raw)
	}
}

// Subscribe registers a listener channel and returns buffered historical events + an unsubscribe func.
func (b *SSEBroker) Subscribe(ticketID string) ([]ProgressEvent, <-chan ProgressEvent, func()) {
	ch := make(chan ProgressEvent, 64)
	b.mu.Lock()
	if b.subs[ticketID] == nil {
		b.subs[ticketID] = make(map[chan ProgressEvent]struct{})
	}
	b.subs[ticketID][ch] = struct{}{}
	hist := append([]ProgressEvent(nil), b.history[ticketID]...)
	b.mu.Unlock()

	unsub := func() {
		b.mu.Lock()
		if m := b.subs[ticketID]; m != nil {
			delete(m, ch)
			if len(m) == 0 {
				delete(b.subs, ticketID)
			}
		}
		b.mu.Unlock()
		close(ch)
	}
	return hist, ch, unsub
}
