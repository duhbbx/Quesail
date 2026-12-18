package httpapi

import (
	"fmt"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func tfSlug(s string) string {
	var b strings.Builder
	for _, r := range strings.ToLower(strings.TrimSpace(s)) {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') {
			b.WriteRune(r)
		} else {
			b.WriteByte('_')
		}
	}
	out := strings.Trim(b.String(), "_")
	if out == "" {
		return "res"
	}
	if out[0] >= '0' && out[0] <= '9' {
		return "r_" + out
	}
	return out
}

func hclStr(v string) string {
	esc := strings.NewReplacer(`\`, `\\`, `"`, `\"`, "\n", `\n`).Replace(v)
	return `"` + esc + `"`
}

func (s *Server) handleExportTerraformHCL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	projects, _ := s.store.ListProjects(r.Context(), "", 0)
	envPolicies, _ := s.store.ListEnvPolicies(r.Context())
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	roles, _ := s.store.ListRoles(r.Context())
	pamPolicies, _ := s.store.ListPamPolicies(r.Context())

	var mainTF strings.Builder
	var varsTF strings.Builder

	mainTF.WriteString(`terraform {
  required_providers {
    quesail = {
      source  = "quesail/quesail"
      version = ">= 0.1.0"
    }
  }
}

provider "quesail" {
  endpoint = var.quesail_endpoint
  token    = var.quesail_api_token
}

`)

	varsTF.WriteString(`variable "quesail_endpoint" {
  type        = string
  description = "Quesail Web control-plane base URL"
  default     = "http://127.0.0.1:8080/api/v1"
}

variable "quesail_api_token" {
  type        = string
  sensitive   = true
  description = "Quesail API Bearer token (never commit real secrets)"
}

`)

	for _, prj := range projects {
		slug := tfSlug(firstString(prj.ProjCode, prj.ID))
		mainTF.WriteString(fmt.Sprintf(`resource "quesail_project" "%s" {
  proj_code   = %s
  proj_name   = %s
  description = %s
}

`, slug, hclStr(prj.ProjCode), hclStr(prj.ProjName), hclStr(prj.Remark)))
	}

	for _, ep := range envPolicies {
		slug := tfSlug(ep.EnvTier)
		mainTF.WriteString(fmt.Sprintf(`resource "quesail_env_policy" "%s" {
  env_tier         = %s
  watermark_on     = %t
  require_ticket   = %t
  allow_direct_ddl = %t
  export_row_cap   = %d
}

`, slug, hclStr(ep.EnvTier), ep.WatermarkOn, ep.RequireTicket, ep.AllowDirectDDL, ep.ExportRowCap))
	}

	for _, rl := range roles {
		if rl.IsBuiltin {
			continue
		}
		slug := tfSlug(rl.RoleCode)
		mainTF.WriteString(fmt.Sprintf(`resource "quesail_role" "%s" {
  role_code = %s
  role_name = %s
}

`, slug, hclStr(rl.RoleCode), hclStr(rl.RoleName)))
	}

	for _, a := range assets {
		slug := tfSlug(a.AssetName) + "_" + a.ID[:6]
		varName := "asset_pw_" + slug
		varsTF.WriteString(fmt.Sprintf(`variable "%s" {
  type        = string
  sensitive   = true
  default     = ""
  description = "Inject password via TF_VAR_%s at apply time"
}

`, varName, varName))

		mainTF.WriteString(fmt.Sprintf(`resource "quesail_asset" "%s" {
  project_id = %s
  asset_name = %s
  asset_kind = %s
  driver_key = %s
  env_tier   = %s
  host       = %s
  port       = %d
  db_name    = %s
  username   = %s
  password   = var.%s
}

`, slug, hclStr(a.ProjectID), hclStr(a.AssetName), hclStr(a.AssetKind), hclStr(a.DriverKey), hclStr(a.EnvTier), hclStr(a.Host), a.Port, hclStr(a.DBName), hclStr(a.Username), varName))
	}

	for _, pp := range pamPolicies {
		slug := "pam_" + pp.ID[:8]
		mainTF.WriteString(fmt.Sprintf(`resource "quesail_pam_policy" "%s" {
  asset_id        = %s
  account_name    = %s
  rotation_days   = %d
  password_length = %d
  kick_sessions   = %t
  enabled         = %t
}

`, slug, hclStr(pp.AssetID), hclStr(pp.AccountName), pp.RotationDays, pp.PasswordLength, pp.KickSessions, pp.Enabled))
	}

	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "iac", "export_terraform_hcl", "medium", clientIP(r), map[string]any{
			"assets":   len(assets),
			"projects": len(projects),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"mainTf":      mainTF.String(),
		"variablesTf": varsTF.String(),
		"counts": map[string]int{
			"projects":    len(projects),
			"envPolicies": len(envPolicies),
			"assets":      len(assets),
			"pamPolicies": len(pamPolicies),
		},
	})
}
