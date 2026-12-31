package worker

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
)

// MockClient is a clean test double implementing Client for Go unit and integration tests.
type MockClient struct {
	PingFn               func(context.Context) (PingResult, error)
	QueryFn              func(context.Context, QueryParams) (QueryResult, error)
	SchemaFn             func(context.Context, SchemaParams) (SchemaResult, error)
	CatalogFn            func(context.Context, CatalogParams) (CatalogResult, error)
	TableDetailFn        func(context.Context, TableDetailParams) (TableDetailResult, error)
	StatementTemplateFn  func(context.Context, StatementTemplateParams) (StatementTemplateResult, error)
	TableActionSQLFn     func(context.Context, TableActionSQLParams) (TableActionSQLResult, error)
	TableChildBatchFn    func(context.Context, TableChildBatchParams) (TableChildBatchResult, error)
	TableDDLPreviewFn    func(context.Context, TableDDLPreviewParams) (TableDDLPreviewResult, error)
	SchemaCompareFn      func(context.Context, SchemaCompareParams) (SchemaCompareResult, error)
	DataCompareFn        func(context.Context, DataCompareParams) (DataCompareResult, error)
	ObjectDependenciesFn func(context.Context, ObjectDependenciesParams) (ObjectDependenciesResult, error)
	ExportResultFn       func(context.Context, ExportResultParams) (ExportResultResult, error)
	ObjectSourceFn       func(context.Context, ObjectSourceParams) (ObjectSourceResult, error)
	TableDataFn          func(context.Context, TableDataParams) (TableDataResult, error)
	DataCommitFn         func(context.Context, DataCommitParams) (DataCommitResult, error)
	ExplainFn            func(context.Context, ExplainParams) (ExplainResult, error)
	DiagnoseSQLFn        func(context.Context, DiagnoseSQLParams) (DiagnoseSQLResult, error)
	CompleteSQLFn        func(context.Context, CompleteSQLParams) (CompleteSQLResult, error)
	WarmMetadataFn       func(context.Context, WarmMetadataParams) (WarmMetadataResult, error)
	InvalidateMetadataFn func(context.Context, InvalidateMetadataParams) (InvalidateMetadataResult, error)
	SymbolInfoFn         func(context.Context, SymbolInfoParams) (SymbolInfoResult, error)
	OptimizeSQLFn        func(context.Context, OptimizeSQLParams) (OptimizeSQLResult, error)
	ConvertSQLFn         func(context.Context, ConvertSQLParams) (ConvertSQLResult, error)
	PolicyCheckFn        func(context.Context, PolicyCheckParams) (PolicyCheckResult, error)
	RollbackPlanFn       func(context.Context, RollbackPlanParams) (RollbackPlanResult, error)
	FormatSQLFn          func(context.Context, FormatSQLParams) (FormatSQLResult, error)
	OutlineSQLFn         func(context.Context, OutlineSQLParams) (OutlineSQLResult, error)
	HealthInspectFn      func(context.Context, HealthInspectParams) (HealthInspectResult, error)
	DBMonitorFn          func(context.Context, DBMonitorParams) (DBMonitorResult, error)
	SlowSQLFn            func(context.Context, SlowSQLParams) (SlowSQLResult, error)
	KillSessionFn        func(context.Context, KillSessionParams) (KillSessionResult, error)
	ServerOpsParseFn     func(context.Context, ServerOpsParseParams) (ServerOpsParseResult, error)
	GraphStatsFn         func(context.Context, GraphStatsRequest) (GraphStatsResponse, error)
	SemanticImpactFn     func(context.Context, SemanticImpactRequest) (SemanticImpactResponse, error)
	SummarizeEntityFn    func(context.Context, SummarizeEntityRequest) (SummarizeEntityResponse, error)
	ColumnLineageFn      func(context.Context, ColumnLineageRequest) (ColumnLineageResponse, error)
	CancelFn             func(context.Context, string) (bool, error)
	MigrationHooks       MockMigrationHooks
}

