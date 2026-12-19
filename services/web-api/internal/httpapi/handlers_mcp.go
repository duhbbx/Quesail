package httpapi

import (
	"crypto/rand"
	"crypto/sha256"
	"context"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const mcpPolicySettingKey = "mcp_server_policy_v1"

// MCPConnectionPolicy mirrors desktop per-connection MCP & AI context permissions.
type MCPConnectionPolicy struct {
	Permission       string            `json:"permission"` // inherit | disabled | schema | read_only | data_write | full_access
	AllDatabases     *bool             `json:"allDatabases,omitempty"`
	DatabaseScopes   map[string]string `json:"databaseScopes,omitempty"`
	AllowWriteReview *bool             `json:"allowWriteReview,omitempty"`
	AllowAIContext   *bool             `json:"allowAiContext,omitempty"`
}

// MCPPolicyConfig defines global and per-connection Web MCP governance rules.
type MCPPolicyConfig struct {
	Enabled                  bool                           `json:"enabled"`
	DefaultPermission        string                         `json:"defaultPermission"` // disabled | schema | read_only | data_write | full_access
	DefaultAllDatabases      bool                           `json:"defaultAllDatabases"`
	RequireWriteConfirmation bool                           `json:"requireWriteConfirmation"`
	ProposeActionOnly        bool                           `json:"proposeActionOnly"`
	MaskSensitiveResults     bool                           `json:"maskSensitiveResults"`
	AuditEnabled             bool                           `json:"auditEnabled"`
	QueryTimeoutSeconds      int                            `json:"queryTimeoutSeconds"`
	MaxRows                  int                            `json:"maxRows"`
	QueryStatementLimit      int                            `json:"queryStatementLimit"`
	AllowUserSelfTokens      bool                           `json:"allowUserSelfTokens"`
	SelfTokenMaxPermission   string                         `json:"selfTokenMaxPermission"`
	SelfTokenMaxDays         int                            `json:"selfTokenMaxDays"`
	AlertChannelID           string                         `json:"alertChannelId,omitempty"`
	AlertOnDenied            bool                           `json:"alertOnDenied"`
	AlertOnProdPropose       bool                           `json:"alertOnProdPropose"`
	DisabledTools            []string                       `json:"disabledTools"`
	ConnectionPolicies       map[string]MCPConnectionPolicy `json:"connectionPolicies"`
}

type MCPAccessResolution struct {
	Selection        string `json:"selection"`
	Requested        string `json:"requested"`
	Effective        string `json:"effective"`
	Limit            string `json:"limit"` // none | read_only_connection | production | propose_only | token_scope
	AllowWriteReview bool   `json:"allowWriteReview"`
	AllowAIContext   bool   `json:"allowAiContext"`
}

type mcpAuthContext struct {
	principal *rbac.Principal
	token     *db.MCPToken
}

var mcpSupportedVersions = []string{"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"}

var mcpSessions = struct {
	sync.Mutex
	m map[string]int64
}{m: map[string]int64{}}

func defaultMCPPolicy() MCPPolicyConfig {
	return MCPPolicyConfig{
		Enabled:                  true,
		DefaultPermission:        "read_only",
		DefaultAllDatabases:      true,
		RequireWriteConfirmation: true,
		ProposeActionOnly:        false,
		MaskSensitiveResults:     true,
		AuditEnabled:             true,
		QueryTimeoutSeconds:      15,
		MaxRows:                  200,
		QueryStatementLimit:      1,
		AllowUserSelfTokens:      true,
		SelfTokenMaxPermission:   "read_only",
		SelfTokenMaxDays:         30,
		DisabledTools:            []string{},
		ConnectionPolicies:       map[string]MCPConnectionPolicy{},
	}
}

func canManageMCP(p *rbac.Principal) bool {
	return p != nil && (p.IsSuperAdmin || p.HasCapability("settings:manage") || p.HasCapability("policies:manage") || p.HasCapability("ai:configure"))
}

func mcpPermRank(perm string) int {
	switch strings.ToLower(strings.TrimSpace(perm)) {
	case "schema":
		return 1
	case "read_only":
		return 2
	case "data_write":
		return 3
	case "full_access":
		return 4
	default:
		return 0
	}
}

func normalizeMCPPerm(perm string, allowInherit bool) string {
	switch strings.ToLower(strings.TrimSpace(perm)) {
	case "inherit":
		if allowInherit {
			return "inherit"
		}
		return "read_only"
	case "disabled", "schema", "read_only", "data_write", "full_access":
		return strings.ToLower(strings.TrimSpace(perm))
	default:
		if allowInherit {
			return "inherit"
		}
		return "read_only"
	}
}

func (s *Server) loadMCPPolicy(ctx context.Context) MCPPolicyConfig {
	pol := defaultMCPPolicy()
	raw, err := s.store.GetSetting(ctx, mcpPolicySettingKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		var parsed MCPPolicyConfig
		if json.Unmarshal([]byte(raw), &parsed) == nil {
			parsed.DefaultPermission = normalizeMCPPerm(parsed.DefaultPermission, false)
			if parsed.QueryTimeoutSeconds <= 0 || parsed.QueryTimeoutSeconds > 120 {
				parsed.QueryTimeoutSeconds = 15
			}
			if parsed.MaxRows <= 0 || parsed.MaxRows > 5000 {
				parsed.MaxRows = 200
			}
			if parsed.QueryStatementLimit <= 0 || parsed.QueryStatementLimit > 8 {
				parsed.QueryStatementLimit = 1
			}
			if parsed.DisabledTools == nil {
				parsed.DisabledTools = []string{}
			}
			if parsed.ConnectionPolicies == nil {
				parsed.ConnectionPolicies = map[string]MCPConnectionPolicy{}
			}
			return parsed
		}
	}
	return pol
}

func (s *Server) saveMCPPolicy(ctx context.Context, pol MCPPolicyConfig) error {
	pol.DefaultPermission = normalizeMCPPerm(pol.DefaultPermission, false)
	if pol.QueryTimeoutSeconds <= 0 || pol.QueryTimeoutSeconds > 120 {
		pol.QueryTimeoutSeconds = 15
	}
	if pol.MaxRows <= 0 || pol.MaxRows > 5000 {
		pol.MaxRows = 200
	}
	if pol.QueryStatementLimit <= 0 || pol.QueryStatementLimit > 8 {
		pol.QueryStatementLimit = 1
	}
	if pol.DisabledTools == nil {
		pol.DisabledTools = []string{}
	}
	if pol.ConnectionPolicies == nil {
		pol.ConnectionPolicies = map[string]MCPConnectionPolicy{}
	}
	b, _ := json.Marshal(pol)
	return s.store.SetSetting(ctx, mcpPolicySettingKey, string(b))
}

func resolveMCPConnectionAccess(
	pol MCPPolicyConfig,
	envMap map[string]db.EnvPolicy,
	asset db.Asset,
	database string,
	tokenMaxPerm string,
) MCPAccessResolution {
	cp := pol.ConnectionPolicies[asset.ID]
	selection := normalizeMCPPerm(cp.Permission, true)
	requested := selection
	if requested == "inherit" {
		requested = normalizeMCPPerm(pol.DefaultPermission, false)
	}
	allDBs := pol.DefaultAllDatabases
	if cp.AllDatabases != nil {
		allDBs = *cp.AllDatabases
	}
	if dbKey := strings.TrimSpace(database); dbKey != "" && len(cp.DatabaseScopes) > 0 {
		if scoped, ok := cp.DatabaseScopes[dbKey]; ok {
			requested = normalizeMCPPerm(scoped, false)
		} else if !allDBs {
			requested = "disabled"
		}
	} else if !allDBs && len(cp.DatabaseScopes) > 0 && dbKey == "" {
		// Keep requested as configured; specific DB calls will be checked per DB.
	}

	effective := requested
	limit := "none"
	envTier := strings.ToLower(strings.TrimSpace(asset.EnvTier))
	envPol, hasEnvPol := envMap[envTier]
	if (envTier == "prod" || (hasEnvPol && envPol.RequireTicket)) && mcpPermRank(effective) > mcpPermRank("read_only") {
		effective = "read_only"
		limit = "production"
	} else if asset.ReadOnly && mcpPermRank(effective) > mcpPermRank("read_only") {
		effective = "read_only"
		limit = "read_only_connection"
	}
	if pol.ProposeActionOnly && mcpPermRank(effective) > mcpPermRank("read_only") {
		effective = "read_only"
		limit = "propose_only"
	}
	if tokenMaxPerm != "" && mcpPermRank(effective) > mcpPermRank(tokenMaxPerm) {
		effective = normalizeMCPPerm(tokenMaxPerm, false)
		limit = "token_scope"
	}

	allowWriteReview := true
	if cp.AllowWriteReview != nil {
		allowWriteReview = *cp.AllowWriteReview
	}
	allowAIContext := true
	if cp.AllowAIContext != nil {
		allowAIContext = *cp.AllowAIContext
	}
	return MCPAccessResolution{
		Selection:        selection,
		Requested:        requested,
		Effective:        effective,
		Limit:            limit,
		AllowWriteReview: allowWriteReview,
		AllowAIContext:   allowAIContext,
	}
}

func (s *Server) envPolicyMap(ctx context.Context) map[string]db.EnvPolicy {
	out := map[string]db.EnvPolicy{}
	list, err := s.store.ListEnvPolicies(ctx)
	if err == nil {
		for _, ep := range list {
			out[strings.ToLower(strings.TrimSpace(ep.EnvTier))] = ep
		}
	}
	return out
}

func (s *Server) isMCPToolEnabled(pol MCPPolicyConfig, name string) bool {
	for _, d := range pol.DisabledTools {
		if d == name {
			return false
		}
	}
	return true
}

func hashMCPToken(raw string) string {
	sum := sha256.Sum256([]byte(raw))
	return hex.EncodeToString(sum[:])
}

func generateMCPToken() (plaintext, prefix, hash string, err error) {
	buf := make([]byte, 32)
	if _, err = rand.Read(buf); err != nil {
		return "", "", "", err
	}
	plaintext = "qs_mcp_" + hex.EncodeToString(buf)
	prefix = plaintext[:15]
	hash = hashMCPToken(plaintext)
	return plaintext, prefix, hash, nil
}

func (s *Server) authenticateMCPRequest(r *http.Request) (mcpAuthContext, error) {
	authHdr := strings.TrimSpace(r.Header.Get("Authorization"))
	if strings.HasPrefix(strings.ToLower(authHdr), "bearer ") {
		rawTok := strings.TrimSpace(authHdr[7:])
		if strings.HasPrefix(rawTok, "qs_mcp_") {
			tok, err := s.store.GetMCPTokenByHash(r.Context(), hashMCPToken(rawTok))
			if err != nil {
				return mcpAuthContext{}, errors.New("MCP 令牌无效或不存在")
			}
			if tok.Revoked {
				return mcpAuthContext{}, errors.New("MCP 令牌已被吊销")
			}
			if tok.ExpireMs > 0 && tok.ExpireMs <= time.Now().UnixMilli() {
				return mcpAuthContext{}, errors.New("MCP 令牌已过期")
			}
			if guard, gErr := s.store.GetMCPTokenGuard(r.Context(), tok.ID); gErr == nil {
				if !mcpIPAllowed(clientIP(r), guard.AllowedCIDRs) {
					return mcpAuthContext{}, errors.New("IP_NOT_ALLOWED: 当前来源 IP 不在令牌白名单内")
				}
				if !allowMCPTokenRPM(tok.ID, guard.RateLimitRPM) {
					return mcpAuthContext{}, errors.New("RATE_LIMIT_EXCEEDED: MCP 令牌调用频率超过每分钟上限")
				}
			}
			principal, err := s.rbac.LoadPrincipal(r.Context(), tok.UserID)
			if err != nil {
				return mcpAuthContext{}, errors.New("MCP 令牌关联用户已停用或不存在")
			}
			_ = s.store.TouchMCPTokenLastUsed(r.Context(), tok.ID, time.Now().UnixMilli())
			return mcpAuthContext{principal: principal, token: &tok}, nil
		}
	}
	p, err := s.rbac.AuthenticateRequest(r)
	if err != nil {
		return mcpAuthContext{}, err
	}
	return mcpAuthContext{principal: p}, nil
}

func (s *Server) registerAIMCPRoutes(mux *http.ServeMux) {
	// Multi-model AI configuration & policy
	mux.HandleFunc("GET /api/v1/ai/models", s.rbac.Middleware("", s.handleListAIModels))
	mux.HandleFunc("POST /api/v1/ai/models", s.rbac.Middleware("", s.handleUpsertAIModel))
	mux.HandleFunc("DELETE /api/v1/ai/models/{modelId}", s.rbac.Middleware("", s.handleDeleteAIModel))
	mux.HandleFunc("POST /api/v1/ai/models/{modelId}/default", s.rbac.Middleware("", s.handleSetDefaultAIModel))
	mux.HandleFunc("POST /api/v1/ai/models/test", s.rbac.Middleware("", s.handleTestAIModel))
	mux.HandleFunc("POST /api/v1/ai/models/discover", s.rbac.Middleware("", s.handleDiscoverAIModels))
	mux.HandleFunc("GET /api/v1/ai/policy", s.rbac.Middleware("", s.handleGetAIPolicy))
	mux.HandleFunc("PUT /api/v1/ai/policy", s.rbac.Middleware("", s.handlePutAIPolicy))
	mux.HandleFunc("POST /api/v1/ai/chat/stream", s.rbac.Middleware("query:read", s.handleAIChatStream))
	mux.HandleFunc("GET /api/v1/ai/sessions", s.rbac.Middleware("query:read", s.handleListAISessions))
	mux.HandleFunc("POST /api/v1/ai/sessions", s.rbac.Middleware("query:read", s.handleUpsertAISession))
	mux.HandleFunc("DELETE /api/v1/ai/sessions/{sessionId}", s.rbac.Middleware("query:read", s.handleDeleteAISession))
	mux.HandleFunc("GET /api/v1/admin/ai/audit", s.rbac.Middleware("", s.handleAdminListAIAudit))
	mux.HandleFunc("GET /api/v1/admin/ai/stats", s.rbac.Middleware("", s.handleAdminAIStats))
	mux.HandleFunc("GET /api/v1/ai/glossary", s.rbac.Middleware("", s.handleListAIGlossary))
	mux.HandleFunc("POST /api/v1/ai/glossary", s.rbac.Middleware("", s.handleUpsertAIGlossary))
	mux.HandleFunc("DELETE /api/v1/ai/glossary/{entryId}", s.rbac.Middleware("", s.handleDeleteAIGlossary))
	mux.HandleFunc("POST /api/v1/ai/inline-edit", s.rbac.Middleware("query:read", s.handleAIInlineEdit))
	mux.HandleFunc("POST /api/v1/ai/agent/stream", s.rbac.Middleware("query:read", s.handleAIAgentStream))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/ai-precheck", s.rbac.Middleware("", s.handleTicketAIPrecheck))

	// Admin MCP Governance
	mux.HandleFunc("GET /api/v1/admin/mcp/policy", s.rbac.Middleware("", s.handleGetMCPPolicy))
	mux.HandleFunc("PUT /api/v1/admin/mcp/policy", s.rbac.Middleware("", s.handlePutMCPPolicy))
	mux.HandleFunc("GET /api/v1/admin/mcp/tools", s.rbac.Middleware("", s.handleListMCPToolsAdmin))
	mux.HandleFunc("GET /api/v1/admin/mcp/tokens", s.rbac.Middleware("", s.handleListMCPTokens))
	mux.HandleFunc("POST /api/v1/admin/mcp/tokens", s.rbac.Middleware("", s.handleCreateMCPToken))
	mux.HandleFunc("POST /api/v1/admin/mcp/tokens/{tokenId}/rotate", s.rbac.Middleware("", s.handleRotateMCPToken))
	mux.HandleFunc("DELETE /api/v1/admin/mcp/tokens/{tokenId}", s.rbac.Middleware("", s.handleRevokeMCPToken))
	mux.HandleFunc("GET /api/v1/admin/mcp/audit", s.rbac.Middleware("", s.handleListMCPAudit))
	mux.HandleFunc("DELETE /api/v1/admin/mcp/audit", s.rbac.Middleware("", s.handleClearMCPAudit))
	mux.HandleFunc("GET /api/v1/admin/mcp/client-snippets", s.rbac.Middleware("", s.handleGetMCPClientSnippets))
	mux.HandleFunc("GET /api/v1/admin/mcp/assets/{assetId}/databases", s.rbac.Middleware("", s.handleAdminMCPAssetDatabases))
	mux.HandleFunc("POST /api/v1/admin/mcp/simulate", s.rbac.Middleware("", s.handleAdminMCPSimulate))
	mux.HandleFunc("POST /api/v1/admin/mcp/playground", s.rbac.Middleware("", s.handleAdminMCPPlayground))

	// User Self-Service MCP Tokens
	mux.HandleFunc("GET /api/v1/mcp/my-tokens", s.rbac.Middleware("", s.handleListMyMCPTokens))
	mux.HandleFunc("POST /api/v1/mcp/my-tokens", s.rbac.Middleware("", s.handleCreateMyMCPToken))
	mux.HandleFunc("POST /api/v1/mcp/my-tokens/{tokenId}/rotate", s.rbac.Middleware("", s.handleRotateMyMCPToken))
	mux.HandleFunc("DELETE /api/v1/mcp/my-tokens/{tokenId}", s.rbac.Middleware("", s.handleRevokeMyMCPToken))

	// Streamable HTTP MCP Endpoint (reuses C++ quesail-worker + Web 4-layer RBAC)
	mux.HandleFunc("POST /api/v1/mcp", s.handleMCPHTTPPost)
	mux.HandleFunc("DELETE /api/v1/mcp", s.handleMCPHTTPDelete)
	mux.HandleFunc("POST /mcp", s.handleMCPHTTPPost)
	mux.HandleFunc("DELETE /mcp", s.handleMCPHTTPDelete)
}

func (s *Server) handleGetMCPPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可查看 MCP 与连接权限策略")
		return
	}
	pol := s.loadMCPPolicy(r.Context())
	envMap := s.envPolicyMap(r.Context())
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	matrix := make([]map[string]any, 0, len(assets))
	for _, a := range assets {
		if a.AssetKind != "database" && a.AssetKind != "ssh" {
			continue
		}
		res := resolveMCPConnectionAccess(pol, envMap, a, "", "")
		cp := pol.ConnectionPolicies[a.ID]
		matrix = append(matrix, map[string]any{
			"assetId":          a.ID,
			"assetName":        a.AssetName,
			"driverKey":        a.DriverKey,
			"envTier":          a.EnvTier,
			"readOnly":         a.ReadOnly,
			"dbName":           a.DBName,
			"selection":        res.Selection,
			"requested":        res.Requested,
			"effective":        res.Effective,
			"limit":            res.Limit,
			"allowWriteReview": res.AllowWriteReview,
			"allowAiContext":   res.AllowAIContext,
			"allDatabases":     cp.AllDatabases == nil || *cp.AllDatabases,
			"databaseScopes":   cp.DatabaseScopes,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"policy":          pol,
		"effectiveMatrix": matrix,
	})
}

