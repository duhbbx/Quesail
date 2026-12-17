package auth

import (
	"crypto/rand"
	"encoding/hex"
	"sync"
	"time"
)

const defaultWSTicketTTL = 15 * time.Second

type wsTicketEntry struct {
	userID    string
	expiresAt time.Time
}

// WSTicketStore manages short-lived single-use tickets for authenticating WebSocket handshakes
// without placing long-lived JWT access tokens in query URLs.
type WSTicketStore struct {
	mu      sync.Mutex
	ttl     time.Duration
	entries map[string]wsTicketEntry
}

// NewWSTicketStore constructs a WSTicketStore with a 15-second default ticket lifetime.
func NewWSTicketStore() *WSTicketStore {
	return &WSTicketStore{
		ttl:     defaultWSTicketTTL,
		entries: make(map[string]wsTicketEntry),
	}
}

// Issue creates and stores a single-use cryptographic ticket bound to userID.
func (s *WSTicketStore) Issue(userID string) (string, error) {
	if userID == "" {
		return "", ErrInvalidToken
	}
	var raw [24]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	ticket := hex.EncodeToString(raw[:])
	now := time.Now()

	s.mu.Lock()
	for k, v := range s.entries {
		if now.After(v.expiresAt) {
			delete(s.entries, k)
		}
	}
	s.entries[ticket] = wsTicketEntry{
		userID:    userID,
		expiresAt: now.Add(s.ttl),
	}
	s.mu.Unlock()
	return ticket, nil
}

// Redeem consumes ticket once and returns the bound userID if valid and unexpired.
func (s *WSTicketStore) Redeem(ticket string) (string, bool) {
	if ticket == "" {
		return "", false
	}
	now := time.Now()
	s.mu.Lock()
	entry, ok := s.entries[ticket]
	if ok {
		delete(s.entries, ticket)
	}
	s.mu.Unlock()
	if !ok || now.After(entry.expiresAt) {
		return "", false
	}
	return entry.userID, true
}
