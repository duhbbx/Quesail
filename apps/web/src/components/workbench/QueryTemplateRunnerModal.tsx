import React, { useEffect, useMemo, useState } from 'react';
import { Button, Checkbox, Empty, Form, Input, InputNumber, Modal, Select, Space, Table, Tabs, Typography, message } from 'antd';
import { DownloadOutlined, PlayCircleOutlined, SaveOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { queryPortalApi, type QueryParamSpec } from '../../api/queryPortalClient';
import type { AssetItem, QueryResultResponse } from '../../types/api';
import { scanSqlParameters, substituteSqlParameters } from '../../utils/sqlParameters';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';
import { VirtualResultGrid } from '../VirtualResultGrid';

interface QueryTemplateRunnerModalProps {
  open: boolean;
  onClose: () => void;
  queryId: string;
  title: string;
  sql: string;
  defaultAssetId?: string;
  dbAssets: AssetItem[];
  savedSpecs: QueryParamSpec[];
  onSpecsSaved?: (specs: QueryParamSpec[]) => void;
}

export const QueryTemplateRunnerModal: React.FC<QueryTemplateRunnerModalProps> = ({
  open,
  onClose,
  queryId,
  title,
  sql,
  defaultAssetId,
  dbAssets,
  savedSpecs,
  onSpecsSaved
}) => {
  const detectedNames = useMemo(() => scanSqlParameters(sql).params, [sql]);
  const [specs, setSpecs] = useState<QueryParamSpec[]>([]);
  const [values, setValues] = useState<Record<string, string>>({});
  const [assetId, setAssetId] = useState<string | undefined>(defaultAssetId);
  const [running, setRunning] = useState(false);
  const [savingSpecs, setSavingSpecs] = useState(false);
  const [result, setResult] = useState<QueryResultResponse | null>(null);

  useEffect(() => {
    if (!open) return;
    setAssetId(defaultAssetId || dbAssets[0]?.id);
    setResult(null);
    const byName = new Map(savedSpecs.map((s) => [s.name, s]));
    const merged: QueryParamSpec[] = detectedNames.map((name) => {
      const existing = byName.get(name);
      return (
        existing || {
          name,
          label: name,
          type: 'text',
          required: true,
          defaultValue: '',
          options: []
        }
      );
    });
    setSpecs(merged);
    const initVals: Record<string, string> = {};
    merged.forEach((s) => {
      initVals[s.name] = s.defaultValue || '';
    });
    setValues(initVals);
  }, [open, detectedNames, savedSpecs, defaultAssetId, dbAssets]);

  const handleRun = async () => {
    if (!assetId) {
      message.warning('请先选择目标数据库连接');
      return;
    }
    for (const sp of specs) {
      if (sp.required && !String(values[sp.name] ?? '').trim()) {
        message.warning(`请填写必填参数「${sp.label || sp.name}」`);
        return;
      }
    }
    const targetAsset = dbAssets.find((a) => a.id === assetId);
    const finalSql = specs.length > 0 ? substituteSqlParameters(sql, values, true) : sql;
    setRunning(true);
    try {
      const res = await api.runWorkbenchQuery(assetId, {
        sql: finalSql,
        database: targetAsset?.dbName || '',
        maxRows: 500
      });
      setResult(res);
      if (res.error) {
        showErrorModal({ key: 'tpl-run-err', title: '模板查询执行失败', error: res.error, asset: targetAsset });
      }
    } catch (err) {
      showErrorModal({ key: 'tpl-run-err', title: '模板查询执行失败', error: err, asset: targetAsset });
    } finally {
      setRunning(false);
    }
  };

  const handleExportCsv = () => {
    if (!result || result.columns.length === 0) return;
    const esc = (v: unknown) => `"${String(v ?? '').replace(/"/g, '""')}"`;
    const lines = [
      result.columns.map(esc).join(','),
      ...result.rows.map((r) => r.map(esc).join(','))
    ];
    const blob = new Blob([`\uFEFF${lines.join('\n')}`], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${title || 'query'}.csv`;
    a.click();
    URL.revokeObjectURL(url);
  };

  const handleSaveSpecs = async () => {
    setSavingSpecs(true);
    try {
      const res = await queryPortalApi.saveMeta(queryId, { paramSpecs: specs });
      onSpecsSaved?.(res.item.paramSpecs || specs);
      message.success('参数表单配置已保存');
    } catch (err) {
      showErrorModal({ key: 'tpl-spec-save', title: '保存参数配置失败', error: err });
    } finally {
      setSavingSpecs(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={940}
      title={`参数化自助查数 · ${title}`}
      destroyOnHidden
    >
      <Tabs
        size="small"
        items={[
          {
            key: 'run',
            label: '自助填参执行',
            children: (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
                <div style={{ display: 'flex', flexWrap: 'wrap', alignItems: 'center', gap: 8 }}>
                  <AssetSelect
                    assets={dbAssets}
                    value={assetId}
                    onChange={setAssetId}
                    style={{ width: 240 }}
                    placeholder="选择数据源"
                  />
                  <Button
                    type="primary"
                    size="small"
                    icon={<PlayCircleOutlined />}
                    loading={running}
                    onClick={() => void handleRun()}
                  >
                    运行查询
                  </Button>
                  <Button
                    size="small"
                    icon={<DownloadOutlined />}
                    disabled={!result || result.rows.length === 0}
                    onClick={handleExportCsv}
                  >
                    导出 CSV
                  </Button>
                </div>

                {specs.length === 0 ? (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    当前 SQL 未包含 `:param` 或 `{'{{param}}'}` 占位符，可直接运行。
                  </Typography.Text>
                ) : (
                  <Form layout="inline" size="small" style={{ rowGap: 8 }}>
                    {specs.map((sp) => (
                      <Form.Item key={sp.name} label={sp.label || sp.name} required={sp.required}>
                        {sp.type === 'select' ? (
                          <Select
                            allowClear
                            style={{ width: 160 }}
                            value={values[sp.name] || undefined}
                            onChange={(v) => setValues((prev) => ({ ...prev, [sp.name]: v || '' }))}
                            options={(sp.options || []).map((o) => ({ value: o, label: o }))}
                          />
                        ) : sp.type === 'number' ? (
                          <InputNumber
                            style={{ width: 140 }}
                            value={values[sp.name] !== '' ? Number(values[sp.name]) : null}
                            onChange={(v) => setValues((prev) => ({ ...prev, [sp.name]: v === null ? '' : String(v) }))}
                          />
                        ) : sp.type === 'date' ? (
                          <Input
                            type="date"
                            style={{ width: 150 }}
                            value={values[sp.name] || ''}
                            onChange={(e) => setValues((prev) => ({ ...prev, [sp.name]: e.target.value }))}
                          />
                        ) : (
                          <Input
                            style={{ width: 160 }}
                            placeholder={sp.name}
                            value={values[sp.name] || ''}
                            onChange={(e) => setValues((prev) => ({ ...prev, [sp.name]: e.target.value }))}
                          />
                        )}
                      </Form.Item>
                    ))}
                  </Form>
                )}

                <div style={{ height: 360, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  {result ? (
                    <VirtualResultGrid result={result} />
                  ) : (
                    <Empty description="填写参数后点击「运行查询」" style={{ marginTop: 80 }} />
                  )}
                </div>
              </div>
            )
          },
          {
            key: 'config',
            label: `参数表单配置 (${specs.length})`,
            children: (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
                <Table
                  size="small"
                  rowKey="name"
                  pagination={false}
                  dataSource={specs}
                  columns={[
                    { title: '参数名', dataIndex: 'name', width: 120, render: (v: string) => <span className="qs-mono">{v}</span> },
                    {
                      title: '显示名称',
                      dataIndex: 'label',
                      width: 150,
                      render: (val: string, _rec, idx) => (
                        <Input
                          size="small"
                          value={val}
                          onChange={(e) =>
                            setSpecs((prev) => prev.map((x, i) => (i === idx ? { ...x, label: e.target.value } : x)))
                          }
                        />
                      )
                    },
                    {
                      title: '控件类型',
                      dataIndex: 'type',
                      width: 120,
                      render: (val: QueryParamSpec['type'], _rec, idx) => (
                        <Select
                          size="small"
                          style={{ width: '100%' }}
                          value={val}
                          onChange={(v) =>
                            setSpecs((prev) => prev.map((x, i) => (i === idx ? { ...x, type: v } : x)))
                          }
                          options={[
                            { value: 'text', label: '文本' },
                            { value: 'number', label: '数字' },
                            { value: 'date', label: '日期' },
                            { value: 'select', label: '下拉枚举' }
                          ]}
                        />
                      )
                    },
                    {
                      title: '默认值',
                      dataIndex: 'defaultValue',
                      width: 130,
                      render: (val: string, _rec, idx) => (
                        <Input
                          size="small"
                          value={val || ''}
                          onChange={(e) =>
                            setSpecs((prev) => prev.map((x, i) => (i === idx ? { ...x, defaultValue: e.target.value } : x)))
                          }
                        />
                      )
                    },
                    {
                      title: '下拉选项（逗号分隔）',
                      dataIndex: 'options',
                      render: (opts: string[] | undefined, rec, idx) => (
                        <Input
                          size="small"
                          disabled={rec.type !== 'select'}
                          value={(opts || []).join(',')}
                          placeholder="如 CN,US,EU"
                          onChange={(e) =>
                            setSpecs((prev) =>
                              prev.map((x, i) =>
                                i === idx
                                  ? {
                                      ...x,
                                      options: e.target.value
                                        .split(',')
                                        .map((s) => s.trim())
                                        .filter(Boolean)
                                    }
                                  : x
                              )
                            )
                          }
                        />
                      )
                    },
                    {
                      title: '必填',
                      dataIndex: 'required',
                      width: 60,
                      render: (val: boolean, _rec, idx) => (
                        <Checkbox
                          checked={Boolean(val)}
                          onChange={(e) =>
                            setSpecs((prev) => prev.map((x, i) => (i === idx ? { ...x, required: e.target.checked } : x)))
                          }
                        />
                      )
                    }
                  ]}
                  locale={{ emptyText: '请在 SQL 中使用 :param_name 语法声明参数' }}
                />
                <Space>
                  <Button
                    type="primary"
                    size="small"
                    icon={<SaveOutlined />}
                    loading={savingSpecs}
                    onClick={() => void handleSaveSpecs()}
                  >
                    保存参数配置
                  </Button>
                </Space>
              </div>
            )
          }
        ]}
      />
    </Modal>
  );
};
