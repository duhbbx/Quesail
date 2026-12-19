import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Space,
  Tag,
  Typography,
  Upload,
  message
} from 'antd';
import {
  DeleteOutlined,
  DownloadOutlined,
  FileAddOutlined,
  PlayCircleOutlined,
  TableOutlined
} from '@ant-design/icons';
import {
  sqlKernelApi,
  type LocalAnalyticsQueryResponse,
  type LocalAnalyticsTablePayload
} from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import type { QueryResultResponse, QueryResultSet } from '../../types/api';
import { parseLocalFileToTable } from '../../utils/localFileParser';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { ResultChartView } from './ResultChartView';
import { VirtualResultGrid } from '../VirtualResultGrid';

function buildCsv(columns: string[], rows: Array<Array<string | number | boolean | null>>): string {
  const esc = (v: unknown) => {
    const s = v === null || v === undefined ? '' : String(v);
    return /[",\n\r]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
  };
  return [columns.map(esc).join(','), ...rows.map((r) => r.map(esc).join(','))].join('\n');
}

export const LocalFileAnalyticsTabView: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [tables, setTables] = useState<LocalAnalyticsTablePayload[]>([]);
  const [sql, setSql] = useState('-- 导入 CSV / TSV / JSON 文件后可在此执行跨文件 SQL JOIN / 聚合分析\nSELECT 1 AS ready;');
  const [running, setRunning] = useState(false);
  const [result, setResult] = useState<LocalAnalyticsQueryResponse | null>(null);
  const [viewMode, setViewMode] = useState<'grid' | 'chart'>('grid');

  const totalRows = useMemo(() => tables.reduce((acc, t) => acc + t.rows.length, 0), [tables]);

  const handleFile = async (file: File) => {
    if (tables.length >= 5) {
      message.warning('单次分析最多支持 5 个本地表');
      return false;
    }
    try {
      const parsed = await parseLocalFileToTable(file, tables.length);
      if (parsed.columns.length === 0) {
        message.warning(`未能从 ${file.name} 解析出列头`);
        return false;
      }
      setTables((prev) => {
        let name = parsed.name;
        const used = new Set(prev.map((t) => t.name.toLowerCase()));
        if (used.has(name.toLowerCase())) name = `${name}_${prev.length + 1}`;
        const next = [...prev, { ...parsed, name }];
        if (prev.length === 0) {
          setSql(`SELECT *\nFROM "${name}"\nLIMIT 50;`);
        }
        return next;
      });
      message.success(`已导入本地表 ${parsed.name}（${parsed.rows.length} 行，${parsed.columns.length} 列）`);
    } catch (err) {
      showErrorModal({ key: 'local-file-parse', title: '解析本地文件失败', error: err });
    }
    return false;
  };

  const handleRun = async () => {
    if (tables.length === 0) {
      message.warning('请先拖入或选择至少一个 CSV / TSV / JSON 文件');
      return;
    }
    setRunning(true);
    try {
      const res = await sqlKernelApi.runFileAnalyticsQuery({ tables, sql, maxRows: 500 });
      setResult(res);
    } catch (err) {
      showErrorModal({ key: 'local-file-query', title: '执行本地 SQL 分析失败', error: err });
    } finally {
      setRunning(false);
    }
  };

  const handleExportCsv = () => {
    if (!result) return;
    const blob = new Blob([buildCsv(result.columns, result.rows)], { type: 'text/csv;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-local-analytics-${Date.now()}.csv`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出 CSV 结果');
  };

  const gridResultSet: QueryResultSet | null = useMemo(() => {
    if (!result) return null;
    return {
      statementIndex: 0,
      sql,
      columns: result.columns,
      columnTypes: result.columns.map(() => 'TEXT'),
      rows: result.rows,
      rowCount: result.rowCount,
      affectedRows: 0,
      elapsedMs: result.durationMs,
      truncated: result.truncated
    };
  }, [result, sql]);

  const gridResultResponse: QueryResultResponse | null = useMemo(() => {
    if (!result) return null;
    return {
      columns: result.columns,
      columnTypes: result.columns.map(() => 'TEXT'),
      rows: result.rows,
      rowCount: result.rowCount,
      affectedRows: 0,
      elapsedMs: result.durationMs,
      truncated: result.truncated,
      cellTruncated: false
    };
  }, [result]);

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 10, padding: 12, overflow: 'hidden' }}>
      <Alert
        type="info"
        showIcon
        message="本地文件 SQL 分析沙箱（仅内存运行）"
        description="支持拖入 CSV / TSV / JSON / NDJSON（最多 5 张表、合计 10,000 行）。数据仅在本次只读内存 SQLite 会话中临时分析，不会写入业务库或持久化。"
      />

      <div style={{ display: 'flex', gap: 12, flexWrap: 'wrap', alignItems: 'flex-start' }}>
        <Upload.Dragger
          accept=".csv,.tsv,.json,.ndjson,.jsonl"
          showUploadList={false}
          beforeUpload={(f) => handleFile(f)}
          style={{ width: 290, padding: '8px 12px', background: c.bgSurface }}
        >
          <Space size={6}>
            <FileAddOutlined style={{ color: c.accent }} />
            <Typography.Text style={{ fontSize: 12 }}>点击或拖入 CSV / TSV / JSON</Typography.Text>
          </Space>
        </Upload.Dragger>

        <Card
          size="small"
          style={{ flex: 1, minWidth: 300 }}
          title={`已加载本地表 (${tables.length}/5 · 合计 ${totalRows} 行)`}
        >
          {tables.length === 0 ? (
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>尚未导入数据文件</Typography.Text>
          ) : (
            <Space wrap size={8}>
              {tables.map((t) => (
                <Tag
                  key={t.name}
                  color="blue"
                  closable
                  onClose={() => setTables((prev) => prev.filter((x) => x.name !== t.name))}
                  style={{ cursor: 'pointer', padding: '2px 8px' }}
                  onClick={() => setSql(`SELECT *\nFROM "${t.name}"\nLIMIT 50;`)}
                >
                  <TableOutlined /> {t.name} ({t.rows.length} 行 · {t.columns.length} 列)
                </Tag>
              ))}
              <Button
                size="small"
                type="text"
                icon={<DeleteOutlined />}
                onClick={() => {
                  setTables([]);
                  setResult(null);
                }}
              >
                清空
              </Button>
            </Space>
          )}
        </Card>
      </div>

      <Card
        size="small"
        title="SQL 查询编辑器（只读 SELECT / WITH / EXPLAIN）"
        extra={
          <Space wrap size={6}>
            {tables.length >= 2 && (
              <Button
                size="small"
                onClick={() =>
                  setSql(
                    `SELECT a.*, b.*\nFROM "${tables[0].name}" a\nLEFT JOIN "${tables[1].name}" b ON a."${tables[0].columns[0]}" = b."${tables[1].columns[0]}"\nLIMIT 50;`
                  )
                }
              >
                生成 JOIN 模板
              </Button>
            )}
            <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={running} onClick={() => void handleRun()}>
              执行分析
            </Button>
          </Space>
        }
      >
        <div style={{ height: 150, borderRadius: 6, overflow: 'hidden', border: `1px solid ${c.borderSubtle}` }}>
          <CodeMirrorEditor value={sql} onChange={setSql} language="sql" height="150px" />
        </div>
      </Card>

      <Card
        size="small"
        style={{ flex: 1, minHeight: 220, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}
        styles={{ body: { flex: 1, minHeight: 0, overflow: 'hidden', padding: 8, display: 'flex', flexDirection: 'column' } }}
        title={
          <Space size={8}>
            <span>分析结果</span>
            {result && (
              <>
                <Tag color="green">{result.rowCount} 行</Tag>
                <Tag>{result.durationMs} ms</Tag>
                {result.truncated && <Tag color="orange">已截断前 500 行</Tag>}
              </>
            )}
          </Space>
        }
        extra={
          <Space size={6}>
            <Button size="small" type={viewMode === 'grid' ? 'primary' : 'default'} onClick={() => setViewMode('grid')}>
              表格
            </Button>
            <Button size="small" type={viewMode === 'chart' ? 'primary' : 'default'} onClick={() => setViewMode('chart')}>
              图表
            </Button>
            <Button size="small" icon={<DownloadOutlined />} disabled={!result} onClick={handleExportCsv}>
              导出 CSV
            </Button>
          </Space>
        }
      >
        {!gridResultSet ? (
          <Empty description="导入本地文件并点击「执行分析」查看结果" />
        ) : viewMode === 'grid' ? (
          <div style={{ flex: 1, minHeight: 0 }}>
            <VirtualResultGrid result={gridResultResponse} />
          </div>
        ) : (
          <div style={{ flex: 1, minHeight: 0 }}>
            <ResultChartView resultSet={gridResultSet} />
          </div>
        )}
      </Card>
    </div>
  );
};
