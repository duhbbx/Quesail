package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type mcpRPCErrorObj struct {
	code int
	msg  string
}

func buildMCPClientSnippets(r *http.Request, tokenValue string) map[string]any {
	scheme := "http"
	if r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https") {
		scheme = "https"
	}
	endpoint := fmt.Sprintf("%s://%s/api/v1/mcp", scheme, r.Host)
	bearerVal := "Bearer " + tokenValue
	claudeJSON, _ := json.MarshalIndent(map[string]any{
		"mcpServers": map[string]any{
			"quesail-web": map[string]any{
				"type":    "http",
				"url":     endpoint,
				"headers": map[string]string{"Authorization": bearerVal},
			},
		},
	}, "", "  ")
	vscodeJSON, _ := json.MarshalIndent(map[string]any{
		"servers": map[string]any{
			"quesail-web": map[string]any{
				"type":    "http",
				"url":     endpoint,
				"headers": map[string]string{"Authorization": bearerVal},
			},
		},
	}, "", "  ")
	codexTOML := fmt.Sprintf("[mcp_servers.quesail_web]\nurl = %q\nbearer_token_env_var = \"QUESAIL_MCP_TOKEN\"\n", endpoint)
	return map[string]any{
		"endpoint":      endpoint,
		"claudeDesktop": string(claudeJSON),
		"cursor":        string(claudeJSON),
		"vscode":        string(vscodeJSON),
		"codex":         codexTOML,
	}
}

// ---------------- MCP Resources ----------------

func (s *Server) handleMCPResourcesList(ctx context.Context, authCtx mcpAuthContext, pol MCPPolicyConfig) map[string]any {
	resources := []map[string]any{
		{
			"uri":         "quesail://connections",
			"name":        "已授权数据库连接清单",
			"description": "当前身份在 Quesail Web 可访问的数据库资产及实际 MCP 权限。",
			"mimeType":    "application/json",
		},
		{
			"uri":         "quesail://glossary",
			"name":        "业务口径与 SQL 知识库",
			"description": "平台维护的业务指标口径、表级业务注释与 SQL 规范示例。",
			"mimeType":    "application/json",
		},
	}
	envMap := s.envPolicyMap(ctx)
	assets, _ := s.store.ListAssets(ctx, nil, "")
	tokMax := ""
	if authCtx.token != nil {
		tokMax = authCtx.token.MaxPermission
	}
	for _, a := range assets {
		if a.AssetKind != "database" || !mcpTokenAllowsAsset(authCtx.token, a.ID) {
			continue
		}
		if ok, _ := s.rbac.CanAccessAssetScope(ctx, authCtx.principal, a, a.DBName, "", ""); !ok {
			continue
		}
		eff := resolveMCPConnectionAccess(pol, envMap, a, "", tokMax)
		if mcpPermRank(eff.Effective) < mcpPermRank("schema") {
			continue
		}
		resources = append(resources, map[string]any{
			"uri":         fmt.Sprintf("quesail://asset/%s/schema", a.ID),
			"name":        fmt.Sprintf("%s 表结构摘要", a.AssetName),
			"description": fmt.Sprintf("%s (%s) 库表结构与字段摘要。", a.AssetName, a.DriverKey),
			"mimeType":    "application/json",
		})
	}
	return map[string]any{"resources": resources}
}

