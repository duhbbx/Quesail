package sqlkernel

import (
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"sync"
)

// ErrUnavailable is returned when libquesail_sql_c cannot be loaded at runtime.
var ErrUnavailable = errors.New("quesail_sql_c native kernel is not available")

// Client invokes the stateless C ABI exposed by libquesail_sql_c.
type Client struct {
	available  bool
	abiVersion uint32
	libPath    string
}

// Kernel is an alias for Client matching the SQL kernel integration vocabulary.
type Kernel = Client

var (
	defaultOnce   sync.Once
	defaultClient *Client
)

// Default returns the process-wide lazy-loaded sqlkernel client.
func Default() *Client {
	defaultOnce.Do(func() {
		defaultClient = loadDefaultClient()
	})
	return defaultClient
}

// Available reports whether libquesail_sql_c was loaded successfully.
func (c *Client) Available() bool { return c != nil && c.available }

// ABIVersion reports QUESAIL_SQL_C_ABI_VERSION from the loaded shared library.
func (c *Client) ABIVersion() uint32 {
	if c == nil {
		return 0
	}
	return c.abiVersion
}

// LibPath returns the resolved shared library path when loaded.
func (c *Client) LibPath() string {
	if c == nil {
		return ""
	}
	return c.libPath
}

// Invoke sends a raw UTF-8 JSON request to quesail_sql_invoke(op, requestJSON).
func (c *Client) Invoke(op string, requestJSON []byte) ([]byte, error) {
	if !c.Available() {
		return nil, ErrUnavailable
	}
	return invokeNative(op, string(requestJSON))
}

func (c *Client) call(op string, req any, resp any) error {
	payload, err := json.Marshal(req)
	if err != nil {
		return fmt.Errorf("marshal %s request: %w", op, err)
	}
	raw, err := c.Invoke(op, payload)
	if err != nil {
		return err
	}
	if err := json.Unmarshal(raw, resp); err != nil {
		return fmt.Errorf("decode %s response: %w", op, err)
	}
	return nil
}

// CatalogColumn describes a column in an optional in-memory catalog snapshot.
type CatalogColumn struct {
	Name     string `json:"name"`
	Type     string `json:"type,omitempty"`
	Nullable *bool  `json:"nullable,omitempty"`
}

// CatalogTable describes a table in an optional in-memory catalog snapshot.
type CatalogTable struct {
	Database string          `json:"database,omitempty"`
	Schema   string          `json:"schema,omitempty"`
	Name     string          `json:"name"`
	Columns  []CatalogColumn `json:"columns,omitempty"`
	Rows     *int64          `json:"rows,omitempty"`
}

// Catalog is an optional read-only schema snapshot passed to the SQL kernel.
type Catalog struct {
	Tables []CatalogTable `json:"tables"`
}

// TextEdit represents a UTF-8 byte range replacement.
type TextEdit struct {
	Begin       int    `json:"begin"`
	End         int    `json:"end"`
	Replacement string `json:"replacement"`
}

// QuickFix is an automated edit attached to a diagnostic.
type QuickFix struct {
	ID          string     `json:"id"`
	Title       string     `json:"title"`
	IsPreferred bool       `json:"isPreferred"`
	Edits       []TextEdit `json:"edits"`
}

// Range is a UTF-8 byte span.
type Range struct {
	Begin int `json:"begin"`
	End   int `json:"end"`
}

// Diagnostic represents a compiler, lint, or conversion diagnostic.
type Diagnostic struct {
	Code       int        `json:"code"`
	RuleID     string     `json:"ruleId"`
	Severity   string     `json:"severity"`
	Message    string     `json:"message"`
	Line       int        `json:"line"`
	Column     int        `json:"column"`
	EndLine    int        `json:"endLine"`
	EndColumn  int        `json:"endColumn"`
	Range      Range      `json:"range"`
	QuickFixes []QuickFix `json:"quickFixes,omitempty"`
}

// ParseCSTRequest requests lossless CST parsing.
type ParseCSTRequest struct {
	Dialect       string   `json:"dialect"`
	SQL           string   `json:"sql"`
	Catalog       *Catalog `json:"catalog,omitempty"`
	MaxDepth      int      `json:"maxDepth,omitempty"`
	MaxNodes      int      `json:"maxNodes,omitempty"`
	IncludeTrivia bool     `json:"includeTrivia,omitempty"`
	IncludeTokens bool     `json:"includeTokens,omitempty"`
}

