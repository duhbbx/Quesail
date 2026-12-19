package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"regexp"
	"sort"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const aiConfigSettingKey = "ai_assistant_config"

type storedAIConfig struct {
	Provider    string `json:"provider"`
	BaseURL     string `json:"baseUrl"`
	Model       string `json:"model"`
	APIKeyEnc   string `json:"apiKeyEnc,omitempty"`
	Temperature float64 `json:"temperature"`
}

func (s *Server) loadAIConfig(ctx context.Context) storedAIConfig {
	cfg := storedAIConfig{
		Provider:    "openai-compatible",
		BaseURL:     "",
		Model:       "gpt-4o-mini",
		Temperature: 0.2,
	}
	raw, err := s.store.GetSetting(ctx, aiConfigSettingKey)
	if err == nil && raw != "" {
		_ = json.Unmarshal([]byte(raw), &cfg)
	}
	return cfg
}

func canConfigureAI(p *rbac.Principal) bool {
	return p != nil && (p.IsSuperAdmin || p.HasCapability("settings:manage") || p.HasCapability("ai:configure"))
}

func (s *Server) handleGetAIConfig(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	canConfigure := canConfigureAI(p)
	cfg := s.loadAIConfig(r.Context())
	baseURL := cfg.BaseURL
	if !canConfigure {
		baseURL = ""
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"provider":     cfg.Provider,
		"baseUrl":      baseURL,
		"model":        cfg.Model,
		"temperature":  cfg.Temperature,
		"hasApiKey":    cfg.APIKeyEnc != "",
		"canConfigure": canConfigure,
	})
}

