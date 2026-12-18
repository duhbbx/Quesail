package httpapi

import (
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"strings"
)

type apiEndpointDef struct {
	Method  string
	Path    string
	Tag     string
	Summary string
	Public  bool
	Perm    string
}

var documentedEndpoints = []apiEndpointDef{
	// Auth & Security
	{Method: "GET", Path: "/health", Tag: "Auth & Security", Summary: "服务与元数据库健康检查", Public: true},
	{Method: "POST", Path: "/auth/bootstrap", Tag: "Auth & Security", Summary: "初始化超级管理员账号", Public: true},
	{Method: "POST", Path: "/auth/login", Tag: "Auth & Security", Summary: "账号登录（本地/LDAP/OIDC）", Public: true},
	{Method: "POST", Path: "/auth/refresh", Tag: "Auth & Security", Summary: "刷新访问令牌", Public: true},
	{Method: "GET", Path: "/auth/me", Tag: "Auth & Security", Summary: "获取当前用户信息与权限"},
	{Method: "POST", Path: "/auth/ws-ticket", Tag: "Auth & Security", Summary: "签发短期 WebSocket / SSE 票据"},
	{Method: "GET", Path: "/events/stream", Tag: "Auth & Security", Summary: "统一实时事件流 (SSE)"},
	{Method: "GET", Path: "/auth/mfa/status", Tag: "Auth & Security", Summary: "查询个人 TOTP MFA 绑定状态"},
	{Method: "POST", Path: "/auth/mfa/setup", Tag: "Auth & Security", Summary: "生成个人 TOTP 密钥与二维码"},
	{Method: "POST", Path: "/auth/mfa/verify", Tag: "Auth & Security", Summary: "校验并启用 TOTP MFA"},
	{Method: "GET", Path: "/auth/mfa/step-up/status", Tag: "Auth & Security", Summary: "查询敏感操作 Step-Up MFA 校验状态"},
	{Method: "POST", Path: "/auth/mfa/step-up", Tag: "Auth & Security", Summary: "完成敏感操作二次 MFA 动态口令校验"},
	{Method: "GET", Path: "/security/policy", Tag: "Auth & Security", Summary: "读取平台安全风控策略", Perm: "settings:manage"},
	{Method: "PUT", Path: "/security/policy", Tag: "Auth & Security", Summary: "更新 IP 白名单与敏感操作 MFA 策略", Perm: "settings:manage"},
	{Method: "GET", Path: "/security/siem", Tag: "Observability & SIEM", Summary: "读取 SIEM (Syslog/Webhook) 配置与统计", Perm: "settings:manage"},
	{Method: "PUT", Path: "/security/siem", Tag: "Observability & SIEM", Summary: "更新 SIEM 实时外推配置", Perm: "settings:manage"},
	{Method: "POST", Path: "/security/siem/test", Tag: "Observability & SIEM", Summary: "发送 SIEM 测试审计事件", Perm: "settings:manage"},

	// Assets & IAM
	{Method: "GET", Path: "/assets", Tag: "Assets & IAM", Summary: "列出受权数据源与主机资产"},
	{Method: "POST", Path: "/assets", Tag: "Assets & IAM", Summary: "新增数据源或主机资产", Perm: "assets:manage"},
	{Method: "POST", Path: "/assets/{assetId}/test", Tag: "Assets & IAM", Summary: "测试资产连通性"},
	{Method: "GET", Path: "/users", Tag: "Assets & IAM", Summary: "列出平台用户", Perm: "users:manage"},
	{Method: "GET", Path: "/roles", Tag: "Assets & IAM", Summary: "列出 RBAC 角色与权限矩阵", Perm: "roles:manage"},
	{Method: "GET", Path: "/my-grants", Tag: "Assets & IAM", Summary: "查询当前用户的库/Schema 授权范围"},
	{Method: "POST", Path: "/access-requests", Tag: "Assets & IAM", Summary: "提交数据资产库/Schema 权限申请"},

	// Workbench & Explain
	{Method: "GET", Path: "/workbench/{assetId}/schema", Tag: "Workbench", Summary: "加载数据库对象目录与结构元数据", Perm: "query:read"},
	{Method: "POST", Path: "/workbench/{assetId}/query", Tag: "Workbench", Summary: "执行受策略管控的 SQL/命令查询", Perm: "query:read"},
	{Method: "POST", Path: "/workbench/{assetId}/explain", Tag: "Workbench", Summary: "执行计划分析与 Visual EXPLAIN 解析（支持 analyze）", Perm: "query:read"},
	{Method: "POST", Path: "/workbench/{assetId}/policy-check", Tag: "Workbench", Summary: "SQL 规范预检与生产护栏检查", Perm: "query:read"},
	{Method: "POST", Path: "/workbench/{assetId}/table-data/commit", Tag: "Workbench", Summary: "提交数据网格行内编辑（开发环境直写）", Perm: "query:read"},

	// Tickets & Approvals
	{Method: "GET", Path: "/tickets", Tag: "Governance & Tickets", Summary: "查询变更工单列表"},
	{Method: "POST", Path: "/tickets", Tag: "Governance & Tickets", Summary: "提交变更工单（支持 rejected 修改重提 parentTicketId）"},
	{Method: "GET", Path: "/tickets/{ticketId}", Tag: "Governance & Tickets", Summary: "获取工单详情、对象 Diff 与审批链"},
	{Method: "POST", Path: "/tickets/{ticketId}/approve", Tag: "Governance & Tickets", Summary: "审批通过/驳回/转交工单（含 SoD 与 prod MFA）", Perm: "ticket:approve"},
	{Method: "POST", Path: "/tickets/{ticketId}/comments", Tag: "Governance & Tickets", Summary: "发表工单协同评论"},
	{Method: "POST", Path: "/tickets/{ticketId}/cancel", Tag: "Governance & Tickets", Summary: "撤回未执行的工单"},
	{Method: "GET", Path: "/tickets/{ticketId}/pre-execute-check", Tag: "Governance & Tickets", Summary: "执行前对象结构漂移校验", Perm: "ticket:execute"},
	{Method: "POST", Path: "/tickets/{ticketId}/execute", Tag: "Governance & Tickets", Summary: "执行已审批工单（支持 forceOnDrift）", Perm: "ticket:execute"},
	{Method: "GET", Path: "/tickets/approvers", Tag: "Governance & Tickets", Summary: "列出可转交审批成员", Perm: "ticket:approve"},
	{Method: "GET", Path: "/tickets/export", Tag: "Governance & Tickets", Summary: "导出工单审批台账 (CSV/JSON)"},
	{Method: "POST", Path: "/tickets/{ticketId}/rollback", Tag: "Governance & Tickets", Summary: "发起精准对象回滚或行级快照回滚工单", Perm: "ticket:submit_sql"},
	{Method: "POST", Path: "/tickets/{ticketId}/post-check", Tag: "Governance & Tickets", Summary: "触发变更执行后自动健康验收巡检", Perm: "ticket:execute"},
	{Method: "POST", Path: "/tickets/batch-approve", Tag: "Governance & Tickets", Summary: "批量审批通过或驳回工单（含 SoD 与 prod MFA 校验）", Perm: "ticket:approve"},
	{Method: "GET", Path: "/tickets/governance-policy", Tag: "Governance & Tickets", Summary: "获取 SLA 时效与快捷驳回标签配置"},
	{Method: "PUT", Path: "/tickets/governance-policy", Tag: "Governance & Tickets", Summary: "更新 SLA 时效与快捷驳回标签配置", Perm: "workflows:manage"},
	{Method: "GET", Path: "/tickets/delegations", Tag: "Governance & Tickets", Summary: "查询审批代理人列表"},
	{Method: "POST", Path: "/tickets/delegations", Tag: "Governance & Tickets", Summary: "新增或更新审批代理规则"},
	{Method: "DELETE", Path: "/tickets/delegations/{delegationId}", Tag: "Governance & Tickets", Summary: "删除审批代理规则"},

	// GitOps & PAM
	{Method: "GET", Path: "/gitops/repos", Tag: "GitOps & PAM", Summary: "列出 GitOps 仓库绑定配置", Perm: "workflows:manage"},
	{Method: "POST", Path: "/gitops/repos", Tag: "GitOps & PAM", Summary: "保存 GitOps 仓库与目标数据源绑定", Perm: "workflows:manage"},
	{Method: "DELETE", Path: "/gitops/repos/{repoId}", Tag: "GitOps & PAM", Summary: "删除 GitOps 仓库绑定", Perm: "workflows:manage"},
	{Method: "GET", Path: "/gitops/runs", Tag: "GitOps & PAM", Summary: "查询 GitOps PR 检查与自动发单历史", Perm: "workflows:manage"},
	{Method: "POST", Path: "/gitops/repos/{repoId}/simulate", Tag: "GitOps & PAM", Summary: "本地模拟触发 GitOps PR/Merge 审核流水线", Perm: "workflows:manage"},
	{Method: "POST", Path: "/callbacks/gitops/{repoId}", Tag: "GitOps & PAM", Summary: "GitHub/GitLab Webhook 签名回调入口", Public: true},
	{Method: "GET", Path: "/pam/policies", Tag: "GitOps & PAM", Summary: "列出 PAM 特权账号自动改密轮换策略", Perm: "assets:manage"},
	{Method: "POST", Path: "/pam/policies", Tag: "GitOps & PAM", Summary: "创建或更新 PAM 密码轮换策略", Perm: "assets:manage"},
	{Method: "DELETE", Path: "/pam/policies/{policyId}", Tag: "GitOps & PAM", Summary: "删除 PAM 轮换策略", Perm: "assets:manage"},
	{Method: "POST", Path: "/pam/policies/{policyId}/rotate-now", Tag: "GitOps & PAM", Summary: "立即执行 PAM 改密轮换与连通性验证（Step-Up MFA）", Perm: "assets:manage"},
	{Method: "GET", Path: "/pam/logs", Tag: "GitOps & PAM", Summary: "查询 PAM 密码轮换不可变审计历史", Perm: "assets:manage"},

	// Notifications
	{Method: "GET", Path: "/notifications", Tag: "Notifications", Summary: "查询个人统一站内消息列表"},
	{Method: "POST", Path: "/notifications/read", Tag: "Notifications", Summary: "标记单条或全部消息为已读"},

	// Sensitive Data & PII Auto-Discovery
	{Method: "GET", Path: "/sensitive/columns", Tag: "PII & Privacy", Summary: "查询敏感字段识别与脱敏策略", Perm: "query:read"},
	{Method: "POST", Path: "/sensitive/scan", Tag: "PII & Privacy", Summary: "手动扫描数据源识别 PII 敏感字段", Perm: "policies:manage"},
	{Method: "GET", Path: "/sensitive/schedule", Tag: "PII & Privacy", Summary: "查询 PII 定时自动发现巡检配置", Perm: "policies:manage"},
	{Method: "PUT", Path: "/sensitive/schedule", Tag: "PII & Privacy", Summary: "保存 PII 定时自动发现策略", Perm: "policies:manage"},
	{Method: "POST", Path: "/sensitive/schedule/run-now", Tag: "PII & Privacy", Summary: "立即执行全量 SQL 资产 PII 自动发现", Perm: "policies:manage"},
	{Method: "POST", Path: "/sensitive/columns/batch-enable", Tag: "PII & Privacy", Summary: "批量确认启用或停用敏感脱敏标签", Perm: "policies:manage"},

	// Bastion SSH & Break-Glass
	{Method: "GET", Path: "/ssh/sessions", Tag: "Bastion & Break-Glass", Summary: "查询当前活跃 SSH 会话及旁观人数", Perm: "ssh:connect"},
	{Method: "GET", Path: "/ssh/sessions/{sessionId}/watch", Tag: "Bastion & Break-Glass", Summary: "获取 SSH 会话最近输出快照", Perm: "ssh:connect"},
	{Method: "GET", Path: "/ssh/sessions/{sessionId}/watch-ws", Tag: "Bastion & Break-Glass", Summary: "WebSocket 实时流式旁观 / 协同控制", Perm: "ssh:connect"},
	{Method: "POST", Path: "/ssh/sessions/{sessionId}/terminate", Tag: "Bastion & Break-Glass", Summary: "管理员紧急强断活跃 SSH 会话", Perm: "server_ops:control"},
	{Method: "POST", Path: "/break-glass/sessions", Tag: "Bastion & Break-Glass", Summary: "申请/激活临时紧急提权窗口"},

	// Track A: Mini BI Reports & Stego Watermark Forensics
	{Method: "POST", Path: "/exports/decode-watermark", Tag: "Workbench", Summary: "解码泄露导出文件中的零宽 Unicode 隐写溯源水印", Perm: "audit:read"},
	{Method: "GET", Path: "/reports", Tag: "Workbench", Summary: "列出个人与团队分享的参数化轻报表看板", Perm: "query:read"},
	{Method: "POST", Path: "/reports", Tag: "Workbench", Summary: "保存参数化轻报表看板", Perm: "query:read"},
	{Method: "DELETE", Path: "/reports/{reportId}", Tag: "Workbench", Summary: "删除轻报表看板", Perm: "query:read"},
	{Method: "POST", Path: "/reports/{reportId}/run", Tag: "Workbench", Summary: "传入 {{param}} 运行轻报表并返回脱敏图表数据", Perm: "query:read"},
	{Method: "GET", Path: "/reports/shared/{shareToken}", Tag: "Workbench", Summary: "按分享令牌执行受权只读轻报表", Perm: "query:read"},

	// Track B (D-Phase 3): Guacamole RDP/VNC, Backup Drills, External Vault KMS & Terraform IaC
	{Method: "GET", Path: "/guac/status", Tag: "Bastion & Break-Glass", Summary: "探测 guacd 网关连通性与活跃图形会话数", Perm: "ssh:connect"},
	{Method: "GET", Path: "/guac/sessions", Tag: "Bastion & Break-Glass", Summary: "查询 RDP/VNC 图形堡垒机在线及历史会话", Perm: "ssh:connect"},
	{Method: "POST", Path: "/guac/sessions/{sessionId}/terminate", Tag: "Bastion & Break-Glass", Summary: "强断活跃 RDP/VNC 图形会话", Perm: "server_ops:control"},
	{Method: "GET", Path: "/guac/{assetId}/ws", Tag: "Bastion & Break-Glass", Summary: "WebSocket 隧道接入浏览器 RDP/VNC 图形桌面", Perm: "ssh:connect"},
	{Method: "GET", Path: "/backup-drills/plans", Tag: "Disaster Recovery & IaC", Summary: "列出备份自动恢复演练计划", Perm: "assets:manage"},
	{Method: "POST", Path: "/backup-drills/plans", Tag: "Disaster Recovery & IaC", Summary: "创建或更新备份恢复演练计划", Perm: "assets:manage"},
	{Method: "DELETE", Path: "/backup-drills/plans/{planId}", Tag: "Disaster Recovery & IaC", Summary: "删除备份恢复演练计划", Perm: "assets:manage"},
	{Method: "POST", Path: "/backup-drills/plans/{planId}/run-now", Tag: "Disaster Recovery & IaC", Summary: "立即在隔离沙箱执行备份恢复与 RTO 验收演练", Perm: "assets:manage"},
	{Method: "GET", Path: "/backup-drills/runs", Tag: "Disaster Recovery & IaC", Summary: "查询备份恢复演练执行证明与 RTO 指标历史", Perm: "assets:manage"},
	{Method: "GET", Path: "/security/kms", Tag: "Disaster Recovery & IaC", Summary: "查询外部 HashiCorp Vault KMS 集成配置", Perm: "settings:manage"},
	{Method: "PUT", Path: "/security/kms", Tag: "Disaster Recovery & IaC", Summary: "保存外部 HashiCorp Vault KV v2 配置", Perm: "settings:manage"},
	{Method: "POST", Path: "/security/kms/test", Tag: "Disaster Recovery & IaC", Summary: "测试外部 Vault 服务健康状态与连通性", Perm: "settings:manage"},
	{Method: "POST", Path: "/security/kms/sync-asset/{assetId}", Tag: "Disaster Recovery & IaC", Summary: "与外部 Vault KMS 双向推拉同步资产密钥 (Step-Up MFA)", Perm: "assets:manage"},
	{Method: "GET", Path: "/iac/terraform/export", Tag: "Disaster Recovery & IaC", Summary: "一键导出无明文密钥的 Terraform main.tf / variables.tf", Perm: "settings:manage"},

	// Audit & Observability
	{Method: "GET", Path: "/audit/logs", Tag: "Observability & SIEM", Summary: "查询审计日志（含 hash chain 序列与哈希）", Perm: "audit:read"},
	{Method: "GET", Path: "/audit/logs/export", Tag: "Observability & SIEM", Summary: "导出审计日志 (CSV/JSON)", Perm: "audit:read"},
	{Method: "GET", Path: "/audit/chain/verify", Tag: "Observability & SIEM", Summary: "校验审计日志防篡改哈希链完整性", Perm: "audit:read"},
	{Method: "GET", Path: "/audit/compliance-report", Tag: "Observability & SIEM", Summary: "生成并下载合规审计报表", Perm: "audit:read"},
	{Method: "GET", Path: "/openapi.json", Tag: "Observability & SIEM", Summary: "获取 OpenAPI 3.0.3 JSON 规范文档", Public: true},
	{Method: "GET", Path: "/openapi.yaml", Tag: "Observability & SIEM", Summary: "获取 OpenAPI 3.0.3 YAML 规范文档", Public: true},
}

