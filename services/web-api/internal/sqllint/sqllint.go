package sqllint

import (
	"fmt"
	"regexp"
	"strconv"
	"strings"
)

// RuleConfig defines a configurable SQL audit/lint rule per environment tier.
type RuleConfig struct {
	ID          string `json:"id"`
	Category    string `json:"category"`
	Name        string `json:"name"`
	Description string `json:"description"`
	ProdAction  string `json:"prodAction"` // off | warn | block
	TestAction  string `json:"testAction"` // off | warn | block
	DevAction   string `json:"devAction"`  // off | warn | block
	Threshold   int    `json:"threshold,omitempty"`
	Unit        string `json:"unit,omitempty"`
}

// Violation describes one matched SQL lint finding with 1-based editor coordinates.
type Violation struct {
	RuleID           string `json:"ruleId"`
	RuleName         string `json:"ruleName"`
	Action           string `json:"action"`   // warn | block
	Severity         string `json:"severity"` // warning | error
	Line             int    `json:"line"`
	Column           int    `json:"column"`
	EndLine          int    `json:"endLine"`
	EndColumn        int    `json:"endColumn"`
	StatementIndex   int    `json:"statementIndex"`
	StatementPreview string `json:"statementPreview"`
	Message          string `json:"message"`
}

// DefaultRules returns the built-in configurable SQL governance ruleset.
func DefaultRules() []RuleConfig {
	return []RuleConfig{
		{
			ID:          "forbid_dml_without_where",
			Category:    "DML 安全",
			Name:        "禁止无 WHERE 条件的 UPDATE / DELETE",
			Description: "防止误操作造成全表数据被批量改写或清空",
			ProdAction:  "block",
			TestAction:  "warn",
			DevAction:   "warn",
		},
		{
			ID:          "forbid_drop_truncate",
			Category:    "高危 DDL",
			Name:        "限制 DROP / TRUNCATE 高危操作",
			Description: "生产环境拦截 DROP TABLE/DATABASE 与 TRUNCATE 语句",
			ProdAction:  "block",
			TestAction:  "warn",
			DevAction:   "off",
		},
		{
			ID:          "forbid_select_star",
			Category:    "查询规范",
			Name:        "不建议使用 SELECT * 查询",
			Description: "建议显式指定所需列名，减少宽表 I/O 与回表消耗",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
		},
		{
			ID:          "require_create_primary_key",
			Category:    "建表规范",
			Name:        "建表必须包含主键 (PRIMARY KEY)",
			Description: "保障主从复制、行级对比与线上数据订正的唯一行定位能力",
			ProdAction:  "block",
			TestAction:  "warn",
			DevAction:   "warn",
		},
		{
			ID:          "require_table_comment",
			Category:    "建表规范",
			Name:        "新建表建议包含表注释 (COMMENT)",
			Description: "提升数据字典可读性与研发协作效率",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
		},
		{
			ID:          "max_varchar_length",
			Category:    "字段规范",
			Name:        "限制 VARCHAR 字段最大长度",
			Description: "避免无界超长 VARCHAR 影响行格式与排序内存分配",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
			Threshold:   512,
			Unit:        "字符",
		},
		{
			ID:          "max_index_columns",
			Category:    "索引规范",
			Name:        "限制单索引最多包含列数",
			Description: "联合索引过宽会明显增大写入与 B+Tree 维护开销",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
			Threshold:   5,
			Unit:        "列",
		},
		{
			ID:          "forbid_leading_wildcard_like",
			Category:    "性能规范",
			Name:        "禁止 LIKE 左模糊匹配 ('%...')",
			Description: "前导通配符无法使用常规 B-Tree 索引，易触发全表扫描",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
		},
		{
			ID:          "forbid_implicit_insert_columns",
			Category:    "DML 规范",
			Name:        "禁止不写字段列表的 INSERT VALUES",
			Description: "表结构加减字段时隐式 INSERT 易导致错位或报错",
			ProdAction:  "warn",
			TestAction:  "warn",
			DevAction:   "off",
		},
		{
			ID:          "require_limit_on_select",
			Category:    "性能规范",
			Name:        "无聚合 SELECT 建议限制返回行数 (LIMIT / ROWNUM / TOP)",
			Description: "降低生产库大结果集全量扫描与内存膨胀风险",
			ProdAction:  "warn",
			TestAction:  "off",
			DevAction:   "off",
		},
	}
}

