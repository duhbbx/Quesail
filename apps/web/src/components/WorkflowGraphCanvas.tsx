import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ReactFlow,
  Background,
  Controls,
  MiniMap,
  Handle,
  Position,
  MarkerType,
  addEdge,
  type Connection,
  type Edge,
  type Node,
  type NodeProps,
  type OnEdgesChange,
  type OnNodesChange,
  type ReactFlowInstance
} from '@xyflow/react';
import '@xyflow/react/dist/style.css';
import { Tag } from 'antd';
import {
  PlayCircleOutlined,
  SafetyCertificateOutlined,
  BranchesOutlined,
  AuditOutlined,
  BellOutlined,
  ThunderboltOutlined,
  CheckCircleOutlined,
  CloseCircleOutlined
} from '@ant-design/icons';
import type { WorkflowGraphEdge, WorkflowGraphNode, WorkflowNodeConfig, WorkflowNodeKind } from '../types/api';
import { useApp } from '../contexts/AppContext';

export type RuntimeNodeStatus = 'completed' | 'active' | 'rejected' | 'pending';

interface QuesailNodeData extends WorkflowNodeConfig {
  runtimeStatus?: RuntimeNodeStatus;
  [key: string]: unknown;
}

const NODE_META: Record<
  WorkflowNodeKind,
  { icon: React.ReactNode; badge: string; accentType: 'info' | 'warn' | 'success' | 'danger' | 'accent' }
> = {
  start: { icon: <PlayCircleOutlined />, badge: 'START', accentType: 'success' },
  policy_check: { icon: <SafetyCertificateOutlined />, badge: 'POLICY', accentType: 'info' },
  condition: { icon: <BranchesOutlined />, badge: 'GATEWAY', accentType: 'warn' },
  approval: { icon: <AuditOutlined />, badge: 'APPROVAL', accentType: 'accent' },
  cc_notify: { icon: <BellOutlined />, badge: 'CC', accentType: 'info' },
  execute: { icon: <ThunderboltOutlined />, badge: 'EXECUTE', accentType: 'warn' },
  end: { icon: <CheckCircleOutlined />, badge: 'END', accentType: 'success' }
};

const QuesailWorkflowNode: React.FC<NodeProps<Node<QuesailNodeData>>> = ({ data, selected }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const meta = NODE_META[data.kind] || NODE_META.approval;

  const status = data.runtimeStatus;
  let borderColor = selected ? c.accent : c.border;
  let bgColor = c.bgSurface;
  let statusBadge: React.ReactNode = null;

  if (status === 'completed') {
    borderColor = c.success;
    bgColor = c.badgeDevBg;
    statusBadge = <CheckCircleOutlined style={{ color: c.success }} />;
  } else if (status === 'active') {
    borderColor = c.accent;
    bgColor = c.accentSoft;
    statusBadge = <Tag color="processing" style={{ margin: 0, fontSize: 10 }}>当前</Tag>;
  } else if (status === 'rejected') {
    borderColor = c.danger;
    bgColor = c.badgeProdBg;
    statusBadge = <CloseCircleOutlined style={{ color: c.danger }} />;
  }

  return (
    <div
      style={{
        minWidth: 175,
        maxWidth: 230,
        padding: '10px 12px',
        borderRadius: 8,
        background: bgColor,
        border: `2px solid ${borderColor}`,
        color: c.textPrimary,
        boxShadow: selected ? `0 0 0 2px ${c.accentSoft}` : 'none'
      }}
    >
      {data.kind !== 'start' && (
        <Handle type="target" position={Position.Left} style={{ background: c.accent, width: 9, height: 9 }} />
      )}
      <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 6, marginBottom: 4 }}>
        <span style={{ display: 'inline-flex', alignItems: 'center', gap: 5, fontSize: 11, color: c.accentText, fontWeight: 700 }}>
          {meta.icon}
          {meta.badge}
        </span>
        {statusBadge}
      </div>
      <div style={{ fontWeight: 600, fontSize: 13, lineHeight: 1.3 }}>{data.label}</div>
      {data.kind === 'approval' && (
        <div style={{ fontSize: 11, color: c.textSecondary, marginTop: 4 }}>
          {data.approvalMode === 'all' ? '会签(全票)' : data.approvalMode === 'any' ? '或签(任一)' : '单签'} ·{' '}
          {(data.approverRoles || []).join(', ') || data.approverType || 'role'}
        </div>
      )}
      {data.kind === 'condition' && data.conditionExpr && (
        <div className="qs-mono" style={{ fontSize: 10.5, color: c.textMuted, marginTop: 4, wordBreak: 'break-all' }}>
          {data.conditionExpr}
        </div>
      )}
      {data.kind === 'execute' && (
        <div style={{ fontSize: 11, color: c.textSecondary, marginTop: 4 }}>
          {data.execMode === 'auto' ? '审批后自动执行' : data.execMode === 'scheduled' ? '定时窗口执行' : '人工触发执行'}
        </div>
      )}
      {data.kind !== 'end' && (
        <Handle type="source" position={Position.Right} style={{ background: c.accent, width: 9, height: 9 }} />
      )}
    </div>
  );
};

