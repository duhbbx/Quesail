package datamask

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"regexp"
	"strings"
)

const (
	zwStart = "\u200D\uFEFF"
	zwZero  = "\u200B"
	zwOne   = "\u200C"
	zwEnd   = "\uFEFF\u200D"
)

// StegoPayload represents the forensic attribution embedded inside exported files.
type StegoPayload struct {
	ExportID string `json:"e"`
	UserID   string `json:"u,omitempty"`
	Username string `json:"n"`
	AssetID  string `json:"a,omitempty"`
	EnvTier  string `json:"v,omitempty"`
	ClientIP string `json:"i,omitempty"`
	TsMs     int64  `json:"t"`
}

// StegoDecodeResult describes a decoded steganographic watermark from a leaked sample.
type StegoDecodeResult struct {
	Payload   StegoPayload `json:"payload"`
	Signature string       `json:"signature"`
	Verified  bool         `json:"verified"`
	Method    string       `json:"method"` // zero_width | sql_tag | json_field
}

type signedEnvelope struct {
	P StegoPayload `json:"p"`
	S string       `json:"s"`
}

func computeStegoHMAC(rawPayload []byte, secret []byte) string {
	key := secret
	if len(key) == 0 {
		key = []byte("quesail-default-stego-key")
	}
	mac := hmac.New(sha256.New, key)
	mac.Write(rawPayload)
	return hex.EncodeToString(mac.Sum(nil)[:8])
}

// EncodeStegoToken creates a signed compact base64url token for embedding.
func EncodeStegoToken(p StegoPayload, secret []byte) string {
	rawP, _ := json.Marshal(p)
	env := signedEnvelope{
		P: p,
		S: computeStegoHMAC(rawP, secret),
	}
	rawEnv, _ := json.Marshal(env)
	return base64.RawURLEncoding.EncodeToString(rawEnv)
}

// EncodeStegoWatermark encodes a signed payload into an invisible Unicode zero-width sequence.
func EncodeStegoWatermark(p StegoPayload, secret []byte) string {
	token := EncodeStegoToken(p, secret)
	var b strings.Builder
	b.Grow(len(token)*8 + len(zwStart) + len(zwEnd))
	b.WriteString(zwStart)
	for i := 0; i < len(token); i++ {
		c := token[i]
		for bit := 7; bit >= 0; bit-- {
			if (c>>bit)&1 == 1 {
				b.WriteString(zwOne)
			} else {
				b.WriteString(zwZero)
			}
		}
	}
	b.WriteString(zwEnd)
	return b.String()
}

var (
	reSQLStegoTag  = regexp.MustCompile(`qs-wm:([A-Za-z0-9_-]{12,})`)
	reJSONStegoTag = regexp.MustCompile(`"_qs_wm"\s*:\s*"([A-Za-z0-9_-]{12,})"`)
)

// DecodeStegoWatermark extracts and verifies an embedded zero-width, SQL-tag, or JSON watermark.
func DecodeStegoWatermark(sample string, secret []byte) (*StegoDecodeResult, error) {
	if sIdx := strings.Index(sample, zwStart); sIdx >= 0 {
		rest := sample[sIdx+len(zwStart):]
		if eIdx := strings.Index(rest, zwEnd); eIdx > 0 {
			bits := rest[:eIdx]
			if tok, err := decodeZeroWidthBits(bits); err == nil {
				if res, vErr := verifyStegoToken(tok, "zero_width", secret); vErr == nil {
					return res, nil
				}
			}
		}
	}
	if m := reJSONStegoTag.FindStringSubmatch(sample); len(m) == 2 {
		if res, err := verifyStegoToken(m[1], "json_field", secret); err == nil {
			return res, nil
		}
	}
	if m := reSQLStegoTag.FindStringSubmatch(sample); len(m) == 2 {
		if res, err := verifyStegoToken(m[1], "sql_tag", secret); err == nil {
			return res, nil
		}
	}
	return nil, errors.New("未在文本中检测到有效的 Quesail 隐写溯源水印")
}

func decodeZeroWidthBits(bits string) (string, error) {
	var clean []byte
	var cur byte
	bitPos := 0
	for _, r := range bits {
		switch string(r) {
		case zwZero:
			cur = cur << 1
		case zwOne:
			cur = (cur << 1) | 1
		default:
			continue
		}
		bitPos++
		if bitPos == 8 {
			clean = append(clean, cur)
			cur = 0
			bitPos = 0
		}
	}
	if len(clean) == 0 {
		return "", errors.New("empty zero-width stream")
	}
	return string(clean), nil
}

func verifyStegoToken(tok, method string, secret []byte) (*StegoDecodeResult, error) {
	raw, err := base64.RawURLEncoding.DecodeString(tok)
	if err != nil {
		return nil, err
	}
	var env signedEnvelope
	if err := json.Unmarshal(raw, &env); err != nil {
		return nil, err
	}
	if env.P.ExportID == "" && env.P.Username == "" {
		return nil, errors.New("invalid payload")
	}
	rawP, _ := json.Marshal(env.P)
	expected := computeStegoHMAC(rawP, secret)
	verified := hmac.Equal([]byte(expected), []byte(env.S))
	return &StegoDecodeResult{
		Payload:   env.P,
		Signature: env.S,
		Verified:  verified,
		Method:    method,
	}, nil
}
