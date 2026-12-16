import type {
  AssetItem,
  AuditLogItem,
  AuthUser,
  DbMonitorSnapshot,
  EnvPolicyItem,
  HealthResponse,
  InspectionReport,
  InspectionSchedule,
  ProjectItem,
  QueryResultResponse,
  RoleItem,
  SchemaResponse,
  ServerOpsKind,
  ServerOpsResponse,
  SftpEntry,
  SlowSqlEntry,
  SshCmdRule,
  SshPresetsResponse,
  SshRecordingItem,
  TicketItem,
  UserItem,
  WorkflowTemplate
} from '../types/api';

export const DEMO_USER: AuthUser = {
  id: '01941000-0000-7000-8000-000000000001',
  username: 'admin',
  displayName: '林致远 (Platform Admin)',
  email: 'admin@quesail.local',
  authSource: 'local',
  isActive: true,
  roles: ['super_admin'],
  permissions: {
    menus: ['workbench', 'tickets', 'workflows', 'diagnostics', 'ops', 'audit', 'admin'],
    assetScopes: [{ projectId: '*', assetPattern: '*', dbPattern: '*', tablePattern: '*' }],
    capabilities: {
      canQuery: true,
      canExport: true,
      maxExportRows: 50000,
      canSubmitTicket: true,
      canExecuteTicket: true,
      canUseSsh: true,
      canSftpRead: true,
      canSftpWrite: true,
      canServerOps: true,
      canKillSession: true,
      canManageUsers: true,
      canManageRoles: true,
      canManageAssets: true,
      canManageWorkflows: true,
      canViewAudit: true
    },
    maskingRules: [
      { fieldPattern: '*phone*', strategy: 'phone' },
      { fieldPattern: '*email*', strategy: 'email' },
      { fieldPattern: '*id_card*', strategy: 'id_card' }
    ]
  }
};

export const DEMO_HEALTH: HealthResponse = {
  status: 'ok',
  version: '1.0.0-preview',
  dbDriver: 'sqlite',
  sqliteSingleNodeWarning: true,
  bootstrapRequired: false
};

export const DEMO_ENV_POLICIES: EnvPolicyItem[] = [
  {
    id: 'env-prod',
    envTier: 'prod',
    watermarkOn: true,
    watermarkText: '生产环境 · PRODUCTION',
    requireTicket: true,
    allowDirectDdl: false,
    sshRecDefault: true,
    exportRowCap: 1000,
    updatedMs: Date.now()
  },
  {
    id: 'env-test',
    envTier: 'test',
    watermarkOn: false,
    watermarkText: '测试环境',
    requireTicket: false,
    allowDirectDdl: true,
    sshRecDefault: false,
    exportRowCap: 10000,
    updatedMs: Date.now()
  },
  {
    id: 'env-dev',
    envTier: 'dev',
    watermarkOn: false,
    watermarkText: '开发环境',
    requireTicket: false,
    allowDirectDdl: true,
    sshRecDefault: false,
    exportRowCap: 50000,
    updatedMs: Date.now()
  }
];

export const DEMO_PROJECTS: ProjectItem[] = [
  {
    id: 'proj-core',
    projCode: 'core-commerce',
    projName: '核心电商交易域',
    remark: '订单、支付、会员核心数据库与生产集群',
    memberCount: 12,
    createdMs: Date.now() - 86400000 * 30
  },
  {
    id: 'proj-analytics',
    projCode: 'bi-warehouse',
    projName: '数据中台与分析',
    remark: '数仓宽表与日志审计集群',
    memberCount: 7,
    createdMs: Date.now() - 86400000 * 15
  }
];

export const DEMO_ASSETS: AssetItem[] = [
  {
    id: 'asset-pg-prod',
    projectId: 'proj-core',
    projectName: '核心电商交易域',
    assetName: 'prod-orders-pg16',
    assetKind: 'database',
    driverKey: 'postgresql',
    envTier: 'prod',
    host: '10.20.1.18',
    port: 5432,
    dbName: 'orders_prod',
    username: 'quesail_ro',
    readOnly: true,
    recEnabled: -1,
    createdMs: Date.now() - 86400000 * 20,
    updatedMs: Date.now()
  },
  {
    id: 'asset-mysql-test',
    projectId: 'proj-core',
    projectName: '核心电商交易域',
    assetName: 'test-users-mysql8',
    assetKind: 'database',
    driverKey: 'mysql',
    envTier: 'test',
    host: '10.20.2.45',
    port: 3306,
    dbName: 'users_test',
    username: 'dev_rw',
    readOnly: false,
    recEnabled: -1,
    createdMs: Date.now() - 86400000 * 18,
    updatedMs: Date.now()
  },
  {
    id: 'asset-dev-sqlite',
    projectId: 'proj-analytics',
    projectName: '数据中台与分析',
    assetName: 'dev-sandbox-sqlite',
    assetKind: 'database',
    driverKey: 'sqlite',
    envTier: 'dev',
    host: 'local',
    port: 0,
    dbName: 'sandbox.db',
    readOnly: false,
    recEnabled: 0,
    createdMs: Date.now() - 86400000 * 10,
    updatedMs: Date.now()
  },
  {
    id: 'asset-ssh-prod',
    projectId: 'proj-core',
    projectName: '核心电商交易域',
    assetName: 'prod-gateway-01.internal',
    assetKind: 'ssh',
    driverKey: 'ssh',
    envTier: 'prod',
    host: '10.20.0.10',
    port: 22,
    username: 'opsadmin',
    readOnly: false,
    recEnabled: 1,
    createdMs: Date.now() - 86400000 * 12,
    updatedMs: Date.now()
  },
  {
    id: 'asset-ssh-test',
    projectId: 'proj-core',
    projectName: '核心电商交易域',
    assetName: 'test-app-node-02',
    assetKind: 'ssh',
    driverKey: 'ssh',
    envTier: 'test',
    host: '10.20.2.99',
    port: 22,
    username: 'deploy',
    readOnly: false,
    recEnabled: 0,
    createdMs: Date.now() - 86400000 * 5,
    updatedMs: Date.now()
  }
];

