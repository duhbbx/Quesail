// Package onlineddl provides table lock risk analysis, non-blocking schema migration execution
// (gh-ost, pt-online-schema-change, and native online DDL), UNIX socket throttling/cutover controls,
// and real-time progress parsing.
package onlineddl

import (
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"regexp"
	"strconv"
	"strings"
	"time"
)

// ToolAvailability reports which online DDL tools are present on the runtime host.
type ToolAvailability struct {
	GhostInstalled  bool   `json:"ghostInstalled"`
	GhostPath       string `json:"ghostPath,omitempty"`
	GhostVersion    string `json:"ghostVersion,omitempty"`
	PtoscInstalled  bool   `json:"ptoscInstalled"`
	PtoscPath       string `json:"ptoscPath,omitempty"`
	PtoscVersion    string `json:"ptoscVersion,omitempty"`
	NativeSupported bool   `json:"nativeSupported"`
}

// ParsedAlter captures extracted metadata from an ALTER TABLE or CREATE INDEX statement.
type ParsedAlter struct {
	Kind       string   `json:"kind"` // alter_table | create_index
	Database   string   `json:"database,omitempty"`
	Table      string   `json:"table"`
	AlterSpec  string   `json:"alterSpec"`
	Operations []string `json:"operations"`
}

// Options configures gh-ost / pt-osc / native online DDL runtime behavior.
type Options struct {
	ChunkSize    int    `json:"chunkSize"`
	MaxLoad      string `json:"maxLoad"`
	CriticalLoad string `json:"criticalLoad"`
	CutoverMode  string `json:"cutoverMode"` // auto | manual
	SocketPath   string `json:"socketPath,omitempty"`
	FlagFile     string `json:"flagFile,omitempty"`
}

// AnalysisResult combines live table stats, lock-risk grading, recommendations, and redacted CLI preview.
type AnalysisResult struct {
	Parsed          ParsedAlter `json:"parsed"`
	Driver          string      `json:"driver"`
	TableRows       int64       `json:"tableRows"`
	DataBytes       int64       `json:"dataBytes"`
	IndexBytes      int64       `json:"indexBytes"`
	HasPrimaryKey   bool        `json:"hasPrimaryKey"`
	LockLevel       string      `json:"lockLevel"`       // INSTANT | INPLACE | COPY_REBUILD
	RiskLevel       string      `json:"riskLevel"`       // low | medium | high
	RecommendedTool string      `json:"recommendedTool"` // gh-ost | pt-osc | native_online
	Warnings        []string    `json:"warnings"`
	CmdPreview      string      `json:"cmdPreview"`
	NativeSQL       string      `json:"nativeSql,omitempty"`
}

var (
	alterTableRe = regexp.MustCompile(`(?is)^\s*ALTER\s+TABLE\s+(?:` + "`" + `([^` + "`" + `]+)` + "`" + `|"([^"]+)"|([A-Za-z0-9_$]+))(?:\.(?:` + "`" + `([^` + "`" + `]+)` + "`" + `|"([^"]+)"|([A-Za-z0-9_$]+)))?\s+(.+?)\s*;?\s*$`)
	createIdxRe  = regexp.MustCompile(`(?is)^\s*CREATE\s+(?:UNIQUE\s+)?INDEX\s+(?:CONCURRENTLY\s+)?(?:` + "`" + `[^` + "`" + `]+` + "`" + `|"[^"]+"|[A-Za-z0-9_$]+)\s+ON\s+(?:` + "`" + `([^` + "`" + `]+)` + "`" + `|"([^"]+)"|([A-Za-z0-9_$]+))(?:\.(?:` + "`" + `([^` + "`" + `]+)` + "`" + `|"([^"]+)"|([A-Za-z0-9_$]+)))?\s+.*$`)
	ghostCopyRe  = regexp.MustCompile(`Copy:\s*(\d+)\s*/\s*(\d+)\s+([0-9]+(?:\.[0-9]+)?)%`)
	ghostEtaRe   = regexp.MustCompile(`ETA:\s*([0-9hms]+|due)`)
	ptoscCopyRe  = regexp.MustCompile(`Copying\s+.*?:\s*([0-9]+)%.*?(\d+:\d+)\s+remain`)
)

func firstNonEmpty(vals ...string) string {
	for _, v := range vals {
		if strings.TrimSpace(v) != "" {
			return strings.TrimSpace(v)
		}
	}
	return ""
}

