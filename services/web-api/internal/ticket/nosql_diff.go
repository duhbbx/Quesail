package ticket

import (
	"bufio"
	"context"
	"encoding/json"
	"fmt"
	"net"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
)

var (
	mongoShellCallRe = regexp.MustCompile(`(?i)\bdb\.([A-Za-z0-9_$-]+)\.([A-Za-z0-9_]+)\(([\s\S]*)\)`)
	esHTTPReqRe      = regexp.MustCompile(`(?im)^(GET|PUT|POST|DELETE|HEAD)\s+(/[^\s]*)`)
)

// AnalyzeNoSQLObjectDiffs produces structured before/after ObjectDiffItem entries for Redis, MongoDB, and Elasticsearch/OpenSearch changes.
func AnalyzeNoSQLObjectDiffs(ctx context.Context, asset db.Asset, sec crypto.SecretBlob, database, rawCmd string) []ObjectDiffItem {
	cmdTrim := strings.TrimSpace(rawCmd)
	if cmdTrim == "" {
		return nil
	}
	d := strings.ToLower(strings.TrimSpace(asset.DriverKey))
	switch {
	case strings.Contains(d, "redis") || strings.Contains(d, "valkey") || strings.Contains(d, "keydb") || strings.Contains(d, "dragonfly"):
		return analyzeRedisObjectDiffs(asset, sec, database, cmdTrim)
	case strings.Contains(d, "mongo") || strings.Contains(d, "documentdb"):
		return analyzeMongoObjectDiffs(database, cmdTrim)
	case strings.Contains(d, "elastic") || strings.Contains(d, "opensearch"):
		return analyzeElasticObjectDiffs(ctx, asset, sec, cmdTrim)
	default:
		return []ObjectDiffItem{
			{
				ObjectKind: "nosql_command",
				Schema:     database,
				ObjectName: asset.AssetName,
				ChangeType: "alter",
				AfterDDL:   cmdTrim,
				AddedLines: len(strings.Split(cmdTrim, "\n")),
				Summary:    fmt.Sprintf("多模变更脚本 (%d 行)", len(strings.Split(cmdTrim, "\n"))),
			},
		}
	}
}

func analyzeRedisObjectDiffs(asset db.Asset, sec crypto.SecretBlob, database, rawCmd string) []ObjectDiffItem {
	lines := strings.Split(rawCmd, "\n")
	out := make([]ObjectDiffItem, 0, len(lines))
	dbIdx := 0
	if n, err := strconv.Atoi(strings.TrimSpace(database)); err == nil && n >= 0 {
		dbIdx = n
	}

	for _, rawLine := range lines {
		line := strings.TrimSpace(rawLine)
		if line == "" || strings.HasPrefix(line, "#") || strings.HasPrefix(line, "//") {
			continue
		}
		parts := splitCommandArgs(line)
		if len(parts) == 0 {
			continue
		}
		op := strings.ToUpper(parts[0])
		keyName := "(server)"
		if len(parts) >= 2 {
			keyName = parts[1]
		}
		changeType := "alter"
		breaking := false
		if op == "DEL" || op == "UNLINK" || op == "FLUSHDB" || op == "FLUSHALL" {
			changeType = "drop"
			breaking = true
		}

		beforeVal := "（执行前待读取或新写入 Key）"
		existedBefore := false
		if keyName != "(server)" {
			if liveBefore, ok := probeRedisKeyBefore(asset, sec, dbIdx, keyName); ok {
				beforeVal = liveBefore
				existedBefore = !strings.Contains(liveBefore, "<不存在>")
				if !existedBefore && changeType != "drop" {
					changeType = "create"
				}
			}
		}

		sem := ObjectSemanticChange{
			Category: "object",
			Action:   changeType,
			Target:   keyName,
			Summary:  fmt.Sprintf("Redis %s 操作目标 Key %s", op, keyName),
			Before:   beforeVal,
			After:    line,
			Severity: "info",
		}
		if breaking {
			sem.Severity = "breaking"
		}
		out = append(out, ObjectDiffItem{
			ObjectKind:        "redis_key",
			Schema:            fmt.Sprintf("db%d", dbIdx),
			ObjectName:        keyName,
			ChangeType:        changeType,
			ExistedBefore:     existedBefore,
			BeforeDDL:         beforeVal,
			AfterDDL:          line,
			AddedLines:        1,
			RemovedLines:      1,
			Summary:           fmt.Sprintf("Redis %s -> %s", op, keyName),
			HasBreakingChange: breaking,
			SemanticChanges:   []ObjectSemanticChange{sem},
		})
		if len(out) >= maxDiffObjects {
			break
		}
	}
	return out
}