export const DEMO_SCHEMA: SchemaResponse = {
  databases: ['orders_prod', 'users_test'],
  schemas: ['public', 'audit'],
  tables: [
    {
      schema: 'public',
      name: 'orders',
      kind: 'table',
      comment: '主订单表',
      columns: [
        { name: 'id', type: 'bigint', nullable: false, primaryKey: true },
        { name: 'order_no', type: 'varchar(32)', nullable: false, primaryKey: false },
        { name: 'user_id', type: 'bigint', nullable: false, primaryKey: false },
        { name: 'amount_cents', type: 'bigint', nullable: false, primaryKey: false },
        { name: 'status', type: 'varchar(24)', nullable: false, primaryKey: false },
        { name: 'meta_json', type: 'jsonb', nullable: true, primaryKey: false },
        { name: 'raw_payload', type: 'bytea', nullable: true, primaryKey: false },
        { name: 'created_at', type: 'timestamptz', nullable: false, primaryKey: false }
      ]
    },
    {
      schema: 'public',
      name: 'customers',
      kind: 'table',
      comment: '客户档案表',
      columns: [
        { name: 'id', type: 'bigint', nullable: false, primaryKey: true },
        { name: 'full_name', type: 'varchar(64)', nullable: false, primaryKey: false },
        { name: 'phone', type: 'varchar(24)', nullable: true, primaryKey: false },
        { name: 'email', type: 'varchar(128)', nullable: true, primaryKey: false },
        { name: 'ext_yaml', type: 'text', nullable: true, primaryKey: false }
      ]
    },
    {
      schema: 'audit',
      name: 'payment_xml_events',
      kind: 'view',
      comment: '渠道回调 XML 视图',
      columns: [
        { name: 'event_id', type: 'uuid', nullable: false, primaryKey: true },
        { name: 'channel', type: 'varchar(32)', nullable: false, primaryKey: false },
        { name: 'body_xml', type: 'xml', nullable: false, primaryKey: false }
      ]
    }
  ]
};

export const DEMO_QUERY_RESULT: QueryResultResponse = {
  columns: ['id', 'order_no', 'customer_phone', 'email', 'status', 'amount_cents', 'meta_json', 'body_xml', 'ext_yaml', 'raw_payload'],
  columnTypes: ['INT8', 'VARCHAR', 'VARCHAR', 'VARCHAR', 'VARCHAR', 'INT8', 'JSONB', 'XML', 'TEXT', 'BYTEA'],
  rows: [
    [
      100421,
      'QS20261216001',
      '138****8812',
      'z***@quesail.io',
      'PAID',
      29900,
      '{"channel":"alipay","coupon":"WINTER20","items":[{"sku":"PRO-1Y","qty":1}]}',
      '<notify><tradeStatus>SUCCESS</tradeStatus><amount>299.00</amount></notify>',
      'region: cn-hangzhou\ntier: enterprise\nflags:\n  - fast_checkout\n  - vip_priority',
      '0x5155455341494c2d424c4f422d3031000a0b0c1f'
    ],
    [
      100422,
      'QS20261216002',
      '139****4401',
      'l***@example.com',
      'PENDING',
      8500,
      '{"channel":"wechat","retry":1,"items":[{"sku":"ADDON-PACK","qty":2}]}',
      '<notify><tradeStatus>WAIT_PAY</tradeStatus><amount>85.00</amount></notify>',
      'region: cn-shanghai\ntier: standard\nflags:\n  - default_route',
      '0x7b22766572223a322c22637263223a393138327d'
    ],
    [
      100423,
      'QS20261216003',
      '186****9930',
      'm***@corp.net',
      'REFUNDED',
      15900,
      '{"channel":"unionpay","refundReason":"duplicate","approvedBy":"dba_01"}',
      '<notify><tradeStatus>REFUNDED</tradeStatus><amount>159.00</amount></notify>',
      'region: ap-southeast-1\ntier: enterprise\nflags:\n  - audit_strict',
      null
    ]
  ],
  affectedRows: 3,
  elapsedMs: 18,
  truncated: false,
  cellTruncated: false,
  maskedCount: 6,
  appliedEnvPolicy: 'prod (read-only + dynamic PII masking)'
};

export const DEMO_WORKFLOWS: WorkflowTemplate[] = [
  {
    id: 'wf-prod-std',
    tplName: '生产环境标准变更审批流',
    projectId: null,
    activeVerId: 'wfv-prod-3',
    isEnabled: true,
    matchJson: { envTiers: ['prod'], ticketKinds: ['sql_change'], riskLevels: ['medium', 'high'] },
    createdMs: Date.now() - 86400000 * 14,
    updatedMs: Date.now() - 3600000,
    versions: [
      {
        id: 'wfv-prod-3',
        tplId: 'wf-prod-std',
        verNum: 3,
        createdBy: 'admin',
        createdMs: Date.now() - 3600000,
        graphJson: { nodes: [], edges: [] }
      },
      {
        id: 'wfv-prod-2',
        tplId: 'wf-prod-std',
        verNum: 2,
        createdBy: 'admin',
        createdMs: Date.now() - 86400000 * 5,
        graphJson: { nodes: [], edges: [] }
      }
    ],
    draftGraph: {
      nodes: [
        { id: 'n-start', type: 'quesailNode', position: { x: 40, y: 170 }, data: { kind: 'start', label: '工单发起' } },
        { id: 'n-policy', type: 'quesailNode', position: { x: 250, y: 170 }, data: { kind: 'policy_check', label: 'SQL 策略预检' } },
        {
          id: 'n-cond',
          type: 'quesailNode',
          position: { x: 470, y: 170 },
          data: { kind: 'condition', label: '风险分流网关', conditionExpr: 'riskLevel == "high" || hasDDL' }
        },
        {
          id: 'n-app-high',
          type: 'quesailNode',
          position: { x: 720, y: 70 },
          data: {
            kind: 'approval',
            label: 'DBA + 安全双人会签',
            approvalMode: 'all',
            approverType: 'role',
            approverRoles: ['dba', 'reviewer']
          }
        },
        {
          id: 'n-app-def',
          type: 'quesailNode',
          position: { x: 720, y: 270 },
          data: {
            kind: 'approval',
            label: '项目 DBA 单签',
            approvalMode: 'single',
            approverType: 'role',
            approverRoles: ['dba']
          }
        },
        {
          id: 'n-cc',
          type: 'quesailNode',
          position: { x: 960, y: 170 },
          data: { kind: 'cc_notify', label: '飞书群抄送', ccChannel: 'webhook', ccTarget: 'https://open.feishu.cn/hook/demo' }
        },
        {
          id: 'n-exec',
          type: 'quesailNode',
          position: { x: 1170, y: 170 },
          data: { kind: 'execute', label: 'DBA 人工触发执行', execMode: 'manual' }
        },
        { id: 'n-end', type: 'quesailNode', position: { x: 1390, y: 170 }, data: { kind: 'end', label: '归档结束' } }
      ],
      edges: [
        { id: 'e1', source: 'n-start', target: 'n-policy' },
        { id: 'e2', source: 'n-policy', target: 'n-cond' },
        { id: 'e3', source: 'n-cond', target: 'n-app-high', label: '高危 / 含 DDL', data: { conditionLabel: '高危 / 含 DDL', isDefault: false } },
        { id: 'e4', source: 'n-cond', target: 'n-app-def', label: '默认/兜底分支', data: { conditionLabel: '默认/兜底分支', isDefault: true } },
        { id: 'e5', source: 'n-app-high', target: 'n-cc' },
        { id: 'e6', source: 'n-app-def', target: 'n-cc' },
        { id: 'e7', source: 'n-cc', target: 'n-exec' },
        { id: 'e8', source: 'n-exec', target: 'n-end' }
      ]
    }
  }
];

