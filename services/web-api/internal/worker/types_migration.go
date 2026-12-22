package worker

import "context"

// MigrationClient defines RPC operations for SQL batch assessment and 7-stage heterogeneous migration.
type MigrationClient interface {
	SQLBatchAssess(ctx context.Context, p SQLBatchAssessParams) (SQLBatchAssessResult, error)
	MigrationSchemas(ctx context.Context, p MigrationSchemasParams) (MigrationSchemasResult, error)
	MigrationAssess(ctx context.Context, p MigrationAssessParams) (MigrationAssessResult, error)
	MigrationPlan(ctx context.Context, p MigrationPlanParams) (MigrationPlanResult, error)
	MigrationExecute(ctx context.Context, p MigrationExecuteParams) (MigrationExecuteResult, error)
}

type SQLBatchItemInput struct {
	FileName string `json:"fileName"`
	SQL      string `json:"sql"`
}

type SQLBatchAssessParams struct {
	SourceDriver          string              `json:"sourceDriver"`
	TargetDriver          string              `json:"targetDriver"`
	Mode                  string              `json:"mode,omitempty"`
	EnableCanonicalMatrix bool                `json:"enableCanonicalMatrix"`
	TopologicalSchema     bool                `json:"topologicalSchema"`
	SourceQualifier       string              `json:"sourceQualifier,omitempty"`
	TargetQualifier       string              `json:"targetQualifier,omitempty"`
	Items                 []SQLBatchItemInput `json:"items"`
}

type SQLBatchFidelityCounts struct {
	Exact        int `json:"exact"`
	Equivalent   int `json:"equivalent"`
	Approximate  int `json:"approximate"`
	ManualReview int `json:"manualReview"`
	Unsupported  int `json:"unsupported"`
}

type SQLBatchCategoryBreakdown struct {
	Category string `json:"category"`
	Count    int    `json:"count"`
	Level    string `json:"level"`
}

type SQLBatchFidelityEntry struct {
	Level           string `json:"level"`
	Category        string `json:"category"`
	SourceConstruct string `json:"sourceConstruct"`
	TargetConstruct string `json:"targetConstruct"`
	Detail          string `json:"detail"`
}

type MigrationDiffLine struct {
	SourceLine int    `json:"sourceLine"`
	TargetLine int    `json:"targetLine"`
	Kind       string `json:"kind"`
	SourceText string `json:"sourceText"`
	TargetText string `json:"targetText"`
}

type SQLBatchItemResult struct {
	Index           int                     `json:"index"`
	FileName        string                  `json:"fileName"`
	Statement       int                     `json:"statement"`
	Tier            string                  `json:"tier"`
	Disposition     string                  `json:"disposition"`
	FidelityLevel   string                  `json:"fidelityLevel"`
	SourceSQL       string                  `json:"sourceSql"`
	TargetSQL       string                  `json:"targetSql"`
	Changes         []ConversionChange      `json:"changes"`
	FidelityEntries []SQLBatchFidelityEntry `json:"fidelityEntries"`
	Diagnostics     []SQLDiagnostic         `json:"diagnostics"`
	DiffLines       []MigrationDiffLine     `json:"diffLines"`
}

type SQLBatchTopologicalStage struct {
	Stage              string          `json:"stage"`
	ObjectName         string          `json:"objectName"`
	SourceSQL          string          `json:"sourceSql"`
	TargetSQL          string          `json:"targetSql"`
	DeferredForeignKey bool            `json:"deferredForeignKey"`
	FidelityLevel      string          `json:"fidelityLevel"`
	Diagnostics        []SQLDiagnostic `json:"diagnostics"`
}

type SQLBatchTopologicalResult struct {
	OK                        bool                       `json:"ok"`
	TargetValidated           bool                       `json:"targetValidated"`
	CyclicForeignKeysDeferred bool                       `json:"cyclicForeignKeysDeferred"`
	CombinedSQL               string                     `json:"combinedSql"`
	Stages                    []SQLBatchTopologicalStage `json:"stages"`
	Diagnostics               []SQLDiagnostic            `json:"diagnostics"`
}

