import React, { useCallback, useEffect, useState } from 'react';
import { useNavigate, useParams } from 'react-router-dom';
import {
  Alert,
  Button,
  Card,
  Descriptions,
  Empty,
  Input,
  Space,
  Spin,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ArrowLeftOutlined,
  CheckOutlined,
  CloseOutlined,
  CopyOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type { EnvTier, TicketItem } from '../types/api';
import { EnvBadge } from '../components/EnvBadge';
import { showErrorModal } from '../components/ErrorDialog';

export const MobileTicketApprovePage: React.FC = () => {
  const { ticketId } = useParams();
  const navigate = useNavigate();
  const { t } = useI18n();
  const { themeSpec } = useApp();

  const [loading, setLoading] = useState(true);
  const [items, setItems] = useState<TicketItem[]>([]);
  const [detail, setDetail] = useState<TicketItem | null>(null);
  const [remark, setRemark] = useState('');
  const [submitting, setSubmitting] = useState<'approve' | 'reject' | null>(null);

  const loadList = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listTickets({ pendingMe: true });
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'm-tickets-list', title: '加载待审批工单失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  const loadDetail = useCallback(async (id: string) => {
    setLoading(true);
    try {
      const tk = await api.getTicket(id);
      setDetail(tk);
    } catch (err) {
      showErrorModal({ key: 'm-ticket-detail', title: '加载工单详情失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    if (ticketId) {
      void loadDetail(ticketId);
    } else {
      void loadList();
    }
  }, [ticketId, loadDetail, loadList]);

  const handleDecision = async (decision: 'approve' | 'reject') => {
    if (!detail) return;
    setSubmitting(decision);
    try {
      const updated = await api.approveTicket(detail.id, { decision, remark: remark.trim() || undefined });
      setDetail(updated);
      setRemark('');
      message.success(decision === 'approve' ? '已同意通过' : '已驳回工单');
    } catch (err) {
      showErrorModal({ key: 'm-ticket-decide', title: '审批操作失败', error: err });
    } finally {
      setSubmitting(null);
    }
  };

  return (
    <div style={{ minHeight: '100vh', background: themeSpec.colors.bgCanvas, paddingBottom: ticketId ? 110 : 24 }}>
      <div
        style={{
          position: 'sticky',
          top: 0,
          zIndex: 10,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          padding: '10px 14px',
          background: themeSpec.colors.bgSurface,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
        }}
      >
        <Space size={8}>
          <Button
            size="small"
            icon={<ArrowLeftOutlined />}
            onClick={() => (ticketId ? navigate('/m/tickets') : navigate('/tickets'))}
          >
            {ticketId ? t('mobile.back') : t('nav.tickets')}
          </Button>
          <Typography.Text strong style={{ fontSize: 15 }}>
            {ticketId ? detail?.ticketNo || t('mobile.title') : t('mobile.pendingList')}
          </Typography.Text>
        </Space>
        <Space size={6}>
          {ticketId && (
            <Button
              size="small"
              icon={<CopyOutlined />}
              onClick={() => {
                void navigator.clipboard?.writeText(window.location.href);
                message.success('已复制移动审批链接');
              }}
            />
          )}
          <Button
            size="small"
            icon={<ReloadOutlined />}
            onClick={() => (ticketId ? void loadDetail(ticketId) : void loadList())}
          />
        </Space>
      </div>

      <div style={{ maxWidth: 640, margin: '0 auto', padding: 12, display: 'flex', flexDirection: 'column', gap: 12 }}>
        {loading ? (
          <div style={{ padding: 48, textAlign: 'center' }}><Spin size="large" /></div>
        ) : !ticketId ? (
          items.length === 0 ? (
            <Empty description="暂无待我审批的工单" />
          ) : (
            items.map((tk) => (
              <Card
                key={tk.id}
                size="small"
                hoverable
                onClick={() => navigate(`/m/tickets/${tk.id}`)}
                styles={{ body: { padding: 14 } }}
              >
                <Space direction="vertical" size={6} style={{ width: '100%' }}>
                  <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                    <Typography.Text strong style={{ fontSize: 14 }}>{tk.title}</Typography.Text>
                    {tk.envTier && <EnvBadge env={tk.envTier as EnvTier} />}
                  </div>
                  <Space wrap size={6}>
                    <Tag className="qs-mono">{tk.ticketNo}</Tag>
                    <Tag color={tk.riskLevel === 'high' ? 'red' : tk.riskLevel === 'medium' ? 'orange' : 'blue'}>
                      {tk.riskLevel || 'normal'}
                    </Tag>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      {tk.applicantName || tk.applicantId}
                    </Typography.Text>
                  </Space>
                </Space>
              </Card>
            ))
          )
        ) : !detail ? (
          <Empty description="未找到该工单" />
        ) : (
          <>
            <Card size="small">
              <Space direction="vertical" size={8} style={{ width: '100%' }}>
                <Space wrap>
                  {detail.envTier && <EnvBadge env={detail.envTier as EnvTier} />}
                  <Tag color={detail.riskLevel === 'high' ? 'red' : 'blue'}>{detail.riskLevel || 'normal'}</Tag>
                  <Tag>{detail.ticketState}</Tag>
                </Space>
                <Typography.Title level={5} style={{ margin: 0 }}>{detail.title}</Typography.Title>
                <Descriptions size="small" column={1}>
                  <Descriptions.Item label="工单编号">{detail.ticketNo}</Descriptions.Item>
                  <Descriptions.Item label="目标资产">{detail.assetName || detail.assetId || '-'}</Descriptions.Item>
                  <Descriptions.Item label="申请人">{detail.applicantName || detail.applicantId}</Descriptions.Item>
                  <Descriptions.Item label="类型">{detail.ticketKind}</Descriptions.Item>
                </Descriptions>
              </Space>
            </Card>

            <Card size="small" title="变更 SQL / 载荷内容">
              <pre
                className="qs-mono"
                style={{
                  margin: 0,
                  padding: 10,
                  borderRadius: 6,
                  background: themeSpec.colors.bgSubtle,
                  fontSize: 12,
                  overflowX: 'auto',
                  whiteSpace: 'pre-wrap',
                  wordBreak: 'break-word'
                }}
              >
                {detail.payload?.sql || JSON.stringify(detail.payload || {}, null, 2)}
              </pre>
            </Card>

            {detail.policyJson?.summary && (
              <Card size="small" title="策略预检与影响评估">
                <Alert
                  type={
                    detail.policyJson.effectiveAction === 'block' || detail.riskLevel === 'high'
                      ? 'warning'
                      : 'info'
                  }
                  showIcon
                  message={detail.policyJson.summary}
                />
              </Card>
            )}
          </>
        )}
      </div>

      {ticketId && detail && detail.ticketState === 'pending' && (
        <div
          style={{
            position: 'fixed',
            bottom: 0,
            left: 0,
            right: 0,
            background: themeSpec.colors.bgSurface,
            borderTop: `1px solid ${themeSpec.colors.borderSubtle}`,
            padding: '10px 14px'
          }}
        >
          <div style={{ maxWidth: 640, margin: '0 auto', display: 'flex', flexDirection: 'column', gap: 8 }}>
            <Input
              placeholder={t('mobile.commentPlaceholder')}
              value={remark}
              onChange={(e) => setRemark(e.target.value)}
            />
            <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 10 }}>
              <Button
                danger
                size="large"
                icon={<CloseOutlined />}
                loading={submitting === 'reject'}
                onClick={() => void handleDecision('reject')}
              >
                {t('mobile.reject')}
              </Button>
              <Button
                type="primary"
                size="large"
                icon={<CheckOutlined />}
                loading={submitting === 'approve'}
                onClick={() => void handleDecision('approve')}
              >
                {t('mobile.approve')}
              </Button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
};