func (s *Server) handleMCPResourcesRead(ctx context.Context, authCtx mcpAuthContext, pol MCPPolicyConfig, uri string) (map[string]any, *mcpRPCErrorObj) {
	uri = strings.TrimSpace(uri)
	envMap := s.envPolicyMap(ctx)
	tokMax := ""
	if authCtx.token != nil {
		tokMax = authCtx.token.MaxPermission
	}
	if uri == "quesail://glossary" {
		entries, _ := s.store.ListAIGlossaryEntries(ctx, "", "", true)
		raw, _ := json.MarshalIndent(entries, "", "  ")
		return map[string]any{"contents": []map[string]any{{"uri": uri, "mimeType": "application/json", "text": string(raw)}}}, nil
	}
	if uri == "quesail://connections" {
		assets, _ := s.store.ListAssets(ctx, nil, "")
		list := make([]map[string]any, 0)
		for _, a := range assets {
			if a.AssetKind != "database" || !mcpTokenAllowsAsset(authCtx.token, a.ID) {
				continue
			}
			if ok, _ := s.rbac.CanAccessAssetScope(ctx, authCtx.principal, a, a.DBName, "", ""); !ok {
				continue
			}
			eff := resolveMCPConnectionAccess(pol, envMap, a, "", tokMax)
			list = append(list, map[string]any{
				"id": a.ID, "name": a.AssetName, "driverKey": a.DriverKey, "envTier": a.EnvTier,
				"database": a.DBName, "effectivePermission": eff.Effective, "limit": eff.Limit,
			})
		}
		raw, _ := json.MarshalIndent(list, "", "  ")
		return map[string]any{"contents": []map[string]any{{"uri": uri, "mimeType": "application/json", "text": string(raw)}}}, nil
	}
	if strings.HasPrefix(uri, "quesail://asset/") && strings.HasSuffix(uri, "/schema") {
		assetID := strings.TrimSuffix(strings.TrimPrefix(uri, "quesail://asset/"), "/schema")
		asset, err := s.store.GetAssetByID(ctx, assetID)
		if err != nil {
			return nil, &mcpRPCErrorObj{code: -32002, msg: "未找到连接资产: " + assetID}
		}
		if !mcpTokenAllowsAsset(authCtx.token, asset.ID) {
			return nil, &mcpRPCErrorObj{code: -32003, msg: "当前令牌未授权访问此连接"}
		}
		if ok, _ := s.rbac.CanAccessAssetScope(ctx, authCtx.principal, asset, asset.DBName, "", ""); !ok {
			return nil, &mcpRPCErrorObj{code: -32003, msg: "当前用户无权访问此连接"}
		}
		eff := resolveMCPConnectionAccess(pol, envMap, asset, asset.DBName, tokMax)
		if mcpPermRank(eff.Effective) < mcpPermRank("schema") {
			return nil, &mcpRPCErrorObj{code: -32003, msg: "当前连接未开放 schema 读取权限"}
		}
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			return nil, &mcpRPCErrorObj{code: -32603, msg: err.Error()}
		}
		prof.ReadOnly = true
		subCtx, cancel := context.WithTimeout(ctx, 5*time.Second)
		defer cancel()
		schemaRes, err := s.worker.Schema(subCtx, worker.SchemaParams{
			RequestID: db.NewUUIDv7(), TenantUserID: authCtx.principal.User.ID, Profile: prof, Database: asset.DBName,
		})
		if err != nil {
			return nil, &mcpRPCErrorObj{code: -32603, msg: err.Error()}
		}
		raw, _ := json.MarshalIndent(schemaRes, "", "  ")
		return map[string]any{"contents": []map[string]any{{"uri": uri, "mimeType": "application/json", "text": string(raw)}}}, nil
	}
	return nil, &mcpRPCErrorObj{code: -32002, msg: "未知资源 URI: " + uri}
}

// ---------------- MCP Prompts ----------------

func handleMCPPromptsList() map[string]any {
	return map[string]any{
		"prompts": []map[string]any{
			{
				"name":        "slow_sql_tune",
				"description": "结合执行计划分析慢 SQL 并给出索引与改写建议。",
				"arguments": []map[string]any{
					{"name": "dialect", "description": "数据库方言", "required": false},
					{"name": "sql", "description": "待调优 SQL", "required": true},
				},
			},
			{
				"name":        "change_review_checklist",
				"description": "对即将提交审批的 DDL/DML 变更生成上线风险与回滚检查清单。",
				"arguments": []map[string]any{
					{"name": "sql", "description": "变更脚本", "required": true},
					{"name": "envTier", "description": "目标环境", "required": false},
				},
			},
			{
				"name":        "schema_design_review",
				"description": "审查表结构设计规范（主键、索引、字段类型、命名与注释）。",
				"arguments": []map[string]any{
					{"name": "ddl", "description": "CREATE TABLE DDL", "required": true},
				},
			},
		},
	}
}

