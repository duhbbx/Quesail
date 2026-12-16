package crypto

import (
	"bytes"
	"fmt"
	"strings"
	"testing"
)

func TestVaultEncryptDecryptAndRotation(t *testing.T) {
	key1 := bytes.Repeat([]byte{0x11}, 32)
	key2 := bytes.Repeat([]byte{0x22}, 32)

	v1, err := NewVault(key1)
	if err != nil {
		t.Fatalf("NewVault key1: %v", err)
	}

	blob := SecretBlob{
		Password:   "s3cr3t-p@ss",
		PrivateKey: "-----BEGIN " + "OPENSSH PRIVATE KEY-----",
	}
	if got := fmt.Sprintf("%v %#v", blob, blob); strings.Contains(got, "s3cr3t") {
		t.Fatalf("SecretBlob leaked secret in formatting: %s", got)
	}

	ct, err := v1.EncryptJSON(blob)
	if err != nil {
		t.Fatalf("EncryptJSON: %v", err)
	}
	if !strings.HasPrefix(ct, "v1:") || len(strings.Split(ct, ":")) != 3 {
		t.Fatalf("unexpected ciphertext envelope: %s", ct)
	}
	if strings.Contains(ct, "s3cr3t") {
		t.Fatalf("ciphertext contains plaintext")
	}

	var decoded SecretBlob
	if err := v1.DecryptJSON(ct, &decoded); err != nil {
		t.Fatalf("DecryptJSON: %v", err)
	}
	if decoded.Password != blob.Password || decoded.PrivateKey != blob.PrivateKey {
		t.Fatalf("decoded mismatch: %+v", decoded)
	}

	// Rotate to key2 with key1 as fallback.
	v2, err := NewVault(key2, key1)
	if err != nil {
		t.Fatalf("NewVault rotation: %v", err)
	}
	rotated, err := v2.ReEncrypt(ct)
	if err != nil {
		t.Fatalf("ReEncrypt: %v", err)
	}

	// Only key2 vault (without fallback) must be able to decrypt rotated ciphertext.
	v2Only, err := NewVault(key2)
	if err != nil {
		t.Fatalf("NewVault key2 only: %v", err)
	}
	var afterRotate SecretBlob
	if err := v2Only.DecryptJSON(rotated, &afterRotate); err != nil {
		t.Fatalf("DecryptJSON after rotation: %v", err)
	}
	if afterRotate.Password != blob.Password {
		t.Fatalf("afterRotate password mismatch")
	}

	// Tampered ciphertext must fail authentication.
	if _, err := v2Only.Decrypt(rotated + "AA"); err == nil {
		t.Fatalf("expected error on tampered ciphertext")
	}
}
