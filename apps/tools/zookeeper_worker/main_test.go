package main

import (
	"testing"

	"github.com/go-zookeeper/zk"
)

func TestEventLabel(t *testing.T) {
	if got := eventLabel(zk.EventNodeCreated); got != "CREATED" {
		t.Fatalf("unexpected label: %s", got)
	}
	if got := eventLabel(zk.EventNodeChildrenChanged); got != "CHILDREN" {
		t.Fatalf("unexpected label: %s", got)
	}
}

func TestBytesCellTruncation(t *testing.T) {
	cell, clipped := bytesCell([]byte("abcdef"), 3)
	if !clipped {
		t.Fatalf("expected truncation")
	}
	m, ok := cell.(map[string]string)
	if !ok || m["bytes"] != "YWJj" {
		t.Fatalf("unexpected cell: %#v", cell)
	}
}
