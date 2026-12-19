package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net/http"
	"os"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/sqllint"
	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

func runCLI(args []string, stdout, stderr io.Writer) int {
	if len(args) == 0 || args[0] == "-h" || args[0] == "--help" || args[0] == "help" {
		if f, ok := stdout.(*os.File); ok {
			printUsage(f)
		}
		return 0
	}
	sub := args[0]
	rest := args[1:]
	switch sub {
	case "lint":
		return runLintCmd(rest, stdout, stderr)
	case "assess":
		return runAssessCmd(rest, stdout, stderr)
	case "diff":
		return runDiffCmd(rest, stdout, stderr)
	case "export":
		return runExportCmd(rest, stdout, stderr)
	case "convert":
		return runConvertCmd(rest, stdout, stderr)
	case "explain-calibrate":
		return runExplainCalibrateCmd(rest, stdout, stderr)
	case "refactor":
		return runRefactorCmd(rest, stdout, stderr)
	case "format", "parse-cst", "optimize":
		return runKernelSubCmd(sub, rest, stdout, stderr)
	default:
		_, _ = fmt.Fprintf(stderr, "未知子命令: %s\n", sub)
		return 1
	}
}

func runLintCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("lint", flag.ContinueOnError)
	fs.SetOutput(stderr)
	filePath := fs.String("file", "", "SQL file path")
	envTier := fs.String("env", "prod", "prod|test|dev")
	failOn := fs.String("fail-on", "error", "error|warning|none")
	format := fs.String("format", "table", "table|json|sarif")
	dialect := fs.String("dialect", "postgresql", "SQL dialect for quesail_sql_c kernel")
	rulesFile := fs.String("rules-file", "", "Optional JSON/YAML custom lint rule pack")
	rulePack := fs.String("rule-pack", "", "Optional JSON/YAML custom lint rule pack path")
	_ = fs.Bool("offline", true, "Run built-in linter offline")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*filePath) == "" {
		_, _ = fmt.Fprintln(stderr, "--file is required")
		return 1
	}
	raw, err := os.ReadFile(*filePath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read file failed: %v\n", err)
		return 1
	}

	sqlText := string(raw)
	packPath := strings.TrimSpace(*rulePack)
	if packPath == "" {
		packPath = strings.TrimSpace(*rulesFile)
	}
	var findings []lintFindingOut
	hasErr, hasWarn := false, false
	if k := sqlkernel.Default(); k.Available() {
		req := sqlkernel.LintRequest{Dialect: *dialect, SQL: sqlText}
		var packText string
		if packPath != "" {
			cfgRaw, rErr := os.ReadFile(packPath)
			if rErr != nil {
				_, _ = fmt.Fprintf(stderr, "read rule-pack failed: %v\n", rErr)
				return 1
			}
			packText = string(cfgRaw)
		} else if strings.EqualFold(*envTier, "prod") {
			req.LintConfig = json.RawMessage(`{"rules":{"lint.dml_without_where":"error","lint.truncate_table_statement":"error"}}`)
		}
		resp, kErr := k.LintWithRulePack(req, packText)
		if kErr != nil || !resp.OK {
			_, _ = fmt.Fprintf(stderr, "kernel lint failed: err=%v msg=%s\n", kErr, func() string {
				if resp != nil {
					return resp.Error
				}
				return ""
			}())
			return 1
		}
		for _, d := range resp.Diagnostics {
			sev := strings.ToLower(d.Severity)
			if sev == "error" {
				hasErr = true
			} else if sev == "warning" {
				hasWarn = true
			}
			findings = append(findings, lintFindingOut{
				RuleID:   d.RuleID,
				Severity: sev,
				Line:     d.Line,
				Message:  d.Message,
			})
		}
	} else {
		rules := sqllint.DefaultRules()
		lintRes := sqllint.Evaluate(sqlText, *envTier, rules)
		for _, f := range lintRes {
			sev := strings.ToLower(string(f.Severity))
			if sev == "error" || sev == "block" {
				hasErr = true
				sev = "error"
			} else if sev == "warning" || sev == "warn" {
				hasWarn = true
				sev = "warning"
			}
			findings = append(findings, lintFindingOut{
				RuleID:   f.RuleID,
				Severity: sev,
				Line:     f.Line,
				Message:  f.Message,
			})
		}
	}
	outBytes, _ := formatLintOutput(*format, *filePath, findings)
	_, _ = stdout.Write(outBytes)
	if *format == "json" || *format == "sarif" {
		_, _ = stdout.Write([]byte("\n"))
	}

	switch strings.ToLower(*failOn) {
	case "warning", "warn":
		if hasErr || hasWarn {
			return 2
		}
	case "error":
		if hasErr {
			return 2
		}
	}
	return 0
}

func runAssessCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("assess", flag.ContinueOnError)
	fs.SetOutput(stderr)
	server := fs.String("server", envOr("QUESAIL_SERVER", "http://127.0.0.1:8080"), "Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	src := fs.String("source", "oracle", "Source dialect")
	tgt := fs.String("target", "postgresql", "Target dialect")
	filePath := fs.String("file", "", "SQL file path")
	mode := fs.String("mode", "portable", "portable|best_effort|strict")
	minScore := fs.Float64("min-score", 0, "Minimum compatibility score gate (0..100)")
	format := fs.String("format", "table", "table|json")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*filePath) == "" {
		_, _ = fmt.Fprintln(stderr, "--file is required")
		return 1
	}
	raw, err := os.ReadFile(*filePath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read file failed: %v\n", err)
		return 1
	}

	client := &http.Client{Timeout: 60 * time.Second}
	var res struct {
		SourceDialect      string  `json:"sourceDialect"`
		TargetDialect      string  `json:"targetDialect"`
		TotalStatements    int     `json:"totalStatements"`
		DirectRunCount     int     `json:"directRunCount"`
		AutoRewrittenCount int     `json:"autoRewrittenCount"`
		ManualReviewCount  int     `json:"manualReviewCount"`
		CompatibilityScore float64 `json:"compatibilityScore"`
	}
	code, body, reqErr := doJSONRequest(client, http.MethodPost, strings.TrimRight(*server, "/")+"/api/v1/migration/sql-assess", *token, map[string]any{
		"sourceDriver": *src,
		"targetDriver": *tgt,
		"mode":         *mode,
		"fileName":     *filePath,
		"sql":          string(raw),
	}, &res)
	if reqErr != nil || code >= 400 {
		_, _ = fmt.Fprintf(stderr, "assess failed (http=%d err=%v): %s\n", code, reqErr, string(body))
		return 1
	}
	if strings.EqualFold(*format, "json") {
		_, _ = stdout.Write(body)
		_, _ = stdout.Write([]byte("\n"))
	} else {
		_, _ = fmt.Fprintf(stdout, "Quesail Migration Assess (%s -> %s)\n  Statements: %d | Direct: %d | Rewritten: %d | Manual: %d | Score: %.1f%%\n",
			res.SourceDialect, res.TargetDialect, res.TotalStatements, res.DirectRunCount, res.AutoRewrittenCount, res.ManualReviewCount, res.CompatibilityScore)
	}
	if *minScore > 0 && res.CompatibilityScore < *minScore {
		return 2
	}
	return 0
}

func runDiffCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("diff", flag.ContinueOnError)
	fs.SetOutput(stderr)
	server := fs.String("server", envOr("QUESAIL_SERVER", "http://127.0.0.1:8080"), "Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	modelPath := fs.String("model", "", "Source .qmodel JSON file")
	basePath := fs.String("baseline", "", "Baseline .qmodel JSON file")
	targetAsset := fs.String("target-asset", "", "Live target asset ID")
	failOnDiff := fs.Bool("fail-on-diff", false, "Exit code 2 if structural diffs detected")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*modelPath) == "" {
		_, _ = fmt.Fprintln(stderr, "--model is required")
		return 1
	}
	mRaw, err := os.ReadFile(*modelPath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read model failed: %v\n", err)
		return 1
	}
	payload := map[string]any{
		"mode":      "model_vs_model",
		"modelJson": json.RawMessage(mRaw),
	}
	if strings.TrimSpace(*basePath) != "" {
		bRaw, bErr := os.ReadFile(*basePath)
		if bErr != nil {
			_, _ = fmt.Fprintf(stderr, "read baseline failed: %v\n", bErr)
			return 1
		}
		payload["baselineModelJson"] = json.RawMessage(bRaw)
	} else if strings.TrimSpace(*targetAsset) != "" {
		payload["mode"] = "model_vs_live"
		payload["targetAssetId"] = *targetAsset
	}

	client := &http.Client{Timeout: 60 * time.Second}
	var res struct {
		DiffCount    int    `json:"diffCount"`
		MigrationSQL string `json:"migrationSql"`
	}
	code, body, reqErr := doJSONRequest(client, http.MethodPost, strings.TrimRight(*server, "/")+"/api/v1/er-models/diff", *token, payload, &res)
	if reqErr != nil || code >= 400 {
		_, _ = fmt.Fprintf(stderr, "diff failed (http=%d err=%v): %s\n", code, reqErr, string(body))
		return 1
	}
	_, _ = fmt.Fprintf(stdout, "ER Diff Count: %d\n%s\n", res.DiffCount, res.MigrationSQL)
	if *failOnDiff && res.DiffCount > 0 {
		return 2
	}
	return 0
}

func runExportCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("export", flag.ContinueOnError)
	fs.SetOutput(stderr)
	server := fs.String("server", envOr("QUESAIL_SERVER", "http://127.0.0.1:8080"), "Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	jobID := fs.String("job-id", "", "Scheduled SQL job ID")
	outFile := fs.String("out", "", "Optional output file path")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*jobID) == "" {
		_, _ = fmt.Fprintln(stderr, "--job-id is required")
		return 1
	}
	client := &http.Client{Timeout: 60 * time.Second}
	code, body, reqErr := doJSONRequest(client, http.MethodPost, strings.TrimRight(*server, "/")+"/api/v1/workbench/scheduled-sql/"+*jobID+"/run", *token, map[string]any{}, nil)
	if reqErr != nil || code >= 400 {
		_, _ = fmt.Fprintf(stderr, "export trigger failed (http=%d err=%v): %s\n", code, reqErr, string(body))
		return 1
	}
	if *outFile != "" {
		if wErr := os.WriteFile(*outFile, body, 0o644); wErr != nil {
			_, _ = fmt.Fprintf(stderr, "write out file failed: %v\n", wErr)
			return 1
		}
	} else {
		_, _ = stdout.Write(body)
		_, _ = stdout.Write([]byte("\n"))
	}
	return 0
}

func runConvertCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("convert", flag.ContinueOnError)
	fs.SetOutput(stderr)
	filePath := fs.String("file", "", "SQL file path")
	dialect := fs.String("dialect", "postgresql", "Source SQL dialect")
	source := fs.String("source", "", "Source SQL dialect (alias for --dialect)")
	target := fs.String("target", "postgresql", "Target SQL dialect")
	mode := fs.String("mode", "strict", "Conversion mode (strict|portable|best_effort)")
	portable := fs.Bool("portable", false, "Enable portable IR conversion mode")
	report := fs.Bool("report", false, "Print full conversion fidelity report")
	format := fs.String("format", "json", "Output format: json|table|sql")
	server := fs.String("server", "", "Optional Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*filePath) == "" {
		_, _ = fmt.Fprintln(stderr, "--file is required")
		return 1
	}
	raw, err := os.ReadFile(*filePath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read file failed: %v\n", err)
		return 1
	}
	srcDialect := strings.TrimSpace(*source)
	if srcDialect == "" {
		srcDialect = *dialect
	}
	convMode := *mode
	if *portable {
		convMode = "portable"
	}
	req := sqlkernel.ConvertRequest{
		SourceDialect: srcDialect,
		TargetDialect: *target,
		SQL:           string(raw),
		Mode:          convMode,
		Portable:      *portable,
	}

	var resp *sqlkernel.ConvertResponse
	if strings.TrimSpace(*server) != "" {
		client := &http.Client{Timeout: 60 * time.Second}
		var httpResp sqlkernel.ConvertResponse
		code, body, reqErr := doJSONRequest(client, http.MethodPost, strings.TrimRight(*server, "/")+"/api/v1/sql/convert", *token, req, &httpResp)
		if reqErr != nil || code >= 400 {
			_, _ = fmt.Fprintf(stderr, "convert failed (http=%d err=%v): %s\n", code, reqErr, string(body))
			return 1
		}
		resp = &httpResp
	} else {
		kResp, kErr := sqlkernel.Default().ConvertWithFidelity(req)
		if kErr != nil {
			_, _ = fmt.Fprintf(stderr, "convert failed: %v\n", kErr)
			return 1
		}
		resp = kResp
	}

	if *report || strings.EqualFold(*format, "table") {
		_, _ = io.WriteString(stdout, formatConvertReport(resp))
	} else if strings.EqualFold(*format, "sql") {
		_, _ = fmt.Fprintf(stdout, "%s\n", resp.SQL)
	} else {
		b, _ := json.MarshalIndent(resp, "", "  ")
		_, _ = stdout.Write(b)
		_, _ = stdout.Write([]byte("\n"))
	}
	if resp.OK {
		return 0
	}
	return 1
}

func runExplainCalibrateCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("explain-calibrate", flag.ContinueOnError)
	fs.SetOutput(stderr)
	filePath := fs.String("file", "", "Optional SQL file path")
	explainPath := fs.String("explain", "", "Optional EXPLAIN output text file path")
	dialect := fs.String("dialect", "postgresql", "SQL dialect")
	server := fs.String("server", "", "Optional Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	assetID := fs.String("asset-id", "", "Optional database asset ID (requires --server and read-only SQL)")
	analyze := fs.Bool("analyze", false, "Use EXPLAIN ANALYZE on remote server")
	format := fs.String("format", "table", "table|json")
	if err := fs.Parse(args); err != nil {
		return 1
	}

	var sqlText, explainText string
	if strings.TrimSpace(*filePath) != "" {
		raw, err := os.ReadFile(*filePath)
		if err != nil {
			_, _ = fmt.Fprintf(stderr, "read sql file failed: %v\n", err)
			return 1
		}
		sqlText = string(raw)
	}
	if strings.TrimSpace(*explainPath) != "" {
		raw, err := os.ReadFile(*explainPath)
		if err != nil {
			_, _ = fmt.Fprintf(stderr, "read explain file failed: %v\n", err)
			return 1
		}
		explainText = string(raw)
	}
	if strings.TrimSpace(explainText) == "" && strings.TrimSpace(*assetID) == "" {
		_, _ = fmt.Fprintln(stderr, "--explain or --asset-id is required")
		return 1
	}

	var resp *sqlkernel.ExplainFeedbackResponse
	if strings.TrimSpace(*server) != "" || strings.TrimSpace(*assetID) != "" {
		apiBase := strings.TrimRight(*server, "/")
		if apiBase == "" {
			apiBase = strings.TrimRight(envOr("QUESAIL_SERVER", "http://127.0.0.1:8080"), "/")
		}
		client := &http.Client{Timeout: 60 * time.Second}
		var httpResp sqlkernel.ExplainFeedbackResponse
		code, body, reqErr := doJSONRequest(client, http.MethodPost, apiBase+"/api/v1/sql/explain-calibrate", *token, map[string]any{
			"dialect":     *dialect,
			"sql":         sqlText,
			"explainText": explainText,
			"assetId":     *assetID,
			"analyze":     *analyze,
		}, &httpResp)
		if reqErr != nil || code >= 400 {
			_, _ = fmt.Fprintf(stderr, "explain-calibrate failed (http=%d err=%v): %s\n", code, reqErr, string(body))
			return 1
		}
		resp = &httpResp
	} else {
		kResp, kErr := sqlkernel.Default().ExplainCalibrate(sqlkernel.ExplainFeedbackRequest{
			Dialect:     *dialect,
			SQL:         sqlText,
			ExplainText: explainText,
		})
		if kErr != nil {
			_, _ = fmt.Fprintf(stderr, "explain-calibrate failed: %v\n", kErr)
			return 1
		}
		resp = kResp
	}

	outBytes, _ := formatExplainCalibrateOutput(*format, resp)
	_, _ = stdout.Write(outBytes)
	if strings.EqualFold(*format, "json") {
		_, _ = stdout.Write([]byte("\n"))
	}
	if resp.OK {
		return 0
	}
	return 1
}

