import React, { useEffect, useState } from 'react';
import {
  Button,
  Card,
  Drawer,
  Input,
  Modal,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography
} from 'antd';
import { EyeOutlined, PlaySquareOutlined, SearchOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import { useI18n } from '../i18n';
import type { AuditLogItem, SshRecordingItem } from '../types/api';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';
import { AsciinemaPlayer } from '../components/AsciinemaPlayer';

export const AuditPage: React.FC = () => {
  const { t } = useI18n();
  const [logs, setLogs] = useState<AuditLogItem[]>([]);
  const [recordings, setRecordings] = useState<SshRecordingItem[]>([]);
  const [opKind, setOpKind] = useState<string>('');
  const [riskLevel, setRiskLevel] = useState<string>('');
  const [queryText, setQueryText] = useState<string>('');
  const [detailLog, setDetailLog] = useState<AuditLogItem | null>(null);
  const [replayItem, setReplayItem] = useState<{ rec: SshRecordingItem; cast: string } | null>(null);

  const loadLogs = async () => {
    const res = await api.listAuditLogs({
      opKind: opKind || undefined,
      riskLevel: riskLevel || undefined,
      q: queryText || undefined
    });
    setLogs(res.items);
  };

  const loadRecordings = async () => {
    const res = await api.listRecordings();
    setRecordings(res.items);
  };

  useEffect(() => {
    void loadLogs();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [opKind, riskLevel]);

  useEffect(() => {
    void loadRecordings();
  }, []);

  const handleReplay = async (rec: SshRecordingItem) => {
    const cast = await api.getRecordingCast(rec.id);
    setReplayItem({ rec, cast });
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
      <Card size="small">
        <Typography.Title level={5} style={{ margin: 0 }}>
          {t('audit.title')}
        </Typography.Title>
      </Card>

      <Tabs
        items={[
          {
            key: 'logs',
            label: t('audit.tabLogs'),
            children: (
              <Card size="small">
                <Space wrap style={{ marginBottom: 12 }}>
                  <Select
                    allowClear
                    placeholder="操作类型"
                    style={{ width: 140 }}
                    value={opKind || undefined}
                    onChange={(v) => setOpKind(v || '')}
                    options={[
                      { value: 'login', label: '登录认证' },
                      { value: 'query', label: 'SQL 查询' },
                      { value: 'ticket', label: '工单流转' },
                      { value: 'ssh_cmd', label: 'SSH 命令' },
                      { value: 'sftp', label: 'SFTP 传输' },
                      { value: 'rbac', label: 'RBAC 变更' },
                      { value: 'inspect', label: '健康巡检' },
                      { value: 'server_ops', label: '服务器运维' }
                    ]}
                  />
                  <Select
                    allowClear
                    placeholder="风险级别"
                    style={{ width: 120 }}
                    value={riskLevel || undefined}
                    onChange={(v) => setRiskLevel(v || '')}
                    options={[
                      { value: 'high', label: 'HIGH' },
                      { value: 'medium', label: 'MEDIUM' },
                      { value: 'low', label: 'LOW' }
                    ]}
                  />
                  <Input
                    prefix={<SearchOutlined />}
                    placeholder="搜索用户、资产、SQL 或命令关键字"
                    value={queryText}
                    onChange={(e) => setQueryText(e.target.value)}
                    onPressEnter={() => void loadLogs()}
                    style={{ width: 280 }}
                  />
                  <Button type="primary" onClick={() => void loadLogs()}>
                    {t('common.search')}
                  </Button>
                </Space>

                <Table
                  rowKey="id"
                  size="small"
                  dataSource={logs}
                  columns={[
                    {
                      title: '时间',
                      dataIndex: 'createdMs',
                      width: 175,
                      render: (ms: number) => new Date(ms).toLocaleString()
                    },
                    { title: '用户', dataIndex: 'username', width: 120 },
                    {
                      title: '环境 / 资产',
                      width: 210,
                      render: (_, r) =>
                        r.assetName ? (
                          <Space size={6}>
                            {r.envTier && <EnvBadge env={r.envTier} />}
                            <span>{r.assetName}</span>
                          </Space>
                        ) : (
                          '-'
                        )
                    },
                    { title: '类型', dataIndex: 'opKind', width: 100, render: (k: string) => <Tag>{k}</Tag> },
                    { title: '动作', dataIndex: 'opAction', width: 160, render: (a: string) => <span className="qs-mono">{a}</span> },
                    {
                      title: '风险',
                      dataIndex: 'riskLevel',
                      width: 90,
                      render: (lv: string) => (
                        <Tag color={lv === 'high' ? 'red' : lv === 'medium' ? 'orange' : 'green'}>
                          {lv.toUpperCase()}
                        </Tag>
                      )
                    },
                    { title: '客户端 IP', dataIndex: 'clientIp', width: 130 },
                    {
                      title: '详情',
                      width: 90,
                      render: (_, r) => (
                        <Button size="small" icon={<EyeOutlined />} onClick={() => setDetailLog(r)}>
                          查看
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'recordings',
            label: t('audit.tabRecordings'),
            children: (
              <Card size="small">
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={recordings}
                  columns={[
                    {
                      title: '开始时间',
                      dataIndex: 'startedMs',
                      width: 180,
                      render: (ms: number) => new Date(ms).toLocaleString()
                    },
                    {
                      title: 'SSH 资产',
                      render: (_, r) => (
                        <Space size={6}>
                          <EnvBadge env={r.envTier} />
                          <span>{r.assetName || r.assetId}</span>
                        </Space>
                      )
                    },
                    { title: '操作用户', dataIndex: 'username', width: 130 },
                    {
                      title: '时长',
                      dataIndex: 'durationMs',
                      width: 100,
                      render: (ms: number) => `${(ms / 1000).toFixed(1)}s`
                    },
                    {
                      title: '录像体积 (.cast.gz)',
                      dataIndex: 'fileBytes',
                      width: 140,
                      render: (b: number) => `${(b / 1024).toFixed(1)} KB`
                    },
                    {
                      title: '截断保护',
                      dataIndex: 'truncated',
                      width: 100,
                      render: (tr: boolean) => (tr ? <Tag color="red">50MB 截断</Tag> : <Tag color="green">完整</Tag>)
                    },
                    {
                      title: t('common.actions'),
                      width: 130,
                      render: (_, rec) => (
                        <Button
                          type="primary"
                          size="small"
                          icon={<PlaySquareOutlined />}
                          onClick={() => handleReplay(rec)}
                        >
                          {t('audit.replay')}
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          }
        ]}
      />

      <Drawer
        title="审计事件载荷详情"
        width={560}
        open={Boolean(detailLog)}
        onClose={() => setDetailLog(null)}
      >
        {detailLog && (
          <div style={{ height: 420 }}>
            <CodeMirrorEditor value={JSON.stringify(detailLog, null, 2)} language="json" readOnly />
          </div>
        )}
      </Drawer>

      <Modal
        title={
          replayItem
            ? `SSH 会话录像回放 · ${replayItem.rec.assetName || replayItem.rec.assetId} (${replayItem.rec.username})`
            : ''
        }
        width={880}
        open={Boolean(replayItem)}
        onCancel={() => setReplayItem(null)}
        footer={null}
        destroyOnHidden
      >
        {replayItem && <AsciinemaPlayer castText={replayItem.cast} />}
      </Modal>
    </div>
  );
};
