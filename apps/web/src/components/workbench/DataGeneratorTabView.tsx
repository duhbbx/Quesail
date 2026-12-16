import React, { useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Button, Empty, Input, InputNumber, Select, Space, Table, Tabs, Tag, message } from 'antd';
import {
  CodeOutlined,
  DownloadOutlined,
  ExperimentOutlined,
  SendOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, TableColumnDef, TableDetailResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { discoverAssetTableDetails } from './tableMetadataHelper';

type GenRuleKind =
  | 'auto_inc'
  | 'uuid'
  | 'cn_name'
  | 'email'
  | 'phone'
  | 'int_range'
  | 'decimal_range'
  | 'enum_list'
  | 'datetime_recent'
  | 'boolean'
  | 'json_sample'
  | 'text_lorem';

interface ColumnGenConfig {
  column: string;
  dataType: string;
  rule: GenRuleKind;
  param: string;
  nullPct: number;
}

interface DataGeneratorTabViewProps {
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

const RULE_OPTIONS: Array<{ value: GenRuleKind; label: string }> = [
  { value: 'auto_inc', label: '自增序列 (1, 2, ...)' },
  { value: 'uuid', label: 'UUID 字符串' },
  { value: 'cn_name', label: '中文姓名' },
  { value: 'email', label: '邮箱地址' },
  { value: 'phone', label: '手机号码' },
  { value: 'int_range', label: '整数区间 (min..max)' },
  { value: 'decimal_range', label: '小数金额 (min..max)' },
  { value: 'enum_list', label: '枚举值集合 (逗号分隔)' },
  { value: 'datetime_recent', label: '近 30 天时间戳' },
  { value: 'boolean', label: '布尔值 (true/false)' },
  { value: 'json_sample', label: 'JSON 示例对象' },
  { value: 'text_lorem', label: '随机文本标签' }
];

const CN_SURNAMES = ['张', '李', '王', '刘', '陈', '杨', '赵', '黄', '周', '吴'];
const CN_GIVEN = ['伟', '芳', '敏', '静', '强', '磊', '洋', '勇', '杰', '婷', '宇', '晨'];

function guessRuleForColumn(col: TableColumnDef): Pick<ColumnGenConfig, 'rule' | 'param'> {
  const n = col.name.toLowerCase();
  const t = (col.type || '').toLowerCase();
  if (col.autoIncrement || (col.primaryKey && t.includes('int'))) return { rule: 'auto_inc', param: '1001' };
  if (n.includes('uuid') || (col.primaryKey && t.includes('uuid'))) return { rule: 'uuid', param: '' };
  if (n.includes('name') || n.includes('user')) return { rule: 'cn_name', param: '' };
  if (n.includes('mail')) return { rule: 'email', param: 'example.com' };
  if (n.includes('phone') || n.includes('mobile')) return { rule: 'phone', param: '138' };
  if (n.includes('status') || n.includes('state')) return { rule: 'enum_list', param: 'PAID,PENDING,PROCESSING,REFUNDED' };
  if (t.includes('json')) return { rule: 'json_sample', param: '' };
  if (t.includes('bool')) return { rule: 'boolean', param: '' };
  if (t.includes('date') || t.includes('time')) return { rule: 'datetime_recent', param: '' };
  if (t.includes('decimal') || t.includes('numeric') || t.includes('float') || t.includes('double')) {
    return { rule: 'decimal_range', param: '10..9999' };
  }
  if (t.includes('int')) return { rule: 'int_range', param: '1..1000' };
  return { rule: 'text_lorem', param: col.name };
}

function generateValue(cfg: ColumnGenConfig, rowIdx: number): string | number | boolean | null {
  if (cfg.nullPct > 0 && Math.random() * 100 < cfg.nullPct) return null;
  switch (cfg.rule) {
    case 'auto_inc': {
      const start = Number(cfg.param) || 1;
      return start + rowIdx;
    }
    case 'uuid':
      return crypto?.randomUUID
        ? crypto.randomUUID()
        : `qs-${Date.now().toString(16)}-${rowIdx}-${Math.random().toString(16).slice(2, 10)}`;
    case 'cn_name':
      return `${CN_SURNAMES[rowIdx % CN_SURNAMES.length]}${CN_GIVEN[(rowIdx * 3 + Math.floor(Math.random() * 5)) % CN_GIVEN.length]}`;
    case 'email': {
      const domain = cfg.param.trim() || 'quesail.dev';
      return `user_${rowIdx + 1}_${Math.floor(100 + Math.random() * 900)}@${domain}`;
    }
    case 'phone': {
      const prefix = cfg.param.trim().slice(0, 3) || '138';
      return `${prefix}${String(10000000 + Math.floor(Math.random() * 89999999))}`;
    }
    case 'int_range': {
      const [loS, hiS] = cfg.param.split('..');
      const lo = Number(loS) || 1;
      const hi = Number(hiS) || 1000;
      return Math.floor(lo + Math.random() * (Math.max(hi - lo, 1) + 1));
    }
    case 'decimal_range': {
      const [loS, hiS] = cfg.param.split('..');
      const lo = Number(loS) || 1;
      const hi = Number(hiS) || 1000;
      return Number((lo + Math.random() * Math.max(hi - lo, 1)).toFixed(2));
    }
    case 'enum_list': {
      const opts = cfg.param.split(',').map((s) => s.trim()).filter(Boolean);
      const pool = opts.length > 0 ? opts : ['A', 'B', 'C'];
      return pool[rowIdx % pool.length];
    }
    case 'datetime_recent': {
      const ms = Date.now() - Math.floor(Math.random() * 30 * 86400 * 1000);
      return new Date(ms).toISOString().slice(0, 19).replace('T', ' ');
    }
    case 'boolean':
      return Math.random() >= 0.5;
    case 'json_sample':
      return JSON.stringify({ seq: rowIdx + 1, source: 'quesail-datagen', ok: rowIdx % 5 !== 0 });
    default:
      return `${cfg.param || 'sample'}_${rowIdx + 1}`;
  }
}

export const DataGeneratorTabView: React.FC<DataGeneratorTabViewProps> = ({
  asset,
  dbAssets,
  onOpenInQuery
}) => {
  const navigate = useNavigate();
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(asset?.id || dbAssets[0]?.id || '');
  const targetAsset = useMemo(
    () => dbAssets.find((a) => a.id === selectedAssetId) || asset || dbAssets[0] || null,
    [dbAssets, selectedAssetId, asset]
  );

  const [tables, setTables] = useState<TableDetailResponse[]>([]);
  const [selectedTableName, setSelectedTableName] = useState<string>('');
  const [configs, setConfigs] = useState<ColumnGenConfig[]>([]);
  const [rowCount, setRowCount] = useState<number>(50);

  const [previewRows, setPreviewRows] = useState<Array<Record<string, unknown>>>([]);
  const [generatedSql, setGeneratedSql] = useState<string>('');

  useEffect(() => {
    if (!targetAsset) return;
    let active = true;
    discoverAssetTableDetails(targetAsset, targetAsset.dbName, 30)
      .then((res) => {
        if (!active) return;
        setTables(res.details);
        if (res.details[0]) {
          setSelectedTableName(res.details[0].table);
        }
      })
      .catch(() => {
        if (active) setTables([]);
      });
    return () => {
      active = false;
    };
  }, [targetAsset]);

  const activeTable = useMemo(
    () => tables.find((t) => t.table === selectedTableName) || tables[0] || null,
    [tables, selectedTableName]
  );

  useEffect(() => {
    if (!activeTable) {
      setConfigs([]);
      return;
    }
    setConfigs(
      activeTable.columns.map((col) => {
        const g = guessRuleForColumn(col);
        return {
          column: col.name,
          dataType: col.type,
          rule: g.rule,
          param: g.param,
          nullPct: 0
        };
      })
    );
    setPreviewRows([]);
    setGeneratedSql('');
  }, [activeTable]);

  const handleGenerate = () => {
    if (!activeTable || configs.length === 0) return;
    const rows: Array<Record<string, unknown>> = [];
    const colList = configs.map((cf) => cf.column);
    const fullName = activeTable.schema ? `${activeTable.schema}.${activeTable.table}` : activeTable.table;
    const sqlLines: string[] = [];

    for (let i = 0; i < rowCount; i++) {
      const obj: Record<string, unknown> = { __key: i };
      const vals = configs.map((cf) => {
        const v = generateValue(cf, i);
        obj[cf.column] = v;
        if (v === null) return 'NULL';
        if (typeof v === 'number' || typeof v === 'boolean') return String(v);
        return `'${String(v).replace(/'/g, "''")}'`;
      });
      rows.push(obj);
      sqlLines.push(`INSERT INTO ${fullName} (${colList.join(', ')}) VALUES (${vals.join(', ')});`);
    }

    setPreviewRows(rows);
    setGeneratedSql(sqlLines.join('\n'));
    message.success(`已为 ${fullName} 生成 ${rowCount} 行测试数据与 INSERT 脚本`);
  };

  const handleDownloadSql = () => {
    if (!generatedSql) return;
    const blob = new Blob([generatedSql], { type: 'text/sql;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-datagen-${activeTable?.table || 'table'}-${Date.now()}.sql`;
    a.click();
    URL.revokeObjectURL(url);
  };

  return (
    <div className="qs-flat-pane">
      <div
        style={{
          padding: '6px 10px',
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 8,
          flexShrink: 0
        }}
      >
        <Space wrap size={8}>
          <Select
            size="small"
            style={{ width: 210 }}
            value={targetAsset?.id}
            onChange={setSelectedAssetId}
            options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
          />
          <Select
            size="small"
            style={{ width: 210 }}
            placeholder="选择目标表"
            value={activeTable?.table}
            onChange={setSelectedTableName}
            options={tables.map((t) => ({
              value: t.table,
              label: t.schema ? `${t.schema}.${t.table}` : t.table
            }))}
          />
          <Select
            size="small"
            style={{ width: 110 }}
            value={rowCount}
            onChange={setRowCount}
            options={[10, 50, 100, 200, 500].map((n) => ({ value: n, label: `生成 ${n} 行` }))}
          />
          <Button
            size="small"
            type="primary"
            icon={<ExperimentOutlined />}
            disabled={!activeTable}
            onClick={handleGenerate}
          >
            生成测试数据
          </Button>
        </Space>

        <Space size={6}>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={!generatedSql}
            onClick={() => onOpenInQuery(generatedSql, `测试数据 (${activeTable?.table || ''})`, targetAsset?.id)}
          >
            在查询页打开 SQL
          </Button>
          <Button size="small" icon={<DownloadOutlined />} disabled={!generatedSql} onClick={handleDownloadSql}>
            下载 SQL
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            disabled={!generatedSql}
            onClick={() =>
              navigate('/tickets', {
                state: {
                  prefillSql: generatedSql,
                  assetId: targetAsset?.id,
                  kind: 'sql_change',
                  title: `批量写入测试数据: ${activeTable?.table || ''}`
                }
              })
            }
          >
            转工单审批
          </Button>
        </Space>
      </div>

      {!activeTable ? (
        <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
          <Empty description="请选择数据源与目标表以配置字段生成规则" />
        </div>
      ) : (
        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
          size="small"
          style={{ flex: 1, minHeight: 0 }}
          items={[
            {
              key: 'rules',
              label: `字段生成规则 (${configs.length})`,
              children: (
                <Table
                  size="small"
                  rowKey="column"
                  pagination={false}
                  dataSource={configs}
                  columns={[
                    { title: '字段', dataIndex: 'column', width: 170, render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '类型', dataIndex: 'dataType', width: 130, render: (v: string) => <Tag>{v}</Tag> },
                    {
                      title: '生成策略',
                      dataIndex: 'rule',
                      width: 220,
                      render: (val: GenRuleKind, _, idx) => (
                        <Select
                          size="small"
                          style={{ width: '100%' }}
                          value={val}
                          onChange={(nextRule) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, rule: nextRule } : r)))
                          }
                          options={RULE_OPTIONS}
                        />
                      )
                    },
                    {
                      title: '参数 (范围 / 枚举 / 起始值)',
                      dataIndex: 'param',
                      render: (val: string, _, idx) => (
                        <Input
                          size="small"
                          value={val}
                          onChange={(e) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, param: e.target.value } : r)))
                          }
                        />
                      )
                    },
                    {
                      title: 'NULL %',
                      dataIndex: 'nullPct',
                      width: 100,
                      render: (val: number, _, idx) => (
                        <InputNumber
                          size="small"
                          min={0}
                          max={100}
                          value={val}
                          onChange={(n) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, nullPct: Number(n || 0) } : r)))
                          }
                        />
                      )
                    }
                  ]}
                />
              )
            },
            {
              key: 'preview',
              label: `预览结果 (${previewRows.length})`,
              children:
                previewRows.length === 0 ? (
                  <Empty description="点击「生成测试数据」查看生成样例" />
                ) : (
                  <Table
                    size="small"
                    rowKey="__key"
                    scroll={{ x: 'max-content' }}
                    pagination={{ pageSize: 20, size: 'small' }}
                    dataSource={previewRows}
                    columns={configs.map((cf) => ({
                      title: cf.column,
                      dataIndex: cf.column,
                      render: (val: unknown) =>
                        val === null ? (
                          <Tag style={{ margin: 0, fontSize: 10 }}>NULL</Tag>
                        ) : (
                          <span className="qs-mono">{String(val)}</span>
                        )
                    }))}
                  />
                )
            },
            {
              key: 'sql',
              label: 'INSERT SQL 预览',
              children: (
                <div style={{ height: 420, display: 'flex', flexDirection: 'column' }}>
                  <CodeMirrorEditor
                    value={generatedSql || '-- 点击「生成测试数据」后生成批量 INSERT 语句'}
                    language="sql"
                    dialect={targetAsset?.driverKey}
                    readOnly
                  />
                </div>
              )
            }
          ]}
        />
      )}
    </div>
  );
};