// DetectTools checks host PATH and QUESAIL_GHOST_BIN / QUESAIL_PTOSC_BIN for gh-ost and pt-online-schema-change.
func DetectTools(customGhost, customPtosc string) ToolAvailability {
	out := ToolAvailability{NativeSupported: true}

	if bin := resolveBinaryPath(firstNonEmpty(customGhost, os.Getenv("QUESAIL_GHOST_BIN")), "gh-ost"); bin != "" {
		out.GhostInstalled = true
		out.GhostPath = bin
		out.GhostVersion = probeVersion(bin, "--version")
	}
	if bin := resolveBinaryPath(firstNonEmpty(customPtosc, os.Getenv("QUESAIL_PTOSC_BIN")), "pt-online-schema-change"); bin != "" {
		out.PtoscInstalled = true
		out.PtoscPath = bin
		out.PtoscVersion = probeVersion(bin, "--version")
	}
	return out
}

func resolveBinaryPath(override, fallbackName string) string {
	if override != "" {
		if st, err := os.Stat(override); err == nil && !st.IsDir() {
			return override
		}
	}
	p, err := exec.LookPath(fallbackName)
	if err != nil {
		return ""
	}
	return p
}

func probeVersion(bin, flag string) string {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	raw, err := exec.CommandContext(ctx, bin, flag).CombinedOutput()
	if err != nil && len(raw) == 0 {
		return ""
	}
	line := strings.TrimSpace(strings.Split(strings.ReplaceAll(string(raw), "\r\n", "\n"), "\n")[0])
	if len(line) > 80 {
		line = line[:80]
	}
	return line
}

// ParseAlterSQL extracts database/schema, target table, and ALTER specification.
func ParseAlterSQL(rawSQL string) (ParsedAlter, error) {
	cleaned := strings.TrimSpace(rawSQL)
	if cleaned == "" {
		return ParsedAlter{}, errors.New("DDL SQL 不能为空")
	}
	if m := alterTableRe.FindStringSubmatch(cleaned); len(m) > 0 {
		first := firstNonEmpty(m[1], m[2], m[3])
		second := firstNonEmpty(m[4], m[5], m[6])
		spec := strings.TrimSpace(m[7])
		dbName, tblName := "", first
		if second != "" {
			dbName, tblName = first, second
		}
		return ParsedAlter{
			Kind:       "alter_table",
			Database:   dbName,
			Table:      tblName,
			AlterSpec:  spec,
			Operations: classifyOperations(spec),
		}, nil
	}
	if m := createIdxRe.FindStringSubmatch(cleaned); len(m) > 0 {
		first := firstNonEmpty(m[1], m[2], m[3])
		second := firstNonEmpty(m[4], m[5], m[6])
		dbName, tblName := "", first
		if second != "" {
			dbName, tblName = first, second
		}
		return ParsedAlter{
			Kind:       "create_index",
			Database:   dbName,
			Table:      tblName,
			AlterSpec:  cleaned,
			Operations: []string{"ADD INDEX"},
		}, nil
	}
	return ParsedAlter{}, errors.New("当前无锁 DDL 解析支持 ALTER TABLE ... 或 CREATE INDEX ... 语句")
}

func classifyOperations(spec string) []string {
	upper := strings.ToUpper(spec)
	var ops []string
	checks := []struct {
		needle string
		label  string
	}{
		{"ADD COLUMN", "ADD COLUMN"},
		{"DROP COLUMN", "DROP COLUMN"},
		{"MODIFY COLUMN", "MODIFY COLUMN"},
		{"CHANGE COLUMN", "CHANGE COLUMN"},
		{"ADD UNIQUE", "ADD UNIQUE INDEX"},
		{"ADD INDEX", "ADD INDEX"},
		{"ADD KEY", "ADD INDEX"},
		{"DROP INDEX", "DROP INDEX"},
		{"DROP KEY", "DROP INDEX"},
		{"ADD CONSTRAINT", "ADD CONSTRAINT"},
		{"CONVERT TO CHARACTER SET", "CONVERT CHARSET"},
		{"ENGINE=", "REBUILD ENGINE"},
	}
	for _, c := range checks {
		if strings.Contains(upper, c.needle) {
			ops = append(ops, c.label)
		}
	}
	if len(ops) == 0 {
		ops = append(ops, "ALTER TABLE")
	}
	return ops
}

