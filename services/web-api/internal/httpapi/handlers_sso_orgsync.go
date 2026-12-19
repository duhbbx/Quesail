package httpapi

import (
	"fmt"
	"net/http"
	"net/url"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) registerEnterpriseSSORoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/auth/sso/public", s.handleGetPublicEnterpriseSSO)
	mux.HandleFunc("GET /api/v1/auth/sso/im/{provider}/authorize", s.handleIMAuthorizeURL)
	mux.HandleFunc("POST /api/v1/auth/sso/im/{provider}/callback", s.handleIMCallbackLogin)
	mux.HandleFunc("GET /api/v1/auth/saml/metadata", s.handleSAMLMetadata)
	mux.HandleFunc("POST /api/v1/auth/saml/acs", s.handleSAMLACSLogin)

	mux.HandleFunc("GET /api/v1/admin/sso/enterprise", s.rbac.Middleware("settings:manage", s.handleGetEnterpriseSSOConfig))
	mux.HandleFunc("PUT /api/v1/admin/sso/enterprise", s.rbac.Middleware("settings:manage", s.handlePutEnterpriseSSOConfig))
	mux.HandleFunc("POST /api/v1/admin/org-sync/run", s.rbac.Middleware("users:manage", s.handleRunOrgSync))
	mux.HandleFunc("GET /api/v1/admin/org-sync/runs", s.rbac.Middleware("users:manage", s.handleListOrgSyncRuns))
}

func (s *Server) handleGetPublicEnterpriseSSO(w http.ResponseWriter, r *http.Request) {
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())
	samlLoginURL := ""
	if cfg.SAML.Enabled && cfg.SAML.IdPSSOURL != "" {
		samlLoginURL = cfg.SAML.IdPSSOURL
		if sep := "?"; strings.Contains(samlLoginURL, "?") {
			sep = "&"
		} else {
			_ = sep
		}
	}
	feishuURL, _ := auth.BuildIMQRAuthorizeURL("feishu", cfg, "quesail")
	dingURL, _ := auth.BuildIMQRAuthorizeURL("dingtalk", cfg, "quesail")
	wecomURL, _ := auth.BuildIMQRAuthorizeURL("wecom", cfg, "quesail")
	writeJSON(w, http.StatusOK, map[string]any{
		"feishu":   map[string]any{"enabled": cfg.Feishu.Enabled, "authorizeUrl": feishuURL},
		"dingtalk": map[string]any{"enabled": cfg.DingTalk.Enabled, "authorizeUrl": dingURL},
		"wecom":    map[string]any{"enabled": cfg.WeCom.Enabled, "authorizeUrl": wecomURL},
		"saml":     map[string]any{"enabled": cfg.SAML.Enabled, "ssoUrl": samlLoginURL, "spEntityId": cfg.SAML.SPEntityID},
	})
}

func (s *Server) handleIMAuthorizeURL(w http.ResponseWriter, r *http.Request) {
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())
	provider := r.PathValue("provider")
	state := firstString(r.URL.Query().Get("state"), db.NewUUIDv7())
	u, err := auth.BuildIMQRAuthorizeURL(provider, cfg, state)
	if err != nil {
		writeError(w, http.StatusBadRequest, "im_sso_disabled", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"provider": provider, "authorizeUrl": u, "state": state})
}

