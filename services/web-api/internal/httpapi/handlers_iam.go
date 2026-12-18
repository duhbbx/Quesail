package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"math"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/sshproxy"
)

func (s *Server) handleListUsers(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 50)
	var activePtr *bool
	if raw := r.URL.Query().Get("active"); raw != "" {
		b := raw == "true" || raw == "1"
		activePtr = &b
	}
	users, err := s.store.ListUsers(r.Context(), r.URL.Query().Get("username"), activePtr, limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": users})
}

func (s *Server) handleCreateUser(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Username    string   `json:"username"`
		DisplayName string   `json:"displayName"`
		Email       string   `json:"email"`
		Password    string   `json:"password"`
		AuthSource  string   `json:"authSource"`
		MustResetPw *bool    `json:"mustResetPw"`
		RoleIDs     []string `json:"roleIds"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Username) == "" {
		writeError(w, http.StatusBadRequest, "invalid_username", "用户名不能为空")
		return
	}
	normEmail, err := auth.ValidateEmail(req.Email)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_email", err.Error())
		return
	}
	if req.DisplayName == "" {
		req.DisplayName = req.Username
	}
	source := strings.ToLower(strings.TrimSpace(req.AuthSource))
	if source == "" {
		source = "local"
	}

	var pwHash string
	var generatedPw string
	if source == "local" {
		rawPw := req.Password
		if strings.TrimSpace(rawPw) == "" {
			var err error
			generatedPw, err = auth.GenerateComplexInitialPassword(16)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "gen_password_failed", err.Error())
				return
			}
			rawPw = generatedPw
		} else if err := auth.ValidatePasswordComplexity(rawPw); err != nil {
			writeError(w, http.StatusBadRequest, "weak_password", err.Error())
			return
		}
		var err error
		pwHash, err = auth.HashPassword(rawPw)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "hash_failed", err.Error())
			return
		}
	}
	mustReset := source == "local"
	if req.MustResetPw != nil {
		mustReset = *req.MustResetPw
	}

	u, err := s.store.CreateUser(r.Context(), db.User{
		Username:    strings.TrimSpace(req.Username),
		DisplayName: req.DisplayName,
		Email:       normEmail,
		PwHash:      pwHash,
		AuthSource:  source,
		IsActive:    true,
		MustResetPw: mustReset,
	}, req.RoleIDs)
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusConflict, "user_exists", "用户名已存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "create_user", "medium", clientIP(r), map[string]any{"targetUser": u.Username})
	one := []db.User{u}
	_ = s.store.PopulateUsersRoles(r.Context(), one)
	u = one[0]
	resp := map[string]any{"user": u}
	if generatedPw != "" {
		resp["initialPassword"] = generatedPw
	}
	writeJSON(w, http.StatusCreated, resp)
}

func (s *Server) handleUpdateUser(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	userID := r.PathValue("userId")
	u, err := s.store.GetUserByID(r.Context(), userID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "用户不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}

	var req struct {
		DisplayName   *string  `json:"displayName"`
		Email         *string  `json:"email"`
		IsActive      *bool    `json:"isActive"`
		MustResetPw   *bool    `json:"mustResetPw"`
		Unlock        bool     `json:"unlock"`
		ResetPassword string   `json:"resetPassword"`
		RoleIDs       []string `json:"roleIds"`
		ReplaceRoles  bool     `json:"replaceRoles"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.DisplayName != nil {
		u.DisplayName = *req.DisplayName
	}
	if req.Email != nil {
		normEmail, err := auth.ValidateEmail(*req.Email)
		if err != nil {
			writeError(w, http.StatusBadRequest, "invalid_email", err.Error())
			return
		}
		u.Email = normEmail
	}
	if req.IsActive != nil {
		u.IsActive = *req.IsActive
	}
	if req.MustResetPw != nil {
		u.MustResetPw = *req.MustResetPw
	}
	if req.Unlock {
		u.FailAttempts = 0
		u.LockedUntilMs = 0
	}
	if req.ResetPassword != "" {
		if err := auth.ValidatePasswordComplexity(req.ResetPassword); err != nil {
			writeError(w, http.StatusBadRequest, "weak_password", err.Error())
			return
		}
		h, err := auth.HashPassword(req.ResetPassword)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "hash_failed", err.Error())
			return
		}
		u.PwHash = h
		if req.MustResetPw == nil {
			u.MustResetPw = true
		}
	}
	replaceFlag := req.ReplaceRoles || req.RoleIDs != nil
	if err := s.store.UpdateUser(r.Context(), u, req.RoleIDs, replaceFlag); err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "update_user", "medium", clientIP(r), map[string]any{"targetUserId": u.ID})
	one := []db.User{u}
	_ = s.store.PopulateUsersRoles(r.Context(), one)
	u = one[0]
	if !u.IsActive && s.events != nil {
		s.events.PublishToUser(u.ID, "auth.revoked", map[string]any{"reason": "account_disabled"})
	}
	writeJSON(w, http.StatusOK, map[string]any{"user": u})
}

