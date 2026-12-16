import React, { useCallback, useMemo } from 'react';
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
  type OnNodesChange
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
        boxShadow: selected ? `0 0 0 3px ${c.accentSoft}` : '0 2px 6px rgba(0,0,0,0.06)'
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
  runtimeStatusMap,
  onChange,
  onSelectNode,
  onSelectEdge,
  onDropKind
}) => {
  const { themeSpec } = useApp();

  const rfNodes = useMemo<Node<QuesailNodeData>[]>(
    () =>
      nodes.map((n) => ({
        id: n.id,
        type: 'quesailNode',
        position: n.position,
        data: {
          ...n.data,
          runtimeStatus: runtimeStatusMap?.[n.id]
        }
      })),
    [nodes, runtimeStatusMap]
  );

  const rfEdges = useMemo<Edge[]>(
    () =>
      edges.map((e) => ({
        id: e.id,
        source: e.source,
        target: e.target,
        label: e.label || e.data?.conditionLabel,
        data: e.data,
        animated: e.data?.isDefault === true,
        markerEnd: { type: MarkerType.ArrowClosed, color: themeSpec.colors.accent },
        style: {
          stroke: e.data?.isDefault ? themeSpec.colors.warning : themeSpec.colors.accent,
          strokeWidth: 1.8
        }
      })),
    [edges, themeSpec.colors.accent, themeSpec.colors.warning]
  );

  const handleNodesChange: OnNodesChange<Node<QuesailNodeData>> = useCallback(
    (changes) => {
      if (readOnly || !onChange) return;
      const updated = changes.applyTo(rfNodes).map((n) => ({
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
      onChange(updated, edges);
    },
    [readOnly, onChange, rfNodes, edges]
  );

  const handleEdgesChange: OnEdgesChange = useCallback(
    (changes) => {
      if (readOnly || !onChange) return;
      const updated = changes.applyTo(rfEdges).map((e) => ({
        id: e.id,
        source: e.source,
        target: e.target,
        label: typeof e.label === 'string' ? e.label : undefined,
        data: e.data as WorkflowGraphEdge['data']
      }));
      onChange(nodes, updated);
    },
    [readOnly, onChange, rfEdges, nodes]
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
      onChange(nodes, next);
    },
    [readOnly, onChange, rfEdges, nodes]
  );

  return (
    <div
      className="qs-flow-container"
      onDragOver={(e) => {
        if (!readOnly) e.preventDefault();
      }}
      onDrop={(e) => {
        if (readOnly || !onDropKind) return;
        const kind = e.dataTransfer.getData('application/quesail-node-kind') as WorkflowNodeKind;
        if (!kind) return;
        const rect = e.currentTarget.getBoundingClientRect();
        onDropKind(kind, {
          x: Math.max(20, e.clientX - rect.left - 80),
          y: Math.max(20, e.clientY - rect.top - 30)
        });
      }}
    >
      <ReactFlow
        nodes={rfNodes}
        edges={rfEdges}
        nodeTypes={nodeTypes}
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
        fitView
        className={themeSpec.isDark ? 'dark' : 'light'}
      >
        <Background color={themeSpec.colors.borderSubtle} gap={18} />
        <Controls showInteractive={!readOnly} />
        <MiniMap
          pannable
          zoomable
          style={{ background: themeSpec.colors.bgSurface, border: `1px solid ${themeSpec.colors.border}` }}
        />
      </ReactFlow>
    </div>
  );
};