func handleMCPPromptsGet(name string, args map[string]any) (map[string]any, *mcpRPCErrorObj) {
	switch name {
	case "slow_sql_tune":
		sqlText := mcpArgStr(args, "sql")
		dialect := firstString(mcpArgStr(args, "dialect"), "sql")
		return map[string]any{
			"description": "慢 SQL 调优提示词",
			"messages": []map[string]any{
				{"role": "user", "content": map[string]any{
					"type": "text",
					"text": fmt.Sprintf("请作为资深 %s DBA 分析以下 SQL 的潜在性能瓶颈（全表扫描、回表、排序、隐式类型转换），并给出可落地的索引与 SQL 改写建议：\n```sql\n%s\n```", dialect, sqlText),
				}},
			},
		}, nil
	case "change_review_checklist":
		sqlText := mcpArgStr(args, "sql")
		env := firstString(mcpArgStr(args, "envTier"), "prod")
		return map[string]any{
			"description": "变更审批检查清单提示词",
			"messages": []map[string]any{
				{"role": "user", "content": map[string]any{
					"type": "text",
					"text": fmt.Sprintf("请针对目标环境 [%s] 审查以下变更脚本，输出：1) 锁表与影响面评估；2) 是否可逆与回滚 SQL 草案；3) 发布前后验证 SQL：\n```sql\n%s\n```", env, sqlText),
				}},
			},
		}, nil
	case "schema_design_review":
		ddl := mcpArgStr(args, "ddl")
		return map[string]any{
			"description": "表结构设计审查提示词",
			"messages": []map[string]any{
				{"role": "user", "content": map[string]any{
					"type": "text",
					"text": fmt.Sprintf("请按生产数据库规范审查以下 DDL（主键选择、字段长度/精度、NULL 约束、索引冗余、命名与注释规范）：\n```sql\n%s\n```", ddl),
				}},
			},
		}, nil
	default:
		return nil, &mcpRPCErrorObj{code: -32602, msg: "未知 Prompt: " + name}
	}
}

// ---------------- Admin Asset Databases / Simulate / Playground ----------------

func (s *Server) handleAdminMCPAssetDatabases(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可读取连接数据库列表")
		return
	}
	assetID := strings.TrimSpace(r.PathValue("assetId"))
	asset, err := s.store.GetAssetByID(r.Context(), assetID)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定连接资产")
		return
	}
	pol := s.loadMCPPolicy(r.Context())
	dbSet := map[string]bool{}
	if strings.TrimSpace(asset.DBName) != "" {
		dbSet[strings.TrimSpace(asset.DBName)] = true
	}
	if cp, ok := pol.ConnectionPolicies[asset.ID]; ok {
		for k := range cp.DatabaseScopes {
			if strings.TrimSpace(k) != "" {
				dbSet[strings.TrimSpace(k)] = true
			}
		}
	}
	live := false
	if prof, err := s.inspection.BuildWorkerProfile(asset); err == nil {
		prof.ReadOnly = true
		subCtx, cancel := context.WithTimeout(r.Context(), 3*time.Second)
		schemaRes, sErr := s.worker.Schema(subCtx, worker.SchemaParams{
			RequestID: db.NewUUIDv7(), TenantUserID: p.User.ID, Profile: prof, Database: asset.DBName,
		})
		cancel()
		if sErr == nil {
			live = true
			for _, d := range schemaRes.Databases {
				if strings.TrimSpace(d) != "" {
					dbSet[strings.TrimSpace(d)] = true
				}
			}
		}
	}
	dbs := make([]string, 0, len(dbSet))
	for k := range dbSet {
		dbs = append(dbs, k)
	}
	sort.Strings(dbs)
	writeJSON(w, http.StatusOK, map[string]any{"databases": dbs, "live": live})
}