func (s *Server) handlePutAIConfig(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员或已授权用户可修改 AI 助手配置")
		return
	}
	var req struct {
		Provider    string  `json:"provider"`
		BaseURL     string  `json:"baseUrl"`
		Model       string  `json:"model"`
		APIKey      string  `json:"apiKey"`
		Temperature float64 `json:"temperature"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	cur := s.loadAIConfig(r.Context())
	if req.Provider != "" {
		cur.Provider = req.Provider
	}
	cur.BaseURL = strings.TrimRight(strings.TrimSpace(req.BaseURL), "/")
	if req.Model != "" {
		cur.Model = strings.TrimSpace(req.Model)
	}
	if req.Temperature >= 0 && req.Temperature <= 1.5 {
		cur.Temperature = req.Temperature
	}
	if strings.TrimSpace(req.APIKey) != "" {
		enc, err := s.vault.Encrypt([]byte(strings.TrimSpace(req.APIKey)))
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
		cur.APIKeyEnc = enc
	}
	b, _ := json.Marshal(cur)
	if err := s.store.SetSetting(r.Context(), aiConfigSettingKey, string(b)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"provider":     cur.Provider,
		"baseUrl":      cur.BaseURL,
		"model":        cur.Model,
		"temperature":  cur.Temperature,
		"hasApiKey":    cur.APIKeyEnc != "",
		"canConfigure": true,
	})
}

var fencedSQLRe = regexp.MustCompile("(?s)```(?:sql)?\\s*(.+?)\\s*```")

func extractSQLBlock(reply string) string {
	m := fencedSQLRe.FindStringSubmatch(reply)
	if len(m) >= 2 {
		return strings.TrimSpace(m[1])
	}
	return ""
}

type aiChatTurn struct {
	Role    string `json:"role"`
	Content string `json:"content"`
}

type aiContextMeta struct {
	TablesCount  int    `json:"tablesCount"`
	HasExplain   bool   `json:"hasExplain"`
	Dialect      string `json:"dialect"`
	AutoEnriched bool   `json:"autoEnriched"`
}

var (
	aiWhereColRe   = regexp.MustCompile(`(?i)\bWHERE\s+(?:[a-zA-Z_][a-zA-Z0-9_]*\.)?([a-zA-Z_][a-zA-Z0-9_]*)\s*(?:=|!=|<>|>|<|>=|<=|IN\b|LIKE\b|BETWEEN\b|IS\b)`)
	aiAndOrColRe   = regexp.MustCompile(`(?i)\b(?:AND|OR)\s+(?:[a-zA-Z_][a-zA-Z0-9_]*\.)?([a-zA-Z_][a-zA-Z0-9_]*)\s*(?:=|!=|<>|>|<|>=|<=|IN\b|LIKE\b|BETWEEN\b)`)
	aiOrderByColRe = regexp.MustCompile(`(?i)\bORDER\s+BY\s+(?:[a-zA-Z_][a-zA-Z0-9_]*\.)?([a-zA-Z_][a-zA-Z0-9_]*)`)
	aiFromTableRe  = regexp.MustCompile(`(?i)\b(?:FROM|JOIN|UPDATE|INTO)\s+(["` + "`" + `\[]?[a-zA-Z0-9_]+["` + "`" + `\]]?(?:\s*\.\s*["` + "`" + `\[]?[a-zA-Z0-9_]+["` + "`" + `\]]?)?)`)
)

func aiSelectLimitClause(dialect string, n int) string {
	d := strings.ToLower(strings.TrimSpace(dialect))
	switch {
	case strings.Contains(d, "oracle"):
		return fmt.Sprintf("FETCH FIRST %d ROWS ONLY", n)
	case strings.Contains(d, "sqlserver"), strings.Contains(d, "mssql"):
		return "" // handled with TOP in SELECT
	default:
		return fmt.Sprintf("LIMIT %d", n)
	}
}

func isReadOnlySQLPrefix(sqlText string) bool {
	trimmed := strings.TrimSpace(sqlText)
	for strings.HasPrefix(trimmed, "--") {
		if idx := strings.IndexByte(trimmed, '\n'); idx >= 0 {
			trimmed = strings.TrimSpace(trimmed[idx+1:])
		} else {
			trimmed = ""
		}
	}
	up := strings.ToUpper(trimmed)
	return strings.HasPrefix(up, "SELECT ") || strings.HasPrefix(up, "SELECT\n") || strings.HasPrefix(up, "WITH ")
}

type parsedSummaryTable struct {
	Name    string
	Columns []string
}

func parseSchemaSummaryTables(schemaSummary string) []parsedSummaryTable {
	var out []parsedSummaryTable
	for _, rawLine := range strings.Split(schemaSummary, "\n") {
		ln := strings.TrimSpace(rawLine)
		if ln == "" || strings.HasPrefix(ln, "#") || strings.HasPrefix(ln, "--") {
			continue
		}
		if idx := strings.IndexByte(ln, ':'); idx > 0 && idx < strings.IndexByte(ln, '(') {
			ln = strings.TrimSpace(ln[idx+1:])
		}
		name := ln
		var cols []string
		if pOpen := strings.IndexByte(ln, '('); pOpen >= 0 {
			name = strings.TrimSpace(ln[:pOpen])
			colPart := ln[pOpen+1:]
			if pClose := strings.LastIndexByte(colPart, ')'); pClose >= 0 {
				colPart = colPart[:pClose]
			}
			for _, c := range strings.Split(colPart, ",") {
				fields := strings.Fields(strings.TrimSpace(c))
				if len(fields) > 0 {
					cols = append(cols, strings.Trim(fields[0], "`\"[]"))
				}
			}
		}
		if name != "" {
			out = append(out, parsedSummaryTable{Name: name, Columns: cols})
		}
	}
	return out
}

func extractReferencedTablesAndCols(sqlText string) (string, []string) {
	tableName := ""
	if m := aiFromTableRe.FindStringSubmatch(sqlText); len(m) >= 2 {
		tableName = strings.TrimSpace(m[1])
	}
	colSet := make(map[string]struct{})
	var cols []string
	addCol := func(c string) {
		c = strings.TrimSpace(c)
		if c == "" {
			return
		}
		low := strings.ToLower(c)
		if low == "select" || low == "from" || low == "where" || low == "and" || low == "or" || low == "null" {
			return
		}
		if _, ok := colSet[low]; !ok {
			colSet[low] = struct{}{}
			cols = append(cols, c)
		}
	}
	if m := aiWhereColRe.FindStringSubmatch(sqlText); len(m) >= 2 {
		addCol(m[1])
	}
	for _, m := range aiAndOrColRe.FindAllStringSubmatch(sqlText, 4) {
		if len(m) >= 2 {
			addCol(m[1])
		}
	}
	for _, m := range aiOrderByColRe.FindAllStringSubmatch(sqlText, 2) {
		if len(m) >= 2 {
			addCol(m[1])
		}
	}
	return tableName, cols
}

