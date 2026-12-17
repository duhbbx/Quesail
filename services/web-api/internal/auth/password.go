// Package auth provides Argon2id password hashing, JWT/Refresh cookie auth, lockout, and LDAP/OIDC hooks.
package auth

import (
	"crypto/rand"
	"crypto/subtle"
	"encoding/base64"
	"errors"
	"fmt"
	"math/big"
	"net/mail"
	"strings"
	"unicode"

	"golang.org/x/crypto/argon2"
)

const (
	argonMemory  uint32 = 64 * 1024 // 64 MiB
	argonTime    uint32 = 3
	argonThreads uint8  = 2
	argonKeyLen  uint32 = 32
	argonSaltLen        = 16
)

// HashPassword hashes a plaintext password using Argon2id into a PHC string.
func HashPassword(password string) (string, error) {
	if password == "" {
		return "", errors.New("password cannot be empty")
	}
	salt := make([]byte, argonSaltLen)
	if _, err := rand.Read(salt); err != nil {
		return "", err
	}
	hash := argon2.IDKey([]byte(password), salt, argonTime, argonMemory, argonThreads, argonKeyLen)
	return fmt.Sprintf("$argon2id$v=%d$m=%d,t=%d,p=%d$%s$%s",
		argon2.Version, argonMemory, argonTime, argonThreads,
		base64.RawStdEncoding.EncodeToString(salt),
		base64.RawStdEncoding.EncodeToString(hash),
	), nil
}

// VerifyPassword verifies a plaintext password against a PHC Argon2id hash.
func VerifyPassword(password, encoded string) (bool, error) {
	parts := strings.Split(encoded, "$")
	if len(parts) != 6 || parts[1] != "argon2id" {
		return false, errors.New("unsupported password hash format")
	}
	var version int
	if _, err := fmt.Sscanf(parts[2], "v=%d", &version); err != nil || version != argon2.Version {
		return false, errors.New("incompatible argon2 version")
	}
	var mem, t uint32
	var p uint8
	if _, err := fmt.Sscanf(parts[3], "m=%d,t=%d,p=%d", &mem, &t, &p); err != nil {
		return false, errors.New("invalid argon2 parameters")
	}
	salt, err := base64.RawStdEncoding.DecodeString(parts[4])
	if err != nil {
		return false, errors.New("invalid argon2 salt")
	}
	expectedHash, err := base64.RawStdEncoding.DecodeString(parts[5])
	if err != nil {
		return false, errors.New("invalid argon2 digest")
	}
	actual := argon2.IDKey([]byte(password), salt, t, mem, p, uint32(len(expectedHash)))
	return subtle.ConstantTimeCompare(actual, expectedHash) == 1, nil
}

// ValidatePasswordComplexity enforces strong enterprise password strength (10+ chars, >= 3 of 4 classes).
func ValidatePasswordComplexity(pw string) error {
	if len(pw) < 10 {
		return errors.New("密码长度不能少于 10 个字符")
	}
	var hasUpper, hasLower, hasDigit, hasSym bool
	for _, r := range pw {
		switch {
		case unicode.IsUpper(r):
			hasUpper = true
		case unicode.IsLower(r):
			hasLower = true
		case unicode.IsDigit(r):
			hasDigit = true
		default:
			hasSym = true
		}
	}
	classes := 0
	for _, b := range []bool{hasUpper, hasLower, hasDigit, hasSym} {
		if b {
			classes++
		}
	}
	if classes < 3 {
		return errors.New("密码需至少包含大写字母、小写字母、数字、特殊符号中的三类")
	}
	return nil
}

// GenerateComplexInitialPassword creates a cryptographically random password containing all 4 character classes.
func GenerateComplexInitialPassword(length int) (string, error) {
	if length < 16 {
		length = 16
	}
	const (
		upperSet  = "ABCDEFGHJKLMNPQRSTUVWXYZ"
		lowerSet  = "abcdefghijkmnopqrstuvwxyz"
		digitSet  = "23456789"
		symbolSet = "!@#$%^&*-_=+?"
		allSet    = upperSet + lowerSet + digitSet + symbolSet
	)
	pickChar := func(charset string) (byte, error) {
		n, err := rand.Int(rand.Reader, big.NewInt(int64(len(charset))))
		if err != nil {
			return 0, err
		}
		return charset[n.Int64()], nil
	}

	buf := make([]byte, 0, length)
	requiredSets := []string{upperSet, lowerSet, digitSet, symbolSet}
	for _, set := range requiredSets {
		for i := 0; i < 3; i++ {
			ch, err := pickChar(set)
			if err != nil {
				return "", err
			}
			buf = append(buf, ch)
		}
	}
	for len(buf) < length {
		ch, err := pickChar(allSet)
		if err != nil {
			return "", err
		}
		buf = append(buf, ch)
	}
	// Cryptographic Fisher-Yates shuffle.
	for i := len(buf) - 1; i > 0; i-- {
		jBig, err := rand.Int(rand.Reader, big.NewInt(int64(i+1)))
		if err != nil {
			return "", err
		}
		j := int(jBig.Int64())
		buf[i], buf[j] = buf[j], buf[i]
	}
	return string(buf), nil
}

// ValidateEmail validates a required email address and returns its normalized lowercase value.
func ValidateEmail(raw string) (string, error) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", errors.New("邮箱地址不能为空")
	}
	if strings.ContainsAny(trimmed, " \t\r\n") {
		return "", errors.New("邮箱地址格式无效")
	}
	addr, err := mail.ParseAddress(trimmed)
	if err != nil || addr.Address != trimmed {
		return "", errors.New("邮箱地址格式无效")
	}
	parts := strings.Split(addr.Address, "@")
	if len(parts) != 2 || parts[0] == "" || !strings.Contains(parts[1], ".") || strings.HasPrefix(parts[1], ".") || strings.HasSuffix(parts[1], ".") {
		return "", errors.New("邮箱地址格式无效")
	}
	return strings.ToLower(trimmed), nil
}
