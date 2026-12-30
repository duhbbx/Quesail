package sqlkernel

// WorkloadQueryInput describes one weighted SQL query in a workload.
type WorkloadQueryInput struct {
	SQL    string  `json:"sql"`
	Weight float64 `json:"weight,omitempty"`
}

// ExistingIndexInput describes an existing index for redundancy detection.
type ExistingIndexInput struct {
	IndexName      string   `json:"indexName"`
	TableName      string   `json:"tableName"`
	KeyColumns     []string `json:"keyColumns"`
	IncludeColumns []string `json:"includeColumns,omitempty"`
}

// WorkloadIndexPlanRequest asks the solver for consolidated index DDL and redundant indexes.
type WorkloadIndexPlanRequest struct {
	Dialect                  string               `json:"dialect"`
	OverlayScript            string               `json:"overlayScript,omitempty"`
	Catalog                  *V16Catalog          `json:"catalog,omitempty"`
	Queries                  []WorkloadQueryInput `json:"queries"`
	ExistingIndexes          []ExistingIndexInput `json:"existingIndexes,omitempty"`
	WriteAmplificationWeight float64              `json:"writeAmplificationWeight,omitempty"`
	WriteQueryFraction       float64              `json:"writeQueryFraction,omitempty"`
	MaxIndexes               int                  `json:"maxIndexes,omitempty"`
}

// IndexRecommendation describes one consolidated covering index candidate.
type IndexRecommendation struct {
	TableName        string   `json:"tableName"`
	KeyColumns       []string `json:"keyColumns"`
	IncludeColumns   []string `json:"includeColumns"`
	Covering         bool     `json:"covering"`
	CreateIndexSQL   string   `json:"createIndexSql"`
	EstimatedBenefit float64  `json:"estimatedBenefit"`
	BenefitRatio     float64  `json:"benefitRatio"`
	Rationale        string   `json:"rationale"`
}

// RedundantIndexFinding reports an existing index covered by PK/prefix/duplicate.
type RedundantIndexFinding struct {
	IndexName      string `json:"indexName"`
	TableName      string `json:"tableName"`
	CoveredByIndex string `json:"coveredByIndex"`
	Reason         string `json:"reason"`
}

// WorkloadIndexPlanResponse returns joint index solver results.
type WorkloadIndexPlanResponse struct {
	OK                          bool                    `json:"ok"`
	ABIVersion                  uint32                  `json:"abiVersion"`
	ConsolidatedRecommendations []IndexRecommendation   `json:"consolidatedRecommendations"`
	RedundantExistingIndexes    []RedundantIndexFinding `json:"redundantExistingIndexes"`
	NetWorkloadGain             float64                 `json:"netWorkloadGain"`
	EstimatedWritePenalty       float64                 `json:"estimatedWritePenalty"`
	QueriesImproved             int                     `json:"queriesImproved"`
	TotalQueries                int                     `json:"totalQueries"`
	Error                       string                  `json:"error,omitempty"`
}

// CheckConstraintInput describes a table column CHECK constraint for SQO.
type CheckConstraintInput struct {
	TableName      string   `json:"tableName"`
	ColumnName     string   `json:"columnName"`
	MinInclusive   *int64   `json:"minInclusive,omitempty"`
	MaxInclusive   *int64   `json:"maxInclusive,omitempty"`
	AllowedStrings []string `json:"allowedStrings,omitempty"`
}

// SemanticOptimizeRequest runs constraint-driven Semantic Query Optimization.
type SemanticOptimizeRequest struct {
	Dialect          string                 `json:"dialect"`
	SQL              string                 `json:"sql"`
	OverlayScript    string                 `json:"overlayScript,omitempty"`
	Catalog          *V16Catalog            `json:"catalog,omitempty"`
	CheckConstraints []CheckConstraintInput `json:"checkConstraints,omitempty"`
}

// SemanticOptTransformation describes one applied SQO rule.
type SemanticOptTransformation struct {
	Kind             string `json:"kind"`
	RuleName         string `json:"ruleName"`
	Explanation      string `json:"explanation"`
	RewrittenSQLHint string `json:"rewrittenSqlHint"`
}

