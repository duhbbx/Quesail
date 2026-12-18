package guac

import (
	"bufio"
	"io"
	"net"
	"testing"
	"time"
)

func TestGuacCodecAndHandshake(t *testing.T) {
	encoded := EncodeInstruction("size", "1280", "800", "96")
	if encoded != "4.size,4.1280,3.800,2.96;" {
		t.Fatalf("unexpected encoded instruction: %q", encoded)
	}

	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock guacd: %v", err)
	}
	defer ln.Close()

	go func() {
		conn, aErr := ln.Accept()
		if aErr != nil {
			return
		}
		defer conn.Close()
		br := bufio.NewReader(conn)
		sel, _ := ReadInstruction(br)
		if len(sel) < 2 || sel[0] != "select" || sel[1] != "rdp" {
			return
		}
		_, _ = io.WriteString(conn, EncodeInstruction("args", "hostname", "port", "username", "password", "ignore-cert"))
		for {
			instr, rErr := ReadInstruction(br)
			if rErr != nil {
				return
			}
			if len(instr) > 0 && instr[0] == "connect" {
				_, _ = io.WriteString(conn, EncodeInstruction("ready", "$mock-conn-1"))
				return
			}
		}
	}()

	conn, _, connID, err := DialAndHandshake(ln.Addr().String(), ConnectParams{
		Protocol: "rdp",
		Hostname: "10.0.1.5",
		Port:     3389,
		Username: "Administrator",
		Password: "secret",
	}, 2*time.Second)
	if err != nil {
		t.Fatalf("DialAndHandshake failed: %v", err)
	}
	_ = conn.Close()
	if connID != "$mock-conn-1" {
		t.Fatalf("expected connID $mock-conn-1, got %q", connID)
	}
}