func (s *Server) handleIMCallbackLogin(w http.ResponseWriter, r *http.Request) {
	provider := strings.ToLower(strings.TrimSpace(r.PathValue("provider")))
	var req struct {
		Code       string `json:"code"`
		MockUserID string `json:"mockUserId"`
	}
	_ = decodeJSON(r, &req)
	code := firstString(req.Code, r.URL.Query().Get("code"))
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())

	var roleMap map[string]string
	var defRole string
	switch provider {
	case "feishu":
		roleMap, defRole = cfg.Feishu.DeptRoleMap, cfg.Feishu.DefaultRole
	case "dingtalk":
		roleMap, defRole = cfg.DingTalk.DeptRoleMap, cfg.DingTalk.DefaultRole
	case "wecom":
		roleMap, defRole = cfg.WeCom.DeptRoleMap, cfg.WeCom.DefaultRole
	default:
		writeError(w, http.StatusBadRequest, "unsupported_provider", "不支持的 IM 登录渠道")
		return
	}

	ext, err := auth.ExchangeIMCode(r.Context(), s.ssoHTTPClient, provider, cfg, code)
	if err != nil {
		writeError(w, http.StatusUnauthorized, "im_callback_failed", err.Error())
		return
	}
	pair, err := s.auth.LoginWithExternalIdentity(r.Context(), provider, ext, roleMap, defRole)
	if err != nil {
		writeError(w, http.StatusForbidden, "sso_login_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	_ = s.audit.Record(r.Context(), pair.User.ID, pair.User.Username, "", "", "login", "im_qr_sso_"+provider, "low", clientIP(r), nil)
	writeJSON(w, http.StatusOK, pair)
}

func (s *Server) handleSAMLMetadata(w http.ResponseWriter, r *http.Request) {
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())
	entityID := firstString(cfg.SAML.SPEntityID, "urn:quesail:sp")
	acsURL := firstString(cfg.SAML.ACSURL, "http://"+r.Host+"/api/v1/auth/saml/acs")
	xmlDoc := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8"?>
<md:EntityDescriptor xmlns:md="urn:oasis:names:tc:SAML:2.0:metadata" entityID="%s">
  <md:SPSSODescriptor AuthnRequestsSigned="false" WantAssertionsSigned="true" protocolSupportEnumeration="urn:oasis:names:tc:SAML:2.0:protocol">
    <md:AssertionConsumerService Binding="urn:oasis:names:tc:SAML:2.0:bindings:HTTP-POST" Location="%s" index="1"/>
  </md:SPSSODescriptor>
</md:EntityDescriptor>`, entityID, acsURL)
	w.Header().Set("Content-Type", "application/samlmetadata+xml; charset=utf-8")
	_, _ = w.Write([]byte(xmlDoc))
}

func (s *Server) handleSAMLACSLogin(w http.ResponseWriter, r *http.Request) {
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())
	if !cfg.SAML.Enabled {
		writeError(w, http.StatusForbidden, "saml_disabled", "SAML 2.0 单点登录尚未启用")
		return
	}
	var samlResp string
	ct := strings.ToLower(r.Header.Get("Content-Type"))
	if strings.Contains(ct, "application/json") {
		var body struct {
			SAMLResponse string `json:"samlResponse"`
		}
		if err := decodeJSON(r, &body); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
		samlResp = body.SAMLResponse
	} else {
		_ = r.ParseForm()
		samlResp = r.FormValue("SAMLResponse")
	}

	ext, err := auth.ParseSAMLResponse(samlResp, cfg.SAML.GroupAttribute)
	if err != nil {
		writeError(w, http.StatusUnauthorized, "saml_invalid", err.Error())
		return
	}
	pair, err := s.auth.LoginWithExternalIdentity(r.Context(), "saml", ext, cfg.SAML.RoleMapping, cfg.SAML.DefaultRole)
	if err != nil {
		writeError(w, http.StatusForbidden, "saml_login_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	_ = s.audit.Record(r.Context(), pair.User.ID, pair.User.Username, "", "", "login", "saml2_sso", "low", clientIP(r), nil)

	if strings.Contains(ct, "application/json") {
		writeJSON(w, http.StatusOK, pair)
		return
	}
	http.Redirect(w, r, "/login?sso_token="+url.QueryEscape(pair.AccessToken), http.StatusFound)
}

func (s *Server) handleGetEnterpriseSSOConfig(w http.ResponseWriter, r *http.Request) {
	cfg, err := s.auth.LoadEnterpriseSSOConfig(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "load_failed", err.Error())
		return
	}
	// Redact secrets in GET response.
	if cfg.Feishu.AppSecret != "" {
		cfg.Feishu.AppSecret = "********"
	}
	if cfg.DingTalk.AppSecret != "" {
		cfg.DingTalk.AppSecret = "********"
	}
	if cfg.WeCom.AppSecret != "" {
		cfg.WeCom.AppSecret = "********"
	}
	writeJSON(w, http.StatusOK, map[string]any{"config": cfg})
}

func (s *Server) handlePutEnterpriseSSOConfig(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var next auth.EnterpriseSSOConfig
	if err := decodeJSON(r, &next); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if next.Feishu.AppSecret == "********" {
		next.Feishu.AppSecret = ""
	}
	if next.DingTalk.AppSecret == "********" {
		next.DingTalk.AppSecret = ""
	}
	if next.WeCom.AppSecret == "********" {
		next.WeCom.AppSecret = ""
	}
	saved, err := s.auth.SaveEnterpriseSSOConfig(r.Context(), next)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "security", "update_enterprise_sso", "high", clientIP(r), nil)
	writeJSON(w, http.StatusOK, map[string]any{"config": saved})
}

type orgDirectoryMember struct {
	Username    string   `json:"username"`
	DisplayName string   `json:"displayName"`
	Email       string   `json:"email"`
	Departments []string `json:"departments"`
	Status      string   `json:"status"` // active | offboarded
}

func (s *Server) handleRunOrgSync(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Provider    string               `json:"provider"` // feishu | dingtalk | wecom | manual
		TriggerMode string               `json:"triggerMode"`
		Members     []orgDirectoryMember `json:"members"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	prov := firstString(strings.ToLower(strings.TrimSpace(req.Provider)), "feishu")
	cfg, _ := s.auth.LoadEnterpriseSSOConfig(r.Context())

	roleMap := cfg.Feishu.DeptRoleMap
	defRole := cfg.Feishu.DefaultRole
	switch prov {
	case "dingtalk":
		roleMap, defRole = cfg.DingTalk.DeptRoleMap, cfg.DingTalk.DefaultRole
	case "wecom":
		roleMap, defRole = cfg.WeCom.DeptRoleMap, cfg.WeCom.DefaultRole
	}

	run := db.OrgSyncRun{
		Provider:      prov,
		TriggerMode:   firstString(req.TriggerMode, "manual"),
		TotalFetched:  len(req.Members),
		Status:        "completed",
		ActorUsername: actor.User.Username,
		CreatedMs:     time.Now().UnixMilli(),
	}

	var details []string
	for _, m := range req.Members {
		uname := strings.TrimSpace(m.Username)
		if uname == "" {
			continue
		}
		if strings.EqualFold(m.Status, "offboarded") || strings.EqualFold(m.Status, "resigned") {
			u, err := s.store.GetUserByUsername(r.Context(), uname)
			if err == nil {
				if cfg.OrgSync.AutoRevokeGrantsOnOffboard {
					gCnt, sCnt, rErr := s.store.RevokeAllUserAccessForOffboard(r.Context(), u.ID)
					if rErr == nil {
						run.DisabledUsers++
						run.RevokedGrants += gCnt
						run.RevokedSessions += sCnt
						details = append(details, fmt.Sprintf("离职回收 %s: 清理授权 %d 条, 终止提权会话 %d 个", uname, gCnt, sCnt))
					}
				}
			}
			continue
		}

		ext := auth.ExternalIdentity{
			Username:    uname,
			DisplayName: firstString(m.DisplayName, uname),
			Email:       m.Email,
			Groups:      m.Departments,
		}
		cr, upd, _, uErr := s.auth.UpsertOrgDirectoryUser(r.Context(), prov, ext, roleMap, defRole, cfg.OrgSync.AutoCreateUsers)
		if uErr == nil {
			if cr {
				run.CreatedUsers++
			}
			if upd {
				run.UpdatedUsers++
			}
		}
	}

	run.Detail = strings.Join(details, "\n")
	saved, err := s.store.RecordOrgSyncRun(r.Context(), run)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "security", "org_sync_run", "medium", clientIP(r), map[string]any{
		"provider": prov, "disabled": saved.DisabledUsers, "revokedGrants": saved.RevokedGrants,
	})
	writeJSON(w, http.StatusOK, map[string]any{"run": saved})
}

func (s *Server) handleListOrgSyncRuns(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListOrgSyncRuns(r.Context(), 50)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}