// SemanticOptimizeResponse returns SQO transformations and optimized SQL.
type SemanticOptimizeResponse struct {
	OK              bool                        `json:"ok"`
	ABIVersion      uint32                      `json:"abiVersion"`
	PlanChanged     bool                        `json:"planChanged"`
	OptimizedSQL    string                      `json:"optimizedSql"`
	Transformations []SemanticOptTransformation `json:"transformations"`
	Error           string                      `json:"error,omitempty"`
}

// MultiDialectExtractRequest extracts lowest-cost SQL across multiple dialects.
type MultiDialectExtractRequest struct {
	Dialect       string      `json:"dialect"`
	SQL           string      `json:"sql"`
	OverlayScript string      `json:"overlayScript,omitempty"`
	Catalog       *V16Catalog `json:"catalog,omitempty"`
	Targets       []string    `json:"targets,omitempty"`
}

// MultiDialectTargetPlan holds the optimal plan for one target dialect.
type MultiDialectTargetPlan struct {
	Dialect           string   `json:"dialect"`
	BestCost          float64  `json:"bestCost"`
	EClassesExplored  int      `json:"eClassesExplored"`
	SelectedNodes     int      `json:"selectedNodes"`
	SQL               string   `json:"sql"`
	IdiomNotes        []string `json:"idiomNotes"`
	UsedColoredEGraph bool     `json:"usedColoredEGraph"`
}

// MultiDialectExtractResponse returns Colored E-Graph extraction results.
type MultiDialectExtractResponse struct {
	OK                bool                     `json:"ok"`
	ABIVersion        uint32                   `json:"abiVersion"`
	SharedBaseClasses int                      `json:"sharedBaseClasses"`
	TotalColoredNodes int                      `json:"totalColoredNodes"`
	Targets           []MultiDialectTargetPlan `json:"targets"`
	Error             string                   `json:"error,omitempty"`
}

// ProceduralDeepLowerRequest runs RVSDG deep lowering across procedural dialects.
type ProceduralDeepLowerRequest struct {
	SourceDialect string `json:"sourceDialect"`
	TargetDialect string `json:"targetDialect"`
	SQL           string `json:"sql"`
}

// ProceduralLoweringNote describes one lowered enterprise feature.
type ProceduralLoweringNote struct {
	Feature                  string `json:"feature"`
	Code                     string `json:"code"`
	Summary                  string `json:"summary"`
	RequiresRuntimeExtension bool   `json:"requiresRuntimeExtension"`
}

// ProceduralStateAudit reports one RVSDG control/state audit entry.
type ProceduralStateAudit struct {
	Code      string `json:"code"`
	Message   string `json:"message"`
	Line      int    `json:"line"`
	IsWarning bool   `json:"isWarning"`
}

// ProceduralDeepLowerResponse returns lowered SQL and migration notes.
type ProceduralDeepLowerResponse struct {
	OK                  bool                     `json:"ok"`
	ABIVersion          uint32                   `json:"abiVersion"`
	LoweredSQL          string                   `json:"loweredSql"`
	HandledAutonomousTx bool                     `json:"handledAutonomousTx"`
	HandledRowtypeBulk  bool                     `json:"handledRowtypeOrBulk"`
	HandledPackageState bool                     `json:"handledPackageState"`
	MappedErrorCodes    bool                     `json:"mappedErrorCodes"`
	Notes               []ProceduralLoweringNote `json:"notes"`
	Audits              []ProceduralStateAudit   `json:"audits"`
	Error               string                   `json:"error,omitempty"`
}

// DiffTestSynthRequest synthesizes dual-dialect differential verification scripts.
type DiffTestSynthRequest struct {
	SourceDialect string      `json:"sourceDialect"`
	TargetDialect string      `json:"targetDialect"`
	SourceSQL     string      `json:"sourceSql"`
	TargetSQL     string      `json:"targetSql"`
	OverlayScript string      `json:"overlayScript,omitempty"`
	Catalog       *V16Catalog `json:"catalog,omitempty"`
}

// DifferentialHazard describes one semantic divergence hazard between dialects.
type DifferentialHazard struct {
	Code           string `json:"code"`
	Category       string `json:"category"`
	Description    string `json:"description"`
	ProbeValueHint string `json:"probeValueHint"`
}

