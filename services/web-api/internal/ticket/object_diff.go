package ticket

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const (
	maxDiffObjects      = 12
	maxDiffPayloadBytes = 64 * 1024
	maxSyntaxDiags      = 20
)

// ObjectSemanticChange describes one structured syntax/semantic difference between old and new object definitions.
type ObjectSemanticChange struct {
	Category string `json:"category"` // column | index | constraint | foreign_key | parameter | return_type | projection | dependency | transaction | attribute | statement | object
	Action   string `json:"action"`   // added | removed | modified | renamed | reordered
	Target   string `json:"target"`
	Summary  string `json:"summary"`
	Before   string `json:"before,omitempty"`
	After    string `json:"after,omitempty"`
	Severity string `json:"severity"` // info | warning | breaking
}

// ObjectSyntaxDiagnostic captures one lexical/syntax/semantic diagnostic reported for a modified object.
type ObjectSyntaxDiagnostic struct {
	Severity string `json:"severity"` // error | warning | info
	Line     int    `json:"line,omitempty"`
	Column   int    `json:"column,omitempty"`
	Message  string `json:"message"`
}

// ObjectDiffItem captures old-vs-new definitions and syntax/semantic analysis for a changed schema object.
type ObjectDiffItem struct {
	ObjectKind        string                   `json:"objectKind"` // table | view | materialized_view | function | procedure | trigger | package
	Schema            string                   `json:"schema,omitempty"`
	ObjectName        string                   `json:"objectName"`
	NodeKey           string                   `json:"nodeKey,omitempty"`
	ChangeType        string                   `json:"changeType"` // create | alter | replace | drop
	ExistedBefore     bool                     `json:"existedBefore"`
	BeforeDDL         string                   `json:"beforeDdl,omitempty"`
	AfterDDL          string                   `json:"afterDdl,omitempty"`
	ChangeSQL         string                   `json:"changeSql,omitempty"`
	AddedLines        int                      `json:"addedLines"`
	RemovedLines      int                      `json:"removedLines"`
	Summary           string                   `json:"summary"`
	HasBreakingChange bool                     `json:"hasBreakingChange"`
	SemanticChanges   []ObjectSemanticChange   `json:"semanticChanges,omitempty"`
	SyntaxDiagnostics []ObjectSyntaxDiagnostic `json:"syntaxDiagnostics,omitempty"`
	SourceNote        string                   `json:"sourceNote,omitempty"`
}

type ddlObjectTarget struct {
	ObjectKind string
	Schema     string
	ObjectName string
	ChangeType string
	Statements []string
}

// AnalyzeObjectDiffs inspects DDL/routine changes in sqlText against the live database
// and computes old-vs-new definitions plus semantic change items.
// It returns an error whenever an existing object's live definition cannot be fetched.
func (s *Service) AnalyzeObjectDiffs(
	ctx context.Context,
	userID string,
	asset db.Asset,
	database string,
	schema string,
	sqlText string,
	clientHints []ObjectDiffItem,
) ([]ObjectDiffItem, error) {
	if strings.TrimSpace(sqlText) == "" && len(clientHints) == 0 {
		return nil, nil
	}
	targetDB := firstNonEmpty(strings.TrimSpace(database), asset.DBName)
	defaultSchema := strings.TrimSpace(schema)

	targets := extractDDLTargets(sqlText, defaultSchema, asset.DriverKey)
	hintByKey := make(map[string]ObjectDiffItem, len(clientHints)*2)
	hintByBare := make(map[string]ObjectDiffItem, len(clientHints))
	for _, h := range clientHints {
		k := diffTargetKey(h.ObjectKind, firstNonEmpty(h.Schema, defaultSchema), h.ObjectName)
		if k != "::" {
			hintByKey[k] = h
		}
		bare := diffTargetKey(h.ObjectKind, "", h.ObjectName)
		if bare != "::" {
			if _, exists := hintByBare[bare]; !exists {
				hintByBare[bare] = h
			}
		}
	}
	if len(targets) == 0 && len(clientHints) > 0 {
		for _, h := range clientHints {
			if strings.TrimSpace(h.ObjectName) == "" {
				continue
			}
			targets = append(targets, ddlObjectTarget{
				ObjectKind: normalizeObjectKind(h.ObjectKind),
				Schema:     firstNonEmpty(strings.TrimSpace(h.Schema), defaultSchema),
				ObjectName: strings.TrimSpace(h.ObjectName),
				ChangeType: firstNonEmpty(strings.TrimSpace(h.ChangeType), "alter"),
				Statements: []string{firstNonEmpty(strings.TrimSpace(h.ChangeSQL), strings.TrimSpace(sqlText))},
			})
		}
	}
	if len(targets) == 0 {
		return nil, nil
	}
	if len(targets) > maxDiffObjects {
		targets = targets[:maxDiffObjects]
	}

	if s.worker == nil {
		return nil, errors.New("数据库执行引擎未就绪，无法拉取目标库对象原定义")
	}

	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if s.vault == nil {
			return nil, errors.New("凭据加密组件未就绪，无法解密目标数据源凭据以拉取对象原定义")
		}
		if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
			return nil, fmt.Errorf("解密目标数据源凭据失败，无法拉取对象原定义: %w", err)
		}
	}
	sslMode := strings.TrimSpace(sec.Options["sslMode"])
	prof := worker.Profile{
		ConnectionID: asset.ID,
		Driver:       asset.DriverKey,
		Host:         asset.Host,
		Port:         asset.Port,
		Database:     targetDB,
		User:         asset.Username,
		Password:     sec.Password,
		Environment:  asset.EnvTier,
		ReadOnly:     worker.EffectiveReadOnly(asset.DriverKey, asset.ReadOnly),
		TLSEnabled:   sslMode == "require" || sslMode == "verify-ca" || sslMode == "verify-full",
		SSLMode:      sslMode,
		Options:      drivers.ApplyInstalledJarOption(s.driversDir, asset.DriverKey, sec.Options),
	}

	var cachedDiags []ObjectSyntaxDiagnostic
	if strings.TrimSpace(sqlText) != "" {
		profCopy := prof
		diagParams := worker.DiagnoseSQLParams{
			Driver:       asset.DriverKey,
			Database:     targetDB,
			Schema:       defaultSchema,
			SQL:          sqlText,
			TenantUserID: userID,
			ConnectionID: asset.ID,
			Profile:      &profCopy,
		}
		if dRes, dErr := s.worker.DiagnoseSQL(ctx, diagParams); dErr == nil {
			for _, d := range dRes.Diagnostics {
				cachedDiags = append(cachedDiags, ObjectSyntaxDiagnostic{
					Severity: firstNonEmpty(strings.ToLower(strings.TrimSpace(d.Severity)), "info"),
					Line:     d.Line,
					Column:   d.Column,
					Message:  d.Message,
				})
				if len(cachedDiags) >= maxSyntaxDiags {
					break
				}
			}
		}
	}

	out := make([]ObjectDiffItem, 0, len(targets))
	for _, tgt := range targets {
		hint, okHint := hintByKey[diffTargetKey(tgt.ObjectKind, tgt.Schema, tgt.ObjectName)]
		if !okHint {
			hint, okHint = hintByBare[diffTargetKey(tgt.ObjectKind, "", tgt.ObjectName)]
		}
		if !okHint && len(clientHints) == 1 && len(targets) == 1 &&
			normalizeObjectKind(clientHints[0].ObjectKind) == normalizeObjectKind(tgt.ObjectKind) {
			hint = clientHints[0]
		}
		var stmtParts []string
		for _, st := range tgt.Statements {
			stTrim := strings.TrimSpace(st)
			if stTrim == "" {
				continue
			}
			if !strings.HasSuffix(stTrim, ";") {
				stTrim += ";"
			}
			stmtParts = append(stmtParts, stTrim)
		}
		changeSQL := strings.Join(stmtParts, "\n")
		if changeSQL == "" {
			changeSQL = strings.TrimSpace(hint.ChangeSQL)
		}
		item := ObjectDiffItem{
			ObjectKind: normalizeObjectKind(tgt.ObjectKind),
			Schema:     tgt.Schema,
			ObjectName: tgt.ObjectName,
			NodeKey:    strings.TrimSpace(hint.NodeKey),
			ChangeType: firstNonEmpty(tgt.ChangeType, hint.ChangeType),
			ChangeSQL:  changeSQL,
		}

		if item.ObjectKind == "table" {
			if err := s.populateTableDiff(ctx, userID, asset.DriverKey, targetDB, prof, &item, hint); err != nil {
				return nil, err
			}
		} else {
			if err := s.populateSourceObjectDiff(ctx, userID, targetDB, prof, &item, hint); err != nil {
				return nil, err
			}
		}

		if item.BeforeDDL != "" || item.AfterDDL != "" {
			item.AddedLines, item.RemovedLines = countLineDiffStats(item.BeforeDDL, item.AfterDDL)
		} else if item.ChangeSQL != "" {
			item.AddedLines, item.RemovedLines = countLineDiffStats("", item.ChangeSQL)
		}

		for _, sc := range item.SemanticChanges {
			if sc.Severity == "breaking" {
				item.HasBreakingChange = true
				break
			}
		}
		if len(cachedDiags) > 0 {
			item.SyntaxDiagnostics = cachedDiags
		}
		item.Summary = buildObjectDiffSummary(item)
		item.BeforeDDL = truncateDiffText(item.BeforeDDL, maxDiffPayloadBytes)
		item.AfterDDL = truncateDiffText(item.AfterDDL, maxDiffPayloadBytes)
		item.ChangeSQL = truncateDiffText(item.ChangeSQL, maxDiffPayloadBytes)
		out = append(out, item)
	}
	return out, nil
}

var ifExistsClauseRe = regexp.MustCompile(`(?i)\bIF\s+EXISTS\b`)

func hasIfExistsClause(sqlText string) bool {
	return ifExistsClauseRe.MatchString(stripCommentsAndStringsForScan(sqlText))
}

func objectKindLabel(kind string) string {
	switch normalizeObjectKind(kind) {
	case "table":
		return "数据表"
	case "view":
		return "视图"
	case "materialized_view":
		return "物化视图"
	case "function":
		return "函数"
	case "procedure":
		return "存储过程"
	case "trigger":
		return "触发器"
	case "package":
		return "程序包"
	default:
		return "对象"
	}
}

func formatDiffObjectName(schema, name string) string {
	if strings.TrimSpace(schema) != "" {
		return strings.TrimSpace(schema) + "." + strings.TrimSpace(name)
	}
	return strings.TrimSpace(name)
}

func (s *Service) populateTableDiff(
	ctx context.Context,
	userID string,
	driverKey string,
	targetDB string,
	prof worker.Profile,
	item *ObjectDiffItem,
	hint ObjectDiffItem,
) error {
	if strings.TrimSpace(item.ObjectName) == "" {
		return errors.New("未识别到目标表名，无法拉取数据表原定义")
	}
	qualifiedName := formatDiffObjectName(item.Schema, item.ObjectName)
	detail, err := s.worker.TableDetail(ctx, worker.TableDetailParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		Database:     targetDB,
		Schema:       item.Schema,
		Table:        item.ObjectName,
		Kind:         "table",
	})
	if err != nil {
		return fmt.Errorf("拉取目标库数据表 %s 原定义失败: %w", qualifiedName, err)
	}

	var beforeModel *parsedTableModel
	if detail.Exists {
		item.ExistedBefore = true
		if strings.TrimSpace(detail.DDL) != "" {
			item.BeforeDDL = strings.TrimSpace(detail.DDL)
			beforeModel = parseCreateTableModel(item.BeforeDDL, item.Schema, item.ObjectName)
		}
		if beforeModel == nil || len(beforeModel.Columns) == 0 {
			synthesized := tableModelFromDetail(detail, item.Schema, item.ObjectName)
			if synthesized != nil && len(synthesized.Columns) > 0 {
				beforeModel = synthesized
				if item.BeforeDDL == "" {
					item.BeforeDDL = renderTableModelDDL(synthesized, driverKey)
				}
			}
		}
		if strings.TrimSpace(item.BeforeDDL) == "" {
			return fmt.Errorf("目标库数据表 %s 已存在，但未能拉取到表结构定义", qualifiedName)
		}
	} else {
		hintExpectsExisting := hint.ExistedBefore || strings.TrimSpace(hint.BeforeDDL) != ""
		if item.ChangeType == "alter" || hintExpectsExisting || (item.ChangeType == "drop" && !hasIfExistsClause(item.ChangeSQL)) {
			return fmt.Errorf("未能在目标库中查找到数据表 %s 的原定义，无法生成变更对比（请检查当前数据库/Schema 或表名大小写）", qualifiedName)
		}
		item.ExistedBefore = false
		if item.ChangeType == "drop" {
			item.SourceNote = "目标库当前不存在该表（IF EXISTS）"
		} else {
			item.SourceNote = "目标库当前不存在该表（新建对象）"
		}
	}

	if item.ChangeType == "drop" {
		item.AfterDDL = ""
	} else if strings.TrimSpace(hint.AfterDDL) != "" {
		item.AfterDDL = strings.TrimSpace(hint.AfterDDL)
	} else if item.ChangeType == "create" {
		item.AfterDDL = item.ChangeSQL
	} else if beforeModel != nil {
		afterModel := cloneTableModel(beforeModel)
		applyTableChanges(afterModel, item.ChangeSQL)
		item.AfterDDL = renderTableModelDDL(afterModel, driverKey)
	} else {
		item.AfterDDL = item.ChangeSQL
	}

	item.SemanticChanges = analyzeTableSemantics(beforeModel, item.BeforeDDL, item.AfterDDL, item.ChangeSQL, item.ChangeType, item.ExistedBefore, driverKey)
	return nil
}