type SQLBatchAssessResult struct {
	SourceDialect      string                      `json:"sourceDialect"`
	TargetDialect      string                      `json:"targetDialect"`
	Mode               string                      `json:"mode"`
	TotalFiles         int                         `json:"totalFiles"`
	TotalStatements    int                         `json:"totalStatements"`
	DirectRunCount     int                         `json:"directRunCount"`
	AutoRewrittenCount int                         `json:"autoRewrittenCount"`
	ManualReviewCount  int                         `json:"manualReviewCount"`
	CompatibilityScore float64                     `json:"compatibilityScore"`
	OverallFidelity    string                      `json:"overallFidelity"`
	FidelityCounts     SQLBatchFidelityCounts      `json:"fidelityCounts"`
	CategoryBreakdown  []SQLBatchCategoryBreakdown `json:"categoryBreakdown"`
	CombinedTargetSQL  string                      `json:"combinedTargetSql"`
	ElapsedMs          int64                       `json:"elapsedMs"`
	Items              []SQLBatchItemResult        `json:"items"`
	Topological        *SQLBatchTopologicalResult  `json:"topological,omitempty"`
}

type MigrationSchemasParams struct {
	Profile  Profile `json:"profile"`
	Database string  `json:"database,omitempty"`
}

type MigrationSchemaSummary struct {
	Name           string `json:"name"`
	ObjectCount    int    `json:"objectCount"`
	TableCount     int    `json:"tableCount"`
	EstimatedBytes int64  `json:"estimatedBytes"`
	Exists         bool   `json:"exists"`
}

type MigrationSchemasResult struct {
	Schemas []MigrationSchemaSummary `json:"schemas"`
}

type MigrationAssessParams struct {
	SourceProfile          Profile  `json:"sourceProfile"`
	TargetProfile          Profile  `json:"targetProfile"`
	SourceDatabase         string   `json:"sourceDatabase,omitempty"`
	TargetDatabase         string   `json:"targetDatabase,omitempty"`
	SourceSchemas          []string `json:"sourceSchemas"`
	TargetSchema           string   `json:"targetSchema"`
	IndexOverheadFactor    float64  `json:"indexOverheadFactor,omitempty"`
	AutoCreateTargetSchema bool     `json:"autoCreateTargetSchema"`
	CaseSensitive          bool     `json:"caseSensitive"`
}

type MigrationLargestTable struct {
	Schema        string `json:"schema"`
	Name          string `json:"name"`
	RowCount      int64  `json:"rowCount"`
	SizeBytes     int64  `json:"sizeBytes"`
	HasPrimaryKey bool   `json:"hasPrimaryKey"`
	HasLob        bool   `json:"hasLob"`
	IsPartitioned bool   `json:"isPartitioned"`
	HasTrigger    bool   `json:"hasTrigger"`
}

type MigrationCircularFk struct {
	Tables []string `json:"tables"`
	Detail string   `json:"detail"`
}

type MigrationCompatibilityRisk struct {
	Schema              string `json:"schema"`
	ObjectName          string `json:"objectName"`
	Kind                string `json:"kind"`
	KindLabel           string `json:"kindLabel"`
	RiskCategory        string `json:"riskCategory"`
	Detail              string `json:"detail"`
	RecommendedHandling string `json:"recommendedHandling"`
}

type MigrationSourcePortrait struct {
	DatabaseKind           string                       `json:"databaseKind"`
	Version                string                       `json:"version"`
	Charset                string                       `json:"charset"`
	Collation              string                       `json:"collation"`
	ObjectCounts           map[string]int               `json:"objectCounts"`
	TotalEstimatedBytes    int64                        `json:"totalEstimatedBytes"`
	TotalEstimatedRows     int64                        `json:"totalEstimatedRows"`
	TopLargestTables       []MigrationLargestTable      `json:"topLargestTables"`
	LobTableCount          int                          `json:"lobTableCount"`
	PartitionedTableCount  int                          `json:"partitionedTableCount"`
	NoPrimaryKeyTableCount int                          `json:"noPrimaryKeyTableCount"`
	TriggeredTableCount    int                          `json:"triggeredTableCount"`
	CircularFkTables       []MigrationCircularFk        `json:"circularFkTables"`
	CompatibilityRisks     []MigrationCompatibilityRisk `json:"compatibilityRisks"`
	Warnings               []string                     `json:"warnings"`
}

