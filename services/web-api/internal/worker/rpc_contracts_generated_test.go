package worker

import (
	"context"
	"encoding/json"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestGeneratedRpcContractsRoundTrip(t *testing.T) {
	sockDir, err := os.MkdirTemp("/tmp", "qwrpc-*")
	if err != nil {
		t.Fatalf("MkdirTemp: %v", err)
	}
	t.Cleanup(func() { _ = os.RemoveAll(sockDir) })
	sock := filepath.Join(sockDir, "w.sock")

	ln, err := net.Listen("unix", sock)
	if err != nil {
		t.Fatalf("Listen unix: %v", err)
	}
	defer ln.Close()

	go func() {
		for {
			conn, err := ln.Accept()
			if err != nil {
				return
			}
			go func(c net.Conn) {
				defer c.Close()
				for {
					raw, err := ReadFrame(c)
					if err != nil {
						return
					}
					var req struct {
						ID     uint64          `json:"id"`
						Method string          `json:"method"`
						Params json.RawMessage `json:"params"`
					}
					if err := json.Unmarshal(raw, &req); err != nil {
						return
					}
					resp := rpcResponse{JSONRPC: "2.0", ID: req.ID}
					switch req.Method {
					case MethodDatabaseStorageSnapshot:
						var p DatabaseStorageSnapshotRequest
						if err := json.Unmarshal(req.Params, &p); err != nil || p.ProfileID != "p1" || p.Driver != "postgresql" {
							resp.Error = &RPCError{Code: ErrCodeInvalidParams, Message: "bad storage snapshot params"}
						} else {
							res := DatabaseStorageSnapshotResponse{
								ProfileID:   p.ProfileID,
								ProfileName: "PG Prod",
								Driver:      p.Driver,
								TotalBytes:  4096,
								Tables: []StorageUsageItemDto{
									{Kind: "table", Schema: "public", Name: "orders", TotalBytes: 2048, EstimatedRows: 120},
								},
								MemoryUsedBytes:  1024,
								MemoryLimitBytes: 8192,
							}
							b, _ := json.Marshal(res)
							resp.Result = b
						}
					case MethodVerifyChangePlan:
						var p VerifyChangePlanRequest
						if err := json.Unmarshal(req.Params, &p); err != nil || p.SQL == "" || p.Permission != "full_access" {
							resp.Error = &RPCError{Code: ErrCodeInvalidParams, Message: "bad change plan params"}
						} else {
							res := VerifyChangePlanResponse{
								SQL:                p.SQL,
								Driver:             p.Driver,
								StatementCount:     1,
								CompilerPassed:     true,
								SemanticPassed:     true,
								PolicyAllowed:      true,
								RequiresApproval:   true,
								RiskTier:           "mutating",
								Verdict:            "needs_approval",
								RollbackReversible: true,
								RollbackSQL:        "DROP TABLE IF EXISTS audit_events;",
								Impact: ChangePlanImpactSummaryDto{
									TotalAffected: 1,
									ViewCount:     1,
									AffectedNames: []string{"v_audit"},
								},
							}
							b, _ := json.Marshal(res)
							resp.Result = b
						}
					case MethodRollbackPlanContract:
						var p RollbackPlanRequest
						if err := json.Unmarshal(req.Params, &p); err != nil || p.SQL == "" {
							resp.Error = &RPCError{Code: ErrCodeInvalidParams, Message: "bad rollback plan params"}
						} else {
							res := RollbackPlanResponse{
								Supported:   true,
								Reversible:  true,
								Operation:   "DELETE",
								TargetTable: "orders",
								RollbackSQL: "INSERT INTO orders VALUES (42);",
							}
							b, _ := json.Marshal(res)
							resp.Result = b
						}
					case MethodPolicyCheckContract:
						var p PolicyCheckRequest
						if err := json.Unmarshal(req.Params, &p); err != nil || p.SQL == "" {
							resp.Error = &RPCError{Code: ErrCodeInvalidParams, Message: "bad policy check params"}
						} else {
							res := PolicyCheckResponse{
								Allowed:              false,
								RequiresRollbackPlan: true,
								EffectiveAction:      "block",
								Summary:              "blocked in production",
								Violations: []SqlPolicyViolationDto{
									{StatementIndex: 0, Line: 1, RuleID: "no_drop_prod", Reason: "DROP disallowed", Action: "block"},
								},
							}
							b, _ := json.Marshal(res)
							resp.Result = b
						}
					default:
						resp.Error = &RPCError{Code: ErrCodeMethodNotFound, Message: "unknown method"}
					}
					out, _ := json.Marshal(resp)
					if err := WriteFrame(c, out); err != nil {
						return
					}
				}
			}(conn)
		}
	}()

	client := NewUDSClient(sock)
	t.Cleanup(func() { _ = client.Close() })

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()

	snap, err := client.DatabaseStorageSnapshot(ctx, DatabaseStorageSnapshotRequest{
		ProfileID: "p1",
		Driver:    "postgresql",
		Database:  "app_db",
		Schema:    "public",
	})
	if err != nil {
		t.Fatalf("DatabaseStorageSnapshot failed: %v", err)
	}
	if snap.TotalBytes != 4096 || len(snap.Tables) != 1 || snap.Tables[0].Name != "orders" || snap.MemoryLimitBytes != 8192 {
		t.Fatalf("unexpected snapshot response: %+v", snap)
	}

	plan, err := client.VerifyChangePlan(ctx, VerifyChangePlanRequest{
		ProfileID:  "p1",
		Driver:     "postgresql",
		Database:   "app_db",
		Schema:     "public",
		SQL:        "CREATE TABLE audit_events (id INT);",
		Permission: "full_access",
	})
	if err != nil {
		t.Fatalf("VerifyChangePlan failed: %v", err)
	}
	if plan.Verdict != "needs_approval" || !plan.RollbackReversible || plan.Impact.ViewCount != 1 {
		t.Fatalf("unexpected change plan response: %+v", plan)
	}

	rb, err := client.RollbackPlanContract(ctx, RollbackPlanRequest{
		Driver: "postgresql",
		Schema: "public",
		SQL:    "DELETE FROM orders WHERE id = 42;",
	})
	if err != nil {
		t.Fatalf("RollbackPlan failed: %v", err)
	}
	if !rb.Supported || !rb.Reversible || rb.TargetTable != "orders" {
		t.Fatalf("unexpected rollback plan response: %+v", rb)
	}

	pol, err := client.PolicyCheckContract(ctx, PolicyCheckRequest{
		Driver:      "postgresql",
		Environment: "production",
		SQL:         "DROP TABLE orders;",
	})
	if err != nil {
		t.Fatalf("PolicyCheck failed: %v", err)
	}
	if pol.Allowed || !pol.RequiresRollbackPlan || len(pol.Violations) != 1 || pol.Violations[0].RuleID != "no_drop_prod" {
		t.Fatalf("unexpected policy check response: %+v", pol)
	}
}
