import React, { createContext, useContext, useState, useCallback, useMemo } from 'react';
import zhCN from 'antd/locale/zh_CN';
import zhTW from 'antd/locale/zh_TW';
import enUS from 'antd/locale/en_US';
import jaJP from 'antd/locale/ja_JP';
import type { Locale } from 'antd/es/locale';
import { EXTRA_I18N_MESSAGES } from './extraMessages';
import { LOCALE_PACKS } from './localePacks';

export type AppLanguage = 'zh_CN' | 'en_US' | 'zh_TW' | 'ja_JP';

const STORAGE_KEY = 'quesail_web_lang';

const MESSAGES = {
  zh_CN: {
    'app.name': 'Quesail 企业工作台',
    'app.tagline': '自托管多库 SQL · 可视化审批 · Web SSH · 巡检治理平台',
    'common.save': '保存',
    'common.cancel': '取消',
    'common.confirm': '确认',
    'common.delete': '删除',
    'common.edit': '编辑',
    'common.create': '新建',
    'common.refresh': '刷新',
    'common.search': '搜索',
    'common.export': '导出',
    'common.submit': '提交',
    'common.close': '关闭',
    'common.test': '测试连接',
    'common.loading': '加载中',
    'common.status': '状态',
    'common.actions': '操作',
    'common.sqliteWarning': '当前业务元数据库运行在 SQLite 单节点模式，仅限单实例体验；生产环境请切换 MySQL / PostgreSQL / Oracle',
    'common.prodWatermarkPrefix': '生产环境 · PRODUCTION',
    'env.prod': '生产',
    'env.staging': '预发',
    'env.test': '测试',
    'env.dev': '开发',
    'nav.workbench': 'SQL 工作台',
    'nav.tickets': '工单中心',
    'nav.workflows': '审批流编排',
    'nav.diagnostics': '巡检与慢 SQL',
    'nav.ops': 'SSH / SFTP / 运维',
    'nav.audit': '审计与录屏回放',
    'nav.admin': '治理后台',
    'header.theme': '主题',
    'header.language': '语言',
    'header.logout': '退出登录',
    'header.activeAsset': '当前资产',
    'auth.loginTitle': '登录 Quesail 企业平台',
    'auth.bootstrapTitle': '初始化超级管理员',
    'auth.bootstrapSubtitle': '检测到系统尚无用户，请创建首个 SuperAdmin 账号',
    'auth.username': '用户名',
    'auth.password': '密码',
    'auth.displayName': '显示名称',
    'auth.email': '邮箱',
    'auth.authSource': '认证方式',
    'auth.local': '本地密码',
    'auth.ldap': 'LDAP / AD',
    'auth.oidc': 'OIDC 单点登录',
    'auth.loginBtn': '登录平台',
    'auth.bootstrapBtn': '创建超管并进入',
    'auth.goBootstrap': '首次运行？初始化超管',
    'workbench.schemaTree': '对象目录',
    'workbench.runSql': '执行查询',
    'workbench.runSelected': '执行选中',
    'workbench.formatSql': '格式化 SQL',
    'workbench.formatJson': '格式化 JSON',
    'workbench.policyCheck': '策略预检',
    'workbench.submitTicket': '转工单审批',
    'workbench.exportCsv': '导出 CSV',
    'workbench.exportJson': '导出 JSON',
    'workbench.newTab': '新建查询页',
    'workbench.inspectorTitle': '单元格结构化检视器',
    'workbench.readOnlyNotice': '当前资产处于只读/生产管控策略，写操作请先执行策略预检或提交 SQL 变更工单',
    'workbench.rowsInfo': '返回 {rows} 行 · 耗时 {ms} ms',
    'workbench.maskedInfo': '已脱敏 {count} 处敏感字段',
    'workbench.stopSql': '停止',
    'workbench.explainSql': 'EXPLAIN 执行计划',
    'workbench.history': 'SQL 历史',
    'workbench.snippets': '代码片段',
    'workbench.commandPalette': '命令面板',
    'workflows.title': '可视化审批流编排器',
    'workflows.palette': '节点组件库',
    'workflows.validate': '校验 DAG',
    'workflows.publish': '发布不可变版本',
    'workflows.saveDraft': '保存草稿',
    'workflows.versions': '不可变版本历史',
    'workflows.nodeProps': '节点属性配置',
    'workflows.node.start': '触发起点',
    'workflows.node.policy_check': 'SQL 策略预检',
    'workflows.node.condition': '条件分支网关',
    'workflows.node.approval': '人工审批节点',
    'workflows.node.cc_notify': '抄送通知节点',
    'workflows.node.execute': '执行节点',
    'workflows.node.end': '结束节点',
    'tickets.title': '工单中心',
    'tickets.create': '新建工单',
    'tickets.kind.ddl_change': 'DDL 结构变更',
    'tickets.kind.dml_change': '数据变更',
    'tickets.kind.sql_change': 'SQL 变更工单',
    'tickets.kind.data_export': '数据导出工单',
    'tickets.kind.perm_grant': '权限申请工单',
    'tickets.state.pending': '审批中',
    'tickets.state.approved': '已通过',
    'tickets.state.rejected': '已驳回',
    'tickets.state.executing': '执行中',
    'tickets.state.succeeded': '已完成',
    'tickets.state.failed': '执行失败',
    'tickets.state.rolled_back': '已回滚',
    'tickets.state.cancelled': '已取消',
    'tickets.approve': '审批通过',
    'tickets.reject': '驳回',
    'tickets.execute': '执行工单',
    'tickets.createRollback': '生成回滚工单',
    'tickets.rollbackPreview': '逆向回滚脚本预览',
    'tickets.liveExecLog': '实时执行流 (SSE)',
    'diagnostics.title': '健康巡检与慢 SQL 诊断中心',
    'diagnostics.runInspect': '立即健康巡检',
    'diagnostics.tabHealth': '健康巡检报告',
    'diagnostics.tabSlowSql': '慢 SQL 排行与优化',
    'diagnostics.tabMonitor': '实时会话与锁阻塞',
    'diagnostics.tabSchedules': '定时巡检任务',
    'diagnostics.healthScore': '综合健康评分',
    'diagnostics.killSession': '终止会话',
    'diagnostics.createOptTicket': '一键生成索引/优化工单',
    'ops.title': 'Web SSH 终端 · SFTP · 服务器运维',
    'ops.tabSsh': 'SSH 终端',
    'ops.tabSftp': 'SFTP 文件管理',
    'ops.tabServerOps': '服务器运维探测',
    'ops.terminalTheme': '终端配色',
    'ops.highlightPreset': '语义高亮',
    'ops.highRiskTitle': '高危 SSH 命令拦截提示',
    'ops.recordingActive': 'REC · asciinema v2 仅输出流录制中',
    'ops.recordingOff': '未开启录屏',
    'audit.title': '全链路操作审计与录屏回放',
    'audit.tabLogs': '操作审计日志',
    'audit.tabRecordings': 'SSH 会话录屏',
    'audit.replay': '在线回放',
    'admin.title': '企业治理与 RBAC 管理后台',
    'admin.tabUsers': '用户管理',
    'admin.tabRoles': '角色与四层权限',
    'admin.tabProjects': '项目空间',
    'admin.tabAssets': '数据源与主机资产',
    'admin.tabEnvPolicies': '环境分级与水印策略',
    'admin.tabSshRules': 'SSH 高危命令规则'
  },
  en_US: {
    'app.name': 'Quesail Platform',
    'app.tagline': 'Self-Hosted Multi-DB SQL · Visual Approval · Web SSH · Governance',
    'common.save': 'Save',
    'common.cancel': 'Cancel',
    'common.confirm': 'Confirm',
    'common.delete': 'Delete',
    'common.edit': 'Edit',
    'common.create': 'Create',
    'common.refresh': 'Refresh',
    'common.search': 'Search',
    'common.export': 'Export',
    'common.submit': 'Submit',
    'common.close': 'Close',
    'common.test': 'Test Connection',
    'common.loading': 'Loading',
    'common.status': 'Status',
    'common.actions': 'Actions',
    'common.sqliteWarning': 'Metadata store is using single-node SQLite. Switch to MySQL, PostgreSQL, or Oracle for production.',
    'common.prodWatermarkPrefix': 'PRODUCTION',
    'env.prod': 'PROD',
    'env.staging': 'STAGING',
    'env.test': 'TEST',
    'env.dev': 'DEV',
    'nav.workbench': 'SQL Workbench',
    'nav.tickets': 'Ticket Center',
    'nav.workflows': 'Workflow Designer',
    'nav.diagnostics': 'Health & Slow SQL',
    'nav.ops': 'SSH / SFTP / ServerOps',
    'nav.audit': 'Audit & Replay',
    'nav.admin': 'Governance Admin',
    'header.theme': 'Theme',
    'header.language': 'Lang',
    'header.logout': 'Sign Out',
    'header.activeAsset': 'Active Asset',
    'auth.loginTitle': 'Sign in to Quesail Platform',
    'auth.bootstrapTitle': 'Initialize Super Admin',
    'auth.bootstrapSubtitle': 'No users found yet. Create the initial SuperAdmin account.',
    'auth.username': 'Username',
    'auth.password': 'Password',
    'auth.displayName': 'Display Name',
    'auth.email': 'Email',
    'auth.authSource': 'Auth Method',
    'auth.local': 'Local Password',
    'auth.ldap': 'LDAP / AD',
    'auth.oidc': 'OIDC SSO',
    'auth.loginBtn': 'Sign In',
    'auth.bootstrapBtn': 'Create SuperAdmin',
    'auth.goBootstrap': 'First run? Initialize SuperAdmin',
    'workbench.schemaTree': 'Schema Navigator',
    'workbench.runSql': 'Run Query',
    'workbench.runSelected': 'Run Selection',
    'workbench.formatSql': 'Format SQL',
    'workbench.formatJson': 'Format JSON',
    'workbench.policyCheck': 'Policy Check',
    'workbench.submitTicket': 'Submit as Ticket',
    'workbench.exportCsv': 'Export CSV',
    'workbench.exportJson': 'Export JSON',
    'workbench.newTab': 'New Query Tab',
    'workbench.inspectorTitle': 'Cell Inspector',
    'workbench.readOnlyNotice': 'Read-only or production policy active. Run Policy Check or submit a SQL Change Ticket for writes.',
    'workbench.rowsInfo': '{rows} rows · {ms} ms',
    'workbench.maskedInfo': '{count} sensitive fields masked',
    'workbench.stopSql': 'Stop',
    'workbench.explainSql': 'EXPLAIN Plan',
    'workbench.history': 'SQL History',
    'workbench.snippets': 'Snippets',
    'workbench.commandPalette': 'Command Palette',
    'workflows.title': 'Visual Approval Workflow Designer',
    'workflows.palette': 'Node Palette',
    'workflows.validate': 'Validate DAG',
    'workflows.publish': 'Publish Version',
    'workflows.saveDraft': 'Save Draft',
    'workflows.versions': 'Immutable Versions',
    'workflows.nodeProps': 'Node Properties',
    'workflows.node.start': 'Start Trigger',
    'workflows.node.policy_check': 'SQL Policy Guard',
    'workflows.node.condition': 'Condition Gateway',
    'workflows.node.approval': 'Human Approval',
    'workflows.node.cc_notify': 'CC Notification',
    'workflows.node.execute': 'Execute Node',
    'workflows.node.end': 'End',
    'tickets.title': 'Ticket Center',
    'tickets.create': 'New Ticket',
    'tickets.kind.ddl_change': 'DDL Change',
    'tickets.kind.dml_change': 'Data Change',
    'tickets.kind.sql_change': 'SQL Change',
    'tickets.kind.data_export': 'Data Export',
    'tickets.kind.perm_grant': 'Permission Grant',
    'tickets.state.pending': 'Pending',
    'tickets.state.approved': 'Approved',
    'tickets.state.rejected': 'Rejected',
    'tickets.state.executing': 'Executing',
    'tickets.state.succeeded': 'Succeeded',
    'tickets.state.failed': 'Failed',
    'tickets.state.rolled_back': 'Rolled Back',
    'tickets.state.cancelled': 'Cancelled',
    'tickets.approve': 'Approve',
    'tickets.reject': 'Reject',
    'tickets.execute': 'Execute Ticket',
    'tickets.createRollback': 'Create Rollback Ticket',
    'tickets.rollbackPreview': 'Pre-Change Rollback SQL Preview',
    'tickets.liveExecLog': 'Live Execution Stream (SSE)',
    'diagnostics.title': 'Health Inspection & Slow SQL Diagnostics',
    'diagnostics.runInspect': 'Run Inspection Now',
    'diagnostics.tabHealth': 'Health Reports',
    'diagnostics.tabSlowSql': 'Slow SQL Ranking',
    'diagnostics.tabMonitor': 'Live Sessions & Locks',
    'diagnostics.tabSchedules': 'Cron Schedules',
    'diagnostics.healthScore': 'Health Score',
    'diagnostics.killSession': 'Kill Session',
    'diagnostics.createOptTicket': 'Create Optimization Ticket',
    'ops.title': 'Web SSH · SFTP · ServerOps',
    'ops.tabSsh': 'SSH Terminal',
    'ops.tabSftp': 'SFTP Browser',
    'ops.tabServerOps': 'ServerOps Probe',
    'ops.terminalTheme': 'Terminal Theme',
    'ops.highlightPreset': 'Semantic Highlight',
    'ops.highRiskTitle': 'High-Risk SSH Command Intercepted',
    'ops.recordingActive': 'REC · asciinema v2 stdout-only',
    'ops.recordingOff': 'Recording Off',
    'audit.title': 'Audit Logs & Session Replay',
    'audit.tabLogs': 'Audit Logs',
    'audit.tabRecordings': 'SSH Recordings',
    'audit.replay': 'Replay Session',
    'admin.title': 'Governance & RBAC Admin',
    'admin.tabUsers': 'Users',
    'admin.tabRoles': 'Roles & 4-Layer RBAC',
    'admin.tabProjects': 'Projects',
    'admin.tabAssets': 'Assets & Secrets',
    'admin.tabEnvPolicies': 'Env Policies & Watermark',
    'admin.tabSshRules': 'SSH High-Risk Rules'
  }
} as const;