export const DEMO_TICKETS: TicketItem[] = [
  {
    id: 'tkt-1001',
    ticketNo: 'QS-20261216-0042',
    ticketKind: 'sql_change',
    projectId: 'proj-core',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    envTier: 'prod',
    applicantId: 'user-dev-1',
    applicantName: '陈明 (Developer)',
    workflowVerId: 'wfv-prod-3',
    curNodeId: 'n-app-high',
    ticketState: 'pending',
    riskLevel: 'high',
    title: '为 orders 表新增支付渠道联合索引并修正历史渠道标识',
    payloadJson: {
      database: 'orders_prod',
      sql: 'CREATE INDEX CONCURRENTLY idx_orders_status_created ON public.orders (status, created_at);\nUPDATE public.orders SET status = \'SETTLED\' WHERE id = 100421;',
      reason: '修复慢查询排行 Top 1 扫描行数过高问题'
    },
    rollbackSql: '-- PreChangeRollbackPlan\nDROP INDEX CONCURRENTLY IF EXISTS public.idx_orders_status_created;\nUPDATE public.orders SET status = \'PAID\' WHERE id = 100421;',
    policyJson: {
      allowed: true,
      requiresRollbackPlan: true,
      effectiveAction: 'confirm',
      riskLevel: 'high',
      summary: '包含生产库 DDL 与 DML 混合变更，已附带可逆回滚计划',
      violations: [
        {
          statementIndex: 0,
          line: 1,
          ruleId: 'prod_ddl_approval',
          statementPreview: 'CREATE INDEX CONCURRENTLY idx_orders_status_created...',
          reason: '生产环境 DDL 必须通过 DBA 审批并建议在业务低峰窗口执行',
          action: 'confirm'
        }
      ]
    },
    workflowGraph: DEMO_WORKFLOWS[0].draftGraph,
    approvals: [
      {
        id: 'app-1',
        ticketId: 'tkt-1001',
        nodeId: 'n-policy',
        approverId: 'system',
        approverName: 'Policy Guard',
        decision: 'approve',
        remark: '策略预检通过（含回滚脚本）',
        decidedMs: Date.now() - 1800000
      }
    ],
    createdMs: Date.now() - 2400000,
    updatedMs: Date.now() - 1800000
  },
  {
    id: 'tkt-1002',
    ticketNo: 'QS-20261216-0041',
    ticketKind: 'data_export',
    projectId: 'proj-core',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    envTier: 'prod',
    applicantId: 'user-dev-2',
    applicantName: '周琪 (Analyst)',
    workflowVerId: 'wfv-prod-3',
    curNodeId: 'n-end',
    ticketState: 'succeeded',
    riskLevel: 'medium',
    title: '导出 12 月企业大客户对账单（脱敏）',
    payloadJson: {
      database: 'orders_prod',
      sql: 'SELECT id, order_no, amount_cents, status FROM public.orders WHERE amount_cents >= 10000;',
      exportFormat: 'csv',
      exportRowCap: 5000,
      reason: '财务月度核销'
    },
    execLogJson: [
      { statementIndex: 0, sqlPreview: 'SELECT id, order_no, amount_cents...', affectedRows: 2418, elapsedMs: 142, status: 'succeeded', message: '导出文件已生成并加密归档' }
    ],
    workflowGraph: DEMO_WORKFLOWS[0].draftGraph,
    createdMs: Date.now() - 86400000,
    updatedMs: Date.now() - 82000000
  }
];

export const DEMO_INSPECTION_REPORTS: InspectionReport[] = [
  {
    id: 'rep-1',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    driver: 'postgresql',
    score: 84,
    summaryTxt: '整体运行稳健，发现 1 项索引缺失告警与 1 项长事务提醒',
    triggeredBy: 'cron:0 3 * * *',
    capturedMs: Date.now() - 3600000 * 4,
    findings: [
      {
        category: 'configuration',
        severity: 'info',
        title: 'shared_buffers 配置合理',
        detail: '当前 shared_buffers = 8GB（约占物理内存 25%），checkpoint_completion_target = 0.9',
        recommendation: '保持当前参数配置即可',
        metricValue: '8GB / 32GB'
      },
      {
        category: 'performance',
        severity: 'warning',
        title: 'orders 表顺序扫描比例偏高',
        detail: '近 24h seq_scan 触发 14,820 次，主要集中在 (status, created_at) 过滤',
        recommendation: '建议创建复合索引 idx_orders_status_created 并验证执行计划',
        metricValue: '42.6% seq_scan'
      },
      {
        category: 'locks_sessions',
        severity: 'warning',
        title: '存在超过 30 秒的 Idle in Transaction 会话',
        detail: '发现 2 个连接处于 idle in transaction 状态，可能阻止 autovacuum 清理死元组',
        recommendation: '配置 idle_in_transaction_session_timeout = 60s',
        metricValue: '2 sessions'
      },
      {
        category: 'storage_bloat',
        severity: 'info',
        title: '表膨胀率处于安全范围',
        detail: 'orders 表死元组比例 3.1%，低于 15% 警戒线',
        recommendation: '无需人工 VACUUM FULL',
        metricValue: '3.1% bloat'
      },
      {
        category: 'security_compliance',
        severity: 'info',
        title: 'SSL 传输加密已启用',
        detail: '所有外部应用连接均强制 TLSv1.3 且启用生产防误操作水印',
        recommendation: '符合企业基线要求',
        metricValue: 'TLSv1.3'
      }
    ]
  },
  {
    id: 'rep-0',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    driver: 'postgresql',
    score: 79,
    summaryTxt: '历史巡检：连接池峰值接近 80%',
    triggeredBy: 'admin',
    capturedMs: Date.now() - 86400000 * 2,
    findings: []
  }
];

