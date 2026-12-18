import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Segmented,
  Space,
  Switch,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CopyOutlined,
  DiffOutlined,
  ExclamationCircleOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import type { ObjectDiffItem } from '../../types/api';

interface TicketObjectDiffCardProps {
  objectDiffs?: ObjectDiffItem[];
  compact?: boolean;
}

interface DiffLine {
  kind: 'same' | 'removed' | 'added';
  oldNum?: number;
  newNum?: number;
  text: string;
}

interface SplitDiffRow {
  leftNum?: number;
  leftText: string;
  leftKind: 'same' | 'removed' | 'empty';
  rightNum?: number;
  rightText: string;
  rightKind: 'same' | 'added' | 'empty';
}

const OBJECT_KIND_LABELS: Record<string, string> = {
  table: '表',
  view: '视图',
  materialized_view: '物化视图',
  function: '函数',
  procedure: '存储过程',
  trigger: '触发器',
  package: '程序包'
};

const CHANGE_TYPE_LABELS: Record<string, { label: string; color: string }> = {
  create: { label: '新建', color: 'success' },
  alter: { label: '修改', color: 'processing' },
  replace: { label: '替换重建', color: 'warning' },
  drop: { label: '删除', color: 'error' }
};

const CATEGORY_LABELS: Record<string, string> = {
  column: '列定义',
  index: '索引',
  constraint: '约束',
  foreign_key: '外键',
  parameter: '参数签名',
  return_type: '返回值',
  projection: '输出列',
  dependency: '依赖对象',
  transaction: '事务边界',
  attribute: '对象属性',
  statement: '语句逻辑',
  object: '对象结构'
};

const ACTION_LABELS: Record<string, string> = {
  added: '新增',
  removed: '移除',
  modified: '变更',
  renamed: '重命名',
  reordered: '重排'
};