func (s *Server) resolveSimulatedAuth(ctx context.Context, fallback *rbac.Principal, userID, tokenID string) (mcpAuthContext, error) {
	targetP := fallback
	if uid := strings.TrimSpace(userID); uid != "" && uid != fallback.User.ID {
		lp, err := s.rbac.LoadPrincipal(ctx, uid)
		if err != nil {
			return mcpAuthContext{}, err
		}
		targetP = lp
	}
	var tokPtr *db.MCPToken
	if tid := strings.TrimSpace(tokenID); tid != "" {
		tokens, err := s.store.ListMCPTokens(ctx)
		if err == nil {
			for i := range tokens {
				if tokens[i].ID == tid {
					cp := tokens[i]
					tokPtr = &cp
					if strings.TrimSpace(userID) == "" && cp.UserID != targetP.User.ID {
						if lp, err := s.rbac.LoadPrincipal(ctx, cp.UserID); err == nil {
							targetP = lp
						}
					}
					break
				}
			}
		}
	}
	return mcpAuthContext{principal: targetP, token: tokPtr}, nil
}

func (s *Server) handleAdminMCPSimulate(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可预览 MCP 权限仿真")
		return
	}
	var req struct {
		UserID   string `json:"userId"`
		TokenID  string `json:"tokenId"`
		Database string `json:"database"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	authCtx, err := s.resolveSimulatedAuth(r.Context(), p, req.UserID, req.TokenID)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_user", err.Error())
		return
	}
	pol := s.loadMCPPolicy(r.Context())
	envMap := s.envPolicyMap(r.Context())
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	tokMax := ""
	tokName := ""
	if authCtx.token != nil {
		tokMax = authCtx.token.MaxPermission
		tokName = authCtx.token.Name
	}
	rows := make([]map[string]any, 0, len(assets))
	for _, a := range assets {
		if a.AssetKind != "database" {
			continue
		}
		dbCheck := firstString(strings.TrimSpace(req.Database), a.DBName)
		rbacOK, _ := s.rbac.CanAccessAssetScope(r.Context(), authCtx.principal, a, dbCheck, "", "")
		tokOK := mcpTokenAllowsAsset(authCtx.token, a.ID)
		eff := resolveMCPConnectionAccess(pol, envMap, a, req.Database, tokMax)
		finalEffective := eff.Effective
		finalLimit := eff.Limit
		if !rbacOK {
			finalEffective = "disabled"
			finalLimit = "rbac_denied"
		} else if !tokOK {
			finalEffective = "disabled"
			finalLimit = "token_asset_denied"
		}
		rows = append(rows, map[string]any{
			"assetId":          a.ID,
			"assetName":        a.AssetName,
			"driverKey":        a.DriverKey,
			"envTier":          a.EnvTier,
			"rbacAllowed":      rbacOK,
			"tokenAllowed":     tokOK,
			"effective":        finalEffective,
			"limit":            finalLimit,
			"allowWriteReview": eff.AllowWriteReview,
			"allowAiContext":   eff.AllowAIContext,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"user":  authCtx.principal.User.Username,
		"token": tokName,
		"rows":  rows,
	})
}

func (s *Server) handleAdminMCPPlayground(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可使用 MCP 在线调试台")
		return
	}
	var req struct {
		ToolName  string         `json:"toolName"`
		Arguments map[string]any `json:"arguments"`
		UserID    string         `json:"userId"`
		TokenID   string         `json:"tokenId"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.ToolName) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "toolName 不能为空")
		return
	}
	authCtx, err := s.resolveSimulatedAuth(r.Context(), p, req.UserID, req.TokenID)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_user", err.Error())
		return
	}
	if req.Arguments == nil {
		req.Arguments = map[string]any{}
	}
	pol := s.loadMCPPolicy(r.Context())
	start := time.Now()
	resultPayload, isErr := s.executeMCPTool(r, authCtx, pol, "web-playground", strings.TrimSpace(req.ToolName), req.Arguments)
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":        !isErr,
		"isError":   isErr,
		"elapsedMs": time.Since(start).Milliseconds(),
		"result":    resultPayload,
	})
}

// ---------------- User Self-Service MCP Tokens ----------------

