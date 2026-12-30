package main

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"strings"
	"testing"

	"github.com/twmb/franz-go/pkg/kadm"
	"github.com/twmb/franz-go/pkg/kgo"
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

func TestIsValidKafkaTopicName(t *testing.T) {
	valid := []string{"a", "orders.events-v1_2", strings.Repeat("a", 249)}
	for _, name := range valid {
		if !isValidKafkaTopicName(name) {
			t.Fatalf("expected valid topic name %q", name)
		}
	}
	invalid := []string{"", ".", "..", strings.Repeat("a", 250), "bad topic", "a/b", "a:b", "主题"}
	for _, name := range invalid {
		if isValidKafkaTopicName(name) {
			t.Fatalf("expected invalid topic name %q", name)
		}
	}
}

func TestValidationEdgeCases(t *testing.T) {
	baseReset := request{
		Operation: "resetOffset",
		Group:     "grp",
		Topic:     "orders",
		Mode:      "  EARLIEST ",
		Partition: -1,
	}
	if err := validateResetOffsetRequest(baseReset); err != nil {
		t.Fatalf("expected valid trimmed/case-insensitive mode, got %v", err)
	}
	nulGroup := baseReset
	nulGroup.Group = "grp\x00bad"
	if err := validateResetOffsetRequest(nulGroup); err == nil {
		t.Fatalf("expected NUL byte group rejection")
	}
	longGroup := baseReset
	longGroup.Group = strings.Repeat("g", 513)
	if err := validateResetOffsetRequest(longGroup); err == nil {
		t.Fatalf("expected oversized group rejection")
	}
	dotTopic := baseReset
	dotTopic.Topic = ".."
	if err := validateResetOffsetRequest(dotTopic); err == nil {
		t.Fatalf("expected '..' topic rejection")
	}

	if _, err := resolveResetPartitionOffset("bogus", 0, 0, 10, 0, false); err == nil {
		t.Fatalf("expected invalid mode error")
	}
	if _, err := resolveResetPartitionOffset("offset", -1, 0, 10, 0, false); err == nil {
		t.Fatalf("expected negative offset error")
	}
	if _, err := resolveResetPartitionOffset("timestamp", 0, 0, 10, -5, true); err == nil {
		t.Fatalf("expected negative tsOffset error")
	}
	if got, err := resolveResetPartitionOffset("earliest", 0, 7, 7, 0, false); err != nil || got != 7 {
		t.Fatalf("expected start==end boundary 7, got %d err=%v", got, err)
	}

	baseReplay := request{
		Operation:   "replayDlq",
		SourceTopic: "  src.dlq  ",
		TargetTopic: "  dst.ok  ",
		MaxMessages: 1,
		Partition:   -1,
	}
	if err := validateReplayDlqRequest(baseReplay); err != nil {
		t.Fatalf("expected min boundary maxMessages=1 valid, got %v", err)
	}
	maxBoundary := baseReplay
	maxBoundary.MaxMessages = maxReplayDlqMessages
	if err := validateReplayDlqRequest(maxBoundary); err != nil {
		t.Fatalf("expected max boundary valid, got %v", err)
	}
	badPart := baseReplay
	badPart.Partition = -2
	if err := validateReplayDlqRequest(badPart); err == nil {
		t.Fatalf("expected partition < -1 rejection")
	}

	res := emptyReplayResponse()
	if len(res.Columns) != 6 || res.AffectedRows == nil || *res.AffectedRows != 0 || len(res.Rows) != 0 {
		t.Fatalf("unexpected emptyReplayResponse: %#v", res)
	}
}

func TestBuildReplayedRecordDeepCopy(t *testing.T) {
	key := []byte("k1")
	val := []byte("v1")
	hdrVal := []byte("h1")
	src := &kgo.Record{
		Topic:     "dlq",
		Partition: 0,
		Offset:    5,
		Key:       key,
		Value:     val,
		Headers:   []kgo.RecordHeader{{Key: "trace", Value: hdrVal}},
	}
	dst := buildReplayedRecord("target", src)
	key[0], val[0], hdrVal[0] = 'X', 'Y', 'Z'
	if string(dst.Key) != "k1" || string(dst.Value) != "v1" || string(dst.Headers[0].Value) != "h1" {
		t.Fatalf("expected deep-copied slices in replayed record, got %#v", dst)
	}

	nilRec := buildReplayedRecord("target", &kgo.Record{Topic: "dlq", Partition: 1, Offset: 2})
	if len(nilRec.Headers) != 1 || string(nilRec.Headers[0].Value) != "dlq:1:2" {
		t.Fatalf("unexpected nil record replay headers: %#v", nilRec.Headers)
	}
}