func probeRedisKeyBefore(asset db.Asset, sec crypto.SecretBlob, dbIdx int, key string) (string, bool) {
	if strings.TrimSpace(asset.Host) == "" || asset.Port <= 0 {
		return "", false
	}
	conn, err := net.DialTimeout("tcp", net.JoinHostPort(asset.Host, strconv.Itoa(asset.Port)), 700*time.Millisecond)
	if err != nil {
		return "", false
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(900 * time.Millisecond))
	r := bufio.NewReader(conn)
	send := func(args ...string) (string, error) {
		var b strings.Builder
		fmt.Fprintf(&b, "*%d\r\n", len(args))
		for _, a := range args {
			fmt.Fprintf(&b, "$%d\r\n%s\r\n", len(a), a)
		}
		if _, wErr := conn.Write([]byte(b.String())); wErr != nil {
			return "", wErr
		}
		return readSimpleRESP(r)
	}
	if sec.Password != "" {
		if asset.Username != "" {
			if _, aErr := send("AUTH", asset.Username, sec.Password); aErr != nil {
				return "", false
			}
		} else if _, aErr := send("AUTH", sec.Password); aErr != nil {
			return "", false
		}
	}
	if dbIdx > 0 {
		_, _ = send("SELECT", strconv.Itoa(dbIdx))
	}
	typ, tErr := send("TYPE", key)
	if tErr != nil {
		return "", false
	}
	if typ == "none" || typ == "" {
		return "<不存在>", true
	}
	ttl, _ := send("TTL", key)
	valPreview := ""
	if typ == "string" {
		if v, gErr := send("GET", key); gErr == nil {
			if len(v) > 512 {
				v = v[:512] + "..."
			}
			valPreview = v
		}
	}
	return fmt.Sprintf("TYPE=%s\nTTL=%ss\nVALUE=%s", typ, ttl, valPreview), true
}

func readSimpleRESP(r *bufio.Reader) (string, error) {
	line, err := r.ReadString('\n')
	if err != nil {
		return "", err
	}
	line = strings.TrimRight(line, "\r\n")
	if len(line) == 0 {
		return "", nil
	}
	switch line[0] {
	case '+', ':':
		return line[1:], nil
	case '-':
		return "", fmt.Errorf("redis error: %s", line[1:])
	case '$':
		n, _ := strconv.Atoi(line[1:])
		if n < 0 {
			return "", nil
		}
		buf := make([]byte, n+2)
		_, rErr := r.Read(buf)
		if rErr != nil {
			return "", rErr
		}
		return string(buf[:n]), nil
	default:
		return line, nil
	}
}

func splitCommandArgs(line string) []string {
	var out []string
	var cur strings.Builder
	inQuote := byte(0)
	for i := 0; i < len(line); i++ {
		c := line[i]
		if inQuote != 0 {
			if c == '\\' && i+1 < len(line) {
				i++
				cur.WriteByte(line[i])
				continue
			}
			if c == inQuote {
				inQuote = 0
				continue
			}
			cur.WriteByte(c)
			continue
		}
		if c == '"' || c == '\'' {
			inQuote = c
			continue
		}
		if c == ' ' || c == '\t' {
			if cur.Len() > 0 {
				out = append(out, cur.String())
				cur.Reset()
			}
			continue
		}
		cur.WriteByte(c)
	}
	if cur.Len() > 0 {
		out = append(out, cur.String())
	}
	return out
}