func (s *Server) handlePutMCPPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可修改 MCP 与连接权限策略")
		return
	}
	var pol MCPPolicyConfig
	if err := decodeJSON(r, &pol); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if err := s.saveMCPPolicy(r.Context(), pol); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "update_mcp_policy", "medium", clientIP(r), map[string]any{
		"enabled": pol.Enabled, "defaultPermission": pol.DefaultPermission, "proposeActionOnly": pol.ProposeActionOnly,
	})
	s.handleGetMCPPolicy(w, r)
}

func (s *Server) handleListMCPToolsAdmin(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可查看 MCP 工具目录")
		return
	}
	pol := s.loadMCPPolicy(r.Context())
	items := make([]map[string]any, 0, len(mcpToolCatalog))
	for _, spec := range mcpToolCatalog {
		items = append(items, map[string]any{
			"name":               spec.Name,
			"group":              spec.Group,
			"title":              spec.Title,
			"description":        spec.Description,
			"requiredPermission": spec.RequiredPermission,
			"highRisk":           spec.HighRisk,
			"enabled":            s.isMCPToolEnabled(pol, spec.Name),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"tools": items})
}

func (s *Server) handleListMCPTokens(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可管理 MCP 访问令牌")
		return
	}
	items, err := s.store.ListMCPTokens(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	guards, _ := s.store.ListMCPTokenGuards(r.Context())
	out := make([]map[string]any, 0, len(items))
	for _, it := range items {
		out = append(out, formatMCPTokenWithGuard(it, guards[it.ID]))
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleCreateMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可签发 MCP 访问令牌")
		return
	}
	var req struct {
		Name            string   `json:"name"`
		UserID          string   `json:"userId"`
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
	targetUser := p.User
	if uid := strings.TrimSpace(req.UserID); uid != "" && uid != p.User.ID {
		u, err := s.store.GetUserByID(r.Context(), uid)
		if err != nil {
			writeError(w, http.StatusBadRequest, "invalid_user", "关联用户不存在")
			return
		}
		targetUser = u
	}
	plain, prefix, hash, err := generateMCPToken()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "token_gen_failed", err.Error())
		return
	}
	maxPerm := normalizeMCPPerm(req.MaxPermission, false)
	if maxPerm == "disabled" {
		maxPerm = "read_only"
	}
	var expireMs int64
	if req.ExpireDays > 0 {
		expireMs = time.Now().Add(time.Duration(req.ExpireDays) * 24 * time.Hour).UnixMilli()
	}
	saved, err := s.store.CreateMCPToken(r.Context(), db.MCPToken{
		Name:            strings.TrimSpace(req.Name),
		UserID:          targetUser.ID,
		Username:        targetUser.Username,
		TokenPrefix:     prefix,
		TokenHash:       hash,
		MaxPermission:   maxPerm,
		AllowedAssetIDs: req.AllowedAssetIDs,
		ExpireMs:        expireMs,
		CreatedBy:       p.User.Username,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	guard := db.MCPTokenGuard{TokenID: saved.ID, AllowedCIDRs: req.AllowedCIDRs, RateLimitRPM: req.RateLimitRPM}
	_ = s.store.UpsertMCPTokenGuard(r.Context(), guard)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "create_mcp_token", "medium", clientIP(r), map[string]any{
		"tokenId": saved.ID, "bindUser": targetUser.Username, "maxPermission": maxPerm,
	})
	writeJSON(w, http.StatusCreated, map[string]any{
		"item":     formatMCPTokenWithGuard(saved, guard),
		"token":    plain,
		"snippets": buildMCPClientSnippets(r, plain),
	})
}