// BuildOpenAPISpec constructs a machine-readable OpenAPI 3.0.3 document for Quesail Web API.
func BuildOpenAPISpec(serverURL string) map[string]any {
	if strings.TrimSpace(serverURL) == "" {
		serverURL = "/api/v1"
	}
	paths := map[string]any{}
	tagSet := map[string]bool{}
	for _, ep := range documentedEndpoints {
		tagSet[ep.Tag] = true
		pathObj, ok := paths[ep.Path].(map[string]any)
		if !ok {
			pathObj = map[string]any{}
			paths[ep.Path] = pathObj
		}
		op := map[string]any{
			"tags":        []string{ep.Tag},
			"summary":     ep.Summary,
			"operationId": buildOperationID(ep.Method, ep.Path),
			"responses": map[string]any{
				"200": map[string]any{
					"description": "请求成功",
				},
				"400": map[string]any{
					"description": "请求参数错误",
				},
				"401": map[string]any{
					"description": "未认证或访问令牌过期",
				},
				"403": map[string]any{
					"description": "权限不足或需要敏感操作 MFA 二次验证",
				},
			},
		}
		if !ep.Public {
			op["security"] = []map[string][]string{{"BearerAuth": {}}}
		}
		if ep.Perm != "" {
			op["description"] = fmt.Sprintf("所需 RBAC 权限标识：`%s`", ep.Perm)
		}
		params := extractPathParams(ep.Path)
		if len(params) > 0 {
			op["parameters"] = params
		}
		pathObj[strings.ToLower(ep.Method)] = op
	}

	tags := make([]map[string]string, 0, len(tagSet))
	for name := range tagSet {
		tags = append(tags, map[string]string{"name": name})
	}
	sort.Slice(tags, func(i, j int) bool { return tags[i]["name"] < tags[j]["name"] })

	return map[string]any{
		"openapi": "3.0.3",
		"info": map[string]any{
			"title":       "Quesail Enterprise Database Governance & Bastion API",
			"version":     "1.2.0",
			"description": "Quesail 控制面 REST / SSE / WebSocket 接口规范（含审计防篡改哈希链、SIEM 推送、PII 定时发现、SSH 实时旁观与敏感操作 Step-Up MFA）。",
		},
		"servers": []map[string]string{
			{"url": serverURL, "description": "Current Quesail Control Plane"},
		},
		"tags": tags,
		"components": map[string]any{
			"securitySchemes": map[string]any{
				"BearerAuth": map[string]any{
					"type":         "http",
					"scheme":       "bearer",
					"bearerFormat": "JWT",
				},
			},
		},
		"paths": paths,
	}
}

