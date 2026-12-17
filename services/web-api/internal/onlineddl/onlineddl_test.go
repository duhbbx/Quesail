package onlineddl

import (
	"bufio"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestParseAlterSQLAndEvaluateRisk(t *testing.T) {
	p1, err := ParseAlterSQL("ALTER TABLE `app_db`.`orders` ADD COLUMN remark VARCHAR(255) DEFAULT '';")
	if err != nil {
		t.Fatalf("parse alter failed: %v", err)
	}
	if p1.Database != "app_db" || p1.Table != "orders" || !strings.Contains(p1.AlterSpec, "ADD COLUMN") {
		t.Fatalf("unexpected parsed alter: %+v", p1)
	}

	p2, err := ParseAlterSQL("ALTER TABLE users MODIFY COLUMN phone VARCHAR(64) NOT NULL;")
	if err != nil {
		t.Fatalf("parse modify failed: %v", err)
	}
	avail := ToolAvailability{GhostInstalled: true, NativeSupported: true}
	analysis := EvaluateLockRisk("mysql", p2, 250000, 120*1024*1024, 30*1024*1024, true, avail)
	if analysis.LockLevel != "COPY_REBUILD" || analysis.RiskLevel != "high" || analysis.RecommendedTool != "gh-ost" {
		t.Fatalf("unexpected risk evaluation: %+v", analysis)
	}

	p3, err := ParseAlterSQL("CREATE INDEX idx_orders_user ON public.orders (user_id);")
	if err != nil {
		t.Fatalf("parse pg create index failed: %v", err)
	}
	pgNative := BuildNativeOnlineSQL("postgresql", p3)
	if !strings.Contains(pgNative, "CONCURRENTLY") {
		t.Fatalf("expected PG CONCURRENTLY rewrite, got: %s", pgNative)
	}
}

func TestCommandPreviewRedactsPasswordAndParsesProgress(t *testing.T) {
	_, preview := BuildCommandPreview(
		"gh-ost",
		"/usr/local/bin/gh-ost",
		"db.internal",
		3306,
		"dba",
		"SuperSecretPassword123!",
		"shop",
		"orders",
		"ADD INDEX idx_user (user_id)",
		Options{ChunkSize: 2000, CutoverMode: "manual"},
	)
	if strings.Contains(preview, "SuperSecretPassword123!") {
		t.Fatalf("command preview must redact real password: %s", preview)
	}
	if !strings.Contains(preview, "--password='***'") || !strings.Contains(preview, "--postpone-cut-over-flag-file") {
		t.Fatalf("unexpected command preview: %s", preview)
	}

	pct, copied, tot, eta, ok := ParseProgressLine("Copy: 4500/10000 45.0%; Applied: 0; Backlog: 0/1000; Time: 12s(total), 5s(copy); streamer: binlog; State: migrating; ETA: 15s")
	if !ok || pct != 45 || copied != 4500 || tot != 10000 || eta != 15 {
		t.Fatalf("unexpected gh-ost parse: ok=%v pct=%d copied=%d tot=%d eta=%d", ok, pct, copied, tot, eta)
	}

	pct2, _, _, eta2, ok2 := ParseProgressLine("Copying `shop`.`orders`: 60% 00:42 remain")
	if !ok2 || pct2 != 60 || eta2 != 42 {
		t.Fatalf("unexpected pt-osc parse: ok=%v pct=%d eta=%d", ok2, pct2, eta2)
	}
}

func TestSendUnixSocketCommand(t *testing.T) {
	dir, err := os.MkdirTemp("/tmp", "qs-sock-*")
	if err != nil {
		t.Fatalf("mkdtemp: %v", err)
	}
	defer os.RemoveAll(dir)
	sockPath := filepath.Join(dir, "ghost.sock")
	ln, err := net.Listen("unix", sockPath)
	if err != nil {
		t.Fatalf("listen unix socket: %v", err)
	}
	defer ln.Close()

	go func() {
		conn, aErr := ln.Accept()
		if aErr != nil {
			return
		}
		defer conn.Close()
		line, _ := bufio.NewReader(conn).ReadString('\n')
		_, _ = conn.Write([]byte("OK:" + strings.TrimSpace(line) + "\n"))
	}()

	reply, err := SendUnixSocketCommand(sockPath, "throttle")
	if err != nil {
		t.Fatalf("SendUnixSocketCommand failed: %v", err)
	}
	if reply != "OK:throttle" {
		t.Fatalf("unexpected socket reply: %q", reply)
	}
}
