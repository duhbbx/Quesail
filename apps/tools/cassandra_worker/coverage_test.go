package main

import (
	"archive/zip"
	"bytes"
	"crypto/tls"
	"encoding/json"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/gocql/gocql"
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

func makeZipFile(t *testing.T, name string, entries map[string][]byte) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), name)
	f, err := os.Create(path)
	if err != nil {
		t.Fatal(err)
	}
	zw := zip.NewWriter(f)
	for k, v := range entries {
		w, err := zw.Create(k)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(v); err != nil {
			t.Fatal(err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := f.Close(); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestParseSerialConsistency(t *testing.T) {
	cases := []struct {
		in   string
		want gocql.SerialConsistency
		ok   bool
	}{
		{"", 0, false},
		{"QUORUM", 0, false},
		{"INVALID", 0, false},
		{"SERIAL", gocql.Serial, true},
		{" serial ", gocql.Serial, true},
		{"LOCAL_SERIAL", gocql.LocalSerial, true},
		{"local_serial", gocql.LocalSerial, true},
	}
	for _, tc := range cases {
		got, ok := parseSerialConsistency(tc.in)
		if ok != tc.ok || got != tc.want {
			t.Fatalf("parseSerialConsistency(%q) = (%v, %v), want (%v, %v)", tc.in, got, ok, tc.want, tc.ok)
		}
	}
}

func TestDecodeVectorBytesAllTypes(t *testing.T) {
	if v, ok := decodeVectorBytes("anything", nil); !ok || len(v.([]float32)) != 0 {
		t.Fatalf("empty data should return empty []float32, got %#v ok=%v", v, ok)
	}
	if v, ok := decodeVectorBytes("org.example.Blob", []byte{1, 2, 3, 4}); ok || v != nil {
		t.Fatalf("non-vector type should return nil,false; got %#v ok=%v", v, ok)
	}

	// DoubleType: [1.5, -2.25] big-endian IEEE 754 float64
	dblBytes := []byte{
		0x3f, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0xc0, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}
	dv, ok := decodeVectorBytes("VectorType(DoubleType, 2)", dblBytes)
	if !ok {
		t.Fatalf("expected DoubleType vector decode")
	}
	ds := dv.([]float64)
	if len(ds) != 2 || ds[0] != 1.5 || ds[1] != -2.25 {
		t.Fatalf("unexpected DoubleType vector: %#v", ds)
	}

	// Int32Type: [7, -3]
	i32Bytes := []byte{0, 0, 0, 7, 0xff, 0xff, 0xff, 0xfd}
	iv, ok := decodeVectorBytes("VectorType(Int32Type, 2)", i32Bytes)
	if !ok {
		t.Fatalf("expected Int32Type vector decode")
	}
	i32s := iv.([]int32)
	if len(i32s) != 2 || i32s[0] != 7 || i32s[1] != -3 {
		t.Fatalf("unexpected Int32Type vector: %#v", i32s)
	}

	// LongType: [1, -1]
	i64Bytes := []byte{
		0, 0, 0, 0, 0, 0, 0, 1,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	}
	lv, ok := decodeVectorBytes("VectorType(LongType, 2)", i64Bytes)
	if !ok {
		t.Fatalf("expected LongType vector decode")
	}
	i64s := lv.([]int64)
	if len(i64s) != 2 || i64s[0] != 1 || i64s[1] != -1 {
		t.Fatalf("unexpected LongType vector: %#v", i64s)
	}

	// Misaligned and unknown element types fall through
	if _, ok := decodeVectorBytes("VectorType(FloatType, 2)", []byte{1, 2, 3}); ok {
		t.Fatalf("misaligned FloatType should fail")
	}
	if _, ok := decodeVectorBytes("VectorType(DoubleType, 1)", []byte{1, 2, 3, 4}); ok {
		t.Fatalf("misaligned DoubleType should fail")
	}
	if _, ok := decodeVectorBytes("VectorType(Int32Type, 1)", []byte{1, 2}); ok {
		t.Fatalf("misaligned Int32Type should fail")
	}
	if _, ok := decodeVectorBytes("VectorType(LongType, 1)", []byte{1, 2, 3, 4}); ok {
		t.Fatalf("misaligned LongType should fail")
	}
	if _, ok := decodeVectorBytes("VectorType(UTF8Type, 1)", []byte{1, 2, 3, 4}); ok {
		t.Fatalf("unsupported vector element type should fail")
	}

	// UnmarshalCQL with empty customSpec falls back to info.Custom()
	dec := &customCellDecoder{}
	ti := gocql.NewNativeType(4, gocql.TypeCustom, "VectorType(Int32Type, 2)")
	if err := dec.UnmarshalCQL(ti, i32Bytes); err != nil {
		t.Fatalf("UnmarshalCQL failed: %v", err)
	}
	if got := dec.value.([]int32); len(got) != 2 || got[0] != 7 || got[1] != -3 {
		t.Fatalf("unexpected customSpec fallback decode: %#v", dec.value)
	}
}

func TestAllocateRowHoldersAndTraceHelpers(t *testing.T) {
	if holders, err := allocateRowHolders(nil); err != nil || len(holders) != 0 {
		t.Fatalf("expected empty holders, got %#v err=%v", holders, err)
	}
	if _, err := allocateRowHolders([]gocql.ColumnInfo{{Name: "broken"}}); err == nil {
		t.Fatalf("expected error for nil TypeInfo")
	}

	cols := []gocql.ColumnInfo{
		{Name: "id", TypeInfo: gocql.NewNativeType(4, gocql.TypeUUID, "")},
		{Name: "name", TypeInfo: gocql.NewNativeType(4, gocql.TypeText, "")},
		{Name: "vec", TypeInfo: gocql.NewNativeType(4, gocql.TypeCustom, "VectorType(FloatType, 2)")},
	}
	holders, err := allocateRowHolders(cols)
	if err != nil || len(holders) != 3 {
		t.Fatalf("allocateRowHolders failed: len=%d err=%v", len(holders), err)
	}
	if dec, ok := holders[2].(*customCellDecoder); !ok || dec.customSpec != "VectorType(FloatType, 2)" {
		t.Fatalf("expected customCellDecoder for TypeCustom, got %#v", holders[2])
	}

	// memTracer ignores empty slices and invalid lengths don't decode to a UUID.
	// Note: memTracer.Trace latches the first non-empty slice regardless of length,
	// so test invalid-length and valid first-wins behavior on separate instances.
	trBad := &memTracer{}
	trBad.Trace(nil)
	if _, ok := trBad.uuid(); ok {
		t.Fatalf("expected no uuid before Trace")
	}
	trBad.Trace([]byte{1, 2, 3})
	if _, ok := trBad.uuid(); ok {
		t.Fatalf("expected no uuid for non-16-byte trace ID")
	}
	tr := &memTracer{}
	u1 := gocql.TimeUUID()
	u2 := gocql.TimeUUID()
	tr.Trace(u1.Bytes())
	tr.Trace(u2.Bytes())
	got, ok := tr.uuid()
	if !ok || got != u1 {
		t.Fatalf("expected first UUID preserved: got=%v ok=%v want=%v", got, ok, u1)
	}

	// normalizeTraceMap formats UUID, net.IP, time.Time, and passes primitives through
	ts := time.Date(2026, 5, 1, 12, 30, 0, 0, time.UTC)
	norm := normalizeTraceMap(map[string]any{
		"session_id":  u1,
		"coordinator": net.ParseIP("10.0.0.7"),
		"started_at":  ts,
		"duration":    123,
	})
	if norm["session_id"] != u1.String() || norm["coordinator"] != "10.0.0.7" ||
		norm["started_at"] != "2026-05-01T12:30:00.000Z" || norm["duration"] != 123 {
		t.Fatalf("unexpected normalizeTraceMap output: %#v", norm)
	}
}

func TestFormatFloatSlicesAndBoundedEdgeCases(t *testing.T) {
	if s, trunc := boundedUTF8("你好", 1); s != "" || !trunc {
		t.Fatalf("expected empty truncated string for 1-byte budget on 3-byte rune, got %q %v", s, trunc)
	}
	if s, trunc := formatFloatSlice([]float64{1.5, 2.5}, 32); trunc || s != "[1.5, 2.5]" {
		t.Fatalf("unexpected formatFloatSlice: %q trunc=%v", s, trunc)
	}
	if s, trunc := formatFloatSlice(nil, 8); trunc || s != "[]" {
		t.Fatalf("unexpected empty formatFloatSlice: %q trunc=%v", s, trunc)
	}
	if v, trunc, _ := encodeCell([]float32{1.25, 2.5, 3.75, 4.0}, 8); !trunc || v == "" {
		t.Fatalf("expected truncated []float32, got %#v trunc=%v", v, trunc)
	}
	if v, trunc, _ := encodeCell([]float32{}, 8); trunc || v != "[]" {
		t.Fatalf("unexpected empty []float32, got %#v trunc=%v", v, trunc)
	}
	if hosts := resolveContactPoints("", nil); len(hosts) != 0 {
		t.Fatalf("expected empty contact points, got %#v", hosts)
	}
}

func TestBuildTLSConfigAndBundleErrorPaths(t *testing.T) {
	certPEM, keyPEM := makeSelfSignedPair(t)

	// Unpaired key only
	if _, err := buildTLSConfig(openSpec{tls: true, clientKey: string(keyPEM)}); err == nil {
		t.Fatalf("expected error when only clientKey is set")
	}
	// Invalid CA
	if _, err := buildTLSConfig(openSpec{tls: true, ca: "bad-pem"}); err == nil {
		t.Fatalf("expected invalid CA error")
	}
	// Invalid client cert/key pair
	if _, err := buildTLSConfig(openSpec{tls: true, clientCert: "bad-cert", clientKey: "bad-key"}); err == nil {
		t.Fatalf("expected invalid client cert/key error")
	}
	// Minimal TLS config respects verifyPeer and MinVersion
	cfg, err := buildTLSConfig(openSpec{tls: true, verifyPeer: false})
	if err != nil || cfg.MinVersion != tls.VersionTLS12 || !cfg.InsecureSkipVerify {
		t.Fatalf("unexpected minimal TLS config: %+v err=%v", cfg, err)
	}

	// Non-existent bundle
	if _, _, _, err := loadSecureConnectBundle(filepath.Join(t.TempDir(), "missing.zip")); err == nil {
		t.Fatalf("expected error for missing bundle")
	}
	// Invalid config.json syntax
	badJSON := makeZipFile(t, "bad-json.zip", map[string][]byte{
		"config.json": []byte(`{bad`),
	})
	if _, _, _, err := loadSecureConnectBundle(badJSON); err == nil {
		t.Fatalf("expected error for malformed config.json")
	}
	// Missing host in config.json
	noHost := makeZipFile(t, "no-host.zip", map[string][]byte{
		"config.json": []byte(`{"host":"   "}`),
	})
	if _, _, _, err := loadSecureConnectBundle(noHost); err == nil {
		t.Fatalf("expected error for blank host")
	}
	// Missing ca.crt
	noCA := makeZipFile(t, "no-ca.zip", map[string][]byte{
		"config.json": []byte(`{"host":"db.example.com"}`),
	})
	if _, _, _, err := loadSecureConnectBundle(noCA); err == nil {
		t.Fatalf("expected error for missing ca.crt")
	}
	// Invalid ca.crt PEM
	badCA := makeZipFile(t, "bad-ca.zip", map[string][]byte{
		"config.json": []byte(`{"host":"db.example.com","port":9142}`),
		"ca.crt":      []byte("not-a-pem"),
	})
	if _, _, _, err := loadSecureConnectBundle(badCA); err == nil {
		t.Fatalf("expected error for invalid ca.crt")
	}
	// Fallback to config.json port, then default 29042, without client cert/key
	portFallback := makeZipFile(t, "port-fallback.zip", map[string][]byte{
		"nested/config.json": []byte(`{"host":"db.example.com","port":9142}`),
		"nested/ca.crt":      certPEM,
	})
	host, port, tlsCfg, err := loadSecureConnectBundle(portFallback)
	if err != nil || host != "db.example.com" || port != 9142 || len(tlsCfg.Certificates) != 0 {
		t.Fatalf("unexpected port fallback bundle result: host=%q port=%d certs=%d err=%v", host, port, len(tlsCfg.Certificates), err)
	}
	defaultPort := makeZipFile(t, "default-port.zip", map[string][]byte{
		"config.json": []byte(`{"host":"db.example.com"}`),
		"ca.crt":      certPEM,
	})
	if _, port, _, err := loadSecureConnectBundle(defaultPort); err != nil || port != 29042 {
		t.Fatalf("expected default port 29042, got %d err=%v", port, err)
	}
	// Invalid client cert/key inside bundle
	badClient := makeZipFile(t, "bad-client.zip", map[string][]byte{
		"config.json": []byte(`{"host":"db.example.com"}`),
		"ca.crt":      certPEM,
		"cert":        []byte("bad-cert"),
		"key":         keyPEM,
	})
	if _, _, _, err := loadSecureConnectBundle(badClient); err == nil {
		t.Fatalf("expected error for invalid bundle client cert/key")
	}
	// Oversized zip entry rejected by readZipEntryBounded
	oversized := makeZipFile(t, "oversized.zip", map[string][]byte{
		"config.json": bytes.Repeat([]byte(" "), maxBundleEntryBytes+1),
	})
	if _, _, _, err := loadSecureConnectBundle(oversized); err == nil {
		t.Fatalf("expected error for oversized bundle entry")
	}
}

func TestConnectClusterOfflineErrors(t *testing.T) {
	if _, err := connectCluster(openSpec{}); err == nil {
		t.Fatalf("expected empty host error")
	}
	if _, err := connectCluster(openSpec{secureBundle: filepath.Join(t.TempDir(), "missing.zip")}); err == nil {
		t.Fatalf("expected missing bundle error")
	}
	if _, err := connectCluster(openSpec{host: "127.0.0.1", tls: true, clientCert: "only-cert"}); err == nil {
		t.Fatalf("expected unpaired mTLS error")
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"cassandra_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "cassandra" || info["protocolVersion"] != float64(protocolVersion) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != len(workerCapabilities) {
		t.Fatalf("unexpected capabilities payload: %#v", info["capabilities"])
	}

	stdin := strings.Join([]string{
		"",
		"{bad-json",
		`{"operation":"cancel"}`,
		`{"operation":"query","query":"SELECT 1"}`,
		`{"operation":"bogus"}`,
		`{"operation":"open"}`,
		`{"operation":"open","host":"127.0.0.1","consistency":"BOGUS"}`,
		`{"operation":"open","host":"127.0.0.1","tls":true,"ca":"invalid"}`,
	}, "\n") + "\n"
	replies := runMainWithIO(t, []string{"cassandra_worker"}, stdin)
	if len(replies) != 6 {
		t.Fatalf("expected 6 replies, got %d: %#v", len(replies), replies)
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
