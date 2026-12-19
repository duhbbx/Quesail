package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type mcpToolSpec struct {
	Name               string         `json:"name"`
	Group              string         `json:"group"`
	Title              string         `json:"title"`
	Description        string         `json:"description"`
	RequiredPermission string         `json:"requiredPermission"` // schema | read_only | data_write | full_access
	HighRisk           bool           `json:"highRisk"`
	ReadOnlyHint       bool           `json:"readOnlyHint"`
	InputSchema        map[string]any `json:"inputSchema"`
}

func objSchema(props map[string]any, required ...string) map[string]any {
	s := map[string]any{"type": "object", "properties": props}
	if len(required) > 0 {
		s["required"] = required
	}
	return s
}

var mcpToolCatalog = []mcpToolSpec{
	{
		Name: "quesail_connections", Group: "metadata", Title: "列出已授权连接",
		Description: "返回当前用户/令牌可访问的数据库连接、环境等级与 MCP 实际生效权限。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{}),
	},
	{
		Name: "quesail_catalog", Group: "metadata", Title: "浏览库表目录",
		Description: "通过 C++ quesail-worker 读取指定连接的数据库、Schema 与表/视图目录。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string", "description": "资产 ID 或名称"},
			"database":   map[string]any{"type": "string", "description": "可选数据库名"},
		}, "connection"),
	},
	{
		Name: "quesail_table_detail", Group: "metadata", Title: "读取表结构详情",
		Description: "读取指定表的字段类型、索引、主键及约束元数据。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"table":      map[string]any{"type": "string"},
		}, "connection", "table"),
	},
	{
		Name: "quesail_dependencies", Group: "metadata", Title: "查询对象依赖血缘",
		Description: "分析指定库内表、视图、例程与外键的上下游依赖关系。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
		}, "connection"),
	},
	{
		Name: "quesail_query", Group: "sql", Title: "执行只读 SQL 查询",
		Description: "仅允许只读查询；受超时、最大行数及动态 PII 脱敏策略保护。",
		RequiredPermission: "read_only", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"sql":        map[string]any{"type": "string"},
			"maxRows":    map[string]any{"type": "integer"},
		}, "connection", "sql"),
	},
	{
		Name: "quesail_explain", Group: "sql", Title: "获取 SQL 执行计划",
		Description: "通过 C++ quesail-worker 获取只读 EXPLAIN 执行计划。",
		RequiredPermission: "read_only", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"sql":        map[string]any{"type": "string"},
			"confirmed":  map[string]any{"type": "boolean", "description": "策略开启写前确认时的显式确认标记"},
		}, "connection", "sql"),
	},
	{
		Name: "quesail_execute", Group: "sql", Title: "直接执行写 SQL",
		Description: "DML 需数据读写权限，DDL 需完全访问权限；生产环境与只读连接会自动拦截并引导提交审批工单。",
		RequiredPermission: "data_write", HighRisk: true, ReadOnlyHint: false,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"sql":        map[string]any{"type": "string"},
			"confirmed":  map[string]any{"type": "boolean", "description": "策略开启写前确认时的显式确认标记"},
		}, "connection", "sql"),
	},
	{
		Name: "quesail_propose_sql", Group: "review", Title: "提交 SQL 变更审批工单",
		Description: "向 Quesail Web 工单审批流提交 DDL/DML 变更申请，适用于生产环境或无直写权限的连接。",
		RequiredPermission: "read_only", HighRisk: true, ReadOnlyHint: false,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"title":      map[string]any{"type": "string"},
			"sql":        map[string]any{"type": "string"},
			"reason":     map[string]any{"type": "string"},
		}, "connection", "sql"),
	},
	{
		Name: "quesail_review_status", Group: "review", Title: "查询变更工单状态",
		Description: "按 ticketId 查询通过 MCP 或 Web 提交的 SQL 变更工单审批与执行状态。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"ticketId": map[string]any{"type": "string"},
		}, "ticketId"),
	},
	{
		Name: "quesail_health_inspect", Group: "ops", Title: "运行数据库健康巡检",
		Description: "调用 C++ quesail-worker 检查目标连接参数、锁等待及性能健康度。",
		RequiredPermission: "read_only", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
		}, "connection"),
	},
	{
		Name: "quesail_convert_sql", Group: "ops", Title: "异构 SQL 方言转换",
		Description: "调用 C++ quesail-worker 将 SQL 在不同数据库方言间转换。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"sourceDriver": map[string]any{"type": "string"},
			"targetDriver": map[string]any{"type": "string"},
			"sql":          map[string]any{"type": "string"},
			"database":     map[string]any{"type": "string"},
			"schema":       map[string]any{"type": "string"},
		}, "sourceDriver", "targetDriver", "sql"),
	},
	{
		Name: "quesail_search", Group: "metadata", Title: "全局对象搜索",
		Description: "按关键词检索指定库内表、视图与字段名（受 RBAC 与 MCP 权限过滤）。",
		RequiredPermission: "schema", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"keyword":    map[string]any{"type": "string"},
		}, "connection", "keyword"),
	},
	{
		Name: "quesail_sample", Group: "sql", Title: "安全抽样表数据",
		Description: "按方言自动生成只读限行抽样 SQL（默认 10 行，上限 50 行），自动应用 PII 脱敏。",
		RequiredPermission: "read_only", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"table":      map[string]any{"type": "string"},
			"limit":      map[string]any{"type": "integer"},
		}, "connection", "table"),
	},
	{
		Name: "quesail_select", Group: "sql", Title: "结构化只读查询",
		Description: "传入表名、列清单、只读 WHERE 与 ORDER BY，自动生成安全方言查询并脱敏返回。",
		RequiredPermission: "read_only", ReadOnlyHint: true,
		InputSchema: objSchema(map[string]any{
			"connection": map[string]any{"type": "string"},
			"database":   map[string]any{"type": "string"},
			"schema":     map[string]any{"type": "string"},
			"table":      map[string]any{"type": "string"},
			"columns":    map[string]any{"type": "array", "items": map[string]any{"type": "string"}},
			"where":      map[string]any{"type": "string"},
			"orderBy":    map[string]any{"type": "string"},
			"limit":      map[string]any{"type": "integer"},
		}, "connection", "table"),
	},
}

