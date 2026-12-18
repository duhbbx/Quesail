import React, { useEffect, useMemo, useRef, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Form,
  Input,
  InputNumber,
  Modal,
  Result,
  Select,
  Space,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CopyOutlined,
  FormatPainterOutlined,
  SafetyCertificateOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type {
  ObjectDiffItem,
  PolicyCheckResponse,
  TicketImpactReport,
  TicketItem,
  TicketKind
} from '../types/api';
import { getGrantedDatabases, resolvePreferredDatabase } from '../utils/assetScope';
import { resolveEngineProfile } from '../utils/engineProfiles';
import {
  detectSqlKindMismatch,
  inferChangeTicketKind,
  normalizeCreateTicketKind
} from '../utils/ticketKinds';
import { CodeMirrorEditor, formatSqlQuick } from './CodeMirrorEditor';
import { DbDriverIcon } from './DbDriverIcon';
import { EnvBadge } from './EnvBadge';
import { showErrorModal } from './ErrorDialog';
import { TicketObjectDiffCard } from './tickets/TicketObjectDiffCard';

function mergeObjectDiffHints(
  serverDiffs?: ObjectDiffItem[] | null,
  clientHints?: ObjectDiffItem[] | null
): ObjectDiffItem[] | undefined {
  const hints = Array.isArray(clientHints) ? clientHints : [];
  if (!serverDiffs || serverDiffs.length === 0) {
    return undefined;
  }
  if (hints.length === 0) {
    return serverDiffs;
  }
  return serverDiffs.map((item) => {
    const matched =
      hints.find(
        (h) =>
          h.objectKind === item.objectKind &&
          h.objectName.toLowerCase() === item.objectName.toLowerCase()
      ) ||
      (hints.length === 1 && serverDiffs.length === 1 && hints[0].objectKind === item.objectKind
        ? hints[0]
        : undefined);
    if (!matched || item.nodeKey || !matched.nodeKey) return item;
    return {
      ...item,
      nodeKey: matched.nodeKey
    };
  });
}

export const SubmitTicketModal: React.FC = () => {
  const navigate = useNavigate();
  const {
    assets,
    ticketModalPrefill,
    closeTicketModal,
    refreshPendingApprovalCount
  } = useApp();
  const { t } = useI18n();

  const open = Boolean(ticketModalPrefill);

  const [kind, setKind] = useState<TicketKind>('dml_change');
  const kindManuallyPicked = useRef(false);
  const [assetId, setAssetId] = useState<string>('');
  const [database, setDatabase] = useState<string>('');
  const [schema, setSchema] = useState<string>('');
  const [title, setTitle] = useState<string>('');
  const [sqlText, setSqlText] = useState<string>('');
  const [reason, setReason] = useState<string>('');
  const [exportCap, setExportCap] = useState<number>(5000);

  const [schemaLoading, setSchemaLoading] = useState(false);
  const [dbOptions, setDbOptions] = useState<string[]>([]);
  const [schemaOptions, setSchemaOptions] = useState<string[]>([]);
  const [dbSearch, setDbSearch] = useState('');
  const [schemaSearch, setSchemaSearch] = useState('');

  const [prechecking, setPrechecking] = useState(false);
  const [precheckAttempted, setPrecheckAttempted] = useState(false);
  const [submitting, setSubmitting] = useState(false);
  const [policyPreview, setPolicyPreview] = useState<PolicyCheckResponse | null>(null);
  const [impactPreview, setImpactPreview] = useState<TicketImpactReport | null>(null);
  const [objectDiffsPreview, setObjectDiffsPreview] = useState<ObjectDiffItem[] | null>(null);
  const [submittedTicket, setSubmittedTicket] = useState<TicketItem | null>(null);

  const selectableAssets = useMemo(
    () => assets.filter((a) => a.assetKind === 'database'),
    [assets]
  );

  const selectedAsset = useMemo(
    () => selectableAssets.find((a) => a.id === assetId) || assets.find((a) => a.id === assetId) || null,
    [selectableAssets, assets, assetId]
  );

  const engineProfile = useMemo(() => resolveEngineProfile(selectedAsset), [selectedAsset]);
  const isSqlEngine = engineProfile.supportsSqlTools;

  useEffect(() => {
    if (!ticketModalPrefill) {
      return;
    }
    const resolvedAssetId = ticketModalPrefill.assetId || selectableAssets[0]?.id || '';
    const resolvedAsset =
      selectableAssets.find((a) => a.id === resolvedAssetId) ||
      assets.find((a) => a.id === resolvedAssetId) ||
      null;
    const nextKind = normalizeCreateTicketKind(
      ticketModalPrefill.kind,
      ticketModalPrefill.sql,
      resolvedAsset?.driverKey
    );
    const nextDb =
      resolvePreferredDatabase(resolvedAsset, ticketModalPrefill.database) || '';

    kindManuallyPicked.current = false;
    setKind(nextKind);
    setAssetId(resolvedAssetId);
    setDatabase(nextDb);
    setSchema(ticketModalPrefill.schema || '');
    setSqlText(ticketModalPrefill.sql || '');
    setReason(ticketModalPrefill.reason || '');
    setTitle(
      ticketModalPrefill.title ||
        (nextKind === 'data_export'
          ? '数据导出审批申请'
          : nextKind === 'ddl_change'
          ? 'DDL 结构变更审批'
          : '数据变更审批')
    );
    setExportCap(5000);
    setPolicyPreview(null);
    setImpactPreview(null);
    setObjectDiffsPreview(null);
    setPrecheckAttempted(false);
    setSubmittedTicket(null);
  }, [ticketModalPrefill, selectableAssets, assets]);

  useEffect(() => {
    if (!open || !assetId || !selectedAsset) return;
    const { restricted, databases: grantedDbs } = getGrantedDatabases(selectedAsset);
    if (!isSqlEngine) {
      const dbs = restricted
        ? grantedDbs.filter((d) => !d.includes('*'))
        : selectedAsset.dbName
        ? [selectedAsset.dbName]
        : [];
      setDbOptions(dbs);
      setSchemaOptions([]);
      return;
    }

    let active = true;
    const targetDb = resolvePreferredDatabase(selectedAsset, database);
    setSchemaLoading(true);
    api
      .getWorkbenchSchema(assetId, targetDb)
      .then((res) => {
        if (!active) return;
        const dbSet = new Set<string>(
          Array.isArray(res.databases) ? res.databases.filter(Boolean) : []
        );
        if (restricted) {
          grantedDbs.forEach((d) => {
            if (!d.includes('*')) dbSet.add(d);
          });
        } else if (selectedAsset.dbName) {
          dbSet.add(selectedAsset.dbName);
        }
        setDbOptions(Array.from(dbSet));

        const schSet = new Set<string>(
          Array.isArray(res.schemas) ? res.schemas.filter(Boolean) : []
        );
        (res.tables || []).forEach((tb) => {
          if (tb.schema) schSet.add(tb.schema);
        });
        setSchemaOptions(Array.from(schSet));
      })
      .catch(() => {
        if (!active) return;
        setDbOptions(
          restricted && grantedDbs.length > 0
            ? grantedDbs.filter((d) => !d.includes('*'))
            : selectedAsset.dbName
            ? [selectedAsset.dbName]
            : []
        );
        setSchemaOptions([]);
      })
      .finally(() => {
        if (active) setSchemaLoading(false);
      });

    return () => {
      active = false;
    };
  }, [open, assetId, database, selectedAsset, isSqlEngine]);

  const dbSelectOptions = useMemo(() => {
    const set = new Set(dbOptions);
    if (database) set.add(database);
    if (dbSearch.trim()) set.add(dbSearch.trim());
    return Array.from(set).filter(Boolean).map((d) => ({ value: d, label: d }));
  }, [dbOptions, database, dbSearch]);

  const schemaSelectOptions = useMemo(() => {
    const set = new Set(schemaOptions);
    if (schema) set.add(schema);
    if (schemaSearch.trim()) set.add(schemaSearch.trim());
    return Array.from(set).filter(Boolean).map((s) => ({ value: s, label: s }));
  }, [schemaOptions, schema, schemaSearch]);

  const isJsonEngine =
    engineProfile.family === 'mongo' ||
    engineProfile.family === 'search' ||
    engineProfile.family === 'mq' ||
    engineProfile.family === 'config';

  const handleFormatContent = async () => {
    if (!sqlText.trim()) return;
    if (isJsonEngine) {
      try {
        setSqlText(JSON.stringify(JSON.parse(sqlText), null, 2));
        message.success('已完成 JSON 格式化');
      } catch {
        message.info('当前变更载荷非标准 JSON 格式');
      }
      return;
    }
    if (!assetId) {
      setSqlText(formatSqlQuick(sqlText));
      message.success('已完成 SQL 格式化');
      return;
    }
    try {
      const res = await api.formatSql(assetId, { driver: selectedAsset?.driverKey, sql: sqlText });
      setSqlText(res.formattedSql || formatSqlQuick(sqlText));
      message.success('已完成 SQL 格式化');
    } catch {
      setSqlText(formatSqlQuick(sqlText));
      message.success('已完成 SQL 格式化');
    }
  };

  const runPrecheck = async (): Promise<{
    policy: PolicyCheckResponse | null;
    impact: TicketImpactReport | null;
    objectDiffs: ObjectDiffItem[] | null;
    blocked: boolean;
  }> => {
    if (!assetId || !sqlText.trim() || !isSqlEngine) {
      return { policy: null, impact: null, objectDiffs: ticketModalPrefill?.objectHints ?? null, blocked: false };
    }
    setPrechecking(true);
    setPrecheckAttempted(true);
    try {
      const [polResult, impResult] = await Promise.allSettled([
        api.checkSqlPolicy(assetId, {
          database: database || undefined,
          schema: schema || undefined,
          sql: sqlText
        }),
        api.previewTicketImpact({
          assetId,
          database: database || undefined,
          schema: schema || undefined,
          sql: sqlText,
          objectDiffs: ticketModalPrefill?.objectHints
        })
      ]);
      if (polResult.status === 'rejected') {
        setPolicyPreview(null);
        setImpactPreview(null);
        setObjectDiffsPreview(null);
        showErrorModal({
          key: 'modal-ticket-precheck-err',
          title: '策略预检失败',
          error: polResult.reason,
          asset: selectedAsset || undefined
        });
        return { policy: null, impact: null, objectDiffs: null, blocked: true };
      }
      const pol = polResult.value;
      setPolicyPreview(pol);

      if (impResult.status === 'rejected') {
        setImpactPreview(null);
        setObjectDiffsPreview(null);
        showErrorModal({
          key: 'modal-ticket-impact-err',
          title: '拉取目标库对象原定义或影响面预估失败',
          error: impResult.reason,
          asset: selectedAsset || undefined
        });
        return { policy: pol, impact: null, objectDiffs: null, blocked: true };
      }
      const imp = impResult.value;
      const resolvedDiffs = mergeObjectDiffHints(imp?.objectDiffs ?? null, ticketModalPrefill?.objectHints) ?? null;
      setImpactPreview(imp);
      setObjectDiffsPreview(resolvedDiffs);
      if (!pol.allowed) {
        showErrorModal({
          key: 'modal-ticket-policy-block',
          title: 'SQL 策略预检阻断',
          error:
            [pol.summary || '', ...(pol.violations || []).map((v) => v.reason)]
              .filter(Boolean)
              .join('\n') || 'SQL 策略预检阻断，请修正高危语句后再提交',
          asset: selectedAsset || undefined
        });
        return { policy: pol, impact: imp, objectDiffs: resolvedDiffs, blocked: true };
      }
      return { policy: pol, impact: imp, objectDiffs: resolvedDiffs, blocked: false };
    } finally {
      setPrechecking(false);
    }
  };

  const handleSubmit = async () => {
    if (!title.trim() || !assetId) {
      message.warning('请填写工单标题与目标资产');
      return;
    }
    if (!sqlText.trim()) {
      message.warning('请填写变更脚本或命令内容');
      return;
    }

    let finalPolicy = policyPreview;
    let finalImpact = impactPreview;
    let finalObjectDiffs = objectDiffsPreview;
    if (isSqlEngine && (!finalPolicy || !finalImpact)) {
      const check = await runPrecheck();
      if (check.blocked) return;
      finalPolicy = check.policy;
      finalImpact = check.impact;
      finalObjectDiffs = check.objectDiffs;
    }
    const mergedObjectDiffs = isSqlEngine
      ? mergeObjectDiffHints(finalObjectDiffs, ticketModalPrefill?.objectHints)
      : ticketModalPrefill?.objectHints;

    setSubmitting(true);
    try {
      const payload = {
        database: database || undefined,
        schema: schema || undefined,
        sql: sqlText,
        exportFormat: kind === 'data_export' ? ('csv' as const) : undefined,
        exportRowCap: kind === 'data_export' ? exportCap : undefined,
        reason,
        impact: finalImpact || undefined,
        objectDiffs: mergedObjectDiffs,
        parentTicketId: ticketModalPrefill?.parentTicketId || undefined,
        parentTicketNo: ticketModalPrefill?.parentTicketNo || undefined
      };
      const created = await api.createTicket({
        ticketKind: kind,
        assetId,
        title: title.trim(),
        schema: schema || undefined,
        payload,
        payloadJson: payload,
        rollbackSql: finalPolicy?.rollbackPlan?.rollbackSql || ticketModalPrefill?.rollbackSql
      });
      setSubmittedTicket(created);
      void refreshPendingApprovalCount();
      message.success(`工单 ${created.ticketNo} 已提交审批`);
    } catch (err) {
      showErrorModal({
        key: 'modal-ticket-submit-err',
        title: '提交变更工单失败',
        error: err,
        asset: selectedAsset || undefined
      });
    } finally {
      setSubmitting(false);
    }
  };

  const handleViewDetail = () => {
    if (!submittedTicket) return;
    const idToOpen = submittedTicket.id;
    closeTicketModal();
    navigate('/tickets', { state: { openTicketId: idToOpen } });
  };

  return (
    <Modal
      title={submittedTicket ? '工单提交成功' : t('tickets.create')}
      open={open}
      onCancel={closeTicketModal}
      width={submittedTicket ? 540 : 820}
      footer={
        submittedTicket ? null : (
          <Space>
            <Button onClick={closeTicketModal}>取消</Button>
            <Button
              type="primary"
              icon={<SendOutlined />}
              loading={prechecking || submitting}
              onClick={() => void handleSubmit()}
            >
              {t('common.submit')}
            </Button>
          </Space>
        )
      }
      destroyOnClose
    >
      {submittedTicket ? (
        <Result
          status="success"
          title={`工单 ${submittedTicket.ticketNo} 已提交审批`}
          subTitle={`标题：${submittedTicket.title} · 已绑定审批流程并通知对应审批人`}
          extra={[
            <Button key="detail" type="primary" onClick={handleViewDetail}>
              查看审批详情
            </Button>,
            <Button key="stay" onClick={closeTicketModal}>
              留在当前页
            </Button>
          ]}
        />
      ) : (
        <Form layout="vertical">
          {ticketModalPrefill?.parentTicketId && (
            <Alert
              type="warning"
              showIcon
              style={{ marginBottom: 12 }}
              message={`修订重提来源工单：#${ticketModalPrefill.parentTicketNo || ticketModalPrefill.parentTicketId}`}
              description={
                ticketModalPrefill.previousRejectionRemark
                  ? `上次驳回意见：${ticketModalPrefill.previousRejectionRemark}`
                  : '提交后将生成新版本工单并保留关联修订记录'
              }
            />
          )}
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="工单类型" style={{ width: 190 }}>
              <Select
                value={kind}
                onChange={(v) => {
                  kindManuallyPicked.current = true;
                  setKind(v);
                }}
                options={[
                  { value: 'ddl_change', label: t('tickets.kind.ddl_change') },
                  { value: 'dml_change', label: t('tickets.kind.dml_change') },
                  { value: 'data_export', label: t('tickets.kind.data_export') }
                ]}
              />
            </Form.Item>
            <Form.Item label="目标资产" style={{ width: 340 }}>
              <Select
                showSearch
                optionFilterProp="searchLabel"
                value={assetId || undefined}
                onChange={(nextId) => {
                  const nextAsset = assets.find((a) => a.id === nextId);
                  setAssetId(nextId);
                  setDatabase(resolvePreferredDatabase(nextAsset) || '');
                  setSchema('');
                  setPolicyPreview(null);
                  setImpactPreview(null);
                  setObjectDiffsPreview(null);
                  setPrecheckAttempted(false);
                }}
                options={selectableAssets.map((a) => ({
                  value: a.id,
                  searchLabel: `${a.assetName} ${a.driverKey} ${a.envTier}`,
                  label: (
                    <Space size={6}>
                      <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
                      <EnvBadge env={a.envTier} />
                      <span>
                        {a.assetName} ({a.driverKey})
                      </span>
                    </Space>
                  )
                }))}
              />
            </Form.Item>
          </Space>

          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="目标数据库 (Database)" style={{ width: 250 }}>
              <Select
                showSearch
                allowClear
                loading={schemaLoading}
                placeholder="选择或输入数据库"
                value={database || undefined}
                onSearch={setDbSearch}
                onChange={(val) => {
                  setDatabase(val || '');
                  setSchema('');
                  setDbSearch('');
                  setPolicyPreview(null);
                  setImpactPreview(null);
                  setObjectDiffsPreview(null);
                  setPrecheckAttempted(false);
                }}
                options={dbSelectOptions}
              />
            </Form.Item>
            {isSqlEngine && (
              <Form.Item label="目标 Schema" style={{ width: 250 }}>
                <Select
                  showSearch
                  allowClear
                  loading={schemaLoading}
                  placeholder="选择或输入 Schema"
                  value={schema || undefined}
                  onSearch={setSchemaSearch}
                  onChange={(val) => {
                    setSchema(val || '');
                    setSchemaSearch('');
                    setPolicyPreview(null);
                    setImpactPreview(null);
                    setObjectDiffsPreview(null);
                    setPrecheckAttempted(false);
                  }}
                  options={schemaSelectOptions}
                />
              </Form.Item>
            )}
          </Space>

          <Form.Item label="工单标题" required>
            <Input
              value={title}
              onChange={(e) => setTitle(e.target.value)}
              placeholder="简述变更目的"
            />
          </Form.Item>

          <Form.Item
            label={
              <Space wrap>
                <span>{isSqlEngine ? 'SQL 脚本' : `${engineProfile.displayGroup} 变更命令 / 载荷`}</span>
                <Button
                  size="small"
                  icon={<CopyOutlined />}
                  onClick={() => {
                    void navigator.clipboard?.writeText(sqlText);
                    message.success('已复制变更内容');
                  }}
                >
                  复制
                </Button>
                {(isSqlEngine || isJsonEngine) && (
                  <Button
                    size="small"
                    icon={<FormatPainterOutlined />}
                    onClick={() => void handleFormatContent()}
                  >
                    格式化
                  </Button>
                )}
                {isSqlEngine && (
                  <Button
                    size="small"
                    icon={<SafetyCertificateOutlined />}
                    loading={prechecking}
                    onClick={() => void runPrecheck()}
                  >
                    策略预检与影响面分析
                  </Button>
                )}
              </Space>
            }
          >
            <div style={{ height: 185 }}>
              <CodeMirrorEditor
                value={sqlText}
                onChange={(nextVal) => {
                  setSqlText(nextVal);
                  setPolicyPreview(null);
                  setImpactPreview(null);
                  setObjectDiffsPreview(null);
                  setPrecheckAttempted(false);
                  if (!kindManuallyPicked.current && (kind === 'ddl_change' || kind === 'dml_change')) {
                    setKind(inferChangeTicketKind(nextVal, selectedAsset?.driverKey));
                  }
                }}
                language={isJsonEngine ? 'json' : isSqlEngine ? 'sql' : 'text'}
                dialect={selectedAsset?.driverKey}
              />
            </div>
          </Form.Item>

          {(() => {
            const suggestedKind = detectSqlKindMismatch(kind, sqlText, selectedAsset?.driverKey);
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
                      kindManuallyPicked.current = false;
                      setKind(suggestedKind);
                    }}
                  >
                    {suggestedKind === 'ddl_change' ? '切换为 DDL 结构变更' : '切换为数据变更'}
                  </Button>
                }
              />
            );
          })()}

          {kind === 'data_export' && (
            <Form.Item label="申请导出行数上限">
              <InputNumber
                min={100}
                max={500000}
                value={exportCap}
                onChange={(v) => setExportCap(v || 5000)}
              />
            </Form.Item>
          )}

          <Form.Item label="变更说明 / 业务依据">
            <Input.TextArea
              rows={2}
              value={reason}
              onChange={(e) => setReason(e.target.value)}
              placeholder="说明变更背景、影响范围或回滚计划"
            />
          </Form.Item>

          {policyPreview && (
            <Alert
              type={policyPreview.allowed ? (policyPreview.violations.length > 0 ? 'warning' : 'success') : 'error'}
              showIcon
              style={{ marginBottom: 10 }}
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

          {impactPreview && (
            <Alert
              type={impactPreview.hasMissingWhere ? 'warning' : 'info'}
              showIcon
              style={{ marginBottom: (objectDiffsPreview ?? ticketModalPrefill?.objectHints)?.length ? 10 : 0 }}
              message={
                <Space wrap size={8}>
                  <span>
                    影响行数预估：~{impactPreview.totalAffectedRows} 行
                    {impactPreview.exactCount ? ' (精确)' : ' (估算)'}
                  </span>
                  {impactPreview.hasMissingWhere && <Tag color="error">存在无 WHERE 条件变更</Tag>}
                </Space>
              }
              description={
                impactPreview.warnings.length > 0
                  ? impactPreview.warnings.join('；')
                  : undefined
              }
            />
          )}

          {(() => {
            const visibleDiffs = precheckAttempted
              ? objectDiffsPreview
              : (objectDiffsPreview ?? ticketModalPrefill?.objectHints);
            if (!visibleDiffs?.length) return null;
            return <TicketObjectDiffCard objectDiffs={visibleDiffs} compact />;
          })()}
        </Form>
      )}
    </Modal>
  );
};