export const DEMO_SCHEDULES: InspectionSchedule[] = [
  {
    id: 'sched-1',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    cronExpr: '0 3 * * *',
    isEnabled: true,
    webhookUrl: 'https://open.feishu.cn/open-apis/bot/v2/hook/demo',
    lastRunMs: Date.now() - 3600000 * 4,
    createdMs: Date.now() - 86400000 * 20
  }
];

export const DEMO_SLOW_SQL: SlowSqlEntry[] = [
  {
    sqlDigest: 'SELECT * FROM public.orders WHERE status = ? AND created_at >= ? ORDER BY id DESC LIMIT ?',
    sampleSql: "SELECT * FROM public.orders WHERE status = 'PAID' AND created_at >= NOW() - INTERVAL '7 days' ORDER BY id DESC LIMIT 50;",
    execCount: 1842,
    totalTimeMs: 428120,
    avgTimeMs: 232.4,
    maxTimeMs: 1840.2,
    rowsExamined: 1940200,
    explainPlan:
      'Limit  (cost=18420.12..18425.60 rows=50 width=148) (actual time=218.4..219.1 rows=50 loops=1)\n  -> Sort (Sort Key: id DESC) (actual time=218.2..218.5 rows=50 loops=1)\n       -> Seq Scan on orders (Filter: status = \'PAID\' AND created_at >= ...) (Rows Removed by Filter: 1840120)',
    aiSuggestion: '该查询在 status 与 created_at 条件上缺少联合索引，导致全表顺序扫描 184 万行后内存排序。建议建立 (status, created_at, id) 覆盖联合索引以消除 Sort 并走 Index Scan。',
    suggestedIndexSql: 'CREATE INDEX CONCURRENTLY idx_orders_status_created_id ON public.orders (status, created_at, id DESC);'
  },
  {
    sqlDigest: 'SELECT c.full_name, COUNT(o.id) FROM customers c LEFT JOIN orders o ON c.id = o.user_id GROUP BY c.id',
    sampleSql: 'SELECT c.full_name, COUNT(o.id) FROM customers c LEFT JOIN orders o ON c.id = o.user_id GROUP BY c.id;',
    execCount: 215,
    totalTimeMs: 91200,
    avgTimeMs: 424.1,
    maxTimeMs: 980.5,
    rowsExamined: 640000,
    explainPlan: 'HashAggregate -> Hash Left Join -> Seq Scan on orders',
    aiSuggestion: 'orders.user_id 未建立外键辅助索引，Hash Join 需全扫 orders。建议为 orders(user_id) 增加索引。',
    suggestedIndexSql: 'CREATE INDEX CONCURRENTLY idx_orders_user_id ON public.orders (user_id);'
  }
];

export const DEMO_MONITOR: DbMonitorSnapshot = {
  metrics: {
    activeConnections: 64,
    activeQueries: 9,
    qpsEstimate: 1420,
    bufferHitRatio: 98.7,
    blockedSessions: 1,
    capturedAtUtcMs: Date.now()
  },
  sessions: [
    {
      sessionId: '4102',
      user: 'app_writer',
      host: '10.20.4.12:51244',
      database: 'orders_prod',
      command: 'Query',
      state: 'active',
      durationMs: 14280,
      waitEvent: 'Client:ClientRead',
      sqlText: 'BEGIN; UPDATE public.orders SET status = \'PROCESSING\' WHERE id = 100421;'
    },
    {
      sessionId: '4189',
      user: 'billing_job',
      host: '10.20.4.19:39120',
      database: 'orders_prod',
      command: 'Query',
      state: 'waiting',
      durationMs: 9810,
      waitEvent: 'Lock:tuple',
      blockingSessionId: '4102',
      sqlText: 'UPDATE public.orders SET amount_cents = 30000 WHERE id = 100421;'
    },
    {
      sessionId: '4205',
      user: 'quesail_ro',
      host: '10.20.0.10:44812',
      database: 'orders_prod',
      command: 'Query',
      state: 'active',
      durationMs: 18,
      sqlText: 'SELECT id, order_no FROM public.orders ORDER BY id DESC LIMIT 100;'
    }
  ],
  lockEdges: [{ waitingSessionId: '4189', blockingSessionId: '4102', lockMode: 'ExclusiveLock' }]
};

