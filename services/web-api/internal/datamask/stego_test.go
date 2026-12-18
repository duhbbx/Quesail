package datamask

import (
	"testing"
)

func TestStegoWatermarkEncodeDecodeAndTamperCheck(t *testing.T) {
	secret := []byte("0123456789abcdef0123456789abcdef")
	payload := StegoPayload{
		ExportID: "exp-12345",
		UserID:   "usr-alice",
		Username: "alice",
		AssetID:  "ast-prod",
		EnvTier:  "prod",
		ClientIP: "10.24.8.9",
		TsMs:     1797577000123,
	}

	zw := EncodeStegoWatermark(payload, secret)
	leakedCSV := "id,email" + zw + ",amount\n1,a***@example.com,99.5\n"

	decoded, err := DecodeStegoWatermark(leakedCSV, secret)
	if err != nil {
		t.Fatalf("DecodeStegoWatermark failed: %v", err)
	}
	if !decoded.Verified {
		t.Fatalf("expected verified=true")
	}
	if decoded.Method != "zero_width" {
		t.Fatalf("expected method=zero_width, got %s", decoded.Method)
	}
	if decoded.Payload.Username != "alice" || decoded.Payload.ExportID != "exp-12345" || decoded.Payload.ClientIP != "10.24.8.9" {
		t.Fatalf("unexpected decoded payload: %+v", decoded.Payload)
	}

	// Wrong secret marks verified=false rather than trusting forgery
	tampered, err := DecodeStegoWatermark(leakedCSV, []byte("wrong-secret"))
	if err != nil {
		t.Fatalf("expected decode with unverified flag, got err: %v", err)
	}
	if tampered.Verified {
		t.Fatalf("expected verified=false when verifying with wrong secret")
	}

	// Fallback SQL tag check
	tok := EncodeStegoToken(payload, secret)
	resTag, err := DecodeStegoWatermark("-- export qs-wm:"+tok+"\nSELECT 1;", secret)
	if err != nil || !resTag.Verified || resTag.Method != "sql_tag" {
		t.Fatalf("expected sql_tag decode success, got %+v err=%v", resTag, err)
	}
}
