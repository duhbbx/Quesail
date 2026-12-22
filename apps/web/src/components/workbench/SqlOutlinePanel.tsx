import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Button, Input, Spin, Tree, Typography } from 'antd';
import type { DataNode } from 'antd/es/tree';
import {
  BranchesOutlined,
  CloseOutlined,
  CodeOutlined,
  CompassOutlined,
  FilterOutlined,
  FunctionOutlined,
  NodeCollapseOutlined,
  NodeExpandOutlined,
  NodeIndexOutlined,
  TableOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { SqlOutlineNode } from '../../api/sqlOutlineClient';

const WIDTH_STORAGE_KEY = 'quesail_wb_sql_outline_width_v1';
const DEFAULT_WIDTH = 220;
const MIN_WIDTH = 156;
const MAX_WIDTH = 400;

interface SqlOutlinePanelProps {
  roots: SqlOutlineNode[];
  partial?: boolean;
  truncated?: boolean;
  loading?: boolean;
  error?: string | null;
  cursorOffset: number;
  hasSql: boolean;
  onJumpToLine: (line: number) => void;
  onClose: () => void;
}

interface IndexedNode {
  key: string;
  node: SqlOutlineNode;
  depth: number;
  parentKey: string | null;
}

function loadStoredWidth(): number {
  try {
    const raw = Number(localStorage.getItem(WIDTH_STORAGE_KEY));
    if (Number.isFinite(raw) && raw >= MIN_WIDTH && raw <= MAX_WIDTH) return Math.round(raw);
  } catch {
    // Ignore storage errors in restricted environments.
  }
  return DEFAULT_WIDTH;
}

function pickNodeIcon(label: string, hasChildren: boolean, depth: number): React.ReactNode {
  const upper = label.trim().toUpperCase();
  if (upper.startsWith('WITH') || upper.startsWith('CTE')) return <BranchesOutlined />;
  if (upper.startsWith('CREATE FUNCTION') || upper.startsWith('CREATE PROCEDURE') || upper.startsWith('FUNCTION')) {
    return <FunctionOutlined />;
  }
  if (
    upper.startsWith('CREATE TABLE') ||
    upper.startsWith('ALTER TABLE') ||
    upper.startsWith('DROP TABLE') ||
    upper.startsWith('FROM') ||
    upper.startsWith('JOIN')
  ) {
    return <TableOutlined />;
  }
  if (upper.startsWith('WHERE') || upper.startsWith('HAVING') || upper.startsWith('FILTER')) {
    return <FilterOutlined />;
  }
  if (depth === 0 || hasChildren) return <CodeOutlined />;
  return <NodeIndexOutlined />;
}

function countNodes(nodes: SqlOutlineNode[]): number {
  let total = 0;
  for (const n of nodes) {
    total += 1;
    if (n.children && n.children.length > 0) total += countNodes(n.children);
  }
  return total;
}

function collectDefaultExpandedKeys(nodes: SqlOutlineNode[], prefix = '', depth = 0, out: string[] = []): string[] {
  nodes.forEach((n, idx) => {
    const key = prefix ? `${prefix}-${idx}` : String(idx);
    if (depth <= 1 && n.children && n.children.length > 0) {
      out.push(key);
      collectDefaultExpandedKeys(n.children, key, depth + 1, out);
    }
  });
  return out;
}

function collectAllBranchKeys(nodes: SqlOutlineNode[], prefix = '', out: string[] = []): string[] {
  nodes.forEach((n, idx) => {
    const key = prefix ? `${prefix}-${idx}` : String(idx);
    if (n.children && n.children.length > 0) {
      out.push(key);
      collectAllBranchKeys(n.children, key, out);
    }
  });
  return out;
}

function findActiveNodeKey(roots: SqlOutlineNode[], cursorOffset: number): string | null {
  let bestKey: string | null = null;
  let bestSpan = Number.POSITIVE_INFINITY;
  let bestDepth = -1;
  let fallbackKey: string | null = null;
  let fallbackBegin = -1;

  const visit = (nodes: SqlOutlineNode[], prefix: string, depth: number) => {
    nodes.forEach((n, idx) => {
      const key = prefix ? `${prefix}-${idx}` : String(idx);
      const begin = Number.isFinite(n.begin) ? n.begin : 0;
      const end = Number.isFinite(n.end) ? Math.max(n.end, begin) : begin;
      if (begin <= cursorOffset && cursorOffset <= end) {
        const span = end - begin;
        if (depth > bestDepth || (depth === bestDepth && span <= bestSpan)) {
          bestKey = key;
          bestDepth = depth;
          bestSpan = span;
        }
      } else if (depth === 0 && begin <= cursorOffset && begin >= fallbackBegin) {
        fallbackKey = key;
        fallbackBegin = begin;
      }
      if (n.children && n.children.length > 0) visit(n.children, key, depth + 1);
    });
  };
  visit(roots, '', 0);
  return bestKey ?? fallbackKey;
}

function getAncestorKeys(key: string): string[] {
  const parts = key.split('-');
  const ancestors: string[] = [];
  for (let i = 1; i < parts.length; i += 1) {
    ancestors.push(parts.slice(0, i).join('-'));
  }
  return ancestors;
}

export const SqlOutlinePanel: React.FC<SqlOutlinePanelProps> = ({
  roots,
  partial,
  truncated,
  loading,
  error,
  cursorOffset,
  hasSql,
  onJumpToLine,
  onClose
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const c = themeSpec.colors;

  const [width, setWidth] = useState<number>(loadStoredWidth);
  const [dragging, setDragging] = useState(false);
  const [filterText, setFilterText] = useState('');
  const [expandedKeys, setExpandedKeys] = useState<string[]>([]);
  const dragRef = useRef<{ startX: number; startWidth: number } | null>(null);
  const seenKeysRef = useRef<Set<string>>(new Set());

  const totalNodes = useMemo(() => countNodes(roots), [roots]);
  const showFilter = totalNodes > 6;

  useEffect(() => {
    try {
      localStorage.setItem(WIDTH_STORAGE_KEY, String(width));
    } catch {
      // Ignore storage write errors.
    }
  }, [width]);

  // Auto-expand newly appearing depth <= 1 nodes while preserving manual collapse on known keys.
  useEffect(() => {
    const defaults = collectDefaultExpandedKeys(roots);
    setExpandedKeys((prev) => {
      const next = new Set(prev);
      for (const k of defaults) {
        if (!seenKeysRef.current.has(k)) {
          next.add(k);
        }
      }
      seenKeysRef.current = new Set(defaults);
      return Array.from(next);
    });
  }, [roots]);

  const activeKey = useMemo(() => findActiveNodeKey(roots, cursorOffset), [roots, cursorOffset]);

  useEffect(() => {
    if (!activeKey) return;
    const ancestors = getAncestorKeys(activeKey);
    if (ancestors.length === 0) return;
    setExpandedKeys((prev) => {
      const missing = ancestors.filter((a) => !prev.includes(a));
      return missing.length > 0 ? [...prev, ...missing] : prev;
    });
  }, [activeKey]);

  const handleResizeStart = useCallback(
    (e: React.MouseEvent<HTMLDivElement>) => {
      e.preventDefault();
      dragRef.current = { startX: e.clientX, startWidth: width };
      setDragging(true);
      const onMove = (ev: MouseEvent) => {
        if (!dragRef.current) return;
        const delta = ev.clientX - dragRef.current.startX;
        const nextWidth = Math.max(MIN_WIDTH, Math.min(MAX_WIDTH, Math.round(dragRef.current.startWidth + delta)));
        setWidth(nextWidth);
      };
      const onUp = () => {
        dragRef.current = null;
        setDragging(false);
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
      };
      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    },
    [width]
  );

  const { treeData, indexMap } = useMemo(() => {
    const keyword = filterText.trim().toLowerCase();
    const map = new Map<string, IndexedNode>();

    const build = (nodes: SqlOutlineNode[], prefix: string, depth: number, parentKey: string | null): DataNode[] => {
      const result: DataNode[] = [];
      nodes.forEach((node, idx) => {
        const key = prefix ? `${prefix}-${idx}` : String(idx);
        map.set(key, { key, node, depth, parentKey });
        const children = node.children ? build(node.children, key, depth + 1, key) : [];
        const matchedSelf = !keyword || node.label.toLowerCase().includes(keyword);
        if (keyword && !matchedSelf && children.length === 0) return;
        const lineText = `L${Math.max(1, node.line || 1)}`;
        result.push({
          key,
          children: children.length > 0 ? children : undefined,
          title: (
            <div
              onClick={() => onJumpToLine(Math.max(1, node.line || 1))}
              style={{
                display: 'flex',
                alignItems: 'center',
                gap: 6,
                minWidth: 0,
                paddingRight: 4,
                fontSize: 12,
                lineHeight: '20px'
              }}
              title={`${node.label} (${lineText})`}
            >
              <span style={{ color: node.recovered ? c.warning : c.textSecondary, flexShrink: 0, fontSize: 11 }}>
                {node.recovered ? <WarningOutlined /> : pickNodeIcon(node.label, Boolean(node.children?.length), depth)}
              </span>
              <span
                className="qs-mono"
                style={{
                  flex: '1 1 auto',
                  minWidth: 0,
                  overflow: 'hidden',
                  textOverflow: 'ellipsis',
                  whiteSpace: 'nowrap',
                  color: c.textPrimary,
                  fontSize: 11.5
                }}
              >
                {node.label}
              </span>
              <span
                style={{
                  flexShrink: 0,
                  color: c.textMuted,
                  fontSize: 10.5,
                  fontVariantNumeric: 'tabular-nums'
                }}
              >
                {lineText}
              </span>
            </div>
          )
        });
      });
      return result;
    };

    return { treeData: build(roots, '', 0, null), indexMap: map };
  }, [roots, filterText, c.warning, c.textSecondary, c.textPrimary, c.textMuted, onJumpToLine]);

  return (
    <div
      style={{
        position: 'relative',
        width,
        minWidth: MIN_WIDTH,
        maxWidth: MAX_WIDTH,
        flexShrink: 0,
        display: 'flex',
        flexDirection: 'column',
        background: c.bgSubtle,
        borderRight: `1px solid ${c.borderSubtle}`,
        overflow: 'hidden'
      }}
    >
      {/* Header */}
      <div
        style={{
          height: 30,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          padding: '0 6px 0 8px',
          borderBottom: `1px solid ${c.borderSubtle}`,
          background: c.bgPanelHeader,
          flexShrink: 0,
          gap: 4
        }}
      >
        <div style={{ display: 'flex', alignItems: 'center', gap: 5, minWidth: 0 }}>
          <CompassOutlined style={{ fontSize: 12, color: c.accent, flexShrink: 0 }} />
          <Typography.Text
            strong
            style={{
              fontSize: 12,
              color: c.textPrimary,
              whiteSpace: 'nowrap',
              overflow: 'hidden',
              textOverflow: 'ellipsis'
            }}
          >
            SQL 结构
          </Typography.Text>
          <span
            style={{
              fontSize: 10.5,
              lineHeight: '16px',
              padding: '0 5px',
              borderRadius: 8,
              background: c.bgHover,
              color: c.textSecondary,
              fontVariantNumeric: 'tabular-nums',
              flexShrink: 0
            }}
          >
            {totalNodes}
          </span>
          {loading && <Spin size="small" style={{ marginLeft: 2, transform: 'scale(0.75)' }} />}
        </div>
        <div style={{ display: 'flex', alignItems: 'center', gap: 1, flexShrink: 0 }}>
          <Button
            type="text"
            size="small"
            icon={<NodeExpandOutlined style={{ fontSize: 11 }} />}
            onClick={() => setExpandedKeys(collectAllBranchKeys(roots))}
            title={t('outline.expandAll')}
            style={{ width: 22, height: 22, minWidth: 22, padding: 0, color: c.textSecondary }}
          />
          <Button
            type="text"
            size="small"
            icon={<NodeCollapseOutlined style={{ fontSize: 11 }} />}
            onClick={() => setExpandedKeys([])}
            title={t('outline.collapseAll')}
            style={{ width: 22, height: 22, minWidth: 22, padding: 0, color: c.textSecondary }}
          />
          <Button
            type="text"
            size="small"
            icon={<CloseOutlined style={{ fontSize: 11 }} />}
            onClick={onClose}
            title="隐藏结构导航"
            style={{ width: 22, height: 22, minWidth: 22, padding: 0, color: c.textSecondary }}
          />
        </div>
      </div>

      {/* Optional Filter */}
      {showFilter && (
        <div style={{ padding: '4px 6px', borderBottom: `1px solid ${c.borderSubtle}`, flexShrink: 0 }}>
          <Input
            size="small"
            allowClear
            value={filterText}
            onChange={(e) => setFilterText(e.target.value)}
            placeholder="筛选节点"
            style={{ fontSize: 12 }}
          />
        </div>
      )}

      {/* Body */}
      <div style={{ flex: '1 1 0', overflow: 'auto', padding: '4px 2px' }}>
        {!hasSql ? (
          <div style={{ padding: '16px 10px', textAlign: 'center' }}>
            <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
              输入 SQL 后显示结构导航
            </Typography.Text>
          </div>
        ) : error ? (
          <div style={{ padding: '12px 10px' }}>
            <Typography.Text style={{ fontSize: 11.5, color: c.warning }}>{error}</Typography.Text>
          </div>
        ) : treeData.length === 0 ? (
          <div style={{ padding: '16px 10px', textAlign: 'center' }}>
            <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
              {loading ? '正在解析 SQL 结构' : filterText.trim() ? '无匹配的结构节点' : '未识别到 SQL 结构节点'}
            </Typography.Text>
          </div>
        ) : (
          <Tree
            className="qs-nav-tree"
            blockNode
            showLine={false}
            treeData={treeData}
            expandedKeys={expandedKeys}
            onExpand={(keys) => setExpandedKeys(keys.map(String))}
            selectedKeys={activeKey ? [activeKey] : []}
            onSelect={(keys) => {
              const first = keys[0];
              if (first == null) return;
              const hit = indexMap.get(String(first));
              if (hit) onJumpToLine(Math.max(1, hit.node.line || 1));
            }}
            style={{ background: 'transparent' }}
          />
        )}
      </div>

      {/* Footer status hints */}
      {(truncated || partial) && (
        <div
          style={{
            padding: '3px 8px',
            borderTop: `1px solid ${c.borderSubtle}`,
            background: c.bgPanelHeader,
            flexShrink: 0,
            fontSize: 10.5,
            color: c.warning,
            lineHeight: '15px'
          }}
        >
          {truncated ? '内容较长，仅展示前段结构' : '包含未完整语句，已容错解析'}
        </div>
      )}

      {/* Right-edge resize handle */}
      <div
        onMouseDown={handleResizeStart}
        title="拖动调整结构导航宽度"
        style={{
          position: 'absolute',
          top: 0,
          right: 0,
          bottom: 0,
          width: 4,
          cursor: 'col-resize',
          background: dragging ? c.accent : 'transparent',
          transition: 'background 0.12s ease',
          zIndex: 4
        }}
        onMouseEnter={(e) => {
          if (!dragging) e.currentTarget.style.background = c.accent;
        }}
        onMouseLeave={(e) => {
          if (!dragging) e.currentTarget.style.background = 'transparent';
        }}
      />
    </div>
  );
};
