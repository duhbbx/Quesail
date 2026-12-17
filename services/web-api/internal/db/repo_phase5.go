package db

import (
	"context"
	"database/sql"
	"errors"
	"time"
)

// TryAcquireDistLock attempts to acquire or renew a named distributed lease in sys_dist_lock.
// It returns true if ownerID now holds the valid lease.
func (s *Store) TryAcquireDistLock(ctx context.Context, lockKey, ownerID string, ttlMs int64) (bool, error) {
	if lockKey == "" || ownerID == "" {
		return false, errors.New("lockKey and ownerID are required")
	}
	if ttlMs <= 0 {
		ttlMs = 5000
	}
	nowMs := time.Now().UnixMilli()
	leaseUntil := nowMs + ttlMs
	acquired := false

	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var curOwner string
		var curLease int64
		qSel := s.dialect.Rebind(`SELECT owner_id, lease_until_ms FROM sys_dist_lock WHERE lock_key = ?`)
		scanErr := tx.QueryRowContext(ctx, qSel, lockKey).Scan(&curOwner, &curLease)
		if errors.Is(scanErr, sql.ErrNoRows) {
			qIns := s.dialect.Rebind(`INSERT INTO sys_dist_lock (lock_key, owner_id, lease_until_ms, updated_ms) VALUES (?, ?, ?, ?)`)
			if _, insErr := tx.ExecContext(ctx, qIns, lockKey, ownerID, leaseUntil, nowMs); insErr != nil {
				return insErr
			}
			acquired = true
			return nil
		}
		if scanErr != nil {
			return scanErr
		}
		if curOwner == ownerID || curLease < nowMs {
			qUpd := s.dialect.Rebind(`UPDATE sys_dist_lock SET owner_id = ?, lease_until_ms = ?, updated_ms = ? WHERE lock_key = ?`)
			if _, updErr := tx.ExecContext(ctx, qUpd, ownerID, leaseUntil, nowMs, lockKey); updErr != nil {
				return updErr
			}
			acquired = true
		}
		return nil
	})
	return acquired, err
}

// ReleaseDistLock deletes lockKey only when currently owned by ownerID.
func (s *Store) ReleaseDistLock(ctx context.Context, lockKey, ownerID string) error {
	_, err := s.execWrite(ctx, `DELETE FROM sys_dist_lock WHERE lock_key = ? AND owner_id = ?`, lockKey, ownerID)
	return err
}

// ListDistLocks lists active or recent distributed leases ordered by updated_ms desc.
func (s *Store) ListDistLocks(ctx context.Context) ([]DistLock, error) {
	rows, err := s.queryRows(ctx, `SELECT lock_key, owner_id, lease_until_ms, updated_ms FROM sys_dist_lock ORDER BY updated_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]DistLock, 0)
	for rows.Next() {
		var item DistLock
		if err := rows.Scan(&item.LockKey, &item.OwnerID, &item.LeaseUntilMs, &item.UpdatedMs); err != nil {
			return nil, err
		}
		out = append(out, item)
	}
	return out, rows.Err()
}