func (s *Service) populateSourceObjectDiff(
	ctx context.Context,
	userID string,
	targetDB string,
	prof worker.Profile,
	item *ObjectDiffItem,
	hint ObjectDiffItem,
) error {
	kindLabel := objectKindLabel(item.ObjectKind)
	if strings.TrimSpace(item.ObjectName) == "" {
		return fmt.Errorf("未识别到目标%s名称，无法拉取对象原定义", kindLabel)
	}
	qualifiedName := formatDiffObjectName(item.Schema, item.ObjectName)
	srcRes, err := s.worker.ObjectSource(ctx, worker.ObjectSourceParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		Node: worker.CatalogNode{
			Kind:     workerNodeKind(item.ObjectKind),
			Name:     item.ObjectName,
			Object:   item.ObjectName,
			Database: targetDB,
			Schema:   item.Schema,
			Key:      hint.NodeKey,
		},
	})
	if err != nil {
		return fmt.Errorf("拉取目标库%s %s 原定义失败: %w", kindLabel, qualifiedName, err)
	}

	if srcRes.Exists {
		if strings.TrimSpace(srcRes.SQL) == "" {
			return fmt.Errorf("目标库%s %s 已存在，但未能拉取到原始定义源码", kindLabel, qualifiedName)
		}
		item.ExistedBefore = true
		item.BeforeDDL = strings.TrimSpace(srcRes.SQL)
	} else {
		hintExpectsExisting := hint.ExistedBefore || strings.TrimSpace(hint.BeforeDDL) != ""
		if item.ChangeType == "alter" || hintExpectsExisting || (item.ChangeType == "drop" && !hasIfExistsClause(item.ChangeSQL)) {
			return fmt.Errorf("未能在目标库中查找到%s %s 的原定义，无法生成变更对比（请检查当前数据库/Schema 或对象名称大小写）", kindLabel, qualifiedName)
		}
		item.ExistedBefore = false
		if item.ChangeType == "replace" {
			item.ChangeType = "create"
		}
		if item.ChangeType == "drop" {
			item.SourceNote = "目标库当前不存在该对象（IF EXISTS）"
		} else {
			item.SourceNote = "目标库当前不存在该对象（新建对象）"
		}
	}

	if item.ChangeType == "drop" {
		item.AfterDDL = ""
	} else if strings.TrimSpace(hint.AfterDDL) != "" {
		item.AfterDDL = strings.TrimSpace(hint.AfterDDL)
	} else {
		item.AfterDDL = item.ChangeSQL
	}

	if item.ExistedBefore && item.ChangeType == "create" {
		item.ChangeType = "replace"
	}

	if item.ObjectKind == "view" || item.ObjectKind == "materialized_view" {
		item.SemanticChanges = analyzeViewSemantics(item.BeforeDDL, item.AfterDDL, item.ChangeType, item.ExistedBefore)
	} else {
		item.SemanticChanges = analyzeRoutineSemantics(item.ObjectKind, item.BeforeDDL, item.AfterDDL, item.ChangeType, item.ExistedBefore)
	}
	return nil
}

func workerNodeKind(objectKind string) string {
	switch normalizeObjectKind(objectKind) {
	case "materialized_view":
		return "materializedView"
	default:
		return normalizeObjectKind(objectKind)
	}
}

func normalizeObjectKind(kind string) string {
	switch strings.ToLower(strings.TrimSpace(kind)) {
	case "materializedview", "materialized_view", "mview":
		return "materialized_view"
	case "table", "view", "function", "procedure", "trigger", "package":
		return strings.ToLower(strings.TrimSpace(kind))
	default:
		return "table"
	}
}

func diffTargetKey(kind, schema, name string) string {
	return normalizeObjectKind(kind) + ":" + strings.ToLower(strings.TrimSpace(unquoteIdent(schema))) + ":" + strings.ToLower(strings.TrimSpace(unquoteIdent(name)))
}

func truncateDiffText(s string, maxBytes int) string {
	if len(s) <= maxBytes {
		return s
	}
	cut := maxBytes
	for cut > 0 && (s[cut]&0xc0) == 0x80 {
		cut--
	}
	return s[:cut] + "\n-- [内容过长，已截断保留前 64KB]"
}

// =============================================================================
// Lexer-aware DDL Splitter & Target Extraction
// =============================================================================

func splitDDLUnits(sqlText string) []string {
	var units []string
	var cur strings.Builder
	n := len(sqlText)
	inCompoundRoutine := false
	beginDepth := 0
	caseDepth := 0
	var recentWords []string

	flushUnit := func() {
		s := strings.TrimSpace(cur.String())
		if s != "" {
			units = append(units, s)
		}
		cur.Reset()
		inCompoundRoutine = false
		beginDepth = 0
		caseDepth = 0
		recentWords = nil
	}

	readWord := func(start int) (string, int) {
		j := start
		for j < n && isIdentPart(sqlText[j]) {
			j++
		}
		return strings.ToUpper(sqlText[start:j]), j
	}

	peekNextWord := func(pos int) string {
		p := skipWSAndComments(sqlText, pos)
		if p < n && isIdentStart(sqlText[p]) {
			w, _ := readWord(p)
			return w
		}
		return ""
	}

	i := 0
	for i < n {
		ch := sqlText[i]

		// Line comment -- ... or # ...
		if (ch == '-' && i+1 < n && sqlText[i+1] == '-') || ch == '#' {
			start := i
			for i < n && sqlText[i] != '\n' {
				i++
			}
			cur.WriteString(sqlText[start:i])
			continue
		}

		// Block comment /* ... */
		if ch == '/' && i+1 < n && sqlText[i+1] == '*' {
			start := i
			i += 2
			for i+1 < n && !(sqlText[i] == '*' && sqlText[i+1] == '/') {
				i++
			}
			if i+1 < n {
				i += 2
			} else {
				i = n
			}
			cur.WriteString(sqlText[start:i])
			continue
		}

		// Oracle/DM8 standalone "/" delimiter line
		if ch == '/' && (i == 0 || sqlText[i-1] == '\n') {
			j := i + 1
			for j < n && (sqlText[j] == ' ' || sqlText[j] == '\t' || sqlText[j] == '\r') {
				j++
			}
			if j == n || sqlText[j] == '\n' {
				flushUnit()
				if j < n {
					j++
				}
				i = j
				continue
			}
		}

		// Quoted strings & identifiers
		if ch == '\'' || ch == '"' || ch == '`' {
			quote := ch
			start := i
			i++
			for i < n {
				if sqlText[i] == '\\' && quote == '\'' && i+1 < n {
					i += 2
					continue
				}
				if sqlText[i] == quote {
					if i+1 < n && sqlText[i+1] == quote {
						i += 2
						continue
					}
					i++
					break
				}
				i++
			}
			cur.WriteString(sqlText[start:i])
			continue
		}

		// PostgreSQL dollar-quoted body $$...$$ or $tag$...$tag$
		if ch == '$' {
			if tag, tagEnd := matchDollarQuoteTag(sqlText, i); tag != "" {
				closeIdx := strings.Index(sqlText[tagEnd:], tag)
				if closeIdx >= 0 {
					endPos := tagEnd + closeIdx + len(tag)
					cur.WriteString(sqlText[i:endPos])
					i = endPos
					continue
				}
			}
		}

		// Keyword / block depth tracking
		if isIdentStart(ch) {
			word, endPos := readWord(i)
			cur.WriteString(sqlText[i:endPos])
			prevWord := ""
			if len(recentWords) > 0 {
				prevWord = recentWords[len(recentWords)-1]
			}
			recentWords = append(recentWords, word)
			if len(recentWords) > 10 {
				recentWords = recentWords[len(recentWords)-10:]
			}

			if !inCompoundRoutine && len(recentWords) >= 2 && recentWords[0] == "CREATE" {
				if word == "FUNCTION" || word == "PROCEDURE" || word == "TRIGGER" || word == "PACKAGE" {
					inCompoundRoutine = true
				}
			}

			if inCompoundRoutine {
				nextW := peekNextWord(endPos)
				switch word {
				case "BEGIN":
					if nextW != "TRANSACTION" && nextW != "WORK" {
						beginDepth++
					}
				case "CASE":
					if prevWord != "END" {
						caseDepth++
					}
				case "END":
					switch nextW {
					case "IF", "LOOP", "WHILE", "FOR", "REPEAT", "SWITCH":
						// Compound control footer, does not close BEGIN block.
					case "CASE":
						if caseDepth > 0 {
							caseDepth--
						}
					default:
						if caseDepth > 0 {
							caseDepth--
						} else if beginDepth > 0 {
							beginDepth--
						}
					}
				}
			}

			i = endPos
			continue
		}

		if ch == ';' {
			if !inCompoundRoutine || beginDepth <= 0 {
				flushUnit()
				i++
				continue
			}
		}

		cur.WriteByte(ch)
		i++
	}

	if s := strings.TrimSpace(cur.String()); s != "" {
		units = append(units, s)
	}
	return units
}

func matchDollarQuoteTag(s string, pos int) (string, int) {
	if pos >= len(s) || s[pos] != '$' {
		return "", pos
	}
	j := pos + 1
	for j < len(s) && (isIdentPart(s[j]) || s[j] == '_') {
		j++
	}
	if j < len(s) && s[j] == '$' {
		return s[pos : j+1], j + 1
	}
	return "", pos
}

func skipWSAndComments(s string, pos int) int {
	n := len(s)
	for pos < n {
		pos = skipWS(s, pos)
		if pos+1 < n && s[pos] == '-' && s[pos+1] == '-' {
			pos += 2
			for pos < n && s[pos] != '\n' {
				pos++
			}
			continue
		}
		if pos+1 < n && s[pos] == '/' && s[pos+1] == '*' {
			pos += 2
			for pos+1 < n && !(s[pos] == '*' && s[pos+1] == '/') {
				pos++
			}
			if pos+1 < n {
				pos += 2
			} else {
				pos = n
			}
			continue
		}
		break
	}
	return pos
}

func nextUpperWord(s string, pos int) (string, int) {
	w, np := nextWord(s, pos)
	return strings.ToUpper(w), np
}