func TestSortedPartitionKeys(t *testing.T) {
	starts := kadm.ListedOffsets{
		"orders": {
			2: {Topic: "orders", Partition: 2, Offset: 10},
			0: {Topic: "orders", Partition: 0, Offset: 0},
			3: {Topic: "orders", Partition: 3, Err: context.Canceled},
		},
	}
	ends := kadm.ListedOffsets{
		"orders": {
			1: {Topic: "orders", Partition: 1, Offset: 50},
			0: {Topic: "orders", Partition: 0, Offset: 20},
		},
	}

	got, err := sortedPartitionKeys(starts, ends, "orders", -1)
	if err != nil || len(got) != 3 || got[0] != 0 || got[1] != 1 || got[2] != 2 {
		t.Fatalf("unexpected sorted partitions: %#v err=%v", got, err)
	}
	if one, err := sortedPartitionKeys(starts, ends, "orders", 1); err != nil || len(one) != 1 || one[0] != 1 {
		t.Fatalf("expected partition 1 from ends map, got %#v err=%v", one, err)
	}
	if _, err := sortedPartitionKeys(starts, ends, "orders", 9); err == nil {
		t.Fatalf("expected missing partition error")
	}
	if _, err := sortedPartitionKeys(kadm.ListedOffsets{}, kadm.ListedOffsets{}, "missing", -1); err == nil {
		t.Fatalf("expected empty topic error")
	}
}

func TestBaseClientOptsAdditionalErrors(t *testing.T) {
	if opts, err := baseClientOpts(openConfig{broker: "127.0.0.1:9092", sasl: "IGNORED_WITHOUT_USER"}); err != nil || len(opts) == 0 {
		t.Fatalf("SASL should be ignored when user is empty: err=%v", err)
	}
	if _, err := baseClientOpts(openConfig{broker: "127.0.0.1:9092", user: "u", sasl: "scram-sha-256"}); err != nil {
		t.Fatalf("expected lowercase scram-sha-256 accepted: %v", err)
	}
	if _, err := baseClientOpts(openConfig{broker: "127.0.0.1:9092", tls: true, verifyPeer: false}); err != nil {
		t.Fatalf("expected insecure TLS config accepted: %v", err)
	}
	if _, err := baseClientOpts(openConfig{broker: "127.0.0.1:9092", tls: true, cert: "only-cert"}); err == nil {
		t.Fatalf("expected error for cert without key")
	}
	if _, err := baseClientOpts(openConfig{broker: "127.0.0.1:9092", tls: true, key: "only-key"}); err == nil {
		t.Fatalf("expected error for key without cert")
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if res := handleCommandWithContext(ctx, openConfig{broker: "127.0.0.1:9092"}, request{Operation: "unknown"}); res.Error == "" {
		t.Fatalf("expected error for unknown op with cancelled ctx")
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"kafka_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "kafka" || info["protocolVersion"] != float64(protocolVersion) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != len(workerCapabilities) {
		t.Fatalf("unexpected capabilities payload: %#v", info["capabilities"])
	}

	stdin := strings.Join([]string{
		"",
		"{bad-json",
		`{"operation":"cancel"}`,
		`{"operation":"topics"}`,
		`{"operation":"open","host":"127.0.0.1","user":"u","sasl":"BAD_SASL"}`,
		`{"operation":"open","host":"127.0.0.1","tls":true,"ca":"invalid"}`,
		`{"operation":"open","host":"127.0.0.1","tls":true,"cert":"c"}`,
	}, "\n") + "\n"
	replies := runMainWithIO(t, []string{"kafka_worker"}, stdin)
	if len(replies) != 5 {
		t.Fatalf("expected 5 replies, got %d: %#v", len(replies), replies)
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
