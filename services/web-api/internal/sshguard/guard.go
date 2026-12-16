// Package sshguard evaluates SSH commands and multi-line pastes against RE2 high-risk rules.
package sshguard

import (
	"regexp"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// Decision levels ordered by increasing severity.
const (
	DecisionAllow   = "allow"
	DecisionWarn    = "warn"
	DecisionConfirm = "confirm"
	DecisionBlock   = "block"
)

// MatchedRule describes the highest-severity rule matched for a command.
type MatchedRule struct {
	ID         string `json:"id"`
	RuleName   string `json:"ruleName"`
	ActionMode string `json:"actionMode"`
	Remark     string `json:"remark,omitempty"`
}

// CheckResult reports the evaluation outcome for a command or multi-line paste.
type CheckResult struct {
	Decision    string       `json:"decision"`
	MatchedRule *MatchedRule `json:"matchedRule,omitempty"`
	MatchedLine string       `json:"matchedLine,omitempty"`
	LineNumber  int          `json:"lineNumber,omitempty"`
}

func decisionSeverity(d string) int {
	switch strings.ToLower(d) {
	case DecisionBlock:
		return 3
	case DecisionConfirm:
		return 2
	case DecisionWarn:
		return 1
	default:
		return 0
	}
}

// Evaluate checks a single command or multi-line paste against enabled rules for envTier.
// Go's regexp uses RE2 (guaranteed linear-time matching, safe against ReDoS).
func Evaluate(envTier, input string, rules []db.SSHCmdRule) CheckResult {
	if strings.TrimSpace(input) == "" {
		return CheckResult{Decision: DecisionAllow}
	}
	envLower := strings.ToLower(strings.TrimSpace(envTier))
	if envLower == "staging" {
		envLower = "test"
	}

	type compiled struct {
		rule db.SSHCmdRule
		re   *regexp.Regexp
	}
	var active []compiled
	for _, r := range rules {
		if !r.IsEnabled {
			continue
		}
		ruleEnv := strings.ToLower(strings.TrimSpace(r.EnvTier))
		if ruleEnv != "*" && ruleEnv != "" && ruleEnv != envLower {
			continue
		}
		re, err := regexp.Compile(r.Pattern)
		if err != nil {
			continue
		}
		active = append(active, compiled{rule: r, re: re})
	}
	if len(active) == 0 {
		return CheckResult{Decision: DecisionAllow}
	}

	// Normalize backslash-newline continuations for script-wide checks, and also check each line.
	normalizedFull := strings.ReplaceAll(input, "\\\r\n", " ")
	normalizedFull = strings.ReplaceAll(normalizedFull, "\\\n", " ")

	best := CheckResult{Decision: DecisionAllow}
	checkCandidate := func(candidate string, lineNo int) {
		trimmed := strings.TrimSpace(candidate)
		if trimmed == "" || strings.HasPrefix(trimmed, "#") {
			return
		}
		for _, c := range active {
			if c.re.MatchString(trimmed) {
				if decisionSeverity(c.rule.ActionMode) > decisionSeverity(best.Decision) {
					best = CheckResult{
						Decision: strings.ToLower(c.rule.ActionMode),
						MatchedRule: &MatchedRule{
							ID:         c.rule.ID,
							RuleName:   c.rule.RuleName,
							ActionMode: c.rule.ActionMode,
							Remark:     c.rule.Remark,
						},
						MatchedLine: trimmed,
						LineNumber:  lineNo,
					}
				}
			}
		}
	}

	lines := strings.Split(strings.ReplaceAll(input, "\r\n", "\n"), "\n")
	for idx, line := range lines {
		checkCandidate(line, idx+1)
	}
	checkCandidate(normalizedFull, 1)

	return best
}