const nodeTypes = { quesailNode: QuesailWorkflowNode };

interface WorkflowGraphCanvasProps {
  nodes: WorkflowGraphNode[];
  edges: WorkflowGraphEdge[];
  readOnly?: boolean;
  showMiniMap?: boolean;
  runtimeStatusMap?: Record<string, RuntimeNodeStatus>;
  onChange?: (nextNodes: WorkflowGraphNode[], nextEdges: WorkflowGraphEdge[]) => void;
  onSelectNode?: (nodeId: string | null) => void;
  onSelectEdge?: (edgeId: string | null) => void;
  onDropKind?: (kind: WorkflowNodeKind, position: { x: number; y: number }) => void;
}

export const WorkflowGraphCanvas: React.FC<WorkflowGraphCanvasProps> = ({
  nodes,
  edges,
  readOnly = false,
  showMiniMap = !readOnly,
  runtimeStatusMap,
  onChange,
  onSelectNode,
  onSelectEdge,
  onDropKind
}) => {
  const { themeSpec } = useApp();
  const rfInstanceRef = useRef<ReactFlowInstance<Node<QuesailNodeData>, Edge> | null>(null);
  const initialFittedRef = useRef(false);
  const [dragOver, setDragOver] = useState(false);
  const [nodeMeta, setNodeMeta] = useState<
    Record<string, Pick<Node<QuesailNodeData>, 'measured' | 'selected' | 'dragging'>>
  >({});
  const [edgeMeta, setEdgeMeta] = useState<Record<string, { selected?: boolean }>>({});

  const safeNodes = useMemo(
    () => (Array.isArray(nodes) ? nodes : []),
    [nodes]
  );
  const safeEdges = useMemo(
    () => (Array.isArray(edges) ? edges : []),
    [edges]
  );

  useEffect(() => {
    if (
      safeNodes.length > 0 &&
      !initialFittedRef.current &&
      rfInstanceRef.current &&
      safeNodes.every((n) => Boolean(nodeMeta[n.id]?.measured?.width))
    ) {
      initialFittedRef.current = true;
      requestAnimationFrame(() => {
        rfInstanceRef.current?.fitView({ padding: 0.16, maxZoom: 1 });
      });
    }
  }, [safeNodes, nodeMeta]);

  const rfNodes = useMemo<Node<QuesailNodeData>[]>(
    () =>
      safeNodes.map((n, idx) => {
        const rawData = (n.data || {}) as unknown as Record<string, unknown>;
        const posX = typeof n.position?.x === 'number' && Number.isFinite(n.position.x) ? n.position.x : 40 + idx * 240;
        const posY = typeof n.position?.y === 'number' && Number.isFinite(n.position.y) ? n.position.y : 80;
        const rawKind = String(rawData.kind || n.type || 'approval').toLowerCase();
        const nodeKind = (rawKind === 'notify' ? 'cc_notify' : rawKind) as WorkflowNodeKind;
        return {
          id: String(n.id || `node-${idx}`),
          type: 'quesailNode',
          position: { x: posX, y: posY },
          measured: nodeMeta[n.id]?.measured,
          selected: nodeMeta[n.id]?.selected,
          dragging: nodeMeta[n.id]?.dragging,
          data: {
            ...(n.data || {}),
            kind: nodeKind,
            label: String(rawData.label || n.id || nodeKind),
            approvalMode: (rawData.approvalMode ?? rawData.mode) as QuesailNodeData['approvalMode'],
            approverRoles: Array.isArray(rawData.approverRoles)
              ? rawData.approverRoles.map(String)
              : Array.isArray(rawData.assigneeRoles)
              ? rawData.assigneeRoles.map(String)
              : undefined,
            runtimeStatus: runtimeStatusMap?.[n.id]
          }
        };
      }),
    [safeNodes, runtimeStatusMap, nodeMeta]
  );

  const rfEdges = useMemo<Edge[]>(
    () =>
      safeEdges.map((e, idx) => ({
        id: String(e.id || `edge-${idx}`),
        source: String(e.source || ''),
        target: String(e.target || ''),
        selected: edgeMeta[e.id]?.selected,
        label: e.label || e.data?.conditionLabel,
        data: e.data,
        animated: e.data?.isDefault === true,
        markerEnd: { type: MarkerType.ArrowClosed, color: themeSpec.colors.accent },
        style: {
          stroke: e.data?.isDefault ? themeSpec.colors.warning : themeSpec.colors.accent,
          strokeWidth: 1.8
        }
      })),
    [safeEdges, edgeMeta, themeSpec.colors.accent, themeSpec.colors.warning]
  );

  const handleNodesChange: OnNodesChange<Node<QuesailNodeData>> = useCallback(
    (changes) => {
      const applied = changes.applyTo(rfNodes);
      const nextMeta: Record<string, Pick<Node<QuesailNodeData>, 'measured' | 'selected' | 'dragging'>> = {};
      for (const n of applied) {
        if (n.measured || n.selected || n.dragging) {
          nextMeta[n.id] = {
            measured: n.measured,
            selected: n.selected,
            dragging: n.dragging
          };
        }
      }
      setNodeMeta(nextMeta);
      if (readOnly || !onChange) return;
      const structureOrPosChanged =
        applied.length !== safeNodes.length ||
        applied.some((n, idx) => {
          const orig = safeNodes[idx];
          return (
            !orig ||
            orig.id !== n.id ||
            (orig.position?.x ?? 0) !== n.position.x ||
            (orig.position?.y ?? 0) !== n.position.y
          );
        });
      if (!structureOrPosChanged) return;
      const updated = applied.map((n) => ({
        id: n.id,
        type: n.type || 'quesailNode',
        position: n.position,
        data: {
          label: n.data.label,
          kind: n.data.kind,
          approvalMode: n.data.approvalMode,
          approverType: n.data.approverType,
          approverRoles: n.data.approverRoles,
          approverUsers: n.data.approverUsers,
          conditionExpr: n.data.conditionExpr,
          isDefaultBranch: n.data.isDefaultBranch,
          ccChannel: n.data.ccChannel,
          ccTarget: n.data.ccTarget,
          execMode: n.data.execMode,
          notes: n.data.notes
        }
      }));
      onChange(updated, safeEdges);
    },
    [readOnly, onChange, rfNodes, safeNodes, safeEdges]
  );

  const handleEdgesChange: OnEdgesChange = useCallback(
    (changes) => {
      const applied = changes.applyTo(rfEdges);
      const nextMeta: Record<string, { selected?: boolean }> = {};
      for (const e of applied) {
        if (e.selected) {
          nextMeta[e.id] = { selected: e.selected };
        }
      }
      setEdgeMeta(nextMeta);
      if (readOnly || !onChange) return;
      const structureChanged =
        applied.length !== safeEdges.length ||
        applied.some((e, idx) => {
          const orig = safeEdges[idx];
          return !orig || orig.id !== e.id || orig.source !== e.source || orig.target !== e.target;
        });
      if (!structureChanged) return;
      const updated = applied.map((e) => ({
        id: e.id,
        source: e.source,
        target: e.target,
        label: typeof e.label === 'string' ? e.label : undefined,
        data: e.data as WorkflowGraphEdge['data']
      }));
      onChange(safeNodes, updated);
    },
    [readOnly, onChange, rfEdges, safeNodes, safeEdges]
  );

  const handleConnect = useCallback(
    (conn: Connection) => {
      if (readOnly || !onChange) return;
      const next = addEdge(
        {
          ...conn,
          id: `e-${Date.now()}`,
          label: '连线'
        },
        rfEdges
      ).map((e) => ({
        id: e.id,
        source: e.source,
        target: e.target,
        label: typeof e.label === 'string' ? e.label : undefined,
        data: e.data as WorkflowGraphEdge['data']
      }));
      onChange(safeNodes, next);
    },
    [readOnly, onChange, rfEdges, safeNodes]
  );

  return (
    <div
      className="qs-flow-container"
      style={
        dragOver
          ? {
              borderColor: themeSpec.colors.accent,
              boxShadow: `inset 0 0 0 2px ${themeSpec.colors.accentBorder}`
            }
          : undefined
      }
      onDragOver={(e) => {
        if (!readOnly) {
          e.preventDefault();
          e.dataTransfer.dropEffect = 'move';
          if (!dragOver) setDragOver(true);
        }
      }}
      onDragLeave={(e) => {
        if (!e.currentTarget.contains(e.relatedTarget as globalThis.Node | null)) {
          setDragOver(false);
        }
      }}
      onDrop={(e) => {
        e.preventDefault();
        setDragOver(false);
        if (readOnly || !onDropKind) return;
        const kind = (
          e.dataTransfer.getData('application/quesail-node-kind') ||
          e.dataTransfer.getData('text/plain')
        ).trim() as WorkflowNodeKind;
        if (!kind) return;
        if (rfInstanceRef.current) {
          const flowPos = rfInstanceRef.current.screenToFlowPosition({
            x: e.clientX,
            y: e.clientY
          });
          onDropKind(kind, {
            x: Math.round(flowPos.x - 85),
            y: Math.round(flowPos.y - 26)
          });
        } else {
          const rect = e.currentTarget.getBoundingClientRect();
          onDropKind(kind, {
            x: Math.max(20, e.clientX - rect.left - 85),
            y: Math.max(20, e.clientY - rect.top - 26)
          });
        }
      }}
    >
      <ReactFlow
        nodes={rfNodes}
        edges={rfEdges}
        nodeTypes={nodeTypes}
        onInit={(instance) => {
          rfInstanceRef.current = instance;
          if (nodes.length > 0) {
            requestAnimationFrame(() => instance.fitView({ padding: 0.2 }));
          }
        }}
        onNodesChange={handleNodesChange}
        onEdgesChange={handleEdgesChange}
        onConnect={handleConnect}
        onNodeClick={(_, n) => {
          onSelectEdge?.(null);
          onSelectNode?.(n.id);
        }}
        onEdgeClick={(_, edge) => {
          onSelectNode?.(null);
          onSelectEdge?.(edge.id);
        }}
        onPaneClick={() => {
          onSelectNode?.(null);
          onSelectEdge?.(null);
        }}
        nodesDraggable={!readOnly}
        nodesConnectable={!readOnly}
        elementsSelectable={!readOnly}
        fitViewOptions={{ padding: 0.16, maxZoom: 1 }}
        className={themeSpec.isDark ? 'dark' : 'light'}
      >
        <Background color={themeSpec.colors.borderSubtle} gap={18} />
        <Controls showInteractive={!readOnly} />
        {showMiniMap && (
          <MiniMap
            pannable
            zoomable
            nodeColor={themeSpec.colors.accentBorder}
            maskColor={themeSpec.colors.accentSoft}
            style={{
              width: 120,
              height: 74,
              background: themeSpec.colors.bgSurface,
              border: `1px solid ${themeSpec.colors.borderSubtle}`,
              borderRadius: 4
            }}
          />
        )}
      </ReactFlow>
    </div>
  );
};