func (s *Server) handleListRoles(w http.ResponseWriter, r *http.Request) {
	roles, err := s.store.ListRoles(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": roles})
}

func (s *Server) handleCreateRole(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		RoleCode string             `json:"roleCode"`
		RoleName string             `json:"roleName"`
		Perms    db.RolePermissions `json:"perms"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	role, err := s.store.CreateRole(r.Context(), db.Role{
		RoleCode: strings.TrimSpace(req.RoleCode),
		RoleName: strings.TrimSpace(req.RoleName),
		Perms:    req.Perms,
	})
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusConflict, "role_exists", "角色编码已存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "create_role", "high", clientIP(r), map[string]any{"roleCode": role.RoleCode})
	writeJSON(w, http.StatusCreated, map[string]any{"role": role})
}

func (s *Server) handleUpdateRole(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	roleID := r.PathValue("roleId")
	existing, err := s.store.GetRoleByID(r.Context(), roleID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "角色不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if existing.IsBuiltin && existing.RoleCode == "super_admin" {
		writeError(w, http.StatusForbidden, "builtin_protected", "内置超级管理员角色不可修改")
		return
	}
	var req struct {
		RoleName string              `json:"roleName"`
		Perms    *db.RolePermissions `json:"perms"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.RoleName != "" {
		existing.RoleName = req.RoleName
	}
	if req.Perms != nil {
		existing.Perms = *req.Perms
	}
	if err := s.store.UpdateRole(r.Context(), existing); err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "update_role", "high", clientIP(r), map[string]any{"roleId": existing.ID})
	writeJSON(w, http.StatusOK, map[string]any{"role": existing})
}

func (s *Server) handleListProjects(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	filterUID := p.User.ID
	if p.IsSuperAdmin {
		filterUID = ""
	}
	projs, err := s.store.ListProjects(r.Context(), filterUID, time.Now().UnixMilli())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": projs})
}