func normalizeAction(v, fallback string) string {
	switch strings.ToLower(strings.TrimSpace(v)) {
	case "off", "warn", "block":
		return strings.ToLower(strings.TrimSpace(v))
	default:
		return fallback
	}
}

// MergeWithDefaults merges persisted/submitted rules with built-in defaults safely.
func MergeWithDefaults(custom []RuleConfig) []RuleConfig {
	defaults := DefaultRules()
	byID := make(map[string]RuleConfig, len(custom))
	for _, r := range custom {
		id := strings.TrimSpace(r.ID)
		if id != "" {
			byID[id] = r
		}
	}
	out := make([]RuleConfig, len(defaults))
	for i, def := range defaults {
		merged := def
		if c, ok := byID[def.ID]; ok {
			merged.ProdAction = normalizeAction(c.ProdAction, def.ProdAction)
			merged.TestAction = normalizeAction(c.TestAction, def.TestAction)
			merged.DevAction = normalizeAction(c.DevAction, def.DevAction)
			if def.Threshold > 0 && c.Threshold > 0 {
				t := c.Threshold
				if t < 1 {
					t = 1
				}
				if t > 65535 {
					t = 65535
				}
				merged.Threshold = t
			}
		}
		out[i] = merged
	}
	return out
}

// ActionForEnv resolves the effective rule action for an environment tier.
func ActionForEnv(rule RuleConfig, envTier string) string {
	switch strings.ToLower(strings.TrimSpace(envTier)) {
	case "prod", "production", "staging":
		return normalizeAction(rule.ProdAction, "off")
	case "test", "qa":
		return normalizeAction(rule.TestAction, "off")
	default:
		return normalizeAction(rule.DevAction, "off")
	}
}

type stmtSlice struct {
	index        int
	raw          string
	masked       string
	leadingSpace string
	startLine    int
	startCol     int
	endLine      int
	endCol       int
}

func splitStatementsWithPositions(sqlText string) []stmtSlice {
	n := len(sqlText)
	if n == 0 {
		return nil
	}
	maskedBytes := make([]byte, n)
	inSingle := false
	inDouble := false
	inBacktick := false
	inLineComment := false
	inBlockComment := false

	type sepSpan struct {
		start int
		end   int
	}
	var rawParts []sepSpan
	stmtStart := 0

	for i := 0; i < n; i++ {
		ch := sqlText[i]
		nxt := byte(0)
		if i+1 < n {
			nxt = sqlText[i+1]
		}
		if inLineComment {
			if ch == '\n' {
				inLineComment = false
				maskedBytes[i] = '\n'
			} else {
				maskedBytes[i] = ' '
			}
			continue
		}
		if inBlockComment {
			if ch == '*' && nxt == '/' {
				maskedBytes[i] = ' '
				maskedBytes[i+1] = ' '
				inBlockComment = false
				i++
			} else if ch == '\n' {
				maskedBytes[i] = '\n'
			} else {
				maskedBytes[i] = ' '
			}
			continue
		}
		if inSingle {
			if ch == '\'' {
				if nxt == '\'' {
					maskedBytes[i] = ' '
					maskedBytes[i+1] = ' '
					i++
				} else {
					maskedBytes[i] = '\''
					inSingle = false
				}
			} else if ch == '\n' {
				maskedBytes[i] = '\n'
			} else {
				maskedBytes[i] = ' '
				if ch == '\\' && i+1 < n {
					if sqlText[i+1] == '\n' {
						maskedBytes[i+1] = '\n'
					} else {
						maskedBytes[i+1] = ' '
					}
					i++
				}
			}
			continue
		}
		if inDouble {
			maskedBytes[i] = ch
			if ch == '"' {
				if nxt == '"' {
					maskedBytes[i+1] = '"'
					i++
				} else {
					inDouble = false
				}
			}
			continue
		}
		if inBacktick {
			maskedBytes[i] = ch
			if ch == '`' {
				if nxt == '`' {
					maskedBytes[i+1] = '`'
					i++
				} else {
					inBacktick = false
				}
			}
			continue
		}

		if ch == '-' && nxt == '-' {
			inLineComment = true
			maskedBytes[i] = ' '
			maskedBytes[i+1] = ' '
			i++
			continue
		}
		if ch == '/' && nxt == '*' {
			inBlockComment = true
			maskedBytes[i] = ' '
			maskedBytes[i+1] = ' '
			i++
			continue
		}
		if ch == '\'' {
			inSingle = true
			maskedBytes[i] = '\''
			continue
		}
		if ch == '"' {
			inDouble = true
			maskedBytes[i] = ch
			continue
		}
		if ch == '`' {
			inBacktick = true
			maskedBytes[i] = ch
			continue
		}
		if ch == ';' {
			rawParts = append(rawParts, sepSpan{start: stmtStart, end: i})
			stmtStart = i + 1
			maskedBytes[i] = ';'
			continue
		}
		maskedBytes[i] = ch
	}
	if stmtStart < n {
		rawParts = append(rawParts, sepSpan{start: stmtStart, end: n})
	}

	lineColAt := func(offset int) (int, int) {
		if offset < 0 {
			offset = 0
		}
		if offset > n {
			offset = n
		}
		line := 1
		col := 1
		for i := 0; i < offset; i++ {
			if sqlText[i] == '\n' {
				line++
				col = 1
			} else {
				col++
			}
		}
		return line, col
	}

	out := make([]stmtSlice, 0, len(rawParts))
	for _, sp := range rawParts {
		mSub := string(maskedBytes[sp.start:sp.end])
		// Find first non-whitespace byte in masked statement (ignores comments & whitespace)
		firstNonWS := -1
		lastNonWS := -1
		for i := sp.start; i < sp.end; i++ {
			b := maskedBytes[i]
			if b != ' ' && b != '\t' && b != '\n' && b != '\r' {
				if firstNonWS < 0 {
					firstNonWS = i
				}
				lastNonWS = i
			}
		}
		if firstNonWS < 0 {
			continue
		}
		sLine, sCol := lineColAt(firstNonWS)
		eLine, eCol := lineColAt(lastNonWS + 1)
		rawTrim := strings.TrimSpace(sqlText[firstNonWS : lastNonWS+1])
		_ = mSub
		out = append(out, stmtSlice{
			index:     len(out),
			raw:       rawTrim,
			masked:    strings.TrimSpace(string(maskedBytes[firstNonWS : lastNonWS+1])),
			startLine: sLine,
			startCol:  sCol,
			endLine:   eLine,
			endCol:    eCol,
		})
	}
	return out
}