func (s *Server) visibleMCPToolDefinitions(pol MCPPolicyConfig, tokenMaxPerm string) []map[string]any {
	out := make([]map[string]any, 0, len(mcpToolCatalog))
	for _, spec := range mcpToolCatalog {
		if !s.isMCPToolEnabled(pol, spec.Name) {
			continue
		}
		if tokenMaxPerm != "" && spec.Name != "quesail_propose_sql" && mcpPermRank(spec.RequiredPermission) > mcpPermRank(tokenMaxPerm) {
			continue
		}
		out = append(out, map[string]any{
			"name":        spec.Name,
			"description": spec.Description,
			"inputSchema": spec.InputSchema,
			"annotations": map[string]any{"readOnlyHint": spec.ReadOnlyHint, "destructiveHint": spec.HighRisk},
		})
	}
	return out
}

func countSQLStatements(sqlText string) int {
	n := len(sqlText)
	count := 0
	hasToken := false
	for i := 0; i < n; i++ {
		ch := sqlText[i]
		if ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' {
			continue
		}
		// Line comment --
		if ch == '-' && i+1 < n && sqlText[i+1] == '-' {
			i += 2
			for i < n && sqlText[i] != '\n' {
				i++
			}
			continue
		}
		// Block comment /* ... */
		if ch == '/' && i+1 < n && sqlText[i+1] == '*' {
			i += 2
			for i+1 < n && !(sqlText[i] == '*' && sqlText[i+1] == '/') {
				i++
			}
			i++
			continue
		}
		// Quoted strings/identifiers: '...', "...", `...`
		if ch == '\'' || ch == '"' || ch == '`' {
			hasToken = true
			quote := ch
			i++
			for i < n {
				if sqlText[i] == '\\' && quote != '"' && i+1 < n {
					i += 2
					continue
				}
				if sqlText[i] == quote {
					if i+1 < n && sqlText[i+1] == quote {
						i += 2
						continue
					}
					break
				}
				i++
			}
			continue
		}
		if ch == ';' {
			if hasToken {
				count++
				hasToken = false
			}
			continue
		}
		hasToken = true
	}
	if hasToken {
		count++
	}
	return count
}