func extractDDLTargets(sqlText, defaultSchema, driverKey string) []ddlObjectTarget {
	units := splitDDLUnits(sqlText)
	grouped := make(map[string]*ddlObjectTarget)
	var order []string

	addTarget := func(kind, rawName, changeType, stmt string) {
		objSchema, bareName, _ := splitSchemaAndTable(rawName, defaultSchema, driverKey)
		if bareName == "" {
			return
		}
		k := diffTargetKey(kind, objSchema, bareName)
		existing, ok := grouped[k]
		if !ok {
			existing = &ddlObjectTarget{
				ObjectKind: kind,
				Schema:     objSchema,
				ObjectName: bareName,
				ChangeType: changeType,
			}
			grouped[k] = existing
			order = append(order, k)
		} else if changeType == "drop" {
			existing.ChangeType = "drop"
		}
		existing.Statements = append(existing.Statements, stmt)
	}

	for _, unit := range units {
		body := strings.TrimSpace(stripLeadingSQLComments(unit))
		if body == "" {
			continue
		}
		w1, p := nextUpperWord(body, 0)
		switch w1 {
		case "CREATE":
			changeType := "create"
			for {
				nextW, np := nextUpperWord(body, p)
				if nextW == "" {
					break
				}
				if nextW == "OR" {
					nw2, np2 := nextUpperWord(body, np)
					if nw2 == "REPLACE" {
						changeType = "replace"
						p = np2
						continue
					}
				}
				if isModifier(nextW, "TEMP", "TEMPORARY", "GLOBAL", "LOCAL", "UNIQUE", "FULLTEXT", "SPATIAL", "EDITIONABLE", "NONEDITIONABLE") {
					p = np
					continue
				}
				if strings.HasPrefix(nextW, "DEFINER") || strings.HasPrefix(nextW, "ALGORITHM") || strings.HasPrefix(nextW, "SQL") {
					// Skip DEFINER = ... / ALGORITHM = ... / SQL SECURITY ...
					p = skipAttributeClause(body, p)
					continue
				}
				switch nextW {
				case "TABLE":
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("table", raw, changeType, unit)
					}
				case "MATERIALIZED":
					nw2, np2 := nextUpperWord(body, np)
					if nw2 == "VIEW" {
						np2 = skipIfExistsClause(body, np2, true)
						if raw, _ := scanQualifiedIdentifier(body, np2); raw != "" {
							addTarget("materialized_view", raw, changeType, unit)
						}
					}
				case "VIEW":
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("view", raw, changeType, unit)
					}
				case "FUNCTION":
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("function", raw, changeType, unit)
					}
				case "PROCEDURE":
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("procedure", raw, changeType, unit)
					}
				case "TRIGGER":
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("trigger", raw, changeType, unit)
					}
				case "PACKAGE":
					nw2, np2 := nextUpperWord(body, np)
					if nw2 == "BODY" {
						np = np2
					}
					np = skipIfExistsClause(body, np, true)
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("package", raw, "replace", unit)
					}
				case "INDEX":
					onIdx := findTopLevelKeyword(body, np, "ON")
					if onIdx >= 0 {
						if raw, _ := scanQualifiedIdentifier(body, onIdx+2); raw != "" {
							addTarget("table", raw, "alter", unit)
						}
					}
				}
				break
			}

		case "ALTER":
			for {
				nextW, np := nextUpperWord(body, p)
				if nextW == "" {
					break
				}
				if strings.HasPrefix(nextW, "DEFINER") || strings.HasPrefix(nextW, "ALGORITHM") || strings.HasPrefix(nextW, "SQL") {
					p = skipAttributeClause(body, p)
					continue
				}
				switch nextW {
				case "TABLE":
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("table", raw, "alter", unit)
					}
				case "MATERIALIZED":
					nw2, np2 := nextUpperWord(body, np)
					if nw2 == "VIEW" {
						if raw, _ := scanQualifiedIdentifier(body, np2); raw != "" {
							addTarget("materialized_view", raw, "alter", unit)
						}
					}
				case "VIEW":
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("view", raw, "alter", unit)
					}
				case "FUNCTION":
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("function", raw, "alter", unit)
					}
				case "PROCEDURE":
					if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
						addTarget("procedure", raw, "alter", unit)
					}
				}
				break
			}

		case "DROP":
			nextW, np := nextUpperWord(body, p)
			switch nextW {
			case "TABLE":
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("table", raw, "drop", unit)
				}
			case "MATERIALIZED":
				nw2, np2 := nextUpperWord(body, np)
				if nw2 == "VIEW" {
					np2 = skipIfExistsClause(body, np2, false)
					if raw, _ := scanQualifiedIdentifier(body, np2); raw != "" {
						addTarget("materialized_view", raw, "drop", unit)
					}
				}
			case "VIEW":
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("view", raw, "drop", unit)
				}
			case "FUNCTION":
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("function", raw, "drop", unit)
				}
			case "PROCEDURE":
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("procedure", raw, "drop", unit)
				}
			case "TRIGGER":
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("trigger", raw, "drop", unit)
				}
			case "PACKAGE":
				nw2, np2 := nextUpperWord(body, np)
				if nw2 == "BODY" {
					np = np2
				}
				np = skipIfExistsClause(body, np, false)
				if raw, _ := scanQualifiedIdentifier(body, np); raw != "" {
					addTarget("package", raw, "drop", unit)
				}
			case "INDEX":
				onIdx := findTopLevelKeyword(body, np, "ON")
				if onIdx >= 0 {
					if raw, _ := scanQualifiedIdentifier(body, onIdx+2); raw != "" {
						addTarget("table", raw, "alter", unit)
					}
				}
			}

		case "COMMENT":
			onW, np := nextUpperWord(body, p)
			if onW == "ON" {
				kindW, kp := nextUpperWord(body, np)
				if kindW == "TABLE" {
					if raw, _ := scanQualifiedIdentifier(body, kp); raw != "" {
						addTarget("table", raw, "alter", unit)
					}
				} else if kindW == "COLUMN" {
					if raw, _ := scanQualifiedIdentifier(body, kp); raw != "" {
						parts := strings.Split(raw, ".")
						if len(parts) >= 2 {
							tblRaw := strings.Join(parts[:len(parts)-1], ".")
							addTarget("table", tblRaw, "alter", unit)
						}
					}
				}
			}
		}
	}

	out := make([]ddlObjectTarget, 0, len(order))
	for _, k := range order {
		out = append(out, *grouped[k])
	}
	return out
}

func skipAttributeClause(s string, pos int) int {
	w, p := nextUpperWord(s, pos)
	if w == "SQL" {
		w2, p2 := nextUpperWord(s, p)
		if w2 == "SECURITY" {
			_, p3 := nextWord(s, p2)
			return p3
		}
		return p
	}
	// DEFINER = `u`@`h` or ALGORITHM = MERGE
	p = skipWS(s, p)
	if p < len(s) && s[p] == '=' {
		p = skipWS(s, p+1)
		if w == "DEFINER" {
			_, p = scanQualifiedIdentifier(s, p)
			p = skipWS(s, p)
			if p < len(s) && s[p] == '@' {
				_, p = scanQualifiedIdentifier(s, p+1)
			}
			return p
		}
		_, p = nextWord(s, p)
		return p
	}
	return p
}

func skipIfExistsClause(s string, pos int, withNot bool) int {
	w1, p1 := nextUpperWord(s, pos)
	if w1 != "IF" {
		return pos
	}
	if withNot {
		w2, p2 := nextUpperWord(s, p1)
		w3, p3 := nextUpperWord(s, p2)
		if w2 == "NOT" && w3 == "EXISTS" {
			return p3
		}
		return pos
	}
	w2, p2 := nextUpperWord(s, p1)
	if w2 == "EXISTS" {
		return p2
	}
	return pos
}

// =============================================================================
// Table Model Parser, Mutator & Semantic Diff
// =============================================================================

type parsedColumnModel struct {
	Name          string
	Type          string
	Nullable      bool
	PrimaryKey    bool
	AutoIncrement bool
	DefaultValue  string
	Comment       string
}

type parsedIndexModel struct {
	Name    string
	Unique  bool
	Columns []string
	Raw     string
}

type parsedConstraintModel struct {
	Name string
	Kind string // primary_key | unique | foreign_key | check
	Raw  string
}

type parsedTableModel struct {
	Schema      string
	Name        string
	Comment     string
	Columns     []parsedColumnModel
	Indexes     []parsedIndexModel
	Constraints []parsedConstraintModel
}

func cloneTableModel(m *parsedTableModel) *parsedTableModel {
	if m == nil {
		return nil
	}
	cp := *m
	cp.Columns = append([]parsedColumnModel(nil), m.Columns...)
	cp.Indexes = make([]parsedIndexModel, len(m.Indexes))
	for i, idx := range m.Indexes {
		cp.Indexes[i] = idx
		cp.Indexes[i].Columns = append([]string(nil), idx.Columns...)
	}
	cp.Constraints = append([]parsedConstraintModel(nil), m.Constraints...)
	return &cp
}

func tableModelFromDetail(detail worker.TableDetailResult, schema, table string) *parsedTableModel {
	model := &parsedTableModel{
		Schema:  schema,
		Name:    table,
		Comment: detail.Comment,
	}
	var cols []struct {
		Name          string `json:"name"`
		Type          string `json:"type"`
		Nullable      bool   `json:"nullable"`
		PrimaryKey    bool   `json:"primaryKey"`
		AutoIncrement bool   `json:"autoIncrement"`
		DefaultValue  string `json:"defaultValue"`
		Comment       string `json:"comment"`
	}
	if len(detail.Columns) > 0 && json.Unmarshal(detail.Columns, &cols) == nil {
		for _, c := range cols {
			if strings.TrimSpace(c.Name) == "" {
				continue
			}
			model.Columns = append(model.Columns, parsedColumnModel{
				Name:          c.Name,
				Type:          c.Type,
				Nullable:      c.Nullable,
				PrimaryKey:    c.PrimaryKey,
				AutoIncrement: c.AutoIncrement,
				DefaultValue:  c.DefaultValue,
				Comment:       c.Comment,
			})
		}
	}
	var objs []struct {
		Kind    string   `json:"kind"`
		Name    string   `json:"name"`
		Unique  bool     `json:"unique"`
		Columns []string `json:"columns"`
		Detail  string   `json:"detail"`
	}
	if len(detail.Objects) > 0 && json.Unmarshal(detail.Objects, &objs) == nil {
		for _, o := range objs {
			k := strings.ToLower(strings.TrimSpace(o.Kind))
			if strings.Contains(k, "index") {
				model.Indexes = append(model.Indexes, parsedIndexModel{
					Name:    o.Name,
					Unique:  o.Unique || strings.Contains(strings.ToUpper(o.Detail), "UNIQUE"),
					Columns: o.Columns,
					Raw:     o.Detail,
				})
			} else if strings.Contains(k, "foreign") || strings.Contains(k, "constraint") || strings.Contains(k, "check") {
				model.Constraints = append(model.Constraints, parsedConstraintModel{
					Name: o.Name,
					Kind: k,
					Raw:  o.Detail,
				})
			}
		}
	}
	return model
}

func parseCreateTableModel(ddl, defaultSchema, defaultTable string) *parsedTableModel {
	trimmed := strings.TrimSpace(stripLeadingSQLComments(ddl))
	if trimmed == "" {
		return nil
	}
	upper := strings.ToUpper(trimmed)
	if !strings.Contains(upper, "CREATE") || !strings.Contains(upper, "TABLE") {
		return nil
	}
	openIdx := strings.IndexByte(trimmed, '(')
	if openIdx < 0 {
		return nil
	}
	closeIdx := findMatchingParen(trimmed, openIdx)
	if closeIdx <= openIdx {
		return nil
	}
	model := &parsedTableModel{
		Schema: defaultSchema,
		Name:   defaultTable,
	}
	if rawName, _ := scanQualifiedIdentifierAfterTable(trimmed[:openIdx]); rawName != "" {
		sch, bare, _ := splitSchemaAndTable(rawName, defaultSchema, "")
		if sch != "" {
			model.Schema = sch
		}
		if bare != "" {
			model.Name = bare
		}
	}

	body := trimmed[openIdx+1 : closeIdx]
	items := splitTopLevelComma(body)
	var pkCols []string
	for _, rawItem := range items {
		item := strings.TrimSpace(rawItem)
		if item == "" {
			continue
		}
		w1, p := nextUpperWord(item, 0)
		upperItem := strings.ToUpper(item)
		switch w1 {
		case "PRIMARY":
			if kOpen := strings.IndexByte(item, '('); kOpen >= 0 {
				if kClose := findMatchingParen(item, kOpen); kClose > kOpen {
					for _, col := range splitTopLevelComma(item[kOpen+1 : kClose]) {
						pkCols = append(pkCols, strings.ToLower(unquoteIdent(strings.TrimSpace(col))))
					}
				}
			}
			model.Constraints = append(model.Constraints, parsedConstraintModel{Name: "PRIMARY", Kind: "primary_key", Raw: item})
		case "CONSTRAINT":
			cName, np := scanSingleIdentifier(item, p)
			cKindW, _ := nextUpperWord(item, np)
			cKind := "check"
			if cKindW == "PRIMARY" {
				cKind = "primary_key"
				if kOpen := strings.IndexByte(item[np:], '('); kOpen >= 0 {
					absOpen := np + kOpen
					if kClose := findMatchingParen(item, absOpen); kClose > absOpen {
						for _, col := range splitTopLevelComma(item[absOpen+1 : kClose]) {
							pkCols = append(pkCols, strings.ToLower(unquoteIdent(strings.TrimSpace(col))))
						}
					}
				}
			} else if cKindW == "FOREIGN" {
				cKind = "foreign_key"
			} else if cKindW == "UNIQUE" {
				cKind = "unique"
			}
			model.Constraints = append(model.Constraints, parsedConstraintModel{Name: unquoteIdent(cName), Kind: cKind, Raw: item})
		case "UNIQUE":
			model.Indexes = append(model.Indexes, parseInlineIndexDef(item, true))
		case "INDEX", "KEY", "FULLTEXT", "SPATIAL":
			model.Indexes = append(model.Indexes, parseInlineIndexDef(item, strings.Contains(upperItem, "UNIQUE")))
		case "FOREIGN":
			model.Constraints = append(model.Constraints, parsedConstraintModel{Kind: "foreign_key", Raw: item})
		case "CHECK":
			model.Constraints = append(model.Constraints, parsedConstraintModel{Kind: "check", Raw: item})
		default:
			if col, ok := parseColumnDefinition(item); ok {
				if col.PrimaryKey {
					pkCols = append(pkCols, strings.ToLower(col.Name))
				}
				model.Columns = append(model.Columns, col)
			}
		}
	}
	for i := range model.Columns {
		low := strings.ToLower(model.Columns[i].Name)
		for _, pk := range pkCols {
			if low == pk {
				model.Columns[i].PrimaryKey = true
				model.Columns[i].Nullable = false
			}
		}
	}
	trailer := trimmed[closeIdx+1:]
	if m := regexp.MustCompile(`(?i)\bCOMMENT\s*=?\s*'((?:[^']|'')*)'`).FindStringSubmatch(trailer); len(m) > 1 {
		model.Comment = strings.ReplaceAll(m[1], "''", "'")
	}
	return model
}

func scanQualifiedIdentifierAfterTable(header string) (string, int) {
	pos := 0
	for pos < len(header) {
		w, np := nextUpperWord(header, pos)
		if w == "" {
			return "", pos
		}
		if w == "TABLE" {
			np = skipIfExistsClause(header, np, true)
			return scanQualifiedIdentifier(header, np)
		}
		pos = np
	}
	return "", 0
}

func parseInlineIndexDef(item string, unique bool) parsedIndexModel {
	idx := parsedIndexModel{Unique: unique, Raw: item}
	pos := 0
	for pos < len(item) {
		w, np := nextUpperWord(item, pos)
		if w != "" && isModifier(w, "UNIQUE", "INDEX", "KEY", "FULLTEXT", "SPATIAL") {
			pos = np
			continue
		}
		rawName, _ := scanSingleIdentifier(item, pos)
		idx.Name = unquoteIdent(rawName)
		break
	}
	if kOpen := strings.IndexByte(item, '('); kOpen >= 0 {
		if kClose := findMatchingParen(item, kOpen); kClose > kOpen {
			for _, c := range splitTopLevelComma(item[kOpen+1 : kClose]) {
				col := unquoteIdent(strings.TrimSpace(c))
				if idxSpace := strings.IndexByte(col, ' '); idxSpace > 0 {
					col = col[:idxSpace]
				}
				if col != "" {
					idx.Columns = append(idx.Columns, col)
				}
			}
		}
	}
	return idx
}

