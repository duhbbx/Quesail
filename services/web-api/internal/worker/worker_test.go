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

	_, err = client.Query(ctx, QueryParams{RequestID: "r1", SQL: "DELETE FROM t"})
	var rpcErr *RPCError
	if !errors.As(err, &rpcErr) || rpcErr.Code != ErrCodeReadOnlyViolation {
		t.Fatalf("expected ErrCodeReadOnlyViolation, got %v", err)
	}
}
