import React, { useCallback, useEffect, useState } from 'react';
import { Alert, Button, Card, Checkbox, List, Space, Tag, Typography, message } from 'antd';
import { CopyOutlined, RobotOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { aiMcpApi, type TicketAIPrecheckResponse } from '../../api/aiMcpClient';
import { showErrorModal } from '../ErrorDialog';

const AUTO_PRECHECK_KEY = 'quesail_ticket_auto_precheck_v1';

interface TicketAiPrecheckCardProps {
  ticketId: string;
  ticketStatus?: string;
}

const RISK_META: Record<string, { label: string; color: string; alertType: 'success' | 'warning' | 'error' }> = {
  low: { label: '低风险', color: 'success', alertType: 'success' },
  medium: { label: '中风险', color: 'warning', alertType: 'warning' },
  high: { label: '高风险', color: 'error', alertType: 'error' }
};

export const TicketAiPrecheckCard: React.FC<TicketAiPrecheckCardProps> = ({ ticketId, ticketStatus }) => {
  const [loading, setLoading] = useState(false);
  const [report, setReport] = useState<TicketAIPrecheckResponse | null>(null);
  const [autoRun, setAutoRun] = useState<boolean>(() => {
    try {
      return localStorage.getItem(AUTO_PRECHECK_KEY) !== '0';
    } catch {
      return true;
    }
  });

  const runPrecheck = useCallback(async (id: string, silent = false) => {
    setLoading(true);
    try {
      const res = await aiMcpApi.ticketAiPrecheck(id);
      setReport(res);
    } catch (err) {
      if (!silent) {
        showErrorModal({ key: `ticket-precheck:${id}`, title: '执行 AI 变更预审失败', error: err });
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    setReport(null);
    if (!ticketId || !autoRun) return;
    if (ticketStatus && ticketStatus !== 'pending' && ticketStatus !== 'pending_approval') return;
    let active = true;
    setLoading(true);
    void aiMcpApi
      .ticketAiPrecheck(ticketId)
      .then((res) => {
        if (active) setReport(res);
      })
      .catch(() => {
        // Silent auto-precheck fallback; user can click manually for details.
      })
      .finally(() => {
        if (active) setLoading(false);
      });
    return () => {
      active = false;
    };
  }, [ticketId, ticketStatus, autoRun]);

  const handleCopyMarkdown = async () => {
    if (!report) return;
    const meta = RISK_META[report.riskLevel] || RISK_META.medium;
    const md = [
      `### AI 变更风险预审（${meta.label} · ${report.score}/100）`,
      `- **摘要**：${report.summary}`,
      `- **审批建议**：${report.approvalAdvice}`,
      `- **回滚评估**：${report.rollbackAssessment}`,
      report.lockRisks?.length ? `- **锁表与破坏性风险**：\n${report.lockRisks.map((r) => `  - ${r}`).join('\n')}` : '',
      report.checklist?.length ? `- **审批前核对清单**：\n${report.checklist.map((c) => `  - [ ] ${c}`).join('\n')}` : '',
      `> 引擎：${report.provider} · 耗时：${report.elapsedMs} ms`
    ]
      .filter(Boolean)
      .join('\n');
    try {
      await navigator.clipboard.writeText(md);
      message.success('已复制 Markdown 审查意见');
    } catch {
      message.warning('当前环境不支持剪贴板写入');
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
        <Space size={8}>
          <Checkbox
            checked={autoRun}
            onChange={(e) => {
              const next = e.target.checked;
              setAutoRun(next);
              try {
                localStorage.setItem(AUTO_PRECHECK_KEY, next ? '1' : '0');
              } catch {
                // ignore
              }
            }}
          >
            <span style={{ fontSize: 11.5 }}>待审自动预审</span>
          </Checkbox>
          {report && (
            <Button size="small" icon={<CopyOutlined />} onClick={() => void handleCopyMarkdown()}>
              复制审查意见
            </Button>
          )}
          <Button
            size="small"
            icon={<SafetyCertificateOutlined />}
            loading={loading}
            onClick={() => void runPrecheck(ticketId)}
          >
            {report ? '重新预审' : '执行 AI 预审'}
          </Button>
        </Space>
      }
    >
      {!report ? (
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          {loading
            ? '正在自动结合环境层级、DDL/DML 语句特征、预估影响行数与回滚脚本生成预审意见'
            : '点击右上角按钮，结合目标环境层级、DDL/DML 语句特征、预估影响行数与回滚脚本生成审批预审意见。'}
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
