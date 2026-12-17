package datamask

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

// MaskValue transforms one sensitive string according to the chosen masking algorithm.
func MaskValue(raw, algo string, keepPrefix, keepSuffix int, maskChar string) string {
	if raw == "" {
		return ""
	}
	if maskChar == "" {
		maskChar = "*"
	}
	switch strings.ToLower(strings.TrimSpace(algo)) {
	case "redact_full":
		return "******"
	case "nullify":
		return "[REDACTED]"
	case "hash_sha256":
		sum := sha256.Sum256([]byte(raw))
		return "sha256:" + hex.EncodeToString(sum[:8])
	case "email":
		if at := strings.Index(raw, "@"); at > 0 {
			local := []rune(raw[:at])
			prefix := keepPrefix
			if prefix <= 0 {
				prefix = 2
			}
			if prefix >= len(local) {
				prefix = 1
			}
			stars := len(local) - prefix
			if stars < 3 {
				stars = 3
			}
			return string(local[:prefix]) + strings.Repeat(maskChar, stars) + raw[at:]
		}
		return maskKeepEnds(raw, 1, 1, maskChar)
	case "phone":
		return maskKeepEnds(raw, maxPos(keepPrefix, 3), maxPos(keepSuffix, 4), maskChar)
	case "id_card":
		return maskKeepEnds(raw, maxPos(keepPrefix, 6), maxPos(keepSuffix, 4), maskChar)
	case "bank_card":
		return maskKeepEnds(raw, maxPos(keepPrefix, 4), maxPos(keepSuffix, 4), maskChar)
	case "name":
		runes := []rune(strings.TrimSpace(raw))
		if len(runes) <= 1 {
			return maskChar
		}
		return string(runes[:1]) + strings.Repeat(maskChar, len(runes)-1)
	default: // keep_ends
		return maskKeepEnds(raw, keepPrefix, keepSuffix, maskChar)
	}
}

func maskKeepEnds(raw string, prefix, suffix int, maskChar string) string {
	runes := []rune(raw)
	n := len(runes)
	if n == 0 {
		return ""
	}
	if prefix < 0 {
		prefix = 0
	}
	if suffix < 0 {
		suffix = 0
	}
	if prefix+suffix >= n {
		if n <= 2 {
			return strings.Repeat(maskChar, n)
		}
		return string(runes[:1]) + strings.Repeat(maskChar, n-2) + string(runes[n-1:])
	}
	return string(runes[:prefix]) + strings.Repeat(maskChar, n-prefix-suffix) + string(runes[n-suffix:])
}

func maxPos(v, fallback int) int {
	if v > 0 {
		return v
	}
	return fallback
}

func isExemptForRoles(exemptRoles, userRoleCodes []string, isSuperAdmin bool) bool {
	if isSuperAdmin && len(exemptRoles) == 0 {
		return true
	}
	if len(exemptRoles) == 0 || len(userRoleCodes) == 0 {
		return false
	}
	set := make(map[string]struct{}, len(exemptRoles))
	for _, r := range exemptRoles {
		rc := strings.ToLower(strings.TrimSpace(r))
		if rc != "" {
			set[rc] = struct{}{}
		}
	}
	for _, rc := range userRoleCodes {
		if _, ok := set[strings.ToLower(strings.TrimSpace(rc))]; ok {
			return true
		}
	}
	return false
}

// MaskResultSet applies both column-level SensitiveColumnTag policies and role-level PiiMaskRuleSpec rules.
// When hasUnmaskGrant is true (e.g. active Break-Glass 'unmask' session), masking is bypassed cleanly.
func MaskResultSet(
	columns []string,
	rows [][]any,
	roleRules []db.PiiMaskRuleSpec,
	assetTags []db.SensitiveColumnTag,
	roleCodes []string,
	isSuperAdmin bool,
	hasUnmaskGrant bool,
) ([][]any, int, []string) {
	if hasUnmaskGrant || len(columns) == 0 || len(rows) == 0 {
		return rows, 0, nil
	}

	// Build active per-column tag lookup (case-insensitive column name).
	tagByCol := make(map[string]db.SensitiveColumnTag, len(assetTags))
	for _, t := range assetTags {
		if !t.Enabled {
			continue
		}
		if isExemptForRoles(t.ExemptRoles, roleCodes, isSuperAdmin) {
			continue
		}
		key := strings.ToLower(strings.TrimSpace(t.ColumnName))
		if key == "" {
			continue
		}
		if existing, ok := tagByCol[key]; !ok || (existing.DatabaseName == "" && t.DatabaseName != "") {
			tagByCol[key] = t
		}
	}

	colTagMatch := make([]*db.SensitiveColumnTag, len(columns))
	anyColTagged := false
	for i, col := range columns {
		if t, ok := tagByCol[strings.ToLower(strings.TrimSpace(col))]; ok {
			cp := t
			colTagMatch[i] = &cp
			anyColTagged = true
		}
	}

	// Layer 1: role-level regex masking on columns not governed by explicit asset tags.
	workRows := rows
	totalMasked := 0
	maskedColSet := make(map[string]struct{})
	var maskedCols []string

	if !isSuperAdmin && len(roleRules) > 0 {
		roleMasked, roleCnt := rbac.MaskQueryRows(columns, rows, roleRules)
		if roleCnt > 0 {
			workRows = roleMasked
			totalMasked += roleCnt
			for i := range rows {
				for cIdx := range columns {
					if cIdx < len(rows[i]) && cIdx < len(roleMasked[i]) && colTagMatch[cIdx] == nil && fmt.Sprintf("%v", rows[i][cIdx]) != fmt.Sprintf("%v", roleMasked[i][cIdx]) {
						if _, seen := maskedColSet[columns[cIdx]]; !seen {
							maskedColSet[columns[cIdx]] = struct{}{}
							maskedCols = append(maskedCols, columns[cIdx])
						}
					}
				}
			}
		}
	}

	if !anyColTagged {
		return workRows, totalMasked, maskedCols
	}

	// Layer 2: explicit sensitive_column_tag masking overrides tagged columns cleanly.
	out := make([][]any, len(workRows))
	for rIdx, row := range workRows {
		newRow := make([]any, len(row))
		copy(newRow, row)
		for cIdx, val := range row {
			if cIdx >= len(colTagMatch) || colTagMatch[cIdx] == nil || val == nil {
				continue
			}
			rawStr := fmt.Sprintf("%v", val)
			if rawStr == "" {
				continue
			}
			t := colTagMatch[cIdx]
			newRow[cIdx] = MaskValue(rawStr, t.MaskAlgo, t.KeepPrefix, t.KeepSuffix, "*")
			totalMasked++
			if _, seen := maskedColSet[columns[cIdx]]; !seen {
				maskedColSet[columns[cIdx]] = struct{}{}
				maskedCols = append(maskedCols, columns[cIdx])
			}
		}
		out[rIdx] = newRow
	}
	return out, totalMasked, maskedCols
}