func (s *Server) handleListMyMCPTokens(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	pol := s.loadMCPPolicy(r.Context())
	all, err := s.store.ListMCPTokens(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	guards, _ := s.store.ListMCPTokenGuards(r.Context())
	mine := make([]map[string]any, 0)
	for _, t := range all {
		if t.UserID == p.User.ID {
			mine = append(mine, formatMCPTokenWithGuard(t, guards[t.ID]))
		}
	}
	maxDays := pol.SelfTokenMaxDays
	if maxDays <= 0 {
		maxDays = 30
	}
	maxPerm := normalizeMCPPerm(pol.SelfTokenMaxPermission, false)
	if maxPerm == "disabled" {
		maxPerm = "read_only"
	}
	scheme := "http"
	if r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https") {
		scheme = "https"
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"allowed":       pol.Enabled && (pol.AllowUserSelfTokens || canManageMCP(p)),
		"maxPermission": maxPerm,
		"maxDays":       maxDays,
		"endpoint":      fmt.Sprintf("%s://%s/api/v1/mcp", scheme, r.Host),
		"items":         mine,
	})
}

func (s *Server) handleCreateMyMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	pol := s.loadMCPPolicy(r.Context())
	if !pol.Enabled {
		writeError(w, http.StatusForbidden, "mcp_disabled", "管理员已关闭 Web MCP 服务")
		return
	}
	if !pol.AllowUserSelfTokens && !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "self_token_disabled", "管理员未开启个人自助签发 MCP 令牌")
		return
	}
	var req struct {
		Name            string   `json:"name"`
		MaxPermission   string   `json:"maxPermission"`
		AllowedAssetIDs []string `json:"allowedAssetIds"`
		ExpireDays      int      `json:"expireDays"`
		AllowedCIDRs    []string `json:"allowedCidrs"`
		RateLimitRPM    int      `json:"rateLimitRpm"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "令牌名称不能为空")
		return
	}
	capPerm := normalizeMCPPerm(pol.SelfTokenMaxPermission, false)
	if capPerm == "disabled" {
		capPerm = "read_only"
	}
	chosen := normalizeMCPPerm(req.MaxPermission, false)
	if chosen == "disabled" || mcpPermRank(chosen) > mcpPermRank(capPerm) {
		chosen = capPerm
	}
	maxDays := pol.SelfTokenMaxDays
	if maxDays <= 0 {
		maxDays = 30
	}
	days := req.ExpireDays
	if days <= 0 || (!canManageMCP(p) && days > maxDays) {
		days = maxDays
	}
	plain, prefix, hash, err := generateMCPToken()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "token_gen_failed", err.Error())
		return
	}
	saved, err := s.store.CreateMCPToken(r.Context(), db.MCPToken{
		Name:            strings.TrimSpace(req.Name),
		UserID:          p.User.ID,
		Username:        p.User.Username,
		TokenPrefix:     prefix,
		TokenHash:       hash,
		MaxPermission:   chosen,
		AllowedAssetIDs: req.AllowedAssetIDs,
		ExpireMs:        time.Now().Add(time.Duration(days) * 24 * time.Hour).UnixMilli(),
		CreatedBy:       p.User.Username,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	guard := db.MCPTokenGuard{TokenID: saved.ID, AllowedCIDRs: req.AllowedCIDRs, RateLimitRPM: req.RateLimitRPM}
	_ = s.store.UpsertMCPTokenGuard(r.Context(), guard)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "create_self_mcp_token", "low", clientIP(r), map[string]any{
		"tokenId": saved.ID, "maxPermission": chosen, "expireDays": days,
	})
	writeJSON(w, http.StatusCreated, map[string]any{
		"item":     formatMCPTokenWithGuard(saved, guard),
		"token":    plain,
		"snippets": buildMCPClientSnippets(r, plain),
	})
}

func (s *Server) handleRevokeMyMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("tokenId"))
	all, err := s.store.ListMCPTokens(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	found := false
	for _, t := range all {
		if t.ID == id {
			if t.UserID != p.User.ID && !canManageMCP(p) {
				writeError(w, http.StatusForbidden, "forbidden", "无权吊销其他用户的 MCP 令牌")
				return
			}
			found = true
			break
		}
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定令牌")
		return
	}
	if err := s.store.RevokeMCPToken(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "revoke_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"revoked": true})
}