type MigrationTargetPortrait struct {
	DatabaseKind           string `json:"databaseKind"`
	Version                string `json:"version"`
	SchemaName             string `json:"schemaName"`
	Exists                 bool   `json:"exists"`
	ExistingObjectCount    int    `json:"existingObjectCount"`
	Charset                string `json:"charset"`
	Collation              string `json:"collation"`
	AvailableBytes         int64  `json:"availableBytes"`
	EstimatedRequiredBytes int64  `json:"estimatedRequiredBytes"`
	SpaceStatus            string `json:"spaceStatus"`
	Detail                 string `json:"detail"`
}

type MigrationStrategy struct {
	TargetInitRecommendations []string `json:"targetInitRecommendations"`
	RecommendedOrder          []string `json:"recommendedOrder"`
	TotalObjects              int      `json:"totalObjects"`
	TotalEstimatedBytes       int64    `json:"totalEstimatedBytes"`
	EstimatedMinSeconds       int64    `json:"estimatedMinSeconds"`
	EstimatedMaxSeconds       int64    `json:"estimatedMaxSeconds"`
}

type MigrationPreCheckItem struct {
	ID               string `json:"id"`
	Category         string `json:"category"`
	Title            string `json:"title"`
	Summary          string `json:"summary"`
	Detail           string `json:"detail"`
	Severity         string `json:"severity"`
	CanForceOverride bool   `json:"canForceOverride"`
}

type MigrationAssessResult struct {
	SourcePortrait MigrationSourcePortrait `json:"sourcePortrait"`
	TargetPortrait MigrationTargetPortrait `json:"targetPortrait"`
	Strategy       MigrationStrategy       `json:"strategy"`
	PreChecks      []MigrationPreCheckItem `json:"preChecks"`
	ReportHTML     string                  `json:"reportHtml"`
}

type MigrationColumnLengthPolicy struct {
	CharLengthMultiplier    int  `json:"charLengthMultiplier,omitempty"`
	MinVarcharLength        int  `json:"minVarcharLength,omitempty"`
	MaxVarcharBeforeText    int  `json:"maxVarcharBeforeText,omitempty"`
	PromoteOverLimitToText  bool `json:"promoteOverLimitToText"`
	WidenCharToVarchar      bool `json:"widenCharToVarchar"`
	WidenUnsignedAndNumber  bool `json:"widenUnsignedAndNumber"`
}

type MigrationPlanParams struct {
	SourceProfile         Profile                     `json:"sourceProfile"`
	TargetProfile         Profile                     `json:"targetProfile"`
	SourceDatabase        string                      `json:"sourceDatabase,omitempty"`
	TargetDatabase        string                      `json:"targetDatabase,omitempty"`
	SourceSchemas         []string                    `json:"sourceSchemas"`
	TargetSchema          string                      `json:"targetSchema"`
	ObjectConflict        string                      `json:"objectConflict,omitempty"`
	DataConflict          string                      `json:"dataConflict,omitempty"`
	IdentifierCase        string                      `json:"identifierCase,omitempty"`
	CaseSensitiveMatching     bool                        `json:"caseSensitiveMatching"`
	EmulateSequencesWithTable bool                        `json:"emulateSequencesWithTable,omitempty"`
	LengthPolicy              MigrationColumnLengthPolicy `json:"lengthPolicy"`
}

type MigrationPlanSummary struct {
	TotalObjects int   `json:"totalObjects"`
	DirectCount  int   `json:"directCount"`
	DegradedCount int  `json:"degradedCount"`
	ManualCount  int   `json:"manualCount"`
	TotalRows    int64 `json:"totalRows"`
	TotalBytes   int64 `json:"totalBytes"`
}

