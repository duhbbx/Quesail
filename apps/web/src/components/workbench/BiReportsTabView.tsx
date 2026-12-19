import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Select,
  Space,
  Statistic,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  BarChartOutlined,
  DeleteOutlined,
  EditOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  ShareAltOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, BIReport, BIReportParamDef, BIReportRunResult, QueryResultSet } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { ResultChartView } from './ResultChartView';
import { BiDashboardCanvasTab } from './BiDashboardCanvasTab';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';

interface BiReportsTabViewProps {
  dbAssets: AssetItem[];
  defaultAssetId?: string;
}

export const BiReportsTabView: React.FC<BiReportsTabViewProps> = ({ dbAssets, defaultAssetId }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [reports, setReports] = useState<BIReport[]>([]);
  const [loading, setLoading] = useState(false);
  const [selectedId, setSelectedId] = useState<string>('');
  const [paramValues, setParamValues] = useState<Record<string, string>>({});
  const [running, setRunning] = useState(false);
  const [runResult, setRunResult] = useState<BIReportRunResult | null>(null);

  const [editOpen, setEditOpen] = useState(false);
  const [editingReport, setEditingReport] = useState<BIReport | null>(null);
  const [saving, setSaving] = useState(false);
  const [sqlDraft, setSqlDraft] = useState('');
  const [form] = Form.useForm();

  const loadReports = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listBIReports();
      setReports(res.items || []);
      if (!selectedId && res.items.length > 0) {
        setSelectedId(res.items[0].id);
      }
    } catch (err) {
      showErrorModal({ key: 'bi-load', title: '加载轻报表看板失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [selectedId]);

  useEffect(() => {
    void loadReports();
  }, [loadReports]);

  const activeReport = useMemo(
    () => reports.find((r) => r.id === selectedId) || reports[0] || null,
    [reports, selectedId]
  );

  useEffect(() => {
    if (!activeReport) return;
    const defaults: Record<string, string> = {};
    (activeReport.params || []).forEach((p) => {
      if (p.defaultValue !== undefined) defaults[p.name] = p.defaultValue;
    });
    setParamValues(defaults);
    setRunResult(null);
  }, [activeReport?.id]);

  const handleRun = useCallback(
    async (report?: BIReport | null) => {
      const target = report || activeReport;
      if (!target) return;
      setRunning(true);
      try {
        const res = await api.runBIReport(target.id, paramValues);
        setRunResult(res);
      } catch (err) {
        showErrorModal({ key: `bi-run:${target.id}`, title: `执行报表 ${target.reportName} 失败`, error: err });
      } finally {
        setRunning(false);
      }
    },
    [activeReport, paramValues]
  );

  useEffect(() => {
    if (!activeReport || !activeReport.refreshSec || activeReport.refreshSec <= 0) return;
    const timer = window.setInterval(() => {
      void handleRun(activeReport);
    }, Math.max(5, activeReport.refreshSec) * 1000);
    return () => window.clearInterval(timer);
  }, [activeReport, handleRun]);

  const openCreateModal = () => {
    setEditingReport(null);
    const aid = defaultAssetId || dbAssets[0]?.id || '';
    const defaultSql = 'SELECT status, COUNT(*) AS cnt FROM orders WHERE status = {{status}} GROUP BY status;';
    setSqlDraft(defaultSql);
    form.setFieldsValue({
      reportName: '',
      description: '',
      assetId: aid,
      databaseName: dbAssets.find((a) => a.id === aid)?.dbName || '',
      chartKind: 'bar',
      refreshSec: 0,
      isShared: true,
      paramsJson: JSON.stringify([{ name: 'status', label: '订单状态', kind: 'text', defaultValue: 'paid' }], null, 2)
    });
    setEditOpen(true);
  };

  const openEditModal = (r: BIReport) => {
    setEditingReport(r);
    setSqlDraft(r.sqlText);
    form.setFieldsValue({
      reportName: r.reportName,
      description: r.description || '',
      assetId: r.assetId,
      databaseName: r.databaseName || '',
      chartKind: r.chartKind || 'bar',
      refreshSec: r.refreshSec || 0,
      isShared: r.isShared,
      paramsJson: JSON.stringify(r.params || [], null, 2)
    });
    setEditOpen(true);
  };

  const handleSave = async () => {
    try {
      const vals = await form.validateFields();
      let parsedParams: BIReportParamDef[] = [];
      if (vals.paramsJson && String(vals.paramsJson).trim()) {
        parsedParams = JSON.parse(String(vals.paramsJson)) as BIReportParamDef[];
      }
      setSaving(true);
      const res = await api.saveBIReport({
        id: editingReport?.id,
        reportName: vals.reportName,
        description: vals.description,
        assetId: vals.assetId,
        databaseName: vals.databaseName,
        sqlText: sqlDraft,
        chartKind: vals.chartKind,
        refreshSec: Number(vals.refreshSec || 0),
        isShared: Boolean(vals.isShared),
        params: parsedParams
      });
      message.success('已保存轻报表看板');
      setEditOpen(false);
      setSelectedId(res.item.id);
      await loadReports();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'bi-save', title: '保存轻报表失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const chartResultSet = useMemo<QueryResultSet | null>(() => {
    if (!runResult) return null;
    return {
      columns: runResult.columns || [],
      columnTypes: runResult.columnTypes || [],
      rows: (runResult.rows || []) as Array<Array<string | number | boolean | null>>,
      affectedRows: 0,
      elapsedMs: runResult.elapsedMs,
      truncated: runResult.truncated
    };
  }, [runResult]);

  const tableColumns = useMemo(
    () =>
      (runResult?.columns || []).map((col, idx) => ({
        title: col,
        key: col,
        render: (_: unknown, row: unknown[]) => {
          const val = row[idx];
          return val === null || val === undefined ? (
            <Typography.Text type="secondary">NULL</Typography.Text>
          ) : (
            <span className="qs-mono">{String(val)}</span>
          );
        }
      })),
    [runResult?.columns]
  );

  return (
    <div className="qs-flat-pane" style={{ padding: 12, gap: 12, overflow: 'auto' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <BarChartOutlined style={{ color: c.accent }} />
            <span>参数化轻报表与团队看板 (Mini BI)</span>
            <Tag style={{ margin: 0 }}>{reports.length} 个看板</Tag>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadReports()}>
              刷新
            </Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              新建报表
            </Button>
          </Space>
        }
      >
        <Space wrap size={8}>
          {reports.map((r) => (
            <Button
              key={r.id}
              size="small"
              type={activeReport?.id === r.id ? 'primary' : 'default'}
              onClick={() => setSelectedId(r.id)}
            >
              {r.reportName}
            </Button>
          ))}
          {reports.length === 0 && !loading && (
            <Typography.Text type="secondary">暂无保存的参数化报表，点击右上角「新建报表」即可快速创建。</Typography.Text>
          )}
        </Space>
      </Card>

      {activeReport ? (
        <Card
          size="small"
          title={
            <Space size={8} wrap>
              <span>{activeReport.reportName}</span>
              <Tag color="blue">{activeReport.assetName || activeReport.assetId}</Tag>
              <Tag>{activeReport.chartKind}</Tag>
              {activeReport.refreshSec > 0 && <Tag color="green">每 {activeReport.refreshSec}s 自动刷新</Tag>}
              {activeReport.isShared && <Tag color="purple">团队共享</Tag>}
            </Space>
          }
          extra={
            <Space size={6}>
              {activeReport.isShared && activeReport.shareToken && (
                <Button
                  size="small"
                  icon={<ShareAltOutlined />}
                  onClick={async () => {
                    const shareUrl = `${window.location.origin}/api/v1/reports/shared/${activeReport.shareToken}`;
                    try {
                      await navigator.clipboard.writeText(shareUrl);
                      message.success('已复制共享只读报表接口地址');
                    } catch {
                      message.info(shareUrl);
                    }
                  }}
                >
                  复制共享链接
                </Button>
              )}
              <Button size="small" icon={<EditOutlined />} onClick={() => openEditModal(activeReport)}>
                编辑
              </Button>
              <Popconfirm
                title="确认删除该报表?"
                onConfirm={async () => {
                  await api.deleteBIReport(activeReport.id);
                  message.success('已删除轻报表');
                  setSelectedId('');
                  await loadReports();
                }}
              >
                <Button size="small" danger icon={<DeleteOutlined />} />
              </Popconfirm>
            </Space>
          }
        >
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Space wrap size={8}>
              {(activeReport.params || []).map((p) => (
                <Space key={p.name} size={4}>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {p.label || p.name}:
                  </Typography.Text>
                  <Input
                    size="small"
                    style={{ width: 150 }}
                    placeholder={`{{${p.name}}}`}
                    value={paramValues[p.name] ?? ''}
                    onChange={(e) => setParamValues((prev) => ({ ...prev, [p.name]: e.target.value }))}
                  />
                </Space>
              ))}
              <Button
                size="small"
                type="primary"
                icon={<PlayCircleOutlined />}
                loading={running}
                onClick={() => void handleRun()}
              >
                运行报表
              </Button>
            </Space>

            {runResult ? (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Space size={16} wrap>
                  <Statistic title="返回行数" value={runResult.rows.length} />
                  <Statistic title="执行耗时 (ms)" value={runResult.elapsedMs} />
                  <Statistic title="脱敏单元格" value={runResult.maskCount} />
                  {activeReport.chartKind === 'kpi' && runResult.rows[0] && (
                    <Statistic
                      title={runResult.columns[0] || '核心指标'}
                      value={String(runResult.rows[0][0] ?? '-')}
                    />
                  )}
                </Space>

                {runResult.maskCount > 0 && (
                  <Alert
                    type="info"
                    showIcon
                    message={`已按当前角色自动对 ${runResult.maskCount} 个敏感字段值执行动态脱敏`}
                  />
                )}

                {activeReport.chartKind !== 'table' && chartResultSet && chartResultSet.rows.length > 0 && (
                  <div
                    style={{
                      height: 300,
                      border: `1px solid ${c.borderSubtle}`,
                      borderRadius: 6,
                      overflow: 'hidden',
                      display: 'flex',
                      flexDirection: 'column'
                    }}
                  >
                    <ResultChartView resultSet={chartResultSet} />
                  </div>
                )}

                <Table
                  rowKey={(_, idx) => String(idx)}
                  size="small"
                  pagination={{ pageSize: 10 }}
                  dataSource={runResult.rows}
                  columns={tableColumns}
                  scroll={{ x: 'max-content' }}
                />
              </Space>
            ) : (
              <Empty description="填写参数后点击「运行报表」渲染图表与受脱敏保护的结果网格" />
            )}
          </Space>
        </Card>
      ) : null}

      <Modal
        title={editingReport ? `编辑轻报表 · ${editingReport.reportName}` : '新建参数化轻报表'}
        open={editOpen}
        onCancel={() => setEditOpen(false)}
        onOk={() => void handleSave()}
        confirmLoading={saving}
        width={720}
      >
        <Form form={form} layout="vertical">
          <Form.Item label="报表名称" name="reportName" rules={[{ required: true, message: '请输入报表名称' }]}>
            <Input placeholder="每日订单渠道分布" />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="目标数据源" name="assetId" rules={[{ required: true }]} style={{ flex: 1 }}>
              <AssetSelect assets={dbAssets} showEnv={false} />
            </Form.Item>
            <Form.Item label="目标数据库" name="databaseName" style={{ width: 160 }}>
              <Input placeholder="appdb" />
            </Form.Item>
            <Form.Item label="视图类型" name="chartKind" style={{ width: 130 }}>
              <Select
                options={[
                  { value: 'bar', label: '柱状图' },
                  { value: 'line', label: '折线图' },
                  { value: 'area', label: '面积图' },
                  { value: 'pie', label: '饼图' },
                  { value: 'kpi', label: '指标卡 (KPI)' },
                  { value: 'table', label: '仅数据表' }
                ]}
              />
            </Form.Item>
          </Space>
          <Form.Item label="只读查询 SQL（支持 {{param}} 参数占位符）" required>
            <div style={{ height: 150, border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
              <CodeMirrorEditor value={sqlDraft} language="sql" onChange={setSqlDraft} />
            </div>
          </Form.Item>
          <Form.Item label="参数定义 JSON（kind: text | number | date）" name="paramsJson">
            <Input.TextArea rows={4} className="qs-mono" />
          </Form.Item>
          <Space size={24}>
            <Form.Item label="自动刷新间隔 (秒, 0 为手动)" name="refreshSec">
              <InputNumber min={0} max={3600} />
            </Form.Item>
            <Form.Item label="开启团队共享链接" name="isShared" valuePropName="checked">
              <Switch />
            </Form.Item>
          </Space>
        </Form>
      </Modal>
      <div style={{ marginTop: 16 }}>
        <BiDashboardCanvasTab dbAssets={dbAssets} defaultAssetId={defaultAssetId} />
      </div>
    </div>
  );
};
