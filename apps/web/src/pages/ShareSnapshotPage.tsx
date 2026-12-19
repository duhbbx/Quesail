import React, { useEffect, useState } from 'react';
import { useNavigate, useParams } from 'react-router-dom';
import { Button, Card, Result, Space, Spin, Tag, Typography, message } from 'antd';
import { ArrowLeftOutlined, CopyOutlined, StopOutlined } from '@ant-design/icons';
import { queryPortalApi, type ReadOnlyShareRecord } from '../api/queryPortalClient';
import { useApp } from '../contexts/AppContext';
import type { EnvTier, QueryResultResponse } from '../types/api';
import { EnvBadge } from '../components/EnvBadge';
import { VirtualResultGrid } from '../components/VirtualResultGrid';

export const ShareSnapshotPage: React.FC = () => {
  const { shareId = '' } = useParams();
  const navigate = useNavigate();
  const { user, canAccessAdmin, themeSpec } = useApp();
  const c = themeSpec.colors;

  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);
  const [share, setShare] = useState<ReadOnlyShareRecord | null>(null);
  const [viewer, setViewer] = useState('');

  useEffect(() => {
    let active = true;
    setLoading(true);
    void queryPortalApi
      .getShare(shareId)
      .then((res) => {
        if (!active) return;
        setShare(res.share);
        setViewer(res.viewer || user?.username || '');
        setError(null);
      })
      .catch((err: unknown) => {
        if (!active) return;
        setError(err instanceof Error ? err.message : '加载只读分享快照失败');
      })
      .finally(() => {
        if (active) setLoading(false);
      });
    return () => {
      active = false;
    };
  }, [shareId, user?.username]);

  if (loading) {
    return (
      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Spin size="large" />
      </div>
    );
  }

  if (error || !share) {
    return (
      <div style={{ padding: 40 }}>
        <Result
          status="warning"
          title="无法访问该分享快照"
          subTitle={error || '链接可能已过期或被撤销'}
          extra={
            <Button type="primary" onClick={() => navigate('/')}>
              返回工作台
            </Button>
          }
        />
      </div>
    );
  }

  const canRevoke = canAccessAdmin || share.createdById === user?.id;
  const resultPayload = share.kind === 'query_result' ? (share.payload as QueryResultResponse | null) : null;
  const watermarkLabel = share.watermarkText
    ? `${share.watermarkText} · ${viewer} · ${new Date().toLocaleDateString()}`
    : '';

  return (
    <div style={{ position: 'relative', height: '100%', display: 'flex', flexDirection: 'column', padding: 14, gap: 10, overflow: 'hidden' }}>
      {watermarkLabel && (
        <div
          style={{
            position: 'absolute',
            inset: 0,
            pointerEvents: 'none',
            zIndex: 5,
            display: 'grid',
            gridTemplateColumns: 'repeat(3, 1fr)',
            gridTemplateRows: 'repeat(4, 1fr)',
            overflow: 'hidden',
            opacity: 0.08
          }}
        >
          {Array.from({ length: 12 }).map((_, i) => (
            <div
              key={i}
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'center',
                transform: 'rotate(-24deg)',
                fontSize: 13,
                fontWeight: 600,
                color: c.textPrimary,
                whiteSpace: 'nowrap'
              }}
            >
              {watermarkLabel}
            </div>
          ))}
        </div>
      )}

      <Card size="small" style={{ flexShrink: 0, zIndex: 2 }}>
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
          <Space size={8} wrap>
            <Button size="small" icon={<ArrowLeftOutlined />} onClick={() => navigate('/')}>
              工作台
            </Button>
            <Typography.Text strong style={{ fontSize: 14 }}>
              {share.title}
            </Typography.Text>
            {share.envTier && <EnvBadge env={share.envTier as EnvTier} />}
            <Tag color="blue" style={{ margin: 0 }}>只读快照</Tag>
            <Tag color="green" style={{ margin: 0 }}>PII 脱敏保护</Tag>
            {share.assetName && <Tag style={{ margin: 0 }}>{share.assetName}</Tag>}
          </Space>
          <Space size={8}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              创建者：{share.createdBy} · 有效期至 {new Date(share.expiresMs).toLocaleString()}
            </Typography.Text>
            <Button
              size="small"
              icon={<CopyOutlined />}
              onClick={() => {
                void navigator.clipboard.writeText(window.location.href);
                message.success('已复制分享链接');
              }}
            >
              复制链接
            </Button>
            {canRevoke && (
              <Button
                size="small"
                danger
                icon={<StopOutlined />}
                onClick={async () => {
                  await queryPortalApi.revokeShare(share.id);
                  message.success('分享链接已撤销');
                  navigate('/');
                }}
              >
                撤销
              </Button>
            )}
          </Space>
        </div>
      </Card>

      <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden', zIndex: 2 }}>
        {resultPayload && Array.isArray(resultPayload.columns) ? (
          <VirtualResultGrid result={resultPayload} />
        ) : (
          <Card size="small" style={{ flex: 1, overflow: 'auto' }}>
            <pre className="qs-mono" style={{ margin: 0, fontSize: 12 }}>
              {JSON.stringify(share.payload, null, 2)}
            </pre>
          </Card>
        )}
      </div>
    </div>
  );
};