type MigrationSubObjectPlan struct {
	ObjectKey            string `json:"objectKey"`
	Name                 string `json:"name"`
	TargetName           string `json:"targetName"`
	Kind                 string `json:"kind"`
	KindLabel            string `json:"kindLabel"`
	Selected             bool   `json:"selected"`
	Unique               bool   `json:"unique"`
	SourceDDL            string `json:"sourceDdl"`
	ConvertedDDL         string `json:"convertedDdl"`
	ConversionStatus     string `json:"conversionStatus"`
	Disposition          string `json:"disposition"`
	IncompatibilityReason string `json:"incompatibilityReason"`
}

type MigrationObjectPlan struct {
	ObjectKey               string                   `json:"objectKey"`
	Schema                  string                   `json:"schema"`
	Name                    string                   `json:"name"`
	TargetName              string                   `json:"targetName"`
	Kind                    string                   `json:"kind"`
	KindLabel               string                   `json:"kindLabel"`
	Stage                   string                   `json:"stage"`
	StageLabel              string                   `json:"stageLabel"`
	StageOrder              int                      `json:"stageOrder"`
	Selected                bool                     `json:"selected"`
	MigrateData             bool                     `json:"migrateData"`
	RowCount                int64                    `json:"rowCount"`
	SizeBytes               int64                    `json:"sizeBytes"`
	HasPrimaryKey           bool                     `json:"hasPrimaryKey"`
	DependsOn               []string                 `json:"dependsOn"`
	SourceDDL               string                   `json:"sourceDdl"`
	ConvertedDDL            string                   `json:"convertedDdl"`
	ConversionStatus        string                   `json:"conversionStatus"`
	ConversionStatusLabel   string                   `json:"conversionStatusLabel"`
	Disposition             string                   `json:"disposition"`
	ConversionNotes         []string                 `json:"conversionNotes"`
	IncompatibilityCategory string                   `json:"incompatibilityCategory"`
	IncompatibilityReason   string                   `json:"incompatibilityReason"`
	MigrationImpact         string                   `json:"migrationImpact"`
	MigrationRecommendation string                   `json:"migrationRecommendation"`
	DiffLines               []MigrationDiffLine      `json:"diffLines"`
	SubObjects              []MigrationSubObjectPlan `json:"subObjects"`
}

type MigrationPlanResult struct {
	TaskID      string                `json:"taskId"`
	Warnings    []string              `json:"warnings"`
	Summary     MigrationPlanSummary  `json:"summary"`
	CombinedDDL string                `json:"combinedDdl"`
	Objects     []MigrationObjectPlan `json:"objects"`
}

type MigrationExecuteParams struct {
	SourceProfile          Profile                     `json:"sourceProfile"`
	TargetProfile          Profile                     `json:"targetProfile"`
	SourceDatabase         string                      `json:"sourceDatabase,omitempty"`
	TargetDatabase         string                      `json:"targetDatabase,omitempty"`
	SourceSchemas          []string                    `json:"sourceSchemas"`
	TargetSchema           string                      `json:"targetSchema"`
	ObjectConflict         string                      `json:"objectConflict,omitempty"`
	DataConflict           string                      `json:"dataConflict,omitempty"`
	IdentifierCase         string                      `json:"identifierCase,omitempty"`
	CaseSensitiveMatching     bool                        `json:"caseSensitiveMatching"`
	EmulateSequencesWithTable bool                        `json:"emulateSequencesWithTable,omitempty"`
	LengthPolicy              MigrationColumnLengthPolicy `json:"lengthPolicy"`
	SelectedObjectKeys     []string                    `json:"selectedObjectKeys,omitempty"`
	MigrateDataKeys        []string                    `json:"migrateDataKeys,omitempty"`
	EditedDDLs             map[string]string           `json:"editedDdls,omitempty"`
	BatchSize              int                         `json:"batchSize,omitempty"`
	WorkerThreads          int                         `json:"workerThreads,omitempty"`
	ContinueOnError        bool                        `json:"continueOnError"`
	SplitTableConstraints  bool                        `json:"splitTableConstraints"`
	AutoCreateTargetSchema bool                        `json:"autoCreateTargetSchema"`
	SampleVerifyRows       int                         `json:"sampleVerifyRows,omitempty"`
	DryRun                 bool                        `json:"dryRun"`
}