func formatSchemaSummaryLine(tbl worker.SchemaTable) string {
	fullName := tbl.Name
	if strings.TrimSpace(tbl.Schema) != "" {
		fullName = tbl.Schema + "." + tbl.Name
	}
	if len(tbl.Columns) == 0 {
		return fullName
	}
	var colParts []string
	maxCols := len(tbl.Columns)
	if maxCols > 14 {
		maxCols = 14
	}
	for i := 0; i < maxCols; i++ {
		col := tbl.Columns[i]
		if col.Type != "" {
			colParts = append(colParts, col.Name+" "+col.Type)
		} else {
			colParts = append(colParts, col.Name)
		}
	}
	suffix := ""
	if len(tbl.Columns) > maxCols {
		suffix = ", ..."
	}
	return fmt.Sprintf("%s (%s%s)", fullName, strings.Join(colParts, ", "), suffix)
}

func formatExplainText(res worker.ExplainResult) string {
	if strings.TrimSpace(res.PlanText) != "" {
		return truncateStr(strings.TrimSpace(res.PlanText), 2500)
	}
	if len(res.Rows) == 0 {
		return ""
	}
	var b strings.Builder
	if len(res.Columns) > 0 {
		b.WriteString(strings.Join(res.Columns, " | "))
		b.WriteByte('\n')
	}
	for i, row := range res.Rows {
		if i >= 24 {
			b.WriteString("... (plan truncated)\n")
			break
		}
		var cells []string
		for _, cell := range row {
			cells = append(cells, fmt.Sprint(cell))
		}
		b.WriteString(strings.Join(cells, " | "))
		b.WriteByte('\n')
	}
	return truncateStr(strings.TrimSpace(b.String()), 2500)
}

