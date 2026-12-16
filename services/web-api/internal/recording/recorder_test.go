package recording

import (
	"context"
	"strings"
	"testing"
)

func TestCastWriterOutputOnlyAndSizeCap(t *testing.T) {
	ctx := context.Background()
	st, err := NewLocalFSStorage(t.TempDir())
	if err != nil {
		t.Fatalf("NewLocalFSStorage: %v", err)
	}

	const key = "2026/12/session-1.cast.gz"
	sink, err := st.OpenWriter(ctx, key)
	if err != nil {
		t.Fatalf("OpenWriter: %v", err)
	}

	truncCalled := false
	// Cap raw stream at 140 bytes so header + first frame fit, second frame triggers truncation.
	cw, err := NewCastWriter(sink, 120, 40, 140, func() { truncCalled = true })
	if err != nil {
		t.Fatalf("NewCastWriter: %v", err)
	}

	if err := cw.WriteOutput([]byte("hello world\r\n")); err != nil {
		t.Fatalf("WriteOutput 1: %v", err)
	}
	if err := cw.WriteOutput([]byte(strings.Repeat("X", 200))); err != nil {
		t.Fatalf("WriteOutput 2: %v", err)
	}
	stats, err := cw.Close()
	if err != nil {
		t.Fatalf("Close: %v", err)
	}
	if !stats.Truncated || !truncCalled {
		t.Fatalf("expected recording to truncate at byte cap (stats=%+v, called=%v)", stats, truncCalled)
	}
	if stats.FileBytes <= 0 {
		t.Fatalf("expected non-zero compressed file size, got %d", stats.FileBytes)
	}

	rc, err := st.OpenReader(ctx, key)
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	defer rc.Close()

	plain, err := ReadCastPlaintext(rc)
	if err != nil {
		t.Fatalf("ReadCastPlaintext: %v", err)
	}
	text := string(plain)
	if !strings.Contains(text, `"version":2`) || !strings.Contains(text, `"o","hello world\r\n"`) {
		t.Fatalf("unexpected asciinema cast contents:\n%s", text)
	}
	if strings.Contains(text, `"i"`) {
		t.Fatalf("recording MUST be output-only and never contain stdin 'i' events")
	}
}
