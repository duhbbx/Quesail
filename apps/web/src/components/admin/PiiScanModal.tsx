import React, { useState } from 'react';
import { Alert, Button, Input, InputNumber, Modal, Space, Table, Tag, Typography, message } from 'antd';
import { DownloadOutlined, SafetyCertificateOutlined, ScanOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { webSyncApi } from '../../api/webSyncClient';
import type { AssetItem } from '../../types/api';
import type { PiiFindingDTO, ScanPiiResponse } from '../../types/webSyncTypes';
import { AssetSelect } from '../AssetSelect';

interface PiiScanModalProps {
  open: boolean;
  dbAssets: AssetItem[];
  defaultAssetId?: string;
  onClose: () => void;
  onSynced?: () => void;
}

const RISK_COLOR: Record<PiiFindingDTO['riskLevel'], string> = {
  critical: 'red',
  high: 'orange',
  medium: 'gold',
  low: 'blue'
};

function mapFindingToCategoryAndAlgo(kind: string): { category: string; maskAlgo: string; sensitivity: string } {
  const k = kind.toLowerCase();
  if (k.includes('phone') || k.includes('mobile')) return { category: 'phone', maskAlgo: 'phone', sensitivity: 'P3' };
  if (k.includes('id_card') || k.includes('idcard')) return { category: 'id_card', maskAlgo: 'id_card', sensitivity: 'P4' };
  if (k.includes('bank')) return { category: 'bank_card', maskAlgo: 'bank_card', sensitivity: 'P4' };
  if (k.includes('email')) return { category: 'email', maskAlgo: 'email', sensitivity: 'P3' };
  if (k.includes('key') || k.includes('secret') || k.includes('jwt') || k.includes('credential')) {
    return { category: 'credential', maskAlgo: 'redact_full', sensitivity: 'P4' };
  }
  return { category: 'custom', maskAlgo: 'keep_ends', sensitivity: 'P3' };
}

export const PiiScanModal: React.FC<PiiScanModalProps> = ({ open, dbAssets, defaultAssetId, onClose, onSynced }) => {
  const [assetId, setAssetId] = useState(defaultAssetId || dbAssets[0]?.id || '');
  const [schema, setSchema] = useState('');
  const [sampleRows, setSampleRows] = useState(100);
  const [scanning, setScanning] = useState(false);
  const [syncing, setSyncing] = useState(false);
  const [report, setReport] = useState<ScanPiiResponse | null>(null);
  const [selectedKeys, setSelectedKeys] = useState<React.Key[]>([]);

  const handleScan = async () => {
    const targetId = assetId || dbAssets[0]?.id;
    if (!targetId) {
      message.warning('请先选择要扫描的数据库资产');
      return;
    }
    setScanning(true);
    try {
      const res = await webSyncApi.scanPii(targetId, {
        schema: schema.trim() || undefined,
        sampleRowsPerTable: sampleRows,
        maxTables: 100,
        scanPii: true,
        scanSecrets: true
      });
      setReport(res);
      setSelectedKeys(res.findings.map((_, i) => i));
      message.success(`扫描完成：发现 ${res.findings.length} 个敏感字段（样本已脱敏）`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : 'PII 深度扫描失败');
    } finally {
      setScanning(false);
    }
  };

  const handleSyncToMaskingRules = async () => {
    if (!report) return;
    const picked = report.findings.filter((_, idx) => selectedKeys.includes(idx));
    if (picked.length === 0) {
      message.warning('请先勾选要同步的敏感字段');
      return;
    }
    setSyncing(true);
    let okCount = 0;
    try {
      for (const f of picked) {
        const meta = mapFindingToCategoryAndAlgo(f.findingKind);
        await api.upsertSensitiveColumn({
          assetId: assetId || dbAssets[0]?.id || '',
          schemaName: f.schema || '',
          tableName: f.table,
          columnName: f.column,
          category: meta.category,
          sensitivity: meta.sensitivity,
          maskAlgo: meta.maskAlgo,
          description: `由 C++ PII 合规扫描器自动识别（${f.findingLabel}，命中率 ${(f.hitRate * 100).toFixed(1)}%）`
        } as never);
        okCount += 1;
      }
      message.success(`已同步 ${okCount} 条脱敏规则到敏感数据策略`);
      onSynced?.();
    } catch (err) {
      message.error(err instanceof Error ? err.message : `已同步 ${okCount} 条，后续同步失败`);
    } finally {
      setSyncing(false);
    }
  };

  const downloadMarkdown = () => {
    if (!report?.markdown) return;
    const blob = new Blob([report.markdown], { type: 'text/markdown;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `pii-compliance-${report.database || 'report'}.md`;
    a.click();
    URL.revokeObjectURL(url);
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={920}
      title={
        <Space>
          <SafetyCertificateOutlined />
          <span>C++ 深度 PII 合规扫描与脱敏联动</span>
        </Space>
      }
      footer={
        <Space>
          <Button icon={<DownloadOutlined />} disabled={!report?.markdown} onClick={downloadMarkdown}>
            导出脱敏报告 MD
          </Button>
          <Button
            type="primary"
            disabled={!report || selectedKeys.length === 0}
            loading={syncing}
            onClick={() => void handleSyncToMaskingRules()}
          >
            批量同步到脱敏规则 ({selectedKeys.length})
          </Button>
          <Button onClick={onClose}>关闭</Button>
        </Space>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={12}>
        <Alert
          type="info"
          showIcon
          message="只读有界采样扫描"
          description="服务端仅返回脱敏后的示例片段（如 138****1234），绝不返回或落盘任何原始明文敏感值。"
        />
        <Space wrap>
          <AssetSelect assets={dbAssets} value={assetId} onChange={(v) => setAssetId(v || '')} style={{ width: 220 }} />
          <Input placeholder="可选 Schema" value={schema} onChange={(e) => setSchema(e.target.value)} style={{ width: 150 }} />
          <span>每表采样行数:</span>
          <InputNumber min={10} max={500} value={sampleRows} onChange={(v) => setSampleRows(Number(v) || 100)} style={{ width: 90 }} />
          <Button type="primary" icon={<ScanOutlined />} loading={scanning} onClick={() => void handleScan()}>
            开始深度扫描
          </Button>
        </Space>

        {report && (
          <>
            <Space wrap size={6}>
              <Tag color="blue">扫描 {report.tablesScanned} 表 / {report.columnsScanned} 列</Tag>
              <Tag color="red">严重 {report.criticalCount}</Tag>
              <Tag color="orange">高危 {report.highCount}</Tag>
              <Tag color="gold">中危 {report.mediumCount}</Tag>
              <Tag>低危 {report.lowCount}</Tag>
            </Space>
            <Table<PiiFindingDTO>
              size="small"
              rowKey={(_, idx) => idx ?? 0}
              dataSource={report.findings}
              rowSelection={{ selectedRowKeys: selectedKeys, onChange: setSelectedKeys }}
              pagination={{ pageSize: 8, size: 'small' }}
              columns={[
                { title: '表', width: 150, render: (_, r) => <span className="qs-mono">{r.schema ? `${r.schema}.${r.table}` : r.table}</span> },
                { title: '字段', dataIndex: 'column', width: 130, render: (v: string) => <span className="qs-mono">{v}</span> },
                { title: '识别类型', dataIndex: 'findingLabel', width: 120 },
                { title: '风险', dataIndex: 'riskLevel', width: 80, render: (lv: PiiFindingDTO['riskLevel'], r) => <Tag color={RISK_COLOR[lv]}>{r.riskLabel || lv}</Tag> },
                { title: '命中率', dataIndex: 'hitRate', width: 82, render: (v: number) => `${(v * 100).toFixed(1)}%` },
                { title: '脱敏示例', dataIndex: 'maskedSamples', ellipsis: true, render: (arr: string[]) => <Typography.Text className="qs-mono" style={{ fontSize: 11.5 }}>{(arr || []).slice(0, 2).join(', ')}</Typography.Text> }
              ]}
            />
          </>
        )}
      </Space>
    </Modal>
  );
};
