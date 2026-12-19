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

	rules := sqllint.DefaultRules()
	// Check SQL statements via internal sqllint package cleanly without requiring server
	sqlText := string(raw)
	lintRes := sqllint.Evaluate(sqlText, *envTier, rules)
	var findings []lintFindingOut
	hasErr, hasWarn := false, false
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

func envOr(k, def string) string {
	if v := strings.TrimSpace(os.Getenv(k)); v != "" {
		return v
	}
	return def
}