export const DEMO_SSH_PRESETS: SshPresetsResponse = {
  themes: [
    {
      id: 'quesail-dark',
      name: 'Quesail Dark',
      background: '#111b2e',
      foreground: '#e2e8f0',
      cursor: '#60a5fa',
      selectionBackground: '#1d4ed8',
      black: '#0f172a',
      red: '#f87171',
      green: '#4ade80',
      yellow: '#fbbf24',
      blue: '#60a5fa',
      magenta: '#c084fc',
      cyan: '#22d3ee',
      white: '#e2e8f0',
      brightBlack: '#64748b',
      brightRed: '#fca5a5',
      brightGreen: '#86efac',
      brightYellow: '#fde047',
      brightBlue: '#93c5fd',
      brightMagenta: '#d8b4fe',
      brightCyan: '#67e8f9',
      brightWhite: '#ffffff'
    },
    {
      id: 'quesail-light',
      name: 'Quesail Light',
      background: '#ffffff',
      foreground: '#253548',
      cursor: '#295f9b',
      selectionBackground: '#9ec5fe',
      black: '#1e293b',
      red: '#c81e2b',
      green: '#15803d',
      yellow: '#b45309',
      blue: '#295f9b',
      magenta: '#7c3aed',
      cyan: '#0e7490',
      white: '#f1f5f9',
      brightBlack: '#64748b',
      brightRed: '#dc2626',
      brightGreen: '#16a34a',
      brightYellow: '#d97706',
      brightBlue: '#2563eb',
      brightMagenta: '#9333ea',
      brightCyan: '#0891b2',
      brightWhite: '#ffffff'
    },
    {
      id: 'dracula',
      name: 'Dracula',
      background: '#282a36',
      foreground: '#f8f8f2',
      cursor: '#f8f8f2',
      selectionBackground: '#44475a',
      black: '#21222c',
      red: '#ff5555',
      green: '#50fa7b',
      yellow: '#f1fa8c',
      blue: '#bd93f9',
      magenta: '#ff79c6',
      cyan: '#8be9fd',
      white: '#f8f8f2',
      brightBlack: '#6272a4',
      brightRed: '#ff6e6e',
      brightGreen: '#69ff94',
      brightYellow: '#ffffa5',
      brightBlue: '#d6acff',
      brightMagenta: '#ff92df',
      brightCyan: '#a4ffff',
      brightWhite: '#ffffff'
    },
    {
      id: 'nord',
      name: 'Nord',
      background: '#2e3440',
      foreground: '#d8dee9',
      cursor: '#d8dee9',
      selectionBackground: '#4c566a',
      black: '#3b4252',
      red: '#bf616a',
      green: '#a3be8c',
      yellow: '#ebcb8b',
      blue: '#81a1c1',
      magenta: '#b48ead',
      cyan: '#88c0d0',
      white: '#e5e9f0',
      brightBlack: '#4c566a',
      brightRed: '#bf616a',
      brightGreen: '#a3be8c',
      brightYellow: '#ebcb8b',
      brightBlue: '#81a1c1',
      brightMagenta: '#b48ead',
      brightCyan: '#8fbcbb',
      brightWhite: '#eceff4'
    },
    {
      id: 'solarized-dark',
      name: 'Solarized Dark',
      background: '#002b36',
      foreground: '#839496',
      cursor: '#93a1a1',
      selectionBackground: '#073642',
      black: '#073642',
      red: '#dc322f',
      green: '#859900',
      yellow: '#b58900',
      blue: '#268bd2',
      magenta: '#d33682',
      cyan: '#2aa198',
      white: '#eee8d5',
      brightBlack: '#586e75',
      brightRed: '#cb4b16',
      brightGreen: '#586e75',
      brightYellow: '#657b83',
      brightBlue: '#839496',
      brightMagenta: '#6c71c4',
      brightCyan: '#93a1a1',
      brightWhite: '#fdf6e3'
    },
    {
      id: 'solarized-light',
      name: 'Solarized Light',
      background: '#fdf6e3',
      foreground: '#657b83',
      cursor: '#586e75',
      selectionBackground: '#eee8d5',
      black: '#073642',
      red: '#dc322f',
      green: '#859900',
      yellow: '#b58900',
      blue: '#268bd2',
      magenta: '#d33682',
      cyan: '#2aa198',
      white: '#eee8d5',
      brightBlack: '#586e75',
      brightRed: '#cb4b16',
      brightGreen: '#586e75',
      brightYellow: '#657b83',
      brightBlue: '#839496',
      brightMagenta: '#6c71c4',
      brightCyan: '#93a1a1',
      brightWhite: '#fdf6e3'
    },
    {
      id: 'monokai-pro',
      name: 'Monokai Pro',
      background: '#2d2a2e',
      foreground: '#fcfcfa',
      cursor: '#ffd866',
      selectionBackground: '#5b595c',
      black: '#403e41',
      red: '#ff6188',
      green: '#a9dc76',
      yellow: '#ffd866',
      blue: '#fc9867',
      magenta: '#ab9df2',
      cyan: '#78dce8',
      white: '#fcfcfa',
      brightBlack: '#727072',
      brightRed: '#ff6188',
      brightGreen: '#a9dc76',
      brightYellow: '#ffd866',
      brightBlue: '#fc9867',
      brightMagenta: '#ab9df2',
      brightCyan: '#78dce8',
      brightWhite: '#ffffff'
    },
    {
      id: 'one-dark',
      name: 'One Dark',
      background: '#282c34',
      foreground: '#abb2bf',
      cursor: '#528bff',
      selectionBackground: '#3e4451',
      black: '#1e2127',
      red: '#e06c75',
      green: '#98c379',
      yellow: '#e5c07b',
      blue: '#61afef',
      magenta: '#c678dd',
      cyan: '#56b6c2',
      white: '#abb2bf',
      brightBlack: '#5c6370',
      brightRed: '#e06c75',
      brightGreen: '#98c379',
      brightYellow: '#e5c07b',
      brightBlue: '#61afef',
      brightMagenta: '#c678dd',
      brightCyan: '#56b6c2',
      brightWhite: '#ffffff'
    },
    {
      id: 'tokyo-night',
      name: 'Tokyo Night',
      background: '#1a1b26',
      foreground: '#a9b1d6',
      cursor: '#c0caf5',
      selectionBackground: '#33467c',
      black: '#15161e',
      red: '#f7768e',
      green: '#9ece6a',
      yellow: '#e0af68',
      blue: '#7aa2f7',
      magenta: '#bb9af7',
      cyan: '#7dcfff',
      white: '#a9b1d6',
      brightBlack: '#414868',
      brightRed: '#f7768e',
      brightGreen: '#9ece6a',
      brightYellow: '#e0af68',
      brightBlue: '#7aa2f7',
      brightMagenta: '#bb9af7',
      brightCyan: '#7dcfff',
      brightWhite: '#c0caf5'
    },
    {
      id: 'gruvbox-dark',
      name: 'Gruvbox Dark',
      background: '#282828',
      foreground: '#ebdbb2',
      cursor: '#fabd2f',
      selectionBackground: '#504945',
      black: '#282828',
      red: '#cc241d',
      green: '#98971a',
      yellow: '#d79921',
      blue: '#458588',
      magenta: '#b16286',
      cyan: '#689d6a',
      white: '#a89984',
      brightBlack: '#928374',
      brightRed: '#fb4934',
      brightGreen: '#b8bb26',
      brightYellow: '#fabd2f',
      brightBlue: '#83a598',
      brightMagenta: '#d3869b',
      brightCyan: '#8ec07c',
      brightWhite: '#ebdbb2'
    }
  ],
  highlightPresets: [
    {
      id: 'ops-general',
      name: '通用运维日志 (Ops Log)',
      description: '高亮 ERROR/WARN/INFO、IPv4 地址、时间戳与 HTTP 状态码',
      rules: [
        { pattern: '\\b(ERROR|FATAL|CRITICAL|FAILED|PANIC)\\b', ansiColor: '\x1b[1;31m', label: 'Error' },
        { pattern: '\\b(WARN|WARNING|DEPRECATED)\\b', ansiColor: '\x1b[1;33m', label: 'Warn' },
        { pattern: '\\b(INFO|OK|READY|ACTIVE|RUNNING)\\b', ansiColor: '\x1b[1;32m', label: 'Info' },
        { pattern: '\\b\\d{1,3}(?:\\.\\d{1,3}){3}\\b', ansiColor: '\x1b[36m', label: 'IPv4' }
      ]
    },
    {
      id: 'db-logs',
      name: '数据库日志 (DB / Oracle / PG / MySQL)',
      description: '高亮 ORA-/SQLSTATE 错误码、死锁、慢查询耗时与 SQL 关键字',
      rules: [
        { pattern: '\\b(ORA-\\d{4,5}|SQLSTATE\\[[0-9A-Z]+\\]|DEADLOCK)\\b', ansiColor: '\x1b[1;31m', label: 'DB Error' },
        { pattern: '\\b(duration:\\s*[\\d.]+\\s*ms|Query_time:\\s*[\\d.]+)\\b', ansiColor: '\x1b[1;33m', label: 'Slow Query' },
        { pattern: '\\b(SELECT|UPDATE|DELETE|INSERT|ALTER|COMMIT|ROLLBACK)\\b', ansiColor: '\x1b[1;34m', label: 'SQL Keyword' }
      ]
    },
    {
      id: 'k8s-docker',
      name: 'K8s / Docker 容器日志',
      description: '高亮 CrashLoopBackOff、OOMKilled、Pod 状态与容器 ID',
      rules: [
        { pattern: '\\b(CrashLoopBackOff|OOMKilled|ImagePullBackOff|ErrImagePull|Evicted)\\b', ansiColor: '\x1b[1;31m', label: 'Pod Failure' },
        { pattern: '\\b(ContainerCreating|Terminating|Pending)\\b', ansiColor: '\x1b[1;33m', label: 'Transition' },
        { pattern: '\\b(Running|Healthy|Completed|Up)\\b', ansiColor: '\x1b[1;32m', label: 'Healthy' },
        { pattern: '\\b[0-9a-f]{12}\\b', ansiColor: '\x1b[35m', label: 'ContainerID' }
      ]
    },
    {
      id: 'network-diag',
      name: '网络诊断日志 (tcpdump / ss / ping)',
      description: '高亮丢包、超时、TCP 状态与端口/延迟',
      rules: [
        { pattern: '\\b(timeout|unreachable|100% packet loss|SYN-RECV|TIME-WAIT)\\b', ansiColor: '\x1b[1;31m', label: 'Net Issue' },
        { pattern: '\\b(ESTABLISHED|LISTEN|0% packet loss)\\b', ansiColor: '\x1b[1;32m', label: 'Net OK' },
        { pattern: '\\btime=[\\d.]+\\s*ms\\b', ansiColor: '\x1b[36m', label: 'Latency' }
      ]
    }
  ]
};