// EvaluateLockRisk estimates MySQL/PG lock level, warnings, and recommended online DDL strategy.
func EvaluateLockRisk(driver string, parsed ParsedAlter, tableRows, dataBytes, indexBytes int64, hasPK bool, avail ToolAvailability) AnalysisResult {
	d := strings.ToLower(strings.TrimSpace(driver))
	upperSpec := strings.ToUpper(parsed.AlterSpec)

	lockLevel := "INPLACE"
	riskLevel := "low"
	warnings := make([]string, 0)

	isCopyOp := strings.Contains(upperSpec, "MODIFY COLUMN") ||
		strings.Contains(upperSpec, "CHANGE COLUMN") ||
		strings.Contains(upperSpec, "CONVERT TO CHARACTER SET") ||
		strings.Contains(upperSpec, "DROP PRIMARY KEY") ||
		strings.Contains(upperSpec, "ENGINE=")

	isInstantOp := parsed.Kind == "alter_table" &&
		strings.Contains(upperSpec, "ADD COLUMN") &&
		!strings.Contains(upperSpec, "FIRST") &&
		!strings.Contains(upperSpec, "AFTER")

	if strings.Contains(d, "postgres") {
		if parsed.Kind == "create_index" && !strings.Contains(upperSpec, "CONCURRENTLY") {
			lockLevel = "COPY_REBUILD"
			riskLevel = "medium"
			warnings = append(warnings, "PostgreSQL 普通 CREATE INDEX 会阻塞写入；建议使用 CREATE INDEX CONCURRENTLY")
		} else {
			lockLevel = "INSTANT"
		}
	} else {
		if isCopyOp {
			lockLevel = "COPY_REBUILD"
			riskLevel = "high"
			warnings = append(warnings, "涉及字段类型重整或表重建，原生 DDL 可能锁表或长时间阻塞 DML")
		} else if isInstantOp && tableRows < 100000 {
			lockLevel = "INSTANT"
			riskLevel = "low"
		}
		if tableRows >= 100000 || dataBytes >= 100*1024*1024 {
			if riskLevel == "low" {
				riskLevel = "medium"
			}
			warnings = append(warnings, fmt.Sprintf("表体量较大 (%d 行 / %.1f MB)，建议限流分批执行并启用 Cut-Over 控制", tableRows, float64(dataBytes+indexBytes)/(1024*1024)))
		}
	}

	recommended := "native_online"
	if strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") {
		if !hasPK {
			warnings = append(warnings, "目标表未检测到主键或非空唯一键：gh-ost / pt-online-schema-change 无法无锁影子表复制，将回退原生在线 DDL")
			recommended = "native_online"
		} else if isCopyOp || tableRows >= 50000 || dataBytes >= 50*1024*1024 {
			if avail.GhostInstalled {
				recommended = "gh-ost"
			} else if avail.PtoscInstalled {
				recommended = "pt-osc"
			} else {
				recommended = "gh-ost"
				warnings = append(warnings, "宿主机暂未安装 gh-ost / pt-online-schema-change 二进制；可直接复制命令在跳板机执行或改用原生在线 DDL")
			}
		}
	}

	return AnalysisResult{
		Parsed:          parsed,
		Driver:          driver,
		TableRows:       tableRows,
		DataBytes:       dataBytes,
		IndexBytes:      indexBytes,
		HasPrimaryKey:   hasPK,
		LockLevel:       lockLevel,
		RiskLevel:       riskLevel,
		RecommendedTool: recommended,
		Warnings:        warnings,
		NativeSQL:       BuildNativeOnlineSQL(driver, parsed),
	}
}

// BuildNativeOnlineSQL rewrites SQL to maximize non-blocking online execution where supported.
func BuildNativeOnlineSQL(driver string, parsed ParsedAlter) string {
	d := strings.ToLower(strings.TrimSpace(driver))
	spec := strings.TrimSpace(strings.TrimSuffix(parsed.AlterSpec, ";"))
	if strings.Contains(d, "postgres") {
		if parsed.Kind == "create_index" && !strings.Contains(strings.ToUpper(spec), "CONCURRENTLY") {
			return regexp.MustCompile(`(?i)^CREATE\s+(UNIQUE\s+)?INDEX\s+`).ReplaceAllString(spec, "CREATE ${1}INDEX CONCURRENTLY ")
		}
		return spec
	}
	tblRef := "`" + parsed.Table + "`"
	if parsed.Database != "" {
		tblRef = "`" + parsed.Database + "`.`" + parsed.Table + "`"
	}
	if strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") {
		upper := strings.ToUpper(spec)
		if !strings.Contains(upper, "ALGORITHM=") && !strings.Contains(upper, "LOCK=") {
			return fmt.Sprintf("ALTER TABLE %s %s, ALGORITHM=INPLACE, LOCK=NONE", tblRef, spec)
		}
	}
	return fmt.Sprintf("ALTER TABLE %s %s", tblRef, spec)
}

// NormalizeOptions applies sensible production-safe defaults for online DDL runners.
func NormalizeOptions(opts Options) Options {
	if opts.ChunkSize <= 0 {
		opts.ChunkSize = 1000
	}
	if strings.TrimSpace(opts.MaxLoad) == "" {
		opts.MaxLoad = "Threads_running=25"
	}
	if strings.TrimSpace(opts.CriticalLoad) == "" {
		opts.CriticalLoad = "Threads_running=100"
	}
	if opts.CutoverMode != "manual" {
		opts.CutoverMode = "auto"
	}
	return opts
}

