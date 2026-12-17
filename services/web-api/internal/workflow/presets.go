package workflow

import (
	"encoding/json"
	"fmt"
	"strings"
)

// PresetMatch mirrors the workflow_tpl.match_json structure used for automatic workflow binding.
type PresetMatch struct {
	EnvTiers    []string `json:"envTiers,omitempty"`
	TicketKinds []string `json:"ticketKinds,omitempty"`
}

// PresetTemplate describes a ready-to-use approval workflow template ordered from simple to complex.
type PresetTemplate struct {
	Key             string      `json:"key"`
	Name            string      `json:"name"`
	Complexity      string      `json:"complexity"` // simple | standard | advanced
	ComplexityLabel string      `json:"complexityLabel"`
	Summary         string      `json:"summary"`
	Tags            []string    `json:"tags"`
	AutoPublish     bool        `json:"autoPublish"`
	Match           PresetMatch `json:"match"`
	Graph           Graph       `json:"graph"`
}

func presetPos(x, y int) json.RawMessage {
	return json.RawMessage(fmt.Sprintf(`{"x":%d,"y":%d}`, x, y))
}

func presetApprovalNode(id, label, mode string, roles []string, x, y int) Node {
	return Node{
		ID:       id,
		Type:     "quesailNode",
		Position: presetPos(x, y),
		Data: NodeData{
			Kind:          NodeApproval,
			Label:         label,
			Mode:          mode,
			ApprovalMode:  mode,
			AssigneeRoles: roles,
			ApproverRoles: roles,
		},
	}
}

func presetSimpleNode(id, kind, label string, x, y int) Node {
	return Node{
		ID:       id,
		Type:     "quesailNode",
		Position: presetPos(x, y),
		Data: NodeData{
			Kind:  kind,
			Label: label,
		},
	}
}

func presetExecNode(id, label, execMode string, x, y int) Node {
	return Node{
		ID:       id,
		Type:     "quesailNode",
		Position: presetPos(x, y),
		Data: NodeData{
			Kind:     NodeExecute,
			Label:    label,
			ExecMode: execMode,
		},
	}
}

func presetNotifyNode(id, label, channel string, x, y int) Node {
	return Node{
		ID:       id,
		Type:     "quesailNode",
		Position: presetPos(x, y),
		Data: NodeData{
			Kind:      "cc_notify",
			Label:     label,
			CCChannel: channel,
		},
	}
}

