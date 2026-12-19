import React from 'react';
import { Button, Tooltip, Typography } from 'antd';
import { RightOutlined, StepForwardOutlined } from '@ant-design/icons';

export const AGG_STAGE_PRESETS: Array<{ op: string; label: string; template: string }> = [
  { op: '$match', label: '$match 条件过滤', template: '{\n  "status": "PAID"\n}' },
  {
    op: '$group',
    label: '$group 分组聚合',
    template: '{\n  "_id": "$status",\n  "count": { "$sum": 1 }\n}'
  },
  { op: '$project', label: '$project 字段投影', template: '{\n  "_id": 1,\n  "status": 1\n}' },
  { op: '$sort', label: '$sort 排序', template: '{\n  "_id": -1\n}' },
  { op: '$limit', label: '$limit 条数限制', template: '50' },
  { op: '$skip', label: '$skip 跳过条数', template: '0' },
  { op: '$unwind', label: '$unwind 数组展开', template: '"$items"' },
  {
    op: '$lookup',
    label: '$lookup 关联集合',
    template:
      '{\n  "from": "users",\n  "localField": "user_id",\n  "foreignField": "_id",\n  "as": "userInfo"\n}'
  },
  { op: '$count', label: '$count 计数', template: '"total"' }
];

interface StageLike {
  id: string;
  op: string;
  enabled: boolean;
}

interface MongoStagePreviewBarProps {
  stages: StageLike[];
  running: boolean;
  activePreviewIdx: number | null;
  onPreviewUpTo: (idx: number) => void;
}

export const MongoStagePreviewBar: React.FC<MongoStagePreviewBarProps> = ({
  stages,
  running,
  activePreviewIdx,
  onPreviewUpTo
}) => {
  const enabledStages = stages.map((st, idx) => ({ ...st, idx })).filter((s) => s.enabled);
  if (enabledStages.length === 0) return null;

  return (
    <div
      style={{
        display: 'flex',
        alignItems: 'center',
        flexWrap: 'wrap',
        gap: 4,
        padding: '4px 8px',
        borderRadius: 6,
        border: '1px solid var(--qs-borderSubtle)',
        background: 'var(--qs-bgSubtle)'
      }}
    >
      <Typography.Text type="secondary" style={{ fontSize: 11.5, marginRight: 4 }}>
        <StepForwardOutlined /> 分步预览:
      </Typography.Text>
      {enabledStages.map((st, pos) => (
        <React.Fragment key={st.id}>
          {pos > 0 && <RightOutlined style={{ fontSize: 9, color: 'var(--qs-textMuted)' }} />}
          <Tooltip title={`仅运行至第 ${pos + 1} 阶段 (${st.op}) 并预览中间结果`}>
            <Button
              size="small"
              type={activePreviewIdx === st.idx ? 'primary' : 'default'}
              ghost={activePreviewIdx === st.idx}
              disabled={running}
              onClick={() => onPreviewUpTo(st.idx)}
              style={{ fontSize: 11, height: 22, paddingInline: 7 }}
            >
              {pos + 1}. {st.op}
            </Button>
          </Tooltip>
        </React.Fragment>
      ))}
    </div>
  );
};