func (m *MockClient) Ping(ctx context.Context) (PingResult, error) {
	if m.PingFn != nil {
		return m.PingFn(ctx)
	}
	return PingResult{Status: "ok", Version: "0.61.0-dev", FastWorkers: 8, QueryWorkers: 32}, nil
}

func (m *MockClient) Query(ctx context.Context, p QueryParams) (QueryResult, error) {
	if m.QueryFn != nil {
		return m.QueryFn(ctx, p)
	}
	return QueryResult{Columns: []string{"ok"}, ColumnTypes: []string{"INT"}, Rows: [][]any{{1}}}, nil
}

func (m *MockClient) Schema(ctx context.Context, p SchemaParams) (SchemaResult, error) {
	if m.SchemaFn != nil {
		return m.SchemaFn(ctx, p)
	}
	return SchemaResult{Databases: []string{p.Database}}, nil
}

func (m *MockClient) Catalog(ctx context.Context, p CatalogParams) (CatalogResult, error) {
	if m.CatalogFn != nil {
		return m.CatalogFn(ctx, p)
	}
	return CatalogResult{Nodes: []CatalogNode{}}, nil
}

func (m *MockClient) TableDetail(ctx context.Context, p TableDetailParams) (TableDetailResult, error) {
	if m.TableDetailFn != nil {
		return m.TableDetailFn(ctx, p)
	}
	tbl := strings.TrimSpace(p.Table)
	if tbl == "" {
		tbl = "mock_table"
	}
	return TableDetailResult{
		DDL:        fmt.Sprintf("CREATE TABLE %s (id BIGINT PRIMARY KEY);", tbl),
		Definition: json.RawMessage("{}"),
		Columns:    json.RawMessage(`[{"name":"id","type":"BIGINT","primaryKey":1}]`),
		Objects:    json.RawMessage("[]"),
		Partitions: json.RawMessage("[]"),
		Exists:     true,
	}, nil
}

func (m *MockClient) StatementTemplate(ctx context.Context, p StatementTemplateParams) (StatementTemplateResult, error) {
	if m.StatementTemplateFn != nil {
		return m.StatementTemplateFn(ctx, p)
	}
	tbl := strings.TrimSpace(p.Table)
	if tbl == "" {
		tbl = "mock_table"
	}
	target := tbl
	if strings.TrimSpace(p.Schema) != "" {
		target = strings.TrimSpace(p.Schema) + "." + tbl
	}
	tpl := strings.ToLower(strings.TrimSpace(p.Template))
	var sqlText string
	switch tpl {
	case "count":
		sqlText = fmt.Sprintf("SELECT COUNT(*) AS total_rows\nFROM %s;\n", target)
	case "insert":
		sqlText = fmt.Sprintf("INSERT INTO %s (id)\nVALUES (NULL);\n", target)
	case "update":
		sqlText = fmt.Sprintf("UPDATE %s\nSET id = NULL\nWHERE id = NULL;\n", target)
	case "delete":
		sqlText = fmt.Sprintf("DELETE FROM %s\nWHERE id = NULL;\n", target)
	default:
		tpl = "select"
		sqlText = fmt.Sprintf("SELECT id\nFROM %s;\n", target)
	}
	return StatementTemplateResult{
		SQL:      sqlText,
		Template: tpl,
		Table:    tbl,
		Schema:   p.Schema,
		Database: p.Database,
	}, nil
}

