package events

import (
	"bufio"
	"fmt"
	"net"
	"sync"
	"testing"
	"time"
)

func TestRedisBusCrossReplicaFanOutAndSelfDedup(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock redis: %v", err)
	}
	defer ln.Close()

	var mu sync.Mutex
	var subConns []net.Conn
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			go func(conn net.Conn) {
				r := bufio.NewReader(conn)
				for {
					val, rErr := readRESPValue(r)
					if rErr != nil {
						return
					}
					args, ok := val.([]string)
					if !ok || len(args) == 0 {
						continue
					}
					switch args[0] {
					case "AUTH", "PING":
						_, _ = conn.Write([]byte("+OK\r\n"))
					case "SUBSCRIBE":
						mu.Lock()
						subConns = append(subConns, conn)
						mu.Unlock()
						_ = writeRESP(conn, "subscribe", args[1], "1")
					case "PUBLISH":
						ch, msg := args[1], args[2]
						mu.Lock()
						targets := append([]net.Conn(nil), subConns...)
						mu.Unlock()
						for _, sc := range targets {
							_ = writeRESP(sc, "message", ch, msg)
						}
						_, _ = conn.Write([]byte(":1\r\n"))
					default:
						_, _ = conn.Write([]byte("+OK\r\n"))
					}
				}
			}(c)
		}
	}()

	hubA := NewHub()
	hubB := NewHub()
	busA := NewRedisBus(ln.Addr().String(), "pw", "quesail:test", "node-a", hubA)
	busB := NewRedisBus(ln.Addr().String(), "pw", "quesail:test", "node-b", hubB)
	defer busA.Close()
	defer busB.Close()

	chA, unsubA := hubA.Subscribe("u1", false)
	defer unsubA()
	chB, unsubB := hubB.Subscribe("u1", false)
	defer unsubB()

	// Wait until both subscribers finish handshake
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if busA.Stats().Connected && busB.Stats().Connected {
			break
		}
		time.Sleep(15 * time.Millisecond)
	}

	hubA.PublishToUser("u1", "notification.new", map[string]any{"title": fmt.Sprintf("hi-%d", 1)})

	// hubA gets 1 local event (self-echo over Redis must be deduped); hubB gets 1 replicated event
	select {
	case evB := <-chB:
		if evB.Type != "notification.new" {
			t.Fatalf("unexpected replicated event: %+v", evB)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("timed out waiting for replicated event on hubB")
	}

	select {
	case <-chA:
	case <-time.After(time.Second):
		t.Fatalf("expected local event on hubA")
	}
	select {
	case extra := <-chA:
		t.Fatalf("hubA received duplicate self-echo over Redis: %+v", extra)
	case <-time.After(100 * time.Millisecond):
	}
}