// BuiltInPresets returns 6 curated approval workflow templates spanning simple to enterprise-grade routing.
func BuiltInPresets() []PresetTemplate {
	return []PresetTemplate{
		{
			Key:             "preset_dev_fast_single",
			Name:            "【简单】开发/测试快速单签审批",
			Complexity:      "simple",
			ComplexityLabel: "简单",
			Summary:         "适用于开发、测试环境的日常结构与数据变更；提交后由 DBA 或审批人单签通过，立即自动执行。",
			Tags:            []string{"开发/测试环境", "单人审批", "自动执行"},
			AutoPublish:     true,
			Match: PresetMatch{
				EnvTiers:    []string{"dev", "test"},
				TicketKinds: []string{"ddl_change", "dml_change"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "工单发起", 40, 120),
					presetApprovalNode("appr-1", "DBA / 审批人单签", ApprovalSingle, []string{"dba", "reviewer"}, 300, 120),
					presetExecNode("exec-1", "审批后自动执行", "auto", 560, 120),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 820, 120),
				},
				Edges: []Edge{
					{ID: "e1", Source: "start-1", Target: "appr-1"},
					{ID: "e2", Source: "appr-1", Target: "exec-1"},
					{ID: "e3", Source: "exec-1", Target: "end-1"},
				},
			},
		},
		{
			Key:             "preset_prod_dml_standard",
			Name:            "【简单】生产数据变更标准单审",
			Complexity:      "simple",
			ComplexityLabel: "简单",
			Summary:         "适用于生产环境常规 INSERT / UPDATE / DELETE 数据订正；先经 SQL 策略预检，单签通过后由 DBA 人工确认执行。",
			Tags:            []string{"生产环境", "数据变更", "策略预检", "人工执行"},
			AutoPublish:     true,
			Match: PresetMatch{
				EnvTiers:    []string{"prod"},
				TicketKinds: []string{"dml_change"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "工单发起", 40, 120),
					presetSimpleNode("pol-1", NodePolicyCheck, "SQL 策略与影响面预检", 290, 120),
					presetApprovalNode("appr-1", "DBA / 审批人单审", ApprovalSingle, []string{"dba", "reviewer"}, 540, 120),
					presetExecNode("exec-1", "人工确认执行", "manual", 790, 120),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 1040, 120),
				},
				Edges: []Edge{
					{ID: "e1", Source: "start-1", Target: "pol-1"},
					{ID: "e2", Source: "pol-1", Target: "appr-1"},
					{ID: "e3", Source: "appr-1", Target: "exec-1"},
					{ID: "e4", Source: "exec-1", Target: "end-1"},
				},
			},
		},
		{
			Key:             "preset_prod_dml_any_notify",
			Name:            "【中等】生产数据变更或签 + 抄送通知",
			Complexity:      "standard",
			ComplexityLabel: "中等",
			Summary:         "适用于高频协作的生产数据变更；审批人或 DBA 团队任一人通过即可放行，并在执行后通过 Webhook 抄送变更通知。",
			Tags:            []string{"生产环境", "或签(任一)", "Webhook 抄送"},
			AutoPublish:     false,
			Match: PresetMatch{
				EnvTiers:    []string{"prod"},
				TicketKinds: []string{"dml_change"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "工单发起", 40, 120),
					presetSimpleNode("pol-1", NodePolicyCheck, "SQL 策略预检", 280, 120),
					presetApprovalNode("appr-1", "审批人 / DBA 或签", ApprovalAny, []string{"reviewer", "dba"}, 520, 120),
					presetExecNode("exec-1", "人工确认执行", "manual", 760, 120),
					presetNotifyNode("cc-1", "Webhook 变更抄送", "webhook", 1000, 120),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 1240, 120),
				},
				Edges: []Edge{
					{ID: "e1", Source: "start-1", Target: "pol-1"},
					{ID: "e2", Source: "pol-1", Target: "appr-1"},
					{ID: "e3", Source: "appr-1", Target: "exec-1"},
					{ID: "e4", Source: "exec-1", Target: "cc-1"},
					{ID: "e5", Source: "cc-1", Target: "end-1"},
				},
			},
		},
		{
			Key:             "preset_data_export_two_stage",
			Name:            "【中等】数据导出合规双级审批",
			Complexity:      "standard",
			ComplexityLabel: "中等",
			Summary:         "面向大批量数据导出与敏感受控库；经业务审批人初审与 DBA 终审两级把关，确保导出范围与行数合规。",
			Tags:            []string{"数据导出", "两级串行审批", "脱敏审计"},
			AutoPublish:     true,
			Match: PresetMatch{
				TicketKinds: []string{"data_export"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "导出工单发起", 40, 120),
					presetSimpleNode("pol-1", NodePolicyCheck, "导出策略预检", 280, 120),
					presetApprovalNode("appr-1", "业务 / 安全初审", ApprovalSingle, []string{"reviewer"}, 520, 120),
					presetApprovalNode("appr-2", "DBA 终审放行", ApprovalSingle, []string{"dba"}, 760, 120),
					presetExecNode("exec-1", "导出执行", "manual", 1000, 120),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 1240, 120),
				},
				Edges: []Edge{
					{ID: "e1", Source: "start-1", Target: "pol-1"},
					{ID: "e2", Source: "pol-1", Target: "appr-1"},
					{ID: "e3", Source: "appr-1", Target: "appr-2"},
					{ID: "e4", Source: "appr-2", Target: "exec-1"},
					{ID: "e5", Source: "exec-1", Target: "end-1"},
				},
			},
		},
		{
			Key:             "preset_prod_ddl_strict_all",
			Name:            "【复杂】生产 DDL 严格会签 + 定时窗口",
			Complexity:      "advanced",
			ComplexityLabel: "复杂",
			Summary:         "专为生产环境建表、加字段、删改索引等 DDL 变更设计；经审批人初审后由 DBA 与超级管理员全员会签，并约定凌晨维护窗口执行后自动抄送。",
			Tags:            []string{"生产环境", "DDL 结构变更", "多人会签", "定时窗口"},
			AutoPublish:     true,
			Match: PresetMatch{
				EnvTiers:    []string{"prod"},
				TicketKinds: []string{"ddl_change"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "DDL 工单发起", 40, 120),
					presetSimpleNode("pol-1", NodePolicyCheck, "DDL 规范与锁表风险预检", 270, 120),
					presetApprovalNode("appr-1", "审批人初审", ApprovalSingle, []string{"reviewer"}, 500, 120),
					presetApprovalNode("appr-2", "DBA + 管理员会签", ApprovalAll, []string{"dba", "super_admin"}, 730, 120),
					presetExecNode("exec-1", "预约维护窗口执行", "scheduled", 960, 120),
					presetNotifyNode("cc-1", "Webhook 变更通告", "webhook", 1190, 120),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 1420, 120),
				},
				Edges: []Edge{
					{ID: "e1", Source: "start-1", Target: "pol-1"},
					{ID: "e2", Source: "pol-1", Target: "appr-1"},
					{ID: "e3", Source: "appr-1", Target: "appr-2"},
					{ID: "e4", Source: "appr-2", Target: "exec-1"},
					{ID: "e5", Source: "exec-1", Target: "cc-1"},
					{ID: "e6", Source: "cc-1", Target: "end-1"},
				},
			},
		},
		{
			Key:             "preset_enterprise_conditional_router",
			Name:            "【复杂】企业级多分支条件分流全能流程",
			Complexity:      "advanced",
			ComplexityLabel: "复杂",
			Summary:         "内置条件分支网关，按工单类型与风险等级自动分流：DDL 走全员会签 + 定时窗口；高危数据变更走双级人工复核；常规变更走快速单签，最终统一抄送归档。",
			Tags:            []string{"条件分支网关", "DDL/高危/常规分流", "企业级治理"},
			AutoPublish:     false,
			Match: PresetMatch{
				EnvTiers:    []string{"prod", "test"},
				TicketKinds: []string{"ddl_change", "dml_change", "data_export"},
			},
			Graph: Graph{
				Nodes: []Node{
					presetSimpleNode("start-1", NodeStart, "工单发起", 40, 210),
					presetSimpleNode("pol-1", NodePolicyCheck, "SQL 策略与影响面预检", 250, 210),
					{
						ID:       "cond-1",
						Type:     "quesailNode",
						Position: presetPos(460, 210),
						Data: NodeData{
							Kind:          NodeCondition,
							Label:         "风险与变更类型分流网关",
							ConditionExpr: `ticketKind == "ddl_change" || riskLevel == "high"`,
						},
					},
					presetApprovalNode("appr-ddl", "DDL 架构与 DBA 会签", ApprovalAll, []string{"dba", "reviewer"}, 700, 40),
					presetExecNode("exec-ddl", "DDL 维护窗口执行", "scheduled", 930, 40),
					presetApprovalNode("appr-dml-1", "高危变更业务复核", ApprovalSingle, []string{"reviewer"}, 700, 210),
					presetApprovalNode("appr-dml-2", "高危变更 DBA 终审", ApprovalSingle, []string{"dba"}, 930, 210),
					presetExecNode("exec-dml", "高危人工确认执行", "manual", 1160, 210),
					presetApprovalNode("appr-std", "常规变更单审", ApprovalSingle, []string{"reviewer", "dba"}, 700, 380),
					presetExecNode("exec-std", "常规人工执行", "manual", 930, 380),
					presetNotifyNode("cc-1", "变更结果统一抄送", "webhook", 1390, 210),
					presetSimpleNode("end-1", NodeEnd, "归档结束", 1620, 210),
				},
				Edges: []Edge{
					{ID: "e-start-pol", Source: "start-1", Target: "pol-1"},
					{ID: "e-pol-cond", Source: "pol-1", Target: "cond-1"},
					{
						ID:     "e-cond-ddl",
						Source: "cond-1",
						Target: "appr-ddl",
						Label:  "DDL 结构变更",
						Data:   EdgeData{TicketKinds: []string{"ddl_change"}},
					},
					{
						ID:     "e-cond-dml-high",
						Source: "cond-1",
						Target: "appr-dml-1",
						Label:  "高危数据变更",
						Data:   EdgeData{TicketKinds: []string{"dml_change"}, RiskLevels: []string{"high"}},
					},
					{
						ID:     "e-cond-default",
						Source: "cond-1",
						Target: "appr-std",
						Label:  "默认/兜底分支",
						Data:   EdgeData{IsDefault: true},
					},
					{ID: "e-ddl-exec", Source: "appr-ddl", Target: "exec-ddl"},
					{ID: "e-ddl-cc", Source: "exec-ddl", Target: "cc-1"},
					{ID: "e-dml-next", Source: "appr-dml-1", Target: "appr-dml-2"},
					{ID: "e-dml-exec", Source: "appr-dml-2", Target: "exec-dml"},
					{ID: "e-dml-cc", Source: "exec-dml", Target: "cc-1"},
					{ID: "e-std-exec", Source: "appr-std", Target: "exec-std"},
					{ID: "e-std-cc", Source: "exec-std", Target: "cc-1"},
					{ID: "e-cc-end", Source: "cc-1", Target: "end-1"},
				},
			},
		},
	}
}

// FindPreset returns a built-in preset template by its stable key.
func FindPreset(key string) (PresetTemplate, bool) {
	target := strings.TrimSpace(key)
	for _, p := range BuiltInPresets() {
		if p.Key == target {
			return p, true
		}
	}
	return PresetTemplate{}, false
}
