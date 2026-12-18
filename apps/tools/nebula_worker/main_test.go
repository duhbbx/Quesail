package main

import (
	"bytes"
	"encoding/binary"
	"io"
	"net"
	"strings"
	"testing"
)

func TestFramedConnRead(t *testing.T) {
	c1, c2 := net.Pipe()
	defer c1.Close()
	defer c2.Close()

	fc := &framedConn{Conn: c1}
	if n, err := fc.Read(nil); err != nil || n != 0 {
		t.Fatalf("expected (0, nil) on empty dst, got (%d, %v)", n, err)
	}

	payload := []byte("hello")
	go func() {
		var hdr [4]byte
		binary.BigEndian.PutUint32(hdr[:], uint32(len(payload)))
		_, _ = c2.Write(hdr[:])
		_, _ = c2.Write(payload)
	}()

	// Read header + payload incrementally via 3-byte chunks
	var got []byte
	buf := make([]byte, 3)
	for len(got) < 4+len(payload) {
		n, err := fc.Read(buf)
		if err != nil {
			t.Fatalf("framedConn.Read failed: %v", err)
		}
		got = append(got, buf[:n]...)
	}
	if !bytes.Equal(got[4:], payload) {
		t.Fatalf("unexpected payload %q", got[4:])
	}
}

func TestFramedConnRejectsOversizedOrShortFrames(t *testing.T) {
	for _, frameLen := range []uint32{2, maxReplyFrame + 1} {
		c1, c2 := net.Pipe()
		fc := &framedConn{Conn: c1}
		go func(sz uint32) {
			var hdr [4]byte
			binary.BigEndian.PutUint32(hdr[:], sz)
			_, _ = c2.Write(hdr[:])
			_ = c2.Close()
		}(frameLen)
		buf := make([]byte, 16)
		if _, err := fc.Read(buf); err == nil {
			t.Fatalf("expected frame size %d rejection", frameLen)
		}
		_ = c1.Close()
	}

	c1, c2 := net.Pipe()
	_ = c2.Close()
	fc := &framedConn{Conn: c1}
	if _, err := fc.Read(make([]byte, 8)); err != io.EOF {
		t.Fatalf("expected EOF on closed pipe, got %v", err)
	}
	_ = c1.Close()
}

func TestBoundedUseSpaceAndGraphCell(t *testing.T) {
	if got := bounded("你好世界", 4); got != "你" {
		t.Fatalf("unexpected bounded result: %q", got)
	}
	if err := useSpace(nil, ""); err != nil {
		t.Fatalf("expected nil for empty space, got %v", err)
	}
	for _, bad := range []string{"bad`name", "bad\nname", strings.Repeat("a", 257)} {
		if err := useSpace(nil, bad); err == nil {
			t.Fatalf("expected invalid space rejection for %q", bad)
		}
	}

	if v, clipped := graphCell(map[string]any{"k": 1}, 64); clipped || v == nil {
		t.Fatalf("expected valid graphCell, got %v clipped=%v", v, clipped)
	}
	if v, clipped := graphCell(map[string]any{"long": strings.Repeat("x", 100)}, 16); !clipped || v != nil {
		t.Fatalf("expected clipped nil graphCell")
	}
	if v, clipped := graphCell(func() {}, 64); !clipped || v != nil {
		t.Fatalf("expected marshal error clipped nil graphCell")
	}
}

func TestWorkerValidationOffline(t *testing.T) {
	w := &worker{}
	w.close()

	if _, err := w.open(request{Host: "", User: "root", Port: 9669, TimeoutMs: 1000}); err == nil {
		t.Fatalf("expected open validation failure")
	}
	if _, err := w.open(request{
		Host: "127.0.0.1", User: "root", Port: 9669, TimeoutMs: 1000, TLS: true, CA: "bad-pem",
	}); err == nil {
		t.Fatalf("expected invalid CA error")
	}
	if _, err := w.query(request{Query: "SHOW SPACES", MaxRows: 10, MaxCell: 1024, MaxBytes: 4096}); err == nil {
		t.Fatalf("expected query failure when session is nil")
	}
}
