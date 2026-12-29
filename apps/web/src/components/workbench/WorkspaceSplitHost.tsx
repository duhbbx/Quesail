import React from 'react';
import { Button, Select, Space, Tooltip } from 'antd';
import { CloseOutlined, ColumnHeightOutlined, ColumnWidthOutlined, SwapOutlined } from '@ant-design/icons';
import { SplitPane } from './SplitPane';

export type WorkspaceSplitMode = 'none' | 'horizontal' | 'vertical';

interface WorkspaceSplitToolbarProps {
  mode: WorkspaceSplitMode;
  secondaryKey: string;
  tabs: Array<{ key: string; title: string }>;
  onChangeMode: (mode: WorkspaceSplitMode) => void;
  onChangeSecondaryKey: (key: string) => void;
  onSwap: () => void;
}

export const WorkspaceSplitToolbar: React.FC<WorkspaceSplitToolbarProps> = ({
  mode,
  secondaryKey,
  tabs,
  onChangeMode,
  onChangeSecondaryKey,
  onSwap
}) => (
  <Space size={4}>
    <Tooltip title="左右分屏">
      <Button
        size="small"
        type={mode === 'horizontal' ? 'primary' : 'text'}
        icon={<ColumnWidthOutlined />}
        onClick={() => onChangeMode(mode === 'horizontal' ? 'none' : 'horizontal')}
      />
    </Tooltip>
    <Tooltip title="上下分屏">
      <Button
        size="small"
        type={mode === 'vertical' ? 'primary' : 'text'}
        icon={<ColumnHeightOutlined />}
        onClick={() => onChangeMode(mode === 'vertical' ? 'none' : 'vertical')}
      />
    </Tooltip>
    {mode !== 'none' && (
      <>
        <Select
          size="small"
          style={{ width: 150 }}
          value={secondaryKey || undefined}
          placeholder="选择副窗标签"
          onChange={onChangeSecondaryKey}
          options={tabs.map((tb) => ({ value: tb.key, label: tb.title }))}
        />
        <Tooltip title="交换主副窗格">
          <Button size="small" type="text" icon={<SwapOutlined />} onClick={onSwap} />
        </Tooltip>
        <Tooltip title="关闭分屏">
          <Button size="small" type="text" icon={<CloseOutlined />} onClick={() => onChangeMode('none')} />
        </Tooltip>
      </>
    )}
  </Space>
);

export const WorkspaceSplitHost: React.FC<{
  mode: WorkspaceSplitMode;
  primary: React.ReactNode;
  secondary: React.ReactNode | null;
}> = ({ mode, primary, secondary }) => {
  if (mode === 'none' || !secondary) return <>{primary}</>;
  return (
    <SplitPane
      direction={mode}
      storageKey={`quesail_ws_split_${mode}_v1`}
      defaultRatio={0.5}
      minFirstPx={280}
      minSecondPx={280}
      first={<div style={{ height: '100%', width: '100%', minWidth: 0, minHeight: 0 }}>{primary}</div>}
      second={
        <div
          style={{
            height: '100%',
            width: '100%',
            minWidth: 0,
            minHeight: 0,
            borderLeft: mode === 'horizontal' ? '1px solid var(--qs-borderSubtle)' : undefined,
            borderTop: mode === 'vertical' ? '1px solid var(--qs-borderSubtle)' : undefined
          }}
        >
          {secondary}
        </div>
      }
    />
  );
};
