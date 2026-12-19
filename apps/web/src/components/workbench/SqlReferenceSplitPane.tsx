import React, { useMemo } from 'react';
import { Button, Select, Space, Tag, Typography, message } from 'antd';
import { CloseOutlined, CopyOutlined, SwapOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { CodeMirrorEditor } from '../CodeMirrorEditor';

interface SqlReferenceSplitPaneProps {
  leftSql: string;
  referenceSql: string;
  onChangeReferenceSql: (val: string) => void;
  onSwapToLeft: (refSql: string) => void;
  onClose: () => void;
  presetSources?: Array<{ key: string; label: string; sql: string }>;
  dialect?: string;
}

export const SqlReferenceSplitPane: React.FC<SqlReferenceSplitPaneProps> = ({
  leftSql,
  referenceSql,
  onChangeReferenceSql,
  onSwapToLeft,
  onClose,
  presetSources = [],
  dialect
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const diffCount = useMemo(() => {
    const leftLines = leftSql.split('\n');
    const rightLines = referenceSql.split('\n');
    const maxLen = Math.max(leftLines.length, rightLines.length);
    let diffs = 0;
    for (let i = 0; i < maxLen; i++) {
      if ((leftLines[i] ?? '').trimEnd() !== (rightLines[i] ?? '').trimEnd()) {
        diffs++;
      }
    }
    return diffs;
  }, [leftSql, referenceSql]);

  return (
    <div
      style={{
        display: 'flex',
        flexDirection: 'column',
        height: '100%',
        minWidth: 260,
        borderLeft: `1px solid ${c.borderSubtle}`,
        background: c.bgSurface
      }}
    >
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 6,
          padding: '4px 8px',
          borderBottom: `1px solid ${c.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space size={6} wrap>
          <Typography.Text strong style={{ fontSize: 12 }}>分屏对照</Typography.Text>
          <Tag color={diffCount === 0 ? 'green' : 'orange'} style={{ margin: 0 }}>
            {diffCount === 0 ? '完全一致' : `差异 ${diffCount} 行`}
          </Tag>
          {presetSources.length > 0 && (
            <Select
              size="small"
              style={{ width: 150 }}
              placeholder="载入对照来源"
              onChange={(k: string) => {
                const found = presetSources.find((s) => s.key === k);
                if (found) onChangeReferenceSql(found.sql);
              }}
              options={presetSources.map((s) => ({ value: s.key, label: s.label }))}
            />
          )}
        </Space>
        <Space size={2}>
          <Button
            size="small"
            type="text"
            icon={<SwapOutlined />}
            title="交换到左侧主编辑器"
            onClick={() => onSwapToLeft(referenceSql)}
          />
          <Button
            size="small"
            type="text"
            icon={<CopyOutlined />}
            title="复制对照 SQL"
            onClick={() => {
              void navigator.clipboard?.writeText(referenceSql);
              message.success('已复制对照 SQL');
            }}
          />
          <Button size="small" type="text" icon={<CloseOutlined />} onClick={onClose} />
        </Space>
      </div>
      <div style={{ flex: 1, minHeight: 0, overflow: 'hidden' }}>
        <CodeMirrorEditor
          value={referenceSql}
          onChange={onChangeReferenceSql}
          language="sql"
          dialect={dialect}
        />
      </div>
    </div>
  );
};
