import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ApiOutlined,
  CloudServerOutlined,
  CopyOutlined,
  DeleteOutlined,
  KeyOutlined,
  PlusOutlined,
  ReloadOutlined,
  StopOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import { EdgeTopologyGraph } from './EdgeTopologyGraph';
import type {
  EdgeAgent,
  WireProxyActiveSession,
  WireProxyListenerStatus,
  WireProxyToken
} from '../../types/api';

export const WireProxyEdgePanel: React.FC = () => {
  const [listeners, setListeners] = useState<WireProxyListenerStatus[]>([]);
  const [tokens, setTokens] = useState<WireProxyToken[]>([]);
  const [sessions, setSessions] = useState<WireProxyActiveSession[]>([]);
  const [agents, setAgents] = useState<EdgeAgent[]>([]);
  const [loading, setLoading] = useState(false);

  // Create Edge Agent modal
  const [agentModalOpen, setAgentModalOpen] = useState(false);
  const [agentName, setAgentName] = useState('');
  const [zoneId, setZoneId] = useState('');
  const [remark, setRemark] = useState('');
  const [savingAgent, setSavingAgent] = useState(false);
  const [tokenReveal, setTokenReveal] = useState<{ title: string; command: string; rawToken: string } | null>(null);

  // Probe modal
  const [probeAgent, setProbeAgent] = useState<EdgeAgent | null>(null);
  const [probeHost, setProbeHost] = useState('127.0.0.1');
  const [probePort, setProbePort] = useState<number>(5432);
  const [probing, setProbing] = useState(false);
  const [probeResult, setProbeResult] = useState<{ ok: boolean; latencyMs: number; error?: string } | null>(null);

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [stRes, tokRes, sessRes, agRes] = await Promise.all([
        api.getWireProxyStatus(),
        api.listWireProxyTokens(),
        api.listWireProxySessions(),
        api.listEdgeAgents()
      ]);
      setListeners(stRes.listeners || []);
      setTokens(tokRes.items || []);
      setSessions(sessRes.items || []);
      setAgents(agRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'wp-edge-load', title: '加载协议代理与网关数据失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const handleCreateAgent = async () => {
    if (!agentName.trim() || !zoneId.trim()) {
      message.warning('请填写节点名称与网络区域 ZoneID');
      return;
    }
    setSavingAgent(true);
    try {
      const res = await api.createEdgeAgent({
        agentName: agentName.trim(),
        zoneId: zoneId.trim(),
        remark: remark.trim()
      });
      setAgentModalOpen(false);
      setAgentName('');
      setZoneId('');
      setRemark('');
      setTokenReveal({
        title: `Edge Agent 已创建 (${res.agent.agentName})`,
        rawToken: res.rawToken,
        command: res.installCommand
      });
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'edge-create', title: '创建 Edge Agent 失败', error: err });
    } finally {
      setSavingAgent(false);
    }
  };

  const handleRotateToken = async (ag: EdgeAgent) => {
    try {
      const res = await api.rotateEdgeAgentToken(ag.id);
      setTokenReveal({
        title: `已轮换接入令牌 (${ag.agentName})`,
        rawToken: res.rawToken,
        command: res.installCommand
      });
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'edge-rotate', title: '轮换令牌失败', error: err });
    }
  };

  const handleRunProbe = async () => {
    if (!probeAgent) return;
    setProbing(true);
    setProbeResult(null);
    try {
      const res = await api.probeViaEdgeAgent(probeAgent.id, { host: probeHost.trim(), port: probePort });
      setProbeResult(res);
    } catch (err) {
      showErrorModal({ key: 'edge-probe', title: '隧道穿透探测失败', error: err });
    } finally {
      setProbing(false);
    }
  };

  const copyText = (txt: string) => {
    navigator.clipboard?.writeText(txt).then(() => message.success('已复制到剪贴板'));
  };

  return (
    <Space orientation="vertical" size={14} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        icon={<ApiOutlined />}
        title="零密码协议代理 (Wire Proxy) 与内网穿透网关 (Edge Agent)"
        description="1) Wire Proxy 在服务端暴露 PostgreSQL / MySQL / Redis 协议端口，开发者使用短时效临时令牌即可通过 psql / mysql / redis-cli / Navicat 直连，真实密码仅留在服务端 Vault 内存且全程只读拦截与审计；2) 内网区域可部署轻量化 quesail-agent 反向 WebSocket 隧道接入平台，无需开放入站防火墙。"
      />

      <Tabs
        items={[
          {
            key: 'wire-proxy',
            label: `零密码协议代理 (${sessions.length} 活跃会话)`,
            children: (
              <Space orientation="vertical" size={12} style={{ width: '100%' }}>
                <Card
                  size="small"
                  title="协议监听端口状态"
                  extra={
                    <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void loadAll()}>
                      刷新
                    </Button>
                  }
                >
                  <Space wrap size={12}>
                    {listeners.map((ln) => (
                      <Tag key={ln.protocol} color={ln.active ? 'green' : 'default'}>
                        {ln.protocol.toUpperCase()} · {ln.listenAddr || '未启用'}{' '}
                        {ln.active ? '(监听中)' : ln.error ? `(${ln.error})` : ''}
                      </Tag>
                    ))}
                  </Space>
                </Card>

                <Card size="small" title="活跃 Wire Proxy 连接会话">
                  <Table
                    rowKey="id"
                    size="small"
                    dataSource={sessions}
                    locale={{ emptyText: <Empty description="当前无活跃的协议代理客户端连接" /> }}
                    columns={[
                      { title: '用户', dataIndex: 'username', width: 110 },
                      { title: '协议', dataIndex: 'protocol', width: 100, render: (v: string) => <Tag>{v}</Tag> },
                      { title: '目标数据源', dataIndex: 'assetName', width: 180 },
                      { title: '权限', dataIndex: 'accessMode', width: 80, render: (v: string) => <Tag color={v === 'write' ? 'orange' : 'blue'}>{v}</Tag> },
                      { title: '客户端 IP', dataIndex: 'clientAddr', width: 140 },
                      { title: '执行命令数', dataIndex: 'commandCount', width: 100 },
                      {
                        title: '操作',
                        width: 90,
                        render: (_, s) => (
                          <Popconfirm
                            title="确认强制断开此客户端代理连接？"
                            onConfirm={async () => {
                              await api.terminateWireProxySession(s.id);
                              message.success('已断开连接');
                              await loadAll();
                            }}
                          >
                            <Button size="small" danger icon={<StopOutlined />}>
                              断开
                            </Button>
                          </Popconfirm>
                        )
                      }
                    ]}
                  />
                </Card>

                <Card size="small" title="已签发临时代理凭据台账">
                  <Table
                    rowKey="id"
                    size="small"
                    scroll={{ x: 'max-content' }}
                    dataSource={tokens}
                    locale={{ emptyText: <Empty description="暂无零密码代理凭据，可在工作台「工具 → 零密码代理凭据」签发" /> }}
                    columns={[
                      { title: '前缀', dataIndex: 'tokenPrefix', width: 120, render: (v: string) => <span className="qs-mono">{v}...</span> },
                      { title: '申请用户', dataIndex: 'username', width: 110 },
                      { title: '目标数据源', key: 'asset', width: 180, render: (_, t) => `${t.assetName || t.assetId} (${t.protocolKind})` },
                      { title: '模式', dataIndex: 'accessMode', width: 80, render: (v: string) => <Tag color={v === 'write' ? 'orange' : 'blue'}>{v}</Tag> },
                      {
                        title: '状态',
                        dataIndex: 'tokenState',
                        width: 90,
                        render: (v: string) => <Tag color={v === 'active' ? 'green' : 'default'}>{v}</Tag>
                      },
                      { title: '连接次数', dataIndex: 'connCount', width: 85 },
                      {
                        title: '过期时间',
                        dataIndex: 'expireMs',
                        width: 155,
                        render: (v: number) => new Date(v).toLocaleString()
                      },
                      {
                        title: '操作',
                        width: 90,
                        render: (_, t) =>
                          t.tokenState === 'active' ? (
                            <Button
                              size="small"
                              danger
                              onClick={async () => {
                                await api.revokeWireProxyToken(t.id);
                                message.success('已吊销代理令牌');
                                await loadAll();
                              }}
                            >
                              吊销
                            </Button>
                          ) : null
                      }
                    ]}
                  />
                </Card>
              </Space>
            )
          },
          {
            key: 'edge-agent',
            label: `内网 Edge Agent 网关 (${agents.filter((a) => a.agentState === 'online').length}/${agents.length})`,
            children: (
              <Card
                size="small"
                title="Edge Agent 节点列表"
                extra={
                  <Space size={8}>
                    <Button type="primary" icon={<PlusOutlined />} onClick={() => setAgentModalOpen(true)}>
                      注册 Edge Agent
                    </Button>
                    <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void loadAll()}>
                      刷新
                    </Button>
                  </Space>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  scroll={{ x: 'max-content' }}
                  dataSource={agents}
                  locale={{ emptyText: <Empty description="暂无内网 Edge Agent，点击右上角注册并获取接入命令" /> }}
                  columns={[
                    {
                      title: '节点名称',
                      key: 'name',
                      width: 180,
                      render: (_, a) => (
                        <Space>
                          <CloudServerOutlined />
                          <span>{a.agentName}</span>
                        </Space>
                      )
                    },
                    { title: '网络区域 (ZoneID)', dataIndex: 'zoneId', width: 140, render: (v: string) => <Tag color="blue">{v}</Tag> },
                    {
                      title: '连接状态',
                      dataIndex: 'agentState',
                      width: 110,
                      render: (v: string) => (
                        <Tag color={v === 'online' ? 'green' : v === 'disabled' ? 'red' : 'default'}>
                          {v === 'online' ? '在线隧道就绪' : v === 'disabled' ? '已禁用' : '离线'}
                        </Tag>
                      )
                    },
                    { title: '活跃隧道', dataIndex: 'activeTunnels', width: 85 },
                    {
                      title: '主机 / 出口 IP / 版本',
                      key: 'host',
                      width: 220,
                      render: (_, a) => `${a.hostName || '-'} · ${a.remoteIp || '-'} (${a.agentVer || '-'})`
                    },
                    {
                      title: '最近心跳',
                      dataIndex: 'lastHbMs',
                      width: 150,
                      render: (v: number) => (v > 0 ? new Date(v).toLocaleString() : '-')
                    },
                    {
                      title: '操作',
                      key: 'ops',
                      width: 280,
                      render: (_, a) => (
                        <Space size={4}>
                          <Button
                            size="small"
                            disabled={a.agentState !== 'online'}
                            icon={<ThunderboltOutlined />}
                            onClick={() => {
                              setProbeAgent(a);
                              setProbeResult(null);
                            }}
                          >
                            穿透探测
                          </Button>
                          <Button size="small" icon={<KeyOutlined />} onClick={() => void handleRotateToken(a)}>
                            轮换令牌
                          </Button>
                          <Button
                            size="small"
                            onClick={async () => {
                              await api.updateEdgeAgentState(a.id, a.agentState === 'disabled' ? 'offline' : 'disabled');
                              message.success('状态已更新');
                              await loadAll();
                            }}
                          >
                            {a.agentState === 'disabled' ? '启用' : '禁用'}
                          </Button>
                          <Popconfirm
                            title={`确认删除 Edge Agent "${a.agentName}"？`}
                            onConfirm={async () => {
                              await api.deleteEdgeAgent(a.id);
                              message.success('已删除');
                              await loadAll();
                            }}
                          >
                            <Button size="small" danger icon={<DeleteOutlined />} />
                          </Popconfirm>
                        </Space>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'edge-topology',
            label: 'VPC 拓扑与多节点故障切换',
            children: <EdgeTopologyGraph />
          }
        ]}
      />

      <Modal
        open={agentModalOpen}
        title="注册内网 Edge Agent 网关"
        onCancel={() => setAgentModalOpen(false)}
        onOk={handleCreateAgent}
        confirmLoading={savingAgent}
      >
        <Space orientation="vertical" size={12} style={{ width: '100%' }}>
          <Input placeholder="节点名称，如 prod-bj-vpc-gateway-01" value={agentName} onChange={(e) => setAgentName(e.target.value)} />
          <Input
            placeholder="网络区域 ZoneID（需与数据源资产 networkZoneId 一致，如 zone-prod-bj）"
            value={zoneId}
            onChange={(e) => setZoneId(e.target.value)}
          />
          <Input placeholder="备注说明 (可选)" value={remark} onChange={(e) => setRemark(e.target.value)} />
        </Space>
      </Modal>

      <Modal
        open={Boolean(tokenReveal)}
        title={tokenReveal?.title}
        onCancel={() => setTokenReveal(null)}
        footer={[
          <Button key="copy" type="primary" icon={<CopyOutlined />} onClick={() => tokenReveal && copyText(tokenReveal.command)}>
            复制启动命令
          </Button>,
          <Button key="close" onClick={() => setTokenReveal(null)}>
            我已妥善保存
          </Button>
        ]}
        width={680}
      >
        {tokenReveal && (
          <Space orientation="vertical" size={10} style={{ width: '100%' }}>
            <Alert type="warning" showIcon title="该令牌仅显示一次，请立即复制到目标内网节点运行" />
            <Typography.Text strong>启动命令：</Typography.Text>
            <Input.TextArea readOnly rows={3} value={tokenReveal.command} className="qs-mono" />
            <Typography.Text strong>独立 Token：</Typography.Text>
            <Input readOnly value={tokenReveal.rawToken} className="qs-mono" />
          </Space>
        )}
      </Modal>

      <Modal
        open={Boolean(probeAgent)}
        title={`内网隧道连通性探测 (${probeAgent?.agentName || ''})`}
        onCancel={() => setProbeAgent(null)}
        onOk={handleRunProbe}
        okText="开始探测"
        confirmLoading={probing}
      >
        <Space orientation="vertical" size={12} style={{ width: '100%' }}>
          <Input addonBefore="内网目标主机" value={probeHost} onChange={(e) => setProbeHost(e.target.value)} />
          <InputNumber addonBefore="端口" min={1} max={65535} value={probePort} onChange={(v) => setProbePort(v || 5432)} style={{ width: '100%' }} />
          {probeResult && (
            <Alert
              type={probeResult.ok ? 'success' : 'error'}
              showIcon
              title={probeResult.ok ? `隧道探测成功 (${probeResult.latencyMs}ms)` : '隧道探测失败'}
              description={probeResult.error}
            />
          )}
        </Space>
      </Modal>
    </Space>
  );
};
