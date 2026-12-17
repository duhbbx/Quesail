package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"time"
)

// SeedDefaults inserts the 5 built-in RBAC roles, 3 env_policy rows (dev/test/prod),
// and default high-risk ssh_cmd_rule entries idempotently.
func (s *Store) SeedDefaults(ctx context.Context) error {
	now := time.Now().UnixMilli()
	if err := s.seedRoles(ctx, now); err != nil {
		return err
	}
	if err := s.seedEnvPolicies(ctx, now); err != nil {
		return err
	}
	if err := s.seedSSHCmdRules(ctx); err != nil {
		return err
	}
	return nil
}

func (s *Store) seedRoles(ctx context.Context, now int64) error {
	defaultMasking := []PiiMaskRuleSpec{
		{ID: "pii_mobile", Name: "手机号脱敏", Kind: "mobile_phone", ColumnNamePattern: "(?i)(phone|mobile|tel)", KeepPrefix: 3, KeepSuffix: 4, MaskChar: "*", Enabled: true},
		{ID: "pii_idcard", Name: "身份证号脱敏", Kind: "id_card", ColumnNamePattern: "(?i)(id_card|idcard|ssn)", KeepPrefix: 4, KeepSuffix: 4, MaskChar: "*", Enabled: true},
		{ID: "pii_email", Name: "邮箱脱敏", Kind: "email", ColumnNamePattern: "(?i)(email|mail)", KeepPrefix: 2, KeepSuffix: 0, MaskChar: "*", Enabled: true},
		{ID: "pii_bank", Name: "银行卡脱敏", Kind: "bank_card", ColumnNamePattern: "(?i)(bank|card_no|iban)", KeepPrefix: 4, KeepSuffix: 4, MaskChar: "*", Enabled: true},
		{ID: "pii_secret", Name: "密钥令牌脱敏", Kind: "secret_token", ColumnNamePattern: "(?i)(secret|token|password|api_key)", KeepPrefix: 2, KeepSuffix: 2, MaskChar: "*", Enabled: true},
	}

	roles := []Role{
		{
			RoleCode:  "super_admin",
			RoleName:  "超级管理员",
			IsBuiltin: true,
			Perms: RolePermissions{
				Menus: []string{"workbench", "tickets", "workflows", "ssh", "sftp", "server_ops", "inspections", "diagnostics", "audit", "assets", "projects", "users", "roles", "policies", "settings"},
				Capabilities: []string{
					"users:manage", "roles:manage", "projects:manage", "assets:manage", "policies:manage",
					"workflows:manage", "audit:read", "inspections:manage", "ssh_rules:manage", "settings:manage",
					"ai:configure", "query:read", "query:write_direct", "export:direct", "ticket:submit_sql", "ticket:submit_export",
					"ticket:submit_perm", "ticket:approve", "ticket:execute", "ssh:connect", "sftp:read",
					"sftp:write", "sftp:delete", "server_ops:read", "server_ops:control", "diagnostics:read", "diagnostics:kill_session",
				},
			},
		},
		{
			RoleCode:  "dba",
			RoleName:  "数据库管理员",
			IsBuiltin: true,
			Perms: RolePermissions{
				Menus: []string{"workbench", "tickets", "workflows", "ssh", "sftp", "server_ops", "inspections", "diagnostics", "audit", "assets", "policies"},
				Capabilities: []string{
					"assets:manage", "policies:manage", "workflows:manage", "audit:read", "inspections:manage", "ssh_rules:manage",
					"query:read", "query:write_direct", "export:direct", "ticket:submit_sql", "ticket:submit_export",
					"ticket:submit_perm", "ticket:approve", "ticket:execute", "ssh:connect", "sftp:read",
					"sftp:write", "sftp:delete", "server_ops:read", "server_ops:control", "diagnostics:read", "diagnostics:kill_session",
				},
			},
		},
		{
			RoleCode:  "reviewer",
			RoleName:  "审批人",
			IsBuiltin: true,
			Perms: RolePermissions{
				Menus:        []string{"workbench", "tickets", "inspections", "diagnostics", "audit"},
				Capabilities: []string{"query:read", "ticket:submit_sql", "ticket:submit_export", "ticket:submit_perm", "ticket:approve", "diagnostics:read", "audit:read"},
				MaskingRules: defaultMasking,
			},
		},
		{
			RoleCode:  "developer",
			RoleName:  "研发工程师",
			IsBuiltin: true,
			Perms: RolePermissions{
				Menus:        []string{"workbench", "tickets", "ssh", "sftp", "server_ops", "diagnostics"},
				Capabilities: []string{"query:read", "export:direct", "ticket:submit_sql", "ticket:submit_export", "ticket:submit_perm", "ssh:connect", "sftp:read", "sftp:write", "server_ops:read", "diagnostics:read"},
				MaskingRules: defaultMasking,
			},
		},
		{
			RoleCode:  "auditor",
			RoleName:  "安全审计员",
			IsBuiltin: true,
			Perms: RolePermissions{
				Menus:        []string{"audit", "tickets", "inspections"},
				Capabilities: []string{"audit:read", "diagnostics:read"},
				MaskingRules: defaultMasking,
			},
		},
	}

	for _, r := range roles {
		var existing string
		err := s.queryRow(ctx, "SELECT id FROM sys_role WHERE role_code = ?", r.RoleCode).Scan(&existing)
		if err == nil {
			continue
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		raw, err := json.Marshal(r.Perms)
		if err != nil {
			return err
		}
		if _, err := s.execWrite(ctx,
			"INSERT INTO sys_role (id, role_code, role_name, is_builtin, perms_json, created_ms, updated_ms) VALUES (?, ?, ?, ?, ?, ?, ?)",
			NewUUIDv7(), r.RoleCode, r.RoleName, boolToSmallInt(r.IsBuiltin), string(raw), now, now,
		); err != nil {
			return err
		}
	}
	return nil
}

func (s *Store) seedEnvPolicies(ctx context.Context, now int64) error {
	policies := []struct {
		tier          string
		watermarkOn   bool
		watermarkText string
		requireTicket bool
		allowDDL      bool
		sshRecDefault bool
		exportCap     int
		policyJSON    string
	}{
		{
			tier:          "dev",
			watermarkOn:   false,
			watermarkText: "",
			requireTicket: false,
			allowDDL:      true,
			sshRecDefault: false,
			exportCap:     10000,
			policyJSON:    `{"sshGuardMode":"warn","sqlRuleSet":{"name":"dev","maxWriteStatementsPerRun":200,"rules":[]}}`,
		},
		{
			tier:          "test",
			watermarkOn:   false,
			watermarkText: "",
			requireTicket: false,
			allowDDL:      true,
			sshRecDefault: false,
			exportCap:     1000,
			policyJSON:    `{"sshGuardMode":"confirm","sqlRuleSet":{"name":"test","maxWriteStatementsPerRun":100,"rules":[]}}`,
		},
		{
			tier:          "prod",
			watermarkOn:   true,
			watermarkText: "生产环境 · PRODUCTION",
			requireTicket: true,
			allowDDL:      false,
			sshRecDefault: true,
			exportCap:     100,
			policyJSON:    `{"sshGuardMode":"block","sqlRuleSet":{"name":"prod","maxWriteStatementsPerRun":50,"rules":[]}}`,
		},
	}

	for _, p := range policies {
		var existing string
		err := s.queryRow(ctx, "SELECT id FROM env_policy WHERE env_tier = ?", p.tier).Scan(&existing)
		if err == nil {
			continue
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if _, err := s.execWrite(ctx,
			`INSERT INTO env_policy (id, env_tier, watermark_on, watermark_text, require_ticket, allow_direct_ddl, ssh_rec_default, export_row_cap, policy_json, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			NewUUIDv7(), p.tier, boolToSmallInt(p.watermarkOn), nullStr(p.watermarkText),
			boolToSmallInt(p.requireTicket), boolToSmallInt(p.allowDDL), boolToSmallInt(p.sshRecDefault),
			p.exportCap, p.policyJSON, now,
		); err != nil {
			return err
		}
	}
	return nil
}

func (s *Store) seedSSHCmdRules(ctx context.Context) error {
	var cnt int
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM ssh_cmd_rule").Scan(&cnt); err != nil {
		return err
	}
	if cnt > 0 {
		return nil
	}

	rules := []SSHCmdRule{
		{
			RuleName:   "禁止根目录强制递归删除",
			Pattern:    `(?i)(^|\s|;|&&|\|)rm\s+-[a-zA-Z]*r[a-zA-Z]*f[a-zA-Z]*\s+(/($|\s|\*)|/etc|/usr|/var|/boot|/bin|/lib)(\s|$)`,
			EnvTier:    "*",
			ActionMode: "block",
			IsEnabled:  true,
			Remark:     "禁止对系统关键目录执行 rm -rf",
		},
		{
			RuleName:   "禁止磁盘格式化与裸设备写入",
			Pattern:    `(?i)(^|\s|;|&&|\|)(mkfs(\.[a-z0-9]+)?|fdisk|parted|wipefs)\b|dd\s+.*\bof=/dev/`,
			EnvTier:    "*",
			ActionMode: "block",
			IsEnabled:  true,
			Remark:     "可能导致磁盘与分区数据不可逆损毁",
		},
		{
			RuleName:   "禁止远程脚本管道直接执行",
			Pattern:    `(?i)(curl|wget)\s+[^\n|]*\|\s*(ba)?sh\b|base64\s+-d\s*\|\s*(ba)?sh\b`,
			EnvTier:    "prod",
			ActionMode: "block",
			IsEnabled:  true,
			Remark:     "生产环境禁止未经审核直接执行远程或编码脚本",
		},
		{
			RuleName:   "主机关机与重启保护",
			Pattern:    `(?i)(^|\s|;|&&|\|)(shutdown|reboot|poweroff|halt|init\s+[06])\b`,
			EnvTier:    "prod",
			ActionMode: "confirm",
			IsEnabled:  true,
			Remark:     "生产主机关机或重启前须二次确认并记录高危审计",
		},
		{
			RuleName:   "关键服务与防火墙变更确认",
			Pattern:    `(?i)(^|\s|;|&&|\|)(iptables\s+-F|ufw\s+disable|systemctl\s+(stop|disable)\s+)`,
			EnvTier:    "*",
			ActionMode: "confirm",
			IsEnabled:  true,
			Remark:     "停止系统服务或清空防火墙规则须二次确认",
		},
		{
			RuleName:   "危险权限递归放开告警",
			Pattern:    `(?i)(^|\s|;|&&|\|)chmod\s+-R\s+777\s+/`,
			EnvTier:    "*",
			ActionMode: "warn",
			IsEnabled:  true,
			Remark:     "递归赋予 777 权限存在严重安全风险",
		},
	}

	for _, r := range rules {
		if _, err := s.execWrite(ctx,
			`INSERT INTO ssh_cmd_rule (id, rule_name, pattern, env_tier, action_mode, is_enabled, remark)
			 VALUES (?, ?, ?, ?, ?, ?, ?)`,
			NewUUIDv7(), r.RuleName, r.Pattern, r.EnvTier, r.ActionMode, boolToSmallInt(r.IsEnabled), nullStr(r.Remark),
		); err != nil {
			return err
		}
	}
	return nil
}
