import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Empty,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Row,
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
  DeleteOutlined,
  EditOutlined,
  ExperimentOutlined,
  PlusOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined,
  ScanOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';
import { PiiScanModal } from './PiiScanModal';
import type { AssetItem, PiiAutoScanConfig, RoleItem, SensitiveColumnTag } from '../../types/api';

const CATEGORY_OPTIONS = [
  { value: 'phone', label: '手机号 (phone)' },
  { value: 'id_card', label: '身份证/证件号 (id_card)' },
  { value: 'email', label: '电子邮箱 (email)' },
  { value: 'bank_card', label: '银行卡号 (bank_card)' },
  { value: 'credential', label: '密钥与口令 (credential)' },
  { value: 'name', label: '个人姓名 (name)' },
  { value: 'address', label: '详细地址 (address)' },
  { value: 'financial', label: '薪酬财务 (financial)' },
  { value: 'custom', label: '自定义 (custom)' }
];

const ALGO_OPTIONS = [
  { value: 'phone', label: '手机号保留前3后4' },
  { value: 'id_card', label: '证件号保留前6后4' },
  { value: 'email', label: '邮箱保留前缀与域名' },
  { value: 'bank_card', label: '银行卡保留前4后4' },
  { value: 'name', label: '姓名仅保留首字' },
  { value: 'keep_ends', label: '自定义保留首尾字符' },
  { value: 'redact_full', label: '全量星号遮蔽 (******)' },
  { value: 'hash_sha256', label: '不可逆 SHA-256 摘要' },
  { value: 'nullify', label: '替换为 [REDACTED]' }
];

const SENSITIVITY_OPTIONS = [
  { value: 'P4', label: 'P4 机密 (最高)' },
  { value: 'P3', label: 'P3 敏感' },
  { value: 'P2', label: 'P2 内部' },
  { value: 'P1', label: 'P1 一般' }
];

const SENS_COLOR: Record<string, string> = {
  P4: 'red',
  P3: 'orange',
  P2: 'blue',
  P1: 'default'
};

interface Props {
  assets: AssetItem[];
  roles: RoleItem[];
}