func (s *Server) handleRevokeMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可吊销 MCP 访问令牌")
		return
	}
	id := r.PathValue("tokenId")
	if err := s.store.RevokeMCPToken(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "revoke_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "revoke_mcp_token", "medium", clientIP(r), map[string]any{"tokenId": id})
	writeJSON(w, http.StatusOK, map[string]any{"revoked": true})
}

func (s *Server) handleListMCPAudit(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可查看 MCP 调用审计")
		return
	}
	items, err := s.store.ListMCPAuditRecords(r.Context(), 200)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleClearMCPAudit(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可清空 MCP 调用审计")
		return
	}
	if err := s.store.ClearMCPAuditRecords(r.Context()); err != nil {
		writeError(w, http.StatusInternalServerError, "clear_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"cleared": true})
}

func (s *Server) handleGetMCPClientSnippets(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可获取 MCP 客户端配置模板")
		return
	}
	writeJSON(w, http.StatusOK, buildMCPClientSnippets(r, "<QUESAIL_MCP_TOKEN>"))
}

func mcpRPCResult(id any, result map[string]any, modern bool) map[string]any {
	if modern {
		result["resultType"] = "complete"
	}
	return map[string]any{"jsonrpc": "2.0", "id": id, "result": result}
}

func mcpRPCError(id any, code int, msg string) map[string]any {
	return map[string]any{"jsonrpc": "2.0", "id": id, "error": map[string]any{"code": code, "message": msg}}
}

