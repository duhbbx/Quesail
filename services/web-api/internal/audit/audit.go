// Package audit provides append-only, hash-chained audit log persistence, verification, and querying.
package audit

import (
	"context"
	"encoding/json"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// Service appends immutable hash-chained audit events, tracks risk metrics, and forwards events to SIEM.
type Service struct {
	store *db.Store

	siemMu sync.RWMutex
	siem   *SIEMForwarder

	lowCount    atomic.Uint64
	mediumCount atomic.Uint64
	highCount   atomic.Uint64
}

// NewService constructs an audit Service.
func NewService(store *db.Store) *Service {
	return &Service{store: store}
}

// SetSIEMForwarder attaches or replaces the SIEM forwarder used after Record persists an entry.
func (s *Service) SetSIEMForwarder(f *SIEMForwarder) {
	if s == nil {
		return
	}
	s.siemMu.Lock()
	s.siem = f
	s.siemMu.Unlock()
}

// SIEMForwarder returns the attached SIEM forwarder (if any).
func (s *Service) SIEMForwarder() *SIEMForwarder {
	if s == nil {
		return nil
	}
	s.siemMu.RLock()
	f := s.siem
	s.siemMu.RUnlock()
	return f
}

// RiskCounts returns in-process counts of recorded audit events by risk level.
func (s *Service) RiskCounts() (low, medium, high uint64) {
	if s == nil {
		return 0, 0, 0
	}
	return s.lowCount.Load(), s.mediumCount.Load(), s.highCount.Load()
}

// Record writes an immutable hash-chained audit event with JSON-marshaled details.
func (s *Service) Record(ctx context.Context, userID, username, assetID, envTier, opKind, opAction, riskLevel, clientIP string, detail any) error {
	if s == nil || s.store == nil {
		return nil
	}
	var detailRaw json.RawMessage
	if detail != nil {
		if b, err := json.Marshal(detail); err == nil {
			detailRaw = b
		}
	}
	if len(detailRaw) == 0 {
		detailRaw = json.RawMessage("{}")
	}
	saved, err := s.store.AppendAuditLog(ctx, db.AuditLog{
		UserID:     userID,
		Username:   username,
		AssetID:    assetID,
		EnvTier:    envTier,
		OpKind:     opKind,
		OpAction:   opAction,
		RiskLevel:  riskLevel,
		ClientIP:   clientIP,
		DetailJSON: detailRaw,
		CreatedMs:  time.Now().UnixMilli(),
	})
	if err != nil {
		return err
	}
	switch strings.ToLower(saved.RiskLevel) {
	case "high":
		s.highCount.Add(1)
	case "medium":
		s.mediumCount.Add(1)
	default:
		s.lowCount.Add(1)
	}
	if f := s.SIEMForwarder(); f != nil {
		f.Enqueue(saved)
	}
	return nil
}

// Search queries immutable audit log records.
func (s *Service) Search(ctx context.Context, f db.AuditFilter) ([]db.AuditLog, error) {
	return s.store.ListAuditLogs(ctx, f)
}

// VerifyChain validates the SHA-256 hash chain across stored audit log records.
func (s *Service) VerifyChain(ctx context.Context, limit int) (db.AuditChainVerifyReport, error) {
	return s.store.VerifyAuditChain(ctx, limit)
}
