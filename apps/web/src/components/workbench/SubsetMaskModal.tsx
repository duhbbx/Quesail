import React, { useState } from 'react';
import { Alert, Button, Input, InputNumber, Modal, Space, Table, Tag, message } from 'antd';
import { CopyOutlined, SafetyOutlined } from '@ant-design/icons';
import { aiBiLakeApi, type SubsetMaskPlanItem } from '../../api/aiBiLakeClient';
import type { AssetItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';

interface SubsetMaskModalProps {
  open: boolean;
  onClose: () => void;
  dbAssets: AssetItem[];
  defaultAssetId?: string;
}

export const SubsetMaskModal: React.FC<SubsetMaskModalProps> = ({ open, onClose, dbAssets, defaultAssetId }) => {
  const [sourceAssetId, setSourceAssetId] = useState(defaultAssetId || dbAssets[0]?.id || '');
  const [tablesText, setTablesText] = useState('users, orders');
  const [ratio, setRatio] = useState(10);
  const [maxRows, setMaxRows] = useState(500);
  const [loading, setLoading] = useState(false);
  const [plan, setPlan] = useState<SubsetMaskPlanItem[]>([]);
  const [generatedSql, setGeneratedSql] = useState('');

  const handlePreview = async () => {
    if (!sourceAssetId) {
      message.warning('请选择源数据库');
      return;
    }
    setLoading(true);
    try {
      const tables = tablesText.split(',').map((s) => s.trim()).filter(Boolean);
      const res = await aiBiLakeApi.previewSubsetMask({
        sourceAssetId,
        tables,
        sampleRatio: ratio / 100,
        maxRowsPerTable: maxRows
      });
      setPlan(res.plan || []);
      setGeneratedSql(res.generatedSql || '');
      message.success(`已生成脱敏抽样计划（覆盖 ${res.maskingCoverage} 个敏感列）`);
    } catch (err) {
      showErrorModal({ key: 'subset-mask-err', title: '生成子集脱敏方案失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={780}
      title={
        <Space size={8}>
          <SafetyOutlined />
          <span>生产子集脱敏克隆 (Subset & Mask)</span>
        </Space>
      }
      footer={<Button onClick={onClose}>关闭</Button>}
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Alert type="info" showIcon message="基于平台已纳管的敏感列标签自动生成仿真替换样本与抽样 SQL，避免生产明文泄露到测试库。" />
        <Space wrap size={8}>
          <AssetSelect assets={dbAssets} size="small" style={{ width: 220 }} value={sourceAssetId} onChange={setSourceAssetId} placeholder="选择源资产" />
          <Input size="small" style={{ width: 190 }} addonBefore="表名" value={tablesText} onChange={(e) => setTablesText(e.target.value)} />
          <InputNumber size="small" min={1} max={100} addonBefore="比例%" style={{ width: 120 }} value={ratio} onChange={(v) => setRatio(v || 10)} />
          <InputNumber size="small" min={10} max={10000} addonBefore="上限" style={{ width: 130 }} value={maxRows} onChange={(v) => setMaxRows(v || 500)} />
          <Button size="small" type="primary" loading={loading} onClick={() => void handlePreview()}>生成方案</Button>
        </Space>
        <Table<SubsetMaskPlanItem>
          size="small"
          rowKey={(r, i) => `${r.tableName}-${r.colName}-${i}`}
          pagination={{ pageSize: 6, hideOnSinglePage: true }}
          dataSource={plan}
          columns={[
            { title: '表', dataIndex: 'tableName' },
            { title: '敏感列', dataIndex: 'colName', render: (v: string) => <span className="qs-mono">{v}</span> },
            { title: '分类', dataIndex: 'category', render: (v: string) => <Tag color="orange">{v}</Tag> },
            { title: '仿真样本', dataIndex: 'sampleVal', render: (v: string) => <span className="qs-mono">{v}</span> }
          ]}
        />
        {generatedSql && (
          <Space direction="vertical" size={4} style={{ width: '100%' }}>
            <Button
              size="small"
              icon={<CopyOutlined />}
              onClick={() => {
                void navigator.clipboard?.writeText(generatedSql);
                message.success('已复制脱敏抽样 SQL');
              }}
            >
              复制抽样脚本
            </Button>
            <pre className="qs-mono" style={{ margin: 0, padding: 8, background: 'var(--qs-bgSubtle)', borderRadius: 6, fontSize: 12, maxHeight: 160, overflow: 'auto' }}>
              {generatedSql}
            </pre>
          </Space>
        )}
      </Space>
    </Modal>
  );
};
