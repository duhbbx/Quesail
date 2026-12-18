import React, { useCallback, useEffect, useRef, useState } from 'react';
import {
  Alert,
  Badge,
  Button,
  Card,
  Empty,
  Popconfirm,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DesktopOutlined,
  DisconnectOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api, buildGuacWsUrl } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, GuacActiveSession, GuacSessionItem, GuacStatus } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface GuacBastionViewProps {
  assets: AssetItem[];
}

function encodeGuacInstr(args: string[]): string {
  return args.map((a) => `${a.length}.${a}`).join(',') + ';';
}

function parseGuacFrames(buf: string): { frames: string[][]; rest: string } {
  const frames: string[][] = [];
  let pos = 0;
  while (pos < buf.length) {
    const startPos = pos;
    const args: string[] = [];
    let incomplete = false;
    while (true) {
      const dot = buf.indexOf('.', pos);
      if (dot < 0) {
        incomplete = true;
        break;
      }
      const len = parseInt(buf.slice(pos, dot), 10);
      if (!Number.isFinite(len) || len < 0) {
        pos = dot + 1;
        continue;
      }
      const valStart = dot + 1;
      const valEnd = valStart + len;
      if (valEnd >= buf.length) {
        incomplete = true;
        break;
      }
      args.push(buf.slice(valStart, valEnd));
      const delim = buf[valEnd];
      pos = valEnd + 1;
      if (delim === ';') {
        frames.push(args);
        break;
      }
      if (delim !== ',') {
        break;
      }
    }
    if (incomplete) {
      return { frames, rest: buf.slice(startPos) };
    }
  }
  return { frames, rest: '' };
}

