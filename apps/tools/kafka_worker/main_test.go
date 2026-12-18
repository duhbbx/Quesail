package main

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/pem"
	"math/big"
	"testing"
	"time"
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
