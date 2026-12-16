// Package audit provides append-only audit log persistence and querying.
package audit

import (
	"context"
	"encoding/json"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// Service appends immutable audit events and searches historical audit trails.
type Service struct {
	store *db.Store
}

// NewService constructs an audit Service.
func NewService(store *db.Store) *Service {
	return &Service{store: store}
}

// Record writes an immutable audit event with JSON-marshaled details.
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
	_, err := s.store.AppendAuditLog(ctx, db.AuditLog{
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
	return err
}

// Search queries immutable audit log records.
func (s *Service) Search(ctx context.Context, f db.AuditFilter) ([]db.AuditLog, error) {
	return s.store.ListAuditLogs(ctx, f)
}
