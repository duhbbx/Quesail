import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Dropdown,
  Empty,
  Modal,
  Segmented,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import type { MenuProps, TabsProps } from 'antd';
import {
  ApartmentOutlined,
  BugOutlined,
  CaretRightOutlined,
  CodeOutlined,
  ColumnHeightOutlined,
  ColumnWidthOutlined,
  DatabaseOutlined,
  DownloadOutlined,
  ExpandOutlined,
  FormatPainterOutlined,
  HistoryOutlined,
  SafetyCertificateOutlined,
  SendOutlined,
  SnippetsOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type {
  AssetItem,
  ExplainPlanNode,
  ExplainResponse,
  PolicyCheckResponse,
  QueryResultResponse,
  QueryResultSet,
  SqlDiagnosticItem
} from '../../types/api';
import { CodeMirrorEditor, formatSqlQuick } from '../CodeMirrorEditor';
import { VirtualResultGrid } from '../VirtualResultGrid';
import { CellInspectorDrawer } from './CellInspectorDrawer';
import { SplitPane } from './SplitPane';
import type { InspectedCellPayload } from './workbenchTypes';

interface QueryTabViewProps {
  tabKey: string;
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  database?: string;
  sql: string;
  onChangeSql: (sql: string) => void;
  onChangeAsset: (assetId: string) => void;
  onChangeDatabase: (db: string) => void;
  schemaCompletionMap: Record<string, string[]>;
  onOpenHistory: () => void;
}

const SQL_SNIPPETS: Array<{ key: string; label: string; sql: string }> = [
  {
    key: 'select',
    label: 'SELECT 分页查询',
    sql: 'SELECT id, order_no, status, amount_cents, created_at\nFROM public.orders\nWHERE status = \'PAID\'\nORDER BY id DESC\nLIMIT 100;'
  },
  {
    key: 'join',
    label: 'JOIN 关联查询',
    sql: 'SELECT o.id, o.order_no, o.amount_cents, c.full_name, c.phone\nFROM public.orders o\nINNER JOIN public.customers c ON c.id = o.user_id\nORDER BY o.id DESC\nLIMIT 100;'
  },
  {
    key: 'cte',
    label: 'CTE (WITH) 聚合统计',
    sql: 'WITH daily_orders AS (\n  SELECT date_trunc(\'day\', created_at) AS biz_day, status, amount_cents\n  FROM public.orders\n)\nSELECT biz_day, status, COUNT(*) AS cnt, SUM(amount_cents) AS gmv_cents\nFROM daily_orders\nGROUP BY biz_day, status\nORDER BY biz_day DESC;'
  },
  {
    key: 'create_table',
    label: 'CREATE TABLE 建表模板',
    sql: 'CREATE TABLE public.example_audit (\n  id BIGINT PRIMARY KEY,\n  biz_key VARCHAR(64) NOT NULL,\n  payload JSONB,\n  created_at TIMESTAMPTZ NOT NULL DEFAULT now()\n);'
  },
  {
    key: 'explain',
    label: 'EXPLAIN ANALYZE 模板',
    sql: 'EXPLAIN (ANALYZE, BUFFERS)\nSELECT id, order_no, status\nFROM public.orders\nWHERE status = \'PAID\'\nLIMIT 100;'
  }
];

function flattenPlanNodes(nodes: ExplainPlanNode[] | undefined, depth = 0): Array<ExplainPlanNode & { depth: number }> {
  if (!nodes) return [];
  const out: Array<ExplainPlanNode & { depth: number }> = [];
  for (const n of nodes) {
    out.push({ ...n, depth });
    if (n.children && n.children.length > 0) {
      out.push(...flattenPlanNodes(n.children, depth + 1));
    }
  }
  return out;
}

export const QueryTabView: React.FC<QueryTabViewProps> = ({
  tabKey,
  asset,
  dbAssets,
  database,
  sql,
  onChangeSql,
  onChangeAsset,
  onChangeDatabase,
  schemaCompletionMap,
  onOpenHistory
}) => {
  const navigate = useNavigate();
  const { envPolicies, themeSpec } = useApp();
  const { t } = useI18n();

  const [selectedSql, setSelectedSql] = useState('');
  const [running, setRunning] = useState(false);
  const [activeRequestId, setActiveRequestId] = useState<string | null>(null);
  const cancelledRef = useRef(false);

  const [result, setResult] = useState<QueryResultResponse | null>(null);
  const [explainResult, setExplainResult] = useState<ExplainResponse | null>(null);
  const [diagnostics, setDiagnostics] = useState<SqlDiagnosticItem[]>([]);
  const [jumpToLine, setJumpToLine] = useState<{ line: number; nonce: number } | null>(null);

  const [policyReport, setPolicyReport] = useState<PolicyCheckResponse | null>(null);
  const [policyModalOpen, setPolicyModalOpen] = useState(false);

  const [resultLayout, setResultLayout] = useState<'vertical' | 'horizontal' | 'editor_only'>('vertical');
  const [maxRows, setMaxRows] = useState<number>(1000);
  const [databases, setDatabases] = useState<string[]>([]);
  const [activeBottomTab, setActiveBottomTab] = useState<string>('result-0');
  const [inspectedCell, setInspectedCell] = useState<InspectedCellPayload | null>(null);

  // Load database list for the selected connection in Row 2
  useEffect(() => {
    if (!asset) {
      setDatabases([]);
      return;
    }
    let active = true;
    (async () => {
      try {
        const res = await api.getWorkbenchSchema(asset.id, asset.dbName);
        if (!active) return;
        const list =
          res.databases && res.databases.length > 0
            ? res.databases
            : asset.dbName
            ? [asset.dbName]
            : [];
        setDatabases(list);
      } catch {
        if (active) {
          setDatabases(asset.dbName ? [asset.dbName] : []);
        }
      }
    })();
    return () => {
      active = false;
    };
  }, [asset]);

  // Debounced live C++ SQL diagnostics
  useEffect(() => {
    if (!asset) return;
    if (!sql.trim()) {
      setDiagnostics([]);
      return;
    }
    const timer = window.setTimeout(async () => {
      try {
        const res = await api.diagnoseSql(asset.id, {
          driver: asset.driverKey,
          database,
          sql
        });
        setDiagnostics(res.diagnostics || []);
      } catch {
        // silent for background lint
      }
    }, 450);
    return () => window.clearTimeout(timer);
  }, [asset, database, sql]);

  const jumpEditorTo = useCallback((line: number) => {
    setJumpToLine({ line, nonce: Date.now() });
  }, []);

  const resultSets = useMemo<QueryResultSet[]>(() => {
    if (!result) return [];
    if (result.resultSets && result.resultSets.length > 0) return result.resultSets;
    if (result.columns && result.columns.length > 0) {
      return [
        {
          title: '结果 1',
          columns: result.columns,
          columnTypes: result.columnTypes,
          rows: result.rows,
          affectedRows: result.affectedRows,
          elapsedMs: result.elapsedMs,
          truncated: result.truncated,
          cellTruncated: result.cellTruncated,
          error: result.error
        }
      ];
    }
    return [];
  }, [result]);

  const activeResultSet = useMemo<QueryResultResponse | null>(() => {
    if (!activeBottomTab.startsWith('result-')) {
      if (resultSets.length > 0) {
        const rs = resultSets[0];
        return {
          ...rs,
          elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
          truncated: Boolean(rs.truncated ?? result?.truncated),
          cellTruncated: Boolean(rs.cellTruncated ?? result?.cellTruncated)
        };
      }
      return result;
    }
    const idx = Number(activeBottomTab.replace('result-', ''));
    const rs = resultSets[idx];
    if (!rs) return result;
    return {
      columns: rs.columns,
      columnTypes: rs.columnTypes,
      rows: rs.rows,
      affectedRows: rs.affectedRows,
      elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
      truncated: Boolean(rs.truncated ?? result?.truncated),
      cellTruncated: Boolean(rs.cellTruncated ?? result?.cellTruncated),
      maskedCount: result?.maskedCount,
      appliedEnvPolicy: result?.appliedEnvPolicy,
      error: rs.error
    };
  }, [activeBottomTab, resultSets, result]);

  const handleRun = useCallback(
    async (useSelection: boolean) => {
      if (!asset) return;
      const sqlToRun = (useSelection && selectedSql.trim() ? selectedSql : sql).trim();
      if (!sqlToRun) {
        message.warning('请输入 SQL 语句');
        return;
      }
      const reqId = `req-${Date.now()}`;
      setActiveRequestId(reqId);
      cancelledRef.current = false;
      setRunning(true);
      try {
        const res = await api.runWorkbenchQuery(asset.id, {
          requestId: reqId,
          database,
          sql: sqlToRun,
          maxRows
        });
        if (cancelledRef.current) return;
        if (res.requestId) setActiveRequestId(res.requestId);
        setResult(res);
        if ((res.resultSets && res.resultSets.length > 0) || res.columns.length > 0) {
          setActiveBottomTab('result-0');
        } else {
          setActiveBottomTab('messages');
        }
      } catch (err) {
        if (!cancelledRef.current) {
          const msg = err instanceof Error ? err.message : '查询执行失败';
          message.error(msg);
          setResult({
            columns: [],
            columnTypes: [],
            rows: [],
            affectedRows: 0,
            elapsedMs: 0,
            truncated: false,
            cellTruncated: false,
            error: msg,
            messages: [msg]
          });
          setActiveBottomTab('messages');
        }
      } finally {
        setRunning(false);
        setActiveRequestId(null);
      }
    },
    [asset, database, maxRows, selectedSql, sql]
  );

  const handleStop = async () => {
    cancelledRef.current = true;
    const reqId = activeRequestId;
    setRunning(false);
    setActiveRequestId(null);
    if (reqId) {
      try {
        await api.cancelQuery(reqId);
      } catch {
        // ignore cancel error
      }
    }
    message.info('已发送停止查询请求');
  };

  const handleFormatCpp = async () => {
    if (!sql.trim()) return;
    if (!asset) {
      onChangeSql(formatSqlQuick(sql));
      return;
    }
    try {
      const res = await api.formatSql(asset.id, { driver: asset.driverKey, sql });
      onChangeSql(res.formattedSql || formatSqlQuick(sql));
      message.success('已完成 SQL 格式化');
    } catch {
      onChangeSql(formatSqlQuick(sql));
    }
  };

  const handleExplain = async () => {
    if (!asset) return;
    const targetSql = (selectedSql.trim() || sql).trim();
    if (!targetSql) {
      message.warning('请输入要分析执行计划的 SQL');
      return;
    }
    try {
      const res = await api.explainSql(asset.id, { database, sql: targetSql });
      setExplainResult(res);
      setActiveBottomTab('explain');
    } catch (err) {
      message.error(err instanceof Error ? err.message : 'EXPLAIN 分析失败');
    }
  };

  const handlePolicyCheck = async () => {
    if (!asset) return;
    const sqlToCheck = (selectedSql.trim() || sql).trim();
    if (!sqlToCheck) return;
    try {
      const rep = await api.policyCheck(asset.id, { database, sql: sqlToCheck });
      setPolicyReport(rep);
      setPolicyModalOpen(true);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '策略预检失败');
    }
  };

  const handleExport = (fmt: 'csv' | 'json' | 'sql_insert') => {
    const target = activeResultSet;
    if (!target || target.rows.length === 0) {
      message.warning('暂无可导出的查询结果');
      return;
    }
    const policy = envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier));
    if (policy && target.rows.length > policy.exportRowCap) {
      Modal.confirm({
        title: '超出免审导出行数阈值',
        content: `当前环境 (${asset?.envTier}) 直接导出上限为 ${policy.exportRowCap} 行，建议转为「数据导出工单」审批下载。`,
        okText: '转导出工单',
        onOk: () => navigate('/tickets', { state: { prefillSql: sql, assetId: asset?.id, kind: 'data_export' } })
      });
      return;
    }

    let content = '';
    let ext = fmt === 'sql_insert' ? 'sql' : fmt;
    let mime = 'text/plain;charset=utf-8;';

    if (fmt === 'json') {
      const objects = target.rows.map((r) => {
        const o: Record<string, unknown> = {};
        target.columns.forEach((c, idx) => {
          o[c] = r[idx];
        });
        return o;
      });
      content = JSON.stringify(objects, null, 2);
      mime = 'application/json';
    } else if (fmt === 'sql_insert') {
      const tableMatch = /\bFROM\s+([a-zA-Z0-9_."`]+)/i.exec(sql);
      const tblName = tableMatch ? tableMatch[1] : 'exported_table';
      const cols = target.columns.join(', ');
      content = target.rows
        .map((r) => {
          const vals = r
            .map((cell) => {
              if (cell === null || cell === undefined) return 'NULL';
              if (typeof cell === 'number' || typeof cell === 'boolean') return String(cell);
              return `'${String(cell).replace(/'/g, "''")}'`;
            })
            .join(', ');
          return `INSERT INTO ${tblName} (${cols}) VALUES (${vals});`;
        })
        .join('\n');
    } else {
      const esc = (v: unknown) => `"${String(v ?? '').replace(/"/g, '""')}"`;
      content = [target.columns.map(esc).join(','), ...target.rows.map((r) => r.map(esc).join(','))].join('\n');
      mime = 'text/csv;charset=utf-8;';
    }

    const blob = new Blob([content], { type: mime });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-export-${Date.now()}.${ext}`;
    a.click();
    URL.revokeObjectURL(url);
    message.success(`已导出 ${target.rows.length} 行 (${ext.toUpperCase()})`);
  };

  const snippetMenuItems: MenuProps['items'] = SQL_SNIPPETS.map((sn) => ({
    key: sn.key,
    label: sn.label,
    onClick: () => {
      onChangeSql(sql.trim() ? `${sql.trimEnd()}\n\n${sn.sql}` : sn.sql);
    }
  }));

  const exportMenuItems: MenuProps['items'] = [
    { key: 'csv', label: '导出 CSV', onClick: () => handleExport('csv') },
    { key: 'json', label: '导出 JSON', onClick: () => handleExport('json') },
    { key: 'sql_insert', label: '导出 SQL INSERT', onClick: () => handleExport('sql_insert') }
  ];

  const errorCount = diagnostics.filter((d) => d.severity === 'error').length;
  const warnCount = diagnostics.filter((d) => d.severity === 'warning').length;

  const flatPlanRows = useMemo(() => flattenPlanNodes(explainResult?.planTree), [explainResult]);

  const resultTabs = useMemo<NonNullable<TabsProps['items']>>(() => {
    const items: NonNullable<TabsProps['items']> = resultSets.map((rs, idx) => ({
      key: `result-${idx}`,
      label: rs.title || `结果 ${idx + 1}`,
      children: (
        <div style={{ display: 'flex', flexDirection: 'column', height: '100%', minHeight: 0, overflow: 'hidden' }}>
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 6, padding: '4px 10px', flexShrink: 0 }}>
            <Space size={6} wrap>
              <Tag>{t('workbench.rowsInfo', { rows: rs.rows.length, ms: rs.elapsedMs ?? result?.elapsedMs ?? 0 })}</Tag>
              {Boolean(result?.maskedCount) && (
                <Tag color="purple">{t('workbench.maskedInfo', { count: result?.maskedCount || 0 })}</Tag>
              )}
              {result?.appliedEnvPolicy && <Tag color="blue">{result.appliedEnvPolicy}</Tag>}
              {rs.truncated && <Tag color="warning">结果已截断 (Bounded)</Tag>}
            </Space>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              点击任意单元格可打开 JSON / XML / YAML / Hex 检视器
            </Typography.Text>
          </div>
          <div style={{ flex: '1 1 0', height: 0, minHeight: 0, overflow: 'hidden' }}>
            <VirtualResultGrid
              result={{
                columns: rs.columns,
                columnTypes: rs.columnTypes,
                rows: rs.rows,
                affectedRows: rs.affectedRows,
                elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
                truncated: Boolean(rs.truncated),
                cellTruncated: Boolean(rs.cellTruncated),
                error: rs.error
              }}
              onInspectCell={setInspectedCell}
            />
          </div>
        </div>
      )
    }));

    if (items.length === 0) {
      items.push({
        key: 'result-0',
        label: '结果 1',
        children: (
          <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
            <Empty description="执行 SQL 后在此查看查询结果网格" />
          </div>
        )
      });
    }

    items.push({
      key: 'messages',
      label: result?.error ? '消息 (错误)' : '消息',
      children: (
        <div
          className="qs-mono"
          style={{
            height: '100%',
            overflow: 'auto',
            padding: 12,
            borderRadius: 6,
            border: `1px solid ${themeSpec.colors.borderSubtle}`,
            background: themeSpec.colors.bgSubtle,
            fontSize: 12.5,
            lineHeight: 1.7
          }}
        >
          {!result ? (
            <Typography.Text type="secondary">暂无执行消息</Typography.Text>
          ) : (
            <Space direction="vertical" style={{ width: '100%' }} size={6}>
              {result.error && <Alert type="error" showIcon message={result.error} />}
              <div>影响行数：{result.affectedRows}</div>
              <div>执行耗时：{result.elapsedMs} ms</div>
              {result.appliedEnvPolicy && <div>环境策略：{result.appliedEnvPolicy}</div>}
              {Boolean(result.maskedCount) && <div>动态脱敏字段数：{result.maskedCount}</div>}
              {result.messages?.map((m, i) => (
                <div key={i}>{m}</div>
              ))}
            </Space>
          )}
        </div>
      )
    });

    items.push({
      key: 'explain',
      label: '执行计划',
      children: !explainResult ? (
        <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
          <Empty description="点击工具栏「EXPLAIN 执行计划」生成分析" />
        </div>
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, height: '100%', overflow: 'auto' }}>
          {explainResult.summary && <Alert type="info" showIcon message={explainResult.summary} />}
          {explainResult.warnings?.map((w, i) => (
            <Alert key={i} type="warning" showIcon message={w} />
          ))}
          {flatPlanRows.length > 0 && (
            <Table
              size="small"
              pagination={false}
              rowKey="id"
              dataSource={flatPlanRows}
              columns={[
                {
                  title: '算子 (Operation)',
                  dataIndex: 'operation',
                  render: (op: string, row) => (
                    <span className="qs-mono" style={{ paddingLeft: row.depth * 18 }}>
                      {row.depth > 0 ? '↳ ' : ''}
                      {op}
                    </span>
                  )
                },
                { title: '对象', dataIndex: 'object', render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                { title: 'Cost', dataIndex: 'cost' },
                { title: '预估行数', dataIndex: 'rows' },
                { title: '耗时 (ms)', dataIndex: 'actualTimeMs' }
              ]}
            />
          )}
          <div style={{ height: 180, flexShrink: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor value={explainResult.rawPlan} language="text" readOnly />
          </div>
        </div>
      )
    });

    items.push({
      key: 'diagnostics',
      label: (
        <Space size={4}>
          <span>诊断</span>
          {diagnostics.length > 0 && (
            <Tag color={errorCount > 0 ? 'error' : 'warning'} style={{ margin: 0 }}>
              {diagnostics.length}
            </Tag>
          )}
        </Space>
      ),
      children: (
        <Table
          size="small"
          pagination={false}
          rowKey={(r, idx) => `${r.line}-${r.code || idx}`}
          dataSource={diagnostics}
          locale={{ emptyText: 'C++ SQL 诊断无错误或告警' }}
          onRow={(record) => ({
            style: { cursor: 'pointer' },
            onClick: () => jumpEditorTo(record.line)
          })}
          columns={[
            {
              title: '级别',
              dataIndex: 'severity',
              width: 90,
              render: (s: SqlDiagnosticItem['severity']) => (
                <Tag color={s === 'error' ? 'error' : s === 'warning' ? 'warning' : 'processing'}>
                  {s.toUpperCase()}
                </Tag>
              )
            },
            { title: '行号', dataIndex: 'line', width: 70, render: (l: number) => <span className="qs-mono">L{l}</span> },
            { title: '规则码', dataIndex: 'code', width: 170, render: (c?: string) => <span className="qs-mono">{c || '-'}</span> },
            { title: '说明 (点击跳转)', dataIndex: 'message' }
          ]}
        />
      )
    });

    return items;
  }, [resultSets, result, explainResult, flatPlanRows, diagnostics, errorCount, themeSpec, t, jumpEditorTo]);

  const dbOptions = useMemo(() => {
    const merged = new Set<string>(databases);
    if (database) merged.add(database);
    if (asset?.dbName) merged.add(asset.dbName);
    return Array.from(merged).filter(Boolean);
  }, [databases, database, asset?.dbName]);

  const editorSection = (
    <div className="qs-flat-pane">
      {/* Row 1: Tool strip */}
      <div
        style={{
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 6,
          padding: '5px 10px',
          background: themeSpec.colors.bgPanelHeader,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space wrap size={6}>
          <Dropdown menu={{ items: snippetMenuItems }}>
            <Button size="small" icon={<SnippetsOutlined />}>
              {t('workbench.snippets')}
            </Button>
          </Dropdown>
          <Button size="small" icon={<FormatPainterOutlined />} onClick={() => void handleFormatCpp()}>
            {t('workbench.formatSql')}
          </Button>
          <Button size="small" icon={<SafetyCertificateOutlined />} onClick={() => void handlePolicyCheck()}>
            {t('workbench.policyCheck')}
          </Button>
          <Button size="small" icon={<ApartmentOutlined />} onClick={() => void handleExplain()}>
            EXPLAIN
          </Button>
          <Button size="small" icon={<HistoryOutlined />} onClick={onOpenHistory}>
            {t('workbench.history')}
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            onClick={() =>
              navigate('/tickets', {
                state: { prefillSql: sql, assetId: asset?.id, kind: 'sql_change' }
              })
            }
          >
            {t('workbench.submitTicket')}
          </Button>
        </Space>

        <Segmented
          size="small"
          value={resultLayout}
          onChange={(val) => setResultLayout(val as 'vertical' | 'horizontal' | 'editor_only')}
          options={[
            { value: 'vertical', icon: <ColumnHeightOutlined />, label: '下方' },
            { value: 'horizontal', icon: <ColumnWidthOutlined />, label: '右侧' },
            { value: 'editor_only', icon: <ExpandOutlined />, label: '专注编辑' }
          ]}
        />
      </div>

      {/* Row 2: Context & Execute strip */}
      <div
        style={{
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 6,
          padding: '5px 10px',
          background: themeSpec.colors.bgSurface,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space wrap size={6}>
          <Select
            size="small"
            style={{ minWidth: 185, maxWidth: 260 }}
            value={asset?.id}
            onChange={(nextAssetId) => onChangeAsset(nextAssetId)}
            placeholder="选择数据库连接"
            options={dbAssets.map((a) => ({
              value: a.id,
              label: `${a.assetName} (${a.driverKey})`
            }))}
          />
          {dbOptions.length > 0 && (
            <Select
              size="small"
              style={{ minWidth: 125, maxWidth: 190 }}
              value={database || dbOptions[0]}
              onChange={(nextDb) => onChangeDatabase(nextDb)}
              prefix={<DatabaseOutlined />}
              options={dbOptions.map((d) => ({ value: d, label: d }))}
            />
          )}
          <Tooltip title="运行 SQL (⌘/Ctrl + Enter)">
            <Button
              size="small"
              type="primary"
              icon={<CaretRightOutlined />}
              loading={running}
              disabled={!asset}
              onClick={() => void handleRun(false)}
            >
              运行
            </Button>
          </Tooltip>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={!asset || !selectedSql.trim() || running}
            onClick={() => void handleRun(true)}
          >
            运行选中
          </Button>
          <Button
            size="small"
            danger
            icon={<StopOutlined />}
            disabled={!running}
            onClick={() => void handleStop()}
          >
            停止
          </Button>
        </Space>

        <Space size={6}>
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              缓存上限
            </Typography.Text>
            <Select
              size="small"
              value={maxRows}
              onChange={(val) => setMaxRows(Number(val))}
              style={{ width: 82 }}
              options={[100, 500, 1000, 5000].map((n) => ({ value: n, label: String(n) }))}
            />
          </Space>
          <Dropdown menu={{ items: exportMenuItems }}>
            <Button size="small" icon={<DownloadOutlined />}>
              {t('common.export')}
            </Button>
          </Dropdown>
        </Space>
      </div>

      {/* Editor */}
      <div
        style={{
          flex: '1 1 0',
          height: 0,
          minHeight: 0,
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden'
        }}
      >
        <CodeMirrorEditor
          value={sql}
          onChange={onChangeSql}
          onSelectionChange={setSelectedSql}
          onRunShortcut={() => void handleRun(Boolean(selectedSql.trim()))}
          diagnostics={diagnostics}
          jumpToLine={jumpToLine}
          language="sql"
          dialect={asset?.driverKey}
          schemaTables={schemaCompletionMap}
          flat
        />
      </div>

      {/* Live Diagnostics Status Bar */}
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 8,
          padding: '4px 10px',
          background: themeSpec.colors.bgSubtle,
          borderTop: `1px solid ${themeSpec.colors.borderSubtle}`,
          minHeight: 26,
          flexShrink: 0,
          overflowX: 'auto'
        }}
      >
        <Space size={6} style={{ flexWrap: 'nowrap' }}>
          <BugOutlined style={{ color: errorCount > 0 ? themeSpec.colors.danger : warnCount > 0 ? themeSpec.colors.warning : themeSpec.colors.success }} />
          {diagnostics.length === 0 ? (
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              实时 SQL 诊断正常（⌘/Ctrl+Enter 执行）
            </Typography.Text>
          ) : (
            diagnostics.slice(0, 4).map((d, i) => (
              <Tag
                key={`${d.line}-${i}`}
                color={d.severity === 'error' ? 'error' : d.severity === 'warning' ? 'warning' : 'processing'}
                style={{ cursor: 'pointer', margin: 0 }}
                onClick={() => jumpEditorTo(d.line)}
              >
                L{d.line}: {d.message}
              </Tag>
            ))
          )}
          {diagnostics.length > 4 && (
            <Button size="small" type="link" style={{ padding: 0, height: 'auto' }} onClick={() => setActiveBottomTab('diagnostics')}>
              +{diagnostics.length - 4} 更多
            </Button>
          )}
        </Space>
        <Typography.Text type="secondary" style={{ fontSize: 11, whiteSpace: 'nowrap' }}>
          {database || asset?.dbName || '-'} · {asset?.driverKey || 'sql'}
        </Typography.Text>
      </div>
    </div>
  );

  const resultSection = (
    <div className="qs-flat-pane">
      <Tabs
        className="qs-workbench-tabs qs-workbench-tabs--inner"
        size="small"
        activeKey={activeBottomTab}
        onChange={setActiveBottomTab}
        items={resultTabs}
      />
    </div>
  );

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', minHeight: 0, minWidth: 0, overflow: 'hidden' }}>
      {resultLayout === 'editor_only' ? (
        editorSection
      ) : (
        <SplitPane
          direction={resultLayout}
          storageKey={`quesail_wb_query_split_${tabKey}_${resultLayout}`}
          defaultRatio={resultLayout === 'vertical' ? 0.45 : 0.5}
          minFirstPx={140}
          minSecondPx={180}
          first={editorSection}
          second={resultSection}
        />
      )}

      <CellInspectorDrawer cell={inspectedCell} onClose={() => setInspectedCell(null)} />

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
                  prefillSql: sql,
                  rollbackSql: policyReport?.rollbackPlan?.rollbackSql,
                  assetId: asset?.id,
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
                <div style={{ height: 150, marginTop: 6, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor value={policyReport.rollbackPlan.rollbackSql} language="sql" readOnly />
                </div>
              </div>
            )}
          </Space>
        )}
      </Modal>
    </div>
  );
};