func previewOf(raw string) string {
	oneLine := strings.Join(strings.Fields(raw), " ")
	if len(oneLine) > 120 {
		return oneLine[:120]
	}
	return oneLine
}

var (
	reLeadingUpdate     = regexp.MustCompile(`(?is)^\s*UPDATE\b`)
	reLeadingDelete     = regexp.MustCompile(`(?is)^\s*DELETE\b`)
	reHasWhere          = regexp.MustCompile(`(?is)\bWHERE\b`)
	reDropOrTruncate    = regexp.MustCompile(`(?is)^\s*(DROP\s+(?:TABLE|DATABASE|SCHEMA|VIEW|INDEX)|TRUNCATE\s+(?:TABLE\s+)?)\b`)
	reSelectStar        = regexp.MustCompile(`(?is)^\s*SELECT\s+(?:DISTINCT\s+)?(?:\*|[\w$"` + "`" + `]+\.\*)(?:\s|,|$|\bFROM\b)`)
	reCreateTable       = regexp.MustCompile(`(?is)^\s*CREATE\s+(?:OR\s+REPLACE\s+)?(?:GLOBAL\s+TEMPORARY\s+|TEMPORARY\s+)?TABLE\b`)
	reHasPrimaryKey     = regexp.MustCompile(`(?is)\bPRIMARY\s+KEY\b`)
	reHasComment        = regexp.MustCompile(`(?is)\bCOMMENT\b`)
	reVarcharLen        = regexp.MustCompile(`(?is)\bN?VARCHAR2?\s*\(\s*(\d+)\s*\)`)
	reCreateIndexCols   = regexp.MustCompile(`(?is)^\s*CREATE\s+(?:UNIQUE\s+|BITMAP\s+)?INDEX\b[^()]*\(([^)]+)\)`)
	reLikeLeadingWild   = regexp.MustCompile(`(?is)\b(?:I?LIKE)\s+N?'\s*%`)
	reInsertNoCols      = regexp.MustCompile(`(?is)^\s*INSERT\s+(?:IGNORE\s+)?INTO\s+[^\s(]+\s+(?:VALUES|VALUE)\b`)
	reLeadingSelect     = regexp.MustCompile(`(?is)^\s*SELECT\b`)
	reHasLimitClause    = regexp.MustCompile(`(?is)\b(?:LIMIT|ROWNUM|FETCH\s+(?:FIRST|NEXT)|TOP)\b`)
	reHasAggregateOrCnt = regexp.MustCompile(`(?is)\b(?:COUNT|SUM|AVG|MIN|MAX)\s*\(`)
)

