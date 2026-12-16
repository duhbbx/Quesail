package rbac

import (
	"fmt"
	"regexp"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// MaskQueryRows applies Layer 4 dynamic PII masking rules to query result rows.
// Returns a newly masked copy of rows and total masked cell count.
func MaskQueryRows(columns []string, rows [][]any, rules []db.PiiMaskRuleSpec) ([][]any, int) {
	if len(rules) == 0 || len(columns) == 0 || len(rows) == 0 {
		return rows, 0
	}

	type compiledRule struct {
		spec   db.PiiMaskRuleSpec
		colRe  *regexp.Regexp
		valRe  *regexp.Regexp
	}
	var active []compiledRule
	for _, r := range rules {
		if !r.Enabled {
			continue
		}
		cr := compiledRule{spec: r}
		if r.ColumnNamePattern != "" {
			if re, err := regexp.Compile(r.ColumnNamePattern); err == nil {
				cr.colRe = re
			}
		}
		if r.ValueRegex != "" {
			if re, err := regexp.Compile(r.ValueRegex); err == nil {
				cr.valRe = re
			}
		}
		active = append(active, cr)
	}
	if len(active) == 0 {
		return rows, 0
	}

	// Determine matching rule per column once.
	colRules := make([][]compiledRule, len(columns))
	for i, col := range columns {
		for _, r := range active {
			if r.colRe == nil || r.colRe.MatchString(col) {
				colRules[i] = append(colRules[i], r)
			}
		}
	}

	maskedCount := 0
	out := make([][]any, len(rows))
	for rIdx, row := range rows {
		newRow := make([]any, len(row))
		copy(newRow, row)
		for cIdx, val := range row {
			if cIdx >= len(colRules) || len(colRules[cIdx]) == 0 || val == nil {
				continue
			}
			rawStr := fmt.Sprintf("%v", val)
			if rawStr == "" {
				continue
			}
			for _, cr := range colRules[cIdx] {
				if cr.valRe != nil && !cr.valRe.MatchString(rawStr) {
					continue
				}
				newRow[cIdx] = maskString(rawStr, cr.spec)
				maskedCount++
				break
			}
		}
		out[rIdx] = newRow
	}
	return out, maskedCount
}

func maskString(raw string, rule db.PiiMaskRuleSpec) string {
	maskCh := rule.MaskChar
	if maskCh == "" {
		maskCh = "*"
	}
	runes := []rune(raw)
	n := len(runes)
	if n == 0 {
		return raw
	}

	if rule.Kind == "email" {
		if at := strings.Index(raw, "@"); at > 0 {
			local := []rune(raw[:at])
			prefix := rule.KeepPrefix
			if prefix <= 0 {
				prefix = 2
			}
			if prefix >= len(local) {
				prefix = 1
			}
			return string(local[:prefix]) + strings.Repeat(maskCh, maxInt(3, len(local)-prefix)) + raw[at:]
		}
	}

	prefix := rule.KeepPrefix
	suffix := rule.KeepSuffix
	if prefix < 0 {
		prefix = 0
	}
	if suffix < 0 {
		suffix = 0
	}
	if prefix+suffix >= n {
		if n <= 2 {
			return strings.Repeat(maskCh, n)
		}
		return string(runes[:1]) + strings.Repeat(maskCh, n-2) + string(runes[n-1:])
	}
	return string(runes[:prefix]) + strings.Repeat(maskCh, n-prefix-suffix) + string(runes[n-suffix:])
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