func (s *Server) handleCreateProject(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		ProjCode string              `json:"projCode"`
		ProjName string              `json:"projName"`
		Remark   string              `json:"remark"`
		Members  []db.ProjectMember  `json:"members"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	proj, err := s.store.CreateProject(r.Context(), db.Project{
		ProjCode: strings.TrimSpace(req.ProjCode),
		ProjName: strings.TrimSpace(req.ProjName),
		Remark:   req.Remark,
	}, req.Members)
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusConflict, "project_exists", "项目编码已存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "create_project", "medium", clientIP(r), map[string]any{"projCode": proj.ProjCode})
	writeJSON(w, http.StatusCreated, map[string]any{"project": proj})
}

func (s *Server) handleListEnvPolicies(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListEnvPolicies(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	for i := range items {
		items[i].ForbidSelfApproval = extractForbidSelfApproval(items[i].PolicyJSON)
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func extractForbidSelfApproval(raw json.RawMessage) bool {
	if len(bytes.TrimSpace(raw)) == 0 {
		return false
	}
	var p struct {
		ForbidSelfApproval bool `json:"forbidSelfApproval"`
	}
	if json.Unmarshal(raw, &p) != nil {
		return false
	}
	return p.ForbidSelfApproval
}

func setEnvPolicyForbidSelfApproval(raw json.RawMessage, forbid bool) json.RawMessage {
	var root map[string]any
	if len(bytes.TrimSpace(raw)) > 0 {
		_ = json.Unmarshal(raw, &root)
	}
	if root == nil {
		root = map[string]any{}
	}
	root["forbidSelfApproval"] = forbid
	encoded, err := json.Marshal(root)
	if err != nil {
		return raw
	}
	return encoded
}

func clampWatermarkInt(v any, def, minVal, maxVal int) int {
	var parsed float64
	switch n := v.(type) {
	case float64:
		parsed = n
	case int:
		parsed = float64(n)
	case int64:
		parsed = float64(n)
	default:
		return def
	}
	if math.IsNaN(parsed) || math.IsInf(parsed, 0) {
		return def
	}
	iv := int(math.Round(parsed))
	if iv < minVal {
		return minVal
	}
	if iv > maxVal {
		return maxVal
	}
	return iv
}

func sanitizeEnvPolicyWatermarkJSON(raw json.RawMessage) json.RawMessage {
	trimmed := bytes.TrimSpace(raw)
	if len(trimmed) == 0 || bytes.Equal(trimmed, []byte("null")) {
		return json.RawMessage(`{}`)
	}
	var root map[string]any
	if err := json.Unmarshal(trimmed, &root); err != nil || root == nil {
		return json.RawMessage(`{}`)
	}
	if wmRaw, ok := root["watermark"]; ok {
		if wmMap, ok := wmRaw.(map[string]any); ok {
			opacity := 0.08
			if v, exists := wmMap["opacity"]; exists {
				if f, ok := v.(float64); ok && !math.IsNaN(f) && !math.IsInf(f, 0) {
					if f < 0.02 {
						opacity = 0.02
					} else if f > 0.45 {
						opacity = 0.45
					} else {
						opacity = math.Round(f*100) / 100
					}
				}
			}
			tone := "danger"
			if tStr, ok := wmMap["tone"].(string); ok {
				switch strings.ToLower(strings.TrimSpace(tStr)) {
				case "danger", "warning", "accent", "neutral":
					tone = strings.ToLower(strings.TrimSpace(tStr))
				}
			}
			showUserAsset := true
			if b, ok := wmMap["showUserAsset"].(bool); ok {
				showUserAsset = b
			}
			showTimestamp := true
			if b, ok := wmMap["showTimestamp"].(bool); ok {
				showTimestamp = b
			}
			root["watermark"] = map[string]any{
				"opacity":       opacity,
				"fontSize":      clampWatermarkInt(wmMap["fontSize"], 13, 10, 32),
				"fontWeight":    clampWatermarkInt(wmMap["fontWeight"], 600, 300, 900),
				"rotate":        clampWatermarkInt(wmMap["rotate"], -24, -90, 90),
				"gapX":          clampWatermarkInt(wmMap["gapX"], 140, 40, 400),
				"gapY":          clampWatermarkInt(wmMap["gapY"], 120, 40, 400),
				"zIndex":        clampWatermarkInt(wmMap["zIndex"], 20, 1, 100),
				"tone":          tone,
				"showUserAsset": showUserAsset,
				"showTimestamp": showTimestamp,
			}
		}
	}
	encoded, err := json.Marshal(root)
	if err != nil {
		return json.RawMessage(`{}`)
	}
	return encoded
}

func (s *Server) handleUpsertEnvPolicy(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		db.EnvPolicy
		ForbidSelfApproval *bool `json:"forbidSelfApproval"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.EnvTier == "" {
		writeError(w, http.StatusBadRequest, "missing_env_tier", "envTier 不能为空")
		return
	}
	req.WatermarkText = truncateRunes(strings.TrimSpace(req.WatermarkText), 128)
	trimmedPolicy := bytes.TrimSpace(req.PolicyJSON)
	if len(trimmedPolicy) == 0 || bytes.Equal(trimmedPolicy, []byte("null")) {
		if existing, err := s.store.GetEnvPolicy(r.Context(), req.EnvTier); err == nil && len(bytes.TrimSpace(existing.PolicyJSON)) > 0 {
			req.PolicyJSON = sanitizeEnvPolicyWatermarkJSON(existing.PolicyJSON)
		} else {
			req.PolicyJSON = json.RawMessage(`{}`)
		}
	} else {
		req.PolicyJSON = sanitizeEnvPolicyWatermarkJSON(trimmedPolicy)
	}
	if req.ForbidSelfApproval != nil {
		req.PolicyJSON = setEnvPolicyForbidSelfApproval(req.PolicyJSON, *req.ForbidSelfApproval)
	}
	saved, err := s.store.UpsertEnvPolicy(r.Context(), req.EnvPolicy)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	saved.ForbidSelfApproval = extractForbidSelfApproval(saved.PolicyJSON)
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", saved.EnvTier, "rbac", "update_env_policy", "high", clientIP(r), map[string]any{
		"forbidSelfApproval": saved.ForbidSelfApproval,
	})
	if s.events != nil {
		s.events.Broadcast("env_policies.updated", map[string]any{
			"envTier": saved.EnvTier,
			"policy":  saved,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"policy": saved})
}

