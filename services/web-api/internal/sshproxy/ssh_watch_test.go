package sshproxy

import (
	"testing"
	"time"
)

func TestActiveSessionWatcherFanOutAndNonBlockingDrop(t *testing.T) {
	sess := &activeSession{
		info: ActiveSessionInfo{
			SessionID: "sess-1",
			Username:  "alice",
			AssetID:   "asset-1",
			AssetName: "prod-bastion",
			EnvTier:   "prod",
		},
	}

	sess.appendOutput([]byte("initial boot output\r\n"))

	w1, info1, tail1 := sess.addWatcher("w1", "admin1", "watch")
	if w1 == nil || info1.WatcherCount != 1 || tail1 != "initial boot output\r\n" {
		t.Fatalf("unexpected initial watcher state: w=%v info=%+v tail=%q", w1, info1, tail1)
	}

	w2, info2, _ := sess.addWatcher("w2", "admin2", "collab")
	if w2 == nil || info2.WatcherCount != 2 {
		t.Fatalf("expected 2 watchers, got %+v", info2)
	}

	// Overflow w2 buffer without reading to verify appendOutput never blocks
	for i := 0; i < 160; i++ {
		sess.appendOutput([]byte("chunk\n"))
	}

	select {
	case chunk := <-w1.ch:
		if string(chunk) != "chunk\n" {
			t.Fatalf("unexpected chunk: %q", string(chunk))
		}
	case <-time.After(time.Second):
		t.Fatalf("expected live chunk on w1")
	}

	svc := &Service{
		activeSessions: map[string]*activeSession{"sess-1": sess},
	}
	if got := svc.TotalWatcherCount(); got != 2 {
		t.Fatalf("TotalWatcherCount = %d, want 2", got)
	}

	sess.removeWatcher("w1")
	if got := svc.TotalWatcherCount(); got != 1 {
		t.Fatalf("TotalWatcherCount after remove = %d, want 1", got)
	}

	sess.closeAllWatchers()
	select {
	case <-w2.done:
	case <-time.After(time.Second):
		t.Fatalf("expected w2.done closed on closeAllWatchers")
	}
	if got := svc.TotalWatcherCount(); got != 0 {
		t.Fatalf("TotalWatcherCount after closeAll = %d, want 0", got)
	}
}
