package worker

import (
	"context"
	"fmt"
	"strings"
)

// MockMigrationHooks holds optional mock handlers for SQL batch assessment and heterogeneous migration RPCs.
type MockMigrationHooks struct {
	SQLBatchAssessFn   func(context.Context, SQLBatchAssessParams) (SQLBatchAssessResult, error)
	MigrationSchemasFn func(context.Context, MigrationSchemasParams) (MigrationSchemasResult, error)
	MigrationAssessFn  func(context.Context, MigrationAssessParams) (MigrationAssessResult, error)
	MigrationPlanFn    func(context.Context, MigrationPlanParams) (MigrationPlanResult, error)
	MigrationExecuteFn func(context.Context, MigrationExecuteParams) (MigrationExecuteResult, error)
}

func (m *MockClient) SQLBatchAssess(ctx context.Context, p SQLBatchAssessParams) (SQLBatchAssessResult, error) {
	if m.MigrationHooks.SQLBatchAssessFn != nil {
		return m.MigrationHooks.SQLBatchAssessFn(ctx, p)
	}
	res := SQLBatchAssessResult{
		SourceDialect: p.SourceDriver,
		TargetDialect: p.TargetDriver,
		Mode:          p.Mode,
		TotalFiles:    len(p.Items),
	}
	var combined []string
	for idx, it := range p.Items {
		res.TotalStatements++
		res.AutoRewrittenCount++
		res.FidelityCounts.Equivalent++
		targetSQL := strings.ReplaceAll(it.SQL, "SYSDATE", "CURRENT_TIMESTAMP")
		combined = append(combined, targetSQL)
		res.Items = append(res.Items, SQLBatchItemResult{
			Index:         idx,
			FileName:      it.FileName,
			Statement:     1,
			Tier:          "auto_rewritten",
			Disposition:   "AutoConverted",
			FidelityLevel: "SemanticallyEquivalent",
			SourceSQL:     it.SQL,
			TargetSQL:     targetSQL,
		})
	}
	res.CompatibilityScore = 92
	res.OverallFidelity = "SemanticallyEquivalent"
	res.CombinedTargetSQL = strings.Join(combined, "\n")
	return res, nil
}

func (m *MockClient) MigrationSchemas(ctx context.Context, p MigrationSchemasParams) (MigrationSchemasResult, error) {
	if m.MigrationHooks.MigrationSchemasFn != nil {
		return m.MigrationHooks.MigrationSchemasFn(ctx, p)
	}
	return MigrationSchemasResult{
		Schemas: []MigrationSchemaSummary{
			{Name: "public", ObjectCount: 2, TableCount: 2, EstimatedBytes: 4096, Exists: true},
		},
	}, nil
}

func (m *MockClient) MigrationAssess(ctx context.Context, p MigrationAssessParams) (MigrationAssessResult, error) {
	if m.MigrationHooks.MigrationAssessFn != nil {
		return m.MigrationHooks.MigrationAssessFn(ctx, p)
	}
	return MigrationAssessResult{
		SourcePortrait: MigrationSourcePortrait{
			DatabaseKind: p.SourceProfile.Driver,
			ObjectCounts: map[string]int{"table": 2},
		},
		TargetPortrait: MigrationTargetPortrait{
			DatabaseKind: p.TargetProfile.Driver,
			SchemaName:   p.TargetSchema,
			Exists:       true,
			SpaceStatus:  "ok",
		},
		Strategy: MigrationStrategy{
			RecommendedOrder: []string{"tables", "data", "indexes_and_constraints"},
			TotalObjects:     2,
		},
		PreChecks: []MigrationPreCheckItem{
			{ID: "conn", Category: "connectivity", Title: "连接校验", Severity: "pass"},
		},
		ReportHTML: "<html><body><h1>Assessment Report</h1></body></html>",
	}, nil
}

func (m *MockClient) MigrationPlan(ctx context.Context, p MigrationPlanParams) (MigrationPlanResult, error) {
	if m.MigrationHooks.MigrationPlanFn != nil {
		return m.MigrationHooks.MigrationPlanFn(ctx, p)
	}
	ddl := fmt.Sprintf("CREATE TABLE %s.orders (id BIGINT PRIMARY KEY);", p.TargetSchema)
	return MigrationPlanResult{
		TaskID: "mock-task",
		Summary: MigrationPlanSummary{
			TotalObjects: 1,
			DirectCount:  1,
		},
		CombinedDDL: ddl,
		Objects: []MigrationObjectPlan{
			{
				ObjectKey:             "table:public.orders",
				Schema:                "public",
				Name:                  "orders",
				TargetName:            "orders",
				Kind:                  "table",
				KindLabel:             "表",
				Stage:                 "tables",
				StageLabel:            "表结构",
				StageOrder:            1,
				Selected:              true,
				MigrateData:           true,
				HasPrimaryKey:         true,
				SourceDDL:             "CREATE TABLE orders (id INTEGER PRIMARY KEY);",
				ConvertedDDL:          ddl,
				ConversionStatus:      "direct",
				ConversionStatusLabel: "直接兼容",
				Disposition:           "NativeCompatible",
			},
		},
	}, nil
}

func (m *MockClient) MigrationExecute(ctx context.Context, p MigrationExecuteParams) (MigrationExecuteResult, error) {
	if m.MigrationHooks.MigrationExecuteFn != nil {
		return m.MigrationHooks.MigrationExecuteFn(ctx, p)
	}
	if p.DryRun {
		return MigrationExecuteResult{
			DryRun:          true,
			OK:              true,
			TotalObjects:    1,
			SelectedObjects: len(p.SelectedObjectKeys),
			GeneratedSQL:    "CREATE TABLE orders (id BIGINT PRIMARY KEY);",
		}, nil
	}
	return MigrationExecuteResult{
		DryRun:           false,
		OK:               true,
		TotalObjects:     1,
		SucceededObjects: 1,
		GeneratedSQL:     "CREATE TABLE orders (id BIGINT PRIMARY KEY);",
		ReportHTML:       "<html><body><h1>Migration Report</h1></body></html>",
		Analysis: &MigrationReportAnalysis{
			HealthScore:      100,
			HealthGrade:      "A",
			ExecutiveSummary: "Migration completed cleanly.",
		},
	}, nil
}
