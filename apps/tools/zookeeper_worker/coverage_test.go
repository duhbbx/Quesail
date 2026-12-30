package main

import (
	"bytes"
	"encoding/json"
	"math"
	"os"
	"strings"
	"testing"

	"github.com/go-zookeeper/zk"
)

func runMainWithIO(t *testing.T, args []string, stdin string) []string {
	t.Helper()
	origArgs, origIn, origOut := os.Args, os.Stdin, os.Stdout
	defer func() {
		os.Args, os.Stdin, os.Stdout = origArgs, origIn, origOut
	}()

	inR, inW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	outR, outW, err := os.Pipe()
	if err != nil {
		_ = inR.Close()
		_ = inW.Close()
		t.Fatal(err)
	}

	if _, err := inW.WriteString(stdin); err != nil {
		t.Fatal(err)
	}
	_ = inW.Close()

	os.Args = args
	os.Stdin = inR
	os.Stdout = outW

	done := make(chan []byte, 1)
	go func() {
		var buf bytes.Buffer
		_, _ = buf.ReadFrom(outR)
		done <- buf.Bytes()
	}()

	main()
	_ = outW.Close()
	_ = inR.Close()
	raw := <-done
	_ = outR.Close()

	trimmed := strings.TrimSpace(string(raw))
	if trimmed == "" {
		return nil
	}
	return strings.Split(trimmed, "\n")
}

func TestHelpersEdgeCases(t *testing.T) {
	if s, trunc := boundedUTF8("abc", -5); s != "abc" || trunc {
		t.Fatalf("unexpected negative maxBytes result: %q %v", s, trunc)
	}
	if s, trunc := boundedUTF8("你好", 1); s != "" || !trunc {
		t.Fatalf("expected empty clipped string for 1-byte budget, got %q %v", s, trunc)
	}
	if s, trunc := boundedUTF8("abc", 3); s != "abc" || trunc {
		t.Fatalf("expected exact fit untruncated, got %q %v", s, trunc)
	}

	if m := int64Cell(math.MaxInt64); m["integer"] != "9223372036854775807" {
		t.Fatalf("unexpected MaxInt64 cell: %#v", m)
	}
	if m := int64Cell(math.MinInt64); m["integer"] != "-9223372036854775808" {
		t.Fatalf("unexpected MinInt64 cell: %#v", m)
	}

	emptyCell, trunc := bytesCell([]byte{}, 10)
	if trunc || emptyCell.(map[string]string)["bytes"] != "" {
		t.Fatalf("unexpected empty bytesCell: %#v %v", emptyCell, trunc)
	}
	exactCell, trunc := bytesCell([]byte("abc"), 3)
	if trunc || exactCell.(map[string]string)["bytes"] != "YWJj" {
		t.Fatalf("unexpected exact bytesCell: %#v %v", exactCell, trunc)
	}

	if got := eventLabel(zk.EventNotWatching); got != "DISCONNECTED" {
		t.Fatalf("expected DISCONNECTED for EventNotWatching, got %q", got)
	}

	custom := toZkACLs([]aclSpec{
		{Scheme: "world", Identity: "anyone", Perms: zk.PermRead},
		{Scheme: "ip", Identity: "127.0.0.1", Perms: zk.PermAll},
	}, false)
	if len(custom) != 2 || custom[0].Perms != zk.PermRead || custom[1].Scheme != "ip" || custom[1].ID != "127.0.0.1" {
		t.Fatalf("unexpected custom ACL list: %+v", custom)
	}
}

func TestHandleWriteValidationPaths(t *testing.T) {
	// Valid base64 with default limits falls through to unknown write op without dialing
	res := handleCommand(nil, "127.0.0.1:2181", false, request{
		Writes:    true,
		Operation: "unknownWrite",
		DataB64:   "YWJj",
	})
	if res.Error != "未知的 ZooKeeper 写入操作" {
		t.Fatalf("unexpected write error: %#v", res)
	}

	// NullData ignores invalid DataB64
	resNull := handleCommand(nil, "127.0.0.1:2181", true, request{
		Writes:    true,
		NullData:  true,
		DataB64:   "!!!",
		Operation: "unknownWrite",
	})
	if resNull.Error != "未知的 ZooKeeper 写入操作" {
		t.Fatalf("expected NullData to skip base64 decode, got %#v", resNull)
	}

	// Empty DataB64 with NullData=false also skips base64 decode
	resEmpty := handleCommand(nil, "127.0.0.1:2181", false, request{
		Writes:    true,
		Operation: "unknownWrite",
	})
	if resEmpty.Error != "未知的 ZooKeeper 写入操作" {
		t.Fatalf("unexpected empty DataB64 result: %#v", resEmpty)
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"zookeeper_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "zookeeper" || info["protocolVersion"] != float64(protocolVersion) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != len(workerCapabilities) {
		t.Fatalf("unexpected capabilities payload: %#v", info["capabilities"])
	}

	stdin := strings.Join([]string{
		"",
		"{bad-json",
		`{"operation":"cancel"}`,
		`{"operation":"stat","path":"/"}`,
		`{"operation":"children","path":"/"}`,
	}, "\n") + "\n"
	replies := runMainWithIO(t, []string{"zookeeper_worker"}, stdin)
	if len(replies) != 3 {
		t.Fatalf("expected 3 replies, got %d: %#v", len(replies), replies)
	}
	for i, line := range replies {
		var r response
		if err := json.Unmarshal([]byte(line), &r); err != nil {
			t.Fatalf("reply[%d] invalid json %q: %v", i, line, err)
		}
		if r.Error == "" {
			t.Fatalf("reply[%d] expected error, got %#v", i, r)
		}
	}
}