func analyzeMongoObjectDiffs(database, rawCmd string) []ObjectDiffItem {
	dbLabel := firstNonEmpty(database, "test")
	if m := mongoShellCallRe.FindStringSubmatch(rawCmd); len(m) >= 4 {
		coll := m[1]
		op := strings.ToLower(m[2])
		changeType := "alter"
		breaking := false
		if strings.Contains(op, "insert") {
			changeType = "create"
		} else if strings.Contains(op, "drop") || strings.Contains(op, "delete") || strings.Contains(op, "remove") {
			changeType = "drop"
			breaking = true
		}
		return []ObjectDiffItem{
			{
				ObjectKind:        "mongo_collection",
				Schema:            dbLabel,
				ObjectName:        coll,
				ChangeType:        changeType,
				BeforeDDL:         fmt.Sprintf("// 目标集合 %s.%s 变更操作: %s", dbLabel, coll, op),
				AfterDDL:          rawCmd,
				AddedLines:        len(strings.Split(rawCmd, "\n")),
				Summary:           fmt.Sprintf("MongoDB %s.%s (%s)", dbLabel, coll, op),
				HasBreakingChange: breaking,
				SemanticChanges: []ObjectSemanticChange{
					{
						Category: "object",
						Action:   changeType,
						Target:   dbLabel + "." + coll,
						Summary:  fmt.Sprintf("MongoDB 集合操作 `%s`", op),
						After:    m[3],
						Severity: func() string {
							if breaking {
								return "breaking"
							}
							return "info"
						}(),
					},
				},
			},
		}
	}

	var parsed map[string]any
	if err := json.Unmarshal([]byte(rawCmd), &parsed); err == nil {
		coll := "(command)"
		op := "command"
		for _, k := range []string{"insert", "update", "delete", "createIndexes", "dropIndexes", "drop", "findAndModify"} {
			if v, ok := parsed[k].(string); ok && v != "" {
				coll = v
				op = k
				break
			}
		}
		breaking := op == "drop" || op == "dropIndexes" || op == "delete"
		pretty, _ := json.MarshalIndent(parsed, "", "  ")
		return []ObjectDiffItem{
			{
				ObjectKind:        "mongo_collection",
				Schema:            dbLabel,
				ObjectName:        coll,
				ChangeType:        func() string { if breaking { return "drop" }; return "alter" }(),
				AfterDDL:          string(pretty),
				AddedLines:        len(strings.Split(string(pretty), "\n")),
				Summary:           fmt.Sprintf("MongoDB JSON %s -> %s.%s", op, dbLabel, coll),
				HasBreakingChange: breaking,
			},
		}
	}
	return nil
}

func analyzeElasticObjectDiffs(ctx context.Context, asset db.Asset, sec crypto.SecretBlob, rawCmd string) []ObjectDiffItem {
	method := "POST"
	reqPath := "/_bulk"
	if m := esHTTPReqRe.FindStringSubmatch(rawCmd); len(m) >= 3 {
		method = strings.ToUpper(m[1])
		reqPath = m[2]
	}
	indexName := strings.Trim(strings.Split(strings.TrimPrefix(reqPath, "/"), "/")[0], " ")
	if indexName == "" {
		indexName = "_cluster"
	}
	changeType := "alter"
	breaking := false
	if method == "PUT" {
		changeType = "create"
	} else if method == "DELETE" {
		changeType = "drop"
		breaking = true
	}

	beforeDDL := ""
	existed := false
	if strings.TrimSpace(asset.Host) != "" && asset.Port > 0 && indexName != "_cluster" {
		scheme := "http"
		sslMode := strings.TrimSpace(sec.Options["sslMode"])
		if sslMode != "" && sslMode != "disable" {
			scheme = "https"
		}
		probeURL := fmt.Sprintf("%s://%s/%s/_mapping", scheme, net.JoinHostPort(asset.Host, strconv.Itoa(asset.Port)), indexName)
		pCtx, cancel := context.WithTimeout(ctx, 800*time.Millisecond)
		if status, body, err := executeTicketHTTP(pCtx, probeURL, asset.Username, sec.Password, "GET", "application/json", nil, nil); err == nil && status >= 200 && status < 300 {
			beforeDDL = truncateDiffText(string(body), 8192)
			existed = true
		}
		cancel()
	}

	return []ObjectDiffItem{
		{
			ObjectKind:        "es_index",
			Schema:            method,
			ObjectName:        indexName,
			ChangeType:        changeType,
			ExistedBefore:     existed,
			BeforeDDL:         beforeDDL,
			AfterDDL:          rawCmd,
			AddedLines:        len(strings.Split(rawCmd, "\n")),
			Summary:           fmt.Sprintf("Elasticsearch %s %s", method, reqPath),
			HasBreakingChange: breaking,
		},
	}
}