func mcpQuoteIdent(ident, driverKey string) string {
	ident = strings.TrimSpace(ident)
	d := strings.ToLower(driverKey)
	switch {
	case strings.Contains(d, "mysql"), strings.Contains(d, "maria"), strings.Contains(d, "tidb"), strings.Contains(d, "doris"), strings.Contains(d, "starrocks"):
		return "`" + strings.ReplaceAll(ident, "`", "``") + "`"
	case strings.Contains(d, "mssql"), strings.Contains(d, "sqlserver"):
		return "[" + strings.ReplaceAll(ident, "]", "]]") + "]"
	default:
		return `"` + strings.ReplaceAll(ident, `"`, `""`) + `"`
	}
}

func findMCPToolSpec(name string) (mcpToolSpec, bool) {
	for _, sp := range mcpToolCatalog {
		if sp.Name == name {
			return sp, true
		}
	}
	return mcpToolSpec{}, false
}

func mcpArgStr(args map[string]any, keys ...string) string {
	for _, k := range keys {
		if v, ok := args[k]; ok && v != nil {
			if s := strings.TrimSpace(fmt.Sprint(v)); s != "" && s != "<nil>" {
				return s
			}
		}
	}
	return ""
}

func mcpTokenAllowsAsset(tok *db.MCPToken, assetID string) bool {
	if tok == nil || len(tok.AllowedAssetIDs) == 0 {
		return true
	}
	for _, id := range tok.AllowedAssetIDs {
		if id == assetID || id == "*" {
			return true
		}
	}
	return false
}

func (s *Server) resolveMCPAsset(ctx context.Context, ref string) (db.Asset, error) {
	ref = strings.TrimSpace(ref)
	if ref == "" {
		return db.Asset{}, errors.New("缺少 connection 参数")
	}
	if a, err := s.store.GetAssetByID(ctx, ref); err == nil && a.ID != "" {
		return a, nil
	}
	assets, err := s.store.ListAssets(ctx, nil, "")
	if err != nil {
		return db.Asset{}, err
	}
	for _, a := range assets {
		if strings.EqualFold(a.AssetName, ref) {
			return a, nil
		}
	}
	return db.Asset{}, fmt.Errorf("未找到连接: %s", ref)
}