export const DEMO_SSH_RULES: SshCmdRule[] = [
  {
    id: 'rule-rm-rf',
    ruleName: '禁止递归删除根目录或核心系统目录',
    pattern: '(^|\\s|;|\\|)(rm\\s+-[rfRF]{1,4}\\s+(/\\s*$|/\\*|/etc|/usr|/var|/boot))',
    envTier: '*',
    actionMode: 'block',
    isEnabled: true,
    remark: '高危破坏性删除命令，所有环境强制阻断'
  },
  {
    id: 'rule-pipe-shell',
    ruleName: '远程脚本直接管道执行 (curl/wget | sh)',
    pattern: '(curl|wget)\\s+[^|]+\\|\\s*(ba)?sh',
    envTier: 'prod',
    actionMode: 'confirm',
    isEnabled: true,
    remark: '生产环境禁止未经审计的远程脚本直执行，请确认来源并填写原因'
  },
  {
    id: 'rule-systemctl-stop',
    ruleName: '停止关键系统或数据库服务',
    pattern: 'systemctl\\s+(stop|disable|mask)\\s+',
    envTier: 'prod',
    actionMode: 'confirm',
    isEnabled: true,
    remark: '生产服务停止将引发业务中断，需二次确认并记入高危审计'
  },
  {
    id: 'rule-dd-mkfs',
    ruleName: '磁盘格式化或裸设备写覆盖',
    pattern: '(^|\\s)(mkfs\\.|dd\\s+.*of=/dev/)',
    envTier: '*',
    actionMode: 'block',
    isEnabled: true,
    remark: '可能导致底层磁盘数据不可逆损坏'
  }
];

export const DEMO_SFTP_ENTRIES: SftpEntry[] = [
  { name: 'nginx', path: '/etc/nginx', isDir: true, sizeBytes: 4096, mode: 'drwxr-xr-x', modifiedMs: Date.now() - 86400000 },
  { name: 'quesail', path: '/etc/quesail', isDir: true, sizeBytes: 4096, mode: 'drwxr-x---', modifiedMs: Date.now() - 7200000 },
  { name: 'config.yaml', path: '/etc/quesail/config.yaml', isDir: false, sizeBytes: 2480, mode: '-rw-r-----', modifiedMs: Date.now() - 3600000 },
  { name: 'docker-compose.yml', path: '/opt/quesail/docker-compose.yml', isDir: false, sizeBytes: 4120, mode: '-rw-r--r--', modifiedMs: Date.now() - 1800000 }
];

