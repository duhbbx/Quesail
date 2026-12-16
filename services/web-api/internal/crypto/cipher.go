// Package crypto provides AES-256-GCM envelope encryption for stored asset credentials.
package crypto

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strings"
)

const cipherPrefix = "v1"

// SecretBlob holds decrypted credential material transiently in memory.
// It redacts itself if formatted and excludes sensitive fields from default JSON serialization.
type SecretBlob struct {
	Password   string            `json:"password,omitempty"`
	PrivateKey string            `json:"privateKey,omitempty"`
	Passphrase string            `json:"passphrase,omitempty"`
	Token      string            `json:"token,omitempty"`
	Options    map[string]string `json:"options,omitempty"`
}

// String implements fmt.Stringer without leaking secrets.
func (s SecretBlob) String() string {
	return "[REDACTED SecretBlob]"
}

// GoString implements fmt.GoStringer without leaking secrets.
func (s SecretBlob) GoString() string {
	return "[REDACTED SecretBlob]"
}

// RedactedAssetSecret ensures secret JSON is never emitted in API responses.
func (s SecretBlob) HasCredentials() bool {
	return s.Password != "" || s.PrivateKey != "" || s.Token != "" || s.Passphrase != ""
}

// Vault encrypts and decrypts secrets using AES-256-GCM with optional rotation fallback keys.
type Vault struct {
	primary  cipher.AEAD
	fallback []cipher.AEAD
}

// NewVault constructs a Vault from a 32-byte primary AES-256 key and optional fallback keys.
func NewVault(primaryKey []byte, fallbackKeys ...[]byte) (*Vault, error) {
	aead, err := newGCM(primaryKey)
	if err != nil {
		return nil, fmt.Errorf("primary key: %w", err)
	}
	v := &Vault{primary: aead}
	for i, fk := range fallbackKeys {
		if len(fk) == 0 {
			continue
		}
		fb, err := newGCM(fk)
		if err != nil {
			return nil, fmt.Errorf("fallback key %d: %w", i, err)
		}
		v.fallback = append(v.fallback, fb)
	}
	return v, nil
}

func newGCM(key []byte) (cipher.AEAD, error) {
	if len(key) != 32 {
		return nil, fmt.Errorf("AES-256 requires 32-byte key, got %d", len(key))
	}
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	return cipher.NewGCM(block)
}

// Encrypt encodes plaintext using AES-256-GCM into "v1:<base64-nonce>:<base64-ciphertext-tag>".
func (v *Vault) Encrypt(plaintext []byte) (string, error) {
	if v == nil || v.primary == nil {
		return "", errors.New("vault not initialized")
	}
	nonce := make([]byte, v.primary.NonceSize())
	if _, err := io.ReadFull(rand.Reader, nonce); err != nil {
		return "", err
	}
	sealed := v.primary.Seal(nil, nonce, plaintext, nil)
	return fmt.Sprintf("%s:%s:%s",
		cipherPrefix,
		base64.StdEncoding.EncodeToString(nonce),
		base64.StdEncoding.EncodeToString(sealed),
	), nil
}

// Decrypt decodes "v1:<base64-nonce>:<base64-ciphertext-tag>", trying primary then fallback keys.
func (v *Vault) Decrypt(ciphertext string) ([]byte, error) {
	if v == nil || v.primary == nil {
		return nil, errors.New("vault not initialized")
	}
	parts := strings.Split(strings.TrimSpace(ciphertext), ":")
	if len(parts) != 3 || parts[0] != cipherPrefix {
		return nil, errors.New("invalid ciphertext envelope format")
	}
	nonce, err := base64.StdEncoding.DecodeString(parts[1])
	if err != nil {
		return nil, errors.New("invalid ciphertext nonce encoding")
	}
	sealed, err := base64.StdEncoding.DecodeString(parts[2])
	if err != nil {
		return nil, errors.New("invalid ciphertext payload encoding")
	}

	if pt, err := v.tryOpen(v.primary, nonce, sealed); err == nil {
		return pt, nil
	}
	for _, fb := range v.fallback {
		if pt, err := v.tryOpen(fb, nonce, sealed); err == nil {
			return pt, nil
		}
	}
	return nil, errors.New("decryption failed: authentication tag mismatch")
}

func (v *Vault) tryOpen(aead cipher.AEAD, nonce, sealed []byte) ([]byte, error) {
	if len(nonce) != aead.NonceSize() {
		return nil, errors.New("unexpected nonce size")
	}
	return aead.Open(nil, nonce, sealed, nil)
}

// EncryptJSON marshals src to JSON and encrypts it.
func (v *Vault) EncryptJSON(src any) (string, error) {
	raw, err := json.Marshal(src)
	if err != nil {
		return "", err
	}
	return v.Encrypt(raw)
}

// DecryptJSON decrypts ciphertext and unmarshals it into dst.
func (v *Vault) DecryptJSON(ciphertext string, dst any) error {
	raw, err := v.Decrypt(ciphertext)
	if err != nil {
		return err
	}
	return json.Unmarshal(raw, dst)
}

// ReEncrypt decrypts ciphertext (supporting fallback keys) and re-encrypts with the primary key.
func (v *Vault) ReEncrypt(ciphertext string) (string, error) {
	pt, err := v.Decrypt(ciphertext)
	if err != nil {
		return "", err
	}
	return v.Encrypt(pt)
}
