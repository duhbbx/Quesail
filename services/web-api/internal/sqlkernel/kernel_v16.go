package sqlkernel

// V16CatalogForeignKey describes a foreign key edge in an in-memory catalog.
type V16CatalogForeignKey struct {
	Name       string   `json:"name,omitempty"`
	Columns    []string `json:"columns"`
	RefTable   string   `json:"refTable"`
	RefColumns []string `json:"refColumns"`
}

// V16CatalogColumn describes a column with optional nullability.
type V16CatalogColumn struct {
	Name     string `json:"name"`
	Type     string `json:"type,omitempty"`
	Nullable *bool  `json:"nullable,omitempty"`
}

// V16CatalogTable extends CatalogTable with primary/foreign keys for v16 ops.
type V16CatalogTable struct {
	Database    string                 `json:"database,omitempty"`
	Schema      string                 `json:"schema,omitempty"`
	Name        string                 `json:"name"`
	Columns     []V16CatalogColumn     `json:"columns,omitempty"`
	PrimaryKey  []string               `json:"primaryKey,omitempty"`
	ForeignKeys []V16CatalogForeignKey `json:"foreignKeys,omitempty"`
}

// V16Catalog is a schema snapshot carrying PK/FK metadata for v16 operations.
type V16Catalog struct {
	Tables []V16CatalogTable `json:"tables"`
}

// EngineVersion selects version-sensitive DDL lint checks.
type EngineVersion struct {
	Major int `json:"major"`
	Minor int `json:"minor"`
	Patch int `json:"patch"`
}

// ValidateAIRequest validates candidate AI-generated SQL against a schema/overlay.
type ValidateAIRequest struct {
	Dialect       string      `json:"dialect"`
	SQL           string      `json:"sql"`
	OverlayScript string      `json:"overlayScript,omitempty"`
	Catalog       *V16Catalog `json:"catalog,omitempty"`
}

// AiValidationIssue describes a hallucinated object or syntax mismatch.
type AiValidationIssue struct {
	Kind                 string `json:"kind"`
	Identifier           string `json:"identifier"`
	SuggestedReplacement string `json:"suggestedReplacement"`
	Message              string `json:"message"`
	Begin                int    `json:"begin"`
	End                  int    `json:"end"`
}

// ValidateAIResponse returns validation and auto-repair results.
type ValidateAIResponse struct {
	OK           bool                `json:"ok"`
	ABIVersion   uint32              `json:"abiVersion"`
	Valid        bool                `json:"valid"`
	AutoRepaired bool                `json:"autoRepaired"`
	OriginalSQL  string              `json:"originalSql"`
	RepairedSQL  string              `json:"repairedSql"`
	Issues       []AiValidationIssue `json:"issues"`
	Error        string              `json:"error,omitempty"`
}

// CheckEquivalenceRequest compares two SQL queries using U-Semiring + counterexample synthesis.
type CheckEquivalenceRequest struct {
	Dialect string      `json:"dialect"`
	LHSSQL  string      `json:"lhsSql"`
	RHSSQL  string      `json:"rhsSql"`
	Catalog *V16Catalog `json:"catalog,omitempty"`
}

// CounterexampleTable holds minimal concrete witness rows for one table.
type CounterexampleTable struct {
	TableName string   `json:"tableName"`
	Columns   []string `json:"columns"`
	Rows      [][]any  `json:"rows"`
}

// CounterexampleWitness proves query non-equivalence with concrete rows.
type CounterexampleWitness struct {
	Found         bool                  `json:"found"`
	Category      string                `json:"category"`
	Explanation   string                `json:"explanation"`
	InputTables   []CounterexampleTable `json:"inputTables"`
	LHSOutputRows []string              `json:"lhsOutputRows"`
	RHSOutputRows []string              `json:"rhsOutputRows"`
}

// CheckEquivalenceResponse returns proof verdict and optional counterexample.
type CheckEquivalenceResponse struct {
	OK               bool                  `json:"ok"`
	ABIVersion       uint32                `json:"abiVersion"`
	Status           string                `json:"status"`
	ProofSummary     string                `json:"proofSummary"`
	DivergenceReason string                `json:"divergenceReason"`
	Counterexample   CounterexampleWitness `json:"counterexample"`
	Error            string                `json:"error,omitempty"`
}

// DeepLintRequest runs v16 deep semantic lint plus optional Ast-Grep Pattern DSL.
type DeepLintRequest struct {
	Dialect       string         `json:"dialect"`
	SQL           string         `json:"sql"`
	PatternDSL    string         `json:"patternDsl,omitempty"`
	EngineVersion *EngineVersion `json:"engineVersion,omitempty"`
	Catalog       *V16Catalog    `json:"catalog,omitempty"`
}