func (s *Server) enrichAIContext(
	ctx context.Context,
	p *rbac.Principal,
	asset *db.Asset,
	database, schema, mode, currentSQL, prompt, existingSummary, existingExplain string,
	autoFetch bool,
) (string, string, aiContextMeta) {
	dialect := "postgresql"
	if asset != nil && strings.TrimSpace(asset.DriverKey) != "" {
		dialect = asset.DriverKey
	}
	meta := aiContextMeta{
		Dialect: dialect,
	}
	summary := strings.TrimSpace(existingSummary)
	explainPlan := strings.TrimSpace(existingExplain)

	if summary != "" {
		meta.TablesCount = len(parseSchemaSummaryTables(summary))
	}
	if explainPlan != "" {
		meta.HasExplain = true
	}

	if !autoFetch || asset == nil || asset.AssetKind != "database" || s.worker == nil || !isSearchableSQLDriver(asset.DriverKey) {
		return summary, explainPlan, meta
	}

	dbName := firstString(strings.TrimSpace(database), asset.DBName)
	allowed, err := s.rbac.CanAccessAssetScope(ctx, p, *asset, dbName, strings.TrimSpace(schema), "")
	if err != nil || !allowed {
		return summary, explainPlan, meta
	}

	prof, err := s.inspection.BuildWorkerProfile(*asset)
	if err != nil {
		return summary, explainPlan, meta
	}
	if dbName != "" {
		prof.Database = dbName
	}
	prof.ReadOnly = true

	// Enrich schema summary when absent and requested for SQL-aware modes.
	if summary == "" {
		subCtx, cancel := context.WithTimeout(ctx, 3*time.Second)
		schemaRes, sErr := s.worker.Schema(subCtx, worker.SchemaParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: p.User.ID,
			Profile:      prof,
			Database:     dbName,
		})
		cancel()
		if sErr == nil && len(schemaRes.Tables) > 0 {
			hintCorpus := strings.ToLower(currentSQL + " " + prompt)
			type scoredTable struct {
				tbl   worker.SchemaTable
				score int
			}
			var scored []scoredTable
			for _, tbl := range schemaRes.Tables {
				if strings.TrimSpace(schema) != "" && tbl.Schema != "" && !strings.EqualFold(tbl.Schema, strings.TrimSpace(schema)) {
					continue
				}
				if ok, _ := s.rbac.CanAccessAssetScope(ctx, p, *asset, dbName, tbl.Schema, tbl.Name); !ok {
					continue
				}
				sc := 0
				lowName := strings.ToLower(tbl.Name)
				if strings.Contains(hintCorpus, lowName) {
					sc += 10
				}
				if strings.EqualFold(tbl.Kind, "table") || tbl.Kind == "" {
					sc += 1
				}
				scored = append(scored, scoredTable{tbl: tbl, score: sc})
			}
			sort.SliceStable(scored, func(i, j int) bool {
				if scored[i].score != scored[j].score {
					return scored[i].score > scored[j].score
				}
				return scored[i].tbl.Name < scored[j].tbl.Name
			})
			limit := len(scored)
			if limit > 12 {
				limit = 12
			}
			var lines []string
			for i := 0; i < limit; i++ {
				tbl := scored[i].tbl
				// Hydrate columns for the top 2 matched tables if Schema omitted them.
				if len(tbl.Columns) == 0 && i < 2 {
					tdCtx, tdCancel := context.WithTimeout(ctx, 1500*time.Millisecond)
					td, tdErr := s.worker.TableDetail(tdCtx, worker.TableDetailParams{
						RequestID:    db.NewUUIDv7(),
						TenantUserID: p.User.ID,
						Profile:      prof,
						Database:     dbName,
						Schema:       firstString(tbl.Schema, strings.TrimSpace(schema)),
						Table:        tbl.Name,
					})
					tdCancel()
					if tdErr == nil && len(td.Columns) > 0 {
						_ = json.Unmarshal(td.Columns, &tbl.Columns)
					}
				}
				lines = append(lines, formatSchemaSummaryLine(tbl))
			}
			if len(lines) > 0 {
				summary = truncateStr(strings.Join(lines, "\n"), 3500)
				meta.TablesCount = len(lines)
				meta.AutoEnriched = true
			}
		}
	}

	// Automatically run read-only EXPLAIN when optimizing/explaining a SELECT/WITH query.
	if explainPlan == "" && (mode == "optimize" || mode == "explain") && isReadOnlySQLPrefix(currentSQL) {
		exCtx, exCancel := context.WithTimeout(ctx, 3*time.Second)
		exRes, exErr := s.worker.Explain(exCtx, worker.ExplainParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: p.User.ID,
			Profile:      prof,
			Database:     dbName,
			Schema:       strings.TrimSpace(schema),
			SQL:          strings.TrimSpace(currentSQL),
			Analyze:      false,
		})
		exCancel()
		if exErr == nil && exRes.Error == "" {
			if txt := formatExplainText(exRes); txt != "" {
				explainPlan = txt
				meta.HasExplain = true
				meta.AutoEnriched = true
			}
		}
	}

	return summary, explainPlan, meta
}

