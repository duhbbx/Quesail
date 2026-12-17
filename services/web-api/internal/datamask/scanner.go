// Package datamask provides sensitive data auto-discovery (column semantics + value verification)
// and policy-driven dynamic masking for query results, table grids, and exports.
package datamask

import (
	"regexp"
	"strings"
)

// Finding describes a classified sensitive column discovery result.
type Finding struct {
	Category       string `json:"category"`
	SensitivityLvl string `json:"sensitivityLvl"`
	MaskAlgo       string `json:"maskAlgo"`
	KeepPrefix     int    `json:"keepPrefix"`
	KeepSuffix     int    `json:"keepSuffix"`
	DetectSource   string `json:"detectSource"` // auto_scan | sample_scan
	Confidence     int    `json:"confidence"`
	Remark         string `json:"remark"`
}

type categoryRule struct {
	category       string
	sensitivityLvl string
	maskAlgo       string
	keepPrefix     int
	keepSuffix     int
	colPattern     *regexp.Regexp
	remark         string
}

var (
	skipColSuffixRe = regexp.MustCompile(`(?i)^(is_|has_|can_|allow_|enable_|disable_|flag_|cnt_|count_|total_|num_of_)|(_flag|_cnt|_count|_at|_time|_ts|_date|_type|_status|_state|_verified|_len|_length)$`)
	phoneValRe      = regexp.MustCompile(`^(?:\+?86[- ]?)?1[3-9]\d{9}$`)
	emailValRe      = regexp.MustCompile(`^[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}$`)
	idCard18Re      = regexp.MustCompile(`^[1-9]\d{5}(?:18|19|20)\d{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12]\d|3[01])\d{3}[\dXx]$`)
	digitsOnlyRe    = regexp.MustCompile(`^[\d]{13,19}$`)

	categoryRules = []categoryRule{
		{
			category:       "credential",
			sensitivityLvl: "P4",
			maskAlgo:       "redact_full",
			keepPrefix:     0,
			keepSuffix:     0,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:password|passwd|pwd|secret|secret_key|secret_blob|api_key|apikey|access_key|private_key|auth_token|refresh_token|access_token|session_token|salt|pw_hash|credentials?)(?:$|_)`),
			remark:         "口令、密钥与凭据字段 (全遮蔽)",
		},
		{
			category:       "id_card",
			sensitivityLvl: "P4",
			maskAlgo:       "id_card",
			keepPrefix:     6,
			keepSuffix:     4,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:id_card|idcard|id_no|id_num|identity_no|identity_card|cert_no|certificate_no|citizen_id|sfz|shenfenzheng|passport|passport_no|ssn|national_id)(?:$|_)`),
			remark:         "身份证/证件号 (保留前6后4)",
		},
		{
			category:       "bank_card",
			sensitivityLvl: "P4",
			maskAlgo:       "bank_card",
			keepPrefix:     4,
			keepSuffix:     4,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:bank_card|bank_acct|bank_account|card_no|card_num|credit_card|debit_card|acct_no|iban|cvv|pan_no)(?:$|_)`),
			remark:         "银行卡/资金账号 (保留前4后4)",
		},
		{
			category:       "phone",
			sensitivityLvl: "P3",
			maskAlgo:       "phone",
			keepPrefix:     3,
			keepSuffix:     4,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:phone|mobile|mobile_no|phone_no|phone_num|tel|telephone|cellphone|cell|contact_phone|customer_phone|shouji|dianhua|msisdn)(?:$|_)`),
			remark:         "手机号/联系电话 (保留前3后4)",
		},
		{
			category:       "email",
			sensitivityLvl: "P2",
			maskAlgo:       "email",
			keepPrefix:     2,
			keepSuffix:     0,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:email|e_mail|mail|mail_addr|email_addr|contact_email|youxiang)(?:$|_)`),
			remark:         "电子邮箱 (保留前缀与域名)",
		},
		{
			category:       "name",
			sensitivityLvl: "P2",
			maskAlgo:       "name",
			keepPrefix:     1,
			keepSuffix:     0,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:real_name|full_name|true_name|customer_name|recipient_name|receiver_name|contact_name|cardholder|legal_name|xm|xingming)(?:$|_)`),
			remark:         "个人真实姓名 (仅保留首字)",
		},
		{
			category:       "address",
			sensitivityLvl: "P3",
			maskAlgo:       "keep_ends",
			keepPrefix:     6,
			keepSuffix:     0,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:home_addr|home_address|address|detail_addr|shipping_addr|street_addr|residence|dizhi|mailing_addr)(?:$|_)`),
			remark:         "详细住址/收货地址 (保留省市前缀)",
		},
		{
			category:       "financial",
			sensitivityLvl: "P3",
			maskAlgo:       "keep_ends",
			keepPrefix:     1,
			keepSuffix:     2,
			colPattern:     regexp.MustCompile(`(?i)(?:^|_)(?:salary|base_salary|wage|income|annual_income|net_worth|compensation)(?:$|_)`),
			remark:         "个人薪酬与收入敏感数据",
		},
	}
)

// IsValidChineseIDCard validates an 18-digit PRC Resident Identity Card using ISO 7064 Mod 11-2 checksum.
func IsValidChineseIDCard(v string) bool {
	s := strings.TrimSpace(strings.ToUpper(v))
	if !idCard18Re.MatchString(s) {
		return false
	}
	weights := [17]int{7, 9, 10, 5, 8, 4, 2, 1, 6, 3, 7, 9, 10, 5, 8, 4, 2}
	checkChars := "10X98765432"
	sum := 0
	for i := 0; i < 17; i++ {
		d := int(s[i] - '0')
		sum += d * weights[i]
	}
	return s[17] == checkChars[sum%11]
}

// IsValidLuhnCard validates a 13-19 digit payment card number via the Luhn algorithm.
func IsValidLuhnCard(v string) bool {
	cleaned := strings.ReplaceAll(strings.ReplaceAll(strings.TrimSpace(v), " ", ""), "-", "")
	if !digitsOnlyRe.MatchString(cleaned) {
		return false
	}
	sum := 0
	double := false
	for i := len(cleaned) - 1; i >= 0; i-- {
		d := int(cleaned[i] - '0')
		if double {
			d *= 2
			if d > 9 {
				d -= 9
			}
		}
		sum += d
		double = !double
	}
	return sum%10 == 0
}

func isLikelyNonPII(colName, colType string) bool {
	lc := strings.ToLower(strings.TrimSpace(colName))
	if lc == "" || lc == "id" || strings.HasSuffix(lc, "_pk") {
		return true
	}
	if skipColSuffixRe.MatchString(lc) {
		return true
	}
	lt := strings.ToLower(colType)
	if strings.Contains(lt, "bool") || strings.Contains(lt, "bit") || strings.Contains(lt, "timestamp") || strings.Contains(lt, "datetime") || lt == "date" {
		return true
	}
	return false
}

// ClassifyColumn inspects a column name/type and optional sample values to identify PII sensitivity.
func ClassifyColumn(colName, colType string, sampleValues []string) (Finding, bool) {
	if isLikelyNonPII(colName, colType) {
		return Finding{}, false
	}

	var matchedRule *categoryRule
	for i := range categoryRules {
		if categoryRules[i].colPattern.MatchString(colName) {
			matchedRule = &categoryRules[i]
			break
		}
	}

	sampleCategory, sampleHitRate := detectSampleCategory(sampleValues)
	if matchedRule != nil {
		conf := 78
		src := "auto_scan"
		if sampleCategory == matchedRule.category && sampleHitRate >= 0.5 {
			conf = 96
			src = "sample_scan"
		} else if len(sampleValues) > 0 && sampleCategory != "" && sampleCategory != matchedRule.category && sampleHitRate >= 0.7 {
			// Sample evidence strongly points to another strict format (e.g. phone stored in generic contact field)
			for i := range categoryRules {
				if categoryRules[i].category == sampleCategory {
					return Finding{
						Category:       categoryRules[i].category,
						SensitivityLvl: categoryRules[i].sensitivityLvl,
						MaskAlgo:       categoryRules[i].maskAlgo,
						KeepPrefix:     categoryRules[i].keepPrefix,
						KeepSuffix:     categoryRules[i].keepSuffix,
						DetectSource:   "sample_scan",
						Confidence:     94,
						Remark:         categoryRules[i].remark + " (样本内容校验命中)",
					}, true
				}
			}
		}
		return Finding{
			Category:       matchedRule.category,
			SensitivityLvl: matchedRule.sensitivityLvl,
			MaskAlgo:       matchedRule.maskAlgo,
			KeepPrefix:     matchedRule.keepPrefix,
			KeepSuffix:     matchedRule.keepSuffix,
			DetectSource:   src,
			Confidence:     conf,
			Remark:         matchedRule.remark,
		}, true
	}

	// Column name did not match any semantic rule, rely on high-precision sample value detectors.
	if sampleCategory != "" && sampleHitRate >= 0.6 {
		for i := range categoryRules {
			if categoryRules[i].category == sampleCategory {
				return Finding{
					Category:       categoryRules[i].category,
					SensitivityLvl: categoryRules[i].sensitivityLvl,
					MaskAlgo:       categoryRules[i].maskAlgo,
					KeepPrefix:     categoryRules[i].keepPrefix,
					KeepSuffix:     categoryRules[i].keepSuffix,
					DetectSource:   "sample_scan",
					Confidence:     int(65 + sampleHitRate*30),
					Remark:         categoryRules[i].remark + " (数据采样自动发现)",
				}, true
			}
		}
	}

	return Finding{}, false
}

func detectSampleCategory(samples []string) (string, float64) {
	if len(samples) == 0 {
		return "", 0
	}
	nonEmpty := 0
	counts := map[string]int{}
	for _, raw := range samples {
		s := strings.TrimSpace(raw)
		if s == "" || strings.EqualFold(s, "null") {
			continue
		}
		nonEmpty++
		switch {
		case IsValidChineseIDCard(s):
			counts["id_card"]++
		case phoneValRe.MatchString(s):
			counts["phone"]++
		case emailValRe.MatchString(s):
			counts["email"]++
		case IsValidLuhnCard(s):
			counts["bank_card"]++
		}
	}
	if nonEmpty == 0 {
		return "", 0
	}
	bestCat := ""
	bestCnt := 0
	for cat, cnt := range counts {
		if cnt > bestCnt {
			bestCat = cat
			bestCnt = cnt
		}
	}
	if bestCnt == 0 {
		return "", 0
	}
	return bestCat, float64(bestCnt) / float64(nonEmpty)
}