func parseColumnDefinition(def string) (parsedColumnModel, bool) {
	trimmed := strings.TrimSpace(def)
	colNameRaw, pos := scanSingleIdentifier(trimmed, 0)
	colName := unquoteIdent(colNameRaw)
	if colName == "" {
		return parsedColumnModel{}, false
	}
	rest := strings.TrimSpace(trimmed[pos:])
	if rest == "" {
		return parsedColumnModel{}, false
	}
	typeStr, attrPos := scanColumnDataType(rest)
	attrs := strings.TrimSpace(rest[attrPos:])
	upperAttrs := strings.ToUpper(attrs)

	col := parsedColumnModel{
		Name:          colName,
		Type:          strings.TrimSpace(typeStr),
		Nullable:      true,
		PrimaryKey:    strings.Contains(upperAttrs, "PRIMARY KEY"),
		AutoIncrement: strings.Contains(upperAttrs, "AUTO_INCREMENT") || strings.Contains(upperAttrs, "IDENTITY") || strings.Contains(strings.ToUpper(typeStr), "SERIAL"),
	}
	if strings.Contains(upperAttrs, "NOT NULL") || col.PrimaryKey {
		col.Nullable = false
	}
	if m := regexp.MustCompile(`(?i)\bDEFAULT\s+((?:'(?:[^']|'')*')|(?:\([^)]*\))|[^\s,]+)`).FindStringSubmatch(attrs); len(m) > 1 {
		col.DefaultValue = strings.TrimSpace(m[1])
	}
	if m := regexp.MustCompile(`(?i)\bCOMMENT\s+'((?:[^']|'')*)'`).FindStringSubmatch(attrs); len(m) > 1 {
		col.Comment = strings.ReplaceAll(m[1], "''", "'")
	}
	return col, true
}

func scanColumnDataType(s string) (string, int) {
	n := len(s)
	pos := skipWS(s, 0)
	start := pos
	var parts []string
	for pos < n {
		w, np := nextWord(s, pos)
		if w == "" {
			break
		}
		if len(parts) > 0 && isModifier(w, "NOT", "NULL", "DEFAULT", "PRIMARY", "UNIQUE", "CHECK", "REFERENCES", "COMMENT", "AUTO_INCREMENT", "AUTOINCREMENT", "IDENTITY", "GENERATED", "COLLATE", "CONSTRAINT", "ON") {
			break
		}
		end := np
		after := skipWS(s, np)
		if after < n && s[after] == '(' {
			if closeParen := findMatchingParen(s, after); closeParen > after {
				end = closeParen + 1
			}
		}
		parts = append(parts, strings.TrimSpace(s[pos:end]))
		pos = end
		// Handle multi-word types like DOUBLE PRECISION, TIMESTAMP WITH TIME ZONE, CHARACTER VARYING(64), UNSIGNED
		nextW, _ := nextWord(s, pos)
		if isModifier(nextW, "PRECISION", "VARYING", "UNSIGNED", "SIGNED", "ZEROFILL", "WITH", "WITHOUT", "TIME", "ZONE", "BYTE", "CHAR") {
			continue
		}
		break
	}
	if len(parts) == 0 {
		return "", start
	}
	return strings.TrimSpace(s[start:pos]), pos
}

func applyTableChanges(model *parsedTableModel, changeSQL string) {
	if model == nil || strings.TrimSpace(changeSQL) == "" {
		return
	}
	for _, unit := range splitDDLUnits(changeSQL) {
		body := strings.TrimSpace(stripLeadingSQLComments(unit))
		if body == "" {
			continue
		}
		w1, p := nextUpperWord(body, 0)
		switch w1 {
		case "ALTER":
			w2, np := nextUpperWord(body, p)
			if w2 != "TABLE" {
				continue
			}
			_, tp := scanQualifiedIdentifier(body, np)
			clauses := splitTopLevelComma(body[tp:])
			for _, cl := range clauses {
				applySingleAlterClause(model, strings.TrimSpace(cl))
			}
		case "CREATE":
			isUnique := false
			pos := p
			for {
				nw, np := nextUpperWord(body, pos)
				if nw == "" {
					break
				}
				if nw == "UNIQUE" {
					isUnique = true
					pos = np
					continue
				}
				if isModifier(nw, "FULLTEXT", "SPATIAL") {
					pos = np
					continue
				}
				if nw == "INDEX" {
					np = skipIfExistsClause(body, np, true)
					idxNameRaw, _ := scanQualifiedIdentifier(body, np)
					onPos := findTopLevelKeyword(body, np, "ON")
					var cols []string
					if onPos >= 0 {
						if kOpen := strings.IndexByte(body[onPos:], '('); kOpen >= 0 {
							absOpen := onPos + kOpen
							if kClose := findMatchingParen(body, absOpen); kClose > absOpen {
								for _, c := range splitTopLevelComma(body[absOpen+1 : kClose]) {
									col := unquoteIdent(strings.TrimSpace(c))
									if col != "" {
										cols = append(cols, col)
									}
								}
							}
						}
					}
					idxName := unquoteIdent(idxNameRaw)
					if idxName != "" {
						model.Indexes = append(model.Indexes, parsedIndexModel{
							Name:    idxName,
							Unique:  isUnique,
							Columns: cols,
							Raw:     body,
						})
					}
				}
				break
			}
		case "DROP":
			w2, np := nextUpperWord(body, p)
			if w2 == "INDEX" {
				np = skipIfExistsClause(body, np, false)
				idxNameRaw, _ := scanQualifiedIdentifier(body, np)
				removeIndexByName(model, unquoteIdent(idxNameRaw))
			}
		case "COMMENT":
			if m := regexp.MustCompile(`(?is)^COMMENT\s+ON\s+TABLE\s+\S+\s+IS\s+'((?:[^']|'')*)'`).FindStringSubmatch(body); len(m) > 1 {
				model.Comment = strings.ReplaceAll(m[1], "''", "'")
			} else if m := regexp.MustCompile(`(?is)^COMMENT\s+ON\s+COLUMN\s+(\S+)\s+IS\s+'((?:[^']|'')*)'`).FindStringSubmatch(body); len(m) > 2 {
				parts := strings.Split(m[1], ".")
				colName := unquoteIdent(parts[len(parts)-1])
				cmt := strings.ReplaceAll(m[2], "''", "'")
				for i := range model.Columns {
					if strings.EqualFold(model.Columns[i].Name, colName) {
						model.Columns[i].Comment = cmt
					}
				}
			}
		}
	}
}

func applySingleAlterClause(model *parsedTableModel, clause string) {
	if clause == "" {
		return
	}
	w1, p := nextUpperWord(clause, 0)
	switch w1 {
	case "ADD":
		w2, np := nextUpperWord(clause, p)
		switch w2 {
		case "COLUMN":
			np = skipIfExistsClause(clause, np, true)
			if col, ok := parseColumnDefinition(clause[np:]); ok {
				upsertColumn(model, col)
			}
		case "PRIMARY":
			model.Constraints = append(model.Constraints, parsedConstraintModel{Name: "PRIMARY", Kind: "primary_key", Raw: clause})
		case "UNIQUE":
			model.Indexes = append(model.Indexes, parseInlineIndexDef(clause[p:], true))
		case "INDEX", "KEY", "FULLTEXT", "SPATIAL":
			model.Indexes = append(model.Indexes, parseInlineIndexDef(clause[p:], false))
		case "CONSTRAINT", "FOREIGN", "CHECK":
			cName := ""
			if w2 == "CONSTRAINT" {
				rawName, _ := scanSingleIdentifier(clause, np)
				cName = unquoteIdent(rawName)
			}
			model.Constraints = append(model.Constraints, parsedConstraintModel{Name: cName, Kind: strings.ToLower(w2), Raw: clause})
		default:
			if col, ok := parseColumnDefinition(clause[p:]); ok {
				upsertColumn(model, col)
			}
		}
	case "DROP":
		w2, np := nextUpperWord(clause, p)
		switch w2 {
		case "COLUMN":
			np = skipIfExistsClause(clause, np, false)
			rawCol, _ := scanSingleIdentifier(clause, np)
			removeColumnByName(model, unquoteIdent(rawCol))
		case "PRIMARY":
			for i := range model.Columns {
				model.Columns[i].PrimaryKey = false
			}
			removeConstraintByKind(model, "primary_key")
		case "INDEX", "KEY":
			np = skipIfExistsClause(clause, np, false)
			rawIdx, _ := scanSingleIdentifier(clause, np)
			removeIndexByName(model, unquoteIdent(rawIdx))
		case "CONSTRAINT", "FOREIGN", "CHECK":
			if w2 == "FOREIGN" {
				if w3, np3 := nextUpperWord(clause, np); w3 == "KEY" {
					np = np3
				}
			}
			rawCon, _ := scanSingleIdentifier(clause, np)
			removeConstraintByName(model, unquoteIdent(rawCon))
		default:
			rawCol, _ := scanSingleIdentifier(clause, p)
			removeColumnByName(model, unquoteIdent(rawCol))
		}
	case "MODIFY":
		np := p
		if w2, np2 := nextUpperWord(clause, np); w2 == "COLUMN" {
			np = np2
		}
		if col, ok := parseColumnDefinition(clause[np:]); ok {
			upsertColumn(model, col)
		}
	case "CHANGE":
		np := p
		if w2, np2 := nextUpperWord(clause, np); w2 == "COLUMN" {
			np = np2
		}
		oldRaw, np2 := scanSingleIdentifier(clause, np)
		oldName := unquoteIdent(oldRaw)
		if col, ok := parseColumnDefinition(clause[np2:]); ok {
			replaced := false
			for i := range model.Columns {
				if strings.EqualFold(model.Columns[i].Name, oldName) {
					model.Columns[i] = col
					replaced = true
					break
				}
			}
			if !replaced {
				model.Columns = append(model.Columns, col)
			}
		}
	case "ALTER":
		np := p
		if w2, np2 := nextUpperWord(clause, np); w2 == "COLUMN" {
			np = np2
		}
		colRaw, np2 := scanSingleIdentifier(clause, np)
		colName := unquoteIdent(colRaw)
		rest := strings.TrimSpace(clause[np2:])
		upperRest := strings.ToUpper(rest)
		for i := range model.Columns {
			if !strings.EqualFold(model.Columns[i].Name, colName) {
				continue
			}
			if m := regexp.MustCompile(`(?is)^(?:SET\s+DATA\s+)?TYPE\s+(.+?)(?:\s+USING\b.*)?$`).FindStringSubmatch(rest); len(m) > 1 {
				model.Columns[i].Type = strings.TrimSpace(m[1])
			} else if strings.Contains(upperRest, "SET NOT NULL") {
				model.Columns[i].Nullable = false
			} else if strings.Contains(upperRest, "DROP NOT NULL") {
				model.Columns[i].Nullable = true
			} else if m := regexp.MustCompile(`(?is)^SET\s+DEFAULT\s+(.+)$`).FindStringSubmatch(rest); len(m) > 1 {
				model.Columns[i].DefaultValue = strings.TrimSpace(m[1])
			} else if strings.Contains(upperRest, "DROP DEFAULT") {
				model.Columns[i].DefaultValue = ""
			}
		}
	case "RENAME":
		w2, np := nextUpperWord(clause, p)
		if w2 == "COLUMN" {
			oldRaw, np2 := scanSingleIdentifier(clause, np)
			toW, np3 := nextUpperWord(clause, np2)
			if toW == "TO" {
				newRaw, _ := scanSingleIdentifier(clause, np3)
				oldName, newName := unquoteIdent(oldRaw), unquoteIdent(newRaw)
				for i := range model.Columns {
					if strings.EqualFold(model.Columns[i].Name, oldName) {
						model.Columns[i].Name = newName
					}
				}
			}
		} else if w2 == "TO" || w2 == "AS" {
			newRaw, _ := scanQualifiedIdentifier(clause, np)
			if newRaw != "" {
				_, bare, _ := splitSchemaAndTable(newRaw, model.Schema, "")
				if bare != "" {
					model.Name = bare
				}
			}
		}
	case "COMMENT":
		if m := regexp.MustCompile(`(?is)^COMMENT\s*=?\s*'((?:[^']|'')*)'`).FindStringSubmatch(clause); len(m) > 1 {
			model.Comment = strings.ReplaceAll(m[1], "''", "'")
		}
	}
}

func upsertColumn(model *parsedTableModel, col parsedColumnModel) {
	for i := range model.Columns {
		if strings.EqualFold(model.Columns[i].Name, col.Name) {
			model.Columns[i] = col
			return
		}
	}
	model.Columns = append(model.Columns, col)
}

func removeColumnByName(model *parsedTableModel, name string) {
	if name == "" {
		return
	}
	out := model.Columns[:0]
	for _, c := range model.Columns {
		if !strings.EqualFold(c.Name, name) {
			out = append(out, c)
		}
	}
	model.Columns = out
}

func removeIndexByName(model *parsedTableModel, name string) {
	if name == "" {
		return
	}
	out := model.Indexes[:0]
	for _, idx := range model.Indexes {
		if !strings.EqualFold(idx.Name, name) {
			out = append(out, idx)
		}
	}
	model.Indexes = out
}

func removeConstraintByName(model *parsedTableModel, name string) {
	if name == "" {
		return
	}
	out := model.Constraints[:0]
	for _, c := range model.Constraints {
		if !strings.EqualFold(c.Name, name) {
			out = append(out, c)
		}
	}
	model.Constraints = out
}