func (s *Server) handleListSSHRules(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListSSHCmdRules(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveSSHRule(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req db.SSHCmdRule
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	saved, err := s.store.SaveSSHCmdRule(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", saved.EnvTier, "ssh_cmd", "save_ssh_rule", "high", clientIP(r), map[string]any{"ruleName": saved.RuleName})
	writeJSON(w, http.StatusCreated, map[string]any{"rule": saved})
}

func sanitizeAssetForPrincipal(a db.Asset, p *rbac.Principal) db.Asset {
	if a.HideEndpoint && !rbac.CanManageAllAssets(p) {
		a.Host = ""
		a.Port = 0
		a.Username = ""
		a.JumpProfileID = ""
		a.EndpointHidden = true
	}
	if !rbac.CanManageAllAssets(p) && len(a.GrantedScopes) > 0 {
		hasWildcard := false
		grantedDBs := make([]string, 0, len(a.GrantedScopes))
		for _, sc := range a.GrantedScopes {
			dbPat := strings.TrimSpace(sc.DatabaseName)
			if dbPat == "*" {
				hasWildcard = true
				break
			}
			if dbPat != "" {
				grantedDBs = append(grantedDBs, dbPat)
			}
		}
		if !hasWildcard && len(grantedDBs) > 0 {
			if a.DBName == "" || !rbac.MatchWildcardList(a.DBName, grantedDBs) {
				preferred := ""
				for _, d := range grantedDBs {
					if !strings.Contains(d, "*") {
						preferred = d
						break
					}
				}
				if preferred == "" {
					preferred = grantedDBs[0]
				}
				a.DBName = preferred
			}
		}
	}
	return a
}

func (s *Server) handleListAssets(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	envTier := r.URL.Query().Get("envTier")

	var items []db.Asset
	var scopeMap map[string][]db.AssetGrantScope
	if rbac.CanManageAllAssets(p) {
		all, err := s.store.ListAssets(r.Context(), nil, envTier)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		items = all
	} else {
		projIDs, err := s.rbac.AccessibleProjectIDs(r.Context(), p)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		grantAssetIDs, gScopes, err := s.rbac.AccessibleAssetIDsFromGrants(r.Context(), p)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		scopeMap = gScopes

		seen := make(map[string]struct{})
		if len(projIDs) > 0 {
			projAssets, err := s.store.ListAssets(r.Context(), projIDs, envTier)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
				return
			}
			for _, a := range projAssets {
				if _, ok := seen[a.ID]; !ok {
					seen[a.ID] = struct{}{}
					items = append(items, a)
				}
			}
		}
		if len(grantAssetIDs) > 0 {
			grantAssets, err := s.store.ListAssetsByIDs(r.Context(), grantAssetIDs, envTier)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
				return
			}
			for _, a := range grantAssets {
				if _, ok := seen[a.ID]; !ok {
					seen[a.ID] = struct{}{}
					items = append(items, a)
				}
			}
		}
	}

	driverLookup := drivers.BuildAssetDriverMap(s.cfg.DriversDir)
	for i := range items {
		if scopeMap != nil {
			if scopes, ok := scopeMap[items[i].ID]; ok {
				items[i].GrantedScopes = scopes
			}
		}
		items[i] = sanitizeAssetForPrincipal(items[i], p)
		items[i].DriverInfo = driverLookup(items[i].AssetKind, items[i].DriverKey)
		if cachedDiag, ok := s.assetDiagCache.Load(items[i].ID); ok {
			items[i].LastDiag = cachedDiag
		}
	}
	if items == nil {
		items = []db.Asset{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

type assetUpsertRequest struct {
	ProjectID     string            `json:"projectId"`
	AssetName     string            `json:"assetName"`
	AssetKind     string            `json:"assetKind"`
	DriverKey     string            `json:"driverKey"`
	EnvTier       string            `json:"envTier"`
	Host          string            `json:"host"`
	Port          int               `json:"port"`
	DBName        string            `json:"dbName"`
	Username      string            `json:"username"`
	Password      string            `json:"password"`
	PrivateKey    string            `json:"privateKey"`
	Passphrase    string            `json:"passphrase"`
	Token         string            `json:"token"`
	Options       map[string]string `json:"options"`
	ReadOnly      *bool             `json:"readOnly"`
	RecEnabled    *int              `json:"recEnabled"`
	NetworkZoneID   string            `json:"networkZoneId"`
	JumpProfileID   string            `json:"jumpProfileId"`
	HideEndpoint    *bool             `json:"hideEndpoint"`
	ClearPassword   bool              `json:"clearPassword"`
	ClearPrivateKey bool              `json:"clearPrivateKey"`
}

func (s *Server) handleCreateAsset(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req assetUpsertRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.AssetKind == "ssh" || req.DriverKey == "ssh" {
		req.DBName = ""
		if req.Port <= 0 {
			req.Port = 22
		}
	}
	trimmedKey := strings.TrimSpace(req.PrivateKey)
	if trimmedKey != "" {
		if err := sshproxy.ValidatePrivateKey(trimmedKey, req.Passphrase); err != nil {
			writeError(w, http.StatusBadRequest, "invalid_private_key", err.Error())
			return
		}
		trimmedKey += "\n"
	}
	sec := crypto.SecretBlob{
		Password:   req.Password,
		PrivateKey: trimmedKey,
		Passphrase: req.Passphrase,
		Token:      req.Token,
		Options:    req.Options,
	}
	var secretBlob string
	if sec.HasCredentials() || len(sec.Options) > 0 {
		var err error
		secretBlob, err = s.vault.EncryptJSON(sec)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
	}
	readOnly := false
	if req.ReadOnly != nil {
		readOnly = *req.ReadOnly
	} else if req.EnvTier == "prod" {
		readOnly = true
	}
	recEnabled := -1
	if req.RecEnabled != nil {
		recEnabled = *req.RecEnabled
	}
	asset, err := s.store.CreateAsset(r.Context(), db.Asset{
		ProjectID:     req.ProjectID,
		AssetName:     req.AssetName,
		AssetKind:     req.AssetKind,
		DriverKey:     req.DriverKey,
		EnvTier:       req.EnvTier,
		Host:          req.Host,
		Port:          req.Port,
		DBName:        req.DBName,
		Username:      req.Username,
		SecretBlob:    secretBlob,
		ReadOnly:      readOnly,
		RecEnabled:    recEnabled,
		NetworkZoneID: req.NetworkZoneID,
		JumpProfileID: req.JumpProfileID,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	hide := asset.EnvTier == "prod"
	if req.HideEndpoint != nil {
		hide = *req.HideEndpoint
	}
	if err := s.store.SetAssetHideEndpoint(r.Context(), asset.ID, hide); err != nil {
		writeError(w, http.StatusInternalServerError, "privacy_save_failed", err.Error())
		return
	}
	asset.HideEndpoint = hide
	asset.HasSecret = asset.SecretBlob != ""
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "rbac", "create_asset", "medium", clientIP(r), map[string]any{"assetName": asset.AssetName})
	writeJSON(w, http.StatusCreated, map[string]any{"asset": asset})
}

func (s *Server) handleImportQuesailConnections(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req QuesailImportRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	res, err := ImportQuesailConnections(r.Context(), s.store, req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "import_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "asset", "import_quesail_connections", "medium", clientIP(r), res)
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleUpdateAsset(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	assetID := r.PathValue("assetId")
	existing, err := s.store.GetAssetByID(r.Context(), assetID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "资产不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var req assetUpsertRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.AssetName != "" {
		existing.AssetName = req.AssetName
	}
	if req.ProjectID != "" {
		existing.ProjectID = req.ProjectID
	}
	if req.AssetKind != "" {
		existing.AssetKind = req.AssetKind
	}
	if req.DriverKey != "" {
		existing.DriverKey = req.DriverKey
	}
	if req.EnvTier != "" {
		existing.EnvTier = req.EnvTier
	}
	if req.Host != "" {
		existing.Host = req.Host
	}
	if req.Port > 0 {
		existing.Port = req.Port
	}
	if existing.AssetKind == "ssh" || existing.DriverKey == "ssh" {
		existing.DBName = ""
		if existing.Port <= 0 {
			existing.Port = 22
		}
	} else if req.DBName != "" {
		existing.DBName = req.DBName
	}
	if req.Username != "" {
		existing.Username = req.Username
	}
	if req.ReadOnly != nil {
		existing.ReadOnly = *req.ReadOnly
	}
	if req.RecEnabled != nil {
		existing.RecEnabled = *req.RecEnabled
	}
	if req.NetworkZoneID != "" {
		existing.NetworkZoneID = req.NetworkZoneID
	}
	if req.JumpProfileID != "" {
		existing.JumpProfileID = req.JumpProfileID
	}
	trimmedKey := strings.TrimSpace(req.PrivateKey)
	hasSecretChanges := req.Password != "" ||
		trimmedKey != "" ||
		req.Passphrase != "" ||
		req.Token != "" ||
		len(req.Options) > 0 ||
		req.ClearPassword ||
		req.ClearPrivateKey
	if hasSecretChanges {
		var sec crypto.SecretBlob
		if existing.SecretBlob != "" {
			// Best-effort decrypt: if master key rotated, allow saving fresh credentials without blocking.
			_ = s.vault.DecryptJSON(existing.SecretBlob, &sec)
		}
		if req.ClearPassword {
			sec.Password = ""
		}
		if req.Password != "" {
			sec.Password = req.Password
		}
		if req.ClearPrivateKey {
			sec.PrivateKey = ""
			sec.Passphrase = ""
		}
		if trimmedKey != "" {
			sec.PrivateKey = trimmedKey + "\n"
		}
		if req.Passphrase != "" {
			sec.Passphrase = req.Passphrase
		}
		if req.Token != "" {
			sec.Token = req.Token
		}
		if len(req.Options) > 0 {
			if sec.Options == nil {
				sec.Options = make(map[string]string, len(req.Options))
			}
			for k, v := range req.Options {
				trimmedVal := strings.TrimSpace(v)
				if trimmedVal == "" {
					delete(sec.Options, k)
				} else {
					sec.Options[k] = trimmedVal
				}
			}
		}
		if sec.PrivateKey != "" && (trimmedKey != "" || req.Passphrase != "") {
			if err := sshproxy.ValidatePrivateKey(sec.PrivateKey, sec.Passphrase); err != nil {
				writeError(w, http.StatusBadRequest, "invalid_private_key", err.Error())
				return
			}
		}
		if sec.HasCredentials() || len(sec.Options) > 0 {
			blob, err := s.vault.EncryptJSON(sec)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
				return
			}
			existing.SecretBlob = blob
		} else {
			existing.SecretBlob = ""
		}
	}
	existing.HasSecret = existing.SecretBlob != ""
	if err := s.store.UpdateAsset(r.Context(), existing); err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	if req.HideEndpoint != nil {
		if err := s.store.SetAssetHideEndpoint(r.Context(), existing.ID, *req.HideEndpoint); err != nil {
			writeError(w, http.StatusInternalServerError, "privacy_save_failed", err.Error())
			return
		}
		existing.HideEndpoint = *req.HideEndpoint
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, existing.ID, existing.EnvTier, "rbac", "update_asset", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusOK, map[string]any{"asset": existing})
}

func (s *Server) handleDeleteAsset(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	assetID := r.PathValue("assetId")
	if err := s.store.DeleteAsset(r.Context(), assetID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "资产不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, assetID, "", "rbac", "delete_asset", "high", clientIP(r), nil)
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) loadAuthorizedAssetScope(w http.ResponseWriter, r *http.Request, assetID, database, schema, table string) (db.Asset, bool) {
	p, _ := rbac.FromContext(r.Context())
	asset, err := s.store.GetAssetByID(r.Context(), assetID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "资产不存在")
		return db.Asset{}, false
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return db.Asset{}, false
	}
	allowed, err := s.rbac.CanAccessAssetScope(r.Context(), p, asset, database, schema, table)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "rbac_error", err.Error())
		return db.Asset{}, false
	}
	if !allowed {
		writeError(w, http.StatusForbidden, "asset_forbidden", "无权访问该资产或授权已过期")
		return db.Asset{}, false
	}
	return asset, true
}

func (s *Server) loadAuthorizedAsset(w http.ResponseWriter, r *http.Request, assetID, database, table string) (db.Asset, bool) {
	return s.loadAuthorizedAssetScope(w, r, assetID, database, "", table)
}

func firstString(a, b string) string {
	if a != "" {
		return a
	}
	return b
}

// Keep unused context/json import clean if compiler checks.
var _ = context.Background
var _ = json.Marshal