// DiffTestSynthResponse returns dual-dialect seed DDLs, adversarial INSERTs, and hazards.
type DiffTestSynthResponse struct {
	OK                    bool                 `json:"ok"`
	ABIVersion            uint32               `json:"abiVersion"`
	SourceSQL             string               `json:"sourceSql"`
	TargetSQL             string               `json:"targetSql"`
	SeedDDLSource         []string             `json:"seedDdlSource"`
	SeedDDLTarget         []string             `json:"seedDdlTarget"`
	SeedInserts           []string             `json:"seedInserts"`
	Hazards               []DifferentialHazard `json:"hazards"`
	VerificationChecklist string               `json:"verificationChecklist"`
	Error                 string               `json:"error,omitempty"`
}

func (c *Client) WorkloadIndexPlan(req WorkloadIndexPlanRequest) (WorkloadIndexPlanResponse, error) {
	var resp WorkloadIndexPlanResponse
	err := c.call("workload_index_plan", req, &resp)
	return resp, err
}

func (c *Client) SemanticOptimize(req SemanticOptimizeRequest) (SemanticOptimizeResponse, error) {
	var resp SemanticOptimizeResponse
	err := c.call("semantic_optimize", req, &resp)
	return resp, err
}

func (c *Client) MultiDialectExtract(req MultiDialectExtractRequest) (MultiDialectExtractResponse, error) {
	var resp MultiDialectExtractResponse
	err := c.call("multi_dialect_extract", req, &resp)
	return resp, err
}

func (c *Client) ProceduralDeepLower(req ProceduralDeepLowerRequest) (ProceduralDeepLowerResponse, error) {
	var resp ProceduralDeepLowerResponse
	err := c.call("procedural_deep_lower", req, &resp)
	return resp, err
}

func (c *Client) DiffTestSynth(req DiffTestSynthRequest) (DiffTestSynthResponse, error) {
	var resp DiffTestSynthResponse
	err := c.call("diff_test_synth", req, &resp)
	return resp, err
}

// MigrationViewDependency describes an existing view whose definition is checked against DDL changes.
type MigrationViewDependency struct {
	ViewName      string `json:"viewName"`
	DefinitionSQL string `json:"definitionSql"`
}

// MigrationSafetyRequest runs multi-step DDL migration safety proving over OverlayCatalog.
type MigrationSafetyRequest struct {
	Dialect          string                    `json:"dialect"`
	SQL              string                    `json:"sql"`
	OverlayScript    string                    `json:"overlayScript,omitempty"`
	Catalog          *V16Catalog               `json:"catalog,omitempty"`
	ExistingViews    []MigrationViewDependency `json:"existingViews,omitempty"`
	EngineVersion    string                    `json:"engineVersion,omitempty"`
	RequireOnlineDDL *bool                     `json:"requireOnlineDdl,omitempty"`
}

// MigrationSafetyHazard describes one detected zero-downtime or destructive migration risk.
type MigrationSafetyHazard struct {
	Code            string `json:"code"`
	Severity        string `json:"severity"`
	StatementIndex  int    `json:"statementIndex"`
	ObjectName      string `json:"objectName"`
	Message         string `json:"message"`
	RemediationHint string `json:"remediationHint"`
}

// MigrationSafetyResponse returns safety verdict, hazards, down migration SQL, and round-trip proof.
type MigrationSafetyResponse struct {
	OK                      bool                    `json:"ok"`
	ABIVersion              uint32                  `json:"abiVersion"`
	ZeroDowntimeSafe        bool                    `json:"zeroDowntimeSafe"`
	Reversible              bool                    `json:"reversible"`
	RoundTripEquivalent     bool                    `json:"roundTripEquivalent"`
	StatementsAnalyzed      int                     `json:"statementsAnalyzed"`
	Hazards                 []MigrationSafetyHazard `json:"hazards"`
	DownMigrationStatements []string                `json:"downMigrationStatements"`
	IrreversibleReasons     []string                `json:"irreversibleReasons"`
	RoundTripDiffs          []string                `json:"roundTripDiffs"`
	Error                   string                  `json:"error,omitempty"`
}

func (c *Client) ProveMigrationSafety(req MigrationSafetyRequest) (MigrationSafetyResponse, error) {
	var resp MigrationSafetyResponse
	err := c.call("prove_migration_safety", req, &resp)
	return resp, err
}