func (m *MockClient) TableActionSQL(ctx context.Context, p TableActionSQLParams) (TableActionSQLResult, error) {
	if m.TableActionSQLFn != nil {
		return m.TableActionSQLFn(ctx, p)
	}
	tbl := strings.TrimSpace(p.Table)
	act := strings.ToLower(strings.TrimSpace(p.Action))
	var sqlText string
	switch act {
	case "truncate":
		sqlText = fmt.Sprintf("TRUNCATE TABLE %s;", tbl)
	case "drop", "drop_cascade":
		sqlText = fmt.Sprintf("DROP TABLE %s;", tbl)
	case "rename":
		sqlText = fmt.Sprintf("ALTER TABLE %s RENAME TO %s;", tbl, strings.TrimSpace(p.TargetName))
	case "copy_structure", "copy_data":
		sqlText = fmt.Sprintf("CREATE TABLE %s AS SELECT * FROM %s;", strings.TrimSpace(p.TargetName), tbl)
	case "call":
		sqlText = fmt.Sprintf("CALL %s();", tbl)
	default:
		sqlText = fmt.Sprintf("-- %s %s;", act, tbl)
	}
	return TableActionSQLResult{SQL: sqlText, Action: act, Table: tbl, Schema: p.Schema, Database: p.Database}, nil
}

func (m *MockClient) SchemaCompare(ctx context.Context, p SchemaCompareParams) (SchemaCompareResult, error) {
	if m.SchemaCompareFn != nil {
		return m.SchemaCompareFn(ctx, p)
	}
	return SchemaCompareResult{
		SourceSchema: p.SourceSchema,
		TargetSchema: p.TargetSchema,
		Warnings:     []string{},
		Diffs:        []SchemaCompareObjectDiff{},
	}, nil
}

func (m *MockClient) DataCompare(ctx context.Context, p DataCompareParams) (DataCompareResult, error) {
	if m.DataCompareFn != nil {
		return m.DataCompareFn(ctx, p)
	}
	return DataCompareResult{
		Columns:    []string{},
		KeyColumns: p.Options.KeyColumns,
		Warnings:   []string{},
		Diffs:      []DataCompareRowDiff{},
	}, nil
}

func (m *MockClient) ObjectDependencies(ctx context.Context, p ObjectDependenciesParams) (ObjectDependenciesResult, error) {
	if m.ObjectDependenciesFn != nil {
		return m.ObjectDependenciesFn(ctx, p)
	}
	return ObjectDependenciesResult{Edges: []CatalogDependencyEdge{}, Metadata: false}, nil
}

func (m *MockClient) ExportResult(ctx context.Context, p ExportResultParams) (ExportResultResult, error) {
	if m.ExportResultFn != nil {
		return m.ExportResultFn(ctx, p)
	}
	return ExportResultResult{
		Content:  strings.Join(p.Columns, ","),
		Encoding: "utf8",
		MimeType: "text/plain;charset=utf-8",
		RowCount: int64(len(p.Rows)),
	}, nil
}

func (m *MockClient) TableDDLPreview(ctx context.Context, p TableDDLPreviewParams) (TableDDLPreviewResult, error) {
	if m.TableDDLPreviewFn != nil {
		return m.TableDDLPreviewFn(ctx, p)
	}
	return TableDDLPreviewResult{Statements: []string{}}, nil
}

func (m *MockClient) ObjectSource(ctx context.Context, p ObjectSourceParams) (ObjectSourceResult, error) {
	if m.ObjectSourceFn != nil {
		return m.ObjectSourceFn(ctx, p)
	}
	name := strings.TrimSpace(p.Node.Name)
	if name == "" {
		name = "mock_object"
	}
	return ObjectSourceResult{
		Exists:   true,
		Kind:     p.Node.Kind,
		Name:     p.Node.Name,
		Schema:   p.Node.Schema,
		Database: p.Node.Database,
		SQL:      fmt.Sprintf("CREATE VIEW %s AS SELECT 1;", name),
	}, nil
}

func (m *MockClient) TableData(ctx context.Context, p TableDataParams) (TableDataResult, error) {
	if m.TableDataFn != nil {
		return m.TableDataFn(ctx, p)
	}
	return TableDataResult{
		Columns:           []string{},
		ColumnTypes:       []string{},
		Rows:              [][]any{},
		PrimaryKeyColumns: []string{},
		Editable:          true,
	}, nil
}

func (m *MockClient) DataCommit(ctx context.Context, p DataCommitParams) (DataCommitResult, error) {
	if m.DataCommitFn != nil {
		return m.DataCommitFn(ctx, p)
	}
	return DataCommitResult{Statements: []string{}}, nil
}

