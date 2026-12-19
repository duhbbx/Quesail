import React, { useEffect, useState } from 'react';
import { Alert, Button, Card, List, Space, Tag, Typography } from 'antd';
import { RobotOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { aiMcpApi, type TicketAIPrecheckResponse } from '../../api/aiMcpClient';
import { showErrorModal } from '../ErrorDialog';

interface TicketAiPrecheckCardProps {
  ticketId: string;
}

const RISK_META: Record<string, { label: string; color: string; alertType: 'success' | 'warning' | 'error' }> = {
  low: { label: '低风险', color: 'success', alertType: 'success' },
  medium: { label: '中风险', color: 'warning', alertType: 'warning' },
  high: { label: '高风险', color: 'error', alertType: 'error' }
};

export const TicketAiPrecheckCard: React.FC<TicketAiPrecheckCardProps> = ({ ticketId }) => {
  const [loading, setLoading] = useState(false);
  const [report, setReport] = useState<TicketAIPrecheckResponse | null>(null);

  useEffect(() => {
    setReport(null);
  }, [ticketId]);

  const handleRun = async () => {
    setLoading(true);
    try {
      const res = await aiMcpApi.ticketAiPrecheck(ticketId);
      setReport(res);
    } catch (err) {
      showErrorModal({ key: `ticket-precheck:${ticketId}`, title: '执行 AI 变更预审失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  const meta = report ? RISK_META[report.riskLevel] || RISK_META.medium : null;

  return (
    <Card
      size="small"
      title={
        <Space size={6}>
          <RobotOutlined />
          <span>AI 变更风险预审</span>
          {report && meta && (
            <Tag color={meta.color} style={{ margin: 0 }}>
              {meta.label} · {report.score}/100
            </Tag>
          )}
        </Space>
      }
      extra={
        <Button size="small" icon={<SafetyCertificateOutlined />} loading={loading} onClick={() => void handleRun()}>
          {report ? '重新预审' : '执行 AI 预审'}
        </Button>
      }
    >
      {!report ? (
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          点击右上角按钮，结合目标环境层级、DDL/DML 语句特征、预估影响行数与回滚脚本生成审批预审意见。
        </Typography.Text>
      ) : (
        <Space direction="vertical" style={{ width: '100%' }} size={8}>
          <Alert
            type={meta?.alertType || 'info'}
            showIcon
            message={report.summary}
            description={report.approvalAdvice}
          />
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 10 }}>
            <List
              size="small"
              bordered
              header={<Typography.Text strong style={{ fontSize: 12 }}>锁表与破坏性风险</Typography.Text>}
              dataSource={report.lockRisks || []}
              renderItem={(item) => <List.Item style={{ fontSize: 12 }}>{item}</List.Item>}
            />
            <List
              size="small"
              bordered
              header={<Typography.Text strong style={{ fontSize: 12 }}>审批前核对清单</Typography.Text>}
              dataSource={report.checklist || []}
              renderItem={(item) => <List.Item style={{ fontSize: 12 }}>{item}</List.Item>}
            />
          </div>
          <Typography.Text style={{ fontSize: 12 }}>
            <strong>回滚评估：</strong>
            {report.rollbackAssessment}
          </Typography.Text>
          <Typography.Text type="secondary" style={{ fontSize: 11 }}>
            引擎：{report.provider} · 耗时：{report.elapsedMs} ms
          </Typography.Text>
        </Space>
      )}
    </Card>
  );
};
