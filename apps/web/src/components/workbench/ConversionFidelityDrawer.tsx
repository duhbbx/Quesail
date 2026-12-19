import React, { useState } from 'react';
import {
  Alert,
  Button,
  Drawer,
  Empty,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { CopyOutlined, RetweetOutlined, CheckCircleOutlined } from '@ant-design/icons';
import {
  sqlKernelClient,
  SUPPORTED_SQL_DIALECTS,
  type SqlKernelConvertResponse,
  type SqlKernelFidelityEntry,
  type SqlKernelManualReviewItem
} from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import { CodeMirrorEditor } from '../CodeMirrorEditor';

interface ConversionFidelityDrawerProps {
  open: boolean;
  onClose: () => void;
  sourceDialect: string;
  sql: string;
  onApplySql?: (convertedSql: string) => void;
}

export const ConversionFidelityDrawer: React.FC<ConversionFidelityDrawerProps> = ({
  open,
  onClose,
  sourceDialect,
  sql,
  onApplySql
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [targetDialect, setTargetDialect] = useState<string>(
    sourceDialect.toLowerCase().includes('mysql') ? 'postgresql' : 'mysql'
  );
  const [portable, setPortable] = useState(true);
  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<SqlKernelConvertResponse | null>(null);
  const [errorMsg, setErrorMsg] = useState<string | null>(null);

  const handleConvert = async () => {
    setErrorMsg(null);
    if (!sql.trim()) {
      setErrorMsg('当前编辑器中没有可转换的 SQL');
      return;
    }
    setLoading(true);
    try {
      const resp = await sqlKernelClient.convert({
        sourceDialect,
        targetDialect,
        sql,
        mode: portable ? 'portable' : 'strict',
        portable,
        enableCanonicalFunctionMatrix: portable
      });
      setResult(resp);
      if (!resp.ok && resp.error) {
        setErrorMsg(resp.error);
      } else {
        message.success('已完成方言转换与保真度评估');
      }
    } catch (err) {
      setErrorMsg(err instanceof Error ? err.message : '方言转换请求失败');
    } finally {
      setLoading(false);
    }
  };

  const handleCopy = async () => {
    if (!result?.sql) return;
    try {
      await navigator.clipboard.writeText(result.sql);
      message.success('已复制转换后的 SQL');
    } catch {
      message.error('复制失败，请手动选中复制');
    }
  };

  const gradeColor = (grade?: string) => {
    switch ((grade || '').toUpperCase()) {
      case 'A':
        return 'success';
      case 'B':
        return 'processing';
      case 'C':
        return 'warning';
      default:
        return 'error';
    }
  };

  return (
    <Drawer
      title="方言转换保真度报告"
      open={open}
      onClose={onClose}
      width={780}
      styles={{ body: { background: c.bgCanvas, color: c.textPrimary } }}
      extra={
        <Space>
          <Button icon={<CopyOutlined />} disabled={!result?.sql} onClick={() => void handleCopy()}>
            复制 SQL
          </Button>
          {onApplySql && (
            <Button
              icon={<CheckCircleOutlined />}
              disabled={!result?.sql}
              onClick={() => {
                if (result?.sql) {
                  onApplySql(result.sql);
                  onClose();
                }
              }}
            >
              应用到编辑器
            </Button>
          )}
          <Button type="primary" icon={<RetweetOutlined />} loading={loading} onClick={() => void handleConvert()}>
            执行转换
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            flexWrap: 'wrap',
            gap: 10,
            padding: '8px 12px',
            borderRadius: 6,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`
          }}
        >
          <Space size={8}>
            <Tag>{sourceDialect}</Tag>
            <Typography.Text style={{ color: c.textSecondary }}>→</Typography.Text>
            <Select
              size="small"
              showSearch
              style={{ width: 190 }}
              value={targetDialect}
              onChange={setTargetDialect}
              options={SUPPORTED_SQL_DIALECTS.map((d) => ({ value: d, label: d }))}
            />
          </Space>
          <Space size={8}>
            <Typography.Text style={{ color: c.textSecondary, fontSize: 12 }}>
              Portable 模式
            </Typography.Text>
            <Switch size="small" checked={portable} onChange={setPortable} />
          </Space>
        </div>

        {errorMsg && <Alert type="error" showIcon message={errorMsg} />}

        {result && (
          <>
            <div
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'space-between',
                flexWrap: 'wrap',
                gap: 8,
                padding: '10px 12px',
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Space size={8}>
                <Typography.Text style={{ color: c.textSecondary }}>保真等级</Typography.Text>
                <Tag color={gradeColor(result.fidelityGrade)} style={{ fontWeight: 700, fontSize: 13 }}>
                  Grade {result.fidelityGrade || 'D'}
                </Tag>
                {result.usedIrPipeline && <Tag color="processing">IR 管线</Tag>}
                {result.portable && <Tag color="cyan">Portable</Tag>}
                {result.engine && <Tag>{result.engine}</Tag>}
              </Space>
              <Space size={8}>
                <Tag color="success">等价 {result.equivalentStatements ?? 0}</Tag>
                <Tag color="warning">降级 {result.degradedStatements ?? 0}</Tag>
                <Tag color="error">人工 {result.manualStatements ?? 0}</Tag>
              </Space>
            </div>

            {result.fidelity?.summary && (
              <Alert type={result.ok ? 'success' : 'warning'} showIcon message={result.fidelity.summary} />
            )}

            <div
              style={{
                height: 210,
                display: 'flex',
                flexDirection: 'column',
                overflow: 'hidden',
                borderRadius: 6,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <CodeMirrorEditor
                value={result.sql || '-- 转换未生成可执行 SQL'}
                language="sql"
                dialect={targetDialect}
                readOnly
              />
            </div>

            <div
              style={{
                padding: 12,
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 8 }}>
                语义风险 ({(result.semanticRisks || []).length})
              </Typography.Text>
              {(result.semanticRisks || []).length > 0 ? (
                <Table<SqlKernelFidelityEntry>
                  size="small"
                  pagination={false}
                  rowKey={(r, i) => `${r.statement}-${r.sourceConstruct}-${i}`}
                  dataSource={result.semanticRisks || []}
                  columns={[
                    { title: '语句', dataIndex: 'statement', width: 64 },
                    { title: '类别', dataIndex: 'category', width: 100 },
                    { title: '保真度', dataIndex: 'level', width: 140, render: (v: string) => <Tag color="warning">{v}</Tag> },
                    { title: '源结构', dataIndex: 'sourceConstruct', width: 140 },
                    { title: '说明', dataIndex: 'detail', ellipsis: true }
                  ]}
                />
              ) : (
                <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="无额外语义风险" />
              )}
            </div>

            <div
              style={{
                padding: 12,
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 8 }}>
                人工复核清单 ({(result.manualReviewItems || []).length})
              </Typography.Text>
              {(result.manualReviewItems || []).length > 0 ? (
                <Table<SqlKernelManualReviewItem>
                  size="small"
                  pagination={false}
                  rowKey={(r, i) => `${r.statement}-${r.sourceConstruct}-${i}`}
                  dataSource={result.manualReviewItems || []}
                  columns={[
                    { title: '语句', dataIndex: 'statement', width: 64 },
                    { title: '类别', dataIndex: 'category', width: 100 },
                    { title: '构造', dataIndex: 'sourceConstruct', width: 160 },
                    { title: '详情', dataIndex: 'detail', ellipsis: true }
                  ]}
                />
              ) : (
                <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="无需人工复核" />
              )}
            </div>

            {(result.objectOrder || []).length > 0 && (
              <div
                style={{
                  padding: 12,
                  borderRadius: 6,
                  background: c.bgSurface,
                  border: `1px solid ${c.borderSubtle}`
                }}
              >
                <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 8 }}>
                  DDL 拓扑顺序
                </Typography.Text>
                <Space wrap size={6}>
                  {(result.objectOrder || []).map((item, idx) => (
                    <Tag key={`${item.stage}-${item.objectName}-${idx}`} color={item.deferredForeignKey ? 'warning' : 'default'}>
                      {idx + 1}. [{item.stage}] {item.objectName}
                    </Tag>
                  ))}
                </Space>
              </div>
            )}
          </>
        )}
      </Space>
    </Drawer>
  );
};