func extractPathParams(p string) []map[string]any {
	parts := strings.Split(p, "/")
	out := make([]map[string]any, 0)
	for _, part := range parts {
		if strings.HasPrefix(part, "{") && strings.HasSuffix(part, "}") {
			name := strings.TrimSuffix(strings.TrimPrefix(part, "{"), "}")
			out = append(out, map[string]any{
				"name":     name,
				"in":       "path",
				"required": true,
				"schema":   map[string]string{"type": "string"},
			})
		}
	}
	return out
}

func buildOperationID(method, p string) string {
	clean := strings.NewReplacer("/", "_", "{", "", "}", "", "-", "_").Replace(strings.TrimPrefix(p, "/"))
	return strings.ToLower(method) + "_" + clean
}

// MarshalOpenAPIYAML serializes the OpenAPI JSON/map document to clean indented YAML without external dependencies.
func MarshalOpenAPIYAML(spec map[string]any) string {
	var b strings.Builder
	writeYAMLValue(&b, spec, 0)
	return b.String()
}

func writeYAMLValue(b *strings.Builder, v any, indent int) {
	pad := strings.Repeat("  ", indent)
	switch val := v.(type) {
	case map[string]any:
		keys := make([]string, 0, len(val))
		for k := range val {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		for _, k := range keys {
			sub := val[k]
			switch sub.(type) {
			case map[string]any, []map[string]string, []map[string]any, []map[string][]string:
				b.WriteString(pad + k + ":\n")
				writeYAMLValue(b, sub, indent+1)
			case []string:
				arr := sub.([]string)
				if len(arr) == 0 {
					b.WriteString(pad + k + ": []\n")
				} else {
					b.WriteString(pad + k + ":\n")
					writeYAMLValue(b, arr, indent+1)
				}
			default:
				b.WriteString(pad + k + ": " + formatYAMLScalar(sub) + "\n")
			}
		}
	case []string:
		for _, item := range val {
			b.WriteString(pad + "- " + formatYAMLScalar(item) + "\n")
		}
	case []map[string]string:
		for _, item := range val {
			conv := make(map[string]any, len(item))
			for k, s := range item {
				conv[k] = s
			}
			writeYAMLListObj(b, conv, indent)
		}
	case []map[string]any:
		for _, item := range val {
			writeYAMLListObj(b, item, indent)
		}
	case []map[string][]string:
		for _, item := range val {
			conv := make(map[string]any, len(item))
			for k, s := range item {
				conv[k] = s
			}
			writeYAMLListObj(b, conv, indent)
		}
	}
}

func writeYAMLListObj(b *strings.Builder, m map[string]any, indent int) {
	pad := strings.Repeat("  ", indent)
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	for i, k := range keys {
		prefix := pad + "  "
		if i == 0 {
			prefix = pad + "- "
		}
		v := m[k]
		switch v.(type) {
		case map[string]any, []string:
			b.WriteString(prefix + k + ":\n")
			writeYAMLValue(b, v, indent+2)
		default:
			b.WriteString(prefix + k + ": " + formatYAMLScalar(v) + "\n")
		}
	}
}

func formatYAMLScalar(v any) string {
	switch x := v.(type) {
	case bool:
		if x {
			return "true"
		}
		return "false"
	case int:
		return fmt.Sprintf("%d", x)
	case string:
		raw, _ := json.Marshal(x)
		return string(raw)
	default:
		raw, _ := json.Marshal(fmt.Sprintf("%v", v))
		return string(raw)
	}
}

func (s *Server) handleOpenAPIJSON(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, BuildOpenAPISpec("/api/v1"))
}