func removeConstraintByKind(model *parsedTableModel, kind string) {
	out := model.Constraints[:0]
	for _, c := range model.Constraints {
		if c.Kind != kind {
			out = append(out, c)
		}
	}
	model.Constraints = out
}

func renderTableModelDDL(model *parsedTableModel, driverKey string) string {
	if model == nil {
		return ""
	}
	qName := quoteSnapIdent(model.Name, driverKey)
	if model.Schema != "" {
		qName = quoteSnapIdent(model.Schema, driverKey) + "." + qName
	}
	var lines []string
	var pkCols []string
	for _, col := range model.Columns {
		var sb strings.Builder
		sb.WriteString("  ")
		sb.WriteString(quoteSnapIdent(col.Name, driverKey))
		sb.WriteByte(' ')
		sb.WriteString(firstNonEmpty(col.Type, "VARCHAR(255)"))
		if !col.Nullable || col.PrimaryKey {
			sb.WriteString(" NOT NULL")
		} else {
			sb.WriteString(" NULL")
		}
		if col.AutoIncrement {
			sb.WriteString(" AUTO_INCREMENT")
		}
		if col.DefaultValue != "" {
			sb.WriteString(" DEFAULT ")
			sb.WriteString(col.DefaultValue)
		}
		if col.Comment != "" {
			sb.WriteString(" COMMENT '")
			sb.WriteString(strings.ReplaceAll(col.Comment, "'", "''"))
			sb.WriteByte('\'')
		}
		lines = append(lines, sb.String())
		if col.PrimaryKey {
			pkCols = append(pkCols, quoteSnapIdent(col.Name, driverKey))
		}
	}
	if len(pkCols) > 0 {
		lines = append(lines, "  PRIMARY KEY ("+strings.Join(pkCols, ", ")+")")
	}
	for _, idx := range model.Indexes {
		if idx.Raw != "" && len(idx.Columns) == 0 {
			lines = append(lines, "  "+idx.Raw)
			continue
		}
		prefix := "KEY"
		if idx.Unique {
			prefix = "UNIQUE KEY"
		}
		var qCols []string
		for _, c := range idx.Columns {
			qCols = append(qCols, quoteSnapIdent(c, driverKey))
		}
		lines = append(lines, fmt.Sprintf("  %s %s (%s)", prefix, quoteSnapIdent(idx.Name, driverKey), strings.Join(qCols, ", ")))
	}
	for _, con := range model.Constraints {
		if con.Kind == "primary_key" && len(pkCols) > 0 {
			continue
		}
		if con.Raw != "" {
			lines = append(lines, "  "+con.Raw)
		}
	}
	var out strings.Builder
	out.WriteString("CREATE TABLE ")
	out.WriteString(qName)
	out.WriteString(" (\n")
	out.WriteString(strings.Join(lines, ",\n"))
	out.WriteString("\n)")
	if model.Comment != "" {
		out.WriteString(" COMMENT='")
		out.WriteString(strings.ReplaceAll(model.Comment, "'", "''"))
		out.WriteByte('\'')
	}
	out.WriteByte(';')
	return out.String()
}

func analyzeTableSemantics(
	beforeModel *parsedTableModel,
	beforeDDL string,
	afterDDL string,
	changeSQL string,
	changeType string,
	existedBefore bool,
	driverKey string,
) []ObjectSemanticChange {
	var out []ObjectSemanticChange
	if changeType == "drop" {
		out = append(out, ObjectSemanticChange{
			Category: "object",
			Action:   "removed",
			Target:   firstNonEmpty(beforeDDL, "table"),
			Summary:  "删除整张数据表（数据与索引将被移除，属于不可逆高危操作）",
			Severity: "breaking",
		})
		return out
	}

	bModel := beforeModel
	if bModel == nil && strings.TrimSpace(beforeDDL) != "" {
		bModel = parseCreateTableModel(beforeDDL, "", "")
	}
	aModel := parseCreateTableModel(afterDDL, "", "")
	if aModel == nil && bModel != nil && strings.TrimSpace(changeSQL) != "" {
		aModel = cloneTableModel(bModel)
		applyTableChanges(aModel, changeSQL)
	}

	if bModel == nil && aModel != nil {
		for _, c := range aModel.Columns {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "added",
				Target:   c.Name,
				Summary:  fmt.Sprintf("新增列 %s (%s)", c.Name, c.Type),
				After:    formatColumnBrief(c),
				Severity: "info",
			})
		}
		for _, idx := range aModel.Indexes {
			out = append(out, ObjectSemanticChange{
				Category: "index",
				Action:   "added",
				Target:   firstNonEmpty(idx.Name, strings.Join(idx.Columns, ",")),
				Summary:  fmt.Sprintf("新建索引 %s (%s)", idx.Name, strings.Join(idx.Columns, ", ")),
				After:    strings.Join(idx.Columns, ", "),
				Severity: "info",
			})
		}
		return out
	}

	if bModel == nil || aModel == nil {
		return analyzeTableClauseFallback(changeSQL, existedBefore)
	}

	// Detect renamed columns directly from CHANGE/RENAME clauses so we report rename accurately.
	renamedTo := detectColumnRenames(changeSQL)
	renamedOlds := make(map[string]bool)
	for oldC, newC := range renamedTo {
		renamedOlds[strings.ToLower(oldC)] = true
		renamedOlds[strings.ToLower(newC)] = true
		out = append(out, ObjectSemanticChange{
			Category: "column",
			Action:   "renamed",
			Target:   oldC + " -> " + newC,
			Summary:  fmt.Sprintf("重命名列 %s → %s（依赖该列的上游 SQL/视图/应用代码可能失效）", oldC, newC),
			Before:   oldC,
			After:    newC,
			Severity: "breaking",
		})
	}

	oldCols := make(map[string]parsedColumnModel, len(bModel.Columns))
	for _, c := range bModel.Columns {
		oldCols[strings.ToLower(c.Name)] = c
	}
	newCols := make(map[string]parsedColumnModel, len(aModel.Columns))
	for _, c := range aModel.Columns {
		newCols[strings.ToLower(c.Name)] = c
	}

	for _, oc := range bModel.Columns {
		key := strings.ToLower(oc.Name)
		if renamedOlds[key] {
			continue
		}
		nc, exists := newCols[key]
		if !exists {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "removed",
				Target:   oc.Name,
				Summary:  fmt.Sprintf("删除列 %s (%s)（将丢失该列数据并导致引用失效）", oc.Name, oc.Type),
				Before:   formatColumnBrief(oc),
				Severity: "breaking",
			})
			continue
		}
		if !strings.EqualFold(normalizeTypeString(oc.Type), normalizeTypeString(nc.Type)) {
			sev, note := classifyTypeChange(oc.Type, nc.Type)
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "modified",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("修改列 %s 数据类型：%s → %s（%s）", nc.Name, oc.Type, nc.Type, note),
				Before:   oc.Type,
				After:    nc.Type,
				Severity: sev,
			})
		}
		if oc.Nullable && !nc.Nullable {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "modified",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("列 %s 约束收紧为 NOT NULL（若存在 NULL 历史数据则变更失败）", nc.Name),
				Before:   "NULL",
				After:    "NOT NULL",
				Severity: "breaking",
			})
		} else if !oc.Nullable && nc.Nullable {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "modified",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("列 %s 允许为空（NOT NULL → NULL）", nc.Name),
				Before:   "NOT NULL",
				After:    "NULL",
				Severity: "info",
			})
		}
		if oc.PrimaryKey && !nc.PrimaryKey {
			out = append(out, ObjectSemanticChange{
				Category: "constraint",
				Action:   "removed",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("列 %s 移除主键约束", nc.Name),
				Before:   "PRIMARY KEY",
				Severity: "breaking",
			})
		} else if !oc.PrimaryKey && nc.PrimaryKey {
			out = append(out, ObjectSemanticChange{
				Category: "constraint",
				Action:   "added",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("列 %s 新增为主键", nc.Name),
				After:    "PRIMARY KEY",
				Severity: "warning",
			})
		}
		if strings.TrimSpace(oc.DefaultValue) != strings.TrimSpace(nc.DefaultValue) {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "modified",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("修改列 %s 默认值", nc.Name),
				Before:   firstNonEmpty(oc.DefaultValue, "<无>"),
				After:    firstNonEmpty(nc.DefaultValue, "<无>"),
				Severity: "info",
			})
		}
		if strings.TrimSpace(oc.Comment) != strings.TrimSpace(nc.Comment) {
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "modified",
				Target:   nc.Name,
				Summary:  fmt.Sprintf("更新列 %s 注释", nc.Name),
				Before:   oc.Comment,
				After:    nc.Comment,
				Severity: "info",
			})
		}
	}

	for _, nc := range aModel.Columns {
		key := strings.ToLower(nc.Name)
		if renamedOlds[key] {
			continue
		}
		if _, exists := oldCols[key]; !exists {
			sev := "info"
			msg := fmt.Sprintf("新增列 %s (%s)", nc.Name, nc.Type)
			if !nc.Nullable && strings.TrimSpace(nc.DefaultValue) == "" {
				sev = "warning"
				msg = fmt.Sprintf("新增非空列 %s (%s) 且未设置默认值（对存量数据表执行可能失败）", nc.Name, nc.Type)
			}
			out = append(out, ObjectSemanticChange{
				Category: "column",
				Action:   "added",
				Target:   nc.Name,
				Summary:  msg,
				After:    formatColumnBrief(nc),
				Severity: sev,
			})
		}
	}

	// Compare indexes
	oldIdx := make(map[string]parsedIndexModel, len(bModel.Indexes))
	for _, ix := range bModel.Indexes {
		oldIdx[strings.ToLower(firstNonEmpty(ix.Name, strings.Join(ix.Columns, "_")))] = ix
	}
	newIdx := make(map[string]parsedIndexModel, len(aModel.Indexes))
	for _, ix := range aModel.Indexes {
		newIdx[strings.ToLower(firstNonEmpty(ix.Name, strings.Join(ix.Columns, "_")))] = ix
	}
	for k, ix := range oldIdx {
		if _, ok := newIdx[k]; !ok {
			out = append(out, ObjectSemanticChange{
				Category: "index",
				Action:   "removed",
				Target:   ix.Name,
				Summary:  fmt.Sprintf("删除索引 %s（可能影响关联查询性能）", ix.Name),
				Before:   strings.Join(ix.Columns, ", "),
				Severity: "warning",
			})
		}
	}
	for k, ix := range newIdx {
		if _, ok := oldIdx[k]; !ok {
			sev := "info"
			msg := fmt.Sprintf("新增索引 %s (%s)", ix.Name, strings.Join(ix.Columns, ", "))
			if ix.Unique {
				sev = "warning"
				msg = fmt.Sprintf("新增唯一索引 %s (%s)（若存在重复数据将导致构建失败）", ix.Name, strings.Join(ix.Columns, ", "))
			}
			out = append(out, ObjectSemanticChange{
				Category: "index",
				Action:   "added",
				Target:   ix.Name,
				Summary:  msg,
				After:    strings.Join(ix.Columns, ", "),
				Severity: sev,
			})
		}
	}

	// Compare table name & comment
	if !strings.EqualFold(bModel.Name, aModel.Name) && bModel.Name != "" && aModel.Name != "" {
		out = append(out, ObjectSemanticChange{
			Category: "object",
			Action:   "renamed",
			Target:   bModel.Name + " -> " + aModel.Name,
			Summary:  fmt.Sprintf("重命名表 %s → %s（引用该表的查询/视图/外键将受到影响）", bModel.Name, aModel.Name),
			Before:   bModel.Name,
			After:    aModel.Name,
			Severity: "breaking",
		})
	}
	if strings.TrimSpace(bModel.Comment) != strings.TrimSpace(aModel.Comment) {
		out = append(out, ObjectSemanticChange{
			Category: "attribute",
			Action:   "modified",
			Target:   firstNonEmpty(aModel.Name, "table_comment"),
			Summary:  "更新表注释说明",
			Before:   bModel.Comment,
			After:    aModel.Comment,
			Severity: "info",
		})
	}
	_ = driverKey
	return out
}

func analyzeTableClauseFallback(changeSQL string, existedBefore bool) []ObjectSemanticChange {
	var out []ObjectSemanticChange
	for _, unit := range splitDDLUnits(changeSQL) {
		body := strings.TrimSpace(stripLeadingSQLComments(unit))
		if body == "" {
			continue
		}
		if m := regexp.MustCompile(`(?is)\bDROP\s+COLUMN\s+(?:IF\s+EXISTS\s+)?(\S+)`).FindAllStringSubmatch(body, -1); len(m) > 0 {
			for _, hit := range m {
				col := unquoteIdent(hit[1])
				out = append(out, ObjectSemanticChange{
					Category: "column",
					Action:   "removed",
					Target:   col,
					Summary:  fmt.Sprintf("删除列 %s", col),
					Severity: "breaking",
				})
			}
		}
		if m := regexp.MustCompile(`(?is)\bADD\s+(?:COLUMN\s+)?(?:IF\s+NOT\s+EXISTS\s+)?([^\s,(]+)\s+([^\s,]+)`).FindAllStringSubmatch(body, -1); len(m) > 0 {
			for _, hit := range m {
				kw := strings.ToUpper(hit[1])
				if isModifier(kw, "INDEX", "KEY", "UNIQUE", "CONSTRAINT", "PRIMARY", "FOREIGN", "CHECK") {
					continue
				}
				col := unquoteIdent(hit[1])
				out = append(out, ObjectSemanticChange{
					Category: "column",
					Action:   "added",
					Target:   col,
					Summary:  fmt.Sprintf("新增列 %s (%s)", col, hit[2]),
					After:    hit[2],
					Severity: "info",
				})
			}
		}
	}
	if len(out) == 0 && strings.TrimSpace(changeSQL) != "" {
		act := "modified"
		msg := "修改表结构定义"
		if !existedBefore {
			act = "added"
			msg = "新建数据表对象"
		}
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   act,
			Target:   "DDL",
			Summary:  msg,
			Severity: "info",
		})
	}
	return out
}