// BuildCommandPreview constructs CLI arguments for execution AND a password-redacted display string.
func BuildCommandPreview(tool, binPath, host string, port int, user, password, database, table, alterSpec string, opts Options) ([]string, string) {
	opts = NormalizeOptions(opts)
	if port <= 0 {
		port = 3306
	}
	if binPath == "" {
		if tool == "pt-osc" {
			binPath = "pt-online-schema-change"
		} else {
			binPath = "gh-ost"
		}
	}

	var execArgs []string
	var previewArgs []string

	switch tool {
	case "pt-osc":
		dsn := fmt.Sprintf("h=%s,P=%d,u=%s,D=%s,t=%s", host, port, user, database, table)
		execArgs = []string{
			dsn,
			"--password=" + password,
			"--alter=" + alterSpec,
			"--chunk-size=" + strconv.Itoa(opts.ChunkSize),
			"--max-load=" + opts.MaxLoad,
			"--critical-load=" + opts.CriticalLoad,
			"--execute",
		}
		previewArgs = []string{
			"pt-online-schema-change",
			shellQuote(dsn),
			"--password='***'",
			"--alter=" + shellQuote(alterSpec),
			"--chunk-size=" + strconv.Itoa(opts.ChunkSize),
			"--max-load=" + shellQuote(opts.MaxLoad),
			"--critical-load=" + shellQuote(opts.CriticalLoad),
			"--execute",
		}
	default: // gh-ost
		execArgs = []string{
			"--host=" + host,
			"--port=" + strconv.Itoa(port),
			"--user=" + user,
			"--password=" + password,
			"--database=" + database,
			"--table=" + table,
			"--alter=" + alterSpec,
			"--chunk-size=" + strconv.Itoa(opts.ChunkSize),
			"--max-load=" + opts.MaxLoad,
			"--critical-load=" + opts.CriticalLoad,
			"--allow-on-master",
			"--initially-drop-ghost-table",
			"--initially-drop-old-table",
			"--execute",
		}
		if opts.SocketPath != "" {
			execArgs = append(execArgs, "--serve-socket-file="+opts.SocketPath)
		}
		if opts.CutoverMode == "manual" && opts.FlagFile != "" {
			execArgs = append(execArgs, "--postpone-cut-over-flag-file="+opts.FlagFile)
		}

		previewArgs = []string{
			"gh-ost",
			"--host=" + shellQuote(host),
			"--port=" + strconv.Itoa(port),
			"--user=" + shellQuote(user),
			"--password='***'",
			"--database=" + shellQuote(database),
			"--table=" + shellQuote(table),
			"--alter=" + shellQuote(alterSpec),
			"--chunk-size=" + strconv.Itoa(opts.ChunkSize),
			"--max-load=" + shellQuote(opts.MaxLoad),
			"--critical-load=" + shellQuote(opts.CriticalLoad),
			"--allow-on-master",
		}
		if opts.CutoverMode == "manual" {
			previewArgs = append(previewArgs, "--postpone-cut-over-flag-file=/tmp/ghost.postpone.flag")
		}
		previewArgs = append(previewArgs, "--execute")
	}

	return append([]string{binPath}, execArgs...), strings.Join(previewArgs, " ")
}

func shellQuote(v string) string {
	return "'" + strings.ReplaceAll(v, "'", "'\"'\"'") + "'"
}

// ParseProgressLine extracts progress stats from gh-ost or pt-online-schema-change output lines.
func ParseProgressLine(line string) (pct int, copied, total int64, etaSec int, ok bool) {
	if m := ghostCopyRe.FindStringSubmatch(line); len(m) >= 4 {
		c, _ := strconv.ParseInt(m[1], 10, 64)
		tot, _ := strconv.ParseInt(m[2], 10, 64)
		pctFloat, _ := strconv.ParseFloat(m[3], 64)
		eta := 0
		if em := ghostEtaRe.FindStringSubmatch(line); len(em) >= 2 && em[1] != "" && em[1] != "due" {
			if d, err := time.ParseDuration(em[1]); err == nil {
				eta = int(d.Seconds())
			}
		}
		return clampPct(int(pctFloat)), c, tot, eta, true
	}
	if m := ptoscCopyRe.FindStringSubmatch(line); len(m) >= 3 {
		p, _ := strconv.Atoi(m[1])
		eta := 0
		parts := strings.Split(m[2], ":")
		if len(parts) == 2 {
			minV, _ := strconv.Atoi(parts[0])
			secV, _ := strconv.Atoi(parts[1])
			eta = minV*60 + secV
		}
		return clampPct(p), 0, 0, eta, true
	}
	return 0, 0, 0, 0, false
}

func clampPct(v int) int {
	if v < 0 {
		return 0
	}
	if v > 100 {
		return 100
	}
	return v
}
