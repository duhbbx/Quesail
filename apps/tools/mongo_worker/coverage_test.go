package main

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/json"
	"encoding/pem"
	"math/big"
	"os"
	"strings"
	"testing"
	"time"

	"go.mongodb.org/mongo-driver/v2/bson"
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

func makeSelfSignedCAPEM(t *testing.T) string {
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
	return string(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
}

func TestParseReadPreferenceAllModes(t *testing.T) {
	valid := map[string]string{
		"primary":              "primary",
		" PrimaryPreferred ":   "primaryPreferred",
		"SECONDARY":            "secondary",
		"secondarypreferred":   "secondaryPreferred",
		"nearest":              "nearest",
	}
	if rp, err := parseReadPreference("   "); err != nil || rp != nil {
		t.Fatalf("expected nil readPreference for blank input, got %v err=%v", rp, err)
	}
	for in, want := range valid {
		rp, err := parseReadPreference(in)
		if err != nil || rp == nil || rp.Mode().String() != want {
			t.Fatalf("parseReadPreference(%q) = (%v, %v), want %q", in, rp, err, want)
		}
	}
	if _, err := parseReadPreference("unknown"); err == nil {
		t.Fatalf("expected error for unknown readPreference")
	}
}

func TestBuildMongoClientOptionsBranches(t *testing.T) {
	caPEM := makeSelfSignedCAPEM(t)

	if _, err := buildMongoClientOptions(request{URI: "not-a-mongo-uri"}); err == nil {
		t.Fatalf("expected invalid URI error")
	}

	opts, err := buildMongoClientOptions(request{
		Host:             "127.0.0.1",
		Port:             0,
		User:             "alice",
		Password:         "secret",
		DocumentDB:       true,
		TLS:              true,
		VerifyPeer:       true,
		CA:               caPEM,
		ConnectTimeoutMs: 100,
		SocketTimeoutMs:  200,
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(opts.Hosts) != 1 || opts.Hosts[0] != "127.0.0.1:27017" {
		t.Fatalf("expected default port 27017, got %#v", opts.Hosts)
	}
	if opts.Auth == nil || opts.Auth.AuthSource != "admin" || opts.Auth.Username != "alice" {
		t.Fatalf("unexpected auth config: %#v", opts.Auth)
	}
	if opts.RetryWrites == nil || *opts.RetryWrites {
		t.Fatalf("expected RetryWrites=false for DocumentDB")
	}
	if opts.TLSConfig == nil || opts.TLSConfig.RootCAs == nil || opts.TLSConfig.InsecureSkipVerify {
		t.Fatalf("unexpected TLS config: %#v", opts.TLSConfig)
	}

	optsCustom, err := buildMongoClientOptions(request{
		Host:       "127.0.0.1",
		User:       "bob",
		AuthSource: "appdb",
		TLS:        true,
		VerifyPeer: false,
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if optsCustom.Auth == nil || optsCustom.Auth.AuthSource != "appdb" {
		t.Fatalf("expected custom authSource appdb, got %#v", optsCustom.Auth)
	}
	if optsCustom.TLSConfig == nil || !optsCustom.TLSConfig.InsecureSkipVerify {
		t.Fatalf("expected InsecureSkipVerify=true")
	}
}

func TestExtractWriteErrorEdgeCases(t *testing.T) {
	cases := []struct {
		name string
		doc  bson.D
		want string
	}{
		{"emptyWriteErrors", bson.D{{Key: "writeErrors", Value: bson.A{}}}, ""},
		{"nonArrayWriteErrors", bson.D{{Key: "writeErrors", Value: "oops"}}, ""},
		{"nonDocElement", bson.D{{Key: "writeErrors", Value: bson.A{"oops"}}}, ""},
		{"nonStringErrmsg", bson.D{{Key: "writeErrors", Value: bson.A{bson.D{{Key: "errmsg", Value: 123}}}}}, ""},
		{"wceMissingErrmsg", bson.D{{Key: "writeConcernError", Value: bson.D{{Key: "code", Value: 64}}}}, ""},
		{"bothPresentPrefersWriteErrors", bson.D{
			{Key: "writeErrors", Value: bson.A{bson.D{{Key: "errmsg", Value: "first"}}}},
			{Key: "writeConcernError", Value: bson.D{{Key: "errmsg", Value: "second"}}},
		}, "first"},
		{"longMessageClipped", bson.D{
			{Key: "writeErrors", Value: bson.A{bson.D{{Key: "errmsg", Value: strings.Repeat("x", 3000)}}}},
		}, strings.Repeat("x", 2048)},
	}
	for _, tc := range cases {
		raw, err := bson.Marshal(tc.doc)
		if err != nil {
			t.Fatalf("%s marshal failed: %v", tc.name, err)
		}
		if got := extractWriteError(raw); got != tc.want {
			t.Fatalf("%s: got len=%d %q, want len=%d %q", tc.name, len(got), got, len(tc.want), tc.want)
		}
	}

	if got, trunc := boundedUTF8("你好", 1); got != "" || !trunc {
		t.Fatalf("expected empty clipped utf8 string, got %q %v", got, trunc)
	}
	if out := ensureCommandFirst(bson.D{{Key: "a", Value: 1}}, ""); len(out) != 1 || out[0].Key != "a" {
		t.Fatalf("expected unchanged doc for empty commandName")
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if res := handleCommandWithContext(ctx, nil, request{Command: `[{"ping":1}]`}); res.Error == "" {
		t.Fatalf("expected invalid ExtJSON document error for array")
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"mongo_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "mongo" || info["protocolVersion"] != float64(protocolVersion) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != len(workerCapabilities) {
		t.Fatalf("unexpected capabilities payload: %#v", info["capabilities"])
	}

	stdin := strings.Join([]string{
		"",
		"{bad-json",
		`{"operation":"cancel"}`,
		`{"operation":"command","command":"{\"ping\":1}"}`,
		`{"operation":"bogus"}`,
		`{"operation":"open","uri":"bad-uri"}`,
		`{"operation":"open","host":"127.0.0.1","readPreference":"invalid"}`,
		`{"operation":"open","host":"127.0.0.1","tls":true,"ca":"invalid"}`,
	}, "\n") + "\n"
	replies := runMainWithIO(t, []string{"mongo_worker"}, stdin)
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
