import React, { useCallback, useEffect, useState } from 'react';
import {
  Button,
  Card,
  Empty,
  Input,
  Popconfirm,
  Select,
  Space,
  Switch,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DeleteOutlined,
  DownloadOutlined,
  FileMarkdownOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  SaveOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { enterpriseApi, type NotebookCell, type SQLNotebook } from '../../api/enterpriseSuiteClient';
import type { AssetItem, QueryResultResponse } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { VirtualResultGrid } from '../VirtualResultGrid';

interface SqlNotebookTabViewProps {
  dbAssets: AssetItem[];
  defaultAssetId?: string;
}

function makeCell(kind: 'markdown' | 'sql'): NotebookCell {
  return {
    id: `cell-${Date.now()}-${Math.random().toString(36).slice(2, 7)}`,
    kind,
    title: kind === 'markdown' ? '分析说明' : 'SQL 步骤',
    content: kind === 'markdown' ? '## 分析背景\n在此记录排查思路与结论。' : 'SELECT 1 AS demo;'
  };
}

export const SqlNotebookTabView: React.FC<SqlNotebookTabViewProps> = ({ dbAssets, defaultAssetId }) => {
  const [notebooks, setNotebooks] = useState<SQLNotebook[]>([]);
  const [active, setActive] = useState<SQLNotebook>(() => ({
    id: '',
    title: '新建 SQL 分析笔记本',
    assetId: defaultAssetId || dbAssets[0]?.id || '',
    shared: true,
    cells: [makeCell('markdown'), makeCell('sql')]
  }));
  const [results, setResults] = useState<Record<string, QueryResultResponse>>({});
  const [runningId, setRunningId] = useState<string | null>(null);
  const [saving, setSaving] = useState(false);

  const loadList = useCallback(async () => {
    try {
      const res = await enterpriseApi.listNotebooks();
      setNotebooks(res.items || []);
    } catch {
      // ignore initial error
    }
  }, []);

  useEffect(() => {
    void loadList();
  }, [loadList]);

  const updateCell = (cellId: string, patch: Partial<NotebookCell>) => {
    setActive((prev) => ({
      ...prev,
      cells: prev.cells.map((c) => (c.id === cellId ? { ...c, ...patch } : c))
    }));
  };

  const runCell = async (cell: NotebookCell) => {
    if (!active.assetId) {
      message.warning('请先选择目标数据库资产');
      return;
    }
    setRunningId(cell.id);
    try {
      // Substitute upstream scalar references like {{cell_1.col}}
      let compiled = cell.content;
      active.cells.forEach((prevCell, idx) => {
        const res = results[prevCell.id];
        if (!res || !res.rows?.length) return;
        res.columns.forEach((col, cIdx) => {
          const val = res.rows[0][cIdx];
          if (val === null || val === undefined) return;
          const token = `{{cell_${idx + 1}.${col}}}`;
          if (compiled.includes(token)) {
            const lit = typeof val === 'number' ? String(val) : `'${String(val).replace(/'/g, "''")}'`;
            compiled = compiled.split(token).join(lit);
          }
        });
      });
      const res = await api.runWorkbenchQuery(active.assetId, {
        sql: compiled,
        database: active.database || undefined,
        schema: active.schema || undefined,
        maxRows: 200
      });
      setResults((prev) => ({ ...prev, [cell.id]: res }));
    } catch (err) {
      showErrorModal({ key: `nb-run:${cell.id}`, title: `执行 Cell 失败：${cell.title || cell.id}`, error: err });
    } finally {
      setRunningId(null);
    }
  };

  const runAll = async () => {
    for (const c of active.cells) {
      if (c.kind === 'sql') {
        await runCell(c);
      }
    }
  };

  const handleSave = async () => {
    setSaving(true);
    try {
      const res = await enterpriseApi.saveNotebook(active);
      setActive(res.item);
      message.success('笔记本已保存');
      void loadList();
    } catch (err) {
      showErrorModal({ key: 'nb-save', title: '保存 SQL 笔记本失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const exportMarkdown = () => {
    const lines: string[] = [`# ${active.title}`, ''];
    active.cells.forEach((c, i) => {
      if (c.kind === 'markdown') {
        lines.push(c.content, '');
      } else {
        lines.push(`### Cell ${i + 1}: ${c.title || 'SQL'}`, '```sql', c.content, '```', '');
        const r = results[c.id];
        if (r && r.columns.length > 0) {
          lines.push(`| ${r.columns.join(' | ')} |`, `| ${r.columns.map(() => '---').join(' | ')} |`);
          r.rows.slice(0, 20).forEach((row) => {
            lines.push(`| ${row.map((v) => (v === null || v === undefined ? 'NULL' : String(v))).join(' | ')} |`);
          });
          lines.push('');
        }
      }
    });
    const blob = new Blob([lines.join('\n')], { type: 'text/markdown;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${active.title.replace(/\s+/g, '_')}.md`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出 Markdown 复盘报告');
  };

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 10, padding: 12, overflow: 'hidden' }}>
      <Card size="small" style={{ flexShrink: 0 }}>
        <Space wrap style={{ width: '100%', justifyContent: 'space-between' }}>
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 200 }}
              placeholder="选择已保存笔记本"
              value={active.id || undefined}
              onChange={(id: string) => {
                const found = notebooks.find((n) => n.id === id);
                if (found) {
                  setActive(found);
                  setResults({});
                }
              }}
              options={notebooks.map((n) => ({ value: n.id, label: n.title }))}
            />
            <Input
              size="small"
              style={{ width: 220 }}
              value={active.title}
              onChange={(e) => setActive((p) => ({ ...p, title: e.target.value }))}
              placeholder="笔记本标题"
            />
            <AssetSelect
              assets={dbAssets}
              size="small"
              style={{ width: 210 }}
              value={active.assetId}
              onChange={(v: string) => setActive((p) => ({ ...p, assetId: v }))}
              placeholder="目标数据源"
            />
            <Space size={4}>
              <Typography.Text style={{ fontSize: 12 }}>团队共享</Typography.Text>
              <Switch size="small" checked={active.shared} onChange={(v) => setActive((p) => ({ ...p, shared: v }))} />
            </Space>
          </Space>
          <Space wrap size={6}>
            <Button size="small" icon={<PlusOutlined />} onClick={() => setActive((p) => ({ ...p, cells: [...p.cells, makeCell('sql')] }))}>
              添加 SQL
            </Button>
            <Button size="small" icon={<FileMarkdownOutlined />} onClick={() => setActive((p) => ({ ...p, cells: [...p.cells, makeCell('markdown')] }))}>
              添加说明
            </Button>
            <Button size="small" type="primary" icon={<PlayCircleOutlined />} onClick={() => void runAll()}>
              全部运行
            </Button>
            <Button size="small" icon={<SaveOutlined />} loading={saving} onClick={() => void handleSave()}>
              保存
            </Button>
            <Button size="small" icon={<DownloadOutlined />} onClick={exportMarkdown}>
              导出报告
            </Button>
            {active.id && (
              <Popconfirm
                title="确认删除此笔记本？"
                onConfirm={async () => {
                  await enterpriseApi.deleteNotebook(active.id);
                  setActive({ id: '', title: '新建 SQL 分析笔记本', assetId: defaultAssetId || dbAssets[0]?.id || '', shared: true, cells: [makeCell('markdown'), makeCell('sql')] });
                  setResults({});
                  void loadList();
                }}
              >
                <Button size="small" danger icon={<DeleteOutlined />} />
              </Popconfirm>
            )}
          </Space>
        </Space>
      </Card>

      <div style={{ flex: 1, overflowY: 'auto', display: 'flex', flexDirection: 'column', gap: 10 }}>
        {active.cells.length === 0 ? (
          <Empty description="点击上方按钮添加 SQL 或 Markdown Cell" />
        ) : (
          active.cells.map((cell, idx) => (
            <Card
              key={cell.id}
              size="small"
              title={
                <Space size={8}>
                  <Tag color={cell.kind === 'sql' ? 'blue' : 'purple'}>
                    {cell.kind === 'sql' ? `SQL · cell_${idx + 1}` : 'Markdown'}
                  </Tag>
                  <Input
                    size="small"
                    variant="borderless"
                    style={{ width: 220 }}
                    value={cell.title || ''}
                    onChange={(e) => updateCell(cell.id, { title: e.target.value })}
                    placeholder="Cell 标题"
                  />
                </Space>
              }
              extra={
                <Space size={4}>
                  {cell.kind === 'sql' && (
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlayCircleOutlined />}
                      loading={runningId === cell.id}
                      onClick={() => void runCell(cell)}
                    >
                      运行
                    </Button>
                  )}
                  <Button
                    size="small"
                    type="text"
                    danger
                    icon={<DeleteOutlined />}
                    onClick={() => setActive((p) => ({ ...p, cells: p.cells.filter((x) => x.id !== cell.id) }))}
                  />
                </Space>
              }
            >
              {cell.kind === 'markdown' ? (
                <Input.TextArea
                  rows={3}
                  value={cell.content}
                  onChange={(e) => updateCell(cell.id, { content: e.target.value })}
                  placeholder="支持记录分析背景、排查步骤与结论..."
                />
              ) : (
                <Space direction="vertical" size={8} style={{ width: '100%' }}>
                  <div style={{ height: 120, border: '1px solid var(--qs-borderSubtle)', borderRadius: 6, overflow: 'hidden' }}>
                    <CodeMirrorEditor
                      value={cell.content}
                      onChange={(v) => updateCell(cell.id, { content: v })}
                      language="sql"
                      height="120px"
                    />
                  </div>
                  {results[cell.id] && (
                    <div style={{ height: 190 }}>
                      <VirtualResultGrid result={results[cell.id]} />
                    </div>
                  )}
                </Space>
              )}
            </Card>
          ))
        )}
      </div>
    </div>
  );
};