func detectColumnRenames(changeSQL string) map[string]string {
	out := make(map[string]string)
	for _, re := range []*regexp.Regexp{
		regexp.MustCompile(`(?is)\bRENAME\s+COLUMN\s+([^\s,]+)\s+TO\s+([^\s,;]+)`),
		regexp.MustCompile(`(?is)\bCHANGE\s+(?:COLUMN\s+)?([^\s,]+)\s+([^\s,]+)\s+[A-Z]`),
	} {
		for _, m := range re.FindAllStringSubmatch(changeSQL, -1) {
			oldC := unquoteIdent(m[1])
			newC := unquoteIdent(m[2])
			if oldC != "" && newC != "" && !strings.EqualFold(oldC, newC) {
				out[oldC] = newC
			}
		}
	}
	return out
}

func formatColumnBrief(c parsedColumnModel) string {
	n := "NULL"
	if !c.Nullable {
		n = "NOT NULL"
	}
	return strings.TrimSpace(fmt.Sprintf("%s %s %s", c.Name, c.Type, n))
}

func normalizeTypeString(t string) string {
	return strings.Join(strings.Fields(strings.ToUpper(strings.TrimSpace(t))), " ")
}

func classifyTypeChange(oldType, newType string) (string, string) {
	of, oNums := parseTypeShape(oldType)
	nf, nNums := parseTypeShape(newType)
	if of != nf {
		// Compatible numeric promotion within integer/decimal families
		intRank := map[string]int{"TINYINT": 1, "SMALLINT": 2, "INT2": 2, "MEDIUMINT": 3, "INT": 4, "INTEGER": 4, "INT4": 4, "BIGINT": 5, "INT8": 5}
		if r1, ok1 := intRank[of]; ok1 {
			if r2, ok2 := intRank[nf]; ok2 {
				if r2 > r1 {
					return "warning", "整数位宽扩大"
				}
				return "breaking", "整数位宽缩小，可能发生溢出截断"
			}
		}
		if (of == "CHAR" || of == "VARCHAR" || of == "CHARACTER VARYING") && nf == "TEXT" {
			return "warning", "字符类型放宽为大文本"
		}
		return "breaking", "跨类型家族变更，可能影响兼容性或发生隐式转换失败"
	}
	if len(oNums) > 0 && len(nNums) > 0 {
		if nNums[0] < oNums[0] || (len(oNums) > 1 && len(nNums) > 1 && nNums[1] < oNums[1]) {
			return "breaking", "字段长度或精度缩小，可能导致历史数据截断"
		}
		if nNums[0] > oNums[0] || (len(oNums) > 1 && len(nNums) > 1 && nNums[1] > oNums[1]) {
			return "warning", "字段长度或精度扩大"
		}
	}
	return "warning", "字段类型属性调整"
}

func parseTypeShape(t string) (string, []int) {
	norm := normalizeTypeString(t)
	open := strings.IndexByte(norm, '(')
	family := norm
	var nums []int
	if open >= 0 {
		family = strings.TrimSpace(norm[:open])
		if cl := strings.IndexByte(norm[open:], ')'); cl > 0 {
			for _, part := range strings.Split(norm[open+1:open+cl], ",") {
				if v, err := strconv.Atoi(strings.TrimSpace(part)); err == nil {
					nums = append(nums, v)
				}
			}
		}
	}
	return family, nums
}

// =============================================================================
// View Syntax & Semantic Diff
// =============================================================================

type parsedViewModel struct {
	Columns     []string
	ExprByCol   map[string]string
	FromTables  []string
	WhereExpr   string
	GroupByExpr string
	HavingExpr  string
	OrderByExpr string
	Distinct    bool
	HasUnion    bool
	Security    string
	CheckOption string
}

func parseViewDefinition(ddl string) *parsedViewModel {
	trimmed := strings.TrimSpace(stripLeadingSQLComments(ddl))
	if trimmed == "" {
		return nil
	}
	vm := &parsedViewModel{
		ExprByCol: make(map[string]string),
	}
	upper := strings.ToUpper(trimmed)
	if strings.Contains(upper, "SECURITY DEFINER") {
		vm.Security = "DEFINER"
	} else if strings.Contains(upper, "SECURITY INVOKER") {
		vm.Security = "INVOKER"
	}
	if strings.Contains(upper, "WITH CHECK OPTION") {
		vm.CheckOption = "CHECK OPTION"
	}

	// Explicit column list before AS: CREATE VIEW v(a, b) AS SELECT ...
	var explicitCols []string
	asPos := findTopLevelKeyword(trimmed, 0, "AS")
	if asPos > 0 {
		header := trimmed[:asPos]
		if open := strings.IndexByte(header, '('); open >= 0 {
			if closeIdx := findMatchingParen(header, open); closeIdx > open {
				for _, c := range splitTopLevelComma(header[open+1 : closeIdx]) {
					if name := unquoteIdent(strings.TrimSpace(c)); name != "" {
						explicitCols = append(explicitCols, name)
					}
				}
			}
		}
	}
	queryStart := 0
	if asPos >= 0 {
		queryStart = asPos + 2
	}
	queryBody := strings.TrimSpace(trimmed[queryStart:])
	if queryBody == "" {
		vm.Columns = explicitCols
		return vm
	}

	// Detect UNION
	if findFirstTopLevelKeyword(queryBody, 0, "UNION") >= 0 {
		vm.HasUnion = true
	}

	// Locate main SELECT after optional WITH CTE
	selPos := findTopLevelKeyword(queryBody, 0, "SELECT")
	if selPos >= 0 {
		afterSel := skipWS(queryBody, selPos+6)
		if nw, np := nextWord(queryBody, afterSel); nw == "DISTINCT" {
			vm.Distinct = true
			afterSel = np
		}
		fromPos := findTopLevelKeyword(queryBody, afterSel, "FROM")
		selectEnd := len(queryBody)
		if fromPos >= 0 {
			selectEnd = fromPos
		} else if endKw := findFirstTopLevelKeyword(queryBody, afterSel, "WHERE", "UNION", "ORDER", "LIMIT"); endKw >= 0 {
			selectEnd = endKw
		}
		projRaw := strings.TrimSpace(queryBody[afterSel:selectEnd])
		projItems := splitTopLevelComma(projRaw)
		for idx, expr := range projItems {
			colName := deriveProjectionName(expr, idx)
			if idx < len(explicitCols) && explicitCols[idx] != "" {
				colName = explicitCols[idx]
			}
			vm.Columns = append(vm.Columns, colName)
			vm.ExprByCol[strings.ToLower(colName)] = strings.Join(strings.Fields(expr), " ")
		}

		if fromPos >= 0 {
			clauseEnd := findFirstTopLevelKeyword(queryBody, fromPos+4, "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "UNION", "WITH")
			if clauseEnd < 0 {
				clauseEnd = len(queryBody)
			}
			vm.FromTables = extractReferencedTables(queryBody[fromPos+4 : clauseEnd])
		}
	} else {
		vm.Columns = explicitCols
	}

	vm.WhereExpr = extractClauseSlice(queryBody, "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "UNION")
	vm.GroupByExpr = extractClauseSlice(queryBody, "GROUP", "HAVING", "ORDER", "LIMIT", "UNION")
	vm.HavingExpr = extractClauseSlice(queryBody, "HAVING", "ORDER", "LIMIT", "UNION")
	vm.OrderByExpr = extractClauseSlice(queryBody, "ORDER", "LIMIT", "UNION")
	return vm
}

func deriveProjectionName(expr string, idx int) string {
	trimmed := strings.TrimSpace(expr)
	if trimmed == "" {
		return fmt.Sprintf("col_%d", idx+1)
	}
	// Check trailing "AS alias"
	asPos := -1
	inSingle, inDouble, depth := false, false, 0
	for i := 0; i < len(trimmed); i++ {
		ch := trimmed[i]
		if ch == '\'' && !inDouble {
			inSingle = !inSingle
		} else if ch == '"' && !inSingle {
			inDouble = !inDouble
		} else if !inSingle && !inDouble {
			if ch == '(' {
				depth++
			} else if ch == ')' && depth > 0 {
				depth--
			} else if depth == 0 && (i == 0 || !isIdentPart(trimmed[i-1])) && strings.HasPrefix(strings.ToUpper(trimmed[i:]), "AS") &&
				(i+2 >= len(trimmed) || !isIdentPart(trimmed[i+2])) {
				asPos = i
			}
		}
	}
	if asPos >= 0 {
		if raw, _ := scanSingleIdentifier(trimmed, asPos+2); raw != "" {
			return unquoteIdent(raw)
		}
	}
	if strings.HasSuffix(trimmed, "*") {
		return trimmed
	}
	// Trailing identifier after dot or space
	fields := strings.Fields(trimmed)
	if len(fields) >= 2 {
		last := fields[len(fields)-1]
		if isIdentStart(last[0]) || last[0] == '"' || last[0] == '`' {
			return unquoteIdent(last)
		}
	}
	if dot := strings.LastIndexByte(trimmed, '.'); dot >= 0 && dot+1 < len(trimmed) {
		return unquoteIdent(trimmed[dot+1:])
	}
	return unquoteIdent(trimmed)
}

func extractClauseSlice(q, startKw string, stopKws ...string) string {
	p := findTopLevelKeyword(q, 0, startKw)
	if p < 0 {
		return ""
	}
	end := findFirstTopLevelKeyword(q, p+len(startKw), stopKws...)
	if end < 0 {
		end = len(q)
	}
	return strings.Join(strings.Fields(q[p:end]), " ")
}

func extractReferencedTables(fromClause string) []string {
	var out []string
	seen := make(map[string]bool)
	addTbl := func(raw string) {
		clean := strings.TrimSpace(raw)
		if clean == "" {
			return
		}
		key := strings.ToLower(clean)
		if !seen[key] {
			seen[key] = true
			out = append(out, clean)
		}
	}
	parts := splitTopLevelComma(fromClause)
	joinRe := regexp.MustCompile(`(?is)\b(?:FROM|JOIN)\s+([` + "`" + `"\[\]\w.]+)`)
	for _, p := range parts {
		trim := strings.TrimSpace(p)
		if raw, _ := scanQualifiedIdentifier(trim, 0); raw != "" && !strings.EqualFold(raw, "SELECT") {
			addTbl(raw)
		}
		for _, m := range joinRe.FindAllStringSubmatch(trim, -1) {
			addTbl(m[1])
		}
	}
	return out
}

func analyzeViewSemantics(beforeDDL, afterDDL, changeType string, existedBefore bool) []ObjectSemanticChange {
	var out []ObjectSemanticChange
	if changeType == "drop" {
		return []ObjectSemanticChange{{
			Category: "object",
			Action:   "removed",
			Target:   "VIEW",
			Summary:  "删除视图对象（引用该视图的报表、应用或下游视图将直接报错）",
			Severity: "breaking",
		}}
	}

	bView := parseViewDefinition(beforeDDL)
	aView := parseViewDefinition(afterDDL)
	if bView == nil || aView == nil {
		act := "modified"
		msg := "更新视图查询定义"
		if !existedBefore {
			act = "added"
			msg = "新建视图对象"
		}
		return []ObjectSemanticChange{{
			Category: "statement",
			Action:   act,
			Target:   "VIEW",
			Summary:  msg,
			Severity: "info",
		}}
	}

	oldSet := make(map[string]int, len(bView.Columns))
	for i, c := range bView.Columns {
		oldSet[strings.ToLower(c)] = i
	}
	newSet := make(map[string]int, len(aView.Columns))
	for i, c := range aView.Columns {
		newSet[strings.ToLower(c)] = i
	}

	for _, c := range bView.Columns {
		low := strings.ToLower(c)
		idxNew, ok := newSet[low]
		if !ok {
			out = append(out, ObjectSemanticChange{
				Category: "projection",
				Action:   "removed",
				Target:   c,
				Summary:  fmt.Sprintf("视图移除输出列 %s（下游 SELECT/ORM 映射可能中断）", c),
				Before:   bView.ExprByCol[low],
				Severity: "breaking",
			})
			continue
		}
		if idxOld := oldSet[low]; idxOld != idxNew {
			out = append(out, ObjectSemanticChange{
				Category: "projection",
				Action:   "reordered",
				Target:   c,
				Summary:  fmt.Sprintf("输出列 %s 顺序由第 %d 列调整为第 %d 列", c, idxOld+1, idxNew+1),
				Severity: "warning",
			})
		}
		if bView.ExprByCol[low] != aView.ExprByCol[low] {
			out = append(out, ObjectSemanticChange{
				Category: "projection",
				Action:   "modified",
				Target:   c,
				Summary:  fmt.Sprintf("输出列 %s 计算表达式发生变化", c),
				Before:   bView.ExprByCol[low],
				After:    aView.ExprByCol[low],
				Severity: "warning",
			})
		}
	}
	for _, c := range aView.Columns {
		if _, ok := oldSet[strings.ToLower(c)]; !ok {
			out = append(out, ObjectSemanticChange{
				Category: "projection",
				Action:   "added",
				Target:   c,
				Summary:  fmt.Sprintf("视图新增输出列 %s", c),
				After:    aView.ExprByCol[strings.ToLower(c)],
				Severity: "info",
			})
		}
	}

	oldDeps := strings.Join(bView.FromTables, ", ")
	newDeps := strings.Join(aView.FromTables, ", ")
	if !strings.EqualFold(oldDeps, newDeps) {
		out = append(out, ObjectSemanticChange{
			Category: "dependency",
			Action:   "modified",
			Target:   "FROM / JOIN",
			Summary:  "视图依赖的数据源表或连接关系发生变更",
			Before:   oldDeps,
			After:    newDeps,
			Severity: "warning",
		})
	}
	if !strings.EqualFold(bView.WhereExpr, aView.WhereExpr) {
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   "modified",
			Target:   "WHERE",
			Summary:  "视图过滤条件 (WHERE) 发生变化，影响返回数据范围",
			Before:   firstNonEmpty(bView.WhereExpr, "<无>"),
			After:    firstNonEmpty(aView.WhereExpr, "<无>"),
			Severity: "warning",
		})
	}
	if !strings.EqualFold(bView.GroupByExpr, aView.GroupByExpr) || !strings.EqualFold(bView.HavingExpr, aView.HavingExpr) {
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   "modified",
			Target:   "GROUP BY / HAVING",
			Summary:  "视图聚合分组粒度发生变化",
			Before:   firstNonEmpty(strings.TrimSpace(bView.GroupByExpr+" "+bView.HavingExpr), "<无>"),
			After:    firstNonEmpty(strings.TrimSpace(aView.GroupByExpr+" "+aView.HavingExpr), "<无>"),
			Severity: "warning",
		})
	}
	if bView.Distinct != aView.Distinct || bView.HasUnion != aView.HasUnion {
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   "modified",
			Target:   "DISTINCT / UNION",
			Summary:  "视图去重或集合并集语义发生变更",
			Severity: "warning",
		})
	}
	if bView.Security != aView.Security || bView.CheckOption != aView.CheckOption {
		out = append(out, ObjectSemanticChange{
			Category: "attribute",
			Action:   "modified",
			Target:   "SECURITY / CHECK OPTION",
			Summary:  "视图安全上下文或 CHECK OPTION 属性变化",
			Before:   strings.TrimSpace(bView.Security + " " + bView.CheckOption),
			After:    strings.TrimSpace(aView.Security + " " + aView.CheckOption),
			Severity: "warning",
		})
	}
	return out
}