export type TranslationKey = keyof typeof MESSAGES.zh_CN;

interface I18nContextValue {
  lang: AppLanguage;
  setLang: (lang: AppLanguage) => void;
  antdLocale: Locale;
  t: (key: TranslationKey | string, vars?: Record<string, string | number>) => string;
}

const I18nContext = createContext<I18nContextValue | null>(null);

export const I18nProvider: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  const [lang, setLangState] = useState<AppLanguage>(() => {
    const saved = localStorage.getItem(STORAGE_KEY);
    if (saved === 'en_US' || saved === 'zh_TW' || saved === 'ja_JP' || saved === 'zh_CN') {
      return saved;
    }
    return 'zh_CN';
  });

  const setLang = useCallback((next: AppLanguage) => {
    localStorage.setItem(STORAGE_KEY, next);
    setLangState(next);
  }, []);

  const t = useCallback(
    (key: TranslationKey | string, vars?: Record<string, string | number>) => {
      const extraLoc =
        lang === 'en_US' ? 'en-US' : lang === 'zh_TW' ? 'zh-TW' : lang === 'ja_JP' ? 'ja-JP' : 'zh-CN';
      const basePack = lang === 'en_US' ? MESSAGES.en_US : MESSAGES.zh_CN;
      let text: string =
        LOCALE_PACKS[lang]?.[key] ??
        EXTRA_I18N_MESSAGES[extraLoc]?.[key] ??
        (basePack as Record<string, string>)[key] ??
        (MESSAGES.zh_CN as Record<string, string>)[key] ??
        LOCALE_PACKS.zh_CN[key] ??
        EXTRA_I18N_MESSAGES['zh-CN']?.[key] ??
        key;
      if (vars) {
        for (const [k, v] of Object.entries(vars)) {
          text = text.replace(`{${k}}`, String(v));
        }
      }
      return text;
    },
    [lang]
  );

  const antdLocale =
    lang === 'en_US' ? enUS : lang === 'zh_TW' ? zhTW : lang === 'ja_JP' ? jaJP : zhCN;

  const value = useMemo(() => ({ lang, setLang, antdLocale, t }), [lang, setLang, antdLocale, t]);
  return <I18nContext.Provider value={value}>{children}</I18nContext.Provider>;
};

export function useI18n(): I18nContextValue {
  const ctx = useContext(I18nContext);
  if (!ctx) throw new Error('useI18n must be used inside I18nProvider');
  return ctx;
}
