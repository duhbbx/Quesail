import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import { Button, Alert, Badge, Card, Descriptions, Drawer, Dropdown, Form, Input, InputNumber, Modal, Popconfirm, Radio, Segmented, Select, Space, Spin, Switch, Table, Tabs, Tag, Timeline, Tooltip, Typography, message } from 'antd';
import { CalendarOutlined, CheckOutlined, CloseOutlined, CopyOutlined, DownloadOutlined, ExportOutlined, EyeOutlined, FormatPainterOutlined, MessageOutlined, PlayCircleOutlined, PlusOutlined, ReloadOutlined, RollbackOutlined, SafetyCertificateOutlined, SearchOutlined, StopOutlined, SwapOutlined, WarningOutlined } from '@ant-design/icons';
import { ApiError, api } from '../api/client';
import { realtimeEvents } from '../api/realtime';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import { getGrantedDatabases, resolvePreferredDatabase } from '../utils/assetScope';
import { resolveEngineFamily, resolveEngineProfile } from '../utils/engineProfiles';
import {
  detectSqlKindMismatch,
  getTicketKindColor,
  inferChangeTicketKind,
  normalizeCreateTicketKind
} from '../utils/ticketKinds';
import type {
  ApproverDelegation,
  CatalogNodeKind,
  DBAccessRequest,
  ObjectDiffItem,
  ObjectSourceResponse,
  PolicyCheckResponse,
  PreExecuteDriftReport,
  RelatedTableImpact,
  SymbolInfoResponse,
  TableDetailResponse,
  TicketApproverOption,
  TicketDMLSnapshot,
  TicketGovernancePolicy,
  TicketImpactReport,
  TicketItem,
  TicketKind,
  TicketState
} from '../types/api';
import { DbDriverIcon } from '../components/DbDriverIcon';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor, formatSqlQuick } from '../components/CodeMirrorEditor';
import { WorkflowGraphCanvas, type RuntimeNodeStatus } from '../components/WorkflowGraphCanvas';
import { showErrorModal } from '../components/ErrorDialog';
import { ReleasePipelinePanel } from '../components/tickets/ReleasePipelinePanel';
import { TicketAiPrecheckCard } from '../components/tickets/TicketAiPrecheckCard';
import { TicketObjectDiffCard } from '../components/tickets/TicketObjectDiffCard';
import { MfaStepUpModal } from '../components/MfaStepUpModal';

async function copySqlText(text: string, label = 'SQL'): Promise<void> {
  if (!text) {
    message.warning(`当前无${label}内容可复制`);
    return;
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text);
    } else {
      throw new Error('clipboard unavailable');
    }
    message.success(`已复制${label}到剪贴板`);
  } catch {
    const ta = document.createElement('textarea');
    ta.value = text;
    ta.style.position = 'fixed';
    ta.style.opacity = '0';
    document.body.appendChild(ta);
    ta.select();
    try {
      document.execCommand('copy');
      message.success(`已复制${label}到剪贴板`);
    } catch {
      message.error('复制失败，请手动选中文本按 Cmd/Ctrl+C');
    } finally {
      document.body.removeChild(ta);
    }
  }
}

async function formatTicketSql(
  assetId: string | undefined,
  driverKey: string | undefined,
  sqlText: string
): Promise<string> {
  if (!sqlText.trim()) return sqlText;
  if (!assetId) return formatSqlQuick(sqlText);
  try {
    const res = await api.formatSql(assetId, { driver: driverKey, sql: sqlText });
    return res.formattedSql || formatSqlQuick(sqlText);
  } catch {
    return formatSqlQuick(sqlText);
  }
}

const STATE_COLOR: Record<TicketState, string> = {
  pending: 'processing',
  approved: 'cyan',
  rejected: 'error',
  executing: 'warning',
  succeeded: 'success',
  failed: 'error',
  rolled_back: 'purple',
  cancelled: 'default'
};

function relationLabel(relation: string): string {
  switch (relation) {
    case 'foreign_key':
      return '外键引用';
    case 'cascade_delete':
      return '级联删除';
    case 'cascade_update':
      return '级联更新';
    case 'trigger':
      return '触发器';
    case 'view':
      return '依赖视图';
    default:
      return relation;
  }
}

interface TicketImpactCardProps {
  impact?: TicketImpactReport | null;
  onRefresh?: () => void;
  refreshing?: boolean;
  title?: string;
}

const TicketImpactCard: React.FC<TicketImpactCardProps> = ({
  impact,
  onRefresh,
  refreshing = false,
  title = '影响行数与关联数据影响'
}) => {
  const { themeSpec } = useApp();

  return (
    <Card
      size="small"
      title={
        <Space size={8}>
          <span>{title}</span>
          {impact && !impact.error && (
            <Tag color={impact.hasMissingWhere ? 'red' : impact.totalAffectedRows > 1000 ? 'orange' : 'blue'}>
              {impact.totalAffectedRows < 0
                ? '无法估算'
                : impact.exactCount
                ? `${impact.totalAffectedRows} 行 (精确)`
                : `~${impact.totalAffectedRows} 行 (估算)`}
            </Tag>
          )}
          {impact?.hasMissingWhere && (
            <Tag color="red" icon={<WarningOutlined />}>
              存在无 WHERE 全表操作
            </Tag>
          )}
        </Space>
      }
      extra={
        onRefresh ? (
          <Button size="small" icon={<ReloadOutlined spin={refreshing} />} loading={refreshing} onClick={onRefresh}>
            实时重算影响面
          </Button>
        ) : null
      }
    >
      {!impact ? (
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          尚未生成影响面评估报告，可点击「实时重算影响面」基于当前目标库统计影响行数与外键/触发器/视图关联。
        </Typography.Text>
      ) : (
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          {impact.error && <Alert type="warning" showIcon message={`影响面分析提示：${impact.error}`} />}

          {impact.hasMissingWhere && (
            <Alert
              type="error"
              showIcon
              message="高危预警：检测到缺少 WHERE 条件的 UPDATE / DELETE 语句"
              description="无条件 DML 将影响目标表全部数据行，请确认业务必要性并准备回滚方案。"
            />
          )}

          {Array.isArray(impact.warnings) && impact.warnings.length > 0 && (
            <Alert
              type="warning"
              showIcon
              message="影响面注意事项"
              description={
                <ul style={{ margin: 0, paddingLeft: 18 }}>
                  {impact.warnings.map((w, idx) => (
                    <li key={idx}>{w}</li>
                  ))}
                </ul>
              }
            />
          )}

          {Array.isArray(impact.statements) && impact.statements.length > 0 && (
            <div>
              <Typography.Text strong style={{ fontSize: 12 }}>
                逐语句预计影响行数
              </Typography.Text>
              <Table
                size="small"
                pagination={false}
                rowKey={(r) => `${r.statementIndex}-${r.targetTable}`}
                style={{ marginTop: 6 }}
                dataSource={impact.statements}
                columns={[
                  {
                    title: '#',
                    dataIndex: 'statementIndex',
                    width: 48,
                    render: (idx: number) => `#${idx + 1}`
                  },
                  {
                    title: '操作',
                    dataIndex: 'operation',
                    width: 90,
                    render: (op: string) => <Tag>{op}</Tag>
                  },
                  {
                    title: '目标表',
                    dataIndex: 'targetTable',
                    render: (tb: string) => <span className="qs-mono">{tb || '-'}</span>
                  },
                  {
                    title: '预计影响行数',
                    width: 130,
                    render: (_, s) => {
                      const needsWhere = s.operation === 'UPDATE' || s.operation === 'DELETE';
                      if (s.affectedRows < 0) {
                        return <Tag>无法估算</Tag>;
                      }
                      return (
                        <Tag color={needsWhere && !s.hasWhere ? 'red' : s.affectedRows > 1000 ? 'orange' : 'blue'}>
                          {s.estimated ? `~${s.affectedRows} 行` : `${s.affectedRows} 行`}
                        </Tag>
                      );
                    }
                  },
                  {
                    title: 'WHERE 条件',
                    dataIndex: 'hasWhere',
                    width: 100,
                    render: (hasWhere: boolean, s) => {
                      const needsWhere = s.operation === 'UPDATE' || s.operation === 'DELETE';
                      if (!needsWhere) {
                        return <Tag>不适用</Tag>;
                      }
                      return hasWhere ? <Tag color="green">已包含</Tag> : <Tag color="red">缺失</Tag>;
                    }
                  },
                  {
                    title: '提示',
                    dataIndex: 'warning',
                    render: (w?: string) =>
                      w ? <Typography.Text type="danger">{w}</Typography.Text> : <Typography.Text type="secondary">-</Typography.Text>
                  }
                ]}
              />
            </div>
          )}

          {Array.isArray(impact.relatedImpacts) && impact.relatedImpacts.length > 0 && (
            <div>
              <Typography.Text strong style={{ fontSize: 12 }}>
                关联表 / 级联外键 / 触发器 / 视图影响
              </Typography.Text>
              <div style={{ display: 'flex', flexDirection: 'column', gap: 6, marginTop: 6 }}>
                {impact.relatedImpacts.map((ri: RelatedTableImpact, idx: number) => (
                  <div
                    key={`${ri.table}-${ri.relation}-${idx}`}
                    style={{
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      gap: 8,
                      padding: '6px 8px',
                      borderRadius: 6,
                      background: themeSpec.colors.bgSubtle,
                      border: `1px solid ${themeSpec.colors.borderSubtle}`
                    }}
                  >
                    <Space size={8} wrap>
                      <Tag
                        color={
                          ri.relation === 'cascade_delete'
                            ? 'red'
                            : ri.relation === 'cascade_update' || ri.relation === 'trigger'
                            ? 'orange'
                            : 'blue'
                        }
                        style={{ margin: 0 }}
                      >
                        {relationLabel(ri.relation)}
                      </Tag>
                      <span className="qs-mono" style={{ fontSize: 12, fontWeight: 500 }}>
                        {ri.table}
                      </span>
                      {ri.detail && (
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          {ri.detail}
                        </Typography.Text>
                      )}
                    </Space>
                    {typeof ri.estimatedRows === 'number' && (
                      <Tag style={{ margin: 0 }}>约 {ri.estimatedRows} 行</Tag>
                    )}
                  </div>
                ))}
              </div>
            </div>
          )}

          {impact.analyzedAtMs > 0 && (
            <Typography.Text type="secondary" style={{ fontSize: 11 }}>
              分析时间：{new Date(impact.analyzedAtMs).toLocaleString()}
            </Typography.Text>
          )}
        </Space>
      )}
    </Card>
  );
};

