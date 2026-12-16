import React, { useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Drawer,
  Input,
  Modal,
  Select,
  Space,
  Tabs,
  Tag,
  Tree,
  Typography,
  message
} from 'antd';
import type { DataNode } from 'antd/es/tree';
import {
  CaretRightOutlined,
  CodeOutlined,
  DatabaseOutlined,
  DownloadOutlined,
  FileSearchOutlined,
  FolderOpenOutlined,
  PlusOutlined,
  SafetyCertificateOutlined,
  SendOutlined,
  TableOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type { PolicyCheckResponse, QueryResultResponse, SchemaResponse } from '../types/api';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor, formatJsonQuick, formatSqlQuick, type CodeLanguage } from '../components/CodeMirrorEditor';
import { VirtualResultGrid } from '../components/VirtualResultGrid';
import { HexViewer } from '../components/HexViewer';

interface QueryTabItem {
  key: string;
  title: string;
  sql: string;
}

const DRAFT_STORAGE_KEY = 'quesail_workbench_tabs_v1';

function detectCellLang(colName: string, colType: string, value: string): CodeLanguage | 'hex' {
  const t = colType.toLowerCase();
  const n = colName.toLowerCase();
  const v = value.trim();
  if (t.includes('byte') || t.includes('blob') || t.includes('binary') || /^0x[0-9a-f]+$/i.test(v)) return 'hex';
  if (t.includes('json') || n.includes('json') || v.startsWith('{') || v.startsWith('[')) return 'json';
  if (t.includes('xml') || n.includes('xml') || v.startsWith('<')) return 'xml';
  if (n.includes('yaml') || n.includes('yml') || (v.includes(':') && v.includes('\n'))) return 'yaml';
  return 'text';
}