func (m *MockClient) Explain(ctx context.Context, p ExplainParams) (ExplainResult, error) {
	if m.ExplainFn != nil {
		return m.ExplainFn(ctx, p)
	}
	return ExplainResult{
		Columns:     []string{"QUERY PLAN"},
		ColumnTypes: []string{"TEXT"},
		Rows:        [][]any{{"Seq Scan"}},
		PlanText:    "Seq Scan",
	}, nil
}

func (m *MockClient) DiagnoseSQL(ctx context.Context, p DiagnoseSQLParams) (DiagnoseSQLResult, error) {
	if m.DiagnoseSQLFn != nil {
		return m.DiagnoseSQLFn(ctx, p)
	}
	return DiagnoseSQLResult{
		Diagnostics: []SQLDiagnostic{},
		Statements:  []SQLStatementSummary{},
	}, nil
}

func (m *MockClient) CompleteSQL(ctx context.Context, p CompleteSQLParams) (CompleteSQLResult, error) {
	if m.CompleteSQLFn != nil {
		return m.CompleteSQLFn(ctx, p)
	}
	return CompleteSQLResult{
		From:  p.Cursor,
		To:    p.Cursor,
		Items: []CompletionItem{},
	}, nil
}

func (m *MockClient) WarmMetadata(ctx context.Context, p WarmMetadataParams) (WarmMetadataResult, error) {
	if m.WarmMetadataFn != nil {
		return m.WarmMetadataFn(ctx, p)
	}
	return WarmMetadataResult{
		Ready:    true,
		Database: p.Database,
		Schema:   p.Schema,
		Tables:   map[string][]string{},
	}, nil
}

func (m *MockClient) InvalidateMetadata(ctx context.Context, p InvalidateMetadataParams) (InvalidateMetadataResult, error) {
	if m.InvalidateMetadataFn != nil {
		return m.InvalidateMetadataFn(ctx, p)
	}
	return InvalidateMetadataResult{Invalidated: 0}, nil
}

func (m *MockClient) SymbolInfo(ctx context.Context, p SymbolInfoParams) (SymbolInfoResult, error) {
	if m.SymbolInfoFn != nil {
		return m.SymbolInfoFn(ctx, p)
	}
	return SymbolInfoResult{
		Found: false,
		Name:  p.Symbol,
		From:  p.Cursor,
		To:    p.Cursor,
	}, nil
}

func (m *MockClient) OptimizeSQL(ctx context.Context, p OptimizeSQLParams) (OptimizeSQLResult, error) {
	if m.OptimizeSQLFn != nil {
		return m.OptimizeSQLFn(ctx, p)
	}
	return OptimizeSQLResult{
		OK:           true,
		RulesApplied: []string{},
		Advice:       []OptimizeAdvice{},
		Diagnostics:  []SQLDiagnostic{},
	}, nil
}

func (m *MockClient) ConvertSQL(ctx context.Context, p ConvertSQLParams) (ConvertSQLResult, error) {
	if m.ConvertSQLFn != nil {
		return m.ConvertSQLFn(ctx, p)
	}
	return ConvertSQLResult{
		OK:            true,
		SourceDialect: p.SourceDriver,
		TargetDialect: p.TargetDriver,
		ConvertedSQL:  p.SQL,
		Notes:         []string{},
		Changes:       []ConversionChange{},
		Diagnostics:   []SQLDiagnostic{},
	}, nil
}

func (m *MockClient) PolicyCheck(ctx context.Context, p PolicyCheckParams) (PolicyCheckResult, error) {
	if m.PolicyCheckFn != nil {
		return m.PolicyCheckFn(ctx, p)
	}
	return PolicyCheckResult{Allowed: true, EffectiveAction: "allow", Summary: "ok"}, nil
}

func (m *MockClient) RollbackPlan(ctx context.Context, p RollbackPlanParams) (RollbackPlanResult, error) {
	if m.RollbackPlanFn != nil {
		return m.RollbackPlanFn(ctx, p)
	}
	return RollbackPlanResult{Supported: true, Reversible: true, RollbackSQL: "-- rollback"}, nil
}

