import React, { useEffect, useState } from 'react';
import { Button, Drawer, Empty, Space, Tag, Typography } from 'antd';
import { CodeOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { realtimeEvents } from '../../api/realtime';
import { useApp } from '../../contexts/AppContext';
import type { MigrationJobItem } from '../../types/api';

interface MigrationHistoryDrawerProps {
  open: boolean;
  onClose: () => void;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

export const MigrationHistoryDrawer: React.FC<MigrationHistoryDrawerProps> = ({
  open,
  onClose,
  onOpenInQuery
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const [sseJobs, setSseJobs] = useState<MigrationJobItem[]>([]);

  useEffect(() => {
    if (!open) return;
    api
      .listMigrations()
      .then((res) => setSseJobs(res.items || []))
      .catch(() => {});
    const off = realtimeEvents.on<MigrationJobItem>('migration.progress', (job) => {
      setSseJobs((prev) => {
        const idx = prev.findIndex((p) => p.id === job.id);
        if (idx >= 0) {
          const next = [...prev];
          next[idx] = job;
          return next;
        }
        return [job, ...prev];
      });
    });
    return off;
  }, [open]);

  return (
    <Drawer title="历史迁移任务记录 (SSE)" open={open} onClose={onClose} width={560}>
      {sseJobs.length === 0 ? (
        <Empty description="暂无历史异步 SSE 迁移任务" />
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
          {sseJobs.map((job) => (
            <div
              key={job.id}
              style={{ padding: 10, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}
            >
              <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                <Typography.Text strong>{job.jobName}</Typography.Text>
                <Tag color={job.jobState === 'completed' ? 'success' : job.jobState === 'failed' ? 'error' : 'processing'}>
                  {job.jobState} ({job.doneTables}/{job.totalTables})
                </Tag>
              </Space>
              {job.generatedSql && (
                <Button
                  size="small"
                  style={{ marginTop: 6 }}
                  icon={<CodeOutlined />}
                  onClick={() => onOpenInQuery(job.generatedSql || '', job.jobName, job.targetAssetId)}
                >
                  在查询页打开生成 SQL
                </Button>
              )}
            </div>
          ))}
        </div>
      )}
    </Drawer>
  );
};
