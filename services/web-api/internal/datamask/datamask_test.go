package datamask

import (
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestChineseIDAndLuhnValidation(t *testing.T) {
	// Valid ISO 7064 Mod 11-2 checksum: 11010519900307281X (let's compute exact valid check digit)
	// 1*7 + 1*9 + 0*10 + 1*5 + 0*8 + 5*4 + 1*2 + 9*1 + 9*6 + 0*3 + 0*7 + 3*9 + 0*10 + 7*5 + 2*8 + 8*4 + 1*2
	// = 7+9+0+5+0+20+2+9+54+0+0+27+0+35+16+32+2 = 218; 218%11 = 9 -> checkChars[9] = '3'
	validID := "110105199003072813"
	if !IsValidChineseIDCard(validID) {
		t.Fatalf("expected valid ID %s to pass", validID)
	}
	if IsValidChineseIDCard("110105199003072819") {
		t.Fatalf("expected bad checksum ID to fail")
	}

	if !IsValidLuhnCard("6222021001123456789") && !IsValidLuhnCard("4532015112830366") {
		t.Fatalf("expected Luhn card check to pass for Visa test vector")
	}
	if IsValidLuhnCard("4532015112830367") {
		t.Fatalf("expected invalid Luhn card to fail")
	}
}

func TestClassifyColumnSemanticAndSample(t *testing.T) {
	f, ok := ClassifyColumn("customer_phone", "varchar(32)", []string{"13800138000", "13912345678"})
	if !ok || f.Category != "phone" || f.DetectSource != "sample_scan" || f.Confidence < 90 {
		t.Fatalf("unexpected phone finding: ok=%v finding=%+v", ok, f)
	}

	// Unlabeled column discovered via sample values
	f2, ok2 := ClassifyColumn("extra_col_1", "varchar(64)", []string{"alice@example.com", "bob@corp.cn", "carol@test.org"})
	if !ok2 || f2.Category != "email" || f2.DetectSource != "sample_scan" {
		t.Fatalf("expected unlabeled email discovery via samples, got ok=%v finding=%+v", ok2, f2)
	}

	// Non-PII flag column must be skipped
	if _, ok3 := ClassifyColumn("is_phone_verified", "tinyint(1)", nil); ok3 {
		t.Fatalf("expected boolean flag is_phone_verified to be skipped")
	}
}

func TestMaskValueAndMaskResultSet(t *testing.T) {
	if got := MaskValue("13812345678", "phone", 3, 4, "*"); got != "138****5678" {
		t.Fatalf("unexpected phone mask: %s", got)
	}
	if got := MaskValue("alice@example.com", "email", 2, 0, "*"); got != "al***@example.com" {
		t.Fatalf("unexpected email mask: %s", got)
	}
	if got := MaskValue("张伟大", "name", 1, 0, "*"); got != "张**" {
		t.Fatalf("unexpected name mask: %s", got)
	}
	if got := MaskValue("supersecret", "redact_full", 0, 0, "*"); got != "******" {
		t.Fatalf("unexpected redact_full: %s", got)
	}

	cols := []string{"id", "customer_phone", "api_secret"}
	rows := [][]any{{1, "13812345678", "sk-123456"}}
	tags := []db.SensitiveColumnTag{
		{
			ColumnName:  "customer_phone",
			MaskAlgo:    "phone",
			KeepPrefix:  3,
			KeepSuffix:  4,
			ExemptRoles: []string{"dba"},
			Enabled:     true,
		},
		{
			ColumnName: "api_secret",
			MaskAlgo:   "redact_full",
			Enabled:    true,
		},
	}

	// Normal developer gets both columns masked
	masked, count, maskedCols := MaskResultSet(cols, rows, nil, tags, []string{"developer"}, false, false)
	if count != 2 || len(maskedCols) != 2 {
		t.Fatalf("expected 2 masked cells & cols, got count=%d cols=%v", count, maskedCols)
	}
	if masked[0][1] != "138****5678" || masked[0][2] != "******" {
		t.Fatalf("unexpected masked row: %+v", masked[0])
	}

	// DBA role is exempt from customer_phone, still masked on api_secret
	maskedDBA, countDBA, _ := MaskResultSet(cols, rows, nil, tags, []string{"dba"}, false, false)
	if countDBA != 1 || maskedDBA[0][1] != "13812345678" || maskedDBA[0][2] != "******" {
		t.Fatalf("expected DBA exemption on phone only, got count=%d row=%+v", countDBA, maskedDBA[0])
	}

	// Break-Glass unmask grant bypasses all masking
	unmasked, countUG, colsUG := MaskResultSet(cols, rows, nil, tags, []string{"developer"}, false, true)
	if countUG != 0 || len(colsUG) != 0 || unmasked[0][1] != "13812345678" || unmasked[0][2] != "sk-123456" {
		t.Fatalf("expected break-glass unmask bypass, got count=%d row=%+v", countUG, unmasked[0])
	}
}
