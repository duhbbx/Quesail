import React, { useEffect, useState } from 'react';
import { Alert, Button, Card, Select, Space, Steps, Tag, Typography, message } from 'antd';
import { PlayCircleOutlined, SafetyCertificateOutlined, SendOutlined } from '@ant-design/icons';
import { aiBiLakeApi, type RunbookStepResult, type RunbookTemplate } from '../../api/aiBiLakeClient';
import { showErrorModal } from '../ErrorDialog';

interface AiRunbookAgentTabProps {
  assetId?: string;
  currentSql?: string;
  onSubmitDraftTicket?: (sql: string, title: string) => void;
}

export const AiRunbookAgentTab: React.FC<AiRunbookAgentTabProps> = ({
  assetId,
  currentSql,
  onSubmitDraftTicket
}) => {
  const [templates, setTemplates] = useState<RunbookTemplate[]>([]);
  const [selectedId, setSelectedId] = useState('');
  const [runningStep, setRunningStep] = useState<string | null>(null);
  const [results, setResults] = useState<Record<string, RunbookStepResult>>({});

  useEffect(() => {
    void aiBiLakeApi.listRunbooks().then((res) => {
      const items = res.items || [];
      setTemplates(items);
      if (items[0]) setSelectedId(items[0].id);
    });
  }, []);

  const active = templates.find((t) => t.id === selectedId) || templates[0] || null;

  const runStep = async (stepId: string, action: string) => {
    setRunningStep(stepId);
    try {
      const res = await aiBiLakeApi.executeRunbookStep({
        assetId,
        stepId,
        action,
        sql: currentSql
      });
      setResults((prev) => ({ ...prev, [stepId]: res }));
      message.success('诊断步骤已执行');
    } catch (err) {
      showErrorModal({ key: 'runbook-step', title: '执行排障剧本步骤失败', error: err });
    } finally {
      setRunningStep(null);
    }
  };

  if (!active) return null;

  const completedCount = active.steps.filter((s) => Boolean(results[s.id])).length;

  return (
    <Space direction="vertical" size={10} style={{ width: '100%', padding: 10 }}>
      <Select
        size="small"
        style={{ width: '100%' }}
        value={active.id}
        onChange={(v: string) => {
          setSelectedId(v);
          setResults({});
        }}
        options={templates.map((t) => ({ value: t.id, label: t.title }))}
      />
      <Alert type="info" showIcon message={active.description} />
      <Steps
        direction="vertical"
        size="small"
        current={completedCount}
        items={active.steps.map((s) => {
          const r = results[s.id];
          return {
            title: (
              <Space size={6} wrap>
                <span>{s.title}</span>
                {s.requiresConfirmation && <Tag color="orange" icon={<SafetyCertificateOutlined />}>需人工确认</Tag>}
              </Space>
            ),
            status: r ? (r.status === 'awaiting_human' ? 'process' : 'finish') : 'wait',
            description: (
              <Space direction="vertical" size={6} style={{ width: '100%', marginTop: 4 }}>
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>{s.description}</Typography.Text>
                <Button
                  size="small"
                  type={r ? 'default' : 'primary'}
                  icon={<PlayCircleOutlined />}
                  loading={runningStep === s.id}
                  onClick={() => void runStep(s.id, s.action)}
                >
                  {r ? '重新执行' : '执行此步'}
                </Button>
                {r && (
                  <Card size="small">
                    <Typography.Text style={{ fontSize: 12 }}>{r.summary}</Typography.Text>
                    {r.draftTicketSql && (
                      <Space direction="vertical" size={6} style={{ width: '100%', marginTop: 6 }}>
                        <pre className="qs-mono" style={{ margin: 0, fontSize: 11.5, whiteSpace: 'pre-wrap' }}>
                          {r.draftTicketSql}
                        </pre>
                        {onSubmitDraftTicket && (
                          <Button
                            size="small"
                            type="primary"
                            icon={<SendOutlined />}
                            onClick={() => onSubmitDraftTicket(r.draftTicketSql!, `Runbook 处置 · ${active.title}`)}
                          >
                            一键转为变更工单
                          </Button>
                        )}
                      </Space>
                    )}
                  </Card>
                )}
              </Space>
            )
          };
        })}
      />
    </Space>
  );
};