// Evaluate runs all active rules for envTier against sqlText and returns ordered violations.
func Evaluate(sqlText, envTier string, rules []RuleConfig) []Violation {
	stmts := splitStatementsWithPositions(sqlText)
	if len(stmts) == 0 {
		return nil
	}
	merged := MergeWithDefaults(rules)
	ruleByID := make(map[string]RuleConfig, len(merged))
	for _, r := range merged {
		ruleByID[r.ID] = r
	}

	var violations []Violation
	add := func(st stmtSlice, ruleID, msg string) {
		r, ok := ruleByID[ruleID]
		if !ok {
			return
		}
		act := ActionForEnv(r, envTier)
		if act == "off" {
			return
		}
		sev := "warning"
		if act == "block" {
			sev = "error"
		}
		violations = append(violations, Violation{
			RuleID:           r.ID,
			RuleName:         r.Name,
			Action:           act,
			Severity:         sev,
			Line:             st.startLine,
			Column:           st.startCol,
			EndLine:          st.endLine,
			EndColumn:        st.endCol,
			StatementIndex:   st.index,
			StatementPreview: previewOf(st.raw),
			Message:          msg,
		})
	}

	hasFollowUpComment := func(stmts []stmtSlice, idx int) bool {
		if idx+1 >= len(stmts) {
			return false
		}
		return strings.HasPrefix(strings.ToUpper(stmts[idx+1].masked), "COMMENT ON TABLE")
	}

	for i, st := range stmts {
		m := st.masked
		if (reLeadingUpdate.MatchString(m) || reLeadingDelete.MatchString(m)) && !reHasWhere.MatchString(m) {
			add(st, "forbid_dml_without_where", "检测到缺少 WHERE 条件的 UPDATE/DELETE 语句，存在全表数据风险")
		}
		if reDropOrTruncate.MatchString(m) {
			add(st, "forbid_drop_truncate", "检测到 DROP / TRUNCATE 高危对象破坏性操作")
		}
		if reSelectStar.MatchString(m) {
			add(st, "forbid_select_star", "检测到 SELECT * 全列查询，建议显式列出所需字段")
		}
		if reCreateTable.MatchString(m) {
			if !reHasPrimaryKey.MatchString(m) {
				add(st, "require_create_primary_key", "CREATE TABLE 语句缺少 PRIMARY KEY 主键约束")
			}
			if !reHasComment.MatchString(m) && !hasFollowUpComment(stmts, i) {
				add(st, "require_table_comment", "CREATE TABLE 语句建议补充 COMMENT 表注释或 COMMENT ON TABLE")
			}
			if r, ok := ruleByID["max_varchar_length"]; ok && r.Threshold > 0 {
				for _, match := range reVarcharLen.FindAllStringSubmatch(m, -1) {
					if len(match) >= 2 {
						if l, err := strconv.Atoi(match[1]); err == nil && l > r.Threshold {
							add(st, "max_varchar_length", fmt.Sprintf("VARCHAR 长度 (%d) 超过规范上限 (%d)", l, r.Threshold))
							break
						}
					}
				}
			}
		}
		if idxMatch := reCreateIndexCols.FindStringSubmatch(m); len(idxMatch) >= 2 {
			if r, ok := ruleByID["max_index_columns"]; ok && r.Threshold > 0 {
				cols := strings.Split(idxMatch[1], ",")
				if len(cols) > r.Threshold {
					add(st, "max_index_columns", fmt.Sprintf("索引包含列数 (%d) 超过上限 (%d)", len(cols), r.Threshold))
				}
			}
		}
		if reLikeLeadingWild.MatchString(st.raw) {
			add(st, "forbid_leading_wildcard_like", "检测到左模糊 LIKE '%...'，通常无法命中 B-Tree 索引")
		}
		if reInsertNoCols.MatchString(m) {
			add(st, "forbid_implicit_insert_columns", "INSERT INTO 未显式指定目标字段列表 (col1, col2, ...)")
		}
		if reLeadingSelect.MatchString(m) &&
			strings.Contains(strings.ToUpper(m), "FROM") &&
			!reHasLimitClause.MatchString(m) &&
			!reHasAggregateOrCnt.MatchString(m) {
			add(st, "require_limit_on_select", "常规 SELECT 查询建议携带 LIMIT / ROWNUM / FETCH / TOP 控制返回规模")
		}
	}

	return violations
}
