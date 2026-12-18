package main

import (
	"testing"

	"github.com/go-zookeeper/zk"
)

func TestHelpersAndACLs(t *testing.T) {
	noopLogger{}.Printf("ignored %d", 1)

	if s, trunc := boundedUTF8("abc", 0); s != "abc" || trunc {
		t.Fatalf("unexpected boundedUTF8: %q %v", s, trunc)
	}
	if s, trunc := boundedUTF8("你好ZK", 4); s != "你" || !trunc {
		t.Fatalf("unexpected UTF8 clip: %q %v", s, trunc)
	}
	if m := int64Cell(42); m["integer"] != "42" {
		t.Fatalf("unexpected int64Cell: %#v", m)
	}
	if v, trunc := bytesCell(nil, 10); v != nil || trunc {
		t.Fatalf("expected nil bytesCell")
	}

	acls := toZkACLs(nil, false)
	if len(acls) != 1 || acls[0].Scheme != "world" {
		t.Fatalf("unexpected default world ACL: %+v", acls)
	}
	aclsUser := toZkACLs(nil, true)
	if len(aclsUser) != 1 || aclsUser[0].Scheme != "world" {
		t.Fatalf("unexpected auth fallback ACL: %+v", aclsUser)
	}
	custom := toZkACLs([]aclSpec{{Perms: zk.PermRead, Scheme: "digest", Identity: "u:h"}}, true)
	if len(custom) != 1 || custom[0].Scheme != "digest" || custom[0].ID != "u:h" {
		t.Fatalf("unexpected custom ACL: %+v", custom)
	}
}

func TestEventLabel(t *testing.T) {
	cases := []struct {
		ev   zk.EventType
		want string
	}{
		{zk.EventNodeCreated, "CREATED"},
		{zk.EventNodeDataChanged, "CHANGED"},
		{zk.EventNodeDeleted, "DELETED"},
		{zk.EventNodeChildrenChanged, "CHILDREN"},
		{zk.EventSession, "DISCONNECTED"},
	}
	for _, tc := range cases {
		if got := eventLabel(tc.ev); got != tc.want {
			t.Fatalf("eventLabel(%v)=%s want %s", tc.ev, got, tc.want)
		}
	}
}

func TestBytesCellTruncationAndOfflineValidation(t *testing.T) {
	cell, clipped := bytesCell([]byte("abcdef"), 3)
	if !clipped {
		t.Fatalf("expected truncation")
	}
	m, ok := cell.(map[string]string)
	if !ok || m["bytes"] != "YWJj" {
		t.Fatalf("unexpected cell: %#v", cell)
	}

	if res := handleCommand(nil, "127.0.0.1:2181", false, request{Writes: true, CreationZxid: "not-a-number"}); res.Error == "" {
		t.Fatalf("expected invalid CreationZxid error")
	}
	if res := handleCommand(nil, "127.0.0.1:2181", false, request{Writes: true, DataB64: "!!!"}); res.Error == "" {
		t.Fatalf("expected invalid DataB64 error")
	}
	if res := handleCommand(nil, "127.0.0.1:2181", false, request{Writes: true, NullData: true, Operation: "unknownWrite"}); res.Error == "" {
		t.Fatalf("expected unknown write operation error")
	}
}
