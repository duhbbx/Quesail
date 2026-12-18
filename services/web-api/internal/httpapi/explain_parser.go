package httpapi

import (
	"encoding/json"
	"fmt"
	"math"
	"regexp"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// VisualExplainNode represents one operator node in a hierarchical EXPLAIN tree.
type VisualExplainNode struct {
	ID           string              `json:"id"`
	Operation    string              `json:"operation"`
	Object       string              `json:"object,omitempty"`
	Cost         string              `json:"cost,omitempty"`
	TotalCost    float64             `json:"totalCost,omitempty"`
	CostPercent  float64             `json:"costPercent,omitempty"`
	Rows         int64               `json:"rows,omitempty"`
	Width        int                 `json:"width,omitempty"`
	ActualTimeMs *float64            `json:"actualTimeMs,omitempty"`
	RiskLevel    string              `json:"riskLevel,omitempty"` // high | medium | low
	RiskTags     []string            `json:"riskTags,omitempty"`
	Detail       string              `json:"detail,omitempty"`
	Children     []VisualExplainNode `json:"children,omitempty"`
}

// VisualExplainPayload matches the frontend ExplainResponse shape with parsed tree, risk tags, and raw fallback.
type VisualExplainPayload struct {
	SQL       string              `json:"sql"`
	Summary   string              `json:"summary,omitempty"`
	RawPlan   string              `json:"rawPlan"`
	PlanTree  []VisualExplainNode `json:"planTree,omitempty"`
	Warnings  []string            `json:"warnings,omitempty"`
	ElapsedMs int64               `json:"elapsedMs,omitempty"`
	Columns   []string            `json:"columns,omitempty"`
	Rows      [][]any             `json:"rows,omitempty"`
}

var (
	pgCostRe   = regexp.MustCompile(`\(cost=([0-9.]+)\.\.([0-9.]+)\s+rows=([0-9]+)\s+width=([0-9]+)\)`)
	pgActualRe = regexp.MustCompile(`\(actual time=([0-9.]+)\.\.([0-9.]+)\s+rows=([0-9]+)(?:\s+loops=([0-9]+))?\)`)
	treeCostRe = regexp.MustCompile(`\(cost=([0-9.]+)(?:\s+rows=([0-9]+))?\)`)
	treeActRe  = regexp.MustCompile(`\(actual time=([0-9.]+)\.\.([0-9.]+)\s+rows=([0-9]+)`)
	dmLineRe   = regexp.MustCompile(`^\s*\d+\s+#([A-Z0-9_]+)\s*:\s*\[([0-9]+),\s*([0-9]+),\s*([0-9]+)\](.*)$`)
	pgObjRe    = regexp.MustCompile(`(?i)\s+on\s+([A-Za-z0-9_."` + "`" + `]+(?:\s+[A-Za-z0-9_."` + "`" + `]+)?)`)
)

// ParseExplainPlan normalizes worker.ExplainResult from any supported SQL dialect into a VisualExplainPayload.
func ParseExplainPlan(driverKey, sqlText string, res worker.ExplainResult) VisualExplainPayload {
	rawPlan := strings.TrimSpace(res.PlanText)
	if rawPlan == "" && len(res.Rows) > 0 {
		rawPlan = renderTabularExplainText(res.Columns, res.Rows)
	}
	out := VisualExplainPayload{
		SQL:       sqlText,
		RawPlan:   rawPlan,
		ElapsedMs: res.ElapsedMs,
		Columns:   res.Columns,
		Rows:      res.Rows,
	}

	var nodes []VisualExplainNode
	trimmed := strings.TrimSpace(rawPlan)
	switch {
	case strings.HasPrefix(trimmed, "[") && strings.Contains(trimmed, `"Plan"`):
		nodes = parsePGJSONExplain(trimmed)
	case hasTabularExplainColumns(res.Columns) && len(res.Rows) > 0:
		nodes = parseTabularMySQLExplain(res.Columns, res.Rows)
	case containsDamengPlan(rawPlan):
		nodes = parseDamengPlan(rawPlan)
	case containsSQLiteQueryPlan(rawPlan):
		nodes = parseSQLitePlan(rawPlan)
	default:
		nodes = parseIndentedExplainLines(rawPlan)
	}

	if len(nodes) > 0 {
		rootCost := maxTreeCost(nodes)
		annotateCostAndRisk(nodes, rootCost)
		out.PlanTree = nodes
	}
	out.Summary, out.Warnings = summarizeExplainTree(driverKey, out.PlanTree, res.ElapsedMs)
	return out
}

func renderTabularExplainText(cols []string, rows [][]any) string {
	if len(cols) == 0 && len(rows) == 0 {
		return ""
	}
	var sb strings.Builder
	if len(cols) > 0 {
		sb.WriteString(strings.Join(cols, "\t"))
		sb.WriteByte('\n')
	}
	for _, r := range rows {
		parts := make([]string, len(r))
		for i, c := range r {
			if c == nil {
				parts[i] = "NULL"
			} else {
				parts[i] = fmt.Sprint(c)
			}
		}
		sb.WriteString(strings.Join(parts, "\t"))
		sb.WriteByte('\n')
	}
	return strings.TrimSpace(sb.String())
}

func hasTabularExplainColumns(cols []string) bool {
	if len(cols) < 3 {
		return false
	}
	colSet := make(map[string]bool, len(cols))
	for _, c := range cols {
		colSet[strings.ToLower(strings.TrimSpace(c))] = true
	}
	return (colSet["table"] || colSet["select_type"]) && (colSet["type"] || colSet["access_type"] || colSet["rows"])
}

func containsDamengPlan(raw string) bool {
	for _, ln := range strings.Split(raw, "\n") {
		if dmLineRe.MatchString(ln) {
			return true
		}
	}
	return false
}

func containsSQLiteQueryPlan(raw string) bool {
	up := strings.ToUpper(raw)
	return strings.Contains(up, "QUERY PLAN") ||
		strings.Contains(up, "|--SCAN ") ||
		strings.Contains(up, "|--SEARCH ") ||
		strings.Contains(up, "`--SCAN ") ||
		strings.Contains(up, "`--SEARCH ")
}

type flatExplainItem struct {
	depth int
	node  VisualExplainNode
}

func assembleIndentedTree(items []flatExplainItem) []VisualExplainNode {
	if len(items) == 0 {
		return nil
	}
	// Work with pointer tree for clean child appending before copying to value slices.
	type ptrNode struct {
		val      VisualExplainNode
		children []*ptrNode
	}
	type stackFrame struct {
		depth int
		ptr   *ptrNode
	}
	var roots []*ptrNode
	var stack []stackFrame
	seq := 0
	for _, it := range items {
		seq++
		if it.node.ID == "" {
			it.node.ID = fmt.Sprintf("plan-%d", seq)
		}
		pn := &ptrNode{val: it.node}
		for len(stack) > 0 && stack[len(stack)-1].depth >= it.depth {
			stack = stack[:len(stack)-1]
		}
		if len(stack) == 0 {
			roots = append(roots, pn)
		} else {
			parent := stack[len(stack)-1].ptr
			parent.children = append(parent.children, pn)
		}
		stack = append(stack, stackFrame{depth: it.depth, ptr: pn})
	}
	var convert func(p *ptrNode) VisualExplainNode
	convert = func(p *ptrNode) VisualExplainNode {
		v := p.val
		if len(p.children) > 0 {
			v.Children = make([]VisualExplainNode, 0, len(p.children))
			for _, ch := range p.children {
				v.Children = append(v.Children, convert(ch))
			}
		}
		return v
	}
	out := make([]VisualExplainNode, 0, len(roots))
	for _, r := range roots {
		out = append(out, convert(r))
	}
	return out
}

func parseIndentedExplainLines(raw string) []VisualExplainNode {
	lines := strings.Split(strings.ReplaceAll(raw, "\r\n", "\n"), "\n")
	var items []flatExplainItem
	for _, line := range lines {
		if strings.TrimSpace(line) == "" {
			continue
		}
		trimmed := strings.TrimSpace(line)
		upperTrim := strings.ToUpper(trimmed)
		// Skip non-operator footer lines unless nothing else exists.
		if strings.HasPrefix(upperTrim, "PLANNING TIME:") ||
			strings.HasPrefix(upperTrim, "EXECUTION TIME:") ||
			strings.HasPrefix(upperTrim, "QUERY PLAN") ||
			strings.HasPrefix(trimmed, "---") {
			continue
		}
		leading := 0
		for leading < len(line) && (line[leading] == ' ' || line[leading] == '\t') {
			leading++
		}
		isDetailLine := false
		if !strings.HasPrefix(trimmed, "->") && len(items) > 0 {
			for _, prefix := range []string{
				"Filter:", "Index Cond:", "Hash Cond:", "Merge Cond:", "Join Filter:",
				"Recheck Cond:", "Sort Key:", "Sort Method:", "Group Key:", "Output:",
				"Buffers:", "Rows Removed by", "Buckets:", "Batches:", "Memory Usage:",
			} {
				if strings.HasPrefix(trimmed, prefix) {
					isDetailLine = true
					break
				}
			}
		}
		if isDetailLine {
			last := &items[len(items)-1].node
			if last.Detail != "" {
				last.Detail += "\n" + trimmed
			} else {
				last.Detail = trimmed
			}
			continue
		}

		depth := leading
		clean := trimmed
		if strings.HasPrefix(clean, "->") {
			clean = strings.TrimSpace(strings.TrimPrefix(clean, "->"))
			depth = leading + 2
		}

		node := VisualExplainNode{Operation: clean}
		if m := pgCostRe.FindStringSubmatch(clean); len(m) == 5 {
			startC, _ := strconv.ParseFloat(m[1], 64)
			totC, _ := strconv.ParseFloat(m[2], 64)
			rows, _ := strconv.ParseInt(m[3], 10, 64)
			width, _ := strconv.Atoi(m[4])
			node.TotalCost = totC
			node.Cost = fmt.Sprintf("%.2f..%.2f", startC, totC)
			node.Rows = rows
			node.Width = width
			clean = strings.TrimSpace(pgCostRe.ReplaceAllString(clean, ""))
		} else if m := treeCostRe.FindStringSubmatch(clean); len(m) >= 2 {
			totC, _ := strconv.ParseFloat(m[1], 64)
			node.TotalCost = totC
			node.Cost = fmt.Sprintf("%.2f", totC)
			if len(m) >= 3 && m[2] != "" {
				node.Rows, _ = strconv.ParseInt(m[2], 10, 64)
			}
			clean = strings.TrimSpace(treeCostRe.ReplaceAllString(clean, ""))
		}
		if m := pgActualRe.FindStringSubmatch(clean); len(m) >= 4 {
			actEnd, err := strconv.ParseFloat(m[2], 64)
			if err == nil {
				v := math.Round(actEnd*100) / 100
				node.ActualTimeMs = &v
			}
			clean = strings.TrimSpace(pgActualRe.ReplaceAllString(clean, ""))
		} else if m := treeActRe.FindStringSubmatch(clean); len(m) >= 4 {
			actEnd, err := strconv.ParseFloat(m[2], 64)
			if err == nil {
				v := math.Round(actEnd*100) / 100
				node.ActualTimeMs = &v
			}
			clean = strings.TrimSpace(treeActRe.ReplaceAllString(clean, ""))
		}
		if om := pgObjRe.FindStringSubmatch(clean); len(om) == 2 {
			node.Object = strings.TrimSpace(om[1])
			clean = strings.TrimSpace(strings.Replace(clean, om[0], "", 1))
		}
		clean = strings.TrimSpace(strings.TrimSuffix(clean, "()"))
		if clean != "" {
			node.Operation = clean
		}
		items = append(items, flatExplainItem{depth: depth, node: node})
	}
	return assembleIndentedTree(items)
}

func parseTabularMySQLExplain(cols []string, rows [][]any) []VisualExplainNode {
	idxMap := make(map[string]int, len(cols))
	for i, c := range cols {
		idxMap[strings.ToLower(strings.TrimSpace(c))] = i
	}
	cellStr := func(r []any, names ...string) string {
		for _, nm := range names {
			if idx, ok := idxMap[nm]; ok && idx < len(r) && r[idx] != nil {
				s := strings.TrimSpace(fmt.Sprint(r[idx]))
				if s != "" && !strings.EqualFold(s, "<nil>") {
					return s
				}
			}
		}
		return ""
	}
	items := make([]flatExplainItem, 0, len(rows))
	for i, r := range rows {
		tbl := cellStr(r, "table")
		selType := cellStr(r, "select_type")
		accType := cellStr(r, "type", "access_type")
		key := cellStr(r, "key")
		extra := cellStr(r, "extra")
		rowsStr := cellStr(r, "rows")
		filtered := cellStr(r, "filtered")
		rowsCnt, _ := strconv.ParseInt(rowsStr, 10, 64)

		opName := strings.TrimSpace(strings.Join([]string{selType, accType}, " · "))
		if opName == "" {
			opName = "Table Access"
		}
		if strings.EqualFold(accType, "ALL") {
			opName = "Full Table Scan (ALL)"
		} else if accType != "" {
			opName = fmt.Sprintf("%s Scan (%s)", strings.ToUpper(accType), selType)
		}
		var detailParts []string
		if key != "" {
			detailParts = append(detailParts, "使用索引: "+key)
		}
		if filtered != "" {
			detailParts = append(detailParts, "Filtered: "+filtered+"%")
		}
		if extra != "" {
			detailParts = append(detailParts, "Extra: "+extra)
		}
		items = append(items, flatExplainItem{
			depth: i,
			node: VisualExplainNode{
				ID:        fmt.Sprintf("mysql-%d", i+1),
				Operation: opName,
				Object:    tbl,
				Rows:      rowsCnt,
				TotalCost: float64(maxInt64(rowsCnt, 1)),
				Cost:      fmt.Sprintf("rows=%d", rowsCnt),
				Detail:    strings.Join(detailParts, " | "),
			},
		})
	}
	return assembleIndentedTree(items)
}

func parseDamengPlan(raw string) []VisualExplainNode {
	var items []flatExplainItem
	for _, line := range strings.Split(strings.ReplaceAll(raw, "\r\n", "\n"), "\n") {
		m := dmLineRe.FindStringSubmatch(line)
		if len(m) != 6 {
			continue
		}
		opCode := "#" + strings.TrimSpace(m[1])
		costMs, _ := strconv.ParseFloat(m[2], 64)
		rowsCnt, _ := strconv.ParseInt(m[3], 10, 64)
		width, _ := strconv.Atoi(m[4])
		rest := strings.TrimSpace(strings.TrimPrefix(strings.TrimSpace(m[5]), ";"))

		leading := 0
		for _, ch := range line {
			if ch == ' ' || ch == '\t' || (ch >= '0' && ch <= '9') {
				leading++
			} else {
				break
			}
		}
		opDesc := opCode
		switch opCode {
		case "#CSCN2":
			opDesc = "CSCN2 全表顺序扫描"
		case "#SSEK2":
			opDesc = "SSEK2 索引范围定位"
		case "#CSEK2":
			opDesc = "CSEK2 聚簇索引定位"
		case "#BLKUP2":
			opDesc = "BLKUP2 回表查询"
		case "#HASH2":
			opDesc = "HASH2 哈希连接"
		case "#SLCT2":
			opDesc = "SLCT2 条件过滤"
		case "#PRJT2":
			opDesc = "PRJT2 列投影"
		case "#SORT3":
			opDesc = "SORT3 排序"
		case "#HAGR2":
			opDesc = "HAGR2 哈希聚合"
		}
		items = append(items, flatExplainItem{
			depth: leading,
			node: VisualExplainNode{
				Operation: opDesc,
				Object:    rest,
				Cost:      fmt.Sprintf("%s ms", m[2]),
				TotalCost: costMs,
				Rows:      rowsCnt,
				Width:     width,
				Detail:    line,
			},
		})
	}
	return assembleIndentedTree(items)
}

func parseSQLitePlan(raw string) []VisualExplainNode {
	var items []flatExplainItem
	for _, line := range strings.Split(strings.ReplaceAll(raw, "\r\n", "\n"), "\n") {
		trim := strings.TrimSpace(line)
		if trim == "" || strings.EqualFold(trim, "QUERY PLAN") {
			continue
		}
		depth := 0
		for i := 0; i < len(line); i++ {
			if line[i] == '|' || line[i] == ' ' || line[i] == '`' || line[i] == '-' {
				depth++
			} else {
				break
			}
		}
		clean := strings.TrimLeft(trim, "|`- ")
		items = append(items, flatExplainItem{
			depth: depth,
			node: VisualExplainNode{
				Operation: clean,
				TotalCost: 1,
				Detail:    trim,
			},
		})
	}
	return assembleIndentedTree(items)
}

type pgJSONPlanWrap struct {
	Plan map[string]any `json:"Plan"`
}

func parsePGJSONExplain(raw string) []VisualExplainNode {
	var wraps []pgJSONPlanWrap
	if err := json.Unmarshal([]byte(raw), &wraps); err != nil || len(wraps) == 0 {
		return nil
	}
	seq := 0
	var convert func(m map[string]any) VisualExplainNode
	convert = func(m map[string]any) VisualExplainNode {
		seq++
		nodeType, _ := m["Node Type"].(string)
		relName, _ := m["Relation Name"].(string)
		idxName, _ := m["Index Name"].(string)
		startup, _ := m["Startup Cost"].(float64)
		total, _ := m["Total Cost"].(float64)
		planRows, _ := m["Plan Rows"].(float64)
		planWidth, _ := m["Plan Width"].(float64)
		actTotal, hasAct := m["Actual Total Time"].(float64)
		n := VisualExplainNode{
			ID:        fmt.Sprintf("pg-%d", seq),
			Operation: nodeType,
			Object:    firstString(relName, idxName),
			Cost:      fmt.Sprintf("%.2f..%.2f", startup, total),
			TotalCost: total,
			Rows:      int64(planRows),
			Width:     int(planWidth),
		}
		if hasAct {
			v := math.Round(actTotal*100) / 100
			n.ActualTimeMs = &v
		}
		if rawCh, ok := m["Plans"].([]any); ok {
			for _, item := range rawCh {
				if cm, ok := item.(map[string]any); ok {
					n.Children = append(n.Children, convert(cm))
				}
			}
		}
		return n
	}
	out := make([]VisualExplainNode, 0, len(wraps))
	for _, w := range wraps {
		if w.Plan != nil {
			out = append(out, convert(w.Plan))
		}
	}
	return out
}

func maxTreeCost(nodes []VisualExplainNode) float64 {
	var maxC float64
	var walk func(list []VisualExplainNode)
	walk = func(list []VisualExplainNode) {
		for _, n := range list {
			if n.TotalCost > maxC {
				maxC = n.TotalCost
			}
			walk(n.Children)
		}
	}
	walk(nodes)
	return maxC
}

func classifyNodeRisk(n *VisualExplainNode) {
	combined := strings.ToUpper(n.Operation + " " + n.Detail)
	var tags []string
	level := "low"
	switch {
	case strings.Contains(combined, "SEQ SCAN") ||
		strings.Contains(combined, "FULL TABLE SCAN") ||
		strings.Contains(combined, "CSCN2") ||
		strings.Contains(combined, "TABLE ACCESS FULL") ||
		strings.HasPrefix(strings.ToUpper(strings.TrimSpace(n.Operation)), "SCAN "):
		tags = append(tags, "全表扫描")
		level = "high"
	case strings.Contains(combined, "INDEX") ||
		strings.Contains(combined, "SSEK2") ||
		strings.Contains(combined, "CSEK2") ||
		strings.HasPrefix(strings.ToUpper(strings.TrimSpace(n.Operation)), "SEARCH "):
		tags = append(tags, "索引扫描")
	}
	if strings.Contains(combined, "USING FILESORT") || strings.Contains(combined, "SORT") {
		tags = append(tags, "排序/Filesort")
		if level == "low" {
			level = "medium"
		}
	}
	if strings.Contains(combined, "USING TEMPORARY") || strings.Contains(combined, "TEMP B-TREE") || strings.Contains(combined, "MATERIALIZE") {
		tags = append(tags, "临时表/物化")
		if level == "low" {
			level = "medium"
		}
	}
	if strings.Contains(combined, "NESTED LOOP") {
		tags = append(tags, "Nested Loop")
		if level == "low" && n.Rows >= 5000 {
			level = "medium"
		}
	}
	if n.CostPercent >= 60 && level == "low" {
		level = "medium"
	}
	n.RiskLevel = level
	n.RiskTags = tags
}

func annotateCostAndRisk(nodes []VisualExplainNode, maxCost float64) {
	for i := range nodes {
		if maxCost > 0 && nodes[i].TotalCost > 0 {
			pct := (nodes[i].TotalCost / maxCost) * 100.0
			if pct > 100 {
				pct = 100
			}
			nodes[i].CostPercent = math.Round(pct*10) / 10
		}
		classifyNodeRisk(&nodes[i])
		if len(nodes[i].Children) > 0 {
			annotateCostAndRisk(nodes[i].Children, maxCost)
		}
	}
}

func summarizeExplainTree(driverKey string, nodes []VisualExplainNode, elapsedMs int64) (string, []string) {
	if len(nodes) == 0 {
		return fmt.Sprintf("已完成 %s 执行计划采集（耗时 %d ms）", firstString(driverKey, "SQL"), elapsedMs), nil
	}
	totalNodes := 0
	highRisk := 0
	var warnings []string
	var maxCost float64
	var walk func(list []VisualExplainNode)
	walk = func(list []VisualExplainNode) {
		for _, n := range list {
			totalNodes++
			if n.TotalCost > maxCost {
				maxCost = n.TotalCost
			}
			if n.RiskLevel == "high" {
				highRisk++
				target := n.Operation
				if n.Object != "" {
					target += " (" + n.Object + ")"
				}
				warnings = append(warnings, "检测到高开销扫描算子："+target+"，建议核查 WHERE 条件与索引覆盖")
			}
			for _, tag := range n.RiskTags {
				if tag == "临时表/物化" || tag == "排序/Filesort" {
					warnings = append(warnings, fmt.Sprintf("算子「%s」触发 %s，大数据量下可能增加内存或磁盘临时开销", n.Operation, tag))
				}
			}
			walk(n.Children)
		}
	}
	walk(nodes)
	if len(warnings) > 6 {
		warnings = warnings[:6]
	}
	summary := fmt.Sprintf("共解析 %d 个执行计划算子（最高代价 %.2f，高风险扫描 %d 处，分析耗时 %d ms）", totalNodes, maxCost, highRisk, elapsedMs)
	return summary, warnings
}

func maxInt64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}
