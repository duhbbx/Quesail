import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Alert, Button, Space, Spin, Tag, Typography, message } from 'antd';
import {
  BugOutlined,
  CheckOutlined,
  CopyOutlined,
  DiffOutlined,
  FormatPainterOutlined,
  ReloadOutlined,
  SendOutlined,
  SplitCellsOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { sqlLspClient } from '../../api/sqlLspClient';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  CatalogNode,
  ObjectSourceResponse,
  SqlDiagnosticItem,
  SymbolInfoResponse
} from '../../types/api';
import { CodeMirrorEditor, formatSqlQuick, type CompletionRequest } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import { showErrorModal } from '../ErrorDialog';
import { canDdlAssetDirectly } from '../../utils/engineProfiles';

interface ObjectSourceTabViewProps {
  asset: AssetItem | null;
  node: CatalogNode;
  onGotoSymbol?: (info: SymbolInfoResponse) => void;
}

interface DiffLine {
  kind: 'same' | 'removed' | 'added';
  oldNum?: number;
  newNum?: number;
  text: string;
}

function computeLineDiff(beforeText: string, afterText: string): DiffLine[] {
  const a = beforeText.split('\n');
  const b = afterText.split('\n');
  const m = a.length;
  const n = b.length;

  // Fallback for huge files to avoid O(m*n) memory blowup
  if (m * n > 250000) {
    const out: DiffLine[] = [];
    const maxLen = Math.max(m, n);
    for (let i = 0; i < maxLen; i++) {
      if (i < m && i < n && a[i] === b[i]) {
        out.push({ kind: 'same', oldNum: i + 1, newNum: i + 1, text: a[i] });
      } else {
        if (i < m) out.push({ kind: 'removed', oldNum: i + 1, text: a[i] });
        if (i < n) out.push({ kind: 'added', newNum: i + 1, text: b[i] });
      }
    }
    return out;
  }

  const dp: number[][] = Array.from({ length: m + 1 }, () => new Array<number>(n + 1).fill(0));
  for (let i = m - 1; i >= 0; i--) {
    for (let j = n - 1; j >= 0; j--) {
      dp[i][j] = a[i] === b[j] ? 1 + dp[i + 1][j + 1] : Math.max(dp[i + 1][j], dp[i][j + 1]);
    }
  }

  const result: DiffLine[] = [];
  let i = 0;
  let j = 0;
  while (i < m && j < n) {
    if (a[i] === b[j]) {
      result.push({ kind: 'same', oldNum: i + 1, newNum: j + 1, text: a[i] });
      i++;
      j++;
    } else if (dp[i + 1][j] >= dp[i][j + 1]) {
      result.push({ kind: 'removed', oldNum: i + 1, text: a[i] });
      i++;
    } else {
      result.push({ kind: 'added', newNum: j + 1, text: b[j] });
      j++;
    }
  }
  while (i < m) {
    result.push({ kind: 'removed', oldNum: i + 1, text: a[i] });
    i++;
  }
  while (j < n) {
    result.push({ kind: 'added', newNum: j + 1, text: b[j] });
    j++;
  }
  return result;
}

function splitPackageSource(sqlText: string): { spec: string; body: string } {
  const re = /(?:^|\n)\s*CREATE\s+(?:OR\s+REPLACE\s+)?(?:EDITIONABLE\s+|NONEDITIONABLE\s+)?PACKAGE\s+BODY\b/im;
  const match = re.exec(sqlText);
  if (!match) {
    return { spec: sqlText, body: '' };
  }
  const idx = match.index + (sqlText[match.index] === '\n' ? 1 : 0);
  return {
    spec: sqlText.slice(0, idx).trimEnd(),
    body: sqlText.slice(idx).trimStart()
  };
}

function combinePackageSource(spec: string, body: string): string {
  const s = spec.trimEnd();
  const b = body.trimStart();
  if (!b) return s;
  if (!s) return b;
  return `${s}\n\n${b}`;
}