func (s *Server) executeMCPTool(
	r *http.Request,
	authCtx mcpAuthContext,
	pol MCPPolicyConfig,
	clientLabel string,
	toolName string,
	args map[string]any,
) (map[string]any, bool) {
	start := time.Now()
	p := authCtx.principal
	tokenID := ""
	tokenMaxPerm := ""
	if authCtx.token != nil {
		tokenID = authCtx.token.ID
		tokenMaxPerm = authCtx.token.MaxPermission
	}
	var assetID, assetName, dbName string
	record := func(status, summary string) {
		if !pol.AuditEnabled {
			return
		}
		_, _ = s.store.CreateMCPAuditRecord(r.Context(), db.MCPAuditRecord{
			Transport:    "http",
			ClientName:   clientLabel,
			UserID:       p.User.ID,
			Username:     p.User.Username,
			TokenID:      tokenID,
			ToolName:     toolName,
			AssetID:      assetID,
			AssetName:    assetName,
			DatabaseName: dbName,
			Status:       status,
			Summary:      truncateStr(summary, 480),
			ElapsedMs:    time.Since(start).Milliseconds(),
		})
	}
	fail := func(status, code, msg string) (map[string]any, bool) {
		record(status, code+": "+msg)
		if status == "denied" && pol.AlertOnDenied {
			s.notifyMCPAlert(pol, "MCP 高危拦截告警: "+code, fmt.Sprintf("用户 %s / 客户端 %s / 工具 %s / 连接 %s\n原因: %s", p.User.Username, clientLabel, toolName, firstString(assetName, "-"), msg))
		}
		return map[string]any{"ok": false, "code": code, "error": msg}, true
	}

	spec, ok := findMCPToolSpec(toolName)
	if !ok {
		return fail("error", "UNKNOWN_TOOL", "未知 MCP 工具: "+toolName)
	}
	if !s.isMCPToolEnabled(pol, toolName) {
		return fail("denied", "TOOL_DISABLED", "管理员已禁用 MCP 工具: "+toolName)
	}

	ctx, cancel := context.WithTimeout(r.Context(), time.Duration(pol.QueryTimeoutSeconds)*time.Second)
	defer cancel()
	envMap := s.envPolicyMap(ctx)

	switch toolName {
	case "quesail_connections":
		assets, err := s.store.ListAssets(ctx, nil, "")
		if err != nil {
			return fail("error", "DB_ERROR", err.Error())
		}
		items := make([]map[string]any, 0)
		for _, a := range assets {
			if a.AssetKind != "database" || !mcpTokenAllowsAsset(authCtx.token, a.ID) {
				continue
			}
			allowed, _ := s.rbac.CanAccessAssetScope(ctx, p, a, a.DBName, "", "")
			if !allowed {
				continue
			}
			eff := resolveMCPConnectionAccess(pol, envMap, a, "", tokenMaxPerm)
			if eff.Effective == "disabled" && !eff.AllowWriteReview {
				continue
			}
			items = append(items, map[string]any{
				"id": a.ID, "name": a.AssetName, "driverKey": a.DriverKey, "envTier": a.EnvTier,
				"database": a.DBName, "readOnly": a.ReadOnly, "effectivePermission": eff.Effective,
				"limit": eff.Limit, "allowWriteReview": eff.AllowWriteReview, "allowAiContext": eff.AllowAIContext,
			})
		}
		record("ok", fmt.Sprintf("listed %d connections", len(items)))
		return map[string]any{"ok": true, "connections": items}, false

	case "quesail_close_session":
		sid := mcpArgStr(args, "sessionId")
		if sid == "" {
			return fail("error", "MISSING_ARG", "sessionId 不能为空")
		}
		mcpCursorStore.Lock()
		delete(mcpCursorStore.sessions, sid)
		mcpCursorStore.Unlock()
		record("ok", "closed session "+sid)
		return map[string]any{"ok": true, "closed": true, "sessionId": sid}, false

	case "quesail_review_status":
		tid := mcpArgStr(args, "ticketId", "id")
		if tid == "" {
			return fail("error", "MISSING_ARG", "缺少 ticketId 参数")
		}
		tk, err := s.store.GetTicketByID(ctx, tid)
		if err != nil {
			return fail("error", "NOT_FOUND", err.Error())
		}
		if !p.IsSuperAdmin && tk.ApplicantID != p.User.ID && !p.HasCapability("ticket:approve") {
			return fail("denied", "FORBIDDEN", "无权查看该工单状态")
		}
		record("ok", tk.TicketNo+" "+tk.TicketState)
		return map[string]any{"ok": true, "ticket": map[string]any{
			"id": tk.ID, "ticketNo": tk.TicketNo, "title": tk.Title, "status": tk.TicketState,
			"assetId": tk.AssetID, "envTier": tk.EnvTier, "updatedMs": tk.UpdatedMs,
		}}, false

	case "quesail_convert_sql":
		res, err := s.worker.ConvertSQL(ctx, worker.ConvertSQLParams{
			SourceDriver: mcpArgStr(args, "sourceDriver"),
			TargetDriver: mcpArgStr(args, "targetDriver"),
			Database:     mcpArgStr(args, "database"),
			Schema:       mcpArgStr(args, "schema"),
			SQL:          mcpArgStr(args, "sql"),
			TenantUserID: p.User.ID,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "converted sql")
		return map[string]any{"ok": true, "result": res}, false
	}

	// All remaining tools require a target connection asset.
	asset, err := s.resolveMCPAsset(ctx, mcpArgStr(args, "connection", "assetId", "asset"))
	if err != nil {
		return fail("error", "INVALID_CONNECTION", err.Error())
	}
	assetID, assetName = asset.ID, asset.AssetName
	dbName = firstString(mcpArgStr(args, "database"), asset.DBName)
	schemaName := mcpArgStr(args, "schema")
	if !mcpTokenAllowsAsset(authCtx.token, asset.ID) {
		return fail("denied", "TOKEN_SCOPE_DENIED", "当前 MCP 令牌未授权访问此连接")
	}
	rbacOK, _ := s.rbac.CanAccessAssetScope(ctx, p, asset, dbName, schemaName, "")
	if !rbacOK {
		return fail("denied", "RBAC_DENIED", "当前用户无权访问此连接或数据库范围")
	}
	eff := resolveMCPConnectionAccess(pol, envMap, asset, dbName, tokenMaxPerm)

	if toolName == "quesail_propose_sql" {
		if !eff.AllowWriteReview && mcpPermRank(eff.Effective) < mcpPermRank("data_write") {
			return fail("denied", "REVIEW_DISABLED", "该连接未开启 MCP 变更工单提案")
		}
		sqlText := mcpArgStr(args, "sql")
		if sqlText == "" {
			return fail("error", "MISSING_ARG", "sql 不能为空")
		}
		kind := "dml_change"
		if isDDLStatement(sqlText) {
			kind = "ddl_change"
		}
		title := firstString(mcpArgStr(args, "title"), fmt.Sprintf("MCP 变更提案: %s", asset.AssetName))
		tk, err := s.ticket.Submit(ctx, p.User, ticket.SubmitRequest{
			TicketKind: kind,
			ProjectID:  asset.ProjectID,
			AssetID:    asset.ID,
			Title:      title,
			Payload: ticket.Payload{
				SQL:      sqlText,
				Database: dbName,
				Schema:   schemaName,
				Reason:   firstString(mcpArgStr(args, "reason"), "Submitted via Quesail Web MCP"),
			},
		}, clientIP(r))
		if err != nil {
			return fail("error", "TICKET_SUBMIT_FAILED", err.Error())
		}
		record("ok", "ticket "+tk.TicketNo)
		if strings.EqualFold(asset.EnvTier, "prod") && pol.AlertOnProdPropose {
			s.notifyMCPAlert(pol, "MCP 生产变更提案告警: "+tk.TicketNo, fmt.Sprintf("用户 %s 通过 MCP (%s) 向生产资产 %s 提交变更工单: %s", p.User.Username, clientLabel, asset.AssetName, tk.Title))
		}
		return map[string]any{"ok": true, "ticketId": tk.ID, "ticketNo": tk.TicketNo, "status": tk.TicketState}, false
	}

	if mcpPermRank(eff.Effective) < mcpPermRank(spec.RequiredPermission) {
		return fail("denied", "MCP_PERMISSION_DENIED", fmt.Sprintf("需要 %s 权限，当前实际生效权限为 %s (limit=%s)", spec.RequiredPermission, eff.Effective, eff.Limit))
	}

	if res, isErr, handled := s.executeMCPMultimodalTool(ctx, r, authCtx, pol, asset, dbName, toolName, args, record, fail); handled {
		return res, isErr
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		return fail("error", "PROFILE_ERROR", err.Error())
	}
	if dbName != "" {
		prof.Database = dbName
	}
	prof.ReadOnly = toolName != "quesail_execute"

	switch toolName {
	case "quesail_catalog":
		res, err := s.worker.Catalog(ctx, worker.CatalogParams{RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "catalog loaded")
		return map[string]any{"ok": true, "catalog": res}, false

	case "quesail_table_detail":
		tbl := mcpArgStr(args, "table")
		if tbl == "" {
			return fail("error", "MISSING_ARG", "table 不能为空")
		}
		res, err := s.worker.TableDetail(ctx, worker.TableDetailParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
			Database: dbName, Schema: schemaName, Table: tbl,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "table "+tbl)
		return map[string]any{"ok": true, "detail": res}, false

	case "quesail_dependencies":
		res, err := s.worker.ObjectDependencies(ctx, worker.ObjectDependenciesParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof, Database: dbName, CompleteGraph: true,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "dependencies loaded")
		return map[string]any{"ok": true, "dependencies": res}, false

	case "quesail_search":
		kw := strings.ToLower(mcpArgStr(args, "keyword", "query"))
		if kw == "" {
			return fail("error", "MISSING_ARG", "keyword 不能为空")
		}
		schemaRes, err := s.worker.Schema(ctx, worker.SchemaParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof, Database: dbName,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		matches := make([]map[string]any, 0)
		for _, tbl := range schemaRes.Tables {
			if ok, _ := s.rbac.CanAccessAssetScope(ctx, p, asset, dbName, tbl.Schema, tbl.Name); !ok {
				continue
			}
			if strings.Contains(strings.ToLower(tbl.Name), kw) || strings.Contains(strings.ToLower(tbl.Schema), kw) {
				matches = append(matches, map[string]any{"kind": firstString(tbl.Kind, "table"), "schema": tbl.Schema, "name": tbl.Name})
			} else {
				for _, col := range tbl.Columns {
					if strings.Contains(strings.ToLower(col.Name), kw) {
						matches = append(matches, map[string]any{"kind": "column", "schema": tbl.Schema, "table": tbl.Name, "name": col.Name, "type": col.Type})
					}
				}
			}
			if len(matches) >= 50 {
				break
			}
		}
		record("ok", fmt.Sprintf("search '%s' hits=%d", kw, len(matches)))
		return map[string]any{"ok": true, "keyword": kw, "matches": matches, "count": len(matches)}, false

	case "quesail_sample", "quesail_select":
		tbl := mcpArgStr(args, "table")
		if tbl == "" {
			return fail("error", "MISSING_ARG", "table 不能为空")
		}
		limit := 10
		if toolName == "quesail_select" {
			limit = pol.MaxRows
		}
		if rawLim, ok := args["limit"]; ok {
			var parsed int
			if b, err := json.Marshal(rawLim); err == nil && json.Unmarshal(b, &parsed) == nil && parsed > 0 {
				limit = parsed
			}
		}
		if toolName == "quesail_sample" && limit > 50 {
			limit = 50
		}
		if limit > pol.MaxRows {
			limit = pol.MaxRows
		}
		colExpr := "*"
		if toolName == "quesail_select" {
			if colsRaw, ok := args["columns"].([]any); ok && len(colsRaw) > 0 {
				parts := make([]string, 0, len(colsRaw))
				for _, c := range colsRaw {
					cs := strings.TrimSpace(fmt.Sprint(c))
					if cs != "" {
						parts = append(parts, mcpQuoteIdent(cs, asset.DriverKey))
					}
				}
				if len(parts) > 0 {
					colExpr = strings.Join(parts, ", ")
				}
			}
		}
		qualified := mcpQuoteIdent(tbl, asset.DriverKey)
		if schemaName != "" {
			qualified = mcpQuoteIdent(schemaName, asset.DriverKey) + "." + qualified
		}
		whereExpr := ""
		orderExpr := ""
		if toolName == "quesail_select" {
			whereExpr = strings.TrimSpace(mcpArgStr(args, "where"))
			orderExpr = strings.TrimSpace(mcpArgStr(args, "orderBy"))
			for _, frag := range []string{whereExpr, orderExpr} {
				if frag != "" && (strings.Contains(frag, ";") || isWriteStatement(frag) || isDDLStatement(frag)) {
					return fail("denied", "UNSAFE_CLAUSE", "where / orderBy 参数不允许包含分号或写操作语句")
				}
			}
		}
		drvLow := strings.ToLower(asset.DriverKey)
		var sqlText string
		if strings.Contains(drvLow, "mssql") || strings.Contains(drvLow, "sqlserver") {
			sqlText = fmt.Sprintf("SELECT TOP (%d) %s FROM %s", limit, colExpr, qualified)
		} else {
			sqlText = fmt.Sprintf("SELECT %s FROM %s", colExpr, qualified)
		}
		if whereExpr != "" {
			sqlText += " WHERE " + whereExpr
		}
		if orderExpr != "" {
			sqlText += " ORDER BY " + orderExpr
		}
		if strings.Contains(drvLow, "oracle") || strings.Contains(drvLow, "dameng") || drvLow == "dm" || drvLow == "dm8" {
			sqlText += fmt.Sprintf(" FETCH FIRST %d ROWS ONLY", limit)
		} else if !strings.Contains(drvLow, "mssql") && !strings.Contains(drvLow, "sqlserver") {
			sqlText += fmt.Sprintf(" LIMIT %d", limit)
		}
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
			Database: dbName, Schema: schemaName, SQL: sqlText,
			Limits: worker.QueryLimits{MaxRows: limit, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		if res.Error != "" {
			return fail("error", "QUERY_ERROR", res.Error)
		}
		maskedCount := 0
		if pol.MaskSensitiveResults {
			var maskedRows [][]any
			maskedRows, maskedCount, _, _ = s.applyDynamicMasking(ctx, p, asset, dbName, schemaName, res.Columns, res.Rows)
			res.Rows = maskedRows
		}
		record("ok", fmt.Sprintf("%s rows=%d masked=%d", toolName, len(res.Rows), maskedCount))
		return map[string]any{"ok": true, "sql": sqlText, "columns": res.Columns, "rows": res.Rows, "rowCount": len(res.Rows), "maskedCells": maskedCount, "elapsedMs": res.ElapsedMs}, false

	case "quesail_health_inspect":
		res, err := s.worker.HealthInspect(ctx, worker.HealthInspectParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "health inspected")
		return map[string]any{"ok": true, "inspection": res}, false

	case "quesail_explain":
		sqlText := mcpArgStr(args, "sql")
		if sqlText == "" {
			return fail("error", "MISSING_ARG", "sql 不能为空")
		}
		res, err := s.worker.Explain(ctx, worker.ExplainParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
			Database: dbName, Schema: schemaName, SQL: sqlText, Analyze: false,
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		record("ok", "explained")
		return map[string]any{"ok": true, "explain": res}, false

	case "quesail_query":
		pageSize := mcpArgInt(args, "pageSize", 0)
		if cur := mcpArgStr(args, "cursor"); cur != "" {
			cols, rows, nextCur, hasMore, ok := popMCPCursor(cur, pageSize)
			if !ok {
				return fail("error", "CURSOR_EXPIRED", "分页游标已过期或无效，请重新执行查询")
			}
			record("ok", fmt.Sprintf("cursor page rows=%d", len(rows)))
			return map[string]any{"ok": true, "columns": cols, "rows": rows, "rowCount": len(rows), "nextCursor": nextCur, "hasMore": hasMore}, false
		}
		sqlText := mcpArgStr(args, "sql")
		if sqlText == "" {
			return fail("error", "MISSING_ARG", "sql 不能为空")
		}
		if stmtLimit := pol.QueryStatementLimit; stmtLimit > 0 {
			if stmtCount := countSQLStatements(sqlText); stmtCount > stmtLimit {
				return fail("denied", "STATEMENT_LIMIT_EXCEEDED", fmt.Sprintf("单次查询最多允许 %d 条语句，当前检测到 %d 条", stmtLimit, stmtCount))
			}
		}
		if isWriteStatement(sqlText) || isDDLStatement(sqlText) {
			return fail("denied", "READ_ONLY_QUERY", "quesail_query 仅允许只读查询；写入请使用 quesail_execute 或 quesail_propose_sql")
		}
		maxRows := pol.MaxRows
		if reqRows := mcpArgInt(args, "maxRows", 0); reqRows > 0 && reqRows < maxRows {
			maxRows = reqRows
		}
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
			Database: dbName, Schema: schemaName, SQL: sqlText,
			Limits: worker.QueryLimits{MaxRows: maxRows, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		if res.Error != "" {
			return fail("error", "QUERY_ERROR", res.Error)
		}
		maskedCount := 0
		if pol.MaskSensitiveResults {
			var maskedRows [][]any
			maskedRows, maskedCount, _, _ = s.applyDynamicMasking(ctx, p, asset, dbName, schemaName, res.Columns, res.Rows)
			res.Rows = maskedRows
		}
		nextCursor := ""
		hasMore := false
		outRows := res.Rows
		if pageSize > 0 && len(res.Rows) > pageSize {
			outRows = res.Rows[:pageSize]
			nextCursor = storeMCPCursor(res.Columns, res.Rows[pageSize:])
			hasMore = true
		}
		record("ok", fmt.Sprintf("rows=%d masked=%d", len(outRows), maskedCount))
		out := map[string]any{"ok": true, "columns": res.Columns, "rows": outRows, "rowCount": len(outRows), "totalFetched": len(res.Rows), "maskedCells": maskedCount, "elapsedMs": res.ElapsedMs, "hasMore": hasMore}
		if nextCursor != "" {
			out["nextCursor"] = nextCursor
		}
		return out, false

	case "quesail_execute":
		sqlText := mcpArgStr(args, "sql")
		if sqlText == "" {
			return fail("error", "MISSING_ARG", "sql 不能为空")
		}
		if stmtLimit := pol.QueryStatementLimit; stmtLimit > 0 {
			if stmtCount := countSQLStatements(sqlText); stmtCount > stmtLimit {
				return fail("denied", "STATEMENT_LIMIT_EXCEEDED", fmt.Sprintf("单次执行最多允许 %d 条语句，当前检测到 %d 条", stmtLimit, stmtCount))
			}
		}
		isDDL := isDDLStatement(sqlText)
		if (isDDL || isWriteStatement(sqlText)) && pol.RequireWriteConfirmation {
			confirmed, _ := args["confirmed"].(bool)
			if !confirmed {
				return fail("denied", "WRITE_CONFIRMATION_REQUIRED", "策略已开启写前确认：请先向用户确认变更影响后携带 confirmed=true 重试，或改用 quesail_propose_sql 提交变更工单")
			}
		}
		if isDDL && mcpPermRank(eff.Effective) < mcpPermRank("full_access") {
			return fail("denied", "DDL_PERMISSION_DENIED", "执行 DDL 需要完全访问 (full_access) 权限；请改用 quesail_propose_sql 提交审批工单")
		}
		if isDDL {
			if okDDL, _, msg := s.rbac.CanDirectDDLAssetScope(ctx, p, asset, dbName, schemaName); !okDDL {
				return fail("denied", "RBAC_DDL_DENIED", firstString(msg, "当前角色/环境禁止直连 DDL，请使用 quesail_propose_sql"))
			}
		} else if isWriteStatement(sqlText) {
			if okW, _, msg := s.rbac.CanDirectWriteAssetScope(ctx, p, asset, dbName, schemaName); !okW {
				return fail("denied", "RBAC_WRITE_DENIED", firstString(msg, "当前角色/环境禁止直连写入，请使用 quesail_propose_sql"))
			}
		}
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof,
			Database: dbName, Schema: schemaName, SQL: sqlText,
			Limits: worker.QueryLimits{MaxRows: pol.MaxRows, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
		})
		if err != nil {
			return fail("error", "WORKER_ERROR", err.Error())
		}
		if res.Error != "" {
			return fail("error", "EXEC_ERROR", res.Error)
		}
		_ = s.audit.Record(ctx, p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "mcp_execute", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
			"client": clientLabel, "affectedRows": res.AffectedRows,
		})
		record("ok", fmt.Sprintf("affected=%d", res.AffectedRows))
		return map[string]any{"ok": true, "affectedRows": res.AffectedRows, "columns": res.Columns, "rows": res.Rows, "elapsedMs": res.ElapsedMs}, false
	}

	return fail("error", "UNHANDLED_TOOL", "未实现的 MCP 工具: "+toolName)
}
