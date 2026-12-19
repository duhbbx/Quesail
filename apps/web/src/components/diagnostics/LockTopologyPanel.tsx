import React, { useMemo, useState } from 'react';
import { Alert, Button, Card, Descriptions, Modal, Segmented, Space, Table, Tag, Typography, message } from 'antd';
import {
  BranchesOutlined,
  CheckCircleOutlined,
  CopyOutlined,
  ReloadOutlined,
  RobotOutlined,
  StopOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, DbMonitorSnapshot } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

interface LockNodeItem {
  key: string;
  sessionId: string;
  blockerPid?: string;
  depth: number;
  rowInDepth: number;
  isRootBlocker: boolean;
  waitingCount: number;
  lockMode?: string;
  user: string;
  host?: string;
  state: string;
  durationMs: number;
  sqlText: string;
}

interface LockTopologyPanelProps {
  asset: AssetItem | null;
  monitor: DbMonitorSnapshot | null;
  canKillSession: boolean;
  onKillSession: (sessionId: string) => void;
  onRefresh: () => void;
  refreshing: boolean;
}

export const LockTopologyPanel: React.FC<LockTopologyPanelProps> = ({
  asset,
  monitor,
  canKillSession,
  onKillSession,
  onRefresh,
  refreshing
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [viewMode, setViewMode] = useState<'topology' | 'tree'>('topology');
  const [selectedSessionId, setSelectedSessionId] = useState<string | null>(null);
  const [aiModal, setAiModal] = useState<{ open: boolean; loading: boolean; reply: string; sql: string }>({
    open: false,
    loading: false,
    reply: '',
    sql: ''
  });

  const graph = useMemo(() => {
    if (!monitor) {
      return { nodes: [] as LockNodeItem[], edges: [] as Array<{ from: string; to: string; lockMode: string }>, hasCycle: false };
    }
    const sessions = Array.isArray(monitor.sessions) ? monitor.sessions : [];
    const lockEdges = Array.isArray(monitor.lockEdges) ? monitor.lockEdges : [];
    const byId = new Map(sessions.map((s) => [s.sessionId, s]));
    const blockerOf = new Map<string, string>();
    const lockModeOf = new Map<string, string>();

    sessions.forEach((s) => {
      if (s.blockingSessionId) blockerOf.set(s.sessionId, s.blockingSessionId);
    });
    lockEdges.forEach((e) => {
      blockerOf.set(e.waitingSessionId, e.blockingSessionId);
      lockModeOf.set(e.waitingSessionId, e.lockMode);
    });

    if (blockerOf.size === 0) {
      return { nodes: [], edges: [], hasCycle: false };
    }

    const involvedIds = new Set<string>();
    const childrenMap = new Map<string, string[]>();
    const edges: Array<{ from: string; to: string; lockMode: string }> = [];
    for (const [waiter, blocker] of blockerOf.entries()) {
      involvedIds.add(waiter);
      involvedIds.add(blocker);
      const list = childrenMap.get(blocker) || [];
      if (!list.includes(waiter)) list.push(waiter);
      childrenMap.set(blocker, list);
      edges.push({
        from: blocker,
        to: waiter,
        lockMode: lockModeOf.get(waiter) || byId.get(waiter)?.waitEvent || 'Lock'
      });
    }

    const roots = Array.from(involvedIds).filter((id) => !blockerOf.has(id));
    const flat: LockNodeItem[] = [];
    const visited = new Set<string>();
    const depthCounter = new Map<number, number>();
    let hasCycle = false;

    const walk = (sid: string, depth: number) => {
      if (visited.has(sid)) {
        hasCycle = true;
        return;
      }
      visited.add(sid);
      const sess = byId.get(sid);
      const children = childrenMap.get(sid) || [];
      const rowIdx = depthCounter.get(depth) || 0;
      depthCounter.set(depth, rowIdx + 1);
      flat.push({
        key: `${depth}-${sid}`,
        sessionId: sid,
        blockerPid: blockerOf.get(sid),
        depth,
        rowInDepth: rowIdx,
        isRootBlocker: depth === 0 && children.length > 0,
        waitingCount: children.length,
        lockMode: lockModeOf.get(sid) || sess?.waitEvent,
        user: sess?.user || '-',
        host: sess?.host,
        state: sess?.state || (depth === 0 ? 'blocking' : 'waiting'),
        durationMs: sess?.durationMs ?? 0,
        sqlText: sess?.sqlText || ''
      });
      children.forEach((childId) => walk(childId, depth + 1));
    };

    roots.forEach((r) => walk(r, 0));
    Array.from(involvedIds).forEach((id) => {
      if (!visited.has(id)) {
        hasCycle = true;
        walk(id, 0);
      }
    });

    return { nodes: flat, edges, hasCycle };
  }, [monitor]);

  const activeNode = useMemo(() => {
    if (graph.nodes.length === 0) return null;
    if (selectedSessionId) {
      const found = graph.nodes.find((n) => n.sessionId === selectedSessionId);
      if (found) return found;
    }
    return graph.nodes.find((n) => n.isRootBlocker) || graph.nodes[0];
  }, [graph.nodes, selectedSessionId]);

  const svgLayout = useMemo(() => {
    const colGap = 250;
    const rowGap = 96;
    const cardW = 196;
    const cardH = 74;
    const padX = 20;
    const padY = 20;

    const coords = new Map<string, { x: number; y: number }>();
    let maxCol = 0;
    let maxRow = 0;
    graph.nodes.forEach((n) => {
      const x = padX + n.depth * colGap;
      const y = padY + n.rowInDepth * rowGap;
      coords.set(n.sessionId, { x, y });
      if (n.depth > maxCol) maxCol = n.depth;
      if (n.rowInDepth > maxRow) maxRow = n.rowInDepth;
    });
    const width = Math.max(540, padX * 2 + (maxCol + 1) * cardW + maxCol * (colGap - cardW));
    const height = Math.max(180, padY * 2 + (maxRow + 1) * cardH + maxRow * (rowGap - cardH));
    return { coords, cardW, cardH, width, height };
  }, [graph.nodes]);

  const handleAnalyzeWithAi = async (node: LockNodeItem) => {
    if (!asset) return;
    setAiModal({ open: true, loading: true, reply: '', sql: '' });
    try {
      const res = await api.aiChat({
        assetId: asset.id,
        database: asset.dbName,
        mode: 'optimize',
        currentSql: node.sqlText,
        prompt: `会话 #${node.sessionId} (${node.isRootBlocker ? '根阻塞源' : '被阻塞等待会话'}，锁类型 ${node.lockMode || 'unknown'}，已持续 ${node.durationMs}ms) 导致锁等待阻塞，请分析可能原因并给出索引或事务拆分优化建议。`
      });
      setAiModal({ open: true, loading: false, reply: res.reply, sql: res.suggestedSql || '' });
    } catch (err) {
      setAiModal((prev) => ({ ...prev, loading: false }));
      showErrorModal({ key: 'ai-lock-diag', title: 'AI 锁阻塞分析失败', error: err, asset });
    }
  };

  return (
    <Card
      size="small"
      title={
        <Space size={8}>
          <BranchesOutlined style={{ color: graph.nodes.length > 0 ? c.danger : c.success }} />
          <span>锁阻塞拓扑图与链路排查</span>
          {graph.nodes.length > 0 && <Tag color="red">{graph.edges.length} 条阻塞边</Tag>}
          {graph.hasCycle && <Tag color="volcano">疑似死锁环</Tag>}
        </Space>
      }
      extra={
        <Space size={8}>
          <Segmented
            size="small"
            value={viewMode}
            onChange={(v) => setViewMode(v as 'topology' | 'tree')}
            options={[
              { value: 'topology', label: '拓扑图' },
              { value: 'tree', label: '阻塞树表' }
            ]}
          />
          <Button size="small" icon={<ReloadOutlined spin={refreshing} />} onClick={onRefresh}>
            刷新锁链路
          </Button>
        </Space>
      }
    >
      {graph.nodes.length === 0 ? (
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            gap: 8,
            padding: '10px 4px',
            color: c.textSecondary
          }}
        >
          <CheckCircleOutlined style={{ color: c.success, fontSize: 16 }} />
          <span>当前实例运行健康，未检测到活跃的锁等待或会话阻塞链。</span>
        </div>
      ) : (
        <Space direction="vertical" size={12} style={{ width: '100%' }}>
          {graph.hasCycle && (
            <Alert
              type="error"
              showIcon
              icon={<WarningOutlined />}
              message="检测到会话循环等待（疑似死锁环路），请优先核查冲突事务并终止根阻塞会话"
            />
          )}

          {viewMode === 'topology' ? (
            <div style={{ display: 'flex', gap: 12, flexWrap: 'wrap', alignItems: 'stretch' }}>
              <div
                style={{
                  flex: '1 1 520px',
                  minWidth: 0,
                  overflow: 'auto',
                  borderRadius: 8,
                  border: `1px solid ${c.borderSubtle}`,
                  background: c.bgCanvas,
                  padding: 8
                }}
              >
                <svg
                  width={svgLayout.width}
                  height={svgLayout.height}
                  viewBox={`0 0 ${svgLayout.width} ${svgLayout.height}`}
                  style={{ display: 'block' }}
                >
                  <defs>
                    <marker
                      id="qs-lock-arrow"
                      markerWidth="8"
                      markerHeight="8"
                      refX="7"
                      refY="4"
                      orient="auto"
                    >
                      <path d="M 0 0 L 8 4 L 0 8 z" fill={c.danger} />
                    </marker>
                  </defs>

                  {graph.edges.map((edge, idx) => {
                    const p1 = svgLayout.coords.get(edge.from);
                    const p2 = svgLayout.coords.get(edge.to);
                    if (!p1 || !p2) return null;
                    const x1 = p1.x + svgLayout.cardW;
                    const y1 = p1.y + svgLayout.cardH / 2;
                    const x2 = p2.x - 4;
                    const y2 = p2.y + svgLayout.cardH / 2;
                    const cx1 = x1 + Math.max(30, (x2 - x1) * 0.45);
                    const cx2 = x2 - Math.max(30, (x2 - x1) * 0.45);
                    const midX = (x1 + x2) / 2;
                    const midY = (y1 + y2) / 2 - 6;
                    return (
                      <g key={`${edge.from}-${edge.to}-${idx}`}>
                        <path
                          d={`M ${x1} ${y1} C ${cx1} ${y1}, ${cx2} ${y2}, ${x2} ${y2}`}
                          fill="none"
                          stroke={c.danger}
                          strokeWidth={1.8}
                          markerEnd="url(#qs-lock-arrow)"
                        />
                        <text
                          x={midX}
                          y={midY}
                          textAnchor="middle"
                          fontSize={10.5}
                          fill={c.textSecondary}
                        >
                          {edge.lockMode}
                        </text>
                      </g>
                    );
                  })}

                  {graph.nodes.map((node) => {
                    const pos = svgLayout.coords.get(node.sessionId);
                    if (!pos) return null;
                    const isSelected = activeNode?.sessionId === node.sessionId;
                    const borderColor = isSelected
                      ? c.accent
                      : node.isRootBlocker
                      ? c.danger
                      : c.warning;
                    const fillColor = node.isRootBlocker ? c.bgSubtle : c.bgSurface;
                    const titleLabel = `#${node.sessionId} ${node.isRootBlocker ? '(阻塞源)' : '(等待中)'}`;
                    return (
                      <g
                        key={node.sessionId}
                        transform={`translate(${pos.x}, ${pos.y})`}
                        style={{ cursor: 'pointer' }}
                        onClick={() => setSelectedSessionId(node.sessionId)}
                      >
                        <rect
                          width={svgLayout.cardW}
                          height={svgLayout.cardH}
                          rx={8}
                          ry={8}
                          fill={fillColor}
                          stroke={borderColor}
                          strokeWidth={isSelected ? 2.4 : 1.5}
                        />
                        <text x={12} y={22} fontSize={12.5} fontWeight={600} fill={borderColor}>
                          {titleLabel}
                        </text>
                        <text x={12} y={42} fontSize={11.5} fill={c.textPrimary}>
                          {`${node.user} · ${node.durationMs} ms`}
                        </text>
                        <text x={12} y={60} fontSize={11} fill={c.textSecondary}>
                          {node.sqlText
                            ? node.sqlText.replace(/\s+/g, ' ').slice(0, 24)
                            : node.state}
                        </text>
                      </g>
                    );
                  })}
                </svg>
              </div>

              {activeNode && (
                <Card
                  size="small"
                  style={{ flex: '0 0 360px', minWidth: 280 }}
                  title={
                    <Space size={6}>
                      <span className="qs-mono">会话 #{activeNode.sessionId}</span>
                      <Tag color={activeNode.isRootBlocker ? 'red' : 'orange'}>
                        {activeNode.isRootBlocker ? '根阻塞源' : '等待锁'}
                      </Tag>
                    </Space>
                  }
                >
                  <Space direction="vertical" size={10} style={{ width: '100%' }}>
                    <Descriptions size="small" column={1} bordered>
                      <Descriptions.Item label="数据库用户">{activeNode.user}</Descriptions.Item>
                      <Descriptions.Item label="来源主机">{activeNode.host || '-'}</Descriptions.Item>
                      <Descriptions.Item label="锁模式 / 等待事件">
                        {activeNode.lockMode || activeNode.state}
                      </Descriptions.Item>
                      <Descriptions.Item label="持续时长">{activeNode.durationMs} ms</Descriptions.Item>
                    </Descriptions>
                    <div style={{ height: 110 }}>
                      <CodeMirrorEditor
                        value={activeNode.sqlText || '-- 当前会话未上报 SQL 文本'}
                        language="sql"
                        dialect={asset?.driverKey}
                        readOnly
                      />
                    </div>
                    <Space wrap size={6}>
                      <Button
                        size="small"
                        icon={<CopyOutlined />}
                        onClick={async () => {
                          try {
                            await navigator.clipboard.writeText(activeNode.sqlText || '');
                            message.success('已复制会话 SQL');
                          } catch {
                            message.warning('剪贴板写入受限');
                          }
                        }}
                      >
                        复制 SQL
                      </Button>
                      <Button
                        size="small"
                        icon={<RobotOutlined />}
                        onClick={() => void handleAnalyzeWithAi(activeNode)}
                      >
                        AI 分析阻塞
                      </Button>
                      {canKillSession && (
                        <Button
                          size="small"
                          danger
                          type={activeNode.isRootBlocker ? 'primary' : 'default'}
                          icon={<StopOutlined />}
                          onClick={() => onKillSession(activeNode.sessionId)}
                        >
                          {activeNode.isRootBlocker ? 'Kill 阻塞源' : '终止会话'}
                        </Button>
                      )}
                    </Space>
                  </Space>
                </Card>
              )}
            </div>
          ) : (
            <Table
              rowKey="key"
              size="small"
              pagination={false}
              dataSource={graph.nodes}
              columns={[
                {
                  title: '阻塞层级 (PID / SID)',
                  width: 220,
                  render: (_, row) => (
                    <Space size={6} style={{ paddingLeft: row.depth * 20 }}>
                      {row.depth > 0 && (
                        <span className="qs-mono" style={{ color: c.textMuted }}>
                          └─
                        </span>
                      )}
                      <Tag color={row.isRootBlocker ? 'red' : row.depth > 0 ? 'orange' : 'blue'}>
                        #{row.sessionId}
                      </Tag>
                      {row.isRootBlocker && <Tag color="volcano">阻塞源头</Tag>}
                    </Space>
                  )
                },
                { title: '用户', dataIndex: 'user', width: 100 },
                {
                  title: '阻塞来源',
                  dataIndex: 'blockerPid',
                  width: 100,
                  render: (pid?: string) => (pid ? <Tag>#{pid}</Tag> : <Tag color="red">Root</Tag>)
                },
                {
                  title: '锁模式',
                  dataIndex: 'lockMode',
                  width: 150,
                  render: (m?: string) => (m ? <Tag>{m}</Tag> : '-')
                },
                {
                  title: '等待时长',
                  dataIndex: 'durationMs',
                  width: 100,
                  render: (ms: number) => <span className="qs-mono">{ms} ms</span>
                },
                {
                  title: '当前 SQL',
                  dataIndex: 'sqlText',
                  ellipsis: true,
                  render: (s: string) => <span className="qs-mono">{s || '-'}</span>
                },
                {
                  title: '操作',
                  width: 180,
                  render: (_, row) => (
                    <Space size={4}>
                      <Button size="small" icon={<RobotOutlined />} onClick={() => void handleAnalyzeWithAi(row)}>
                        AI 分析
                      </Button>
                      {canKillSession && (
                        <Button
                          size="small"
                          danger
                          type={row.isRootBlocker ? 'primary' : 'default'}
                          icon={<StopOutlined />}
                          onClick={() => onKillSession(row.sessionId)}
                        >
                          {row.isRootBlocker ? 'Kill 源头' : '终止'}
                        </Button>
                      )}
                    </Space>
                  )
                }
              ]}
            />
          )}
        </Space>
      )}

      <Modal
        title="AI 锁阻塞诊断与调优建议"
        width={680}
        open={aiModal.open}
        onCancel={() => setAiModal((prev) => ({ ...prev, open: false }))}
        footer={[
          <Button key="close" type="primary" onClick={() => setAiModal((prev) => ({ ...prev, open: false }))}>
            关闭
          </Button>
        ]}
      >
        <Space direction="vertical" size={12} style={{ width: '100%' }}>
          {aiModal.loading ? (
            <Typography.Text type="secondary">正在结合表结构分析锁冲突链并生成建议</Typography.Text>
          ) : (
            <>
              <div style={{ whiteSpace: 'pre-wrap', lineHeight: 1.6 }}>{aiModal.reply}</div>
              {aiModal.sql && (
                <div style={{ height: 150 }}>
                  <CodeMirrorEditor value={aiModal.sql} language="sql" dialect={asset?.driverKey} readOnly />
                </div>
              )}
            </>
          )}
        </Space>
      </Modal>
    </Card>
  );
};
