package worker

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestUDSClientFramingAndRPCErrors(t *testing.T) {
	sockDir, err := os.MkdirTemp("/tmp", "qw-*")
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
				raw, err := ReadFrame(c)
				if err != nil {
					return
				}
				var req rpcRequest
				_ = json.Unmarshal(raw, &req)
				var resp rpcResponse
				resp.JSONRPC = "2.0"
				resp.ID = req.ID
				switch req.Method {
				case "worker.ping":
					resp.Result = json.RawMessage(`{"status":"ok","version":"0.61.0-dev","fastWorkers":8,"queryWorkers":32,"pooledConnections":2}`)
				case "worker.catalog":
					resp.Result = json.RawMessage(`{"serverVersion":"8.0.36","truncated":false,"nodes":[{"kind":"table","name":"users","database":"app","schema":"app","object":"users","expandable":true,"health":"normal"}]}`)
				case "worker.diagnose_sql":
					resp.Result = json.RawMessage(`{"diagnostics":[{"severity":"info","line":1,"column":1,"endLine":1,"endColumn":6,"message":"ok","code":"QS001"}],"statements":[{"index":0,"line":1,"kind":"SELECT","state":"complete","objects":["users"]}]}`)
				case "worker.query":
					resp.Error = &RPCError{Code: ErrCodeReadOnlyViolation, Message: "read-only mode rejects DML"}
				default:
					resp.Error = &RPCError{Code: ErrCodeMethodNotFound, Message: "unknown method"}
				}
				out, _ := json.Marshal(resp)
				_ = WriteFrame(c, out)
			}(conn)
		}
	}()

	client := NewUDSClient(sock)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()

	ping, err := client.Ping(ctx)
	if err != nil || ping.Status != "ok" || ping.FastWorkers != 8 {
		t.Fatalf("Ping failed: %+v err=%v", ping, err)
	}

	cat, err := client.Catalog(ctx, CatalogParams{RequestID: "c1", Profile: Profile{Driver: "mysql"}})
	if err != nil || cat.ServerVersion != "8.0.36" || len(cat.Nodes) != 1 || cat.Nodes[0].Name != "users" {
		t.Fatalf("Catalog failed: %+v err=%v", cat, err)
	}

	diag, err := client.DiagnoseSQL(ctx, DiagnoseSQLParams{Driver: "mysql", SQL: "SELECT * FROM users;"})
	if err != nil || len(diag.Diagnostics) != 1 || len(diag.Statements) != 1 {
		t.Fatalf("DiagnoseSQL failed: %+v err=%v", diag, err)
	}

	_, err = client.Query(ctx, QueryParams{RequestID: "r1", SQL: "DELETE FROM t"})
	var rpcErr *RPCError
	if !errors.As(err, &rpcErr) || rpcErr.Code != ErrCodeReadOnlyViolation {
		t.Fatalf("expected ErrCodeReadOnlyViolation, got %v", err)
	}
}