type MigrationObjectExecResult struct {
	ObjectKey     string `json:"objectKey"`
	Schema        string `json:"schema"`
	ObjectName    string `json:"objectName"`
	TargetName    string `json:"targetName"`
	Kind          string `json:"kind"`
	KindLabel     string `json:"kindLabel"`
	StageOrder    int    `json:"stageOrder"`
	Status        string `json:"status"`
	SourceRows    int64  `json:"sourceRows"`
	MigratedRows  int64  `json:"migratedRows"`
	TargetRows    int64  `json:"targetRows"`
	ElapsedMs     int64  `json:"elapsedMs"`
	SchemaApplied bool   `json:"schemaApplied"`
	ErrorSummary  string `json:"errorSummary"`
}

type MigrationExecErrorRecord struct {
	ObjectKey       string `json:"objectKey"`
	ObjectName      string `json:"objectName"`
	Kind            string `json:"kind"`
	Phase           string `json:"phase"`
	Category        string `json:"category"`
	FailedSQL       string `json:"failedSql"`
	ErrorCode       string `json:"errorCode"`
	RawMessage      string `json:"rawMessage"`
	SuggestedAction string `json:"suggestedAction"`
}

type MigrationRowCountVerification struct {
	Schema     string `json:"schema"`
	TableName  string `json:"tableName"`
	SourceRows int64  `json:"sourceRows"`
	TargetRows int64  `json:"targetRows"`
	Matched    bool   `json:"matched"`
}

type MigrationPostVerification struct {
	RowCounts             []MigrationRowCountVerification `json:"rowCounts"`
	SampledDiffCount      int                             `json:"sampledDiffCount"`
	ForeignKeyCheckCount  int                             `json:"foreignKeyCheckCount"`
}

type MigrationPhaseTiming struct {
	Key          string  `json:"key"`
	Label        string  `json:"label"`
	ElapsedMs    int64   `json:"elapsedMs"`
	SharePercent float64 `json:"sharePercent"`
}

type MigrationReportAnalysis struct {
	HealthScore        int                    `json:"healthScore"`
	HealthGrade        string                 `json:"healthGrade"`
	ExecutiveSummary   string                 `json:"executiveSummary"`
	ThroughputRowsPerS float64                `json:"throughputRowsPerSec"`
	PhaseTimings       []MigrationPhaseTiming `json:"phaseTimings"`
}

type MigrationExecuteResult struct {
	DryRun             bool                        `json:"dryRun"`
	DryRunForced       bool                        `json:"dryRunForced,omitempty"`
	DryRunReason       string                      `json:"dryRunReason,omitempty"`
	OK                 bool                        `json:"ok"`
	TotalObjects       int                         `json:"totalObjects"`
	SelectedObjects    int                         `json:"selectedObjects,omitempty"`
	SucceededObjects   int                         `json:"succeededObjects"`
	FailedObjects      int                         `json:"failedObjects"`
	SkippedObjects     int                         `json:"skippedObjects"`
	TotalRowsMigrated  int64                       `json:"totalRowsMigrated"`
	ElapsedMs          int64                       `json:"elapsedMs"`
	GeneratedSQL       string                      `json:"generatedSql"`
	FailedObjectsSQL   string                      `json:"failedObjectsSql"`
	ReportHTML         string                      `json:"reportHtml"`
	ObjectResults      []MigrationObjectExecResult `json:"objectResults"`
	Errors             []MigrationExecErrorRecord  `json:"errors"`
	Verification       *MigrationPostVerification  `json:"verification,omitempty"`
	Analysis           *MigrationReportAnalysis    `json:"analysis,omitempty"`
}
