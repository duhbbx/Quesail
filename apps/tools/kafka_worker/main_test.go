package main

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/pem"
	"math/big"
	"testing"
	"time"

	"github.com/twmb/franz-go/pkg/kgo"
)

func testSelfSignedPair(t *testing.T) (string, string) {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	tmpl := x509.Certificate{SerialNumber: big.NewInt(1), NotAfter: time.Now().Add(time.Hour)}
	der, err := x509.CreateCertificate(rand.Reader, &tmpl, &tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatal(err)
	}
	certPEM := string(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
	keyPEM := string(pem.EncodeToMemory(&pem.Block{Type: "RSA PRIVATE KEY", Bytes: x509.MarshalPKCS1PrivateKey(key)}))
	return certPEM, keyPEM
}

func TestFormatBrokerEndpoint(t *testing.T) {
	if got := formatBrokerEndpoint("127.0.0.1", 9092, 0); got != "127.0.0.1:9092" {
		t.Fatalf("unexpected endpoint: %s", got)
	}
	if got := formatBrokerEndpoint("kafka.internal", 0, 1); got != "kafka.internal" {
		t.Fatalf("unexpected host-only endpoint: %s", got)
	}
	if got := formatBrokerEndpoint("", 0, 3); got != "broker-3" {
		t.Fatalf("unexpected fallback: %s", got)
	}
	if got := formatBrokerEndpoint("", 0, -1); got != "" {
		t.Fatalf("expected empty fallback, got %q", got)
	}
}

func TestInt64AndBytesCell(t *testing.T) {
	if m := int64Cell(-99); m["integer"] != "-99" {
		t.Fatalf("unexpected int64Cell: %#v", m)
	}
	v, trunc := bytesCell(nil, 10)
	if v != nil || trunc {
		t.Fatalf("expected nil/false")
	}
	v, trunc = bytesCell([]byte("abc"), 10)
	if trunc || v.(map[string]string)["bytes"] != "YWJj" {
		t.Fatalf("unexpected exact bytesCell: %#v %v", v, trunc)
	}
	v, trunc = bytesCell([]byte("hello world"), 5)
	if !trunc {
		t.Fatalf("expected truncation")
	}
	if m, ok := v.(map[string]string); !ok || m["bytes"] == "" {
		t.Fatalf("expected base64 bytes map")
	}
}

func TestBaseClientOptsAndHandleCommandErrors(t *testing.T) {
	certPEM, keyPEM := testSelfSignedPair(t)

	for _, sasl := range []string{"", "PLAIN", "SCRAM-SHA-256", "SCRAM-SHA-512"} {
		opts, err := baseClientOpts(openConfig{
			broker: "127.0.0.1:9092",
			user:   "u",
			password: "p",
			sasl:   sasl,
			tls:    true,
			ca:     certPEM,
			cert:   certPEM,
			key:    keyPEM,
		})
		if err != nil || len(opts) == 0 {
			t.Fatalf("baseClientOpts(%q) failed: %v", sasl, err)
		}
	}

	if _, err := baseClientOpts(openConfig{broker: "b:9092", user: "u", sasl: "OAUTH_FAKE"}); err == nil {
		t.Fatalf("expected unsupported SASL error")
	}
	if _, err := baseClientOpts(openConfig{broker: "b:9092", tls: true, ca: "bad-pem"}); err == nil {
		t.Fatalf("expected invalid CA error")
	}
	if _, err := baseClientOpts(openConfig{broker: "b:9092", tls: true, cert: "bad", key: "bad"}); err == nil {
		t.Fatalf("expected invalid client cert/key error")
	}

	res := handleCommand(openConfig{broker: "b:9092", user: "u", sasl: "NOPE"}, request{Operation: "topics"})
	if res.Error == "" {
		t.Fatalf("expected error from handleCommand with bad SASL")
	}
	res = handleCommand(openConfig{broker: "127.0.0.1:9092"}, request{Operation: "unknownOp"})
	if res.Error == "" {
		t.Fatalf("expected error from unknown kafka operation")
	}
}

func TestValidateResetOffsetRequest(t *testing.T) {
	base := request{
		Operation: "resetOffset",
		Group:     "orders-consumer",
		Topic:     "orders.events",
		Mode:      "earliest",
		Partition: -1,
	}
	if err := validateResetOffsetRequest(base); err != nil {
		t.Fatalf("expected valid earliest request, got %v", err)
	}

	ro := base
	ro.ReadOnly = true
	if err := validateResetOffsetRequest(ro); err == nil {
		t.Fatalf("expected read-only rejection")
	}

	emptyGroup := base
	emptyGroup.Group = "  "
	if err := validateResetOffsetRequest(emptyGroup); err == nil {
		t.Fatalf("expected empty group rejection")
	}

	badTopic := base
	badTopic.Topic = "bad topic!"
	if err := validateResetOffsetRequest(badTopic); err == nil {
		t.Fatalf("expected invalid topic rejection")
	}

	badPart := base
	badPart.Partition = -2
	if err := validateResetOffsetRequest(badPart); err == nil {
		t.Fatalf("expected partition < -1 rejection")
	}

	badMode := base
	badMode.Mode = "rewind"
	if err := validateResetOffsetRequest(badMode); err == nil {
		t.Fatalf("expected invalid mode rejection")
	}

	tsBad := base
	tsBad.Mode = "timestamp"
	tsBad.TimestampMs = -10
	if err := validateResetOffsetRequest(tsBad); err == nil {
		t.Fatalf("expected negative timestampMs rejection")
	}
	tsOK := tsBad
	tsOK.TimestampMs = 1700000000000
	if err := validateResetOffsetRequest(tsOK); err != nil {
		t.Fatalf("expected valid timestamp request, got %v", err)
	}

	offBad := base
	offBad.Mode = "offset"
	offBad.Offset = -1
	if err := validateResetOffsetRequest(offBad); err == nil {
		t.Fatalf("expected negative offset rejection")
	}
	offOK := offBad
	offOK.Offset = 42
	if err := validateResetOffsetRequest(offOK); err != nil {
		t.Fatalf("expected valid offset request, got %v", err)
	}

	res := handleCommand(openConfig{broker: "127.0.0.1:9092"}, ro)
	if res.Error == "" {
		t.Fatalf("expected handleCommand read-only rejection for resetOffset")
	}
}

func TestResolveResetPartitionOffset(t *testing.T) {
	if got, err := resolveResetPartitionOffset("earliest", 0, 10, 50, -1, false); err != nil || got != 10 {
		t.Fatalf("earliest expected 10, got %d (%v)", got, err)
	}
	if got, err := resolveResetPartitionOffset("latest", 0, 10, 50, -1, false); err != nil || got != 50 {
		t.Fatalf("latest expected 50, got %d (%v)", got, err)
	}
	if got, err := resolveResetPartitionOffset("timestamp", 0, 10, 50, 25, true); err != nil || got != 25 {
		t.Fatalf("timestamp expected 25, got %d (%v)", got, err)
	}
	if got, err := resolveResetPartitionOffset("timestamp", 0, 10, 50, 5, true); err != nil || got != 10 {
		t.Fatalf("timestamp clamp low expected 10, got %d (%v)", got, err)
	}
	if got, err := resolveResetPartitionOffset("timestamp", 0, 10, 50, 99, true); err != nil || got != 50 {
		t.Fatalf("timestamp clamp high expected 50, got %d (%v)", got, err)
	}
	if _, err := resolveResetPartitionOffset("timestamp", 0, 10, 50, 25, false); err == nil {
		t.Fatalf("expected error when timestamp offset missing")
	}
	if got, err := resolveResetPartitionOffset("offset", 30, 10, 50, -1, false); err != nil || got != 30 {
		t.Fatalf("offset expected 30, got %d (%v)", got, err)
	}
	if _, err := resolveResetPartitionOffset("offset", 5, 10, 50, -1, false); err == nil {
		t.Fatalf("expected error for offset below start")
	}
	if _, err := resolveResetPartitionOffset("offset", 51, 10, 50, -1, false); err == nil {
		t.Fatalf("expected error for offset above end")
	}
}

func TestValidateReplayDlqRequestAndBuildRecord(t *testing.T) {
	base := request{
		Operation:   "replayDlq",
		SourceTopic: "orders.dlq",
		TargetTopic: "orders.events",
		MaxMessages: 50,
		Partition:   -1,
	}
	if err := validateReplayDlqRequest(base); err != nil {
		t.Fatalf("expected valid replayDlq request, got %v", err)
	}

	ro := base
	ro.ReadOnly = true
	if err := validateReplayDlqRequest(ro); err == nil {
		t.Fatalf("expected read-only rejection")
	}

	sameTopic := base
	sameTopic.TargetTopic = base.SourceTopic
	if err := validateReplayDlqRequest(sameTopic); err == nil {
		t.Fatalf("expected self-replay rejection")
	}

	emptySrc := base
	emptySrc.SourceTopic = ""
	if err := validateReplayDlqRequest(emptySrc); err == nil {
		t.Fatalf("expected empty source topic rejection")
	}

	emptyDst := base
	emptyDst.TargetTopic = ""
	if err := validateReplayDlqRequest(emptyDst); err == nil {
		t.Fatalf("expected empty target topic rejection")
	}

	zeroMax := base
	zeroMax.MaxMessages = 0
	if err := validateReplayDlqRequest(zeroMax); err == nil {
		t.Fatalf("expected maxMessages=0 rejection")
	}

	overMax := base
	overMax.MaxMessages = 501
	if err := validateReplayDlqRequest(overMax); err == nil {
		t.Fatalf("expected maxMessages=501 rejection")
	}

	negFrom := int64(-3)
	badFrom := base
	badFrom.FromOffset = &negFrom
	if err := validateReplayDlqRequest(badFrom); err == nil {
		t.Fatalf("expected negative fromOffset rejection")
	}

	okFrom := int64(0)
	goodFrom := base
	goodFrom.FromOffset = &okFrom
	if err := validateReplayDlqRequest(goodFrom); err != nil {
		t.Fatalf("expected valid fromOffset=0, got %v", err)
	}

	res := handleCommand(openConfig{broker: "127.0.0.1:9092"}, sameTopic)
	if res.Error == "" {
		t.Fatalf("expected handleCommand self-replay rejection")
	}

	srcRec := &kgo.Record{
		Topic:     "orders.dlq",
		Partition: 2,
		Offset:    99,
		Key:       []byte("k1"),
		Value:     []byte("{\"id\":1}"),
		Headers:   []kgo.RecordHeader{{Key: "trace-id", Value: []byte("abc")}},
	}
	dstRec := buildReplayedRecord("orders.events", srcRec)
	if dstRec.Topic != "orders.events" || string(dstRec.Key) != "k1" || string(dstRec.Value) != "{\"id\":1}" {
		t.Fatalf("unexpected replayed record: %#v", dstRec)
	}
	if len(dstRec.Headers) != 2 {
		t.Fatalf("expected 2 headers, got %d", len(dstRec.Headers))
	}
	if dstRec.Headers[0].Key != "trace-id" || string(dstRec.Headers[0].Value) != "abc" {
		t.Fatalf("existing header not preserved: %#v", dstRec.Headers[0])
	}
	if dstRec.Headers[1].Key != replayFromHeaderKey || string(dstRec.Headers[1].Value) != "orders.dlq:2:99" {
		t.Fatalf("unexpected replay origin header: %#v", dstRec.Headers[1])
	}
}