func (m *MockClient) FormatSQL(ctx context.Context, p FormatSQLParams) (FormatSQLResult, error) {
	if m.FormatSQLFn != nil {
		return m.FormatSQLFn(ctx, p)
	}
	return FormatSQLResult{FormattedSQL: p.SQL}, nil
}

func (m *MockClient) OutlineSQL(ctx context.Context, p OutlineSQLParams) (OutlineSQLResult, error) {
	if m.OutlineSQLFn != nil {
		return m.OutlineSQLFn(ctx, p)
	}
	return OutlineSQLResult{Roots: []OutlineSQLNode{}}, nil
}

func (m *MockClient) HealthInspect(ctx context.Context, p HealthInspectParams) (HealthInspectResult, error) {
	if m.HealthInspectFn != nil {
		return m.HealthInspectFn(ctx, p)
	}
	return HealthInspectResult{Score: 95, Summary: "healthy"}, nil
}

func (m *MockClient) DBMonitor(ctx context.Context, p DBMonitorParams) (DBMonitorResult, error) {
	if m.DBMonitorFn != nil {
		return m.DBMonitorFn(ctx, p)
	}
	return DBMonitorResult{}, nil
}

func (m *MockClient) SlowSQL(ctx context.Context, p SlowSQLParams) (SlowSQLResult, error) {
	if m.SlowSQLFn != nil {
		return m.SlowSQLFn(ctx, p)
	}
	return SlowSQLResult{}, nil
}

func (m *MockClient) KillSession(ctx context.Context, p KillSessionParams) (KillSessionResult, error) {
	if m.KillSessionFn != nil {
		return m.KillSessionFn(ctx, p)
	}
	return KillSessionResult{Killed: true, Message: "session terminated"}, nil
}

func (m *MockClient) ServerOpsParse(ctx context.Context, p ServerOpsParseParams) (ServerOpsParseResult, error) {
	if m.ServerOpsParseFn != nil {
		return m.ServerOpsParseFn(ctx, p)
	}
	return ServerOpsParseResult{Kind: p.Kind}, nil
}

func (m *MockClient) TableChildBatch(ctx context.Context, p TableChildBatchParams) (TableChildBatchResult, error) {
	if m.TableChildBatchFn != nil {
		return m.TableChildBatchFn(ctx, p)
	}
	return TableChildBatchResult{OK: true, Action: p.Action, Kind: p.Kind, Table: p.Table, Count: len(p.Names), SQL: "-- batch ddl", Removed: p.Names}, nil
}

func (m *MockClient) GraphStats(ctx context.Context, p GraphStatsRequest) (GraphStatsResponse, error) {
	if m.GraphStatsFn != nil {
		return m.GraphStatsFn(ctx, p)
	}
	return GraphStatsResponse{}, nil
}

func (m *MockClient) SemanticImpact(ctx context.Context, p SemanticImpactRequest) (SemanticImpactResponse, error) {
	if m.SemanticImpactFn != nil {
		return m.SemanticImpactFn(ctx, p)
	}
	return SemanticImpactResponse{}, nil
}

func (m *MockClient) SummarizeEntity(ctx context.Context, p SummarizeEntityRequest) (SummarizeEntityResponse, error) {
	if m.SummarizeEntityFn != nil {
		return m.SummarizeEntityFn(ctx, p)
	}
	return SummarizeEntityResponse{}, nil
}

func (m *MockClient) ColumnLineage(ctx context.Context, p ColumnLineageRequest) (ColumnLineageResponse, error) {
	if m.ColumnLineageFn != nil {
		return m.ColumnLineageFn(ctx, p)
	}
	return ColumnLineageResponse{}, nil
}

func (m *MockClient) Cancel(ctx context.Context, requestID string) (bool, error) {
	if m.CancelFn != nil {
		return m.CancelFn(ctx, requestID)
	}
	return true, nil
}