export const GuacBastionView: React.FC<GuacBastionViewProps> = ({ assets }) => {
  const { user, themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;
  const canControl = hasCapability('server_ops:control');

  const guiAssets = assets.filter(
    (a) => a.assetKind === 'rdp' || a.assetKind === 'vnc' || a.driverKey === 'rdp' || a.driverKey === 'vnc'
  );

  const [selectedAssetId, setSelectedAssetId] = useState<string>(guiAssets[0]?.id || '');
  const [status, setStatus] = useState<GuacStatus | null>(null);
  const [activeSessions, setActiveSessions] = useState<GuacActiveSession[]>([]);
  const [historySessions, setHistorySessions] = useState<GuacSessionItem[]>([]);
  const [loading, setLoading] = useState(false);

  const [connectedAsset, setConnectedAsset] = useState<AssetItem | null>(null);
  const [wsState, setWsState] = useState<'idle' | 'connecting' | 'connected' | 'closed'>('idle');
  const [frameCount, setFrameCount] = useState(0);

  const wsRef = useRef<WebSocket | null>(null);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const rxBufferRef = useRef('');

  const refreshData = useCallback(async () => {
    setLoading(true);
    try {
      const [st, ses] = await Promise.all([api.getGuacStatus(), api.listGuacSessions(50)]);
      setStatus(st);
      setActiveSessions(ses.active || []);
      setHistorySessions(ses.items || []);
    } catch (err) {
      showErrorModal({ key: 'guac-load', title: '加载图形堡垒机状态失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void refreshData();
  }, [refreshData]);

  const disconnectCanvas = useCallback(() => {
    if (wsRef.current) {
      wsRef.current.close();
      wsRef.current = null;
    }
    setWsState('closed');
    setConnectedAsset(null);
    void refreshData();
  }, [refreshData]);

  useEffect(() => {
    return () => {
      if (wsRef.current) {
        wsRef.current.close();
      }
    };
  }, []);

  const connectDesktop = async () => {
    const target = guiAssets.find((a) => a.id === selectedAssetId);
    if (!target) {
      message.warning('请先选择 RDP 或 VNC 目标主机');
      return;
    }
    if (wsRef.current) {
      wsRef.current.close();
    }
    setWsState('connecting');
    setFrameCount(0);
    rxBufferRef.current = '';
    try {
      const { ticket } = await api.issueWsTicket();
      const ws = new WebSocket(buildGuacWsUrl(target.id, ticket, 1280, 760), 'guacamole');
      wsRef.current = ws;
      setConnectedAsset(target);

      ws.onopen = () => {
        setWsState('connected');
        message.success(`已建立图形堡垒隧道：${target.assetName}`);
        void refreshData();
      };
      ws.onmessage = (ev) => {
        const chunk = typeof ev.data === 'string' ? ev.data : '';
        if (!chunk) return;
        rxBufferRef.current += chunk;
        const { frames, rest } = parseGuacFrames(rxBufferRef.current);
        rxBufferRef.current = rest;
        const canvas = canvasRef.current;
        const ctx = canvas?.getContext('2d');
        for (const args of frames) {
          setFrameCount((n) => n + 1);
          if (args[0] === 'size' && canvas && args.length >= 4) {
            const w = parseInt(args[2], 10);
            const h = parseInt(args[3], 10);
            if (w > 0 && h > 0) {
              canvas.width = w;
              canvas.height = h;
            }
          } else if (args[0] === 'img' && ctx && args.length >= 6 && args[5]) {
            const mime = args[2] || 'image/png';
            const x = parseInt(args[3], 10) || 0;
            const y = parseInt(args[4], 10) || 0;
            const img = new Image();
            img.onload = () => ctx.drawImage(img, x, y);
            img.src = `data:${mime};base64,${args[5]}`;
          } else if (args[0] === 'sync' && ws.readyState === WebSocket.OPEN) {
            ws.send(encodeGuacInstr(['sync', args[1] || String(Date.now())]));
          }
        }
      };
      ws.onerror = () => {
        setWsState('closed');
        message.error('图形桌面隧道连接失败，请确认 guacd 服务已运行且目标主机可达');
      };
      ws.onclose = () => {
        setWsState('closed');
        void refreshData();
      };
    } catch (err) {
      setWsState('closed');
      showErrorModal({ key: 'guac-ws', title: '连接图形堡垒桌面失败', error: err });
    }
  };

  const handleCanvasMouse = (e: React.MouseEvent<HTMLCanvasElement>, mask: number) => {
    const ws = wsRef.current;
    const canvas = canvasRef.current;
    if (!ws || ws.readyState !== WebSocket.OPEN || !canvas) return;
    const rect = canvas.getBoundingClientRect();
    const x = Math.round(((e.clientX - rect.left) / Math.max(1, rect.width)) * canvas.width);
    const y = Math.round(((e.clientY - rect.top) / Math.max(1, rect.height)) * canvas.height);
    ws.send(encodeGuacInstr(['mouse', String(x), String(y), String(mask)]));
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12, padding: 12, height: '100%', overflow: 'auto' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <DesktopOutlined style={{ color: c.accent }} />
            <span>图形桌面堡垒机 (Apache Guacamole RDP / VNC)</span>
            <Badge
              status={status?.reachable ? 'success' : 'warning'}
              text={status?.reachable ? `guacd 在线 (${status.guacdAddr})` : `guacd 未就绪 (${status?.guacdAddr || '127.0.0.1:4822'})`}
            />
          </Space>
        }
        extra={
          <Space size={8}>
            <Select
              size="small"
              style={{ width: 260 }}
              placeholder="选择 RDP / VNC 资产"
              value={selectedAssetId || undefined}
              onChange={setSelectedAssetId}
              options={guiAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${(a.driverKey || a.assetKind).toUpperCase()} · ${a.host}:${a.port})`
              }))}
            />
            {wsState === 'connected' ? (
              <Button size="small" danger icon={<DisconnectOutlined />} onClick={disconnectCanvas}>
                断开桌面
              </Button>
            ) : (
              <Button
                size="small"
                type="primary"
                icon={<PlayCircleOutlined />}
                disabled={guiAssets.length === 0}
                loading={wsState === 'connecting'}
                onClick={() => void connectDesktop()}
              >
                打开图形桌面
              </Button>
            )}
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void refreshData()}>
              刷新
            </Button>
          </Space>
        }
      >
        {!status?.reachable && (
          <Alert
            type="warning"
            showIcon
            style={{ marginBottom: 10 }}
            message="未检测到运行中的 guacd 守护进程"
            description="使用 Docker Compose `--profile guac up -d` 或设置 `QUESAIL_GUACD_ADDR=guacd:4822` 启动 guacamole/guacd 后即可通过 WebSocket 免客户端访问远程 Windows RDP 与 Linux VNC 桌面。"
          />
        )}

        {guiAssets.length === 0 ? (
          <Empty description="尚未纳管 RDP / VNC 图形主机资产，请在「后台管理 -> 资产管理」新增驱动类型为 RDP 或 VNC 的主机" />
        ) : (
          <div
            style={{
              position: 'relative',
              minHeight: 380,
              background: c.bgCanvas,
              border: `1px solid ${c.borderSubtle}`,
              borderRadius: 6,
              overflow: 'hidden',
              display: 'flex',
              flexDirection: 'column',
              alignItems: 'center',
              justifyContent: 'center'
            }}
          >
            {connectedAsset ? (
              <>
                <canvas
                  ref={canvasRef}
                  width={1280}
                  height={760}
                  tabIndex={0}
                  style={{ width: '100%', maxHeight: 520, objectFit: 'contain', cursor: 'crosshair' }}
                  onMouseMove={(e) => handleCanvasMouse(e, e.buttons)}
                  onMouseDown={(e) => handleCanvasMouse(e, e.buttons || 1)}
                  onMouseUp={(e) => handleCanvasMouse(e, 0)}
                />
                <div
                  style={{
                    position: 'absolute',
                    right: 14,
                    bottom: 10,
                    padding: '4px 10px',
                    borderRadius: 4,
                    background: c.bgSurface,
                    border: `1px solid ${c.borderSubtle}`,
                    color: c.textSecondary,
                    fontSize: 11.5,
                    pointerEvents: 'none'
                  }}
                >
                  {`${user?.username || 'user'} · ${connectedAsset.assetName} · ${frameCount} frames`}
                </div>
              </>
            ) : (
              <Typography.Text type="secondary">
                选择目标 RDP / VNC 主机并点击「打开图形桌面」进入受防泄密水印保护与全链路审计的远程桌面。
              </Typography.Text>
            )}
          </div>
        )}
      </Card>

      <Card size="small" title={`在线与历史图形堡垒会话 (${activeSessions.length} 在线 / ${historySessions.length} 记录)`}>
        <Table<GuacSessionItem>
          rowKey="id"
          size="small"
          pagination={{ pageSize: 8 }}
          scroll={{ x: 'max-content' }}
          dataSource={historySessions}
          columns={[
            {
              title: '开始时间',
              dataIndex: 'startedMs',
              width: 165,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            { title: '目标主机', dataIndex: 'assetName', width: 170 },
            {
              title: '协议',
              dataIndex: 'protocol',
              width: 80,
              render: (p: string) => <Tag color={p === 'rdp' ? 'blue' : 'purple'}>{p.toUpperCase()}</Tag>
            },
            { title: '操作员', dataIndex: 'username', width: 120 },
            {
              title: '状态',
              dataIndex: 'status',
              width: 95,
              render: (st: string) => (
                <Tag color={st === 'active' ? 'green' : st === 'terminated' ? 'red' : 'default'}>{st}</Tag>
              )
            },
            {
              title: '流量 (In / Out)',
              width: 150,
              render: (_, r) => <span className="qs-mono">{`${r.bytesIn} B / ${r.bytesOut} B`}</span>
            },
            { title: '结束原因', dataIndex: 'closeReason', ellipsis: true },
            {
              title: '操作',
              width: 100,
              render: (_, r) =>
                r.status === 'active' && canControl ? (
                  <Popconfirm
                    title="确认强断该图形会话?"
                    onConfirm={async () => {
                      await api.terminateGuacSession(r.id);
                      message.success('已强断图形会话');
                      void refreshData();
                    }}
                  >
                    <Button size="small" danger icon={<StopOutlined />}>
                      强断
                    </Button>
                  </Popconfirm>
                ) : null
            }
          ]}
        />
      </Card>
    </div>
  );
};
