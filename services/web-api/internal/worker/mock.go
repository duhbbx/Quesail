package worker

import "context"

// MockClient is a clean test double implementing Client for Go unit and integration tests.
type MockClient struct {
	PingFn           func(context.Context) (PingResult, error)
	QueryFn          func(context.Context, QueryParams) (QueryResult, error)
	SchemaFn         func(context.Context, SchemaParams) (SchemaResult, error)
	PolicyCheckFn    func(context.Context, PolicyCheckParams) (PolicyCheckResult, error)
	RollbackPlanFn   func(context.Context, RollbackPlanParams) (RollbackPlanResult, error)
	FormatSQLFn      func(context.Context, FormatSQLParams) (FormatSQLResult, error)
	HealthInspectFn  func(context.Context, HealthInspectParams) (HealthInspectResult, error)
	DBMonitorFn      func(context.Context, DBMonitorParams) (DBMonitorResult, error)
	SlowSQLFn        func(context.Context, SlowSQLParams) (SlowSQLResult, error)
	KillSessionFn    func(context.Context, KillSessionParams) (KillSessionResult, error)
	ServerOpsParseFn func(context.Context, ServerOpsParseParams) (ServerOpsParseResult, error)
	CancelFn         func(context.Context, string) (bool, error)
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

func (m *MockClient) Cancel(ctx context.Context, requestID string) (bool, error) {
	if m.CancelFn != nil {
		return m.CancelFn(ctx, requestID)
	}
	return true, nil
}