export const SensitiveDataPanel: React.FC<Props> = ({ assets, roles }) => {
  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const [items, setItems] = useState<SensitiveColumnTag[]>([]);
  const [loading, setLoading] = useState(false);
  const [piiScanOpen, setPiiScanOpen] = useState(false);

  // Filters
  const [filterAssetId, setFilterAssetId] = useState<string>('');
  const [filterCat, setFilterCat] = useState<string>('');
  const [filterLvl, setFilterLvl] = useState<string>('');
  const [keyword, setKeyword] = useState('');

  // Auto-scan controls
  const [scanAssetId, setScanAssetId] = useState<string>('');
  const [scanDatabase, setScanDatabase] = useState('');
  const [enableSample, setEnableSample] = useState(true);
  const [forceOverwrite, setForceOverwrite] = useState(false);
  const [scanning, setScanning] = useState(false);
  const [lastScanStats, setLastScanStats] = useState<string>('');
  const [scheduleCfg, setScheduleCfg] = useState<PiiAutoScanConfig>({
    enabled: false,
    intervalHours: 24,
    assetIds: [],
    sampleRows: 5,
    maxSampleTables: 15,
    autoEnableMask: false
  });
  const [savingSchedule, setSavingSchedule] = useState(false);
  const [runningScheduleNow, setRunningScheduleNow] = useState(false);
  const [batchToggling, setBatchToggling] = useState(false);

  // Edit / Create modal
  const [modalOpen, setModalOpen] = useState(false);
  const [editingTag, setEditingTag] = useState<SensitiveColumnTag | null>(null);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm();

  // Live masking preview sandbox
  const [sandboxOpen, setSandboxOpen] = useState(false);
  const [previewAlgo, setPreviewAlgo] = useState<string>('phone');
  const [previewPrefix, setPreviewPrefix] = useState<number>(3);
  const [previewSuffix, setPreviewSuffix] = useState<number>(4);
  const [previewInput, setPreviewInput] = useState('13812345678\nalice@example.com\n6222021001123456789\n张伟大');
  const [previewRows, setPreviewRows] = useState<Array<{ raw: string; masked: string }>>([]);

  useEffect(() => {
    if (!scanAssetId && dbAssets.length > 0) {
      setScanAssetId(dbAssets[0].id);
    }
  }, [dbAssets, scanAssetId]);

  const loadTags = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listSensitiveColumns({
        assetId: filterAssetId || undefined,
        category: filterCat || undefined,
        sensitivityLvl: filterLvl || undefined,
        keyword: keyword.trim() || undefined
      });
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'sensitive-load', title: '加载敏感字段清单失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [filterAssetId, filterCat, filterLvl, keyword]);

  useEffect(() => {
    void loadTags();
  }, [loadTags]);

  useEffect(() => {
    api
      .getSensitiveSchedule()
      .then((res) => {
        if (res?.config) {
          setScheduleCfg(res.config);
        }
      })
      .catch(() => {
        // ignore if unsupported
      });
  }, []);

  const handleSaveSchedule = async () => {
    setSavingSchedule(true);
    try {
      const res = await api.saveSensitiveSchedule(scheduleCfg);
      setScheduleCfg(res.config);
      message.success('PII 定时自动发现巡检策略已保存');
    } catch (err) {
      showErrorModal({ key: 'pii-sched-save', title: '保存定时巡检策略失败', error: err });
    } finally {
      setSavingSchedule(false);
    }
  };

  const handleRunScheduleNow = async () => {
    setRunningScheduleNow(true);
    try {
      const res = await api.runSensitiveScheduleNow();
      setScheduleCfg(res.config);
      message.success(`全量定时巡检完成：扫描 ${res.scannedAssets} 个数据源，发现 ${res.found} 个敏感列（新增 ${res.created} 项）`);
      await loadTags();
    } catch (err) {
      showErrorModal({ key: 'pii-sched-run', title: '立即执行定时巡检失败', error: err });
    } finally {
      setRunningScheduleNow(false);
    }
  };

  const handleBatchEnableDisabled = async () => {
    const disabledIds = items.filter((it) => !it.enabled).map((it) => it.id);
    if (disabledIds.length === 0) return;
    setBatchToggling(true);
    try {
      const res = await api.batchEnableSensitiveColumns(disabledIds, true);
      message.success(`已批量确认并启用 ${res.updated} 项敏感字段脱敏策略`);
      await loadTags();
    } catch (err) {
      showErrorModal({ key: 'pii-batch-enable', title: '批量启用敏感字段失败', error: err });
    } finally {
      setBatchToggling(false);
    }
  };

  const handleRunScan = async () => {
    if (!scanAssetId) {
      message.warning('请先选择需要扫描的数据库资产');
      return;
    }
    setScanning(true);
    try {
      const res = await api.scanSensitiveColumns({
        assetId: scanAssetId,
        database: scanDatabase.trim() || undefined,
        sampleRows: enableSample ? 10 : 0,
        maxSampleTables: 15,
        forceOverwrite
      });
      setLastScanStats(
        `共扫描 ${res.scannedTables} 张表、${res.scannedCols} 个字段，发现 ${res.found} 个敏感列（新增 ${res.created}，更新 ${res.updated}）`
      );
      message.success(`扫描完成：发现 ${res.found} 个敏感字段`);
      await loadTags();
    } catch (err) {
      showErrorModal({ key: 'sensitive-scan', title: '敏感字段扫描失败', error: err });
    } finally {
      setScanning(false);
    }
  };

  const handleToggleEnabled = async (tag: SensitiveColumnTag, enabled: boolean) => {
    try {
      await api.updateSensitiveColumn(tag.id, { enabled });
      setItems((prev) => prev.map((it) => (it.id === tag.id ? { ...it, enabled } : it)));
      message.success(enabled ? '已启用该字段动态脱敏' : '已停用该字段动态脱敏');
    } catch (err) {
      showErrorModal({ key: 'sensitive-toggle', title: '更新脱敏状态失败', error: err });
    }
  };

  const handleOpenCreate = () => {
    setEditingTag(null);
    form.resetFields();
    form.setFieldsValue({
      assetId: scanAssetId || dbAssets[0]?.id || '',
      databaseName: '',
      schemaName: '',
      category: 'phone',
      sensitivityLvl: 'P3',
      maskAlgo: 'phone',
      keepPrefix: 3,
      keepSuffix: 4,
      exemptRoles: ['super_admin'],
      enabled: true
    });
    setModalOpen(true);
  };

  const handleOpenEdit = (tag: SensitiveColumnTag) => {
    setEditingTag(tag);
    form.resetFields();
    form.setFieldsValue({
      assetId: tag.assetId,
      databaseName: tag.databaseName,
      schemaName: tag.schemaName,
      tableName: tag.tableName,
      columnName: tag.columnName,
      category: tag.category,
      sensitivityLvl: tag.sensitivityLvl,
      maskAlgo: tag.maskAlgo,
      keepPrefix: tag.keepPrefix,
      keepSuffix: tag.keepSuffix,
      exemptRoles: tag.exemptRoles || [],
      enabled: tag.enabled,
      remark: tag.remark
    });
    setModalOpen(true);
  };

  const handleSubmitForm = async () => {
    try {
      const vals = await form.validateFields();
      setSaving(true);
      if (editingTag) {
        await api.updateSensitiveColumn(editingTag.id, {
          category: vals.category,
          sensitivityLvl: vals.sensitivityLvl,
          maskAlgo: vals.maskAlgo,
          keepPrefix: vals.keepPrefix ?? 0,
          keepSuffix: vals.keepSuffix ?? 0,
          exemptRoles: vals.exemptRoles || [],
          enabled: vals.enabled,
          remark: vals.remark
        });
        message.success('已保存敏感字段策略');
      } else {
        await api.upsertSensitiveColumn({
          assetId: vals.assetId,
          databaseName: vals.databaseName || '',
          schemaName: vals.schemaName || '',
          tableName: vals.tableName,
          columnName: vals.columnName,
          category: vals.category,
          sensitivityLvl: vals.sensitivityLvl,
          maskAlgo: vals.maskAlgo,
          keepPrefix: vals.keepPrefix ?? 0,
          keepSuffix: vals.keepSuffix ?? 0,
          exemptRoles: vals.exemptRoles || [],
          enabled: vals.enabled ?? true,
          remark: vals.remark
        });
        message.success('已新增敏感字段策略');
      }
      setModalOpen(false);
      await loadTags();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'sensitive-save', title: '保存敏感字段策略失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const runSandboxPreview = async () => {
    try {
      const samples = previewInput
        .split('\n')
        .map((s) => s.trim())
        .filter(Boolean);
      const res = await api.previewSensitiveMask({
        maskAlgo: previewAlgo,
        keepPrefix: previewPrefix,
        keepSuffix: previewSuffix,
        samples
      });
      setPreviewRows(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'sensitive-preview', title: '脱敏试跑失败', error: err });
    }
  };

  const stats = useMemo(() => {
    const total = items.length;
    const p4 = items.filter((i) => i.sensitivityLvl === 'P4').length;
    const p3 = items.filter((i) => i.sensitivityLvl === 'P3').length;
    const active = items.filter((i) => i.enabled).length;
    return { total, p4, p3, active };
  }, [items]);

  return (
    <Space orientation="vertical" size={14} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        icon={<SafetyCertificateOutlined />}
        title="敏感数据自动识别与按角色动态脱敏"
        description="系统通过字段语义 + 可选数据采样校验（含身份证 ISO-7064 校验码与银行卡 Luhn 算法）自动标记 P1-P4 敏感列。命中策略后将在 SQL 查询、表数据浏览与服务端导出结果中自动实时脱敏；仅豁免角色或激活「紧急通道 unMask」会话可查看明文。"
      />

      <Row gutter={[12, 12]}>
        <Col xs={12} sm={6}>
          <Card size="small">
            <Statistic title="已标记敏感字段" value={stats.total} />
          </Card>
        </Col>
        <Col xs={12} sm={6}>
          <Card size="small">
            <Statistic title="P4 机密级" value={stats.p4} />
          </Card>
        </Col>
        <Col xs={12} sm={6}>
          <Card size="small">
            <Statistic title="P3 敏感级" value={stats.p3} />
          </Card>
        </Col>
        <Col xs={12} sm={6}>
          <Card size="small">
            <Statistic title="生效中策略" value={stats.active} />
          </Card>
        </Col>
      </Row>

      <Card size="small" title="一键敏感字段发现扫描">
        <Space wrap size={10}>
          <AssetSelect
            assets={dbAssets}
            style={{ width: 260 }}
            placeholder="选择数据库资产"
            value={scanAssetId || undefined}
            onChange={(v) => setScanAssetId(v)}
          />
          <Input
            style={{ width: 160 }}
            placeholder="指定库名 (可选)"
            value={scanDatabase}
            onChange={(e) => setScanDatabase(e.target.value)}
          />
          <Space size={6}>
            <Switch checked={enableSample} onChange={setEnableSample} size="small" />
            <Typography.Text style={{ fontSize: 12 }}>启用采样校验 (最多10行/表)</Typography.Text>
          </Space>
          <Space size={6}>
            <Switch checked={forceOverwrite} onChange={setForceOverwrite} size="small" />
            <Typography.Text style={{ fontSize: 12 }}>覆盖手工标签</Typography.Text>
          </Space>
          <Button type="primary" icon={<ScanOutlined />} loading={scanning} onClick={handleRunScan}>
            开始扫描发现
          </Button>
          <Button icon={<SafetyCertificateOutlined />} onClick={() => setPiiScanOpen(true)}>
            C++ 深度内容扫描 (PII)
          </Button>
          <Button icon={<ExperimentOutlined />} onClick={() => setSandboxOpen(true)}>
            脱敏效果试跑
          </Button>
          <Button icon={<PlusOutlined />} onClick={handleOpenCreate}>
            手工标注字段
          </Button>
        </Space>
        {lastScanStats && (
          <Typography.Paragraph type="secondary" style={{ marginTop: 8, marginBottom: 0, fontSize: 12 }}>
            {lastScanStats}
          </Typography.Paragraph>
        )}
        <div style={{ marginTop: 10, display: 'flex', flexWrap: 'wrap', gap: 6, alignItems: 'center' }}>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            5 端统一脱敏覆盖矩阵：
          </Typography.Text>
          {[
            '查询结果网格',
            '流式数据导出',
            '只读快照分享',
            'AI 上下文脱敏',
            'MCP 工具调用'
          ].map((surface) => (
            <Tag key={surface} color={items.length > 0 ? 'green' : 'default'}>
              {surface} · {items.length > 0 ? `已纳管 ${items.length} 条规则` : '待纳管规则'}
            </Tag>
          ))}
        </div>
      </Card>

      <Card
        size="small"
        title="定时自动发现巡检"
        extra={
          <Space size={8}>
            <Switch
              size="small"
              checked={scheduleCfg.enabled}
              onChange={(v) => setScheduleCfg((c) => ({ ...c, enabled: v }))}
            />
            <Typography.Text style={{ fontSize: 12 }}>
              {scheduleCfg.enabled ? '定时巡检已开启' : '未开启定时巡检'}
            </Typography.Text>
          </Space>
        }
      >
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Space wrap size={10}>
            <Space size={6}>
              <Typography.Text style={{ fontSize: 12 }}>巡检周期</Typography.Text>
              <Select
                style={{ width: 130 }}
                value={scheduleCfg.intervalHours}
                onChange={(v) => setScheduleCfg((c) => ({ ...c, intervalHours: v }))}
                options={[
                  { value: 6, label: '每 6 小时' },
                  { value: 12, label: '每 12 小时' },
                  { value: 24, label: '每 24 小时' },
                  { value: 72, label: '每 3 天' },
                  { value: 168, label: '每 7 天' }
                ]}
              />
            </Space>
            <AssetSelect<string[]>
              assets={dbAssets}
              mode="multiple"
              allowClear
              style={{ minWidth: 240, maxWidth: 420 }}
              placeholder="目标 SQL 数据源（留空为全部）"
              value={scheduleCfg.assetIds}
              onChange={(vals) => setScheduleCfg((c) => ({ ...c, assetIds: vals }))}
            />
            <Space size={6}>
              <Typography.Text style={{ fontSize: 12 }}>每表采样</Typography.Text>
              <InputNumber
                min={0}
                max={20}
                style={{ width: 72 }}
                value={scheduleCfg.sampleRows}
                onChange={(v) => setScheduleCfg((c) => ({ ...c, sampleRows: Number(v ?? 5) }))}
              />
            </Space>
            <Space size={6}>
              <Switch
                size="small"
                checked={scheduleCfg.autoEnableMask}
                onChange={(v) => setScheduleCfg((c) => ({ ...c, autoEnableMask: v }))}
              />
              <Typography.Text style={{ fontSize: 12 }}>发现后自动开启脱敏</Typography.Text>
            </Space>
            <Button type="primary" loading={savingSchedule} onClick={() => void handleSaveSchedule()}>
              保存定时策略
            </Button>
            <Button icon={<ScanOutlined />} loading={runningScheduleNow} onClick={() => void handleRunScheduleNow()}>
              立即巡检全部
            </Button>
          </Space>
          {scheduleCfg.lastRunSummary && (
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              最近巡检{scheduleCfg.lastRunMs ? `（${new Date(scheduleCfg.lastRunMs).toLocaleString()}）` : ''}：{scheduleCfg.lastRunSummary}
            </Typography.Text>
          )}
        </Space>
      </Card>

      <Card
        size="small"
        title="敏感字段策略台账"
        extra={
          <Space wrap size={8}>
            <AssetSelect
              assets={dbAssets}
              allowClear
              style={{ width: 190 }}
              placeholder="按数据源筛选"
              value={filterAssetId || undefined}
              onChange={(v) => setFilterAssetId(v || '')}
            />
            <Select
              allowClear
              style={{ width: 150 }}
              placeholder="敏感类别"
              value={filterCat || undefined}
              onChange={(v) => setFilterCat(v || '')}
              options={CATEGORY_OPTIONS}
            />
            <Select
              allowClear
              style={{ width: 120 }}
              placeholder="敏感等级"
              value={filterLvl || undefined}
              onChange={(v) => setFilterLvl(v || '')}
              options={SENSITIVITY_OPTIONS}
            />
            <Input.Search
              allowClear
              style={{ width: 180 }}
              placeholder="搜索表名/字段"
              value={keyword}
              onChange={(e) => setKeyword(e.target.value)}
              onSearch={() => void loadTags()}
            />
            <Button icon={<ReloadOutlined />} onClick={() => void loadTags()} loading={loading}>
              刷新
            </Button>
            {items.some((it) => !it.enabled) && (
              <Button
                type="primary"
                loading={batchToggling}
                onClick={() => void handleBatchEnableDisabled()}
              >
                批量启用待确认项 ({items.filter((it) => !it.enabled).length})
              </Button>
            )}
          </Space>
        }
      >
        <Table
          rowKey="id"
          size="small"
          loading={loading}
          scroll={{ x: 'max-content' }}
          locale={{ emptyText: <Empty description="暂无敏感字段标记，可点击上方「开始扫描发现」" /> }}
          dataSource={items}
          columns={[
            {
              title: '数据源 / 库表字段',
              key: 'target',
              width: 280,
              render: (_, r) => (
                <div>
                  <div style={{ fontWeight: 500 }}>{r.assetName || r.assetId}</div>
                  <div className="qs-mono" style={{ fontSize: 12, color: 'var(--qs-text-secondary)' }}>
                    {[r.databaseName, r.schemaName, r.tableName, r.columnName].filter(Boolean).join('.')}
                  </div>
                </div>
              )
            },
            {
              title: '敏感分类',
              dataIndex: 'category',
              width: 110,
              render: (v: string) => <Tag>{v}</Tag>
            },
            {
              title: '分级',
              dataIndex: 'sensitivityLvl',
              width: 80,
              render: (v: string) => <Tag color={SENS_COLOR[v] || 'default'}>{v}</Tag>
            },
            {
              title: '脱敏算法',
              key: 'algo',
              width: 160,
              render: (_, r) => (
                <Space size={4}>
                  <Tag color="purple">{r.maskAlgo}</Tag>
                  {(r.keepPrefix > 0 || r.keepSuffix > 0) && (
                    <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                      ({r.keepPrefix}/{r.keepSuffix})
                    </Typography.Text>
                  )}
                </Space>
              )
            },
            {
              title: '免脱敏角色',
              dataIndex: 'exemptRoles',
              width: 180,
              render: (arr: string[]) =>
                arr && arr.length > 0 ? (
                  <Space wrap size={4}>
                    {arr.map((rc) => (
                      <Tag key={rc} color="green">
                        {rc}
                      </Tag>
                    ))}
                  </Space>
                ) : (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    全员脱敏
                  </Typography.Text>
                )
            },
            {
              title: '来源 / 置信度',
              key: 'source',
              width: 130,
              render: (_, r) => (
                <Typography.Text style={{ fontSize: 12 }}>
                  {r.detectSource} ({r.confidence}%)
                </Typography.Text>
              )
            },
            {
              title: '启用',
              dataIndex: 'enabled',
              width: 75,
              render: (v: boolean, r) => (
                <Switch size="small" checked={v} onChange={(c) => void handleToggleEnabled(r, c)} />
              )
            },
            {
              title: '操作',
              key: 'ops',
              width: 120,
              render: (_, r) => (
                <Space size={4}>
                  <Button size="small" icon={<EditOutlined />} onClick={() => handleOpenEdit(r)} />
                  <Popconfirm
                    title={`确认删除 ${r.tableName}.${r.columnName} 的敏感标记？`}
                    onConfirm={async () => {
                      await api.deleteSensitiveColumn(r.id);
                      message.success('已删除');
                      await loadTags();
                    }}
                  >
                    <Button size="small" danger icon={<DeleteOutlined />} />
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Card>

      <Modal
        open={modalOpen}
        title={editingTag ? '编辑敏感字段脱敏策略' : '手工标注敏感字段'}
        onCancel={() => setModalOpen(false)}
        onOk={handleSubmitForm}
        confirmLoading={saving}
        width={560}
      >
        <Form form={form} layout="vertical">
          <Form.Item name="assetId" label="数据源" rules={[{ required: true, message: '请选择数据源' }]}>
            <AssetSelect assets={dbAssets} disabled={Boolean(editingTag)} />
          </Form.Item>
          <Row gutter={12}>
            <Col span={12}>
              <Form.Item name="databaseName" label="数据库名">
                <Input disabled={Boolean(editingTag)} placeholder="可选，如 appdb" />
              </Form.Item>
            </Col>
            <Col span={12}>
              <Form.Item name="schemaName" label="Schema">
                <Input disabled={Boolean(editingTag)} placeholder="可选，如 public" />
              </Form.Item>
            </Col>
          </Row>
          <Row gutter={12}>
            <Col span={12}>
              <Form.Item name="tableName" label="表名" rules={[{ required: true, message: '请输入表名' }]}>
                <Input disabled={Boolean(editingTag)} placeholder="例如 users" />
              </Form.Item>
            </Col>
            <Col span={12}>
              <Form.Item name="columnName" label="字段名" rules={[{ required: true, message: '请输入字段名' }]}>
                <Input disabled={Boolean(editingTag)} placeholder="例如 mobile_phone" />
              </Form.Item>
            </Col>
          </Row>
          <Row gutter={12}>
            <Col span={12}>
              <Form.Item name="category" label="敏感类别" rules={[{ required: true }]}>
                <Select options={CATEGORY_OPTIONS} />
              </Form.Item>
            </Col>
            <Col span={12}>
              <Form.Item name="sensitivityLvl" label="敏感等级" rules={[{ required: true }]}>
                <Select options={SENSITIVITY_OPTIONS} />
              </Form.Item>
            </Col>
          </Row>
          <Row gutter={12}>
            <Col span={12}>
              <Form.Item name="maskAlgo" label="脱敏算法" rules={[{ required: true }]}>
                <Select options={ALGO_OPTIONS} />
              </Form.Item>
            </Col>
            <Col span={6}>
              <Form.Item name="keepPrefix" label="保留前 N 位">
                <InputNumber min={0} max={20} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col span={6}>
              <Form.Item name="keepSuffix" label="保留后 M 位">
                <InputNumber min={0} max={20} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
          </Row>
          <Form.Item name="exemptRoles" label="豁免脱敏角色 (可直接看明文的角色)">
            <Select
              mode="multiple"
              allowClear
              placeholder="留空表示所有角色均执行脱敏"
              options={roles.map((r) => ({ value: r.roleCode, label: `${r.roleName} (${r.roleCode})` }))}
            />
          </Form.Item>
          <Form.Item name="remark" label="备注说明">
            <Input placeholder="例如：合规 PII 字段" />
          </Form.Item>
          <Form.Item name="enabled" label="启用策略" valuePropName="checked">
            <Switch />
          </Form.Item>
        </Form>
      </Modal>

      <Modal
        open={sandboxOpen}
        title="脱敏算法在线试跑沙箱"
        onCancel={() => setSandboxOpen(false)}
        onOk={runSandboxPreview}
        okText="执行试跑预览"
        width={600}
      >
        <Space orientation="vertical" size={12} style={{ width: '100%' }}>
          <Space wrap size={10}>
            <Select style={{ width: 220 }} value={previewAlgo} onChange={setPreviewAlgo} options={ALGO_OPTIONS} />
            <InputNumber addonBefore="保留前" min={0} max={20} value={previewPrefix} onChange={(v) => setPreviewPrefix(v || 0)} />
            <InputNumber addonBefore="保留后" min={0} max={20} value={previewSuffix} onChange={(v) => setPreviewSuffix(v || 0)} />
          </Space>
          <Input.TextArea
            rows={4}
            value={previewInput}
            onChange={(e) => setPreviewInput(e.target.value)}
            placeholder="每行输入一个示例值"
          />
          {previewRows.length > 0 && (
            <Table
              rowKey={(_, idx) => String(idx)}
              size="small"
              pagination={false}
              dataSource={previewRows}
              columns={[
                { title: '原始值', dataIndex: 'raw', render: (v: string) => <span className="qs-mono">{v}</span> },
                { title: '脱敏输出', dataIndex: 'masked', render: (v: string) => <Tag color="purple">{v}</Tag> }
              ]}
            />
          )}
        </Space>
      </Modal>
      <PiiScanModal
        open={piiScanOpen}
        dbAssets={dbAssets}
        defaultAssetId={filterAssetId || dbAssets[0]?.id}
        onClose={() => setPiiScanOpen(false)}
        onSynced={() => void loadTags()}
      />
    </Space>
  );
};