export function getDemoServerOps(kind: ServerOpsKind): ServerOpsResponse {
  const map: Record<ServerOpsKind, ServerOpsResponse> = {
    processes: {
      kind: 'processes',
      summary: { total: 142, running: 3, loadAvg: '0.84, 0.72, 0.65', memUsedPct: '61.2%' },
      items: [
        { pid: 1204, user: 'quesail', cpuPct: 3.4, memPct: 4.1, rssMb: 312, cmd: '/usr/local/bin/quesail-worker --socket /run/quesail/worker.sock' },
        { pid: 1288, user: 'quesail', cpuPct: 1.2, memPct: 1.8, rssMb: 140, cmd: '/usr/local/bin/quesail-web -listen :8080' },
        { pid: 1402, user: 'postgres', cpuPct: 12.6, memPct: 24.5, rssMb: 1960, cmd: 'postgres: 16/main: walwriter' }
      ],
      diagnostics: [{ level: 'info', message: 'CPU 与内存负载处于健康区间' }]
    },
    systemd: {
      kind: 'systemd',
      summary: { activeUnits: 48, failedUnits: 0 },
      items: [
        { unit: 'quesail-worker.service', load: 'loaded', active: 'active', sub: 'running', description: 'Quesail C++ Resident Worker' },
        { unit: 'quesail-web.service', load: 'loaded', active: 'active', sub: 'running', description: 'Quesail Go Web Control Plane' },
        { unit: 'nginx.service', load: 'loaded', active: 'active', sub: 'running', description: 'A high performance web server' }
      ],
      diagnostics: [{ level: 'info', message: '无 failed 状态 systemd 单元' }]
    },
    docker: {
      kind: 'docker',
      summary: { containers: 4, running: 4, images: 9 },
      items: [
        { id: 'c81a92ef0112', name: 'quesail-gateway', image: 'quesail/web:1.0.0-slim', state: 'Up 14 days (healthy)', ports: '8080->8080/tcp' },
        { id: 'a442be1089cd', name: 'caddy-tls', image: 'caddy:2.8-alpine', state: 'Up 14 days', ports: '80,443/tcp' }
      ],
      diagnostics: [{ level: 'info', message: '所有容器健康检查均通过' }]
    },
    nginx: {
      kind: 'nginx',
      summary: { version: 'nginx/1.26.2', configTest: 'syntax is ok', upstreams: 2 },
      items: [
        { serverName: 'db.quesail.internal', listen: '443 ssl http2', upstream: '127.0.0.1:8080', wsEnabled: true },
        { serverName: 'metrics.quesail.internal', listen: '9443 ssl', upstream: '127.0.0.1:9090', wsEnabled: false }
      ],
      diagnostics: [{ level: 'info', message: 'nginx -t 语法校验通过，已开启 WebSocket 与 SSE 缓冲关闭' }]
    },
    frp: {
      kind: 'frp',
      summary: { role: 'frpc', serverAddr: '10.10.0.2:7000', activeProxies: 2 },
      items: [
        { proxyName: 'pg-read-tunnel', type: 'tcp', localIp: '127.0.0.1', localPort: 5432, remotePort: 15432, status: 'running' },
        { proxyName: 'ssh-bastion', type: 'stcp', localIp: '127.0.0.1', localPort: 22, remotePort: 0, status: 'running' }
      ],
      diagnostics: [{ level: 'info', message: 'FRP 隧道心跳正常' }]
    },
    firewall: {
      kind: 'firewall',
      summary: { backend: 'nftables / ufw', defaultIncoming: 'deny', openRules: 4 },
      items: [
        { chain: 'INPUT', proto: 'tcp', port: '443', source: '0.0.0.0/0', action: 'ACCEPT', comment: 'HTTPS Gateway' },
        { chain: 'INPUT', proto: 'tcp', port: '22', source: '10.20.0.0/16', action: 'ACCEPT', comment: 'Internal Bastion' },
        { chain: 'INPUT', proto: 'tcp', port: '5432', source: '10.20.0.0/16', action: 'ACCEPT', comment: 'PG Private Subnet' }
      ],
      diagnostics: [{ level: 'info', message: '高危端口未对公网开放' }]
    },
    dns: {
      kind: 'dns',
      summary: { nameservers: '10.20.0.2, 223.5.5.5', avgLatencyMs: 2.1 },
      items: [
        { record: 'db.quesail.internal', type: 'A', value: '10.20.1.18', ttl: 60 },
        { record: 'ldap.corp.internal', type: 'A', value: '10.20.0.50', ttl: 300 }
      ],
      diagnostics: [{ level: 'info', message: '内部域名解析正常' }]
    },
    python: {
      kind: 'python',
      summary: { pythonVersion: '3.12.3', virtualenvs: 2 },
      items: [
        { env: '/opt/venv/ops-scripts', python: '3.12.3', packages: 28, owner: 'opsadmin' },
        { env: '/usr/bin/python3', python: '3.12.3', packages: 14, owner: 'root' }
      ],
      diagnostics: [{ level: 'info', message: '系统 Python 与虚拟环境隔离正常' }]
    }
  };
  return map[kind];
}

export const DEMO_USERS: UserItem[] = [
  {
    id: DEMO_USER.id,
    username: 'admin',
    displayName: '林致远',
    email: 'admin@quesail.local',
    authSource: 'local',
    isActive: true,
    mustResetPw: false,
    roles: ['role-super-admin'],
    roleNames: ['SuperAdmin'],
    createdMs: Date.now() - 86400000 * 30,
    updatedMs: Date.now()
  },
  {
    id: 'user-dba-1',
    username: 'wang_dba',
    displayName: '王岳 (首席 DBA)',
    email: 'dba@quesail.local',
    authSource: 'ldap',
    isActive: true,
    mustResetPw: false,
    roles: ['role-dba'],
    roleNames: ['DBA'],
    createdMs: Date.now() - 86400000 * 25,
    updatedMs: Date.now()
  },
  {
    id: 'user-dev-1',
    username: 'chen_dev',
    displayName: '陈明 (研发)',
    email: 'chen@quesail.local',
    authSource: 'oidc',
    isActive: true,
    mustResetPw: false,
    roles: ['role-developer'],
    roleNames: ['Developer'],
    createdMs: Date.now() - 86400000 * 15,
    updatedMs: Date.now()
  }
];