export const WorkbenchPage: React.FC = () => {
  const navigate = useNavigate();
  const { assets, activeAssetId, setActiveAssetId, envPolicies, themeSpec } = useApp();
  const { t } = useI18n();

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === activeAssetId) || dbAssets[0] || null,
    [dbAssets, activeAssetId]
  );

  const [schema, setSchema] = useState<SchemaResponse | null>(null);
  const [selectedDb, setSelectedDb] = useState<string | undefined>(undefined);
  const [treeSearch, setTreeSearch] = useState('');

  const [tabs, setTabs] = useState<QueryTabItem[]>(() => {
    try {
      const saved = localStorage.getItem(DRAFT_STORAGE_KEY);
      if (saved) {
        const parsed = JSON.parse(saved) as QueryTabItem[];
        if (Array.isArray(parsed) && parsed.length > 0) return parsed;
      }
    } catch {
      // ignore
    }
    return [
      {
        key: 'tab-1',
        title: '查询 1',
        sql: "-- Quesail Web SQL Workbench\nSELECT id, order_no, customer_phone, email, status, amount_cents, meta_json, body_xml, ext_yaml, raw_payload\nFROM public.orders\nORDER BY id DESC\nLIMIT 100;"
      }
    ];
  });
  const [activeTabKey, setActiveTabKey] = useState<string>(tabs[0].key);
  const [selectedSql, setSelectedSql] = useState('');
  const [running, setRunning] = useState(false);
  const [result, setResult] = useState<QueryResultResponse | null>(null);
  const [policyReport, setPolicyReport] = useState<PolicyCheckResponse | null>(null);
  const [policyModalOpen, setPolicyModalOpen] = useState(false);

  const [inspectedCell, setInspectedCell] = useState<{
    column: string;
    columnType: string;
    value: string;
    rowIndex: number;
  } | null>(null);
  const [inspectTab, setInspectTab] = useState<string>('json');

  useEffect(() => {
    localStorage.setItem(DRAFT_STORAGE_KEY, JSON.stringify(tabs));
  }, [tabs]);

  useEffect(() => {
    if (!selectedAsset) return;
    let active = true;
    (async () => {
      try {
        const sc = await api.getWorkbenchSchema(selectedAsset.id);
        if (active) {
          setSchema(sc);
          setSelectedDb(selectedAsset.dbName || sc.databases[0]);
        }
      } catch (err) {
        if (active) message.error(err instanceof Error ? err.message : '加载对象目录失败');
      }
    })();
    return () => {
      active = false;
    };
  }, [selectedAsset]);

  const activeTab = useMemo(
    () => tabs.find((x) => x.key === activeTabKey) || tabs[0],
    [tabs, activeTabKey]
  );

  const updateActiveSql = (nextSql: string) => {
    setTabs((prev) => prev.map((tb) => (tb.key === activeTab.key ? { ...tb, sql: nextSql } : tb)));
  };

  const schemaCompletionMap = useMemo(() => {
    const map: Record<string, string[]> = {};
    schema?.tables.forEach((tb) => {
      map[`${tb.schema}.${tb.name}`] = tb.columns.map((c) => c.name);
      map[tb.name] = tb.columns.map((c) => c.name);
    });
    return map;
  }, [schema]);

  const treeData = useMemo<DataNode[]>(() => {
    if (!schema) return [];
    const q = treeSearch.trim().toLowerCase();
    const bySchema = new Map<string, typeof schema.tables>();
    schema.tables.forEach((tb) => {
      if (q && !tb.name.toLowerCase().includes(q) && !tb.columns.some((c) => c.name.toLowerCase().includes(q))) {
        return;
      }
      const list = bySchema.get(tb.schema) || [];
      list.push(tb);
      bySchema.set(tb.schema, list);
    });

    return Array.from(bySchema.entries()).map(([scName, tables]) => ({
      key: `schema:${scName}`,
      title: scName,
      icon: <FolderOpenOutlined />,
      children: tables.map((tb) => ({
        key: `table:${scName}.${tb.name}`,
        title: (
          <Space size={4}>
            <span>{tb.name}</span>
            {tb.comment && (
              <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                {tb.comment}
              </Typography.Text>
            )}
          </Space>
        ),
        icon: <TableOutlined />,
        children: tb.columns.map((col) => ({
          key: `col:${scName}.${tb.name}.${col.name}`,
          title: (
            <Space size={6}>
              <span className="qs-mono" style={{ fontSize: 12 }}>{col.name}</span>
              <Typography.Text type="secondary" style={{ fontSize: 11 }}>{col.type}</Typography.Text>
              {col.primaryKey && <Tag color="gold" style={{ fontSize: 10, lineHeight: '14px', margin: 0 }}>PK</Tag>}
            </Space>
          ),
          isLeaf: true
        }))
      }))
    }));
  }, [schema, treeSearch]);

  const handleRun = async (useSelection: boolean) => {
    if (!selectedAsset) return;
    const sqlToRun = (useSelection && selectedSql.trim() ? selectedSql : activeTab.sql).trim();
    if (!sqlToRun) {
      message.warning('请输入 SQL 语句');
      return;
    }
    setRunning(true);
    try {
      const res = await api.runWorkbenchQuery(selectedAsset.id, {
        database: selectedDb,
        sql: sqlToRun,
        maxRows: 1000
      });
      setResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '查询执行失败');
    } finally {
      setRunning(false);
    }
  };

  const handlePolicyCheck = async () => {
    if (!selectedAsset) return;
    const sqlToCheck = (selectedSql.trim() || activeTab.sql).trim();
    if (!sqlToCheck) return;
    try {
      const rep = await api.policyCheck(selectedAsset.id, { database: selectedDb, sql: sqlToCheck });
      setPolicyReport(rep);
      setPolicyModalOpen(true);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '策略预检失败');
    }
  };

  const handleExport = (fmt: 'csv' | 'json') => {
    if (!result || result.rows.length === 0) {
      message.warning('暂无可导出的查询结果');
      return;
    }
    const policy = envPolicies.find((p) => p.envTier === (selectedAsset?.envTier === 'staging' ? 'prod' : selectedAsset?.envTier));
    if (policy && result.rows.length > policy.exportRowCap) {
      Modal.confirm({
        title: '超出免审导出行数阈值',
        content: `当前环境 (${selectedAsset?.envTier}) 直接导出上限为 ${policy.exportRowCap} 行，建议转为「数据导出工单」审批下载。`,
        okText: '转导出工单',
        onOk: () => navigate('/tickets', { state: { prefillSql: activeTab.sql, assetId: selectedAsset?.id, kind: 'data_export' } })
      });
      return;
    }

    let content = '';
    if (fmt === 'json') {
      const objects = result.rows.map((r) => {
        const o: Record<string, unknown> = {};
        result.columns.forEach((c, idx) => {
          o[c] = r[idx];
        });
        return o;
      });
      content = JSON.stringify(objects, null, 2);
    } else {
      const esc = (v: unknown) => `"${String(v ?? '').replace(/"/g, '""')}"`;
      content = [
        result.columns.map(esc).join(','),
        ...result.rows.map((r) => r.map(esc).join(','))
      ].join('\n');
    }

    const blob = new Blob([content], { type: fmt === 'json' ? 'application/json' : 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-export-${Date.now()}.${fmt}`;
    a.click();
    URL.revokeObjectURL(url);
    message.success(`已导出 ${result.rows.length} 行 (${fmt.toUpperCase()})`);
  };

  const openInspector = (cell: { column: string; columnType: string; value: string; rowIndex: number }) => {
    setInspectedCell(cell);
    const detected = detectCellLang(cell.column, cell.columnType, cell.value);
    setInspectTab(detected);
  };

  return (
    <ProdWatermarkGuard asset={selectedAsset}>
      <div style={{ display: 'flex', gap: 12, flex: 1, minHeight: 0, height: '100%' }}>
        {/* Left Schema Tree */}
        <div
          className="qs-panel-card"
          style={{ width: 270, display: 'flex', flexDirection: 'column', padding: 10, flexShrink: 0 }}
        >
          <Space direction="vertical" style={{ width: '100%', marginBottom: 8 }} size={6}>
            <Space style={{ width: '100%', justifyContent: 'space-between' }}>
              <Typography.Text strong>{t('workbench.schemaTree')}</Typography.Text>
              {selectedAsset && <EnvBadge env={selectedAsset.envTier} />}
            </Space>
            <Select
              size="small"
              style={{ width: '100%' }}
              value={selectedAsset?.id}
              onChange={(id) => setActiveAssetId(id)}
              options={dbAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            {schema && schema.databases.length > 0 && (
              <Select
                size="small"
                style={{ width: '100%' }}
                value={selectedDb}
                onChange={setSelectedDb}
                prefix={<DatabaseOutlined />}
                options={schema.databases.map((d) => ({ value: d, label: d }))}
              />
            )}
            <Input
              size="small"
              placeholder="过滤表或列名"
              value={treeSearch}
              onChange={(e) => setTreeSearch(e.target.value)}
              allowClear
            />
          </Space>
          <div style={{ flex: 1, overflow: 'auto' }}>
            <Tree
              showIcon
              defaultExpandAll
              treeData={treeData}
              onDoubleClick={(_, node) => {
                const k = String(node.key);
                if (k.startsWith('table:')) {
                  const tbl = k.slice('table:'.length);
                  updateActiveSql(`${activeTab.sql}\nSELECT * FROM ${tbl} LIMIT 100;`);
                }
              }}
            />
          </div>
        </div>

        {/* Right Editor & Results */}
        <div style={{ flex: 1, display: 'flex', flexDirection: 'column', gap: 10, minWidth: 0, minHeight: 0 }}>
          {selectedAsset && (selectedAsset.readOnly || selectedAsset.envTier === 'prod') && (
            <Alert
              type="info"
              showIcon
              message={t('workbench.readOnlyNotice')}
              style={{ padding: '6px 12px' }}
            />
          )}

          {/* Toolbar & Tabs */}
          <div className="qs-panel-card" style={{ padding: 10, display: 'flex', flexDirection: 'column', gap: 8 }}>
            <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
              <Space wrap>
                <Button
                  type="primary"
                  icon={<CaretRightOutlined />}
                  loading={running}
                  onClick={() => handleRun(false)}
                >
                  {t('workbench.runSql')}
                </Button>
                <Button
                  icon={<CodeOutlined />}
                  disabled={!selectedSql.trim()}
                  onClick={() => handleRun(true)}
                >
                  {t('workbench.runSelected')}
                </Button>
                <Button onClick={() => updateActiveSql(formatSqlQuick(activeTab.sql))}>
                  {t('workbench.formatSql')}
                </Button>
                <Button onClick={() => updateActiveSql(formatJsonQuick(activeTab.sql))}>
                  {t('workbench.formatJson')}
                </Button>
                <Button icon={<SafetyCertificateOutlined />} onClick={handlePolicyCheck}>
                  {t('workbench.policyCheck')}
                </Button>
                <Button
                  icon={<SendOutlined />}
                  onClick={() =>
                    navigate('/tickets', {
                      state: { prefillSql: activeTab.sql, assetId: selectedAsset?.id, kind: 'sql_change' }
                    })
                  }
                >
                  {t('workbench.submitTicket')}
                </Button>
              </Space>

              <Space>
                <Button icon={<DownloadOutlined />} onClick={() => handleExport('csv')}>
                  {t('workbench.exportCsv')}
                </Button>
                <Button icon={<DownloadOutlined />} onClick={() => handleExport('json')}>
                  {t('workbench.exportJson')}
                </Button>
              </Space>
            </div>

            <Tabs
              type="editable-card"
              size="small"
              activeKey={activeTab.key}
              onChange={setActiveTabKey}
              onEdit={(targetKey, action) => {
                if (action === 'add') {
                  const nextKey = `tab-${Date.now()}`;
                  setTabs((prev) => [
                    ...prev,
                    { key: nextKey, title: `查询 ${prev.length + 1}`, sql: 'SELECT 1;' }
                  ]);
                  setActiveTabKey(nextKey);
                } else if (action === 'remove' && tabs.length > 1) {
                  const next = tabs.filter((tb) => tb.key !== targetKey);
                  setTabs(next);
                  if (activeTabKey === targetKey) setActiveTabKey(next[0].key);
                }
              }}
              addIcon={<PlusOutlined />}
              items={tabs.map((tb) => ({
                key: tb.key,
                label: tb.title,
                closable: tabs.length > 1
              }))}
              style={{ marginBottom: 0 }}
            />

            <div style={{ height: 220 }}>
              <CodeMirrorEditor
                value={activeTab.sql}
                onChange={updateActiveSql}
                onSelectionChange={setSelectedSql}
                language="sql"
                dialect={selectedAsset?.driverKey}
                schemaTables={schemaCompletionMap}
              />
            </div>
          </div>

          {/* Result Grid */}
          <div
            className="qs-panel-card"
            style={{ flex: 1, minHeight: 240, padding: 10, display: 'flex', flexDirection: 'column', gap: 8 }}
          >
            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
              <Space>
                <Typography.Text strong>查询结果网格</Typography.Text>
                {result && (
                  <>
                    <Tag>{t('workbench.rowsInfo', { rows: result.rows.length, ms: result.elapsedMs })}</Tag>
                    {Boolean(result.maskedCount) && (
                      <Tag color="purple">{t('workbench.maskedInfo', { count: result.maskedCount || 0 })}</Tag>
                    )}
                    {result.appliedEnvPolicy && <Tag color="blue">{result.appliedEnvPolicy}</Tag>}
                  </>
                )}
              </Space>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                点击任意单元格可在右侧抽屉进行 JSON / XML / YAML / Hex 结构化检视
              </Typography.Text>
            </div>

            <div style={{ flex: 1, minHeight: 0 }}>
              <VirtualResultGrid result={result} onInspectCell={openInspector} />
            </div>
          </div>
        </div>
      </div>

      {/* Cell Inspector Drawer */}
      <Drawer
        title={
          <Space>
            <FileSearchOutlined />
            <span>{t('workbench.inspectorTitle')}</span>
            {inspectedCell && <Tag className="qs-mono">{inspectedCell.column}</Tag>}
          </Space>
        }
        width={620}
        open={Boolean(inspectedCell)}
        onClose={() => setInspectedCell(null)}
      >
        {inspectedCell && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Space>
              <Tag>Row #{inspectedCell.rowIndex + 1}</Tag>
              <Tag color="blue">{inspectedCell.columnType}</Tag>
              <Button
                size="small"
                onClick={() => {
                  navigator.clipboard?.writeText(inspectedCell.value);
                  message.success('已复制单元格内容');
                }}
              >
                复制内容
              </Button>
            </Space>

            <Tabs
              activeKey={inspectTab}
              onChange={setInspectTab}
              items={[
                {
                  key: 'json',
                  label: 'JSON',
                  children: (
                    <div style={{ height: 440 }}>
                      <CodeMirrorEditor
                        value={formatJsonQuick(inspectedCell.value)}
                        language="json"
                        readOnly
                      />
                    </div>
                  )
                },
                {
                  key: 'xml',
                  label: 'XML',
                  children: (
                    <div style={{ height: 440 }}>
                      <CodeMirrorEditor value={inspectedCell.value} language="xml" readOnly />
                    </div>
                  )
                },
                {
                  key: 'yaml',
                  label: 'YAML',
                  children: (
                    <div style={{ height: 440 }}>
                      <CodeMirrorEditor value={inspectedCell.value} language="yaml" readOnly />
                    </div>
                  )
                },
                {
                  key: 'hex',
                  label: 'Hex 三栏检视',
                  children: <HexViewer rawValue={inspectedCell.value} />
                },
                {
                  key: 'text',
                  label: '纯文本',
                  children: (
                    <div style={{ height: 440 }}>
                      <CodeMirrorEditor value={inspectedCell.value} language="text" readOnly />
                    </div>
                  )
                }
              ]}
            />
          </Space>
        )}
      </Drawer>

      {/* Policy Check Modal */}
      <Modal
        title="SQL 策略预检与逆向回滚预览 (sql_policy_guard)"
        open={policyModalOpen}
        onCancel={() => setPolicyModalOpen(false)}
        width={720}
        footer={[
          <Button key="close" onClick={() => setPolicyModalOpen(false)}>
            {t('common.close')}
          </Button>,
          <Button
            key="ticket"
            type="primary"
            onClick={() => {
              setPolicyModalOpen(false);
              navigate('/tickets', {
                state: {
                  prefillSql: activeTab.sql,
                  rollbackSql: policyReport?.rollbackPlan?.rollbackSql,
                  assetId: selectedAsset?.id,
                  kind: 'sql_change'
                }
              });
            }}
          >
            {t('workbench.submitTicket')}
          </Button>
        ]}
      >
        {policyReport && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Alert
              type={policyReport.allowed ? (policyReport.violations.length > 0 ? 'warning' : 'success') : 'error'}
              showIcon
              message={`判定结果: ${policyReport.effectiveAction.toUpperCase()} — ${policyReport.summary}`}
            />
            {policyReport.violations.map((v, i) => (
              <div
                key={i}
                style={{
                  padding: 10,
                  borderRadius: 6,
                  border: `1px solid ${themeSpec.colors.border}`,
                  background: themeSpec.colors.bgSubtle
                }}
              >
                <Space>
                  <Tag color={v.action === 'block' ? 'red' : 'orange'}>{v.ruleId}</Tag>
                  <Typography.Text strong>Line {v.line}</Typography.Text>
                </Space>
                <div style={{ marginTop: 4 }}>{v.reason}</div>
                <div className="qs-mono" style={{ fontSize: 12, marginTop: 4, color: themeSpec.colors.textMuted }}>
                  {v.statementPreview}
                </div>
              </div>
            ))}

            {policyReport.rollbackPlan && (
              <div>
                <Typography.Text strong>PreChangeRollbackPlan 逆向回滚脚本预览：</Typography.Text>
                <div style={{ height: 150, marginTop: 6 }}>
                  <CodeMirrorEditor value={policyReport.rollbackPlan.rollbackSql} language="sql" readOnly />
                </div>
              </div>
            )}
          </Space>
        )}
      </Modal>
    </ProdWatermarkGuard>
  );
};
