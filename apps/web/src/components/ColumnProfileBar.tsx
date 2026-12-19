import React, { useMemo } from 'react';
import { Progress, Space, Tag, Typography } from 'antd';
import { CloseOutlined } from '@ant-design/icons';
import type { QueryResultResponse } from '../types/api';

interface ColumnProfileBarProps {
  result: QueryResultResponse;
  columnName: string;
  onClose: () => void;
}

export const ColumnProfileBar: React.FC<ColumnProfileBarProps> = ({ result, columnName, onClose }) => {
  const profile = useMemo(() => {
    const colIdx = result.columns.indexOf(columnName);
    if (colIdx < 0) return null;
    const total = result.rows.length;
    let nullCount = 0;
    const freq = new Map<string, number>();
    const nums: number[] = [];

    for (const row of result.rows) {
      const v = row[colIdx];
      if (v === null || v === undefined || v === '') {
        nullCount += 1;
        continue;
      }
      const s = String(v);
      freq.set(s, (freq.get(s) || 0) + 1);
      const n = typeof v === 'number' ? v : Number(s);
      if (Number.isFinite(n)) nums.push(n);
    }

    const isNumeric = nums.length > 0 && nums.length >= (total - nullCount) * 0.8;
    const bins: number[] = [];
    let minVal = 0;
    let maxVal = 0;
    if (isNumeric) {
      minVal = Math.min(...nums);
      maxVal = Math.max(...nums);
      const span = Math.max(maxVal - minVal, 1e-9);
      const binCount = 8;
      for (let i = 0; i < binCount; i++) bins.push(0);
      for (const n of nums) {
        const bi = Math.min(binCount - 1, Math.floor(((n - minVal) / span) * binCount));
        bins[bi] += 1;
      }
    }
    const topValues = Array.from(freq.entries())
      .sort((a, b) => b[1] - a[1])
      .slice(0, 5);
    const nullPct = total > 0 ? Math.round((nullCount / total) * 1000) / 10 : 0;
    return { total, nullCount, nullPct, distinct: freq.size, isNumeric, bins, minVal, maxVal, topValues };
  }, [result, columnName]);

  if (!profile) return null;
  const maxBin = Math.max(...profile.bins, 1);

  return (
    <div
      style={{
        display: 'flex',
        flexWrap: 'wrap',
        alignItems: 'center',
        gap: 12,
        padding: '6px 10px',
        borderBottom: '1px solid var(--qs-borderSubtle)',
        background: 'var(--qs-bgSubtle)',
        fontSize: 12
      }}
    >
      <Space size={6}>
        <Typography.Text strong className="qs-mono">{columnName}</Typography.Text>
        <Tag color="blue" style={{ margin: 0 }}>唯一值 {profile.distinct}</Tag>
        <Tag color={profile.nullPct > 20 ? 'orange' : 'green'} style={{ margin: 0 }}>
          空值率 {profile.nullPct}% ({profile.nullCount}/{profile.total})
        </Tag>
      </Space>

      {profile.isNumeric && profile.bins.length > 0 && (
        <Space size={6} align="center">
          <Typography.Text type="secondary" style={{ fontSize: 11 }}>{profile.minVal}</Typography.Text>
          <svg width={88} height={22} aria-label="column-histogram">
            {profile.bins.map((cnt, i) => {
              const h = Math.max(2, Math.round((cnt / maxBin) * 18));
              return (
                <rect
                  key={i}
                  x={i * 11}
                  y={20 - h}
                  width={9}
                  height={h}
                  rx={1}
                  fill="currentColor"
                  opacity={0.75}
                />
              );
            })}
          </svg>
          <Typography.Text type="secondary" style={{ fontSize: 11 }}>{profile.maxVal}</Typography.Text>
        </Space>
      )}

      {!profile.isNumeric && profile.topValues.length > 0 && (
        <Space size={8} wrap>
          {profile.topValues.map(([val, cnt]) => {
            const pct = profile.total > 0 ? Math.round((cnt / profile.total) * 100) : 0;
            return (
              <Space key={val} size={4}>
                <Typography.Text ellipsis style={{ maxWidth: 90, fontSize: 11 }} title={val}>
                  {val}
                </Typography.Text>
                <Progress percent={pct} size="small" style={{ width: 48, margin: 0 }} showInfo={false} />
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>{pct}%</Typography.Text>
              </Space>
            );
          })}
        </Space>
      )}

      <CloseOutlined style={{ marginLeft: 'auto', cursor: 'pointer' }} onClick={onClose} />
    </div>
  );
};
