package main

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/json"
	"encoding/pem"
	"math/big"
	"net"
	"strings"
	"testing"
	"time"

	"github.com/gocql/gocql"
	"gopkg.in/inf.v0"
)

func TestParseConsistency(t *testing.T) {
	cases := []struct {
		in   string
		want gocql.Consistency
		err  bool
	}{
		{"", gocql.LocalOne, false},
		{"LOCAL_ONE", gocql.LocalOne, false},
		{"ANY", gocql.Any, false},
		{"one", gocql.One, false},
		{"TWO", gocql.Two, false},
		{"THREE", gocql.Three, false},
		{"QUORUM", gocql.Quorum, false},
		{"LOCAL_QUORUM", gocql.LocalQuorum, false},
		{"EACH_QUORUM", gocql.EachQuorum, false},
		{"SERIAL", gocql.LocalQuorum, false},
		{"LOCAL_SERIAL", gocql.LocalQuorum, false},
		{"ALL", gocql.All, false},
		{"INVALID", gocql.LocalOne, true},
	}
	for _, tc := range cases {
		c, err := parseConsistency(tc.in)
		if (err != nil) != tc.err {
			t.Fatalf("parseConsistency(%q) err=%v wantErr=%v", tc.in, err, tc.err)
		}
		if !tc.err && c != tc.want {
			t.Fatalf("parseConsistency(%q)=%v want %v", tc.in, c, tc.want)
		}
	}
}

func TestBoundedUTF8AndDecodeParam(t *testing.T) {
	if got, trunc := boundedUTF8("abc", 0); got != "abc" || trunc {
		t.Fatalf("unexpected non-positive maxBytes result: %q %v", got, trunc)
	}
	if got, trunc := boundedUTF8("你好世界", 4); got != "你" || !trunc {
		t.Fatalf("unexpected utf8 boundary result: %q %v", got, trunc)
	}

	if v, err := decodeParam(nil); err != nil || v != nil {
		t.Fatalf("decodeParam(nil) = (%v, %v)", v, err)
	}
	if v, err := decodeParam(true); err != nil || v != true {
		t.Fatalf("decodeParam(bool) = (%v, %v)", v, err)
	}
	if v, err := decodeParam(float64(3.5)); err != nil || v != 3.5 {
		t.Fatalf("decodeParam(float64) = (%v, %v)", v, err)
	}
	if v, err := decodeParam("hello"); err != nil || v != "hello" {
		t.Fatalf("decodeParam(string) = (%v, %v)", v, err)
	}
	if v, err := decodeParam(map[string]any{"integer": "-42"}); err != nil || v != int64(-42) {
		t.Fatalf("decodeParam(integer) = (%v, %v)", v, err)
	}
	if _, err := decodeParam(map[string]any{"integer": "bad"}); err == nil {
		t.Fatalf("expected error on bad integer")
	}
	if v, err := decodeParam(map[string]any{"uinteger": "99"}); err != nil || v != int64(99) {
		t.Fatalf("decodeParam(uinteger) = (%v, %v)", v, err)
	}
	if _, err := decodeParam(map[string]any{"uinteger": "bad"}); err == nil {
		t.Fatalf("expected error on bad uinteger")
	}
	if v, err := decodeParam(map[string]any{"bytes": "YWJj"}); err != nil || string(v.([]byte)) != "abc" {
		t.Fatalf("decodeParam(bytes) = (%v, %v)", v, err)
	}
	if _, err := decodeParam(map[string]any{"bytes": "!!!"}); err == nil {
		t.Fatalf("expected error on bad base64")
	}
	raw := []int{1, 2}
	if v, err := decodeParam(raw); err != nil || v == nil {
		t.Fatalf("decodeParam(slice) = (%v, %v)", v, err)
	}
}

func TestEncodeCellTypesAndUseRegex(t *testing.T) {
	if !useKeyspaceRe.MatchString(`USE "my_ks";`) {
		t.Fatalf("expected USE keyspace match")
	}

	if v, trunc, sz := encodeCell(nil, 64); v != nil || trunc || sz != 0 {
		t.Fatalf("nil cell mismatch: %v %v %d", v, trunc, sz)
	}
	for _, sample := range []any{
		true, int8(1), int16(2), int(3), int32(4), float32(1.5), float64(2.5),
		net.ParseIP("127.0.0.1"), time.Unix(1700000000, 0).UTC(),
		gocql.Duration{Months: 1, Days: 2, Nanoseconds: 3},
		map[string]int{"k": 1},
		func() {}, // hits json.Marshal error fallback
	} {
		v, _, _ := encodeCell(sample, 64)
		if v == nil {
			t.Fatalf("expected non-nil encoded cell for %T", sample)
		}
	}

	u := gocql.TimeUUID()
	if v, trunc, _ := encodeCell(u, 64); trunc || v != u.String() {
		t.Fatalf("uuid cell mismatch: %v %v", v, trunc)
	}

	v, trunc, _ := encodeCell(int64(9007199254740993), 64)
	if trunc || v.(map[string]string)["integer"] != "9007199254740993" {
		t.Fatalf("unexpected encoded int64: %#v", v)
	}
	v, trunc, _ = encodeCell(uint64(1844674407370955161), 64)
	if trunc || v.(map[string]string)["uinteger"] != "1844674407370955161" {
		t.Fatalf("unexpected encoded uint64: %#v", v)
	}

	v, trunc, _ = encodeCell("abcdef", 3)
	if !trunc || v != "abc" {
		t.Fatalf("unexpected string truncation: %v %v", v, trunc)
	}
	v, trunc, _ = encodeCell([]byte("abcdef"), 3)
	if !trunc || v.(map[string]string)["bytes"] != "YWJj" {
		t.Fatalf("unexpected bytes truncation: %#v", v)
	}

	var nilBig *big.Int
	if v, _, _ := encodeCell(nilBig, 64); v != nil {
		t.Fatalf("expected nil for nil *big.Int")
	}
	if v, trunc, _ := encodeCell(big.NewInt(123456), 3); !trunc || v != "123" {
		t.Fatalf("unexpected *big.Int result: %v %v", v, trunc)
	}
	var nilDec *inf.Dec
	if v, _, _ := encodeCell(nilDec, 64); v != nil {
		t.Fatalf("expected nil for nil *inf.Dec")
	}
	if v, trunc, _ := encodeCell(inf.NewDec(12345, 2), 4); !trunc || v != "123." {
		t.Fatalf("unexpected *inf.Dec result: %v %v", v, trunc)
	}
}