func runRefactorCmd(args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet("refactor", flag.ContinueOnError)
	fs.SetOutput(stderr)
	filePath := fs.String("file", "", "SQL file path")
	dialect := fs.String("dialect", "postgresql", "SQL dialect")
	action := fs.String("action", "discover", "discover|plan")
	kind := fs.String("kind", "", "Refactoring kind (extract_cte|inline_cte|qualify_columns|implicit_join_to_explicit_join|in_to_exists|safe_rename_symbol)")
	objectName := fs.String("object", "", "Target object name")
	columnName := fs.String("column", "", "Target column name")
	newName := fs.String("new-name", "", "New symbol name")
	server := fs.String("server", "", "Optional Quesail API base URL")
	token := fs.String("token", os.Getenv("QUESAIL_TOKEN"), "Bearer token")
	format := fs.String("format", "table", "table|json")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*filePath) == "" {
		_, _ = fmt.Fprintln(stderr, "--file is required")
		return 1
	}
	raw, err := os.ReadFile(*filePath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read file failed: %v\n", err)
		return 1
	}
	req := sqlkernel.RefactorRequest{
		Dialect:    *dialect,
		SQL:        string(raw),
		Action:     *action,
		Kind:       *kind,
		ObjectName: *objectName,
		ColumnName: *columnName,
		NewName:    *newName,
	}

	var resp *sqlkernel.RefactorResponse
	if strings.TrimSpace(*server) != "" {
		client := &http.Client{Timeout: 60 * time.Second}
		var httpResp sqlkernel.RefactorResponse
		code, body, reqErr := doJSONRequest(client, http.MethodPost, strings.TrimRight(*server, "/")+"/api/v1/sql/refactor", *token, req, &httpResp)
		if reqErr != nil || code >= 400 {
			_, _ = fmt.Fprintf(stderr, "refactor failed (http=%d err=%v): %s\n", code, reqErr, string(body))
			return 1
		}
		resp = &httpResp
	} else {
		kResp, kErr := sqlkernel.Default().Refactor(req)
		if kErr != nil {
			_, _ = fmt.Fprintf(stderr, "refactor failed: %v\n", kErr)
			return 1
		}
		resp = kResp
	}

	outBytes, _ := formatRefactorOutput(*format, resp)
	_, _ = stdout.Write(outBytes)
	if strings.EqualFold(*format, "json") {
		_, _ = stdout.Write([]byte("\n"))
	}
	if resp.OK {
		return 0
	}
	return 1
}

func runKernelSubCmd(op string, args []string, stdout, stderr io.Writer) int {
	fs := flag.NewFlagSet(op, flag.ContinueOnError)
	fs.SetOutput(stderr)
	filePath := fs.String("file", "", "SQL file path")
	dialect := fs.String("dialect", "postgresql", "Source SQL dialect")
	target := fs.String("target", "postgresql", "Target SQL dialect (for convert)")
	preset := fs.String("preset", "Readable", "Format preset (for format)")
	mode := fs.String("mode", "strict", "Conversion mode (strict|portable|best_effort)")
	if err := fs.Parse(args); err != nil {
		return 1
	}
	if strings.TrimSpace(*filePath) == "" {
		_, _ = fmt.Fprintln(stderr, "--file is required")
		return 1
	}
	raw, err := os.ReadFile(*filePath)
	if err != nil {
		_, _ = fmt.Fprintf(stderr, "read file failed: %v\n", err)
		return 1
	}
	k := sqlkernel.Default()
	if !k.Available() {
		_, _ = fmt.Fprintln(stderr, sqlkernel.ErrUnavailable.Error())
		return 1
	}
	var payload map[string]any
	nativeOp := strings.ReplaceAll(op, "-", "_")
	switch op {
	case "format":
		payload = map[string]any{"dialect": *dialect, "sql": string(raw), "preset": *preset}
	case "convert":
		payload = map[string]any{"sourceDialect": *dialect, "targetDialect": *target, "sql": string(raw), "mode": *mode}
	case "parse-cst":
		payload = map[string]any{"dialect": *dialect, "sql": string(raw)}
	case "optimize":
		payload = map[string]any{"dialect": *dialect, "sql": string(raw)}
	}
	b, _ := json.Marshal(payload)
	out, kErr := k.Invoke(nativeOp, b)
	if kErr != nil {
		_, _ = fmt.Fprintf(stderr, "%s failed: %v\n", op, kErr)
		return 1
	}
	_, _ = stdout.Write(out)
	_, _ = stdout.Write([]byte("\n"))
	if strings.Contains(string(out), `"ok":true`) {
		return 0
	}
	return 1
}

func envOr(k, def string) string {
	if v := strings.TrimSpace(os.Getenv(k)); v != "" {
		return v
	}
	return def
}
