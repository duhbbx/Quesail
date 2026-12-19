import React, { useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Progress,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { BugOutlined, ReloadOutlined, RobotOutlined, SendOutlined } from '@ant-design/icons';
import { enterpriseNextApi, type AIOpsIncidentItem } from '../../api/enterpriseNextClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

interface AIOpsAttributionPanelProps {
  asset: AssetItem | null;
  onOpenTicket: (sql: string, title: string) => void;
}

export const AIOpsAttributionPanel: React.FC<AIOpsAttributionPanelProps> = ({ asset, onOpenTicket }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [triggerKind, setTriggerKind] = useState<'auto' | 'lock_block' | 'slow_sql' | 'connection_spike'>('auto');
  const [lookbackHours, setLookbackHours] = useState<number>(24);
  const [running, setRunning] = useState(false);
  const [incidents, setIncidents] = useState<AIOpsIncidentItem[]>([]);
  const [active, setActive] = useState<AIOpsIncidentItem | null>(null);

  const loadHistory = async () => {
    try {
      const res = await enterpriseNextApi.listAIOpsIncidents(asset?.id);
      const list = res.items || [];
      setIncidents(list);
      if (list.length > 0 && !active) setActive(list[0]);
    } catch {
      // ignore initial load errors
    }
  };

  useEffect(() => {
    setActive(null);
    void loadHistory();
  }, [asset?.id]);

  const handleRunAttribute = async () => {
    if (!asset) {
      message.warning('请先选择目标数据库资产');
      return;
    }
    setRunning(true);
    try {
      const res = await enterpriseNextApi.attributeAIOpsIncident(asset.id, {
        triggerKind,
        lookbackHours
      });
      setActive(res.report);
      setIncidents((prev) => [res.report, ...prev]);
      message.success('已完成阻塞树、慢 SQL、执行计划与近期变更关联归因');
    } catch (e: unknown) {
      showErrorModal({ title: 'AIOps 故障自动归因失败', error: e });
    } finally {
      setRunning(false);
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title={
          <Space>
            <RobotOutlined />
            <span>AIOps 故障自动归因与只读止血草案</span>
          </Space>
        }
        extra={
          <Space wrap>
            <Select
              size="small"
              style={{ width: 150 }}
              value={triggerKind}
              onChange={setTriggerKind}
              options={[
                { label: '全面自动巡检归因', value: 'auto' },
                { label: '锁阻塞 / 死锁归因', value: 'lock_block' },
                { label: '慢 SQL 飙升归因', value: 'slow_sql' },
                { label: '连接池打满归因', value: 'connection_spike' }
              ]}
            />
            <Select
              size="small"
              style={{ width: 120 }}
              value={lookbackHours}
              onChange={setLookbackHours}
              options={[
                { label: '回溯 6 小时', value: 6 },
                { label: '回溯 24 小时', value: 24 },
                { label: '回溯 72 小时', value: 72 }
              ]}
            />
            <Button size="small" type="primary" icon={<BugOutlined />} loading={running} onClick={handleRunAttribute}>
              开始智能归因分析
            </Button>
            <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadHistory()}>
              刷新历史
            </Button>
          </Space>
        }
      >
        {active ? (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Alert
              type={active.severity === 'critical' ? 'error' : active.severity === 'warning' ? 'warning' : 'success'}
              showIcon
              message={`[${active.assetName}] ${active.summary}`}
              description={`采集快照：总会话 ${active.evidence?.sessionCount ?? 0}，活跃会话 ${
                active.evidence?.activeSessions ?? 0
              }，近期关联变更工单 ${(active.evidence?.recentTickets || []).length} 笔`}
            />

            <div style={{ display: 'grid', gridTemplateColumns: 'repeat(auto-fit, minmax(290px, 1fr))', gap: 10 }}>
              {(active.rootCauses || []).map((rc) => (
                <div
                  key={rc.rank}
                  style={{
                    padding: 10,
                    borderRadius: 6,
                    background: c.bgSubtle,
                    border: `1px solid ${c.borderSubtle}`
                  }}
                >
                  <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                    <Tag color={rc.rank === 1 ? 'red' : 'blue'}>根因 #{rc.rank}</Tag>
                    <Typography.Text style={{ fontSize: 12, color: c.textMuted }}>
                      置信度 {(rc.confidence * 100).toFixed(0)}%
                    </Typography.Text>
                  </Space>
                  <Typography.Text strong style={{ display: 'block', marginTop: 4, color: c.textPrimary }}>
                    {rc.title}
                  </Typography.Text>
                  <Progress percent={Math.round(rc.confidence * 100)} size="small" showInfo={false} />
                  <Typography.Paragraph style={{ fontSize: 12, marginBottom: 4, color: c.textSecondary }}>
                    {rc.summary}
                  </Typography.Paragraph>
                  {(rc.evidence || []).map((ev, i) => (
                    <Tag key={i} style={{ marginTop: 2, whiteSpace: 'normal' }}>
                      {ev}
                    </Tag>
                  ))}
                </div>
              ))}
            </div>

            {(active.mitigationDrafts || []).length > 0 && (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
                <Typography.Text strong>只读止血处置草案（需通过审批单生效）</Typography.Text>
                {active.mitigationDrafts.map((d, idx) => (
                  <div
                    key={idx}
                    style={{
                      padding: 10,
                      borderRadius: 6,
                      background: c.bgSurface,
                      border: `1px solid ${c.border}`
                    }}
                  >
                    <Space style={{ justifyContent: 'space-between', width: '100%', marginBottom: 6 }}>
                      <Space>
                        <Tag color="gold">只读草案</Tag>
                        <Typography.Text strong>{d.title}</Typography.Text>
                      </Space>
                      <Button
                        size="small"
                        type="primary"
                        icon={<SendOutlined />}
                        onClick={() => onOpenTicket(d.sql, d.title)}
                      >
                        提交止血审批工单
                      </Button>
                    </Space>
                    <CodeMirrorEditor value={d.sql} dialect={asset?.driverKey} readOnly height="88px" />
                    <Typography.Text style={{ fontSize: 11, color: c.textMuted, display: 'block', marginTop: 4 }}>
                      {d.targetNote}
                    </Typography.Text>
                  </div>
                ))}
              </div>
            )}

            {active.evidence?.explainPreview && (
              <div>
                <Typography.Text strong style={{ display: 'block', marginBottom: 4 }}>
                  Top 慢 SQL 只读 EXPLAIN 线索
                </Typography.Text>
                <CodeMirrorEditor value={active.evidence.explainPreview} language="text" readOnly height="120px" />
              </div>
            )}
          </Space>
        ) : (
          <Empty description="点击右上角「开始智能归因分析」，自动串联阻塞树、慢 SQL 与近期变更工单" />
        )}
      </Card>

      {incidents.length > 0 && (
        <Card size="small" title={`历史归因记录 (${incidents.length})`}>
          <Table
            size="small"
            pagination={{ pageSize: 5 }}
            rowKey="id"
            dataSource={incidents}
            onRow={(r) => ({ style: { cursor: 'pointer' }, onClick: () => setActive(r) })}
            columns={[
              { title: '资产', dataIndex: 'assetName', width: 150 },
              {
                title: '级别',
                dataIndex: 'severity',
                width: 90,
                render: (v: string) => <Tag color={v === 'critical' ? 'red' : v === 'warning' ? 'orange' : 'green'}>{v}</Tag>
              },
              { title: '触发场景', dataIndex: 'triggerKind', width: 120 },
              { title: '归因结论摘要', dataIndex: 'summary' },
              {
                title: '分析时间',
                dataIndex: 'createdMs',
                width: 165,
                render: (v: number) => new Date(v).toLocaleString()
              }
            ]}
          />
        </Card>
      )}
    </Space>
  );
};