export const DEMO_ROLES: RoleItem[] = [
  {
    id: 'role-super-admin',
    roleCode: 'super_admin',
    roleName: '系统超管 (SuperAdmin)',
    isBuiltin: true,
    perms: DEMO_USER.permissions,
    createdMs: Date.now() - 86400000 * 30,
    updatedMs: Date.now()
  },
  {
    id: 'role-dba',
    roleCode: 'dba',
    roleName: '数据库管理员 (DBA)',
    isBuiltin: true,
    perms: {
      menus: ['workbench', 'tickets', 'workflows', 'diagnostics', 'ops', 'audit'],
      assetScopes: [{ projectId: '*', assetPattern: '*', dbPattern: '*', tablePattern: '*' }],
      capabilities: {
        canQuery: true,
        canExport: true,
        maxExportRows: 50000,
        canSubmitTicket: true,
        canExecuteTicket: true,
        canUseSsh: true,
        canSftpRead: true,
        canSftpWrite: true,
        canServerOps: true,
        canKillSession: true,
        canManageUsers: false,
        canManageRoles: false,
        canManageAssets: true,
        canManageWorkflows: true,
        canViewAudit: true
      },
      maskingRules: [{ fieldPattern: '*id_card*', strategy: 'id_card' }]
    },
    createdMs: Date.now() - 86400000 * 30,
    updatedMs: Date.now()
  },
  {
    id: 'role-developer',
    roleCode: 'developer',
    roleName: '应用研发 (Developer)',
    isBuiltin: true,
    perms: {
      menus: ['workbench', 'tickets', 'diagnostics'],
      assetScopes: [{ projectId: 'proj-core', assetPattern: '*', dbPattern: '*', tablePattern: '*' }],
      capabilities: {
        canQuery: true,
        canExport: true,
        maxExportRows: 1000,
        canSubmitTicket: true,
        canExecuteTicket: false,
        canUseSsh: false,
        canSftpRead: false,
        canSftpWrite: false,
        canServerOps: false,
        canKillSession: false,
        canManageUsers: false,
        canManageRoles: false,
        canManageAssets: false,
        canManageWorkflows: false,
        canViewAudit: false
      },
      maskingRules: [
        { fieldPattern: '*phone*', strategy: 'phone' },
        { fieldPattern: '*email*', strategy: 'email' }
      ]
    },
    createdMs: Date.now() - 86400000 * 30,
    updatedMs: Date.now()
  }
];

export const DEMO_AUDIT_LOGS: AuditLogItem[] = [
  {
    id: 'aud-1',
    userId: 'user-dev-1',
    username: 'chen_dev',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    envTier: 'prod',
    opKind: 'query',
    opAction: 'workbench.query',
    riskLevel: 'low',
    clientIp: '10.20.8.44',
    detailJson: { sql: 'SELECT id, order_no, customer_phone FROM public.orders LIMIT 50;', elapsedMs: 18, maskedCount: 6 },
    createdMs: Date.now() - 1200000
  },
  {
    id: 'aud-2',
    userId: 'user-dba-1',
    username: 'wang_dba',
    assetId: 'asset-ssh-prod',
    assetName: 'prod-gateway-01.internal',
    envTier: 'prod',
    opKind: 'ssh_cmd',
    opAction: 'ssh.high_risk.confirm',
    riskLevel: 'high',
    clientIp: '10.20.8.12',
    detailJson: { command: 'systemctl restart nginx', reason: '刷新上游 TLS 证书配置', decision: 'confirm' },
    createdMs: Date.now() - 3600000
  },
  {
    id: 'aud-3',
    userId: 'user-dev-1',
    username: 'chen_dev',
    assetId: 'asset-pg-prod',
    assetName: 'prod-orders-pg16',
    envTier: 'prod',
    opKind: 'ticket',
    opAction: 'ticket.create',
    riskLevel: 'high',
    clientIp: '10.20.8.44',
    detailJson: { ticketNo: 'QS-20261216-0042', title: '为 orders 表新增支付渠道联合索引' },
    createdMs: Date.now() - 2400000
  }
];

export const DEMO_RECORDINGS: SshRecordingItem[] = [
  {
    id: 'rec-1',
    assetId: 'asset-ssh-prod',
    assetName: 'prod-gateway-01.internal',
    userId: 'user-dba-1',
    username: 'wang_dba',
    envTier: 'prod',
    storageKey: 'recordings/2026/12/16/rec-1.cast.gz',
    fileBytes: 42180,
    durationMs: 12400,
    truncated: false,
    startedMs: Date.now() - 3600000,
    endedMs: Date.now() - 3587600
  }
];

export const DEMO_ASCIICAST = [
  JSON.stringify({ version: 2, width: 100, height: 28, timestamp: 1765872000, title: 'prod-gateway-01.internal (stdout-only)' }),
  JSON.stringify([0.1, 'o', '\x1b[1;32m[quesail-bastion]\x1b[0m Connected to prod-gateway-01.internal (asciinema stdout-only mode)\r\n']),
  JSON.stringify([0.5, 'o', '\x1b[36mopsadmin@prod-gateway-01\x1b[0m:~$ uname -a && uptime\r\n']),
  JSON.stringify([0.8, 'o', 'Linux prod-gateway-01 6.8.0-45-generic #45-Ubuntu SMP x86_64 GNU/Linux\r\n 10:15:02 up 48 days, 04:12,  1 user,  load average: 0.84, 0.72, 0.65\r\n']),
  JSON.stringify([1.8, 'o', '\x1b[36mopsadmin@prod-gateway-01\x1b[0m:~$ systemctl status quesail-worker --no-pager\r\n']),
  JSON.stringify([2.3, 'o', '● quesail-worker.service - Quesail C++ Resident Worker\r\n   Loaded: loaded (/etc/systemd/system/quesail-worker.service; enabled)\r\n   Active: \x1b[1;32mactive (running)\x1b[0m since Mon 2026-11-02 06:03:00 UTC\r\n']),
  JSON.stringify([4.0, 'o', '\x1b[36mopsadmin@prod-gateway-01\x1b[0m:~$ tail -n 3 /var/log/quesail/worker.log\r\n']),
  JSON.stringify([4.6, 'o', '2026-12-16T10:14:58Z INFO  fast_lane=8 query_lane=32 pooled_conns=6\r\n2026-12-16T10:15:01Z WARN  slow_query asset=prod-orders-pg16 elapsed=232ms\r\n2026-12-16T10:15:02Z INFO  health_ping ok\r\n']),
  JSON.stringify([6.2, 'o', '\x1b[36mopsadmin@prod-gateway-01\x1b[0m:~$ exit\r\nSession closed cleanly.\r\n'])
].join('\n');