func (s *Server) handleMCPHTTPDelete(w http.ResponseWriter, r *http.Request) {
	if _, err := s.authenticateMCPRequest(r); err != nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", err.Error())
		return
	}
	if sid := strings.TrimSpace(r.Header.Get("Mcp-Session-Id")); sid != "" {
		mcpSessions.Lock()
		delete(mcpSessions.m, sid)
		mcpSessions.Unlock()
	}
	writeJSON(w, http.StatusOK, map[string]any{"closed": true})
}

func (s *Server) handleMCPHTTPPost(w http.ResponseWriter, r *http.Request) {
	authCtx, err := s.authenticateMCPRequest(r)
	if err != nil {
		code := http.StatusUnauthorized
		if strings.HasPrefix(err.Error(), "IP_NOT_ALLOWED:") {
			code = http.StatusForbidden
		} else if strings.HasPrefix(err.Error(), "RATE_LIMIT_EXCEEDED:") {
			code = http.StatusTooManyRequests
		}
		writeError(w, code, "mcp_auth_denied", err.Error())
		return
	}
	pol := s.loadMCPPolicy(r.Context())
	var req struct {
		JSONRPC string         `json:"jsonrpc"`
		ID      any            `json:"id"`
		Method  string         `json:"method"`
		Params  map[string]any `json:"params"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeJSON(w, http.StatusBadRequest, mcpRPCError(nil, -32700, "Parse error: "+err.Error()))
		return
	}
	if !pol.Enabled {
		writeJSON(w, http.StatusOK, mcpRPCError(req.ID, -32003, "管理员已关闭 Web MCP 服务"))
		return
	}
	meta, _ := req.Params["_meta"].(map[string]any)
	metaProto, _ := meta["io.modelcontextprotocol/protocolVersion"].(string)
	modern := metaProto != "" || req.Method == "server/discover"
	clientInfo, _ := req.Params["clientInfo"].(map[string]any)
	clientLabel := strings.TrimSpace(fmt.Sprint(firstNonEmpty(clientInfo["name"], r.Header.Get("X-MCP-Client"), r.UserAgent())))
	if len(clientLabel) > 96 {
		clientLabel = clientLabel[:96]
	}

	if req.ID == nil && strings.HasPrefix(req.Method, "notifications/") {
		w.WriteHeader(http.StatusAccepted)
		return
	}

	switch req.Method {
	case "server/discover":
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, map[string]any{
			"supportedVersions": mcpSupportedVersions,
			"capabilities":      map[string]any{"tools": map[string]any{}, "resources": map[string]any{}, "prompts": map[string]any{}},
			"_meta": map[string]any{
				"io.modelcontextprotocol/serverInfo": map[string]any{"name": "quesail-web", "version": "1.0.0"},
			},
			"instructions": "Inspect and operate on explicitly authorized SQL connections through Quesail Web (backed by C++ quesail-worker & 4-layer RBAC).",
		}, true))
	case "initialize":
		sid := db.NewUUIDv7()
		mcpSessions.Lock()
		mcpSessions.m[sid] = time.Now().UnixMilli()
		mcpSessions.Unlock()
		w.Header().Set("Mcp-Session-Id", sid)
		proto := "2025-11-25"
		if v, ok := req.Params["protocolVersion"].(string); ok && v != "" {
			proto = v
		}
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, map[string]any{
			"protocolVersion": proto,
			"capabilities":    map[string]any{"tools": map[string]any{}, "resources": map[string]any{}, "prompts": map[string]any{}},
			"serverInfo":      map[string]any{"name": "quesail-web", "version": "1.0.0"},
			"instructions":    "Quesail Web multi-tenant MCP server aligned with Desktop permissions and C++ quesail-worker.",
		}, false))
	case "ping":
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, map[string]any{}, modern))
	case "tools/list":
		maxPerm := ""
		if authCtx.token != nil {
			maxPerm = authCtx.token.MaxPermission
		}
		tools := s.visibleMCPToolDefinitions(pol, maxPerm)
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, map[string]any{"tools": tools}, modern))
	case "tools/call":
		toolName, _ := req.Params["name"].(string)
		args, _ := req.Params["arguments"].(map[string]any)
		if args == nil {
			args = map[string]any{}
		}
		resultPayload, isErr := s.executeMCPTool(r, authCtx, pol, clientLabel, toolName, args)
		rawText, _ := json.MarshalIndent(resultPayload, "", "  ")
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, map[string]any{
			"content":           []map[string]any{{"type": "text", "text": string(rawText)}},
			"structuredContent": resultPayload,
			"isError":           isErr,
		}, modern))
	case "resources/list":
		res := s.handleMCPResourcesList(r.Context(), authCtx, pol)
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, res, modern))
	case "resources/read":
		uri, _ := req.Params["uri"].(string)
		res, rpcErr := s.handleMCPResourcesRead(r.Context(), authCtx, pol, uri)
		if rpcErr != nil {
			writeJSON(w, http.StatusOK, mcpRPCError(req.ID, rpcErr.code, rpcErr.msg))
			return
		}
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, res, modern))
	case "prompts/list":
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, handleMCPPromptsList(), modern))
	case "prompts/get":
		name, _ := req.Params["name"].(string)
		pArgs, _ := req.Params["arguments"].(map[string]any)
		res, rpcErr := handleMCPPromptsGet(name, pArgs)
		if rpcErr != nil {
			writeJSON(w, http.StatusOK, mcpRPCError(req.ID, rpcErr.code, rpcErr.msg))
			return
		}
		writeJSON(w, http.StatusOK, mcpRPCResult(req.ID, res, modern))
	default:
		writeJSON(w, http.StatusOK, mcpRPCError(req.ID, -32601, "Method not found: "+req.Method))
	}
}

func firstNonEmpty(vals ...any) string {
	for _, v := range vals {
		if v == nil {
			continue
		}
		s := strings.TrimSpace(fmt.Sprint(v))
		if s != "" && s != "<nil>" {
			return s
		}
	}
	return "mcp-client"
}