function computeLineDiff(beforeText: string, afterText: string): DiffLine[] {
  const normBefore = beforeText.replace(/\r\n/g, '\n');
  const normAfter = afterText.replace(/\r\n/g, '\n');
  const a = normBefore.trim() === '' ? [] : normBefore.split('\n');
  const b = normAfter.trim() === '' ? [] : normAfter.split('\n');
  const m = a.length;
  const n = b.length;

  if (m * n > 200000) {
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

function buildSplitRows(diffLines: DiffLine[]): SplitDiffRow[] {
  const rows: SplitDiffRow[] = [];
  let i = 0;
  while (i < diffLines.length) {
    const ln = diffLines[i];
    if (ln.kind === 'same') {
      rows.push({
        leftNum: ln.oldNum,
        leftText: ln.text,
        leftKind: 'same',
        rightNum: ln.newNum,
        rightText: ln.text,
        rightKind: 'same'
      });
      i++;
      continue;
    }
    const removedChunk: DiffLine[] = [];
    const addedChunk: DiffLine[] = [];
    while (i < diffLines.length && diffLines[i].kind !== 'same') {
      if (diffLines[i].kind === 'removed') {
        removedChunk.push(diffLines[i]);
      } else {
        addedChunk.push(diffLines[i]);
      }
      i++;
    }
    const pairLen = Math.max(removedChunk.length, addedChunk.length);
    for (let k = 0; k < pairLen; k++) {
      const rem = removedChunk[k];
      const add = addedChunk[k];
      rows.push({
        leftNum: rem?.oldNum,
        leftText: rem?.text ?? '',
        leftKind: rem ? 'removed' : 'empty',
        rightNum: add?.newNum,
        rightText: add?.text ?? '',
        rightKind: add ? 'added' : 'empty'
      });
    }
  }
  return rows;
}

function filterChangedIndices(flags: boolean[], contextLines = 3): Set<number> {
  const visible = new Set<number>();
  for (let i = 0; i < flags.length; i++) {
    if (!flags[i]) continue;
    const start = Math.max(0, i - contextLines);
    const end = Math.min(flags.length - 1, i + contextLines);
    for (let j = start; j <= end; j++) {
      visible.add(j);
    }
  }
  return visible;
}

export const TicketObjectDiffCard: React.FC<TicketObjectDiffCardProps> = ({
  objectDiffs,
  compact = false
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const ed = themeSpec.editor;

  const [selectedIdx, setSelectedIdx] = useState(0);
  const [viewMode, setViewMode] = useState<'split' | 'unified'>(compact ? 'unified' : 'split');
  const [onlyChanged, setOnlyChanged] = useState(false);

  const list = objectDiffs || [];
  const active = list[Math.min(selectedIdx, Math.max(0, list.length - 1))];

  const beforeText = active?.beforeDdl || '';
  const afterText = active?.afterDdl ?? active?.changeSql ?? '';

  const diffLines = useMemo(() => computeLineDiff(beforeText, afterText), [beforeText, afterText]);
  const splitRows = useMemo(() => buildSplitRows(diffLines), [diffLines]);

  const visibleUnifiedIdx = useMemo(() => {
    if (!onlyChanged) return null;
    const set = filterChangedIndices(diffLines.map((d) => d.kind !== 'same'));
    return set;
  }, [onlyChanged, diffLines]);

  const visibleSplitIdx = useMemo(() => {
    if (!onlyChanged) return null;
    const set = filterChangedIndices(splitRows.map((r) => r.leftKind !== 'same' || r.rightKind !== 'same'));
    return set;
  }, [onlyChanged, splitRows]);

  if (!active) {
    return null;
  }

  const copyDdl = (txt: string, label: string) => {
    if (!txt) {
      message.info(`${label}为空`);
      return;
    }
    navigator.clipboard?.writeText(txt);
    message.success(`已复制${label}`);
  };

  const changeMeta = CHANGE_TYPE_LABELS[active.changeType] || {
    label: active.changeType || '变更',
    color: 'default'
  };
  const kindLabel = OBJECT_KIND_LABELS[active.objectKind] || active.objectKind || '对象';
  const fullName = active.schema ? `${active.schema}.${active.objectName}` : active.objectName;
  const semanticChanges = active.semanticChanges || [];
  const syntaxDiagnostics = active.syntaxDiagnostics || [];
  const isFetchError = Boolean(
    active.sourceNote && /未能连接|拉取.*失败|未能在目标库中查找|未能拉取/.test(active.sourceNote)
  );

  return (
    <Card
      size="small"
      title={
        <Space size={8} wrap>
          <DiffOutlined style={{ color: c.accent }} />
          <span>对象变更对比与语义分析</span>
          <Tag color="blue" style={{ margin: 0 }}>
            {kindLabel}
          </Tag>
          <Tag color={changeMeta.color} style={{ margin: 0 }}>
            {changeMeta.label}
          </Tag>
          <span className="qs-mono" style={{ fontSize: 12.5 }}>
            {fullName}
          </span>
          {active.hasBreakingChange && (
            <Tag color="error" icon={<ExclamationCircleOutlined />} style={{ margin: 0 }}>
              含破坏性变更
            </Tag>
          )}
          <Tag color="success" style={{ margin: 0 }}>
            +{active.addedLines}
          </Tag>
          <Tag color="error" style={{ margin: 0 }}>
            -{active.removedLines}
          </Tag>
        </Space>
      }
      extra={
        list.length > 1 ? (
          <Segmented
            size="small"
            value={Math.min(selectedIdx, list.length - 1)}
            onChange={(val) => setSelectedIdx(Number(val))}
            options={list.map((item, idx) => ({
              value: idx,
              label: `${OBJECT_KIND_LABELS[item.objectKind] || item.objectKind}: ${item.objectName}`
            }))}
          />
        ) : undefined
      }
      styles={{
        body: { padding: compact ? 10 : 12, display: 'flex', flexDirection: 'column', gap: 10 }
      }}
    >
      {/* Semantic Summary & Source Note */}
      <Alert
        type={
          isFetchError || active.hasBreakingChange
            ? 'error'
            : semanticChanges.some((s) => s.severity === 'warning')
            ? 'warning'
            : 'info'
        }
        showIcon
        message={active.summary || `${kindLabel} ${fullName} 变更语义分析`}
        description={
          active.sourceNote ? (
            <Typography.Text style={{ fontSize: 12, color: isFetchError ? c.danger : c.textSecondary }}>
              {active.sourceNote}
            </Typography.Text>
          ) : undefined
        }
      />

      {/* Syntax & Semantic Analysis List */}
      {semanticChanges.length > 0 && (
        <div
          style={{
            border: `1px solid ${c.borderSubtle}`,
            borderRadius: 6,
            background: c.bgCanvas,
            padding: '8px 10px',
            display: 'flex',
            flexDirection: 'column',
            gap: 6
          }}
        >
          <Typography.Text strong style={{ fontSize: 12 }}>
            语法 / 语义变更明细（{semanticChanges.length} 项）
          </Typography.Text>
          <div style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
            {semanticChanges.map((sc, idx) => {
              const sevColor = sc.severity === 'breaking' ? 'error' : sc.severity === 'warning' ? 'warning' : 'default';
              const sevText = sc.severity === 'breaking' ? '破坏性' : sc.severity === 'warning' ? '需关注' : '常规';
              return (
                <div
                  key={`${sc.category}-${sc.target}-${idx}`}
                  style={{
                    display: 'flex',
                    flexDirection: 'column',
                    gap: 3,
                    padding: '5px 8px',
                    borderRadius: 4,
                    background: c.bgSurface,
                    border: `1px solid ${c.borderSubtle}`
                  }}
                >
                  <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 6 }}>
                    <Space size={6} wrap>
                      <Tag color={sevColor} style={{ margin: 0, fontSize: 11 }}>
                        {sevText}
                      </Tag>
                      <Tag style={{ margin: 0, fontSize: 11 }}>
                        {CATEGORY_LABELS[sc.category] || sc.category}
                      </Tag>
                      <Tag color="processing" style={{ margin: 0, fontSize: 11 }}>
                        {ACTION_LABELS[sc.action] || sc.action}
                      </Tag>
                      <span className="qs-mono" style={{ fontSize: 12, fontWeight: 600 }}>
                        {sc.target}
                      </span>
                    </Space>
                    <Typography.Text style={{ fontSize: 12, color: c.textPrimary }}>
                      {sc.summary}
                    </Typography.Text>
                  </div>
                  {(sc.before || sc.after) && (
                    <div
                      className="qs-mono"
                      style={{
                        display: 'flex',
                        alignItems: 'center',
                        flexWrap: 'wrap',
                        gap: 8,
                        fontSize: 11.5,
                        color: c.textSecondary,
                        paddingLeft: 2
                      }}
                    >
                      {sc.before && (
                        <span style={{ color: c.danger, background: ed.errorBg, padding: '1px 6px', borderRadius: 3 }}>
                          - {sc.before}
                        </span>
                      )}
                      {sc.before && sc.after && <span>→</span>}
                      {sc.after && (
                        <span style={{ color: c.success, background: c.accentSoft, padding: '1px 6px', borderRadius: 3 }}>
                          + {sc.after}
                        </span>
                      )}
                    </div>
                  )}
                </div>
              );
            })}
          </div>
        </div>
      )}

      {/* SQL Diagnostics if reported */}
      {syntaxDiagnostics.length > 0 && (
        <Alert
          type={syntaxDiagnostics.some((d) => d.severity === 'error') ? 'error' : 'warning'}
          showIcon
          message={`语法 / 词法诊断（${syntaxDiagnostics.length} 项）`}
          description={
            <div style={{ display: 'flex', flexDirection: 'column', gap: 2, fontSize: 12 }}>
              {syntaxDiagnostics.slice(0, 6).map((d, idx) => (
                <div key={idx}>
                  {d.line ? `第 ${d.line} 行${d.column ? `:${d.column}` : ''}：` : ''}
                  {d.message}
                </div>
              ))}
            </div>
          }
        />
      )}

      {/* Old vs New Definition Diff Viewer */}
      <div
        style={{
          border: `1px solid ${c.borderSubtle}`,
          borderRadius: 6,
          overflow: 'hidden',
          background: ed.background
        }}
      >
        <div
          style={{
            padding: '6px 10px',
            background: c.bgPanelHeader,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8
          }}
        >
          <Space size={8}>
            <Typography.Text strong style={{ fontSize: 12 }}>
              新旧对象定义对比（变更前 vs 变更后）
            </Typography.Text>
            <Switch
              size="small"
              checked={onlyChanged}
              onChange={setOnlyChanged}
              checkedChildren="仅变更"
              unCheckedChildren="完整"
            />
          </Space>
          <Space size={6} wrap>
            <Segmented
              size="small"
              value={viewMode}
              onChange={(v) => setViewMode(v as 'split' | 'unified')}
              options={[
                { value: 'split', label: '分栏对比' },
                { value: 'unified', label: '合并对比' }
              ]}
            />
            {beforeText && (
              <Button size="small" icon={<CopyOutlined />} onClick={() => copyDdl(beforeText, '变更前定义')}>
                复制旧定义
              </Button>
            )}
            {afterText && (
              <Button size="small" icon={<CopyOutlined />} onClick={() => copyDdl(afterText, '变更后定义')}>
                复制新定义
              </Button>
            )}
          </Space>
        </div>

        <div
          className="qs-mono"
          style={{
            maxHeight: compact ? 240 : 340,
            overflow: 'auto',
            fontSize: 12,
            lineHeight: 1.55,
            color: ed.foreground
          }}
        >
          {viewMode === 'split' ? (
            <div style={{ minWidth: 640 }}>
              <div
                style={{
                  display: 'grid',
                  gridTemplateColumns: '1fr 1fr',
                  borderBottom: `1px solid ${c.borderSubtle}`,
                  background: c.bgSubtle,
                  fontSize: 11.5,
                  fontWeight: 600,
                  color: c.textSecondary
                }}
              >
                <div style={{ padding: '4px 10px', borderRight: `1px solid ${c.borderSubtle}` }}>
                  变更前（原库对象定义）
                  {!beforeText
                    ? isFetchError
                      ? ' · 拉取原定义失败（请点击「重算影响面」重试）'
                      : !active.existedBefore
                      ? ' · 无（新建对象）'
                      : ''
                    : ''}
                </div>
                <div style={{ padding: '4px 10px' }}>
                  变更后（目标对象定义）{active.changeType === 'drop' ? ' · 已删除' : ''}
                </div>
              </div>
              {splitRows.length === 0 ? (
                <div style={{ padding: 14, color: c.textMuted, textAlign: 'center' }}>
                  暂无可对比的对象定义文本
                </div>
              ) : (
                splitRows.map((row, idx) => {
                  if (visibleSplitIdx && !visibleSplitIdx.has(idx)) {
                    const prevVisible = visibleSplitIdx.has(idx - 1);
                    if (prevVisible) {
                      return (
                        <div
                          key={`fold-${idx}`}
                          style={{
                            padding: '2px 10px',
                            background: c.bgSubtle,
                            color: c.textMuted,
                            fontSize: 11,
                            borderBottom: `1px solid ${c.borderSubtle}`
                          }}
                        >
                          ⋯ 未变更行已折叠 ⋯
                        </div>
                      );
                    }
                    return null;
                  }
                  const leftBg =
                    row.leftKind === 'removed' ? ed.errorBg : row.leftKind === 'empty' ? c.bgSubtle : 'transparent';
                  const rightBg =
                    row.rightKind === 'added' ? c.accentSoft : row.rightKind === 'empty' ? c.bgSubtle : 'transparent';
                  const leftFg = row.leftKind === 'removed' ? c.danger : ed.foreground;
                  const rightFg = row.rightKind === 'added' ? c.success : ed.foreground;
                  return (
                    <div
                      key={idx}
                      style={{
                        display: 'grid',
                        gridTemplateColumns: '1fr 1fr',
                        borderBottom: `1px solid ${c.borderSubtle}`
                      }}
                    >
                      <div
                        style={{
                          display: 'flex',
                          padding: '1px 8px',
                          background: leftBg,
                          color: leftFg,
                          borderRight: `1px solid ${c.borderSubtle}`,
                          whiteSpace: 'pre-wrap',
                          wordBreak: 'break-all'
                        }}
                      >
                        <span style={{ width: 34, color: c.textMuted, userSelect: 'none', flexShrink: 0 }}>
                          {row.leftNum ?? ''}
                        </span>
                        <span style={{ width: 16, userSelect: 'none', flexShrink: 0 }}>
                          {row.leftKind === 'removed' ? '-' : ' '}
                        </span>
                        <span style={{ flex: 1 }}>{row.leftText}</span>
                      </div>
                      <div
                        style={{
                          display: 'flex',
                          padding: '1px 8px',
                          background: rightBg,
                          color: rightFg,
                          whiteSpace: 'pre-wrap',
                          wordBreak: 'break-all'
                        }}
                      >
                        <span style={{ width: 34, color: c.textMuted, userSelect: 'none', flexShrink: 0 }}>
                          {row.rightNum ?? ''}
                        </span>
                        <span style={{ width: 16, userSelect: 'none', flexShrink: 0 }}>
                          {row.rightKind === 'added' ? '+' : ' '}
                        </span>
                        <span style={{ flex: 1 }}>{row.rightText}</span>
                      </div>
                    </div>
                  );
                })
              )}
            </div>
          ) : diffLines.length === 0 ? (
            <div style={{ padding: 14, color: c.textMuted, textAlign: 'center' }}>暂无可对比的对象定义文本</div>
          ) : (
            diffLines.map((ln, idx) => {
              if (visibleUnifiedIdx && !visibleUnifiedIdx.has(idx)) {
                if (visibleUnifiedIdx.has(idx - 1)) {
                  return (
                    <div
                      key={`ufold-${idx}`}
                      style={{
                        padding: '2px 10px',
                        background: c.bgSubtle,
                        color: c.textMuted,
                        fontSize: 11
                      }}
                    >
                      ⋯ 未变更行已折叠 ⋯
                    </div>
                  );
                }
                return null;
              }
              return (
                <div
                  key={idx}
                  style={{
                    display: 'flex',
                    padding: '1px 10px',
                    background:
                      ln.kind === 'removed'
                        ? ed.errorBg
                        : ln.kind === 'added'
                        ? c.accentSoft
                        : 'transparent',
                    color:
                      ln.kind === 'removed' ? c.danger : ln.kind === 'added' ? c.success : ed.foreground,
                    whiteSpace: 'pre-wrap',
                    wordBreak: 'break-all'
                  }}
                >
                  <span style={{ width: 38, color: c.textMuted, userSelect: 'none', flexShrink: 0 }}>
                    {ln.oldNum ?? ''}
                  </span>
                  <span style={{ width: 38, color: c.textMuted, userSelect: 'none', flexShrink: 0 }}>
                    {ln.newNum ?? ''}
                  </span>
                  <span style={{ width: 16, userSelect: 'none', flexShrink: 0 }}>
                    {ln.kind === 'removed' ? '-' : ln.kind === 'added' ? '+' : ' '}
                  </span>
                  <span style={{ flex: 1 }}>{ln.text}</span>
                </div>
              );
            })
          )}
        </div>
      </div>
    </Card>
  );
};