// =============================================================================
// Function / Procedure / Trigger / Package Syntax & Semantic Diff
// =============================================================================

type parsedParamModel struct {
	Mode       string // IN | OUT | INOUT | VARIADIC
	Name       string
	Type       string
	HasDefault bool
	DefaultVal string
}

type parsedRoutineModel struct {
	Params          []parsedParamModel
	ReturnType      string
	Attributes      []string
	ReadTables      []string
	WriteTables     map[string]string // tableLower -> op kind (INSERT/UPDATE/DELETE/TRUNCATE/DDL)
	SubCalls        []string
	HasTransaction  bool
	HasDynamicSQL   bool
	HasException    bool
	HasUnsafeMutate bool
}

func parseRoutineDefinition(ddl string) *parsedRoutineModel {
	trimmed := strings.TrimSpace(stripLeadingSQLComments(ddl))
	if trimmed == "" {
		return nil
	}
	rm := &parsedRoutineModel{
		WriteTables: make(map[string]string),
	}

	// Extract parameter list from first balanced (...) after routine name.
	openIdx := strings.IndexByte(trimmed, '(')
	bodyStart := 0
	if openIdx >= 0 {
		closeIdx := findMatchingParen(trimmed, openIdx)
		if closeIdx > openIdx {
			paramSlice := trimmed[openIdx+1 : closeIdx]
			for _, rawP := range splitTopLevelComma(paramSlice) {
				if p, ok := parseRoutineParam(rawP); ok {
					rm.Params = append(rm.Params, p)
				}
			}
			bodyStart = closeIdx + 1
		}
	}

	headerTail := trimmed[bodyStart:]
	upperTail := strings.ToUpper(headerTail)
	if m := regexp.MustCompile(`(?is)\bRETURNS?\s+(TABLE\s*\([^)]+\)|[^\s;]+(?:\s*\([^)]+\))?)`).FindStringSubmatch(headerTail); len(m) > 1 {
		rm.ReturnType = strings.Join(strings.Fields(m[1]), " ")
	}
	for _, attr := range []string{"SQL SECURITY DEFINER", "SQL SECURITY INVOKER", "SECURITY DEFINER", "SECURITY INVOKER", "DETERMINISTIC", "NOT DETERMINISTIC", "IMMUTABLE", "STABLE", "VOLATILE", "MODIFIES SQL DATA", "READS SQL DATA", "NO SQL"} {
		if strings.Contains(upperTail, attr) {
			rm.Attributes = append(rm.Attributes, attr)
		}
	}
	if m := regexp.MustCompile(`(?is)\bLANGUAGE\s+([A-Za-z0-9_]+)`).FindStringSubmatch(headerTail); len(m) > 1 {
		rm.Attributes = append(rm.Attributes, "LANGUAGE "+strings.ToUpper(m[1]))
	}

	cleanCode := stripCommentsAndStringsForScan(trimmed)
	upperCode := strings.ToUpper(cleanCode)

	readSet := make(map[string]bool)
	for _, m := range regexp.MustCompile(`(?is)\b(?:FROM|JOIN)\s+([` + "`" + `"\[\]\w.]+)`).FindAllStringSubmatch(cleanCode, -1) {
		tbl := cleanIdentPath(m[1])
		if tbl != "" && !isSQLKeywordNoise(tbl) {
			readSet[tbl] = true
		}
	}
	for tbl := range readSet {
		rm.ReadTables = append(rm.ReadTables, tbl)
	}

	writePatterns := []struct {
		op string
		re *regexp.Regexp
	}{
		{"INSERT", regexp.MustCompile(`(?is)\bINSERT\s+(?:INTO\s+)?([` + "`" + `"\[\]\w.]+)`)},
		{"UPDATE", regexp.MustCompile(`(?is)\bUPDATE\s+([` + "`" + `"\[\]\w.]+)`)},
		{"DELETE", regexp.MustCompile(`(?is)\bDELETE\s+(?:FROM\s+)?([` + "`" + `"\[\]\w.]+)`)},
		{"MERGE", regexp.MustCompile(`(?is)\bMERGE\s+(?:INTO\s+)?([` + "`" + `"\[\]\w.]+)`)},
		{"TRUNCATE", regexp.MustCompile(`(?is)\bTRUNCATE\s+(?:TABLE\s+)?([` + "`" + `"\[\]\w.]+)`)},
		{"DDL", regexp.MustCompile(`(?is)\b(?:CREATE|ALTER|DROP)\s+(?:TABLE|INDEX|VIEW)\s+(?:IF\s+(?:NOT\s+)?EXISTS\s+)?([` + "`" + `"\[\]\w.]+)`)},
	}
	for _, wp := range writePatterns {
		for _, m := range wp.re.FindAllStringSubmatch(cleanCode, -1) {
			tbl := cleanIdentPath(m[1])
			if tbl != "" && !isSQLKeywordNoise(tbl) {
				rm.WriteTables[strings.ToLower(tbl)] = wp.op + ":" + tbl
			}
		}
	}

	callSet := make(map[string]bool)
	for _, m := range regexp.MustCompile(`(?is)\b(?:CALL|PERFORM|EXEC|EXECUTE\s+PROCEDURE)\s+([` + "`" + `"\[\]\w.]+)`).FindAllStringSubmatch(cleanCode, -1) {
		fn := cleanIdentPath(m[1])
		if fn != "" && !isSQLKeywordNoise(fn) {
			callSet[fn] = true
		}
	}
	for fn := range callSet {
		rm.SubCalls = append(rm.SubCalls, fn)
	}

	rm.HasTransaction = regexp.MustCompile(`\b(COMMIT|ROLLBACK|SAVEPOINT|START\s+TRANSACTION)\b`).MatchString(upperCode)
	rm.HasDynamicSQL = regexp.MustCompile(`\b(EXECUTE\s+IMMEDIATE|PREPARE|DBMS_SQL|SP_EXECUTESQL)\b`).MatchString(upperCode)
	rm.HasException = regexp.MustCompile(`\b(EXCEPTION|DECLARE\s+(?:CONTINUE|EXIT)\s+HANDLER|TRY\s*\.\.\.|CATCH)\b`).MatchString(upperCode)

	// Detect DELETE/UPDATE inside routine body without WHERE clause
	for _, stmt := range splitSQLStatements(cleanCode) {
		up := strings.ToUpper(strings.TrimSpace(stmt))
		if (strings.HasPrefix(up, "DELETE ") || strings.HasPrefix(up, "UPDATE ")) && !strings.Contains(up, " WHERE ") {
			rm.HasUnsafeMutate = true
			break
		}
	}
	return rm
}

func parseRoutineParam(raw string) (parsedParamModel, bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return parsedParamModel{}, false
	}
	// Split optional default (= value or DEFAULT value)
	defaultVal := ""
	hasDefault := false
	if idx := findParamDefaultSplit(trimmed); idx >= 0 {
		hasDefault = true
		rest := strings.TrimSpace(trimmed[idx:])
		if strings.HasPrefix(rest, ":=") {
			defaultVal = strings.TrimSpace(rest[2:])
		} else if strings.HasPrefix(rest, "=") {
			defaultVal = strings.TrimSpace(rest[1:])
		} else if strings.HasPrefix(strings.ToUpper(rest), "DEFAULT") {
			defaultVal = strings.TrimSpace(rest[7:])
		}
		trimmed = strings.TrimSpace(trimmed[:idx])
	}
	fields := strings.Fields(trimmed)
	if len(fields) == 0 {
		return parsedParamModel{}, false
	}
	mode := "IN"
	firstUp := strings.ToUpper(fields[0])
	if firstUp == "IN" || firstUp == "OUT" || firstUp == "INOUT" || firstUp == "VARIADIC" {
		mode = firstUp
		fields = fields[1:]
	}
	if len(fields) == 0 {
		return parsedParamModel{}, false
	}
	name := unquoteIdent(fields[0])
	paramType := ""
	if len(fields) >= 2 {
		// Handle Oracle/DM8 "p_name IN NUMBER" vs "IN p_name NUMBER"
		secondUp := strings.ToUpper(fields[1])
		if secondUp == "IN" || secondUp == "OUT" || secondUp == "INOUT" {
			mode = secondUp
			paramType = strings.Join(fields[2:], " ")
		} else {
			paramType = strings.Join(fields[1:], " ")
		}
	} else {
		// Anonymous positional parameter like FUNCTION foo(INTEGER)
		paramType = fields[0]
	}
	return parsedParamModel{
		Mode:       mode,
		Name:       name,
		Type:       strings.ToUpper(strings.TrimSpace(paramType)),
		HasDefault: hasDefault,
		DefaultVal: defaultVal,
	}, true
}

func findParamDefaultSplit(s string) int {
	inSingle := false
	depth := 0
	n := len(s)
	for i := 0; i < n; i++ {
		ch := s[i]
		if ch == '\'' {
			inSingle = !inSingle
			continue
		}
		if inSingle {
			continue
		}
		if ch == '(' {
			depth++
		} else if ch == ')' && depth > 0 {
			depth--
		} else if depth == 0 {
			if (ch == ':' && i+1 < n && s[i+1] == '=') || ch == '=' {
				return i
			}
			if (i == 0 || !isIdentPart(s[i-1])) && i+7 <= n && strings.EqualFold(s[i:i+7], "DEFAULT") && (i+7 == n || !isIdentPart(s[i+7])) {
				return i
			}
		}
	}
	return -1
}

func stripCommentsAndStringsForScan(s string) string {
	var out strings.Builder
	n := len(s)
	for i := 0; i < n; i++ {
		ch := s[i]
		if ch == '-' && i+1 < n && s[i+1] == '-' {
			for i < n && s[i] != '\n' {
				i++
			}
			out.WriteByte('\n')
			continue
		}
		if ch == '/' && i+1 < n && s[i+1] == '*' {
			i += 2
			for i+1 < n && !(s[i] == '*' && s[i+1] == '/') {
				i++
			}
			i++
			out.WriteByte(' ')
			continue
		}
		if ch == '\'' {
			i++
			for i < n {
				if s[i] == '\\' && i+1 < n {
					i += 2
					continue
				}
				if s[i] == '\'' {
					if i+1 < n && s[i+1] == '\'' {
						i += 2
						continue
					}
					break
				}
				i++
			}
			out.WriteString(" '' ")
			continue
		}
		out.WriteByte(ch)
	}
	return out.String()
}

func cleanIdentPath(raw string) string {
	parts := strings.Split(strings.TrimSpace(raw), ".")
	for i := range parts {
		parts[i] = unquoteIdent(strings.TrimSpace(parts[i]))
	}
	return strings.Trim(strings.Join(parts, "."), ".")
}

func isSQLKeywordNoise(s string) bool {
	return isModifier(strings.ToUpper(s), "DUAL", "SELECT", "WHERE", "SET", "VALUES", "INTO", "FROM", "TABLE", "INDEX", "VIEW")
}