func buildLocalCopilotReply(mode, dialect, prompt, currentSQL, errorText, schemaSummary, explainPlan string) (string, string) {
	drv := firstString(dialect, "sql")
	upSQL := strings.ToUpper(currentSQL)
	upExplain := strings.ToUpper(explainPlan)

	switch mode {
	case "optimize":
		var notes []string
		suggestedIndex := ""
		tblName, cols := extractReferencedTablesAndCols(currentSQL)
		if strings.Contains(upExplain, "SEQ SCAN") || strings.Contains(upExplain, "TYPE: ALL") || strings.Contains(upExplain, "\tALL\t") || strings.Contains(upExplain, "| ALL |") || strings.Contains(upExplain, "TABLE ACCESS FULL") {
			notes = append(notes, "- **检测到全表扫描（Seq Scan / FULL / ALL）**：在百万级表上极易引发 I/O 尖峰，建议为高选择性过滤列建立索引。")
		}
		if strings.Contains(upExplain, "USING FILESORT") || strings.Contains(upExplain, "USING TEMPORARY") || strings.Contains(upExplain, "SORT ") {
			notes = append(notes, "- **存在文件排序或临时表（Sort / Using filesort / Using temporary）**：可将 `ORDER BY` / `GROUP BY` 列纳入联合索引尾部以消除回表重排。")
		}
		if strings.Contains(upExplain, "NESTED LOOP") {
			notes = append(notes, "- **嵌套循环连接（Nested Loop）**：请确认被驱动表连接列已建立索引，或在大数据集关联时检查统计信息是否过期（`ANALYZE`）。")
		}
		if strings.Contains(upSQL, "SELECT *") {
			notes = append(notes, "- **避免 `SELECT *`**：显式列举业务所需字段，可启用覆盖索引并减少网络传输。")
		}
		if strings.Contains(upSQL, "LIKE '%") || strings.Contains(upSQL, "LIKE \"%") {
			notes = append(notes, "- **前导通配符 `LIKE '%...'`**：无法使用 B-Tree 索引；若为全文/模糊搜索，建议改为前缀匹配或接入 PG `pg_trgm` / Elasticsearch。")
		}
		if (strings.Contains(upSQL, "UPDATE ") || strings.Contains(upSQL, "DELETE ")) && !strings.Contains(upSQL, " WHERE ") {
			notes = append(notes, "- **高危警告**：检测到无 `WHERE` 条件的全表更新/删除，请务必补充主键或索引条件并使用事务回滚保护。")
		}
		if !strings.Contains(upSQL, "LIMIT") && !strings.Contains(upSQL, "ROWNUM") && !strings.Contains(upSQL, "TOP ") && !strings.Contains(upSQL, "FETCH FIRST") && strings.Contains(upSQL, "SELECT ") {
			notes = append(notes, "- **分页上限保护**：大表查询建议追加 `LIMIT 100`（或 Oracle/DM `FETCH FIRST 100 ROWS ONLY`）防止结果集内存膨胀。")
		}
		if tblName != "" && len(cols) > 0 {
			cleanTbl := strings.NewReplacer("`", "", "\"", "", "[", "", "]", "", ".", "_").Replace(tblName)
			maxIdxCols := len(cols)
			if maxIdxCols > 3 {
				maxIdxCols = 3
			}
			idxCols := cols[:maxIdxCols]
			suggestedIndex = fmt.Sprintf("CREATE INDEX idx_%s_%s ON %s (%s);", strings.ToLower(cleanTbl), strings.ToLower(strings.Join(idxCols, "_")), tblName, strings.Join(idxCols, ", "))
			notes = append(notes, fmt.Sprintf("- **推荐索引方案**：针对表 `%s` 的过滤/排序列 `%s`，已在下方生成 `CREATE INDEX` 草案，建议通过变更工单评审后上线。", tblName, strings.Join(idxCols, ", ")))
		}
		if len(notes) == 0 {
			notes = append(notes, "- **执行计划检查**：当前语句结构较为健康；建议使用工具栏 `EXPLAIN` 复核热点过滤列与统计信息是否最新。")
		}
		return fmt.Sprintf("基于 **%s** 方言对当前 SQL 的智能审查与调优建议：\n\n%s", strings.ToUpper(drv), strings.Join(notes, "\n")), suggestedIndex

	case "fix_error":
		errLow := strings.ToLower(errorText)
		hint := "请检查表名/列名大小写、目标库引号规则及字段类型是否兼容。"
		fixedSQL := currentSQL
		if strings.Contains(errLow, "ora-00942") || strings.Contains(errLow, "relation") && strings.Contains(errLow, "does not exist") || strings.Contains(errLow, "doesn't exist") || strings.Contains(errLow, "无效的表或视图") {
			hint = "目标表或视图不存在（或 Oracle/达梦未加双引号时自动转为大写），请核对 Schema 前缀与对象名称大小写。"
		} else if strings.Contains(errLow, "column") && strings.Contains(errLow, "does not exist") || strings.Contains(errLow, "unknown column") || strings.Contains(errLow, "无效的列名") {
			hint = "SELECT / WHERE 中引用了不存在的列名，请对照左侧表结构字段清单核对列名拼写与别名作用域。"
		} else if strings.Contains(errLow, "group by") {
			hint = "非聚合列未出现在 `GROUP BY` 子句中（`ONLY_FULL_GROUP_BY` 或 PG 严格校验），需补充聚合函数或完善 `GROUP BY` 列表。"
		} else if strings.Contains(errLow, "duplicate key") || strings.Contains(errLow, "unique constraint") || strings.Contains(errLow, "violate unique") {
			hint = "写入数据违反主键或唯一约束，请排查是否重复插入，或改用 `ON CONFLICT` / `ON DUPLICATE KEY UPDATE` / `MERGE INTO`。"
		} else if strings.Contains(errLow, "syntax error") || strings.Contains(errLow, "语法错误") {
			hint = "语法与当前目标方言不匹配，例如 `LIMIT` vs `TOP` / `FETCH FIRST`、字符串引号规则或结尾分号。"
		} else if strings.Contains(errLow, "permission") || strings.Contains(errLow, "denied") || strings.Contains(errLow, "只读") {
			hint = "当前数据库账号权限不足或被平台安全策略拦阻，数据变更请通过「转变更工单」审批执行。"
		}
		if strings.TrimSpace(fixedSQL) != "" && isReadOnlySQLPrefix(fixedSQL) && !strings.Contains(upSQL, "LIMIT") && !strings.Contains(upSQL, "FETCH FIRST") && !strings.Contains(upSQL, "TOP ") {
			clause := aiSelectLimitClause(drv, 100)
			if clause != "" {
				fixedSQL = strings.TrimRight(strings.TrimSpace(fixedSQL), ";") + "\n" + clause + ";"
			}
		}
		return fmt.Sprintf("错误诊断分析（%s）：\n- %s\n\n原始报错：`%s`", strings.ToUpper(drv), hint, firstString(errorText, "未提供具体报错文本")), fixedSQL

	case "explain":
		var extra string
		if strings.TrimSpace(explainPlan) != "" {
			extra = "\n- **执行计划摘要**：已读取数据库 `EXPLAIN` 输出，建议重点关注 Cost 最高节点及全表扫描路径。"
		}
		return fmt.Sprintf("SQL 结构解读（%s）：\n- 语句长度：%d 字符\n- 涉及操作：包含 %s%s\n- 提示：可点击工具栏「结构导航」快速跳转，或点击「EXPLAIN」查看完整执行计划树。",
			strings.ToUpper(drv), len(currentSQL),
			func() string {
				var ops []string
				for _, kw := range []string{"SELECT", "JOIN", "GROUP BY", "ORDER BY", "INSERT", "UPDATE", "DELETE", "CREATE", "ALTER"} {
					if strings.Contains(upSQL, kw) {
						ops = append(ops, kw)
					}
				}
				if len(ops) == 0 {
					return "常规语句"
				}
				return strings.Join(ops, " / ")
			}(),
			extra,
		), ""

	default:
		// generate_sql / chat
		lowPrompt := strings.ToLower(prompt)
		tables := parseSchemaSummaryTables(schemaSummary)
		selected := parsedSummaryTable{Name: "orders"}
		if len(tables) > 0 {
			selected = tables[0]
			for _, tbl := range tables {
				shortName := tbl.Name
				if dot := strings.LastIndexByte(shortName, '.'); dot >= 0 {
					shortName = shortName[dot+1:]
				}
				if strings.Contains(lowPrompt, strings.ToLower(shortName)) {
					selected = tbl
					break
				}
			}
		}
		colList := "*"
		if len(selected.Columns) > 0 {
			maxShow := len(selected.Columns)
			if maxShow > 6 {
				maxShow = 6
			}
			colList = strings.Join(selected.Columns[:maxShow], ", ")
		}

		isMSSQL := strings.Contains(strings.ToLower(drv), "sqlserver") || strings.Contains(strings.ToLower(drv), "mssql")
		limitN := 100
		if strings.Contains(lowPrompt, "前10") || strings.Contains(lowPrompt, "top 10") || strings.Contains(lowPrompt, "top10") {
			limitN = 10
		}
		limitSuffix := aiSelectLimitClause(drv, limitN)

		var gen string
		switch {
		case strings.Contains(lowPrompt, "统计") || strings.Contains(lowPrompt, "汇总") || strings.Contains(lowPrompt, "分组") || strings.Contains(lowPrompt, "count") || strings.Contains(lowPrompt, "group"):
			if len(selected.Columns) >= 2 {
				groupCol := selected.Columns[1]
				gen = fmt.Sprintf("SELECT %s, COUNT(*) AS total_rows\nFROM %s\nGROUP BY %s\nORDER BY total_rows DESC", groupCol, selected.Name, groupCol)
			} else {
				gen = fmt.Sprintf("SELECT COUNT(*) AS total_rows\nFROM %s", selected.Name)
			}
			if limitSuffix != "" {
				gen += "\n" + limitSuffix
			}
			gen += ";"
		case strings.Contains(lowPrompt, "最新") || strings.Contains(lowPrompt, "最近") || strings.Contains(lowPrompt, "排序") || strings.Contains(lowPrompt, "recent") || strings.Contains(lowPrompt, "order") || limitN == 10:
			orderCol := "1"
			if len(selected.Columns) > 0 {
				orderCol = selected.Columns[0]
				for _, c := range selected.Columns {
					lc := strings.ToLower(c)
					if strings.Contains(lc, "created") || strings.Contains(lc, "updated") || strings.Contains(lc, "time") || strings.Contains(lc, "date") {
						orderCol = c
						break
					}
				}
			}
			topPrefix := ""
			if isMSSQL {
				topPrefix = fmt.Sprintf("TOP %d ", limitN)
			}
			gen = fmt.Sprintf("SELECT %s%s\nFROM %s\nORDER BY %s DESC", topPrefix, colList, selected.Name, orderCol)
			if limitSuffix != "" {
				gen += "\n" + limitSuffix
			}
			gen += ";"
		default:
			topPrefix := ""
			if isMSSQL {
				topPrefix = fmt.Sprintf("TOP %d ", limitN)
			}
			gen = fmt.Sprintf("SELECT %s%s\nFROM %s", topPrefix, colList, selected.Name)
			if limitSuffix != "" {
				gen += "\n" + limitSuffix
			}
			gen += ";"
		}
		ctxDesc := ""
		if len(tables) > 0 {
			ctxDesc = fmt.Sprintf("（已自动感知 %d 张表结构并匹配表 `%s`）", len(tables), selected.Name)
		}
		msg := fmt.Sprintf("已结合当前 **%s** 上下文为你生成 SQL 草案%s。未配置外部大模型时使用内置 DBA Copilot 引擎；可在右上角「模型设置」接入 OpenAI / DeepSeek / 通义 / 本地 Ollama：", strings.ToUpper(drv), ctxDesc)
		return msg, gen
	}
}

