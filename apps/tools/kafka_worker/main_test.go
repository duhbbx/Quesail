package main

import "testing"

func TestFormatBrokerEndpoint(t *testing.T) {
	if got := formatBrokerEndpoint("127.0.0.1", 9092, 0); got != "127.0.0.1:9092" {
		t.Fatalf("unexpected endpoint: %s", got)
	}
	if got := formatBrokerEndpoint("", 0, 3); got != "broker-3" {
		t.Fatalf("unexpected fallback: %s", got)
	}
}

func TestBytesCellNilAndClip(t *testing.T) {
	v, trunc := bytesCell(nil, 10)
	if v != nil || trunc {
		t.Fatalf("expected nil/false")
	}
	v, trunc = bytesCell([]byte("hello world"), 5)
	if !trunc {
		t.Fatalf("expected truncation")
	}
	if m, ok := v.(map[string]string); !ok || m["bytes"] == "" {
		t.Fatalf("expected base64 bytes map")
	}
}