export const ObjectSourceTabView: React.FC<ObjectSourceTabViewProps> = ({ asset, node, onGotoSymbol }) => {
  const { envPolicies, themeSpec, hasCapability, openTicketModal } = useApp();

  const [loading, setLoading] = useState(false);
  const [sourceInfo, setSourceInfo] = useState<ObjectSourceResponse | null>(null);
  const [originalSql, setOriginalSql] = useState('');
  const [sql, setSql] = useState('');
  const [showDiff, setShowDiff] = useState(false);
  const [packageSplitMode, setPackageSplitMode] = useState(true);
  const [diagnostics, setDiagnostics] = useState<SqlDiagnosticItem[]>([]);
  const [jumpToLine, setJumpToLine] = useState<{ line: number; nonce: number } | null>(null);
  const [applying, setApplying] = useState(false);

  const isPackageObject = useMemo(() => {
    const k = (sourceInfo?.kind || node.kind || '').toLowerCase();
    const d = (asset?.driverKey || '').toLowerCase();
    const isPkgDriver =
      d.includes('oracle') || d.includes('dameng') || d === 'dm' || d.includes('opengauss') || d.includes('mogdb') || d === '';
    return k === 'package' && isPkgDriver;
  }, [sourceInfo?.kind, node.kind, asset?.driverKey]);

  const isDirty = sql !== originalSql;
  const diffLines = useMemo(() => (showDiff ? computeLineDiff(originalSql, sql) : []), [showDiff, originalSql, sql]);
  const pkgParts = useMemo(() => splitPackageSource(sql), [sql]);

  const loadSource = useCallback(async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await api.getObjectSource(asset.id, node);
      const loadedSql = res.sourceSql || res.ddl || '';
      setSourceInfo(res);
      setOriginalSql(loadedSql);
      setSql(loadedSql);
    } catch (err) {
      showErrorModal({
        key: `obj-source-load:${asset.id}:${node.name}`,
        title: `加载对象 ${node.name} 源码失败`,
        error: err,
        asset
      });
    } finally {
      setLoading(false);
    }
  }, [asset, node]);

  useEffect(() => {
    void loadSource();
  }, [loadSource]);

  const lspTabId = `obj:${asset?.id || ''}:${node.id}`;
  const docVersionRef = useRef(0);

  useEffect(() => {
    return sqlLspClient.onDiagnostics(lspTabId, (ev) => {
      if (ev.version === docVersionRef.current) {
        setDiagnostics(ev.diagnostics || []);
      }
    });
  }, [lspTabId]);

  useEffect(() => {
    return () => {
      sqlLspClient.closeDoc(lspTabId);
    };
  }, [lspTabId]);

  useEffect(() => {
    const version = ++docVersionRef.current;
    if (!asset || !sql.trim()) {
      setDiagnostics([]);
      if (asset && sqlLspClient.isConnected()) {
        sqlLspClient.syncDoc({
          tabId: lspTabId,
          assetId: asset.id,
          database: node.database || asset.dbName,
          schema: node.schema,
          version,
          sql
        });
      }
      return;
    }

    if (sqlLspClient.isConnected()) {
      sqlLspClient.syncDoc({
        tabId: lspTabId,
        assetId: asset.id,
        database: node.database || asset.dbName,
        schema: node.schema,
        version,
        sql
      });
      return;
    }

    const ctrl = new AbortController();
    const timer = window.setTimeout(async () => {
      try {
        const res = await api.diagnoseSql(
          asset.id,
          {
            driver: asset.driverKey,
            database: node.database || asset.dbName,
            schema: node.schema,
            sql
          },
          ctrl.signal
        );
        if (!ctrl.signal.aborted && docVersionRef.current === version) {
          setDiagnostics(res.diagnostics || []);
        }
      } catch {
        // ignore background lint error / cancellation
      }
    }, 450);
    return () => {
      ctrl.abort();
      window.clearTimeout(timer);
    };
  }, [asset, lspTabId, node.database, node.schema, sql]);

  const activePolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)),
    [envPolicies, asset]
  );

  const canDirectApply = Boolean(
    asset &&
      sourceInfo?.editable !== false &&
      !asset.readOnly &&
      asset.envTier !== 'prod' &&
      !activePolicy?.requireTicket &&
      (activePolicy ? activePolicy.allowDirectDdl : true) &&
      canDdlAssetDirectly(
        asset,
        hasCapability('query:write_direct'),
        hasCapability('assets:manage'),
        node.database || asset.dbName
      )
  );

  const handleRequestCompletions = useCallback(
    async ({ sql: docSql, cursor, explicit, signal }: CompletionRequest) => {
      if (!asset) return null;
      return sqlLspClient.requestCompletion(
        lspTabId,
        asset.id,
        {
          driver: asset.driverKey,
          database: node.database || asset.dbName,
          schema: node.schema,
          sql: docSql,
          cursor,
          maxItems: 64,
          automatic: !explicit,
          version: docVersionRef.current
        },
        signal
      );
    },
    [asset, lspTabId, node.database, node.schema]
  );

  const handleLookupSymbol = useCallback(
    async ({ sql: docSql, cursor }: { sql: string; cursor: number }) => {
      if (!asset) return null;
      return sqlLspClient.requestHover(lspTabId, asset.id, {
        driver: asset.driverKey,
        database: node.database || asset.dbName,
        schema: node.schema,
        sql: docSql,
        cursor,
        version: docVersionRef.current
      });
    },
    [asset, lspTabId, node.database, node.schema]
  );

  const handleFormat = async () => {
    if (!asset || !sql.trim()) return;
    try {
      const res = await api.formatSql(asset.id, { driver: asset.driverKey, sql });
      setSql(res.formattedSql || formatSqlQuick(sql));
    } catch {
      setSql(formatSqlQuick(sql));
    }
  };

  const handleApplyDirect = async () => {
    if (!asset || !sql.trim()) return;
    setApplying(true);
    try {
      await api.runWorkbenchQuery(asset.id, {
        database: node.database || asset.dbName,
        sql
      });
      message.success(`${node.name} 源码已直接编译/应用`);
      await loadSource();
    } catch (err) {
      showErrorModal({
        key: `obj-source-apply:${asset.id}:${node.name}`,
        title: `应用对象 ${node.name} 源码失败`,
        error: err,
        asset
      });
    } finally {
      setApplying(false);
    }
  };

  if (loading && !sourceInfo) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Spin />
      </div>
    );
  }

  return (
    <div className="qs-flat-pane">
      <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8, alignItems: 'center', padding: '6px 10px', borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`, flexShrink: 0 }}>
        <Space wrap size={6}>
          <Tag color="blue">{(sourceInfo?.kind || node.kind).toUpperCase()}</Tag>
          <Typography.Text strong className="qs-mono">
            {node.schema ? `${node.schema}.${node.name}` : node.name}
          </Typography.Text>
          {sourceInfo?.health === 'invalid' && <Tag color="error">失效对象</Tag>}
          {sourceInfo?.health === 'warning' && <Tag color="warning">存在告警</Tag>}
          {sourceInfo?.health === 'healthy' && <Tag color="success">正常</Tag>}
          {isDirty && <Tag color="warning">未保存修改</Tag>}
        </Space>

        <Space wrap size={6}>
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadSource()}>
            刷新源码
          </Button>
          <Button
            size="small"
            type={showDiff ? 'primary' : 'default'}
            icon={<DiffOutlined />}
            onClick={() => setShowDiff((v) => !v)}
          >
            变更对比
          </Button>
          {isPackageObject && (
            <Button
              size="small"
              type={packageSplitMode ? 'primary' : 'default'}
              icon={<SplitCellsOutlined />}
              onClick={() => {
                setShowDiff(false);
                setPackageSplitMode((v) => !v);
              }}
            >
              Spec / Body 分栏
            </Button>
          )}
          <Button size="small" icon={<FormatPainterOutlined />} onClick={() => void handleFormat()}>
            格式化 (C++)
          </Button>
          <Button
            size="small"
            icon={<CopyOutlined />}
            onClick={() => {
              navigator.clipboard?.writeText(sql);
              message.success('已复制源码 / DDL');
            }}
          >
            复制源码
          </Button>
          {canDirectApply && (
            <Button
              size="small"
              type="primary"
              icon={<CheckOutlined />}
              loading={applying}
              onClick={() => void handleApplyDirect()}
            >
              直接应用
            </Button>
          )}
          <Button
            size="small"
            type={canDirectApply ? 'default' : 'primary'}
            icon={<SendOutlined />}
            onClick={() => {
              const rawKind = (sourceInfo?.kind || node.kind || 'view').toLowerCase();
              const objectKind = rawKind === 'materializedview' ? 'materialized_view' : rawKind;
              openTicketModal({
                sql,
                assetId: asset?.id,
                database: node.database || asset?.dbName,
                schema: node.schema,
                kind: 'ddl_change',
                title: `对象源码变更: ${node.schema ? `${node.schema}.${node.name}` : node.name}`,
                objectHints: [
                  {
                    objectKind,
                    schema: node.schema,
                    objectName: node.name,
                    nodeKey: node.rawKey,
                    changeType: originalSql.trim() ? 'replace' : 'create',
                    existedBefore: Boolean(originalSql.trim()),
                    beforeDdl: originalSql,
                    afterDdl: sql,
                    changeSql: sql,
                    addedLines: 0,
                    removedLines: 0,
                    summary: '',
                    hasBreakingChange: false
                  }
                ]
              });
            }}
          >
            提交变更工单
          </Button>
        </Space>
      </div>

      {sourceInfo?.statusMessage && (
        <Alert
          type={sourceInfo.health === 'invalid' ? 'error' : 'warning'}
          showIcon
          message={sourceInfo.statusMessage}
          style={{ padding: '4px 10px' }}
        />
      )}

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
        {showDiff ? (
          <div
            className="qs-mono"
            style={{
              flex: 1,
              overflow: 'auto',
              fontSize: 12,
              lineHeight: 1.6,
              background: themeSpec.editor.background,
              color: themeSpec.editor.foreground
            }}
          >
            <div
              style={{
                padding: '6px 12px',
                borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
                background: themeSpec.colors.bgSubtle,
                display: 'flex',
                justifyContent: 'space-between',
                alignItems: 'center'
              }}
            >
              <Typography.Text strong style={{ fontSize: 12 }}>
                源码变更对比（原始版本 vs 当前编辑）
              </Typography.Text>
              <Space size={8}>
                <Tag color="error" style={{ margin: 0 }}>
                  - 删除 {diffLines.filter((d) => d.kind === 'removed').length} 行
                </Tag>
                <Tag color="success" style={{ margin: 0 }}>
                  + 新增 {diffLines.filter((d) => d.kind === 'added').length} 行
                </Tag>
              </Space>
            </div>
            {diffLines.map((ln, idx) => (
              <div
                key={idx}
                style={{
                  display: 'flex',
                  padding: '0 10px',
                  background:
                    ln.kind === 'removed'
                      ? themeSpec.editor.errorBg
                      : ln.kind === 'added'
                      ? themeSpec.colors.accentSoft
                      : 'transparent',
                  color:
                    ln.kind === 'removed'
                      ? themeSpec.colors.danger
                      : ln.kind === 'added'
                      ? themeSpec.colors.success
                      : themeSpec.editor.foreground,
                  whiteSpace: 'pre-wrap',
                  wordBreak: 'break-all'
                }}
              >
                <span style={{ width: 42, color: themeSpec.colors.textMuted, userSelect: 'none', flexShrink: 0 }}>
                  {ln.oldNum ?? ''}
                </span>
                <span style={{ width: 42, color: themeSpec.colors.textMuted, userSelect: 'none', flexShrink: 0 }}>
                  {ln.newNum ?? ''}
                </span>
                <span style={{ width: 18, userSelect: 'none', flexShrink: 0 }}>
                  {ln.kind === 'removed' ? '-' : ln.kind === 'added' ? '+' : ' '}
                </span>
                <span style={{ flex: 1 }}>{ln.text}</span>
              </div>
            ))}
          </div>
        ) : isPackageObject && packageSplitMode ? (
          <SplitPane
            direction="horizontal"
            storageKey={`quesail_pkg_split_${node.id}`}
            defaultRatio={0.5}
            minFirstPx={220}
            minSecondPx={220}
            first={
              <div className="qs-flat-pane">
                <div
                  style={{
                    padding: '4px 10px',
                    fontSize: 12,
                    fontWeight: 600,
                    background: themeSpec.colors.bgSubtle,
                    borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
                  }}
                >
                  Package Specification (包头定义)
                </div>
                <CodeMirrorEditor
                  value={pkgParts.spec}
                  onChange={(nextSpec) => setSql(combinePackageSource(nextSpec, pkgParts.body))}
                  onRequestCompletions={handleRequestCompletions}
                  onLookupSymbol={handleLookupSymbol}
                  onGotoSymbol={onGotoSymbol}
                  language="sql"
                  dialect={asset?.driverKey}
                  readOnly={sourceInfo?.editable === false}
                  flat
                />
              </div>
            }
            second={
              <div className="qs-flat-pane">
                <div
                  style={{
                    padding: '4px 10px',
                    fontSize: 12,
                    fontWeight: 600,
                    background: themeSpec.colors.bgSubtle,
                    borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
                  }}
                >
                  Package Body (包体实现)
                </div>
                <CodeMirrorEditor
                  value={pkgParts.body}
                  onChange={(nextBody) => setSql(combinePackageSource(pkgParts.spec, nextBody))}
                  onRequestCompletions={handleRequestCompletions}
                  onLookupSymbol={handleLookupSymbol}
                  onGotoSymbol={onGotoSymbol}
                  language="sql"
                  dialect={asset?.driverKey}
                  readOnly={sourceInfo?.editable === false}
                  flat
                />
              </div>
            }
          />
        ) : (
          <CodeMirrorEditor
            value={sql}
            onChange={setSql}
            onRequestCompletions={handleRequestCompletions}
            onLookupSymbol={handleLookupSymbol}
            onGotoSymbol={onGotoSymbol}
            diagnostics={diagnostics}
            jumpToLine={jumpToLine}
            language="sql"
            dialect={asset?.driverKey}
            readOnly={sourceInfo?.editable === false}
            flat
          />
        )}
      </div>

      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          gap: 6,
          padding: '4px 10px',
          background: themeSpec.colors.bgSubtle,
          borderTop: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0,
          overflowX: 'auto'
        }}
      >
        <BugOutlined
          style={{
            color: diagnostics.some((d) => d.severity === 'error')
              ? themeSpec.colors.danger
              : diagnostics.length > 0
              ? themeSpec.colors.warning
              : themeSpec.colors.success
          }}
        />
        {diagnostics.length === 0 ? (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            源码诊断通过
          </Typography.Text>
        ) : (
          diagnostics.map((d, i) => (
            <Tag
              key={i}
              color={d.severity === 'error' ? 'error' : 'warning'}
              style={{ cursor: 'pointer', margin: 0 }}
              onClick={() => setJumpToLine({ line: d.line, nonce: Date.now() })}
            >
              L{d.line}: {d.message}
            </Tag>
          ))
        )}
      </div>
    </div>
  );
};