// DeepLintResponse returns diagnostics with Quick Fixes.
type DeepLintResponse struct {
	OK          bool         `json:"ok"`
	ABIVersion  uint32       `json:"abiVersion"`
	Diagnostics []Diagnostic `json:"diagnostics"`
	Error       string       `json:"error,omitempty"`
}

// InferFormatStyleRequest infers a FormatStyle JSON config from SQL samples.
type InferFormatStyleRequest struct {
	Dialect string   `json:"dialect"`
	Samples []string `json:"samples"`
}

// InferFormatStyleStats summarizes style inference token counts.
type InferFormatStyleStats struct {
	SamplesAnalyzed int `json:"samplesAnalyzed"`
	UpperKeywords   int `json:"upperKeywords"`
	LowerKeywords   int `json:"lowerKeywords"`
	LeadingCommas   int `json:"leadingCommas"`
	TrailingCommas  int `json:"trailingCommas"`
}

// InferFormatStyleResponse returns inferred JSON format style and confidence.
type InferFormatStyleResponse struct {
	OK         bool                  `json:"ok"`
	ABIVersion uint32                `json:"abiVersion"`
	Confidence float64               `json:"confidence"`
	StyleJSON  string                `json:"styleJson"`
	Stats      InferFormatStyleStats `json:"stats"`
	Error      string                `json:"error,omitempty"`
}

// FkJoinSuggestionsRequest asks for BFS multi-hop FK JOIN suggestions.
type FkJoinSuggestionsRequest struct {
	Dialect string      `json:"dialect"`
	SQL     string      `json:"sql"`
	MaxHops int         `json:"maxHops,omitempty"`
	Catalog *V16Catalog `json:"catalog,omitempty"`
}

// FkJoinSuggestion describes one multi-hop FK JOIN snippet.
type FkJoinSuggestion struct {
	TargetTable   string  `json:"targetTable"`
	HopCount      int     `json:"hopCount"`
	JoinClauseSQL string  `json:"joinClauseSql"`
	Score         float64 `json:"score"`
}

// FkJoinSuggestionsResponse returns ranked FK JOIN suggestions.
type FkJoinSuggestionsResponse struct {
	OK          bool               `json:"ok"`
	ABIVersion  uint32             `json:"abiVersion"`
	Suggestions []FkJoinSuggestion `json:"suggestions"`
	Error       string             `json:"error,omitempty"`
}

// ByteRange selects a UTF-8 byte interval.
type ByteRange struct {
	Begin int `json:"begin"`
	End   int `json:"end"`
}

// DirtyFormatRequest formats only statements intersecting DirtyRanges.
type DirtyFormatRequest struct {
	Dialect     string      `json:"dialect"`
	SQL         string      `json:"sql"`
	DirtyRanges []ByteRange `json:"dirtyRanges"`
}

// DirtyFormatResponse returns selectively formatted SQL.
type DirtyFormatResponse struct {
	OK                      bool   `json:"ok"`
	ABIVersion              uint32 `json:"abiVersion"`
	SQL                     string `json:"sql"`
	FormattedStatementCount int    `json:"formattedStatementCount"`
	UntouchedStatementCount int    `json:"untouchedStatementCount"`
	DirtyStatementIndices   []int  `json:"dirtyStatementIndices"`
	Error                   string `json:"error,omitempty"`
}

func (c *Client) ValidateAiSQL(req ValidateAIRequest) (ValidateAIResponse, error) {
	var resp ValidateAIResponse
	err := c.call("validate_ai_sql", req, &resp)
	return resp, err
}

func (c *Client) CheckEquivalence(req CheckEquivalenceRequest) (CheckEquivalenceResponse, error) {
	var resp CheckEquivalenceResponse
	err := c.call("check_equivalence", req, &resp)
	return resp, err
}

func (c *Client) DeepLint(req DeepLintRequest) (DeepLintResponse, error) {
	var resp DeepLintResponse
	err := c.call("deep_lint", req, &resp)
	return resp, err
}

func (c *Client) InferFormatStyle(req InferFormatStyleRequest) (InferFormatStyleResponse, error) {
	var resp InferFormatStyleResponse
	err := c.call("infer_format_style", req, &resp)
	return resp, err
}

func (c *Client) FkJoinSuggestions(req FkJoinSuggestionsRequest) (FkJoinSuggestionsResponse, error) {
	var resp FkJoinSuggestionsResponse
	err := c.call("fk_join_suggestions", req, &resp)
	return resp, err
}

func (c *Client) DirtyFormat(req DirtyFormatRequest) (DirtyFormatResponse, error) {
	var resp DirtyFormatResponse
	err := c.call("dirty_format", req, &resp)
	return resp, err
}