export const TicketsPage: React.FC = () => {
  const location = useLocation();
  const navigate = useNavigate();
  const {
    user,
    assets,
    envPolicies,
    hasCapability,
    pendingApprovalCount,
    unreadRejectedTicketCount,
    unreadRejectedTicketIds,
    refreshPendingApprovalCount,
    refreshNotifications,
    openTicketModal,
    ackRejectedTickets,
    setAccessRequestModalOpen,
    themeSpec
  } = useApp();
  const unreadRejectedSet = useMemo(() => new Set(unreadRejectedTicketIds), [unreadRejectedTicketIds]);
  const { t } = useI18n();
  const canApprove = hasCapability('ticket:approve');
  const canExecute = hasCapability('ticket:execute');
  const canManageWorkflows = hasCapability('workflows:manage');

  const [tickets, setTickets] = useState<TicketItem[]>([]);
  const [selectedTicketIds, setSelectedTicketIds] = useState<string[]>([]);
  const [batchRemark, setBatchRemark] = useState('');
  const [batchSubmitting, setBatchSubmitting] = useState(false);

  const [govPolicy, setGovPolicy] = useState<TicketGovernancePolicy>({
    pendingSlaHours: 24,
    approvedValidHours: 72,
    autoExpireApproved: true,
    escalationRoleCode: 'super_admin',
    quickRejectReasons: [
      '缺少回滚脚本或变更前快照',
      '缺少高危 WHERE 条件或影响行数过大',
      '请在业务低峰期或维护窗口重新提交'
    ]
  });
  const [delegations, setDelegations] = useState<ApproverDelegation[]>([]);
  const [delegationApprovers, setDelegationApprovers] = useState<TicketApproverOption[]>([]);
  const [govModalOpen, setGovModalOpen] = useState(false);
  const [savingGovPolicy, setSavingGovPolicy] = useState(false);
  const [savingDelegation, setSavingDelegation] = useState(false);
  const [newDelegateId, setNewDelegateId] = useState<string>('');
  const [newDelegateDays, setNewDelegateDays] = useState<number>(3);
  const [newDelegateReason, setNewDelegateReason] = useState<string>('');
  const [runningPostCheck, setRunningPostCheck] = useState(false);
  const [myAccessRequests, setMyAccessRequests] = useState<DBAccessRequest[]>([]);
  const [loading, setLoading] = useState(false);
  const [filterState, setFilterState] = useState<string>('');
  const [filterKind, setFilterKind] = useState<string>('');
  const [filterQuery, setFilterQuery] = useState<string>('');
  const [exportingLedger, setExportingLedger] = useState(false);
  const [ticketScope, setTicketScope] = useState<'all' | 'mine' | 'pending_me'>('all');
  const [activeView, setActiveView] = useState<'tickets' | 'releases'>('tickets');

  const [detailTicket, setDetailTicket] = useState<TicketItem | null>(null);
  const [detailSnapshots, setDetailSnapshots] = useState<TicketDMLSnapshot[]>([]);
  const [loadingSnapshots, setLoadingSnapshots] = useState(false);
  const [detailFormattedSql, setDetailFormattedSql] = useState<string | null>(null);
  const [detailFormattedRollbackSql, setDetailFormattedRollbackSql] = useState<string | null>(null);
  const [detailFormatting, setDetailFormatting] = useState(false);
  const [approveRemark, setApproveRemark] = useState('');
  const [commentText, setCommentText] = useState('');
  const [commentSubmitting, setCommentSubmitting] = useState(false);
  const [sseLogs, setSseLogs] = useState<string[]>([]);
  const [refreshingImpact, setRefreshingImpact] = useState(false);

  const [objDefState, setObjDefState] = useState<{
    open: boolean;
    loading: boolean;
    assetId: string;
    database?: string;
    driverKey?: string;
    info: SymbolInfoResponse | null;
    tableDetail: TableDetailResponse | null;
    objectSource: ObjectSourceResponse | null;
    error?: string;
  }>({
    open: false,
    loading: false,
    assetId: '',
    info: null,
    tableDetail: null,
    objectSource: null
  });

  const [createOpen, setCreateOpen] = useState(false);
  const [createKind, setCreateKind] = useState<TicketKind>('dml_change');
  const createKindManualRef = useRef(false);
  const [createAssetId, setCreateAssetId] = useState<string>('');
  const [createDatabase, setCreateDatabase] = useState<string>('');
  const [createSchema, setCreateSchema] = useState<string>('');
  const [createDbOptions, setCreateDbOptions] = useState<string[]>([]);
  const [createSchemaOptions, setCreateSchemaOptions] = useState<string[]>([]);
  const [schemaLoading, setSchemaLoading] = useState(false);
  const [dbSearch, setDbSearch] = useState('');
  const [schemaSearch, setSchemaSearch] = useState('');
  const [createTitle, setCreateTitle] = useState('');
  const [createSql, setCreateSql] = useState('');
  const [createReason, setCreateReason] = useState('');
  const [createScopeDesc, setCreateScopeDesc] = useState('');
  const [createPermMode, setCreatePermMode] = useState<'read' | 'write' | 'ddl'>('read');
  const [createExportCap, setCreateExportCap] = useState(5000);
  const [createExpireHours, setCreateExpireHours] = useState(168);
  const [policyPreview, setPolicyPreview] = useState<PolicyCheckResponse | null>(null);
  const [impactPreview, setImpactPreview] = useState<TicketImpactReport | null>(null);
  const [objectDiffsPreview, setObjectDiffsPreview] = useState<ObjectDiffItem[] | null>(null);
  const [prechecking, setPrechecking] = useState(false);
  const prefillRef = useRef<{ database?: string; schema?: string }>({});

  // Reject Modal (optional remark)
  const [rejectModalOpen, setRejectModalOpen] = useState(false);
  const [rejectTargetTicket, setRejectTargetTicket] = useState<TicketItem | null>(null);
  const [rejectRemark, setRejectRemark] = useState('');
  const [rejectSubmitting, setRejectSubmitting] = useState(false);

  // Cancel / Withdraw Modal
  const [cancelModalOpen, setCancelModalOpen] = useState(false);
  const [cancelTargetTicket, setCancelTargetTicket] = useState<TicketItem | null>(null);
  const [cancelRemark, setCancelRemark] = useState('');
  const [cancelSubmitting, setCancelSubmitting] = useState(false);

  // Transfer Approval Modal
  const [transferModalOpen, setTransferModalOpen] = useState(false);
  const [transferTargetTicket, setTransferTargetTicket] = useState<TicketItem | null>(null);
  const [transferApprovers, setTransferApprovers] = useState<TicketApproverOption[]>([]);
  const [loadingApprovers, setLoadingApprovers] = useState(false);
  const [transferTargetUserId, setTransferTargetUserId] = useState<string>('');
  const [transferRemark, setTransferRemark] = useState('');
  const [transferSubmitting, setTransferSubmitting] = useState(false);

  // Pre-Execute Object Drift Modal
  const [driftModalOpen, setDriftModalOpen] = useState(false);
  const [driftTargetTicket, setDriftTargetTicket] = useState<TicketItem | null>(null);
  const [driftReport, setDriftReport] = useState<PreExecuteDriftReport | null>(null);
  const [forcingDriftExec, setForcingDriftExec] = useState(false);

  // Step-Up MFA Verification Modal
  const [mfaModalState, setMfaModalState] = useState<{
    open: boolean;
    opLabel: string;
    retryAction: (() => Promise<void>) | null;
  }>({ open: false, opLabel: '', retryAction: null });

  // Schedule Execution Window Modal
  const [schedModalOpen, setSchedModalOpen] = useState(false);
  const [schedTargetTicket, setSchedTargetTicket] = useState<TicketItem | null>(null);
  const [schedDateTime, setSchedDateTime] = useState('');
  const [schedWindowLabel, setSchedWindowLabel] = useState('凌晨维护窗口 02:00-04:00');
  const [savingSched, setSavingSched] = useState(false);

  const assetMap = useMemo(() => {
    const map = new Map<string, (typeof assets)[number]>();
    assets.forEach((a) => map.set(a.id, a));
    return map;
  }, [assets]);

  const formatLocalDateTimeInput = (ms: number) => {
    const d = new Date(ms);
    const pad = (n: number) => String(n).padStart(2, '0');
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}`;
  };

  const openScheduleModal = (ticket: TicketItem) => {
    setSchedTargetTicket(ticket);
    const defaultMs = ticket.schedExecMs || Date.now() + 3600_000 * 4;
    setSchedDateTime(formatLocalDateTimeInput(defaultMs));
    setSchedWindowLabel(ticket.schedWindowLabel || '凌晨维护窗口 02:00-04:00');
    setSchedModalOpen(true);
  };

  const loadMyAccessRequests = useCallback(async () => {
    try {
      const res = await api.listAccessRequests({ mine: true });
      setMyAccessRequests(res.items);
    } catch {
      // ignore
    }
  }, []);

  const isSelfApprovalForbidden = useCallback(
    (ticket?: TicketItem | null): boolean => {
      if (!ticket || !user?.id || ticket.applicantId !== user.id) return false;
      const pol = envPolicies.find((p) => p.envTier === ticket.envTier);
      return Boolean(pol?.forbidSelfApproval ?? pol?.policy?.forbidSelfApproval);
    },
    [envPolicies, user?.id]
  );

  const canCancelTicket = useCallback(
    (ticket?: TicketItem | null): boolean => {
      if (!ticket) return false;
      if (ticket.ticketState !== 'pending' && ticket.ticketState !== 'approved') return false;
      if (!user?.id) return false;
      return ticket.applicantId === user.id || canApprove || hasCapability('users:manage');
    },
    [user?.id, canApprove, hasCapability]
  );

  const loadTickets = async () => {
    setLoading(true);
    try {
      const res = await api.listTickets({
        state: filterState || undefined,
        kind: filterKind || undefined,
        q: filterQuery.trim() || undefined,
        mine: ticketScope === 'mine' || undefined,
        pendingMe: ticketScope === 'pending_me' || undefined
      });
      setTickets(res.items);
      void refreshPendingApprovalCount();
      void loadMyAccessRequests();
    } catch (err) {
      showErrorModal({ key: 'tickets-load', title: '加载工单列表失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadTickets();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [filterState, filterKind, ticketScope]);

  const loadGovernanceExtras = useCallback(async () => {
    try {
      const [polRes, delRes] = await Promise.all([
        api.getTicketGovernancePolicy(),
        api.listTicketDelegations()
      ]);
      if (polRes?.policy) setGovPolicy(polRes.policy);
      setDelegations(delRes.items || []);
    } catch {
      // ignore initial governance metadata error
    }
    if (canApprove) {
      try {
        const apRes = await api.listTicketApprovers();
        setDelegationApprovers(apRes.items || []);
      } catch {
        // ignore
      }
    }
  }, [canApprove]);

  useEffect(() => {
    void loadGovernanceExtras();
  }, [loadGovernanceExtras]);

  useEffect(() => {
    const unsub = realtimeEvents.on('access_request.updated', () => {
      void loadMyAccessRequests();
    });
    return unsub;
  }, [loadMyAccessRequests]);

  useEffect(() => {
    if (!detailTicket?.id) {
      setDetailSnapshots([]);
      setLoadingSnapshots(false);
      return;
    }
    let cancelled = false;
    setLoadingSnapshots(true);
    setDetailSnapshots([]);
    api
      .listTicketSnapshots(detailTicket.id)
      .then((res) => {
        if (!cancelled) {
          setDetailSnapshots(Array.isArray(res.items) ? res.items : []);
        }
      })
      .catch(() => {
        if (!cancelled) setDetailSnapshots([]);
      })
      .finally(() => {
        if (!cancelled) setLoadingSnapshots(false);
      });
    return () => {
      cancelled = true;
    };
  }, [detailTicket?.id]);

  useEffect(() => {
    const st = location.state as
      | {
          openTicketId?: string;
          prefillSql?: string;
          rollbackSql?: string;
          assetId?: string;
          prefillDatabase?: string;
          prefillSchema?: string;
          kind?: TicketKind;
          title?: string;
        }
      | null;
    if (st?.openTicketId) {
      const targetId = st.openTicketId;
      navigate('.', { replace: true, state: null });
      void api
        .getTicket(targetId)
        .then((tk) => {
          setDetailTicket(tk);
          if (tk.ticketState === 'rejected' || unreadRejectedSet.has(targetId)) {
            void refreshPendingApprovalCount();
          }
        })
        .catch(() => {
          // ignore missing ticket detail
        });
      return;
    }
    if (st?.prefillSql || st?.kind) {
      const targetAssetId = st.assetId || assets[0]?.id || '';
      const targetAsset = assets.find((a) => a.id === targetAssetId);
      const nextDb = st.prefillDatabase || resolvePreferredDatabase(targetAsset) || '';
      const nextSchema = st.prefillSchema || '';
      prefillRef.current = { database: nextDb || undefined, schema: nextSchema || undefined };
      const resolvedKind = normalizeCreateTicketKind(st.kind, st.prefillSql, targetAsset?.driverKey);
      createKindManualRef.current = false;
      setCreateKind(resolvedKind);
      setCreateAssetId(targetAssetId);
      setCreateDatabase(nextDb);
      setCreateSchema(nextSchema);
      setCreateSql(st.prefillSql || '');
      setCreateTitle(
        st.title ||
          (resolvedKind === 'data_export'
            ? '数据导出审批申请'
            : resolvedKind === 'ddl_change'
            ? 'DDL 结构变更审批'
            : '数据变更审批')
      );
      setPolicyPreview(null);
      setImpactPreview(null);
      setCreateOpen(true);
    } else if (!createAssetId && assets.length > 0) {
      setCreateAssetId(assets[0].id);
      setCreateDatabase(resolvePreferredDatabase(assets[0]) || '');
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [location.state, assets]);

  // Cascading Database & Schema options from Workbench Schema API
  useEffect(() => {
    if (!createOpen || !createAssetId) return;
    let active = true;
    const selectedAsset = assets.find((a) => a.id === createAssetId);
    const { restricted, databases: grantedDbs } = getGrantedDatabases(selectedAsset);
    const targetDb = resolvePreferredDatabase(selectedAsset, createDatabase);
    setSchemaLoading(true);
    api
      .getWorkbenchSchema(createAssetId, targetDb)
      .then((res) => {
        if (!active) return;
        const dbSet = new Set<string>(Array.isArray(res.databases) ? res.databases.filter(Boolean) : []);
        if (restricted) {
          grantedDbs.forEach((d) => dbSet.add(d));
        } else if (selectedAsset?.dbName) {
          dbSet.add(selectedAsset.dbName);
        }
        if (prefillRef.current.database) dbSet.add(prefillRef.current.database);
        const dbList = Array.from(dbSet);
        setCreateDbOptions(dbList);

        const schemaSet = new Set<string>(Array.isArray(res.schemas) ? res.schemas.filter(Boolean) : []);
        (res.tables || []).forEach((tb) => {
          if (tb.schema) schemaSet.add(tb.schema);
        });
        if (prefillRef.current.schema) schemaSet.add(prefillRef.current.schema);
        const schemaList = Array.from(schemaSet);
        setCreateSchemaOptions(schemaList);

        if (!createDatabase && dbList.length > 0) {
          setCreateDatabase(prefillRef.current.database || targetDb || dbList[0]);
        }
        setCreateSchema((prevSchema) => {
          if (prevSchema) return prevSchema;
          if (prefillRef.current.schema) return prefillRef.current.schema;
          return schemaList[0] || '';
        });
        prefillRef.current = {};
      })
      .catch(() => {
        if (!active) return;
        setCreateDbOptions(
          restricted && grantedDbs.length > 0
            ? grantedDbs
            : selectedAsset?.dbName
            ? [selectedAsset.dbName]
            : []
        );
        setCreateSchemaOptions([]);
      })
      .finally(() => {
        if (active) setSchemaLoading(false);
      });
    return () => {
      active = false;
    };
  }, [createOpen, createAssetId, createDatabase, assets]);

  const dbSelectOptions = useMemo(() => {
    const set = new Set(createDbOptions);
    if (createDatabase) set.add(createDatabase);
    if (dbSearch.trim() && !set.has(dbSearch.trim())) set.add(dbSearch.trim());
    return Array.from(set).map((d) => ({ value: d, label: d }));
  }, [createDbOptions, createDatabase, dbSearch]);

  const schemaSelectOptions = useMemo(() => {
    const set = new Set(createSchemaOptions);
    if (createSchema) set.add(createSchema);
    if (schemaSearch.trim() && !set.has(schemaSearch.trim())) set.add(schemaSearch.trim());
    return Array.from(set).map((s) => ({ value: s, label: s }));
  }, [createSchemaOptions, createSchema, schemaSearch]);

  const runPreSubmitPolicy = async () => {
    if (!createAssetId || !createSql.trim()) {
      message.warning('请先选择资产并输入 SQL');
      return;
    }
    const targetAssetObj = assetMap.get(createAssetId);
    setPrechecking(true);
    try {
      const [polResult, impResult] = await Promise.allSettled([
        api.checkSqlPolicy(createAssetId, {
          database: createDatabase || undefined,
          schema: createSchema || undefined,
          sql: createSql
        }),
        api.previewTicketImpact({
          assetId: createAssetId,
          database: createDatabase || undefined,
          schema: createSchema || undefined,
          sql: createSql
        })
      ]);
      if (polResult.status === 'rejected') {
        setPolicyPreview(null);
        setImpactPreview(null);
        setObjectDiffsPreview(null);
        showErrorModal({
          key: 'ticket-policy-precheck',
          title: '工单 SQL 策略预检失败',
          error: polResult.reason,
          asset: targetAssetObj
        });
        return;
      }
      setPolicyPreview(polResult.value);

      if (impResult.status === 'rejected') {
        setImpactPreview(null);
        setObjectDiffsPreview(null);
        showErrorModal({
          key: 'ticket-impact-precheck',
          title: '拉取目标库对象原定义或影响面预估失败',
          error: impResult.reason,
          asset: targetAssetObj
        });
        return;
      }
      const impactRes = impResult.value;
      setImpactPreview(impactRes);
      setObjectDiffsPreview('objectDiffs' in impactRes && Array.isArray(impactRes.objectDiffs) ? impactRes.objectDiffs : null);
    } finally {
      setPrechecking(false);
    }
  };

  const handleCreateSubmit = async () => {
    if (createKind === 'perm_grant') {
      if (!createScopeDesc.trim() || !createReason.trim()) {
        message.warning('请用文字说明申请访问的数据库 / Schema 范围以及业务用途');
        return;
      }
      setPrechecking(true);
      try {
        const created = await api.createAccessRequest({
          requestedScope: createScopeDesc.trim(),
          accessMode: createPermMode,
          expireHours: createExpireHours,
          reason: createReason.trim()
        });
        message.success(`库权限申请 ${created.requestNo} 已提交，请等待管理员审批分配`);
        setCreateOpen(false);
        setCreateScopeDesc('');
        setCreateReason('');
        await loadMyAccessRequests();
      } catch (err) {
        showErrorModal({ key: 'ticket-access-request', title: '提交库权限申请失败', error: err });
      } finally {
        setPrechecking(false);
      }
      return;
    }

    if (!createTitle.trim() || !createAssetId) {
      message.warning('请填写工单标题与目标资产');
      return;
    }
    let finalPolicy = policyPreview;
    let finalImpact = impactPreview;
    const targetAssetObj = assetMap.get(createAssetId);
    const isSqlCreateAsset = resolveEngineProfile(targetAssetObj).supportsSqlTools;
    if (isSqlCreateAsset && (!finalPolicy || !finalImpact)) {
      setPrechecking(true);
      try {
        const [polResult, impResult] = await Promise.allSettled([
          api.checkSqlPolicy(createAssetId, {
            database: createDatabase || undefined,
            schema: createSchema || undefined,
            sql: createSql
          }),
          api.previewTicketImpact({
            assetId: createAssetId,
            database: createDatabase || undefined,
            schema: createSchema || undefined,
            sql: createSql
          })
        ]);
        if (polResult.status === 'rejected') {
          setPolicyPreview(null);
          setImpactPreview(null);
          setObjectDiffsPreview(null);
          showErrorModal({
            key: 'ticket-policy-precheck',
            title: '工单 SQL 策略预检失败',
            error: polResult.reason,
            asset: targetAssetObj
          });
          return;
        }
        const autoPolicy = polResult.value;
        finalPolicy = autoPolicy;
        setPolicyPreview(autoPolicy);

        if (impResult.status === 'rejected') {
          setImpactPreview(null);
          setObjectDiffsPreview(null);
          showErrorModal({
            key: 'ticket-impact-precheck',
            title: '拉取目标库对象原定义或影响面预估失败',
            error: impResult.reason,
            asset: targetAssetObj
          });
          return;
        }
        const autoImpact = impResult.value;
        finalImpact = autoImpact;
        setImpactPreview(autoImpact);
        setObjectDiffsPreview(autoImpact.objectDiffs ?? null);
        if (!autoPolicy.allowed) {
          showErrorModal({
            key: 'ticket-policy-block',
            title: 'SQL 策略预检阻断',
            error:
              [autoPolicy.summary || '', ...(autoPolicy.violations || []).map((v) => v.reason)]
                .filter(Boolean)
                .join('\n') || 'SQL 策略预检阻断，请先修正高危语句后再提交',
            asset: targetAssetObj
          });
          return;
        }
      } finally {
        setPrechecking(false);
      }
    }
    const payload = {
      database: createDatabase || undefined,
      schema: createSchema || undefined,
      sql: createSql,
      exportFormat: createKind === 'data_export' ? ('csv' as const) : undefined,
      exportRowCap: createKind === 'data_export' ? createExportCap : undefined,
      reason: createReason,
      impact: finalImpact || undefined
    };
    setPrechecking(true);
    try {
      const created = await api.createTicket({
        ticketKind: createKind,
        assetId: createAssetId,
        title: createTitle.trim(),
        schema: createSchema || undefined,
        payload,
        payloadJson: payload,
        rollbackSql: finalPolicy?.rollbackPlan?.rollbackSql
      });
      message.success(`工单 ${created.ticketNo} 已提交并锁定当前审批流快照`);
      setCreateOpen(false);
      setPolicyPreview(null);
      setImpactPreview(null);
      setObjectDiffsPreview(null);
      await loadTickets();
      void refreshPendingApprovalCount();
      setDetailTicket(created);
    } catch (err) {
      showErrorModal({
        key: 'ticket-create-err',
        title: '提交变更工单失败',
        error: err,
        asset: targetAssetObj
      });
    } finally {
      setPrechecking(false);
    }
  };

  const handleRefreshImpact = async (targetTicket?: TicketItem) => {
    const target = targetTicket || detailTicket;
    if (!target) return;
    setRefreshingImpact(true);
    try {
      const res = await api.refreshTicketImpact(target.id);
      const updatedTicket: TicketItem = res.ticket
        ? {
            ...target,
            ...res.ticket,
            workflowGraph: res.ticket.workflowGraph ?? target.workflowGraph,
            approvals:
              res.ticket.approvals && res.ticket.approvals.length > 0
                ? res.ticket.approvals
                : target.approvals,
            applicantName: res.ticket.applicantName || target.applicantName,
            assetName: res.ticket.assetName || target.assetName,
            driverKey: res.ticket.driverKey || target.driverKey
          }
        : (() => {
            const nextPayload = { ...(target.payload ?? target.payloadJson), impact: res.impact };
            return {
              ...target,
              payload: nextPayload,
              payloadJson: nextPayload
            };
          })();
      setDetailTicket(updatedTicket);
      setTickets((prev) => prev.map((x) => (x.id === updatedTicket.id ? { ...x, ...updatedTicket } : x)));
      message.success('已实时重算影响面与关联表依赖');
    } catch (err) {
      showErrorModal({ key: 'ticket-impact-refresh', title: '实时重算影响面失败', error: err });
    } finally {
      setRefreshingImpact(false);
    }
  };

  const handleApprove = async (
    decision: 'approve' | 'reject',
    targetTicketId?: string,
    customRemark?: string
  ) => {
    const id = targetTicketId || detailTicket?.id;
    if (!id) return;
    const remark =
      customRemark !== undefined
        ? customRemark
        : targetTicketId
        ? decision === 'approve'
          ? '同意执行'
          : ''
        : approveRemark.trim();
    try {
      const updated = await api.approveTicket(id, {
        decision,
        remark
      });
      if (detailTicket && detailTicket.id === id) {
        setDetailTicket(updated);
      }
      setApproveRemark('');
      message.success(decision === 'approve' ? '已审批通过' : '已驳回工单');
      await loadTickets();
      void refreshPendingApprovalCount();
      void refreshNotifications();
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_required') {
        setMfaModalState({
          open: true,
          opLabel: decision === 'approve' ? '生产变更工单审批通过' : '敏感工单审批',
          retryAction: () => handleApprove(decision, targetTicketId, customRemark)
        });
        return;
      }
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_enrollment_required') {
        Modal.confirm({
          title: '需先绑定 TOTP MFA 二次验证',
          content: err.message,
          okText: '前往首选项绑定 MFA',
          cancelText: '取消',
          onOk: () => navigate('/preferences')
        });
        return;
      }
      showErrorModal({
        key: `ticket-approve:${id}`,
        title: decision === 'approve' ? '审批通过失败' : '驳回工单失败',
        error: err
      });
    }
  };

  const openTicketDetailById = async (ticketId: string) => {
    try {
      const detail = await api.getTicket(ticketId);
      try {
        const sched = await api.getTicketSchedule(ticketId);
        if (sched?.scheduledMs) {
          detail.schedExecMs = sched.scheduledMs;
          detail.schedWindowLabel = sched.windowLabel;
        }
      } catch {
        // ignore if no schedule exists
      }
      setSseLogs([]);
      setDetailTicket(detail);
      void refreshPendingApprovalCount();
      void refreshNotifications();
    } catch (err) {
      showErrorModal({
        key: `ticket-detail:${ticketId}`,
        title: '加载工单详情失败',
        error: err
      });
    }
  };

  const handleResubmitRejected = (ticket: TicketItem) => {
    const p = ticket.payload ?? ticket.payloadJson;
    const latestReject = [...(ticket.approvals || [])]
      .filter((ap) => ap.decision === 'reject')
      .sort((a, b) => (b.decidedMs || 0) - (a.decidedMs || 0))[0];
    setDetailTicket(null);
    openTicketModal({
      kind: ticket.ticketKind,
      assetId: ticket.assetId,
      database: p?.database,
      schema: p?.schema,
      sql: p?.sql || '',
      title: ticket.title,
      reason: p?.reason || '',
      rollbackSql: ticket.rollbackSql,
      objectHints: p?.objectDiffs,
      parentTicketId: ticket.id,
      parentTicketNo: ticket.ticketNo,
      previousRejectionRemark: latestReject?.remark || ''
    });
  };

  const openTransferModal = async (ticket: TicketItem) => {
    setTransferTargetTicket(ticket);
    setTransferTargetUserId('');
    setTransferRemark('');
    setTransferModalOpen(true);
    setLoadingApprovers(true);
    try {
      const res = await api.listTicketApprovers(ticket.id);
      setTransferApprovers(res.items || []);
    } catch (err) {
      setTransferApprovers([]);
      showErrorModal({
        key: `ticket-approvers:${ticket.id}`,
        title: '加载可转交审批人列表失败',
        error: err
      });
    } finally {
      setLoadingApprovers(false);
    }
  };

  const handleCommentSubmit = async () => {
    if (!detailTicket || !commentText.trim()) return;
    setCommentSubmitting(true);
    try {
      const updated = await api.commentTicket(detailTicket.id, commentText.trim());
      setDetailTicket(updated);
      setCommentText('');
      message.success('评论已发布');
      await loadTickets();
      void refreshNotifications();
    } catch (err) {
      showErrorModal({
        key: `ticket-comment:${detailTicket.id}`,
        title: '发表工单评论失败',
        error: err
      });
    } finally {
      setCommentSubmitting(false);
    }
  };

  const handleDownloadLedger = async (format: 'csv' | 'json') => {
    setExportingLedger(true);
    try {
      await api.downloadTicketsLedger(format, {
        state: filterState || undefined,
        kind: filterKind || undefined,
        scope: ticketScope,
        q: filterQuery.trim() || undefined
      });
      message.success(`已导出 ${format.toUpperCase()} 工单台账`);
    } catch (err) {
      showErrorModal({
        key: 'tickets-ledger-export',
        title: '导出工单台账失败',
        error: err
      });
    } finally {
      setExportingLedger(false);
    }
  };

  const detailTicketIdRef = useRef<string | undefined>(undefined);
  detailTicketIdRef.current = detailTicket?.id;

  useEffect(() => {
    const unsubUpdated = realtimeEvents.on('ticket.updated', () => {
      void loadTickets();
    });
    const unsubExecLog = realtimeEvents.on<{
      ticketId?: string;
      event?: string;
      data?: unknown;
    }>('ticket.exec_log', (payload) => {
      if (!payload?.ticketId || payload.ticketId !== detailTicketIdRef.current) return;
      const detailText =
        typeof payload.data === 'string' ? payload.data : JSON.stringify(payload.data || {});
      setSseLogs((prev) => [...prev, `[${payload.event || 'exec'}] ${detailText}`]);
    });
    return () => {
      unsubUpdated();
      unsubExecLog();
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const handleExecute = async (targetTicket?: TicketItem, forceOnDrift = false) => {
    const target = targetTicket || detailTicket;
    if (!target) return;
    try {
      setSseLogs([`[${new Date().toLocaleTimeString()}] 开始通过 C++ Worker 独立短连接执行工单 ${target.ticketNo}`]);
      const updated = await api.executeTicket(target.id, { forceOnDrift });
      setSseLogs((prev) => [
        ...prev,
        ...(updated.execLogJson || []).map(
          (l) => `[#${(l.statementIndex ?? 0) + 1}] ${(l.status || 'DONE').toUpperCase()} (${l.elapsedMs}ms, rows=${l.affectedRows}): ${l.message || l.sqlPreview}`
        )
      ]);
      setDetailTicket(updated);
      setDriftModalOpen(false);
      setDriftTargetTicket(null);
      setDriftReport(null);
      message.success('工单执行完成');
      await loadTickets();
      void refreshPendingApprovalCount();
      void refreshNotifications();
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_required') {
        setMfaModalState({
          open: true,
          opLabel: `执行生产工单 ${target.ticketNo}`,
          retryAction: () => handleExecute(targetTicket, forceOnDrift)
        });
        return;
      }
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_enrollment_required') {
        Modal.confirm({
          title: '需先绑定 TOTP MFA 二次验证',
          content: err.message,
          okText: '前往首选项绑定 MFA',
          cancelText: '取消',
          onOk: () => navigate('/preferences')
        });
        return;
      }
      if (!forceOnDrift && err instanceof ApiError && err.status === 409 && err.code === 'object_drift_detected') {
        const fallbackDrift = (err.data?.drift as PreExecuteDriftReport | undefined) || null;
        const resolvedDrift = fallbackDrift || (await api.checkPreExecuteDrift(target.id).catch(() => null));
        if (resolvedDrift) {
          setDriftTargetTicket(target);
          setDriftReport(resolvedDrift);
          setDriftModalOpen(true);
          return;
        }
      }
      showErrorModal({
        key: `ticket-exec:${target.id}`,
        title: `执行工单 ${target.ticketNo} 失败`,
        error: err
      });
    }
  };

  const handleBatchApprove = async (decision: 'approve' | 'reject') => {
    if (selectedTicketIds.length === 0) return;
    setBatchSubmitting(true);
    try {
      const res = await api.batchApproveTickets({
        ticketIds: selectedTicketIds,
        decision,
        remark: batchRemark.trim() || (decision === 'approve' ? '批量审批通过' : '批量驳回')
      });
      if (res.succeededCount > 0 && res.failedCount === 0) {
        message.success(`已批量${decision === 'approve' ? '通过' : '驳回'} ${res.succeededCount} 条工单`);
      } else {
        message.warning(
          `批量处理完成：成功 ${res.succeededCount} 条，跳过/失败 ${res.failedCount} 条${
            res.failed[0]?.error ? `（${res.failed[0].error}）` : ''
          }`
        );
      }
      setSelectedTicketIds([]);
      setBatchRemark('');
      await loadTickets();
      void refreshPendingApprovalCount();
      void refreshNotifications();
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_required') {
        setMfaModalState({
          open: true,
          opLabel: decision === 'approve' ? '批量审批通过变更工单' : '批量驳回变更工单',
          retryAction: () => handleBatchApprove(decision)
        });
        return;
      }
      showErrorModal({ key: 'ticket-batch-approve', title: '批量审批失败', error: err });
    } finally {
      setBatchSubmitting(false);
    }
  };

  const handleRunPostCheck = async (ticketId: string) => {
    setRunningPostCheck(true);
    try {
      const res = await api.runTicketPostCheck(ticketId);
      if (res.ticket) {
        setDetailTicket(res.ticket);
        setTickets((prev) => prev.map((x) => (x.id === res.ticket!.id ? { ...x, ...res.ticket! } : x)));
      } else if (detailTicket && detailTicket.id === ticketId) {
        const nextPayload = { ...(detailTicket.payload ?? detailTicket.payloadJson), postCheck: res.postCheck };
        setDetailTicket({ ...detailTicket, payload: nextPayload, payloadJson: nextPayload });
      }
      message.success(`变更验收完成：${res.postCheck.summary}`);
    } catch (err) {
      showErrorModal({ key: `ticket-post-check:${ticketId}`, title: '变更后健康验收失败', error: err });
    } finally {
      setRunningPostCheck(false);
    }
  };

  const handleCreateRollback = async (mode: 'auto' | 'exact_object' = 'auto') => {
    if (!detailTicket) return;
    try {
      const rb = await api.createRollbackTicket(detailTicket.id, mode);
      message.success(`已生成回滚工单 ${rb.ticketNo}`);
      setDetailTicket(rb);
      await loadTickets();
      void refreshPendingApprovalCount();
    } catch (err) {
      showErrorModal({ key: `ticket-rb:${detailTicket.id}`, title: '生成回滚工单失败', error: err });
    }
  };

  const runtimeStatusMap = useMemo<Record<string, RuntimeNodeStatus>>(() => {
    const nodes = Array.isArray(detailTicket?.workflowGraph?.nodes) ? detailTicket.workflowGraph.nodes : [];
    if (nodes.length === 0 || !detailTicket) return {};
    const map: Record<string, RuntimeNodeStatus> = {};
    let reachedCurrent = false;
    for (const n of nodes) {
      if (n.id === detailTicket.curNodeId) {
        reachedCurrent = true;
        if (detailTicket.ticketState === 'rejected' || detailTicket.ticketState === 'failed') {
          map[n.id] = 'rejected';
        } else if (detailTicket.ticketState === 'succeeded') {
          map[n.id] = 'completed';
        } else {
          map[n.id] = 'active';
        }
      } else if (!reachedCurrent) {
        map[n.id] = 'completed';
      } else {
        map[n.id] = 'pending';
      }
    }
    return map;
  }, [detailTicket]);

  const detailPayload = detailTicket ? detailTicket.payload ?? detailTicket.payloadJson : undefined;
  const detailAsset = detailTicket ? assetMap.get(detailTicket.assetId) : undefined;
  const detailFamily = resolveEngineFamily(detailAsset?.driverKey || detailTicket?.driverKey, detailAsset?.assetKind);
  const detailIsSql = detailFamily === 'sql';
  const detailIsJsonPayload =
    detailFamily === 'mongo' || detailFamily === 'search' || detailFamily === 'mq' || detailFamily === 'config';

  const detailApprovers = useMemo(() => {
    const list = detailTicket?.approvals || [];
    const uniqueApproveMap = new Map<string, (typeof list)[number]>();
    let latestReject: (typeof list)[number] | null = null;
    for (const ap of list) {
      if (ap.decision === 'approve') {
        const key = ap.approverId || ap.approverName || ap.id;
        uniqueApproveMap.set(key, ap);
      } else if (ap.decision === 'reject') {
        if (!latestReject || ap.decidedMs >= latestReject.decidedMs) {
          latestReject = ap;
        }
      }
    }
    return {
      approved: Array.from(uniqueApproveMap.values()),
      rejected: latestReject
    };
  }, [detailTicket?.approvals]);

  useEffect(() => {
    setDetailFormattedSql(null);
    setDetailFormattedRollbackSql(null);
  }, [detailTicket?.id]);

  const openObjectDefinitionDrawer = useCallback(
    async (
      info: SymbolInfoResponse,
      targetAssetId: string,
      targetDb?: string,
      fallbackSchema?: string,
      driverKey?: string
    ) => {
      if (!targetAssetId || !info.found) return;
      const k = (info.targetKind || info.kind || '').toLowerCase();
      const sc = info.schema || fallbackSchema || 'public';
      const objName = info.tableName || info.name;
      setObjDefState({
        open: true,
        loading: true,
        assetId: targetAssetId,
        database: targetDb,
        driverKey,
        info,
        tableDetail: null,
        objectSource: null
      });
      try {
        const isTableTarget = k === 'table';
        const nodeKind = (
          k === 'materializedview'
            ? 'materialized_view'
            : ['table', 'view', 'materialized_view', 'function', 'procedure', 'package', 'trigger', 'sequence', 'event'].includes(k)
            ? k
            : 'table'
        ) as CatalogNodeKind;

        const [td, src] = await Promise.all([
          isTableTarget
            ? api
                .getTableDetail(targetAssetId, {
                  database: targetDb,
                  schema: sc,
                  table: objName
                })
                .catch(() => null)
            : Promise.resolve(null),
          api
            .getObjectSource(targetAssetId, {
              id: `ticket-goto:${nodeKind}:${sc}.${objName}`,
              name: objName,
              kind: nodeKind,
              schema: sc,
              table: objName,
              database: targetDb
            })
            .catch(() => null)
        ]);
        setObjDefState((prev) => ({
          ...prev,
          loading: false,
          tableDetail: td,
          objectSource: src
        }));
      } catch (err) {
        setObjDefState((prev) => ({
          ...prev,
          loading: false,
          error: err instanceof Error ? err.message : '加载对象定义失败'
        }));
      }
    },
    []
  );

  const handleDetailLookupSymbol = useCallback(
    async ({ sql, cursor }: { sql: string; cursor: number }) => {
      if (!detailTicket) return null;
      return api.lookupSymbol(detailTicket.assetId, {
        driver: detailAsset?.driverKey,
        database: detailPayload?.database || detailAsset?.dbName,
        schema: detailPayload?.schema,
        sql,
        cursor
      });
    },
    [detailTicket, detailAsset, detailPayload?.database, detailPayload?.schema]
  );

  const handleDetailGotoSymbol = useCallback(
    (info: SymbolInfoResponse) => {
      if (!detailTicket) return;
      void openObjectDefinitionDrawer(
        info,
        detailTicket.assetId,
        detailPayload?.database || detailAsset?.dbName,
        detailPayload?.schema,
        detailAsset?.driverKey
      );
    },
    [detailTicket, detailAsset, detailPayload?.database, detailPayload?.schema, openObjectDefinitionDrawer]
  );

  const createAssetObj = createAssetId ? assetMap.get(createAssetId) : undefined;

  const handleCreateCompletions = useCallback(
    async ({
      sql,
      cursor,
      explicit,
      signal
    }: {
      sql: string;
      cursor: number;
      explicit: boolean;
      signal?: AbortSignal;
    }) => {
      if (!createAssetId) return null;
      return api.completeSql(
        createAssetId,
        {
          driver: createAssetObj?.driverKey,
          database: createDatabase || createAssetObj?.dbName,
          schema: createSchema || undefined,
          sql,
          cursor,
          maxItems: 128,
          automatic: !explicit
        },
        signal
      );
    },
    [createAssetId, createAssetObj?.driverKey, createAssetObj?.dbName, createDatabase, createSchema]
  );

  const handleCreateLookupSymbol = useCallback(
    async ({ sql, cursor }: { sql: string; cursor: number }) => {
      if (!createAssetId) return null;
      return api.lookupSymbol(createAssetId, {
        driver: createAssetObj?.driverKey,
        database: createDatabase || createAssetObj?.dbName,
        schema: createSchema || undefined,
        sql,
        cursor
      });
    },
    [createAssetId, createAssetObj?.driverKey, createAssetObj?.dbName, createDatabase, createSchema]
  );

  const handleCreateGotoSymbol = useCallback(
    (info: SymbolInfoResponse) => {
      if (!createAssetId) return;
      void openObjectDefinitionDrawer(
        info,
        createAssetId,
        createDatabase || createAssetObj?.dbName,
        createSchema || undefined,
        createAssetObj?.driverKey
      );
    },
    [createAssetId, createAssetObj?.dbName, createAssetObj?.driverKey, createDatabase, createSchema, openObjectDefinitionDrawer]
  );

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
          <Space wrap>
            <Typography.Title level={5} style={{ margin: 0 }}>
              {t('tickets.title')}
            </Typography.Title>
            {activeView === 'tickets' && (
              <>
                <Select
                  allowClear
                  placeholder="工单状态"
                  style={{ width: 130 }}
                  value={filterState || undefined}
                  onChange={(v) => setFilterState(v || '')}
                  options={[
                    { value: 'pending', label: t('tickets.state.pending') },
                    { value: 'approved', label: t('tickets.state.approved') },
                    { value: 'succeeded', label: t('tickets.state.succeeded') },
                    { value: 'rejected', label: t('tickets.state.rejected') },
                    { value: 'cancelled', label: t('tickets.state.cancelled') }
                  ]}
                />
                <Select
                  allowClear
                  placeholder="工单类型"
                  style={{ width: 155 }}
                  value={filterKind || undefined}
                  onChange={(v) => setFilterKind(v || '')}
                  options={[
                    { value: 'ddl_change', label: t('tickets.kind.ddl_change') },
                    { value: 'dml_change', label: t('tickets.kind.dml_change') },
                    { value: 'data_export', label: t('tickets.kind.data_export') },
                    { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
                  ]}
                />
                <Input
                  allowClear
                  prefix={<SearchOutlined />}
                  placeholder="搜索工单编号、标题或申请人"
                  value={filterQuery}
                  onChange={(e) => setFilterQuery(e.target.value)}
                  onPressEnter={() => void loadTickets()}
                  style={{ width: 220 }}
                />
                <Button onClick={() => void loadTickets()}>
                  {t('common.search')}
                </Button>
                <Segmented
                  size="small"
                  value={ticketScope}
                  onChange={(v) => setTicketScope(v as 'all' | 'mine' | 'pending_me')}
                  options={[
                    { value: 'all', label: '全部可见工单' },
                    {
                      value: 'mine',
                      label: (
                        <Space size={4} align="center">
                          <span>我发起的</span>
                          {unreadRejectedTicketCount > 0 && (
                            <Badge
                              count={unreadRejectedTicketCount}
                              size="small"
                              overflowCount={99}
                              color={themeSpec.colors.danger}
                              style={{ backgroundColor: themeSpec.colors.danger }}
                            />
                          )}
                        </Space>
                      )
                    },
                    {
                      value: 'pending_me',
                      label: (
                        <Space size={4} align="center">
                          <span>待我审批</span>
                          {pendingApprovalCount > 0 && (
                            <Badge
                              count={pendingApprovalCount}
                              size="small"
                              overflowCount={99}
                              color={themeSpec.colors.danger}
                              style={{ backgroundColor: themeSpec.colors.danger }}
                            />
                          )}
                        </Space>
                      )
                    }
                  ]}
                />
              </>
            )}
          </Space>

          <Space size={8}>
            {activeView === 'tickets' && (
              <Dropdown
                menu={{
                  items: [
                    {
                      key: 'csv',
                      icon: <DownloadOutlined />,
                      label: '导出 CSV 台账',
                      onClick: () => void handleDownloadLedger('csv')
                    },
                    {
                      key: 'json',
                      icon: <DownloadOutlined />,
                      label: '导出 JSON 台账',
                      onClick: () => void handleDownloadLedger('json')
                    }
                  ]
                }}
              >
                <Button icon={<DownloadOutlined />} loading={exportingLedger}>
                  导出台账
                </Button>
              </Dropdown>
            )}
            {activeView === 'tickets' && (
              <Button icon={<SwapOutlined />} onClick={() => setGovModalOpen(true)}>
                代理与 SLA
              </Button>
            )}
            <Button icon={<SafetyCertificateOutlined />} onClick={() => setAccessRequestModalOpen(true)}>
              申请库权限
            </Button>
            <Button
              type="primary"
              icon={<PlusOutlined />}
              onClick={() => {
                createKindManualRef.current = false;
                setCreateOpen(true);
              }}
            >
              {t('tickets.create')}
            </Button>
          </Space>
        </div>
        <Tabs
          size="small"
          style={{ marginTop: 8, marginBottom: -8 }}
          activeKey={activeView}
          onChange={(k) => setActiveView(k as 'tickets' | 'releases')}
          items={[
            { key: 'tickets', label: '工单审批列表' },
            { key: 'releases', label: '多环境发布单' }
          ]}
        />
      </Card>

      {activeView === 'releases' ? (
        <ReleasePipelinePanel
          onOpenTicket={async (ticketId) => {
            setActiveView('tickets');
            try {
              const tkt = await api.getTicket(ticketId);
              setSseLogs([]);
              setDetailTicket(tkt);
              if (tkt.ticketState === 'rejected' || unreadRejectedSet.has(ticketId)) {
                void refreshPendingApprovalCount();
              }
            } catch (err) {
              showErrorModal({ key: 'open-release-ticket', title: '加载关联工单失败', error: err });
            }
          }}
        />
      ) : (
        <>
      {unreadRejectedTicketCount > 0 && (
        <Alert
          type="error"
          showIcon
          message={`您有 ${unreadRejectedTicketCount} 条发起的工单审批被驳回`}
          description="请查看审批意见并调整后重新提交，打开被驳回工单详情或点击右侧按钮即可清除未读提示。"
          action={
            <Space size={6}>
              <Button
                size="small"
                danger
                onClick={() => {
                  setTicketScope('mine');
                  setFilterState('rejected');
                }}
              >
                查看被驳回工单
              </Button>
              <Button size="small" onClick={() => void ackRejectedTickets({ all: true })}>
                全部标为已读
              </Button>
            </Space>
          }
        />
      )}

      {myAccessRequests.length > 0 && (
        <Card
          size="small"
          title={`我的库权限申请（${myAccessRequests.length}）`}
          extra={
            <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadMyAccessRequests()}>
              刷新
            </Button>
          }
        >
          <Table<DBAccessRequest>
            rowKey="id"
            size="small"
            pagination={{ pageSize: 5 }}
            scroll={{ x: 'max-content' }}
            dataSource={myAccessRequests}
            columns={[
              { title: '申请单号', dataIndex: 'requestNo', width: 155, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '申请库 / Schema 说明', dataIndex: 'requestedScope', width: 260, ellipsis: true },
              {
                title: '权限',
                dataIndex: 'accessMode',
                width: 115,
                render: (m: string) =>
                  m === 'ddl' ? (
                    <Tag color="purple">结构变更 DDL</Tag>
                  ) : m === 'write' ? (
                    <Tag color="orange">读写</Tag>
                  ) : (
                    <Tag color="green">只读</Tag>
                  )
              },
              {
                title: '状态',
                dataIndex: 'reqState',
                width: 95,
                render: (st: string) => {
                  if (st === 'pending') return <Tag color="processing">待审批</Tag>;
                  if (st === 'approved') return <Tag color="success">已批准</Tag>;
                  if (st === 'rejected') return <Tag color="error">已驳回</Tag>;
                  return <Tag>已撤回</Tag>;
                }
              },
              {
                title: '管理员审批分配结果',
                render: (_, r) => {
                  if (r.reqState === 'approved' && Array.isArray(r.granted) && r.granted.length > 0) {
                    return (
                      <Space wrap size={4}>
                        {r.granted.map((g) => (
                          <Tag key={g.id} color="blue" style={{ margin: 0 }}>
                            {g.assetName || g.assetId}: {g.databaseName}.{g.schemaName}
                          </Tag>
                        ))}
                      </Space>
                    );
                  }
                  return r.reviewRemark || <Typography.Text type="secondary">-</Typography.Text>;
                }
              },
              {
                title: '操作',
                width: 90,
                render: (_, r) =>
                  r.reqState === 'pending' ? (
                    <Popconfirm
                      title="确认撤回该条库权限申请？"
                      onConfirm={async () => {
                        await api.cancelAccessRequest(r.id);
                        message.success('已撤回申请');
                        await loadMyAccessRequests();
                      }}
                    >
                      <Button size="small">撤回</Button>
                    </Popconfirm>
                  ) : (
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      —
                    </Typography.Text>
                  )
              }
            ]}
          />
        </Card>
      )}

      <Card size="small">
        {canApprove && selectedTicketIds.length > 0 && (
          <Alert
            type="info"
            showIcon
            style={{ marginBottom: 10 }}
            message={`已勾选 ${selectedTicketIds.length} 条工单，可执行批量审批`}
            description={
              <Space wrap style={{ marginTop: 6 }}>
                <Input
                  size="small"
                  style={{ width: 280 }}
                  placeholder="可选：统一审批/驳回处理意见"
                  value={batchRemark}
                  onChange={(e) => setBatchRemark(e.target.value)}
                />
                {govPolicy.quickRejectReasons.slice(0, 3).map((tag) => (
                  <Tag
                    key={tag}
                    style={{ cursor: 'pointer', margin: 0 }}
                    onClick={() => setBatchRemark(tag)}
                  >
                    {tag}
                  </Tag>
                ))}
                <Button
                  size="small"
                  type="primary"
                  icon={<CheckOutlined />}
                  loading={batchSubmitting}
                  onClick={() => void handleBatchApprove('approve')}
                >
                  批量通过
                </Button>
                <Button
                  size="small"
                  danger
                  icon={<CloseOutlined />}
                  loading={batchSubmitting}
                  onClick={() => void handleBatchApprove('reject')}
                >
                  批量驳回
                </Button>
                <Button size="small" onClick={() => setSelectedTicketIds([])}>
                  清空勾选
                </Button>
              </Space>
            }
          />
        )}
        <Table
          rowKey="id"
          loading={loading}
          dataSource={tickets}
          size="middle"
          rowSelection={
            canApprove
              ? {
                  selectedRowKeys: selectedTicketIds,
                  onChange: (keys) => setSelectedTicketIds(keys.map(String)),
                  getCheckboxProps: (rec: TicketItem) => ({
                    disabled: rec.ticketState !== 'pending' || isSelfApprovalForbidden(rec)
                  })
                }
              : undefined
          }
          columns={[
            { title: '工单编号', dataIndex: 'ticketNo', width: 165, render: (v: string) => <span className="qs-mono">{v}</span> },
            { title: '标题', dataIndex: 'title', ellipsis: true },
            {
              title: '类型',
              dataIndex: 'ticketKind',
              width: 130,
              render: (k: TicketKind) => (
                <Tag color={getTicketKindColor(k)}>{t(`tickets.kind.${k}` as never)}</Tag>
              )
            },
            {
              title: '环境 / 资产',
              width: 220,
              render: (_, r) => {
                const assetObj = assetMap.get(r.assetId);
                return (
                  <Space size={6}>
                    <EnvBadge env={r.envTier} />
                    <DbDriverIcon driverKey={assetObj?.driverKey || r.driverKey} assetKind={assetObj?.assetKind} size={14} />
                    <span>{r.assetName || assetObj?.assetName || r.assetId}</span>
                  </Space>
                );
              }
            },
            {
              title: '数据库 / Schema',
              width: 165,
              render: (_, r) => {
                const p = r.payload ?? r.payloadJson;
                if (!p?.database && !p?.schema) {
                  return <Typography.Text type="secondary">-</Typography.Text>;
                }
                return (
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {p.database || '-'}
                    {p.schema ? `.${p.schema}` : ''}
                  </span>
                );
              }
            },
            {
              title: '预计影响行数',
              width: 130,
              render: (_, r) => {
                const impact = (r.payload ?? r.payloadJson)?.impact;
                if (!impact) {
                  return <Typography.Text type="secondary">-</Typography.Text>;
                }
                return (
                  <Tag color={impact.hasMissingWhere ? 'red' : impact.totalAffectedRows > 1000 ? 'orange' : 'blue'}>
                    {impact.exactCount ? `${impact.totalAffectedRows} 行` : `~${impact.totalAffectedRows} 行`}
                  </Tag>
                );
              }
            },
            {
              title: '风险',
              dataIndex: 'riskLevel',
              width: 85,
              render: (lv: string) => (
                <Tag color={lv === 'high' ? 'red' : lv === 'medium' ? 'orange' : 'green'}>
                  {lv.toUpperCase()}
                </Tag>
              )
            },
            {
              title: '状态',
              dataIndex: 'ticketState',
              width: 170,
              render: (st: TicketState, r) => (
                <Space direction="vertical" size={2}>
                  <Space size={4} wrap>
                    <Tag color={STATE_COLOR[st] || 'default'} style={{ margin: 0 }}>
                      {t(`tickets.state.${st}` as never)}
                    </Tag>
                    {st === 'rejected' && unreadRejectedSet.has(r.id) && (
                      <Badge
                        count="未读"
                        size="small"
                        color={themeSpec.colors.danger}
                        style={{ backgroundColor: themeSpec.colors.danger }}
                      />
                    )}
                  </Space>
                  {(r.schedExecMs ?? 0) > 0 ? (
                    <Tag color="purple" style={{ margin: 0, fontSize: 11 }}>
                      预约 {new Date(r.schedExecMs || 0).toLocaleString()}
                    </Tag>
                  ) : null}
                </Space>
              )
            },
            {
              title: '申请人',
              dataIndex: 'applicantName',
              width: 120,
              render: (v: string, r) => <span>{v || r.applicantId || '-'}</span>
            },
            {
              title: '申请时间',
              dataIndex: 'createdMs',
              width: 165,
              render: (ms: number) => (
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                  {ms && ms > 0 ? new Date(ms).toLocaleString() : '-'}
                </Typography.Text>
              )
            },
            {
              title: t('common.actions'),
              width: 250,
              render: (_, record) => (
                <Space size={4} wrap>
                  <Button
                    size="small"
                    icon={<EyeOutlined />}
                    onClick={async () => {
                      try {
                        const detail = await api.getTicket(record.id);
                        try {
                          const sched = await api.getTicketSchedule(record.id);
                          if (sched?.scheduledMs) {
                            detail.schedExecMs = sched.scheduledMs;
                            detail.schedWindowLabel = sched.windowLabel;
                          }
                        } catch {
                          // ignore if no schedule exists
                        }
                        setSseLogs([]);
                        setDetailTicket(detail);
                        if (detail.ticketState === 'rejected' || unreadRejectedSet.has(record.id)) {
                          void refreshPendingApprovalCount();
                        }
                      } catch (err) {
                        showErrorModal({
                          key: `ticket-detail:${record.id}`,
                          title: '加载工单详情失败',
                          error: err
                        });
                      }
                    }}
                  >
                    详情
                  </Button>
                  {record.ticketState === 'pending' && canApprove && (() => {
                    const sodBlocked = isSelfApprovalForbidden(record);
                    return (
                      <>
                        {sodBlocked ? (
                          <Tooltip title="当前环境启用禁止自审 (SoD)，申请人不能审批自己发起的工单">
                            <Button size="small" type="primary" icon={<CheckOutlined />} disabled>
                              批准
                            </Button>
                          </Tooltip>
                        ) : (
                          <Popconfirm
                            title={`确认审批通过工单 ${record.ticketNo}？`}
                            onConfirm={() => void handleApprove('approve', record.id)}
                          >
                            <Button size="small" type="primary" icon={<CheckOutlined />}>
                              批准
                            </Button>
                          </Popconfirm>
                        )}
                        <Tooltip title={sodBlocked ? '当前环境启用禁止自审 (SoD)' : undefined}>
                          <Button
                            size="small"
                            danger
                            icon={<CloseOutlined />}
                            disabled={sodBlocked}
                            onClick={() => {
                              setRejectTargetTicket(record);
                              setRejectRemark('');
                              setRejectModalOpen(true);
                            }}
                          >
                            驳回
                          </Button>
                        </Tooltip>
                      </>
                    );
                  })()}
                  {record.ticketState === 'rejected' &&
                    (record.applicantId === user?.id || canApprove) &&
                    record.ticketKind !== 'perm_grant' && (
                      <Button
                        size="small"
                        icon={<ReloadOutlined />}
                        onClick={() => handleResubmitRejected(record)}
                      >
                        修改重提
                      </Button>
                    )}
                  {canCancelTicket(record) && (
                    <Button
                      size="small"
                      icon={<StopOutlined />}
                      onClick={() => {
                        setCancelTargetTicket(record);
                        setCancelRemark('');
                        setCancelModalOpen(true);
                      }}
                    >
                      撤回
                    </Button>
                  )}
                  {record.ticketState === 'approved' && canExecute && (
                    <>
                      <Button
                        size="small"
                        type="primary"
                        icon={<PlayCircleOutlined />}
                        onClick={() => void handleExecute(record)}
                      >
                        执行
                      </Button>
                      <Button
                        size="small"
                        icon={<CalendarOutlined />}
                        onClick={() => openScheduleModal(record)}
                      >
                        预约窗口
                      </Button>
                    </>
                  )}
                </Space>
              )
            }
          ]}
        />
      </Card>
        </>
      )}

      {/* Ticket Detail Drawer */}
      <Drawer
        title={detailTicket ? `${detailTicket.ticketNo} · ${detailTicket.title}` : ''}
        width={960}
        open={Boolean(detailTicket)}
        onClose={() => setDetailTicket(null)}
      >
        {detailTicket && (
          <Space direction="vertical" style={{ width: '100%' }} size={16}>
            <Descriptions bordered size="small" column={3}>
              <Descriptions.Item label="类型">
                <Tag color={getTicketKindColor(detailTicket.ticketKind)}>
                  {t(`tickets.kind.${detailTicket.ticketKind}` as never)}
                </Tag>
              </Descriptions.Item>
              <Descriptions.Item label="环境">
                <EnvBadge env={detailTicket.envTier} />
              </Descriptions.Item>
              <Descriptions.Item label="状态">
                <Tag color={STATE_COLOR[detailTicket.ticketState]}>
                  {t(`tickets.state.${detailTicket.ticketState}` as never)}
                </Tag>
              </Descriptions.Item>
              <Descriptions.Item label="目标资产">
                <Space size={6}>
                  <DbDriverIcon driverKey={detailAsset?.driverKey || detailTicket.driverKey} assetKind={detailAsset?.assetKind} size={14} />
                  <span>{detailTicket.assetName || detailAsset?.assetName || detailTicket.assetId}</span>
                </Space>
              </Descriptions.Item>
              <Descriptions.Item label="目标数据库">
                <span className="qs-mono">{detailPayload?.database || '-'}</span>
              </Descriptions.Item>
              <Descriptions.Item label="目标 Schema">
                <span className="qs-mono">{detailPayload?.schema || '-'}</span>
              </Descriptions.Item>
              <Descriptions.Item label="申请人">
                {detailTicket.applicantName || detailTicket.applicantId || '-'}
              </Descriptions.Item>
              <Descriptions.Item label="申请时间">
                {detailTicket.createdMs && detailTicket.createdMs > 0
                  ? new Date(detailTicket.createdMs).toLocaleString()
                  : '-'}
              </Descriptions.Item>
              <Descriptions.Item label={detailTicket.ticketState === 'rejected' ? '驳回人' : '批准人'}>
                {detailApprovers.approved.length === 0 && !detailApprovers.rejected ? (
                  <Typography.Text type="secondary">待审批</Typography.Text>
                ) : (
                  <Space size={4} wrap>
                    {detailApprovers.approved.map((ap) => (
                      <Tag key={ap.id} color="success" style={{ margin: 0 }}>
                        {ap.approverName || ap.approverId}（{new Date(ap.decidedMs).toLocaleString()}）
                      </Tag>
                    ))}
                    {detailApprovers.rejected && (
                      <Tag color="error" style={{ margin: 0 }}>
                        {detailApprovers.rejected.approverName || detailApprovers.rejected.approverId}（驳回{' '}
                        {new Date(detailApprovers.rejected.decidedMs).toLocaleString()}）
                      </Tag>
                    )}
                  </Space>
                )}
              </Descriptions.Item>
              <Descriptions.Item label="绑定快照版本">
                <span className="qs-mono">{detailTicket.workflowVerId}</span>
              </Descriptions.Item>
              {detailPayload?.parentTicketId && (
                <Descriptions.Item label="修订来源" span={3}>
                  <Space size={8}>
                    <Button
                      type="link"
                      size="small"
                      style={{ padding: 0, height: 'auto' }}
                      onClick={() => void openTicketDetailById(detailPayload.parentTicketId!)}
                    >
                      修订自 #{detailPayload.parentTicketNo || detailPayload.parentTicketId}
                    </Button>
                    {(detailPayload.revisionNo ?? 0) > 1 && (
                      <Tag color="blue" style={{ margin: 0 }}>
                        第 {detailPayload.revisionNo} 版
                      </Tag>
                    )}
                  </Space>
                </Descriptions.Item>
              )}
              {(detailTicket.schedExecMs ?? 0) > 0 ? (
                <Descriptions.Item label="预约执行窗口" span={3}>
                  <Space size={8}>
                    <Tag color="purple" icon={<CalendarOutlined />} style={{ margin: 0 }}>
                      {new Date(detailTicket.schedExecMs || 0).toLocaleString()}
                    </Tag>
                    {detailTicket.schedWindowLabel && (
                      <Typography.Text type="secondary">{detailTicket.schedWindowLabel}</Typography.Text>
                    )}
                  </Space>
                </Descriptions.Item>
              ) : null}
            </Descriptions>

            {detailTicket.ticketState === 'rejected' && detailApprovers.rejected?.remark && (
              <Alert
                type="error"
                showIcon
                message={`驳回处理意见（${detailApprovers.rejected.approverName || detailApprovers.rejected.approverId}）`}
                description={detailApprovers.rejected.remark}
              />
            )}

            {detailTicket.ticketKind !== 'perm_grant' && detailIsSql && (
              <TicketImpactCard
                impact={detailPayload?.impact}
                refreshing={refreshingImpact}
                onRefresh={() => void handleRefreshImpact()}
              />
            )}

            {detailTicket.ticketKind !== 'perm_grant' && detailPayload?.objectDiffs && detailPayload.objectDiffs.length > 0 && (
              <TicketObjectDiffCard objectDiffs={detailPayload.objectDiffs} />
            )}

            {detailTicket.ticketKind !== 'perm_grant' && detailIsSql && (
              <TicketAiPrecheckCard ticketId={detailTicket.id} />
            )}

            {(detailPayload?.postCheck || ((detailTicket.ticketState === 'succeeded' || detailTicket.ticketState === 'failed') && canExecute)) && (
              <Card
                size="small"
                title="变更后自动验收"
                extra={
                  canExecute && (detailTicket.ticketState === 'succeeded' || detailTicket.ticketState === 'failed') ? (
                    <Button
                      size="small"
                      icon={<ReloadOutlined spin={runningPostCheck} />}
                      loading={runningPostCheck}
                      onClick={() => void handleRunPostCheck(detailTicket.id)}
                    >
                      重新验收
                    </Button>
                  ) : null
                }
              >
                {detailPayload?.postCheck ? (
                  <Space direction="vertical" size={8} style={{ width: '100%' }}>
                    <Space size={8} wrap>
                      <Tag
                        color={
                          detailPayload.postCheck.status === 'passed'
                            ? 'green'
                            : detailPayload.postCheck.status === 'warning'
                            ? 'orange'
                            : 'red'
                        }
                      >
                        {detailPayload.postCheck.status === 'passed'
                          ? '验收通过'
                          : detailPayload.postCheck.status === 'warning'
                          ? '存在告警'
                          : '验收失败'}
                      </Tag>
                      <Typography.Text>{detailPayload.postCheck.summary}</Typography.Text>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        {new Date(detailPayload.postCheck.checkedAtMs).toLocaleString()}
                      </Typography.Text>
                    </Space>
                    {detailPayload.postCheck.items?.map((item, idx) => (
                      <div
                        key={`${item.target}-${idx}`}
                        style={{
                          padding: '6px 8px',
                          borderRadius: 6,
                          background: themeSpec.colors.bgSubtle,
                          border: `1px solid ${themeSpec.colors.borderSubtle}`,
                          display: 'flex',
                          justifyContent: 'space-between',
                          gap: 8,
                          flexWrap: 'wrap'
                        }}
                      >
                        <Space size={6}>
                          <Tag color={item.status === 'passed' ? 'green' : item.status === 'warning' ? 'orange' : 'red'}>
                            {item.checkType}
                          </Tag>
                          <span className="qs-mono">{item.target}</span>
                        </Space>
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          {item.summary}
                        </Typography.Text>
                      </div>
                    ))}
                  </Space>
                ) : (
                  <Typography.Text type="secondary">尚无验收记录，点击右上角立即执行对象与行数健康巡检。</Typography.Text>
                )}
              </Card>
            )}

            {/* Read-Only Runtime Flow Graph */}
            {detailTicket.workflowGraph && (
              <div>
                <Typography.Text strong>审批流运行态视图（不可变快照）</Typography.Text>
                <div style={{ height: 260, marginTop: 8 }}>
                  <WorkflowGraphCanvas
                    nodes={detailTicket.workflowGraph.nodes}
                    edges={detailTicket.workflowGraph.edges}
                    readOnly
                    runtimeStatusMap={runtimeStatusMap}
                  />
                </div>
              </div>
            )}

            {detailPayload?.sql && (
              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8, flexWrap: 'wrap' }}>
                  <Space size={8}>
                    <Typography.Text strong>{detailIsSql ? '工单 SQL 内容' : '工单变更指令 / 载荷'}</Typography.Text>
                    {detailIsSql && (
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        悬停查看对象 · ⌘/Ctrl+单击查看定义
                      </Typography.Text>
                    )}
                  </Space>
                  <Space size={6}>
                    <Button
                      size="small"
                      icon={<CopyOutlined />}
                      onClick={() => void copySqlText(detailFormattedSql ?? detailPayload.sql ?? '', detailIsSql ? '工单 SQL' : '工单内容')}
                    >
                      复制内容
                    </Button>
                    {(detailIsSql || detailIsJsonPayload) && (
                      <Button
                        size="small"
                        icon={<FormatPainterOutlined />}
                        loading={detailFormatting}
                        onClick={async () => {
                          if (detailFormattedSql !== null) {
                            setDetailFormattedSql(null);
                            return;
                          }
                          if (detailIsJsonPayload) {
                            try {
                              setDetailFormattedSql(JSON.stringify(JSON.parse(detailPayload.sql || ''), null, 2));
                            } catch {
                              message.info('当前载荷非标准 JSON 格式');
                            }
                            return;
                          }
                          setDetailFormatting(true);
                          try {
                            const formatted = await formatTicketSql(
                              detailTicket.assetId,
                              detailAsset?.driverKey,
                              detailPayload.sql || ''
                            );
                            setDetailFormattedSql(formatted);
                          } finally {
                            setDetailFormatting(false);
                          }
                        }}
                      >
                        {detailFormattedSql !== null ? '查看原始' : '格式化查看'}
                      </Button>
                    )}
                  </Space>
                </div>
                <div style={{ height: 180, marginTop: 6 }}>
                  <CodeMirrorEditor
                    value={detailFormattedSql ?? detailPayload.sql}
                    language={detailIsJsonPayload ? 'json' : detailIsSql ? 'sql' : 'text'}
                    dialect={detailAsset?.driverKey}
                    onLookupSymbol={detailIsSql ? handleDetailLookupSymbol : undefined}
                    onGotoSymbol={detailIsSql ? handleDetailGotoSymbol : undefined}
                    readOnly
                  />
                </div>
              </div>
            )}

            {loadingSnapshots && (
              <Card size="small" title="执行前数据快照 (精准闪回)">
                <Spin size="small" />
              </Card>
            )}

            {detailSnapshots.length > 0 && (
              <Card size="small" title={`执行前数据快照 (精准闪回 · ${detailSnapshots.length} 项)`}>
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  {detailSnapshots.map((s) => (
                    <div
                      key={s.id}
                      style={{
                        display: 'flex',
                        justifyContent: 'space-between',
                        alignItems: 'center',
                        flexWrap: 'wrap',
                        gap: 8
                      }}
                    >
                      <Space size={6} wrap>
                        <Tag color={s.operation === 'DELETE' ? 'red' : 'orange'}>{s.operation}</Tag>
                        <span className="qs-mono">{s.tableName || '-'}</span>
                        <Tag color="blue">{s.rowCount} 行</Tag>
                        {s.schemaName && <Tag>{s.schemaName}</Tag>}
                      </Space>
                      {s.rollbackSql && (
                        <Button
                          size="small"
                          icon={<CopyOutlined />}
                          onClick={() => void copySqlText(s.rollbackSql || '', '快照逆向回滚 SQL')}
                        >
                          复制逆向 SQL
                        </Button>
                      )}
                    </div>
                  ))}
                </Space>
              </Card>
            )}

            {detailTicket.rollbackSql && (
              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8, flexWrap: 'wrap' }}>
                  <Typography.Text strong>{t('tickets.rollbackPreview')}</Typography.Text>
                  <Space size={6}>
                    <Button
                      size="small"
                      icon={<CopyOutlined />}
                      onClick={() => void copySqlText(detailFormattedRollbackSql ?? detailTicket.rollbackSql ?? '', '回滚 SQL')}
                    >
                      复制回滚 SQL
                    </Button>
                    <Button
                      size="small"
                      icon={<FormatPainterOutlined />}
                      loading={detailFormatting}
                      onClick={async () => {
                        if (detailFormattedRollbackSql !== null) {
                          setDetailFormattedRollbackSql(null);
                          return;
                        }
                        setDetailFormatting(true);
                        try {
                          const formatted = await formatTicketSql(
                            detailTicket.assetId,
                            detailAsset?.driverKey,
                            detailTicket.rollbackSql || ''
                          );
                          setDetailFormattedRollbackSql(formatted);
                        } finally {
                          setDetailFormatting(false);
                        }
                      }}
                    >
                      {detailFormattedRollbackSql !== null ? '查看原始' : '格式化查看'}
                    </Button>
                  </Space>
                </div>
                <div style={{ height: 140, marginTop: 6 }}>
                  <CodeMirrorEditor
                    value={detailFormattedRollbackSql ?? detailTicket.rollbackSql}
                    language="sql"
                    dialect={detailAsset?.driverKey}
                    onLookupSymbol={handleDetailLookupSymbol}
                    onGotoSymbol={handleDetailGotoSymbol}
                    readOnly
                  />
                </div>
              </div>
            )}

            {/* Approval Actions */}
            {detailTicket.ticketState === 'pending' && canApprove && (() => {
              const sodBlocked = isSelfApprovalForbidden(detailTicket);
              return (
                <Card size="small" title="审批操作">
                  <Space direction="vertical" style={{ width: '100%' }}>
                    {sodBlocked && (
                      <Alert
                        type="warning"
                        showIcon
                        message="当前环境已开启禁止自审 (SoD)：申请人无法直接审批或驳回自己的工单，可转交给其他审批人。"
                      />
                    )}
                    <Input.TextArea
                      rows={2}
                      placeholder="填写审批、驳回或转交说明（非必填）"
                      value={approveRemark}
                      onChange={(e) => setApproveRemark(e.target.value)}
                    />
                    {govPolicy.quickRejectReasons.length > 0 && (
                      <Space size={6} wrap>
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          快捷驳回标签：
                        </Typography.Text>
                        {govPolicy.quickRejectReasons.map((tag) => (
                          <Tag
                            key={tag}
                            style={{ cursor: 'pointer', margin: 0 }}
                            onClick={() => setApproveRemark(tag)}
                          >
                            {tag}
                          </Tag>
                        ))}
                      </Space>
                    )}
                    <Space wrap>
                      <Tooltip title={sodBlocked ? '禁止自审 (SoD) 已限制本人通过' : undefined}>
                        <Button
                          type="primary"
                          icon={<CheckOutlined />}
                          disabled={sodBlocked}
                          onClick={() => void handleApprove('approve')}
                        >
                          {t('tickets.approve')}
                        </Button>
                      </Tooltip>
                      <Tooltip title={sodBlocked ? '禁止自审 (SoD) 已限制本人驳回' : undefined}>
                        <Button
                          danger
                          icon={<CloseOutlined />}
                          disabled={sodBlocked}
                          onClick={() => void handleApprove('reject')}
                        >
                          {t('tickets.reject')}
                        </Button>
                      </Tooltip>
                      <Button icon={<SwapOutlined />} onClick={() => void openTransferModal(detailTicket)}>
                        转交审批
                      </Button>
                    </Space>
                  </Space>
                </Card>
              );
            })()}

            {/* Execute, Resubmit, Cancel & Rollback Actions */}
            <Space wrap>
              {detailTicket.ticketState === 'approved' && canExecute && (
                <>
                  <Button type="primary" icon={<PlayCircleOutlined />} onClick={() => void handleExecute()}>
                    {t('tickets.execute')}
                  </Button>
                  {(detailTicket.ticketKind === 'ddl_change' || detailTicket.ticketKind === 'sql_change') && (
                    <Button
                      onClick={() =>
                        navigate('/workbench', {
                          state: {
                            openOnlineDdl: {
                              assetId: detailTicket.assetId,
                              ticketId: detailTicket.id,
                              sql: detailPayload?.sql || ''
                            }
                          }
                        })
                      }
                    >
                      无锁 DDL 执行
                    </Button>
                  )}
                  <Button icon={<CalendarOutlined />} onClick={() => openScheduleModal(detailTicket)}>
                    预约执行窗口
                  </Button>
                </>
              )}
              {detailTicket.ticketState === 'rejected' &&
                (detailTicket.applicantId === user?.id || canApprove) &&
                detailTicket.ticketKind !== 'perm_grant' && (
                  <Button type="primary" icon={<ReloadOutlined />} onClick={() => handleResubmitRejected(detailTicket)}>
                    修改并重提工单
                  </Button>
                )}
              {canCancelTicket(detailTicket) && (
                <Button
                  icon={<StopOutlined />}
                  onClick={() => {
                    setCancelTargetTicket(detailTicket);
                    setCancelRemark('');
                    setCancelModalOpen(true);
                  }}
                >
                  撤回工单
                </Button>
              )}
              {(detailTicket.ticketState === 'succeeded' || detailTicket.ticketState === 'failed') &&
                (detailTicket.rollbackSql ||
                  detailSnapshots.length > 0 ||
                  (detailPayload?.objectDiffs || []).some((d) => Boolean(d.beforeDdl) || d.changeType === 'create')) && (
                  <Space size={8}>
                    {(detailTicket.rollbackSql || detailSnapshots.length > 0) && (
                      <Button icon={<RollbackOutlined />} onClick={() => void handleCreateRollback('auto')}>
                        {t('tickets.createRollback')}
                      </Button>
                    )}
                    {(detailPayload?.objectDiffs || []).some((d) => Boolean(d.beforeDdl) || d.changeType === 'create') && (
                      <Button icon={<RollbackOutlined />} onClick={() => void handleCreateRollback('exact_object')}>
                        精准对象回滚
                      </Button>
                    )}
                  </Space>
                )}
            </Space>

            {/* Ticket Discussion / Comment Box */}
            <Card size="small" title="协同评论">
              <Space direction="vertical" style={{ width: '100%' }}>
                <Input.TextArea
                  rows={2}
                  placeholder="输入补充说明、执行注意事项或评审沟通意见"
                  value={commentText}
                  onChange={(e) => setCommentText(e.target.value)}
                />
                <div style={{ display: 'flex', justifyContent: 'flex-end' }}>
                  <Button
                    icon={<MessageOutlined />}
                    loading={commentSubmitting}
                    disabled={!commentText.trim()}
                    onClick={() => void handleCommentSubmit()}
                  >
                    发表评论
                  </Button>
                </div>
              </Space>
            </Card>

            {sseLogs.length > 0 && (
              <Card size="small" title={t('tickets.liveExecLog')}>
                <pre className="qs-mono" style={{ margin: 0, fontSize: 12, whiteSpace: 'pre-wrap' }}>
                  {sseLogs.join('\n')}
                </pre>
              </Card>
            )}

            <div>
              <Typography.Text strong>审批流转记录</Typography.Text>
              {(detailTicket.approvals || []).length === 0 ? (
                <div style={{ marginTop: 8 }}>
                  <Typography.Text type="secondary">暂无审批记录</Typography.Text>
                </div>
              ) : (
                <Timeline
                  style={{ marginTop: 10 }}
                  items={(detailTicket.approvals || []).map((ap) => {
                    const decisionLabel =
                      ap.decision === 'approve'
                        ? '已批准'
                        : ap.decision === 'reject'
                        ? '已驳回'
                        : ap.decision === 'transfer'
                        ? '已转交'
                        : ap.decision === 'cancel'
                        ? '已撤回'
                        : '评论';
                    const decisionColor =
                      ap.decision === 'approve'
                        ? 'success'
                        : ap.decision === 'reject'
                        ? 'error'
                        : ap.decision === 'transfer'
                        ? 'processing'
                        : 'default';
                    return {
                      color:
                        ap.decision === 'reject'
                          ? 'red'
                          : ap.decision === 'approve'
                          ? 'green'
                          : ap.decision === 'cancel'
                          ? 'gray'
                          : 'blue',
                      children: (
                        <div>
                          <Typography.Text strong>{ap.approverName || ap.approverId}</Typography.Text>{' '}
                          <Tag color={decisionColor}>{decisionLabel}</Tag>
                          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                            {new Date(ap.decidedMs).toLocaleString()}
                          </Typography.Text>
                          {ap.remark && (
                            <div style={{ marginTop: 2 }}>
                              <Typography.Text type="secondary">处理意见：</Typography.Text>
                              <span>{ap.remark}</span>
                            </div>
                          )}
                        </div>
                      )
                    };
                  })}
                />
              )}
            </div>
          </Space>
        )}
      </Drawer>

      {/* Create Ticket Modal */}
      <Modal
        title={t('tickets.create')}
        open={createOpen}
        onCancel={() => setCreateOpen(false)}
        width={820}
        onOk={handleCreateSubmit}
        confirmLoading={prechecking}
        okText={t('common.submit')}
      >
        <Form layout="vertical">
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="工单类型" style={{ width: 195 }}>
              <Select
                value={createKind}
                onChange={(v) => {
                  createKindManualRef.current = true;
                  setCreateKind(v);
                }}
                options={[
                  { value: 'ddl_change', label: t('tickets.kind.ddl_change') },
                  { value: 'dml_change', label: t('tickets.kind.dml_change') },
                  { value: 'data_export', label: t('tickets.kind.data_export') },
                  { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
                ]}
              />
            </Form.Item>
            {createKind !== 'perm_grant' && (
              <Form.Item label="目标资产" style={{ width: 320 }}>
                <Select
                  value={createAssetId}
                  onChange={(nextId) => {
                    const nextAsset = assets.find((a) => a.id === nextId);
                    setCreateAssetId(nextId);
                    setCreateDatabase(nextAsset?.dbName || '');
                    setCreateSchema('');
                    setPolicyPreview(null);
                    setImpactPreview(null);
                    setObjectDiffsPreview(null);
                  }}
                  options={assets.map((a) => ({
                    value: a.id,
                    label: (
                      <Space size={6}>
                        <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
                        <span>
                          [{a.envTier.toUpperCase()}] {a.assetName} ({a.driverKey})
                        </span>
                      </Space>
                    )
                  }))}
                />
              </Form.Item>
            )}
          </Space>

          {createKind !== 'perm_grant' && (
            <>
              <Space style={{ width: '100%' }} size={12} wrap>
                <Form.Item label="目标数据库 (Database)" style={{ width: 250 }}>
                  <Select
                    showSearch
                    allowClear
                    loading={schemaLoading}
                    placeholder="选择或输入数据库"
                    value={createDatabase || undefined}
                    onSearch={setDbSearch}
                    onChange={(val) => {
                      setCreateDatabase(val || '');
                      setCreateSchema('');
                      setDbSearch('');
                      setPolicyPreview(null);
                      setImpactPreview(null);
                      setObjectDiffsPreview(null);
                    }}
                    options={dbSelectOptions}
                  />
                </Form.Item>
                <Form.Item label="目标 Schema" style={{ width: 250 }}>
                  <Select
                    showSearch
                    allowClear
                    loading={schemaLoading}
                    placeholder="选择或输入 Schema"
                    value={createSchema || undefined}
                    onSearch={setSchemaSearch}
                    onChange={(val) => {
                      setCreateSchema(val || '');
                      setSchemaSearch('');
                      setPolicyPreview(null);
                      setImpactPreview(null);
                      setObjectDiffsPreview(null);
                    }}
                    options={schemaSelectOptions}
                  />
                </Form.Item>
              </Space>
              <Form.Item label="工单标题" required>
                <Input value={createTitle} onChange={(e) => setCreateTitle(e.target.value)} placeholder="简述变更目的" />
              </Form.Item>
            </>
          )}

          {createKind !== 'perm_grant' ? (
            <>
              <Form.Item
                label={
                  <Space wrap>
                    <span>SQL 脚本</span>
                    <Button
                      size="small"
                      icon={<CopyOutlined />}
                      onClick={() => void copySqlText(createSql, 'SQL')}
                    >
                      复制 SQL
                    </Button>
                    <Button
                      size="small"
                      icon={<FormatPainterOutlined />}
                      onClick={async () => {
                        if (!createSql.trim()) return;
                        const formatted = await formatTicketSql(
                          createAssetId || undefined,
                          createAssetObj?.driverKey,
                          createSql
                        );
                        setCreateSql(formatted);
                        message.success('已完成 SQL 格式化');
                      }}
                    >
                      格式化 SQL
                    </Button>
                    <Button
                      size="small"
                      icon={<SafetyCertificateOutlined />}
                      loading={prechecking}
                      onClick={() => void runPreSubmitPolicy()}
                    >
                      策略预检与影响面分析
                    </Button>
                  </Space>
                }
              >
                <div style={{ height: 180 }}>
                  <CodeMirrorEditor
                    value={createSql}
                    onChange={(nextSql) => {
                      setCreateSql(nextSql);
                      setPolicyPreview(null);
                      setImpactPreview(null);
                      setObjectDiffsPreview(null);
                      if (
                        !createKindManualRef.current &&
                        (createKind === 'ddl_change' || createKind === 'dml_change')
                      ) {
                        setCreateKind(inferChangeTicketKind(nextSql, createAssetObj?.driverKey));
                      }
                    }}
                    onRequestCompletions={handleCreateCompletions}
                    onLookupSymbol={handleCreateLookupSymbol}
                    onGotoSymbol={handleCreateGotoSymbol}
                    language="sql"
                    dialect={createAssetObj?.driverKey}
                  />
                </div>
              </Form.Item>
              {(() => {
                const suggestedKind = detectSqlKindMismatch(
                  createKind,
                  createSql,
                  createAssetObj?.driverKey
                );
                if (!suggestedKind) return null;
                return (
                  <Alert
                    type="info"
                    showIcon
                    style={{ marginBottom: 12 }}
                    message={
                      suggestedKind === 'ddl_change'
                        ? '检测到 DDL 结构变更语句，建议工单类型选择「DDL 结构变更」'
                        : '未检测到 DDL 语句，建议工单类型选择「数据变更」'
                    }
                    action={
                      <Button
                        size="small"
                        type="link"
                        onClick={() => {
                          createKindManualRef.current = false;
                          setCreateKind(suggestedKind);
                        }}
                      >
                        {suggestedKind === 'ddl_change' ? '切换为 DDL 结构变更' : '切换为数据变更'}
                      </Button>
                    }
                  />
                );
              })()}
              {createKind === 'data_export' && (
                <Form.Item label="申请导出行数上限">
                  <InputNumber min={100} max={500000} value={createExportCap} onChange={(v) => setCreateExportCap(v || 5000)} />
                </Form.Item>
              )}
            </>
          ) : (
            <Space direction="vertical" style={{ width: '100%' }} size={8}>
              <Alert
                type="info"
                showIcon
                message="只需用文字说明需要访问的数据库或 Schema，无需选择连接"
                description="普通用户无法查看平台完整连接列表；管理员审批通过后会为您分配具体的连接、库或 Schema 范围。"
              />
              <Form.Item label="申请访问的数据库 / Schema 说明" required>
                <Input.TextArea
                  rows={3}
                  value={createScopeDesc}
                  onChange={(e) => setCreateScopeDesc(e.target.value)}
                  placeholder="例如：生产订单库 orders_prod（public schema）只读查询"
                />
              </Form.Item>
              <Space wrap size={16}>
                <Form.Item label="申请权限级别">
                  <Radio.Group value={createPermMode} onChange={(e) => setCreatePermMode(e.target.value)}>
                    <Radio value="read">只读查询 (Read)</Radio>
                    <Radio value="write">读写变更 (Write)</Radio>
                    <Radio value="ddl">结构变更 DDL（仅开发环境）</Radio>
                  </Radio.Group>
                </Form.Item>
                <Form.Item label="临时授权有效期" style={{ width: 200 }}>
                  <Select
                    value={createExpireHours}
                    onChange={(v) => setCreateExpireHours(v)}
                    options={[
                      { value: 0, label: '长期有效（永久）' },
                      { value: 24, label: '24 小时' },
                      { value: 72, label: '72 小时' },
                      { value: 168, label: '7 天 (168h)' },
                      { value: 720, label: '30 天 (720h)' }
                    ]}
                  />
                </Form.Item>
              </Space>
              {createPermMode === 'ddl' && (
                <Alert
                  type="warning"
                  showIcon
                  message="结构变更 (DDL) 权限仅限开发环境 (dev)"
                  description="仅开发环境资产可获批直接 DDL 权限；非开发环境需通过「DDL 结构变更」工单审批执行。"
                />
              )}
            </Space>
          )}

          <Form.Item label="变更说明 / 业务依据">
            <Input.TextArea rows={2} value={createReason} onChange={(e) => setCreateReason(e.target.value)} />
          </Form.Item>

          {policyPreview && (
            <Alert
              type={policyPreview.allowed ? (policyPreview.violations.length > 0 ? 'warning' : 'success') : 'error'}
              showIcon
              style={{ marginBottom: 12 }}
              message={`策略预检：${policyPreview.summary}`}
              description={
                policyPreview.rollbackPlan?.rollbackSql?.trim() ? (
                  <pre className="qs-mono" style={{ margin: '6px 0 0', fontSize: 12, whiteSpace: 'pre-wrap' }}>
                    {policyPreview.rollbackPlan.rollbackSql}
                  </pre>
                ) : policyPreview.rollbackPlan?.warnings && policyPreview.rollbackPlan.warnings.length > 0 ? (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {policyPreview.rollbackPlan.warnings.join('；')}
                  </Typography.Text>
                ) : undefined
              }
            />
          )}

          {impactPreview && <TicketImpactCard impact={impactPreview} />}
          {objectDiffsPreview && objectDiffsPreview.length > 0 && (
            <TicketObjectDiffCard objectDiffs={objectDiffsPreview} compact />
          )}
        </Form>
      </Modal>

      {/* Reject Ticket Modal */}
      <Modal
        title={rejectTargetTicket ? `驳回工单 · ${rejectTargetTicket.ticketNo}` : '驳回工单'}
        open={rejectModalOpen}
        onCancel={() => setRejectModalOpen(false)}
        okText="确认驳回"
        okButtonProps={{ danger: true }}
        confirmLoading={rejectSubmitting}
        onOk={async () => {
          if (!rejectTargetTicket) return;
          setRejectSubmitting(true);
          try {
            await handleApprove('reject', rejectTargetTicket.id, rejectRemark.trim());
            setRejectModalOpen(false);
            setRejectTargetTicket(null);
            setRejectRemark('');
          } finally {
            setRejectSubmitting(false);
          }
        }}
      >
        <Form layout="vertical">
          {rejectTargetTicket && (
            <Alert
              type="warning"
              showIcon
              style={{ marginBottom: 12 }}
              message={rejectTargetTicket.title}
            />
          )}
          <Form.Item label="处理意见（非必填）">
            <Input.TextArea
              rows={3}
              placeholder="可填写驳回原因、风险提示或修改建议（不填也可直接驳回）"
              value={rejectRemark}
              onChange={(e) => setRejectRemark(e.target.value)}
            />
          </Form.Item>
          {govPolicy.quickRejectReasons.length > 0 && (
            <Space size={6} wrap>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                常用理由：
              </Typography.Text>
              {govPolicy.quickRejectReasons.map((tag) => (
                <Tag
                  key={tag}
                  style={{ cursor: 'pointer', margin: 0 }}
                  onClick={() => setRejectRemark(tag)}
                >
                  {tag}
                </Tag>
              ))}
            </Space>
          )}
        </Form>
      </Modal>

      {/* Schedule Execution Window Modal */}
      <Modal
        title={
          schedTargetTicket
            ? `预约执行窗口 · ${schedTargetTicket.ticketNo}`
            : '预约执行窗口'
        }
        open={schedModalOpen}
        onCancel={() => setSchedModalOpen(false)}
        confirmLoading={savingSched}
        okText="确认预约窗口"
        onOk={async () => {
          if (!schedTargetTicket) return;
          const ts = new Date(schedDateTime).getTime();
          if (!Number.isFinite(ts) || ts <= 0) {
            message.warning('请选择有效的预约执行时间');
            return;
          }
          setSavingSched(true);
          try {
            const res = await api.scheduleTicket(schedTargetTicket.id, {
              scheduledMs: ts,
              windowLabel: schedWindowLabel.trim() || undefined
            });
            message.success(`已预约工单 ${schedTargetTicket.ticketNo} 在 ${new Date(res.scheduledMs || ts).toLocaleString()} 执行`);
            setSchedModalOpen(false);
            if (detailTicket?.id === schedTargetTicket.id) {
              setDetailTicket({
                ...detailTicket,
                schedExecMs: res.scheduledMs || ts,
                schedWindowLabel: res.windowLabel || schedWindowLabel
              });
            }
            await loadTickets();
          } catch (err) {
            showErrorModal({ key: 'ticket-schedule-exec', title: '预约工单执行窗口失败', error: err });
          } finally {
            setSavingSched(false);
          }
        }}
      >
        <Form layout="vertical">
          <Form.Item label="计划执行时间" required>
            <Input
              type="datetime-local"
              value={schedDateTime}
              onChange={(e) => setSchedDateTime(e.target.value)}
            />
          </Form.Item>
          <Form.Item label="变更窗口标签">
            <Select
              value={schedWindowLabel}
              onChange={setSchedWindowLabel}
              options={[
                { value: '凌晨维护窗口 02:00-04:00', label: '凌晨维护窗口 02:00-04:00' },
                { value: '业务低峰窗口 12:30-13:30', label: '业务低峰窗口 12:30-13:30' },
                { value: '周末停机窗口 周日 00:00-06:00', label: '周末停机窗口 周日 00:00-06:00' },
                { value: '紧急变更立即排期', label: '紧急变更立即排期' }
              ]}
            />
          </Form.Item>
        </Form>
      </Modal>

      {/* Inline Object Definition Inspection Drawer */}
      <Drawer
        title={
          objDefState.info ? (
            <Space size={8}>
              <Tag color="blue">{(objDefState.info.targetKind || objDefState.info.kind || 'OBJECT').toUpperCase()}</Tag>
              <span className="qs-mono">
                {objDefState.info.schema
                  ? `${objDefState.info.schema}.${objDefState.info.tableName || objDefState.info.name}`
                  : objDefState.info.tableName || objDefState.info.name}
              </span>
            </Space>
          ) : (
            '对象定义'
          )
        }
        width={760}
        open={objDefState.open}
        onClose={() => setObjDefState((prev) => ({ ...prev, open: false }))}
        extra={
          objDefState.info && (
            <Space size={8}>
              <Button
                size="small"
                icon={<CopyOutlined />}
                onClick={() =>
                  void copySqlText(
                    objDefState.objectSource?.sourceSql ||
                      objDefState.objectSource?.ddl ||
                      objDefState.tableDetail?.ddl ||
                      '',
                    '对象 DDL'
                  )
                }
              >
                复制定义
              </Button>
              <Button
                size="small"
                type="primary"
                icon={<ExportOutlined />}
                onClick={() => {
                  const info = objDefState.info;
                  if (!info) return;
                  setObjDefState((prev) => ({ ...prev, open: false }));
                  setDetailTicket(null);
                  setCreateOpen(false);
                  navigate('/', {
                    state: {
                      gotoSymbol: {
                        assetId: objDefState.assetId,
                        database: objDefState.database,
                        info
                      }
                    }
                  });
                }}
              >
                在工作台打开
              </Button>
            </Space>
          )
        }
      >
        {objDefState.loading ? (
          <div style={{ padding: 36, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : objDefState.error ? (
          <Alert type="error" showIcon message={objDefState.error} />
        ) : (
          <Space direction="vertical" style={{ width: '100%' }} size={14}>
            {objDefState.info?.comment && (
              <Alert type="info" showIcon message={objDefState.info.comment} />
            )}

            {objDefState.tableDetail?.columns && objDefState.tableDetail.columns.length > 0 && (
              <div>
                <Typography.Text strong>字段结构 ({objDefState.tableDetail.columns.length})</Typography.Text>
                <Table
                  size="small"
                  pagination={false}
                  style={{ marginTop: 6 }}
                  rowKey="name"
                  dataSource={objDefState.tableDetail.columns}
                  columns={[
                    { title: '字段名', dataIndex: 'name', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '类型', dataIndex: 'type', render: (v: string) => <span className="qs-mono">{v}</span> },
                    {
                      title: '键 / 空值',
                      render: (_, col) => (
                        <Space size={4}>
                          {col.primaryKey && <Tag color="gold">PK</Tag>}
                          <Tag color={col.nullable ? 'default' : 'blue'}>{col.nullable ? 'NULL' : 'NOT NULL'}</Tag>
                        </Space>
                      )
                    },
                    { title: '注释', dataIndex: 'comment', render: (v?: string) => v || '-' }
                  ]}
                />
              </div>
            )}

            {(objDefState.objectSource?.sourceSql ||
              objDefState.objectSource?.ddl ||
              objDefState.tableDetail?.ddl) && (
              <div>
                <Typography.Text strong>DDL / 定义源码</Typography.Text>
                <div style={{ height: 240, marginTop: 6 }}>
                  <CodeMirrorEditor
                    value={
                      objDefState.objectSource?.sourceSql ||
                      objDefState.objectSource?.ddl ||
                      objDefState.tableDetail?.ddl ||
                      ''
                    }
                    language="sql"
                    dialect={objDefState.driverKey}
                    readOnly
                  />
                </div>
              </div>
            )}
          </Space>
        )}
      </Drawer>
      {/* Cancel Ticket Modal */}
      <Modal
        title={cancelTargetTicket ? `撤回工单 · ${cancelTargetTicket.ticketNo}` : '撤回工单'}
        open={cancelModalOpen}
        onCancel={() => setCancelModalOpen(false)}
        okText="确认撤回"
        okButtonProps={{ danger: true }}
        confirmLoading={cancelSubmitting}
        onOk={async () => {
          if (!cancelTargetTicket) return;
          setCancelSubmitting(true);
          try {
            const updated = await api.cancelTicket(cancelTargetTicket.id, cancelRemark.trim());
            if (detailTicket && detailTicket.id === updated.id) {
              setDetailTicket(updated);
            }
            setCancelModalOpen(false);
            setCancelTargetTicket(null);
            setCancelRemark('');
            message.success(`工单 ${updated.ticketNo} 已撤回`);
            await loadTickets();
            void refreshPendingApprovalCount();
            void refreshNotifications();
          } catch (err) {
            showErrorModal({
              key: `ticket-cancel:${cancelTargetTicket.id}`,
              title: '撤回工单失败',
              error: err
            });
          } finally {
            setCancelSubmitting(false);
          }
        }}
      >
        <Form layout="vertical">
          {cancelTargetTicket && (
            <Alert type="info" showIcon style={{ marginBottom: 12 }} message={cancelTargetTicket.title} />
          )}
          <Form.Item label="撤回原因（非必填）">
            <Input.TextArea
              rows={3}
              placeholder="例如：变更方案调整，稍后重新提交"
              value={cancelRemark}
              onChange={(e) => setCancelRemark(e.target.value)}
            />
          </Form.Item>
        </Form>
      </Modal>

      {/* Transfer Approval Modal */}
      <Modal
        title={transferTargetTicket ? `转交审批 · ${transferTargetTicket.ticketNo}` : '转交审批'}
        open={transferModalOpen}
        onCancel={() => setTransferModalOpen(false)}
        okText="确认转交"
        okButtonProps={{ disabled: !transferTargetUserId }}
        confirmLoading={transferSubmitting}
        onOk={async () => {
          if (!transferTargetTicket || !transferTargetUserId) return;
          setTransferSubmitting(true);
          try {
            const updated = await api.approveTicket(transferTargetTicket.id, {
              decision: 'transfer',
              targetUserId: transferTargetUserId,
              remark: transferRemark.trim()
            });
            if (detailTicket && detailTicket.id === updated.id) {
              setDetailTicket(updated);
            }
            setTransferModalOpen(false);
            setTransferTargetTicket(null);
            setTransferTargetUserId('');
            setTransferRemark('');
            message.success('工单已转交新审批人');
            await loadTickets();
            void refreshPendingApprovalCount();
            void refreshNotifications();
          } catch (err) {
            showErrorModal({
              key: `ticket-transfer:${transferTargetTicket.id}`,
              title: '转交审批失败',
              error: err
            });
          } finally {
            setTransferSubmitting(false);
          }
        }}
      >
        <Form layout="vertical">
          <Form.Item label="选择接手审批人" required>
            <Select
              showSearch
              loading={loadingApprovers}
              placeholder="请选择具有审批权限的成员"
              optionFilterProp="label"
              value={transferTargetUserId || undefined}
              onChange={(v) => setTransferTargetUserId(v)}
              options={transferApprovers.map((ap) => {
                const blockedSelf =
                  Boolean(transferTargetTicket && isSelfApprovalForbidden(transferTargetTicket) && ap.id === transferTargetTicket.applicantId);
                return {
                  value: ap.id,
                  disabled: blockedSelf,
                  label: `${ap.displayName || ap.username} (${ap.username})${blockedSelf ? ' [不可选：禁止自审]' : ''}`
                };
              })}
            />
          </Form.Item>
          <Form.Item label="转交说明（非必填）">
            <Input.TextArea
              rows={2}
              placeholder="填写转交原因或需重点关注的风险项"
              value={transferRemark}
              onChange={(e) => setTransferRemark(e.target.value)}
            />
          </Form.Item>
        </Form>
      </Modal>

      {/* Pre-Execute Object Drift Warning Modal */}
      <Modal
        title={driftTargetTicket ? `执行前对象结构漂移告警 · ${driftTargetTicket.ticketNo}` : '执行前对象结构漂移告警'}
        width={880}
        open={driftModalOpen}
        onCancel={() => {
          if (!forcingDriftExec) {
            setDriftModalOpen(false);
          }
        }}
        footer={
          <Space>
            <Button
              onClick={() => {
                setDriftModalOpen(false);
                setDriftTargetTicket(null);
              }}
            >
              取消执行
            </Button>
            <Button
              icon={<ReloadOutlined />}
              onClick={async () => {
                if (!driftTargetTicket) return;
                const target = driftTargetTicket;
                setDetailTicket(target);
                setDriftModalOpen(false);
                await handleRefreshImpact(target);
              }}
            >
              重算影响面
            </Button>
            <Button
              danger
              type="primary"
              loading={forcingDriftExec}
              onClick={async () => {
                if (!driftTargetTicket) return;
                setForcingDriftExec(true);
                try {
                  await handleExecute(driftTargetTicket, true);
                } finally {
                  setForcingDriftExec(false);
                }
              }}
            >
              确认风险并强制执行
            </Button>
          </Space>
        }
      >
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Alert
            type="warning"
            showIcon
            message={driftReport?.summary || '检测到目标库中部分对象在工单提交后已发生结构变化'}
            description="工单提交时采集的对象定义快照与当前目标库实时定义存在差异，直接执行可能导致变更冲突或覆盖其他变更。请核对下方差异或重算影响面。"
          />
          {driftReport && (
            <TicketObjectDiffCard
              compact
              objectDiffs={driftReport.items
                .filter((it) => it.drifted)
                .map((it) => ({
                  objectKind: it.objectKind,
                  schema: it.schema,
                  objectName: it.objectName,
                  changeType: it.liveExisted ? (it.snapshotExisted ? 'alter' : 'create') : 'drop',
                  existedBefore: it.snapshotExisted,
                  beforeDdl: it.snapshotDdl,
                  afterDdl: it.liveDdl,
                  addedLines: 0,
                  removedLines: 0,
                  summary: it.reason || '对象定义已漂移',
                  hasBreakingChange: true
                }))}
            />
          )}
        </Space>
      </Modal>

      <MfaStepUpModal
        open={mfaModalState.open}
        opLabel={mfaModalState.opLabel}
        onCancel={() => setMfaModalState({ open: false, opLabel: '', retryAction: null })}
        onSuccess={() => {
          const retry = mfaModalState.retryAction;
          setMfaModalState({ open: false, opLabel: '', retryAction: null });
          if (retry) {
            void retry();
          }
        }}
      />

      {/* Approver Delegation & SLA Policy Modal */}
      <Modal
        title="审批代理人与工单 SLA 治理策略"
        open={govModalOpen}
        onCancel={() => setGovModalOpen(false)}
        footer={null}
        width={680}
      >
        <Tabs
          items={[
            {
              key: 'delegation',
              label: '审批代理（休假/值班）',
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  {canApprove ? (
                    <Card size="small" title="新增我的审批代理">
                      <Space wrap>
                        <Select
                          style={{ width: 200 }}
                          placeholder="选择代理人"
                          value={newDelegateId || undefined}
                          onChange={setNewDelegateId}
                          options={delegationApprovers
                            .filter((u) => u.id !== user?.id)
                            .map((u) => ({
                              value: u.id,
                              label: `${u.displayName || u.username} (${u.username})`
                            }))}
                        />
                        <InputNumber
                          min={1}
                          max={30}
                          value={newDelegateDays}
                          onChange={(v) => setNewDelegateDays(Number(v) || 3)}
                          addonAfter="天"
                        />
                        <Input
                          style={{ width: 180 }}
                          placeholder="原因说明（可选）"
                          value={newDelegateReason}
                          onChange={(e) => setNewDelegateReason(e.target.value)}
                        />
                        <Button
                          type="primary"
                          loading={savingDelegation}
                          disabled={!newDelegateId}
                          onClick={async () => {
                            setSavingDelegation(true);
                            try {
                              const now = Date.now();
                              await api.saveTicketDelegation({
                                delegateId: newDelegateId,
                                startMs: now,
                                endMs: now + newDelegateDays * 24 * 3600 * 1000,
                                reason: newDelegateReason.trim(),
                                enabled: true
                              });
                              message.success('已配置审批代理规则');
                              setNewDelegateId('');
                              setNewDelegateReason('');
                              await loadGovernanceExtras();
                            } catch (err) {
                              showErrorModal({ key: 'save-delegation', title: '保存代理规则失败', error: err });
                            } finally {
                              setSavingDelegation(false);
                            }
                          }}
                        >
                          添加代理
                        </Button>
                      </Space>
                    </Card>
                  ) : (
                    <Alert type="info" showIcon message="仅具备审批权限的用户可配置休假审批代理。" />
                  )}
                  <Table<ApproverDelegation>
                    rowKey="id"
                    size="small"
                    pagination={false}
                    dataSource={delegations}
                    columns={[
                      { title: '委托人', render: (_, d) => d.delegatorName || d.delegatorId },
                      { title: '代理人', render: (_, d) => d.delegateName || d.delegateId },
                      {
                        title: '生效窗口',
                        render: (_, d) =>
                          `${new Date(d.startMs).toLocaleDateString()} 至 ${new Date(d.endMs).toLocaleDateString()}`
                      },
                      { title: '原因', dataIndex: 'reason', render: (v?: string) => v || '-' },
                      {
                        title: '操作',
                        render: (_, d) => (
                          <Button
                            size="small"
                            danger
                            onClick={async () => {
                              try {
                                await api.deleteTicketDelegation(d.id);
                                message.success('已移除代理规则');
                                await loadGovernanceExtras();
                              } catch (err) {
                                showErrorModal({ key: 'del-del', title: '删除代理规则失败', error: err });
                              }
                            }}
                          >
                            取消代理
                          </Button>
                        )
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'sla',
              label: 'SLA 时效与快捷驳回标签',
              children: (
                <Form layout="vertical">
                  <Space size={12} style={{ width: '100%' }}>
                    <Form.Item label="待审批超时提醒（小时）">
                      <InputNumber
                        min={1}
                        max={720}
                        disabled={!canManageWorkflows}
                        value={govPolicy.pendingSlaHours}
                        onChange={(v) => setGovPolicy((prev) => ({ ...prev, pendingSlaHours: Number(v) || 24 }))}
                      />
                    </Form.Item>
                    <Form.Item label="已批未执行有效期（小时）">
                      <InputNumber
                        min={1}
                        max={720}
                        disabled={!canManageWorkflows}
                        value={govPolicy.approvedValidHours}
                        onChange={(v) => setGovPolicy((prev) => ({ ...prev, approvedValidHours: Number(v) || 72 }))}
                      />
                    </Form.Item>
                    <Form.Item label="过期自动关闭已批工单">
                      <Switch
                        disabled={!canManageWorkflows}
                        checked={govPolicy.autoExpireApproved}
                        onChange={(v) => setGovPolicy((prev) => ({ ...prev, autoExpireApproved: v }))}
                      />
                    </Form.Item>
                  </Space>
                  <Form.Item label="快捷驳回理由标签（逗号分隔）">
                    <Input.TextArea
                      rows={3}
                      disabled={!canManageWorkflows}
                      value={govPolicy.quickRejectReasons.join('，')}
                      onChange={(e) =>
                        setGovPolicy((prev) => ({
                          ...prev,
                          quickRejectReasons: e.target.value
                            .split(/[,，\n]/)
                            .map((s) => s.trim())
                            .filter(Boolean)
                        }))
                      }
                    />
                  </Form.Item>
                  {canManageWorkflows && (
                    <Button
                      type="primary"
                      loading={savingGovPolicy}
                      onClick={async () => {
                        setSavingGovPolicy(true);
                        try {
                          const res = await api.saveTicketGovernancePolicy(govPolicy);
                          setGovPolicy(res.policy);
                          message.success('已保存工单 SLA 与驳回模板配置');
                        } catch (err) {
                          showErrorModal({ key: 'save-gov-pol', title: '保存 SLA 策略失败', error: err });
                        } finally {
                          setSavingGovPolicy(false);
                        }
                      }}
                    >
                      保存 SLA 策略
                    </Button>
                  )}
                </Form>
              )
            }
          ]}
        />
      </Modal>
    </div>
  );
};