func (s *Server) handleAIChat(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	aiPolicy := s.loadAIPolicy(r.Context())
	if !aiPolicy.Enabled {
		writeError(w, http.StatusForbidden, "ai_disabled", "管理员已关闭全局 AI 助手功能")
		return
	}
	var req struct {
		AssetID          string       `json:"assetId"`
		Database         string       `json:"database"`
		Schema           string       `json:"schema"`
		Mode             string       `json:"mode"` // chat | generate_sql | explain | optimize | fix_error
		Prompt           string       `json:"prompt"`
		CurrentSQL       string       `json:"currentSql"`
		ErrorText        string       `json:"errorText"`
		SchemaSummary    string       `json:"schemaSummary"`
		ExplainPlan      string       `json:"explainPlan"`
		ModelID          string       `json:"modelId"`
		History          []aiChatTurn `json:"history"`
		AutoFetchContext *bool        `json:"autoFetchContext"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	var assetPtr *db.Asset
	if strings.TrimSpace(req.AssetID) != "" {
		if asset, err := s.store.GetAssetByID(r.Context(), strings.TrimSpace(req.AssetID)); err == nil && asset.ID != "" {
			assetPtr = &asset
		}
	}
	autoFetch := true
	if req.AutoFetchContext != nil {
		autoFetch = *req.AutoFetchContext
	}
	if !aiPolicy.AllowSchemaAutoEnrich {
		autoFetch = false
	}
	if assetPtr != nil {
		if !aiEnvTierAllowed(aiPolicy, assetPtr.EnvTier) {
			autoFetch = false
		}
		mcpPol := s.loadMCPPolicy(r.Context())
		if cp, ok := mcpPol.ConnectionPolicies[assetPtr.ID]; ok && cp.AllowAIContext != nil && !*cp.AllowAIContext {
			autoFetch = false
		}
	}
	explainInput := req.ExplainPlan
	if !aiPolicy.AllowExplainAutoEnrich {
		explainInput = ""
	}
	enrichedSummary, enrichedExplain, ctxMeta := s.enrichAIContext(
		r.Context(), p, assetPtr, req.Database, req.Schema, req.Mode, req.CurrentSQL, req.Prompt, req.SchemaSummary, explainInput, autoFetch,
	)
	if !aiPolicy.AllowExplainAutoEnrich {
		enrichedExplain = ""
		ctxMeta.HasExplain = false
	}

	fallbackReason := ""
	if profile, ok := s.resolveUsableAIModel(r.Context(), p, req.ModelID); ok && profile.BaseURL != "" {
		var apiKey string
		if profile.APIKeyEnc != "" {
			if rawKey, err := s.vault.Decrypt(profile.APIKeyEnc); err == nil {
				apiKey = string(rawKey)
			}
		}
		sysPrompt := fmt.Sprintf("你是 Quesail 数据库平台的资深 DBA 与 SQL 助手。当前目标方言：%s，数据库：%s，Schema：%s。请用简洁中文回答；如果给出了可执行 SQL 或 DDL，请放在 ```sql 代码块中。\n已知表结构摘要：\n%s\n%s",
			ctxMeta.Dialect,
			firstString(req.Database, "-"),
			firstString(req.Schema, "-"),
			truncateStr(enrichedSummary, 3500),
			func() string {
				if enrichedExplain == "" {
					return ""
				}
				return "\n当前 SQL 执行计划 (EXPLAIN)：\n" + truncateStr(enrichedExplain, 2500)
			}(),
		)
		if strings.TrimSpace(aiPolicy.GlobalSystemPrompt) != "" {
			sysPrompt = strings.TrimSpace(aiPolicy.GlobalSystemPrompt) + "\n\n" + sysPrompt
		}
		messages := make([]map[string]string, 0, 8)
		hist := req.History
		if len(hist) > 6 {
			hist = hist[len(hist)-6:]
		}
		for _, turn := range hist {
			role := strings.ToLower(strings.TrimSpace(turn.Role))
			content := strings.TrimSpace(turn.Content)
			if (role == "user" || role == "assistant") && content != "" {
				messages = append(messages, map[string]string{
					"role":    role,
					"content": truncateStr(content, 1500),
				})
			}
		}
		userPrompt := fmt.Sprintf("模式：%s\n用户需求：%s\n\n当前 SQL：\n%s\n\n报错信息：\n%s",
			firstString(req.Mode, "chat"), req.Prompt, truncateStr(req.CurrentSQL, 3000), truncateStr(req.ErrorText, 1200))
		messages = append(messages, map[string]string{"role": "user", "content": userPrompt})

		replyText, callErr := callLLMProvider(r.Context(), profile, apiKey, sysPrompt, messages, profile.OutputTokens)
		if callErr == nil && strings.TrimSpace(replyText) != "" {
			writeJSON(w, http.StatusOK, map[string]any{
				"reply":        replyText,
				"suggestedSql": extractSQLBlock(replyText),
				"provider":     firstString(profile.Name, profile.Model),
				"modelId":      profile.ID,
				"context":      ctxMeta,
			})
			return
		}
		if callErr != nil {
			fallbackReason = callErr.Error()
		}
	}

	reply, suggestedSQL := buildLocalCopilotReply(req.Mode, ctxMeta.Dialect, req.Prompt, req.CurrentSQL, req.ErrorText, enrichedSummary, enrichedExplain)
	res := map[string]any{
		"reply":        reply,
		"suggestedSql": suggestedSQL,
		"provider":     "quesail-builtin-copilot",
		"context":      ctxMeta,
	}
	if fallbackReason != "" {
		res["fallbackReason"] = fallbackReason
	}
	writeJSON(w, http.StatusOK, res)
}