func analyzeRoutineSemantics(kind, beforeDDL, afterDDL, changeType string, existedBefore bool) []ObjectSemanticChange {
	var out []ObjectSemanticChange
	label := "例程"
	switch kind {
	case "function":
		label = "函数"
	case "procedure":
		label = "存储过程"
	case "trigger":
		label = "触发器"
	case "package":
		label = "程序包"
	}

	if changeType == "drop" {
		return []ObjectSemanticChange{{
			Category: "object",
			Action:   "removed",
			Target:   label,
			Summary:  fmt.Sprintf("删除%s对象（调用方与应用代码将无法调用）", label),
			Severity: "breaking",
		}}
	}

	bModel := parseRoutineDefinition(beforeDDL)
	aModel := parseRoutineDefinition(afterDDL)
	if bModel == nil && aModel != nil {
		sig := formatRoutineSig(aModel)
		out = append(out, ObjectSemanticChange{
			Category: "object",
			Action:   "added",
			Target:   label,
			Summary:  fmt.Sprintf("新建%s对象 %s", label, sig),
			After:    sig,
			Severity: "info",
		})
		for _, val := range aModel.WriteTables {
			parts := strings.SplitN(val, ":", 2)
			op, tbl := parts[0], parts[1]
			out = append(out, ObjectSemanticChange{
				Category: "dependency",
				Action:   "added",
				Target:   tbl,
				Summary:  fmt.Sprintf("内部包含对表 %s 的 %s 写入操作", tbl, op),
				Severity: "warning",
			})
		}
		if aModel.HasDynamicSQL {
			out = append(out, ObjectSemanticChange{
				Category: "statement",
				Action:   "added",
				Target:   "动态 SQL",
				Summary:  "包含动态 SQL 拼接/执行（EXECUTE IMMEDIATE / PREPARE），建议人工复核注入风险",
				Severity: "warning",
			})
		}
		return out
	}
	if bModel == nil || aModel == nil {
		return nil
	}

	// Compare parameter signature positionally and by name
	minLen := len(bModel.Params)
	if len(aModel.Params) < minLen {
		minLen = len(aModel.Params)
	}
	for i := 0; i < minLen; i++ {
		op := bModel.Params[i]
		np := aModel.Params[i]
		if !strings.EqualFold(op.Mode, np.Mode) || !strings.EqualFold(op.Type, np.Type) {
			out = append(out, ObjectSemanticChange{
				Category: "parameter",
				Action:   "modified",
				Target:   firstNonEmpty(np.Name, fmt.Sprintf("参数#%d", i+1)),
				Summary:  fmt.Sprintf("第 %d 个参数签名变更：%s %s → %s %s（调用方兼容性可能破坏）", i+1, op.Mode, op.Type, np.Mode, np.Type),
				Before:   fmt.Sprintf("%s %s %s", op.Mode, op.Name, op.Type),
				After:    fmt.Sprintf("%s %s %s", np.Mode, np.Name, np.Type),
				Severity: "breaking",
			})
		} else if !strings.EqualFold(op.Name, np.Name) {
			out = append(out, ObjectSemanticChange{
				Category: "parameter",
				Action:   "renamed",
				Target:   op.Name + " -> " + np.Name,
				Summary:  fmt.Sprintf("第 %d 个参数名变更：%s → %s（若使用具名传参将调用失败）", i+1, op.Name, np.Name),
				Before:   op.Name,
				After:    np.Name,
				Severity: "warning",
			})
		} else if op.DefaultVal != np.DefaultVal {
			out = append(out, ObjectSemanticChange{
				Category: "parameter",
				Action:   "modified",
				Target:   np.Name,
				Summary:  fmt.Sprintf("参数 %s 默认值变更", np.Name),
				Before:   firstNonEmpty(op.DefaultVal, "<无>"),
				After:    firstNonEmpty(np.DefaultVal, "<无>"),
				Severity: "info",
			})
		}
	}
	for i := minLen; i < len(bModel.Params); i++ {
		op := bModel.Params[i]
		out = append(out, ObjectSemanticChange{
			Category: "parameter",
			Action:   "removed",
			Target:   firstNonEmpty(op.Name, fmt.Sprintf("参数#%d", i+1)),
			Summary:  fmt.Sprintf("移除参数 %s (%s)（现有调用方将直接报错）", op.Name, op.Type),
			Before:   fmt.Sprintf("%s %s %s", op.Mode, op.Name, op.Type),
			Severity: "breaking",
		})
	}
	for i := minLen; i < len(aModel.Params); i++ {
		np := aModel.Params[i]
		sev := "breaking"
		msg := fmt.Sprintf("新增必填参数 %s (%s)（未带默认值，存量调用方会失败）", np.Name, np.Type)
		if np.HasDefault {
			sev = "info"
			msg = fmt.Sprintf("新增可选参数 %s (%s DEFAULT %s)", np.Name, np.Type, np.DefaultVal)
		}
		out = append(out, ObjectSemanticChange{
			Category: "parameter",
			Action:   "added",
			Target:   firstNonEmpty(np.Name, fmt.Sprintf("参数#%d", i+1)),
			Summary:  msg,
			After:    fmt.Sprintf("%s %s %s", np.Mode, np.Name, np.Type),
			Severity: sev,
		})
	}

	if !strings.EqualFold(bModel.ReturnType, aModel.ReturnType) {
		out = append(out, ObjectSemanticChange{
			Category: "return_type",
			Action:   "modified",
			Target:   "RETURNS",
			Summary:  fmt.Sprintf("返回值类型变化：%s → %s", firstNonEmpty(bModel.ReturnType, "<无>"), firstNonEmpty(aModel.ReturnType, "<无>")),
			Before:   bModel.ReturnType,
			After:    aModel.ReturnType,
			Severity: "breaking",
		})
	}
	oldAttr := strings.Join(bModel.Attributes, ", ")
	newAttr := strings.Join(aModel.Attributes, ", ")
	if !strings.EqualFold(oldAttr, newAttr) {
		out = append(out, ObjectSemanticChange{
			Category: "attribute",
			Action:   "modified",
			Target:   "特性 / 安全属性",
			Summary:  "执行安全上下文或确定性/语言属性发生变化",
			Before:   firstNonEmpty(oldAttr, "<默认>"),
			After:    firstNonEmpty(newAttr, "<默认>"),
			Severity: "warning",
		})
	}

	// Write table impacts added/removed
	for k, val := range aModel.WriteTables {
		if _, ok := bModel.WriteTables[k]; !ok {
			parts := strings.SplitN(val, ":", 2)
			op, tbl := parts[0], parts[1]
			sev := "warning"
			if op == "TRUNCATE" || op == "DDL" {
				sev = "breaking"
			}
			out = append(out, ObjectSemanticChange{
				Category: "dependency",
				Action:   "added",
				Target:   tbl,
				Summary:  fmt.Sprintf("过程体新增对表 %s 的 %s 写入/变更操作", tbl, op),
				After:    op + " " + tbl,
				Severity: sev,
			})
		}
	}
	for k, val := range bModel.WriteTables {
		if _, ok := aModel.WriteTables[k]; !ok {
			parts := strings.SplitN(val, ":", 2)
			out = append(out, ObjectSemanticChange{
				Category: "dependency",
				Action:   "removed",
				Target:   parts[1],
				Summary:  fmt.Sprintf("过程体移除对表 %s 的 %s 写入操作", parts[1], parts[0]),
				Before:   parts[0] + " " + parts[1],
				Severity: "info",
			})
		}
	}

	if !bModel.HasDynamicSQL && aModel.HasDynamicSQL {
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   "added",
			Target:   "动态 SQL",
			Summary:  "新增动态 SQL 执行逻辑（EXECUTE IMMEDIATE / PREPARE），请确认无 SQL 注入风险",
			Severity: "warning",
		})
	}
	if bModel.HasTransaction != aModel.HasTransaction {
		out = append(out, ObjectSemanticChange{
			Category: "transaction",
			Action:   "modified",
			Target:   "事务边界",
			Summary:  "过程内部事务控制语句（COMMIT/ROLLBACK/SAVEPOINT）发生变化",
			Severity: "warning",
		})
	}
	if !bModel.HasUnsafeMutate && aModel.HasUnsafeMutate {
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   "added",
			Target:   "无 WHERE 写操作",
			Summary:  "过程体内出现未带 WHERE 条件的 UPDATE / DELETE 语句",
			Severity: "breaking",
		})
	}

	if len(out) == 0 && strings.TrimSpace(beforeDDL) != strings.TrimSpace(afterDDL) {
		act := "modified"
		msg := fmt.Sprintf("修改%s实现体内部逻辑（签名保持兼容）", label)
		if !existedBefore {
			act = "added"
			msg = fmt.Sprintf("新增%s实现体", label)
		}
		out = append(out, ObjectSemanticChange{
			Category: "statement",
			Action:   act,
			Target:   "实现体逻辑",
			Summary:  msg,
			Severity: "info",
		})
	}
	return out
}

func formatRoutineSig(m *parsedRoutineModel) string {
	var ps []string
	for _, p := range m.Params {
		ps = append(ps, strings.TrimSpace(fmt.Sprintf("%s %s %s", p.Mode, p.Name, p.Type)))
	}
	sig := "(" + strings.Join(ps, ", ") + ")"
	if m.ReturnType != "" {
		sig += " RETURNS " + m.ReturnType
	}
	return sig
}

// =============================================================================
// Shared Parsing, Line Diff & Summary Utilities
// =============================================================================

func splitTopLevelComma(s string) []string {
	var out []string
	var cur strings.Builder
	inSingle, inDouble, inBacktick := false, false, false
	depth := 0
	for i := 0; i < len(s); i++ {
		ch := s[i]
		if ch == '\'' && !inDouble && !inBacktick {
			if inSingle && i+1 < len(s) && s[i+1] == '\'' {
				cur.WriteByte(ch)
				cur.WriteByte(s[i+1])
				i++
				continue
			}
			inSingle = !inSingle
		} else if ch == '"' && !inSingle && !inBacktick {
			inDouble = !inDouble
		} else if ch == '`' && !inSingle && !inDouble {
			inBacktick = !inBacktick
		} else if !inSingle && !inDouble && !inBacktick {
			if ch == '(' {
				depth++
			} else if ch == ')' && depth > 0 {
				depth--
			} else if ch == ',' && depth == 0 {
				out = append(out, strings.TrimSpace(cur.String()))
				cur.Reset()
				continue
			}
		}
		cur.WriteByte(ch)
	}
	if tail := strings.TrimSpace(cur.String()); tail != "" {
		out = append(out, tail)
	}
	return out
}

func countLineDiffStats(beforeText, afterText string) (added int, removed int) {
	a := strings.Split(strings.ReplaceAll(strings.TrimSpace(beforeText), "\r\n", "\n"), "\n")
	b := strings.Split(strings.ReplaceAll(strings.TrimSpace(afterText), "\r\n", "\n"), "\n")
	if strings.TrimSpace(beforeText) == "" {
		a = nil
	}
	if strings.TrimSpace(afterText) == "" {
		b = nil
	}
	m, n := len(a), len(b)
	if m == 0 {
		return n, 0
	}
	if n == 0 {
		return 0, m
	}
	if m*n > 250000 {
		maxLen := m
		if n > maxLen {
			maxLen = n
		}
		for i := 0; i < maxLen; i++ {
			if i < m && i < n && a[i] == b[i] {
				continue
			}
			if i < m {
				removed++
			}
			if i < n {
				added++
			}
		}
		return added, removed
	}

	dp := make([][]int, m+1)
	for i := range dp {
		dp[i] = make([]int, n+1)
	}
	for i := m - 1; i >= 0; i-- {
		for j := n - 1; j >= 0; j-- {
			if a[i] == b[j] {
				dp[i][j] = 1 + dp[i+1][j+1]
			} else if dp[i+1][j] >= dp[i][j+1] {
				dp[i][j] = dp[i+1][j]
			} else {
				dp[i][j] = dp[i][j+1]
			}
		}
	}
	i, j := 0, 0
	for i < m && j < n {
		if a[i] == b[j] {
			i++
			j++
		} else if dp[i+1][j] >= dp[i][j+1] {
			removed++
			i++
		} else {
			added++
			j++
		}
	}
	removed += m - i
	added += n - j
	return added, removed
}

func buildObjectDiffSummary(item ObjectDiffItem) string {
	kindLabel := objectKindLabel(item.ObjectKind)
	target := formatDiffObjectName(item.Schema, item.ObjectName)
	var breakingCnt, warnCnt int
	for _, sc := range item.SemanticChanges {
		if sc.Severity == "breaking" {
			breakingCnt++
		} else if sc.Severity == "warning" {
			warnCnt++
		}
	}
	status := fmt.Sprintf("检测到 %d 项语义变更（+%d / -%d 行）", len(item.SemanticChanges), item.AddedLines, item.RemovedLines)
	if breakingCnt > 0 {
		status = fmt.Sprintf("含 %d 项破坏性变更，共 %d 项语义变更（+%d / -%d 行）", breakingCnt, len(item.SemanticChanges), item.AddedLines, item.RemovedLines)
	} else if warnCnt > 0 {
		status = fmt.Sprintf("含 %d 项需关注变更，共 %d 项语义变更（+%d / -%d 行）", warnCnt, len(item.SemanticChanges), item.AddedLines, item.RemovedLines)
	}
	return fmt.Sprintf("%s %s：%s", kindLabel, target, status)
}