// ParseCSTResponse is returned by ParseCST.
type ParseCSTResponse struct {
	OK          bool            `json:"ok"`
	ABIVersion  uint32          `json:"abiVersion"`
	Dialect     string          `json:"dialect"`
	SyntaxValid bool            `json:"syntaxValid"`
	Diagnostics []Diagnostic    `json:"diagnostics"`
	CST         json.RawMessage `json:"cst,omitempty"`
	Tokens      json.RawMessage `json:"tokens,omitempty"`
	Error       string          `json:"error,omitempty"`
}

// ParseCST parses SQL into a lossless CST and diagnostics.
func (c *Client) ParseCST(req ParseCSTRequest) (*ParseCSTResponse, error) {
	var resp ParseCSTResponse
	if err := c.call("parse_cst", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// LintRequest runs built-in and declarative JSON/YAML custom lint rules.
type LintRequest struct {
	Dialect                    string            `json:"dialect"`
	SQL                        string            `json:"sql"`
	Catalog                    *Catalog          `json:"catalog,omitempty"`
	LintConfig                 json.RawMessage   `json:"lintConfig,omitempty"`
	LintConfigYAML             string            `json:"lintConfigYaml,omitempty"`
	CustomRules                []json.RawMessage `json:"customRules,omitempty"`
	CustomRulesRaw             string            `json:"custom_rules,omitempty"`
	DisabledRules              []string          `json:"disabledRules,omitempty"`
	IncludeCompilerDiagnostics *bool             `json:"includeCompilerDiagnostics,omitempty"`
}

// LintResponse is returned by Lint.
type LintResponse struct {
	Engine       string       `json:"engine,omitempty"`
	OK           bool         `json:"ok"`
	ABIVersion   uint32       `json:"abiVersion"`
	Dialect      string       `json:"dialect"`
	Diagnostics  []Diagnostic `json:"diagnostics"`
	ErrorCount   int          `json:"errorCount"`
	WarningCount int          `json:"warningCount"`
	InfoCount    int          `json:"infoCount"`
	HintCount    int          `json:"hintCount"`
	Blocked      bool         `json:"blocked"`
	Error        string       `json:"error,omitempty"`
}

// Lint runs the shared 52-dialect linter + declarative custom rules.
func (c *Client) Lint(req LintRequest) (*LintResponse, error) {
	var resp LintResponse
	if err := c.call("lint", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// FormatRequest formats SQL through the lossless CST formatter.
type FormatRequest struct {
	Dialect                     string `json:"dialect"`
	SQL                         string `json:"sql"`
	Preset                      string `json:"preset,omitempty"`
	Style                       string `json:"style,omitempty"`
	BlankLinesBetweenStatements *int   `json:"blankLinesBetweenStatements,omitempty"`
	RoutineMaxEmptyLines        *int   `json:"routineMaxEmptyLines,omitempty"`
	IndentWidth                 *int   `json:"indentWidth,omitempty"`
	KeywordCase                 string `json:"keywordCase,omitempty"`
	CommaPosition               string `json:"commaPosition,omitempty"`
	Cursor                      *int   `json:"cursor,omitempty"`
	Range                       *Range `json:"range,omitempty"`
}

// FormatResponse is returned by Format.
type FormatResponse struct {
	OK          bool         `json:"ok"`
	ABIVersion  uint32       `json:"abiVersion"`
	Dialect     string       `json:"dialect"`
	SQL         string       `json:"sql"`
	Diagnostics []Diagnostic `json:"diagnostics"`
	Error       string       `json:"error,omitempty"`
}

// Format formats SQL using quesail_sql_c.
func (c *Client) Format(req FormatRequest) (*FormatResponse, error) {
	var resp FormatResponse
	if err := c.call("format", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// CompleteRequest requests SQL completions at byte offset or 1-based line/column.
type CompleteRequest struct {
	Dialect string   `json:"dialect"`
	SQL     string   `json:"sql"`
	Offset  *int     `json:"offset,omitempty"`
	Line    int      `json:"line,omitempty"`
	Column  int      `json:"column,omitempty"`
	Catalog *Catalog `json:"catalog,omitempty"`
	Limit   int      `json:"limit,omitempty"`
}

// CompletionItem represents a completion suggestion.
type CompletionItem struct {
	Label      string `json:"label"`
	Kind       string `json:"kind"`
	Detail     string `json:"detail"`
	InsertText string `json:"insertText"`
	Priority   int    `json:"priority"`
}

// CompleteResponse is returned by Complete.
type CompleteResponse struct {
	OK          bool             `json:"ok"`
	ABIVersion  uint32           `json:"abiVersion"`
	Dialect     string           `json:"dialect"`
	Offset      int              `json:"offset"`
	ParsedScope bool             `json:"parsedScope"`
	Items       []CompletionItem `json:"items"`
	Error       string           `json:"error,omitempty"`
}

// Complete computes completion suggestions via quesail_sql_c.
func (c *Client) Complete(req CompleteRequest) (*CompleteResponse, error) {
	var resp CompleteResponse
	if err := c.call("complete", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// ConvertRequest converts SQL across any of the supported dialects.
type ConvertRequest struct {
	SourceDialect                 string   `json:"sourceDialect"`
	TargetDialect                 string   `json:"targetDialect"`
	SQL                           string   `json:"sql"`
	Mode                          string   `json:"mode,omitempty"`
	Portable                      bool     `json:"portable,omitempty"`
	EnableCanonicalFunctionMatrix *bool    `json:"enableCanonicalFunctionMatrix,omitempty"`
	Topological                   bool     `json:"topological,omitempty"`
	Catalog                       *Catalog `json:"catalog,omitempty"`
	AllowDdlTransactionChange     bool     `json:"allowDdlTransactionChange,omitempty"`
}

// ConvertResponse is returned by Convert.
type ConvertResponse struct {
	Engine               string          `json:"engine,omitempty"`
	OK                   bool            `json:"ok"`
	ABIVersion           uint32          `json:"abiVersion"`
	SourceDialect        string          `json:"sourceDialect"`
	TargetDialect        string          `json:"targetDialect"`
	SQL                  string          `json:"sql"`
	Portable             bool            `json:"portable,omitempty"`
	FidelityGrade        string          `json:"fidelityGrade,omitempty"`
	Fidelity             json.RawMessage `json:"fidelity,omitempty"`
	SemanticRisks        json.RawMessage `json:"semanticRisks,omitempty"`
	ManualReviewItems    json.RawMessage `json:"manualReviewItems,omitempty"`
	UsedIRPipeline       bool            `json:"usedIrPipeline,omitempty"`
	ObjectOrder          json.RawMessage `json:"objectOrder,omitempty"`
	EquivalentStatements int             `json:"equivalentStatements,omitempty"`
	DegradedStatements   int             `json:"degradedStatements,omitempty"`
	ManualStatements     int             `json:"manualStatements,omitempty"`
	TargetValidated      bool            `json:"targetValidated,omitempty"`
	Notes                []string        `json:"notes,omitempty"`
	Diagnostics          []Diagnostic    `json:"diagnostics"`
	Error                string          `json:"error,omitempty"`
}

// Convert translates SQL between dialects via quesail_sql_c.
func (c *Client) Convert(req ConvertRequest) (*ConvertResponse, error) {
	var resp ConvertResponse
	if err := c.call("convert", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// OptimizeRequest runs local query optimization (optionally calibrated from explainText).
type OptimizeRequest struct {
	Dialect     string   `json:"dialect"`
	SQL         string   `json:"sql"`
	Catalog     *Catalog `json:"catalog,omitempty"`
	ExplainText string   `json:"explainText,omitempty"`
}

// OptimizeResponse is returned by Optimize.
type OptimizeResponse struct {
	OK              bool            `json:"ok"`
	ABIVersion      uint32          `json:"abiVersion"`
	Dialect         string          `json:"dialect"`
	Cost            float64         `json:"cost"`
	CalibratedNodes int             `json:"calibratedNodes"`
	PlanSQL         string          `json:"planSql"`
	BestPlan        json.RawMessage `json:"bestPlan,omitempty"`
	Advice          json.RawMessage `json:"advice,omitempty"`
	Diagnostics     []Diagnostic    `json:"diagnostics"`
	Error           string          `json:"error,omitempty"`
}

// Optimize optimizes SQL using quesail_sql_c.
func (c *Client) Optimize(req OptimizeRequest) (*OptimizeResponse, error) {
	var resp OptimizeResponse
	if err := c.call("optimize", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// ExplainFeedbackRequest parses live EXPLAIN output and compares/calibrates against local plans.
type ExplainFeedbackRequest struct {
	Dialect     string   `json:"dialect"`
	SQL         string   `json:"sql,omitempty"`
	ExplainText string   `json:"explainText"`
	Catalog     *Catalog `json:"catalog,omitempty"`
}

// ExplainFeedbackResponse is returned by ExplainFeedback and ExplainCalibrate.
type ExplainFeedbackResponse struct {
	Engine            string          `json:"engine,omitempty"`
	OK                bool            `json:"ok"`
	ABIVersion        uint32          `json:"abiVersion"`
	Dialect           string          `json:"dialect"`
	Parsed            bool            `json:"parsed"`
	AnalyzeData       bool            `json:"analyzeData"`
	HasActualStats    bool            `json:"hasActualStats"`
	JoinFeedbackCount int             `json:"joinFeedbackCount"`
	BeforeCost        *float64        `json:"beforeCost,omitempty"`
	AfterCost         *float64        `json:"afterCost,omitempty"`
	BeforeTotalCost   *float64        `json:"beforeTotalCost,omitempty"`
	AfterTotalCost    *float64        `json:"afterTotalCost,omitempty"`
	CalibratedNodes   int             `json:"calibratedNodes"`
	Compatible        *bool           `json:"compatible,omitempty"`
	Summary           string          `json:"summary,omitempty"`
	Findings          json.RawMessage `json:"findings,omitempty"`
	Drifts            json.RawMessage `json:"drifts,omitempty"`
	BeforePlan        json.RawMessage `json:"beforePlan,omitempty"`
	AfterPlan         json.RawMessage `json:"afterPlan,omitempty"`
	Suggestions       []string        `json:"suggestions,omitempty"`
	CalibratedTables  json.RawMessage `json:"calibratedTables,omitempty"`
	Error             string          `json:"error,omitempty"`
}

// ExplainFeedback runs EXPLAIN deviation diagnosis & calibration via quesail_sql_c.
func (c *Client) ExplainFeedback(req ExplainFeedbackRequest) (*ExplainFeedbackResponse, error) {
	var resp ExplainFeedbackResponse
	if err := c.call("explain_feedback", req, &resp); err != nil {
		return nil, err
	}
	return &resp, nil
}

// ExplainCalibrate runs before-vs-after EXPLAIN calibration with graceful go_fallback.
func (c *Client) ExplainCalibrate(req ExplainFeedbackRequest) (*ExplainFeedbackResponse, error) {
	if strings.TrimSpace(req.Dialect) == "" {
		req.Dialect = "postgresql"
	}
	if c.Available() {
		resp, err := c.ExplainFeedback(req)
		if err != nil {
			return nil, err
		}
		resp.Engine = "quesail_sql_c"
		return resp, nil
	}
	zero := 0.0
	return &ExplainFeedbackResponse{
		Engine:          "go_fallback",
		OK:              true,
		Dialect:         req.Dialect,
		Parsed:          strings.TrimSpace(req.ExplainText) != "",
		AnalyzeData:     strings.Contains(strings.ToLower(req.ExplainText), "actual"),
		BeforeTotalCost: &zero,
		AfterTotalCost:  &zero,
		Drifts:          json.RawMessage("[]"),
		BeforePlan:      json.RawMessage("[]"),
		AfterPlan:       json.RawMessage("[]"),
		Suggestions:     []string{"原生 SQL 内核未加载，仅记录 EXPLAIN 文本；请部署 libquesail_sql_c 以启用完整代价校准。"},
		Summary:         "go_fallback: native sql kernel unavailable",
	}, nil
}

// ConvertWithFidelity converts SQL with full fidelity reporting and graceful go_fallback.
func (c *Client) ConvertWithFidelity(req ConvertRequest) (*ConvertResponse, error) {
	if req.Portable && strings.TrimSpace(req.Mode) == "" {
		req.Mode = "portable"
	}
	if c.Available() {
		resp, err := c.Convert(req)
		if err != nil {
			return nil, err
		}
		resp.Engine = "quesail_sql_c"
		return resp, nil
	}
	return &ConvertResponse{
		Engine:            "go_fallback",
		OK:                false,
		SourceDialect:     req.SourceDialect,
		TargetDialect:     req.TargetDialect,
		Portable:          req.Portable || strings.EqualFold(req.Mode, "portable"),
		FidelityGrade:     "D",
		SemanticRisks:     json.RawMessage("[]"),
		ManualReviewItems: json.RawMessage(`[{"statement":1,"category":"kernel","sourceConstruct":"native_kernel","detail":"native libquesail_sql_c unavailable"}]`),
		ObjectOrder:       json.RawMessage("[]"),
		Error:             ErrUnavailable.Error(),
	}, nil
}

// LintWithRulePack runs lint with an optional JSON/YAML rule pack string.
func (c *Client) LintWithRulePack(req LintRequest, rulePack string) (*LintResponse, error) {
	if strings.TrimSpace(req.Dialect) == "" {
		req.Dialect = "postgresql"
	}
	trimmed := strings.TrimSpace(rulePack)
	if trimmed != "" {
		if strings.HasPrefix(trimmed, "{") {
			req.LintConfig = json.RawMessage(trimmed)
		} else {
			req.LintConfigYAML = rulePack
		}
		req.CustomRulesRaw = rulePack
	}
	if c.Available() {
		resp, err := c.Lint(req)
		if err != nil {
			return nil, err
		}
		resp.Engine = "quesail_sql_c"
		return resp, nil
	}
	return &LintResponse{
		Engine:      "go_fallback",
		OK:          true,
		Dialect:     req.Dialect,
		Diagnostics: []Diagnostic{},
	}, nil
}

// ValidateRulePackRequest validates a custom JSON/YAML lint rule pack.
type ValidateRulePackRequest struct {
	RulePack string `json:"rulePack"`
}

// ValidatedRuleSummary describes one validated custom lint rule.
type ValidatedRuleSummary struct {
	ID        string   `json:"id"`
	Code      string   `json:"code"`
	Title     string   `json:"title"`
	MatchKind string   `json:"matchKind"`
	Severity  string   `json:"severity"`
	Enabled   bool     `json:"enabled"`
	Dialects  []string `json:"dialects,omitempty"`
}

// ValidateRulePackResponse is returned by ValidateRulePack.
type ValidateRulePackResponse struct {
	Engine                string                 `json:"engine,omitempty"`
	OK                    bool                   `json:"ok"`
	ABIVersion            uint32                 `json:"abiVersion,omitempty"`
	Valid                 bool                   `json:"valid"`
	Error                 string                 `json:"error,omitempty"`
	RuleCount             int                    `json:"ruleCount"`
	DisabledCount         int                    `json:"disabledCount,omitempty"`
	SeverityOverrideCount int                    `json:"severityOverrideCount,omitempty"`
	Rules                 []ValidatedRuleSummary `json:"rules"`
}

// ValidateRulePack validates a JSON/YAML custom lint rule pack via quesail_sql_c with go_fallback.
func (c *Client) ValidateRulePack(req ValidateRulePackRequest) (*ValidateRulePackResponse, error) {
	trimmed := strings.TrimSpace(req.RulePack)
	if trimmed == "" {
		return &ValidateRulePackResponse{
			Engine: "go_fallback",
			OK:     true,
			Valid:  false,
			Error:  "rule pack content is empty",
			Rules:  []ValidatedRuleSummary{},
		}, nil
	}
	if c.Available() {
		var resp ValidateRulePackResponse
		if err := c.call("validate_rule_pack", req, &resp); err != nil {
			return nil, err
		}
		resp.Engine = "quesail_sql_c"
		return &resp, nil
	}
	// Lightweight pure-Go structural validation fallback.
	if strings.HasPrefix(trimmed, "{") {
		var obj map[string]any
		if err := json.Unmarshal([]byte(trimmed), &obj); err != nil {
			return &ValidateRulePackResponse{
				Engine: "go_fallback",
				OK:     true,
				Valid:  false,
				Error:  "invalid JSON rule pack: " + err.Error(),
				Rules:  []ValidatedRuleSummary{},
			}, nil
		}
		count := 0
		if rawRules, ok := obj["customRules"].([]any); ok {
			count = len(rawRules)
		} else if rawRules, ok := obj["rules"].([]any); ok {
			count = len(rawRules)
		}
		return &ValidateRulePackResponse{
			Engine:    "go_fallback",
			OK:        true,
			Valid:     true,
			RuleCount: count,
			Rules:     []ValidatedRuleSummary{},
		}, nil
	}
	if !strings.Contains(trimmed, ":") {
		return &ValidateRulePackResponse{
			Engine: "go_fallback",
			OK:     true,
			Valid:  false,
			Error:  "invalid YAML rule pack: missing key-value entries",
			Rules:  []ValidatedRuleSummary{},
		}, nil
	}
	count := strings.Count(trimmed, "\n  - ") + strings.Count(trimmed, "\n- ")
	if strings.HasPrefix(trimmed, "- ") {
		count++
	}
	return &ValidateRulePackResponse{
		Engine:    "go_fallback",
		OK:        true,
		Valid:     true,
		RuleCount: count,
		Rules:     []ValidatedRuleSummary{},
	}, nil
}

// RefactorRequest discovers or plans a SQL refactoring via quesail_sql_c.
type RefactorRequest struct {
	Dialect    string   `json:"dialect"`
	SQL        string   `json:"sql"`
	Action     string   `json:"action,omitempty"`
	Kind       string   `json:"kind,omitempty"`
	URI        string   `json:"uri,omitempty"`
	SchemaName string   `json:"schemaName,omitempty"`
	ObjectName string   `json:"objectName,omitempty"`
	ColumnName string   `json:"columnName,omitempty"`
	NewName    string   `json:"newName,omitempty"`
	Selection  *Range   `json:"selection,omitempty"`
	Catalog    *Catalog `json:"catalog,omitempty"`
}

// RefactorConflict describes a safety warning or blocking conflict for a refactoring plan.
type RefactorConflict struct {
	Severity string `json:"severity"`
	Code     string `json:"code"`
	Message  string `json:"message"`
	Begin    int    `json:"begin"`
	End      int    `json:"end"`
	URI      string `json:"uri,omitempty"`
}

// RefactorFileEdit describes edits to a single SQL buffer/file.
type RefactorFileEdit struct {
	URI           string     `json:"uri"`
	PreviewBefore string     `json:"previewBefore"`
	PreviewAfter  string     `json:"previewAfter"`
	Edits         []TextEdit `json:"edits"`
}

// RefactorPlan describes a single discovered or planned refactoring.
type RefactorPlan struct {
	ID            string             `json:"id"`
	Kind          string             `json:"kind"`
	Title         string             `json:"title"`
	Applicable    bool               `json:"applicable"`
	SafeToApply   bool               `json:"safeToApply"`
	Conflicts     []RefactorConflict `json:"conflicts"`
	FileEdits     []RefactorFileEdit `json:"fileEdits"`
	DDLStatements []string           `json:"ddlStatements,omitempty"`
}

// RefactorResponse is returned by Refactor.
type RefactorResponse struct {
	Engine     string         `json:"engine,omitempty"`
	OK         bool           `json:"ok"`
	ABIVersion uint32         `json:"abiVersion,omitempty"`
	Dialect    string         `json:"dialect"`
	Action     string         `json:"action,omitempty"`
	Plans      []RefactorPlan `json:"plans"`
	Error      string         `json:"error,omitempty"`
}

// Refactor discovers or plans query refactorings via quesail_sql_c with go_fallback.
func (c *Client) Refactor(req RefactorRequest) (*RefactorResponse, error) {
	if strings.TrimSpace(req.Dialect) == "" {
		req.Dialect = "postgresql"
	}
	if strings.TrimSpace(req.Action) == "" {
		if strings.TrimSpace(req.Kind) != "" && !strings.EqualFold(req.Kind, "discover") {
			req.Action = "plan"
		} else {
			req.Action = "discover"
		}
	}
	if c.Available() {
		var resp RefactorResponse
		if err := c.call("refactor", req, &resp); err != nil {
			return nil, err
		}
		resp.Engine = "quesail_sql_c"
		return &resp, nil
	}
	return &RefactorResponse{
		Engine:  "go_fallback",
		OK:      true,
		Dialect: req.Dialect,
		Action:  req.Action,
		Plans:   []RefactorPlan{},
		Error:   "native sql kernel unavailable; refactoring requires libquesail_sql_c",
	}, nil
}
