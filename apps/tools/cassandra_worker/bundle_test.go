package main

import (
	"archive/zip"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"math/big"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func makeSelfSignedPair(t *testing.T) (certPEM, keyPEM []byte) {
	t.Helper()
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("GenerateKey: %v", err)
	}
	tmpl := &x509.Certificate{
		SerialNumber: big.NewInt(1),
		Subject:      pkix.Name{CommonName: "test.cassandra.local"},
		NotBefore:    time.Now().Add(-time.Hour),
		NotAfter:     time.Now().Add(time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature | x509.KeyUsageCertSign,
		IsCA:         true,
	}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &priv.PublicKey, priv)
	if err != nil {
		t.Fatalf("CreateCertificate: %v", err)
	}
	keyDER, err := x509.MarshalECPrivateKey(priv)
	if err != nil {
		t.Fatalf("MarshalECPrivateKey: %v", err)
	}
	certPEM = pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der})
	keyPEM = pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER})
	return certPEM, keyPEM
}

func TestSessionDirectives(t *testing.T) {
	k, a, ok := parseSessionDirective("  consistency quorum; ")
	if !ok || k != "consistency" || a != "QUORUM" {
		t.Fatalf("unexpected consistency directive: %q %q %v", k, a, ok)
	}
	k, a, ok = parseSessionDirective("TRACING on")
	if !ok || k != "tracing" || a != "ON" {
		t.Fatalf("unexpected tracing directive: %q %q %v", k, a, ok)
	}
	k, a, ok = parseSessionDirective("TRACING OFF;")
	if !ok || k != "tracing" || a != "OFF" {
		t.Fatalf("unexpected tracing off directive: %q %q %v", k, a, ok)
	}
	if _, _, ok := parseSessionDirective("SELECT * FROM users"); ok {
		t.Fatalf("SELECT must not match session directive")
	}
}

func TestBuildTLSConfigAndBundle(t *testing.T) {
	certPEM, keyPEM := makeSelfSignedPair(t)

	// Unpaired mTLS cert/key must fail
	if _, err := buildTLSConfig(openSpec{tls: true, clientCert: string(certPEM)}); err == nil {
		t.Fatalf("expected error when only clientCert is set")
	}

	// Paired mTLS + serverName succeeds
	cfg, err := buildTLSConfig(openSpec{
		tls:        true,
		ca:         string(certPEM),
		clientCert: string(certPEM),
		clientKey:  string(keyPEM),
		serverName: "db.example.com",
		verifyPeer: true,
	})
	if err != nil || cfg.ServerName != "db.example.com" || len(cfg.Certificates) != 1 || cfg.RootCAs == nil {
		t.Fatalf("unexpected mTLS config: err=%v cfg=%+v", err, cfg)
	}

	// Synthetic Astra Secure Connect Bundle zip
	zipPath := filepath.Join(t.TempDir(), "secure-connect-demo.zip")
	f, err := os.Create(zipPath)
	if err != nil {
		t.Fatalf("Create zip: %v", err)
	}
	zw := zip.NewWriter(f)
	add := func(name string, data []byte) {
		w, err := zw.Create(name)
		if err != nil {
			t.Fatalf("zw.Create(%s): %v", name, err)
		}
		if _, err := w.Write(data); err != nil {
			t.Fatalf("w.Write(%s): %v", name, err)
		}
	}
	add("config.json", []byte(`{"host":"astra.example.com","cql_port":29042}`))
	add("ca.crt", certPEM)
	add("cert", certPEM)
	add("key", keyPEM)
	if err := zw.Close(); err != nil {
		t.Fatalf("zw.Close: %v", err)
	}
	if err := f.Close(); err != nil {
		t.Fatalf("f.Close: %v", err)
	}

	host, port, bcfg, err := loadSecureConnectBundle(zipPath)
	if err != nil {
		t.Fatalf("loadSecureConnectBundle failed: %v", err)
	}
	if host != "astra.example.com" || port != 29042 || bcfg.ServerName != "astra.example.com" || len(bcfg.Certificates) != 1 {
		t.Fatalf("unexpected bundle output: host=%q port=%d server=%q certs=%d", host, port, bcfg.ServerName, len(bcfg.Certificates))
	}

	// Reject missing config.json
	badZip := filepath.Join(t.TempDir(), "bad.zip")
	bf, _ := os.Create(badZip)
	bzw := zip.NewWriter(bf)
	_ = bzw.Close()
	_ = bf.Close()
	if _, _, _, err := loadSecureConnectBundle(badZip); err == nil {
		t.Fatalf("expected error on bundle missing config.json")
	}
}