func TestConnectClusterValidationErrors(t *testing.T) {
	if _, err := connectCluster(openSpec{host: "127.0.0.1", consistency: "BOGUS"}); err == nil {
		t.Fatalf("expected consistency error")
	}
	if _, err := connectCluster(openSpec{host: "127.0.0.1", tls: true, ca: "not-a-pem"}); err == nil {
		t.Fatalf("expected invalid CA error")
	}
	// Generate valid self-signed PEM to exercise TLS setup path with unreachable closed port
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	tmpl := x509.Certificate{SerialNumber: big.NewInt(1), NotAfter: time.Now().Add(time.Hour)}
	der, err := x509.CreateCertificate(rand.Reader, &tmpl, &tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatal(err)
	}
	caPEM := string(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
	_ = json.Valid([]byte(`{}`))
	if _, err := connectCluster(openSpec{
		host:             "127.0.0.1",
		port:             1,
		user:             "u",
		password:         "p",
		keyspace:         "ks",
		tls:              true,
		ca:               caPEM,
		connectTimeoutMs: 1000,
		readTimeoutMs:    1000,
	}); err == nil || !strings.Contains(err.Error(), "") {
		t.Fatalf("expected dial error for port 1")
	}
}

func TestResolveContactPointsAndVectorDecode(t *testing.T) {
	hosts := resolveContactPoints("10.0.0.1, 10.0.0.2", []string{"10.0.0.2", "10.0.0.3", "  "})
	if len(hosts) != 3 || hosts[0] != "10.0.0.1" || hosts[1] != "10.0.0.2" || hosts[2] != "10.0.0.3" {
		t.Fatalf("unexpected contact points: %#v", hosts)
	}

	// [1.0, -2.5, 0.25] big-endian IEEE 754 float32
	vecBytes := []byte{
		0x3f, 0x80, 0x00, 0x00,
		0xc0, 0x20, 0x00, 0x00,
		0x3e, 0x80, 0x00, 0x00,
	}
	dec := &customCellDecoder{
		customSpec: "org.apache.cassandra.db.marshal.VectorType(org.apache.cassandra.db.marshal.FloatType, 3)",
	}
	if err := dec.UnmarshalCQL(gocql.NewNativeType(4, gocql.TypeCustom, dec.customSpec), vecBytes); err != nil {
		t.Fatalf("UnmarshalCQL failed: %v", err)
	}
	cell, trunc, _ := encodeCell(dec.value, 128)
	if trunc || cell != "[1, -2.5, 0.25]" {
		t.Fatalf("unexpected encoded vector cell: %#v (trunc=%v)", cell, trunc)
	}

	// Null vector cell
	if err := dec.UnmarshalCQL(gocql.NewNativeType(4, gocql.TypeCustom, dec.customSpec), nil); err != nil {
		t.Fatalf("UnmarshalCQL nil failed: %v", err)
	}
	if !dec.isNull || dec.value != nil {
		t.Fatalf("expected nil decoded value, got isNull=%v value=%#v", dec.isNull, dec.value)
	}

	// Unknown custom type falls back to hex
	unknown := &customCellDecoder{customSpec: "org.example.CustomType"}
	if err := unknown.UnmarshalCQL(gocql.NewNativeType(4, gocql.TypeCustom, unknown.customSpec), []byte{0xab, 0xcd}); err != nil {
		t.Fatalf("UnmarshalCQL custom failed: %v", err)
	}
	if unknown.value != "0xabcd" {
		t.Fatalf("expected hex fallback 0xabcd, got %#v", unknown.value)
	}

	// []float64 formatting and truncation
	f64Cell, f64Trunc, _ := encodeCell([]float64{1.25, 2.5}, 8)
	if !f64Trunc || f64Cell == "" {
		t.Fatalf("expected truncated float64 slice, got %#v (trunc=%v)", f64Cell, f64Trunc)
	}

	// memTracer captures first 16-byte trace ID
	u := gocql.TimeUUID()
	tr := &memTracer{}
	tr.Trace(u.Bytes())
	got, ok := tr.uuid()
	if !ok || got != u {
		t.Fatalf("memTracer mismatch: got=%v ok=%v want=%v", got, ok, u)
	}

	// Capabilities include Phase 1 markers
	wantCaps := map[string]bool{"tracing": false, "per_query_consistency": false, "multi_host": false}
	for _, capName := range workerCapabilities {
		if _, ok := wantCaps[capName]; ok {
			wantCaps[capName] = true
		}
	}
	for k, seen := range wantCaps {
		if !seen {
			t.Fatalf("missing capability %q in %#v", k, workerCapabilities)
		}
	}

	// Response JSON round-trip includes trace fields
	payload, err := json.Marshal(response{TraceID: u.String(), TraceSession: map[string]any{"duration": 42}, TraceEvents: []map[string]any{{"activity": "Executing"}}})
	if err != nil || !strings.Contains(string(payload), "traceEvents") {
		t.Fatalf("unexpected trace response json: %s err=%v", string(payload), err)
	}
}