func (s *Server) handleOpenAPIYAML(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/yaml; charset=utf-8")
	w.Header().Set("Content-Disposition", `inline; filename="quesail-openapi-v1.yaml"`)
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write([]byte(MarshalOpenAPIYAML(BuildOpenAPISpec("/api/v1"))))
}

func (s *Server) handleOpenAPIDocsPage(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write([]byte(offlineOpenAPIDocsHTML))
}

const offlineOpenAPIDocsHTML = `<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width,initial-scale=1" />
  <title>Quesail OpenAPI 3.0.3 接口文档</title>
  <style>
    :root { --bg: #0f172a; --panel: #1e293b; --border: #334155; --text: #f1f5f9; --muted: #94a3b8; --accent: #38bdf8; }
    * { box-sizing: border-box; }
    body { margin: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; background: var(--bg); color: var(--text); }
    header { padding: 18px 28px; border-bottom: 1px solid var(--border); display: flex; justify-content: space-between; align-items: center; gap: 16px; flex-wrap: wrap; }
    header h1 { margin: 0; font-size: 18px; }
    .actions a, .actions input { background: var(--panel); color: var(--text); border: 1px solid var(--border); border-radius: 6px; padding: 6px 12px; font-size: 13px; text-decoration: none; }
    main { max-width: 1120px; margin: 0 auto; padding: 20px 24px 48px; }
    .ep { background: var(--panel); border: 1px solid var(--border); border-radius: 8px; padding: 12px 16px; margin-bottom: 10px; }
    .row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
    .method { font-weight: 700; font-size: 12px; padding: 2px 8px; border-radius: 4px; background: #0369a1; color: #fff; text-transform: uppercase; }
    .method.post { background: #15803d; }
    .method.put, .method.patch { background: #b45309; }
    .method.delete { background: #b91c1c; }
    .path { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 13px; color: var(--accent); }
    .tag { font-size: 12px; color: var(--muted); margin-left: auto; }
    .desc { margin-top: 6px; font-size: 13px; color: var(--muted); }
  </style>
</head>
<body>
  <header>
    <div>
      <h1>Quesail OpenAPI 3.0.3 接口文档（离线自包含）</h1>
    </div>
    <div class="actions">
      <input id="filter" placeholder="过滤路径或摘要..." />
      <a href="/api/v1/openapi.json" target="_blank">下载 openapi.json</a>
      <a href="/api/v1/openapi.yaml" target="_blank">下载 openapi.yaml</a>
    </div>
  </header>
  <main id="app">正在加载 OpenAPI 规范...</main>
  <script>
    fetch('/api/v1/openapi.json').then(r => r.json()).then(spec => {
      const app = document.getElementById('app');
      const filterInput = document.getElementById('filter');
      const rows = [];
      for (const [path, methods] of Object.entries(spec.paths || {})) {
        for (const [method, meta] of Object.entries(methods || {})) {
          rows.push({ path, method, meta });
        }
      }
      function render(q) {
        const kw = (q || '').trim().toLowerCase();
        const filtered = rows.filter(r => !kw || r.path.toLowerCase().includes(kw) || (r.meta.summary || '').toLowerCase().includes(kw) || (r.meta.tags || []).join(' ').toLowerCase().includes(kw));
        app.innerHTML = filtered.map(r =>
          '<div class="ep"><div class="row">' +
          '<span class="method ' + r.method + '">' + r.method + '</span>' +
          '<span class="path">/api/v1' + r.path + '</span>' +
          '<span class="tag">' + ((r.meta.tags || [])[0] || '') + '</span>' +
          '</div><div class="desc">' + (r.meta.summary || '') + (r.meta.description ? ' · ' + r.meta.description : '') + '</div></div>'
        ).join('');
      }
      render('');
      filterInput.addEventListener('input', e => render(e.target.value));
    });
  </script>
</body>
</html>`
