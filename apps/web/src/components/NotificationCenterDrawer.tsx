import React, { useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Badge,
  Button,
  Drawer,
  Empty,
  Segmented,
  Space,
  Spin,
  Tag,
  Typography
} from 'antd';
import {
  BellOutlined,
  CheckOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import type { UserNotificationItem } from '../types/api';

interface NotificationCenterDrawerProps {
  open: boolean;
  onClose: () => void;
}

const CATEGORY_META: Record<string, { label: string; color: string }> = {
  ticket_pending: { label: '待审批', color: 'processing' },
  ticket_approved: { label: '已通过', color: 'success' },
  ticket_rejected: { label: '被驳回', color: 'error' },
  ticket_executed: { label: '执行成功', color: 'success' },
  ticket_failed: { label: '执行失败', color: 'error' },
  ticket_transfer: { label: '转交审批', color: 'warning' },
  ticket_comment: { label: '工单评论', color: 'blue' },
  ticket_cancelled: { label: '已撤回', color: 'default' },
  access_request: { label: '权限申请', color: 'purple' }
};

export const NotificationCenterDrawer: React.FC<NotificationCenterDrawerProps> = ({ open, onClose }) => {
  const navigate = useNavigate();
  const {
    notifications,
    notificationsLoading,
    unreadNotificationCount,
    refreshNotifications,
    markNotificationsRead,
    themeSpec
  } = useApp();
  const c = themeSpec.colors;

  const [filterTab, setFilterTab] = useState<'all' | 'unread' | 'ticket' | 'access_request'>('all');

  const filtered = useMemo(() => {
    return notifications.filter((item) => {
      if (filterTab === 'unread') return !item.isRead;
      if (filterTab === 'ticket') return item.category.startsWith('ticket_');
      if (filterTab === 'access_request') return item.category === 'access_request';
      return true;
    });
  }, [notifications, filterTab]);

  const handleOpenItem = async (item: UserNotificationItem) => {
    if (!item.isRead) {
      await markNotificationsRead({ ids: [item.id] });
    }
    onClose();
    if (item.refKind === 'ticket' && item.refId) {
      navigate('/tickets', { state: { openTicketId: item.refId, ts: Date.now() } });
    } else if (item.refKind === 'access_request') {
      navigate('/tickets');
    }
  };

  return (
    <Drawer
      title={
        <Space size={8}>
          <BellOutlined style={{ color: c.accent }} />
          <span>站内消息通知中心</span>
          {unreadNotificationCount > 0 && (
            <Badge
              count={unreadNotificationCount}
              overflowCount={99}
              color={c.danger}
              style={{ backgroundColor: c.danger }}
            />
          )}
        </Space>
      }
      open={open}
      onClose={onClose}
      width={460}
      extra={
        <Space size={6}>
          <Button
            size="small"
            icon={<ReloadOutlined />}
            loading={notificationsLoading}
            onClick={() => void refreshNotifications()}
          >
            刷新
          </Button>
          <Button
            size="small"
            icon={<CheckOutlined />}
            disabled={unreadNotificationCount === 0}
            onClick={() => void markNotificationsRead({ all: true })}
          >
            全部标为已读
          </Button>
        </Space>
      }
    >
      <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
        <Segmented
          size="small"
          block
          value={filterTab}
          onChange={(v) => setFilterTab(v as typeof filterTab)}
          options={[
            { value: 'all', label: `全部 (${notifications.length})` },
            { value: 'unread', label: `未读 (${unreadNotificationCount})` },
            { value: 'ticket', label: '工单流转' },
            { value: 'access_request', label: '权限审批' }
          ]}
        />

        {notificationsLoading && notifications.length === 0 ? (
          <div style={{ padding: 40, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : filtered.length === 0 ? (
          <Empty
            image={Empty.PRESENTED_IMAGE_SIMPLE}
            description={filterTab === 'unread' ? '暂无未读消息' : '暂无通知消息'}
          />
        ) : (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
            {filtered.map((item) => {
              const meta = CATEGORY_META[item.category] || { label: item.category, color: 'default' };
              return (
                <div
                  key={item.id}
                  onClick={() => void handleOpenItem(item)}
                  style={{
                    cursor: 'pointer',
                    padding: '10px 12px',
                    borderRadius: 6,
                    border: `1px solid ${item.isRead ? c.borderSubtle : c.accentBorder}`,
                    background: item.isRead ? c.bgCanvas : c.accentSoft,
                    display: 'flex',
                    flexDirection: 'column',
                    gap: 4
                  }}
                >
                  <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 8 }}>
                    <Space size={6} wrap>
                      {!item.isRead && (
                        <span
                          style={{
                            width: 7,
                            height: 7,
                            borderRadius: '50%',
                            background: c.danger,
                            display: 'inline-block'
                          }}
                        />
                      )}
                      <Tag color={meta.color} style={{ margin: 0, fontSize: 11 }}>
                        {meta.label}
                      </Tag>
                      <Typography.Text strong style={{ fontSize: 13 }}>
                        {item.title}
                      </Typography.Text>
                    </Space>
                    <Typography.Text type="secondary" style={{ fontSize: 11, flexShrink: 0 }}>
                      {new Date(item.createdMs).toLocaleString()}
                    </Typography.Text>
                  </div>
                  {item.body && (
                    <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>
                      {item.body}
                    </Typography.Text>
                  )}
                </div>
              );
            })}
          </div>
        )}
      </div>
    </Drawer>
  );
};
