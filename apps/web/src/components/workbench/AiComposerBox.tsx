import React, { useMemo, useRef, useState } from 'react';
import { Button, Divider, Dropdown, Popover, Select, Space, Tag, Tooltip, Typography } from 'antd';
import type { MenuProps } from 'antd';
import {
  ArrowUpOutlined,
  BugOutlined,
  CheckOutlined,
  DatabaseOutlined,
  EyeOutlined,
  FileTextOutlined,
  InfoCircleOutlined,
  PlusOutlined,
  SettingOutlined,
  StopOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import type { AIModelProfileItem } from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';

export type AiComposerOperation = 'ask/auto' | 'ask/explain' | 'ask/optimize' | 'ask/fix' | 'agent/auto';

export interface AiAttachedFile {
  name: string;
  content: string;
  size: number;
}

interface AiComposerBoxProps {
  asset: AssetItem | null;
  database?: string;
  schema?: string;
  prompt: string;
  onChangePrompt: (val: string) => void;
  loading: boolean;
  operation: AiComposerOperation;
  onChangeOperation: (op: AiComposerOperation) => void;
  availableTables: string[];
  pinnedTables: string[];
  onChangePinnedTables: (tables: string[]) => void;
  includeCurrentSql: boolean;
  onToggleIncludeCurrentSql: (v: boolean) => void;
  includeSchema: boolean;
  onToggleIncludeSchema: (v: boolean) => void;
  attachedFile: AiAttachedFile | null;
  onChangeAttachedFile: (file: AiAttachedFile | null) => void;
  currentSqlLength: number;
  estContextTokens: number;
  availableModels: AIModelProfileItem[];
  selectedModelId: string;
  onChangeModelId: (id: string) => void;
  providerName: string;
  canConfigure: boolean;
  onManageModels: () => void;
  onSend: () => void;
  onStop: () => void;
  onQuickAction: (mode: 'optimize' | 'explain' | 'fix_error') => void;
}

const MAX_ATTACH_BYTES = 32 * 1024;

const PROMPT_PRESETS: Array<{ key: string; label: string; text: string }> = [
  { key: 'preset-top', label: '按天统计 Top 10', text: '按天统计订单金额最高的客户 Top 10，并说明是否需要索引优化' },
  { key: 'preset-slow', label: '排查慢查询原因', text: '分析当前 SQL 可能存在的全表扫描或回表问题，并给出改写建议' },
  { key: 'preset-ddl', label: '设计规范表 DDL', text: '设计一张包含主键、审计时间与常用索引的业务明细表 DDL' }
];

const OPERATION_OPTIONS: Array<{ value: AiComposerOperation; label: string }> = [
  { value: 'ask/auto', label: 'Ask · 自动' },
  { value: 'ask/explain', label: 'Ask · 解释 SQL' },
  { value: 'ask/optimize', label: 'Ask · 优化 SQL' },
  { value: 'ask/fix', label: 'Ask · 修复报错' },
  { value: 'agent/auto', label: 'Agent · 自主探查' }
];

export const AiComposerBox: React.FC<AiComposerBoxProps> = ({
  asset,
  database,
  schema,
  prompt,
  onChangePrompt,
  loading,
  operation,
  onChangeOperation,
  availableTables,
  pinnedTables,
  onChangePinnedTables,
  includeCurrentSql,
  onToggleIncludeCurrentSql,
  includeSchema,
  onToggleIncludeSchema,
  attachedFile,
  onChangeAttachedFile,
  currentSqlLength,
  estContextTokens,
  availableModels,
  selectedModelId,
  onChangeModelId,
  providerName,
  canConfigure,
  onManageModels,
  onSend,
  onStop,
  onQuickAction
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const fileInputRef = useRef<HTMLInputElement | null>(null);
  const [editorHeight, setEditorHeight] = useState<number>(68);

  const canSend =
    Boolean(prompt.trim()) ||
    operation === 'ask/explain' ||
    operation === 'ask/optimize' ||
    operation === 'ask/fix';

  const handleGripMouseDown = (e: React.MouseEvent<HTMLDivElement>) => {
    if (e.button !== 0) return;
    e.preventDefault();
    const startY = e.clientY;
    const startH = editorHeight;
    document.body.classList.add('qs-ai-resizing');
    const onMove = (ev: MouseEvent) => {
      const next = Math.min(240, Math.max(52, Math.round(startH + startY - ev.clientY)));
      setEditorHeight(next);
    };
    const onUp = () => {
      window.removeEventListener('mousemove', onMove);
      window.removeEventListener('mouseup', onUp);
      document.body.classList.remove('qs-ai-resizing');
    };
    window.addEventListener('mousemove', onMove);
    window.addEventListener('mouseup', onUp);
  };

  const handlePickFile = async (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    const raw = await file.text();
    const content = raw.length > MAX_ATTACH_BYTES ? raw.slice(0, MAX_ATTACH_BYTES) : raw;
    onChangeAttachedFile({ name: file.name, content, size: content.length });
  };

  const templateMenuItems = useMemo<MenuProps['items']>(
    () => [
      { key: 'qa-opt', icon: <ThunderboltOutlined />, label: 'SQL 审查优化', onClick: () => onQuickAction('optimize') },
      { key: 'qa-exp', icon: <InfoCircleOutlined />, label: '解释当前 SQL', onClick: () => onQuickAction('explain') },
      { key: 'qa-fix', icon: <BugOutlined />, label: '诊断修复', onClick: () => onQuickAction('fix_error') },
      { type: 'divider' },
      ...PROMPT_PRESETS.map((p) => ({
        key: p.key,
        label: p.label,
        onClick: () => onChangePrompt(p.text)
      }))
    ],
    [onQuickAction, onChangePrompt]
  );

  const attachMenuItems = useMemo<MenuProps['items']>(() => {
    const items: MenuProps['items'] = [
      {
        key: 'ctx-sql',
        icon: includeCurrentSql ? <CheckOutlined style={{ color: c.accent }} /> : <span style={{ display: 'inline-block', width: 14 }} />,
        label: '附带当前编辑器 SQL',
        onClick: () => onToggleIncludeCurrentSql(!includeCurrentSql)
      },
      {
        key: 'ctx-schema',
        icon: includeSchema ? <CheckOutlined style={{ color: c.accent }} /> : <span style={{ display: 'inline-block', width: 14 }} />,
        label: '附带库表结构摘要',
        onClick: () => onToggleIncludeSchema(!includeSchema)
      },
      { type: 'divider' },
      {
        key: 'attach-file',
        icon: <FileTextOutlined />,
        label: '附加 SQL 或文本文件',
        onClick: () => fileInputRef.current?.click()
      }
    ];
    if (attachedFile) {
      items.push({
        key: 'remove-file',
        danger: true,
        label: '移除已附加文件',
        onClick: () => onChangeAttachedFile(null)
      });
    }
    return items;
  }, [includeCurrentSql, includeSchema, attachedFile, c.accent, onToggleIncludeCurrentSql, onToggleIncludeSchema, onChangeAttachedFile]);

  const contextScopeText = [database || asset?.dbName, schema].filter(Boolean).join(' · ');
  const activeOpLabel = OPERATION_OPTIONS.find((o) => o.value === operation)?.label || operation;

  const previewContent = (
    <div style={{ width: 270, fontSize: 12, display: 'flex', flexDirection: 'column', gap: 6 }}>
      <Typography.Text strong style={{ fontSize: 12.5 }}>发送上下文预览</Typography.Text>
      <div>连接：{asset ? `${asset.assetName} (${asset.driverKey})` : '未选连接'}</div>
      {contextScopeText && <div>范围：{contextScopeText}</div>}
      <div>模式：{activeOpLabel}</div>
      <div>模型：{providerName}</div>
      <div>当前 SQL：{includeCurrentSql ? `${currentSqlLength} 字符` : '未附带'}</div>
      <div>表结构摘要：{includeSchema ? `${availableTables.length} 张表` : '未附带'}</div>
      {pinnedTables.length > 0 && <div>指定引用：{pinnedTables.map((t) => `@${t}`).join(', ')}</div>}
      {attachedFile && <div>附加文件：{attachedFile.name} ({attachedFile.size} 字符)</div>}
      <Typography.Text type="secondary" style={{ fontSize: 11 }}>
        估算输入约 {estContextTokens} tokens
      </Typography.Text>
    </div>
  );

  const tablePopoverContent = (
    <div style={{ width: 260, display: 'flex', flexDirection: 'column', gap: 6 }}>
      <Typography.Text strong style={{ fontSize: 12 }}>引用表结构（可选）</Typography.Text>
      <Select
        mode="multiple"
        size="small"
        allowClear
        showSearch
        style={{ width: '100%' }}
        placeholder="搜索并选择表"
        value={pinnedTables}
        onChange={onChangePinnedTables}
        options={availableTables.map((t) => ({ value: t, label: `@${t}` }))}
      />
    </div>
  );

  return (
    <div className="qs-ai-composer-wrap">
      <input
        ref={fileInputRef}
        type="file"
        accept=".sql,.txt,.json,.md,.log"
        style={{ display: 'none' }}
        onChange={(e) => void handlePickFile(e)}
      />

      {/* Top Draggable Height Grip */}
      <Tooltip title="上下拖动调整输入框高度">
        <div className="qs-ai-composer-grip-bar" onMouseDown={handleGripMouseDown}>
          <span className="qs-ai-composer-grip" />
        </div>
      </Tooltip>

      {/* Rounded Unified Composer Card */}
      <div className="qs-ai-composer">
        {/* Row 1: Bound scope, @tables, templates & token estimate */}
        <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 6, minWidth: 0 }}>
          <div style={{ display: 'flex', alignItems: 'center', gap: 2, minWidth: 0, overflow: 'hidden' }}>
            <Tooltip title={asset ? `${asset.assetName} (${asset.driverKey})${contextScopeText ? ` · ${contextScopeText}` : ''}` : '未选择连接'}>
              <span
                className="qs-ai-context-btn"
                style={{ maxWidth: 140, flexShrink: 1, minWidth: 0, overflow: 'hidden', textOverflow: 'ellipsis', cursor: 'default' }}
              >
                {asset ? <DbDriverIcon driverKey={asset.driverKey} assetKind={asset.assetKind} size={13} /> : <DatabaseOutlined style={{ fontSize: 12 }} />}
                <span style={{ overflow: 'hidden', textOverflow: 'ellipsis' }}>
                  {asset ? asset.assetName : '未选连接'}
                </span>
                {schema && (
                  <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                    · {schema}
                  </Typography.Text>
                )}
              </span>
            </Tooltip>

            {availableTables.length > 0 && (
              <Popover trigger="click" placement="topLeft" content={tablePopoverContent}>
                <button type="button" className="qs-ai-context-btn" title="引用指定表结构">
                  <span>@表{pinnedTables.length > 0 ? ` (${pinnedTables.length})` : ''}</span>
                </button>
              </Popover>
            )}

            <Dropdown menu={{ items: templateMenuItems }} trigger={['click']} placement="topLeft">
              <button type="button" className="qs-ai-context-btn" title="快捷操作与 Prompt 模板">
                <FileTextOutlined style={{ fontSize: 12 }} />
                <span>模板</span>
              </button>
            </Dropdown>
          </div>

          <Typography.Text type="secondary" style={{ fontSize: 11, flexShrink: 0, whiteSpace: 'nowrap' }}>
            约 {estContextTokens} tokens
          </Typography.Text>
        </div>

        {/* Optional active attachment / @table chips */}
        {(pinnedTables.length > 0 || attachedFile) && (
          <div style={{ display: 'flex', flexWrap: 'wrap', gap: 4, padding: '1px 2px' }}>
            {pinnedTables.map((tbl) => (
              <Tag
                key={tbl}
                closable
                style={{ margin: 0, fontSize: 11, lineHeight: '18px' }}
                onClose={() => onChangePinnedTables(pinnedTables.filter((t) => t !== tbl))}
              >
                @{tbl}
              </Tag>
            ))}
            {attachedFile && (
              <Tag
                color="blue"
                closable
                icon={<FileTextOutlined />}
                style={{ margin: 0, fontSize: 11, lineHeight: '18px' }}
                onClose={() => onChangeAttachedFile(null)}
              >
                {attachedFile.name}
              </Tag>
            )}
          </div>
        )}

        {/* Row 2: Borderless Textarea */}
        <textarea
          className="qs-ai-composer-textarea"
          style={{ height: editorHeight }}
          placeholder="描述需求（⌘/Ctrl + Enter 发送）"
          value={prompt}
          onChange={(e) => onChangePrompt(e.target.value)}
          onKeyDown={(e) => {
            if ((e.metaKey || e.ctrlKey) && e.key === 'Enter') {
              e.preventDefault();
              if (!loading && canSend) onSend();
            }
          }}
        />

        {/* Row 3: Bottom Command Row (+, Operation, Model, Preview, Circular Send/Stop) */}
        <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 4 }}>
          <Space size={2} style={{ minWidth: 0 }}>
            <Dropdown menu={{ items: attachMenuItems }} trigger={['click']} placement="topLeft">
              <button type="button" className="qs-ai-icon-btn" title="添加上下文与附件">
                <PlusOutlined style={{ fontSize: 13 }} />
              </button>
            </Dropdown>
            <Select<AiComposerOperation>
              size="small"
              variant="borderless"
              popupMatchSelectWidth={false}
              style={{ minWidth: 96, maxWidth: 130 }}
              value={operation}
              onChange={onChangeOperation}
              options={OPERATION_OPTIONS}
            />
          </Space>

          <Space size={4} style={{ flexShrink: 0 }}>
            {availableModels.length > 0 ? (
              <Select
                size="small"
                variant="borderless"
                showSearch
                popupMatchSelectWidth={false}
                style={{ maxWidth: 132 }}
                value={selectedModelId || undefined}
                onChange={onChangeModelId}
                filterOption={(input, option) =>
                  String(option?.label || '').toLowerCase().includes(input.trim().toLowerCase())
                }
                options={availableModels.map((m) => ({
                  value: m.id,
                  label: `${m.name}${m.isDefault ? ' · 默认' : ''}`
                }))}
                popupRender={(menu) => (
                  <>
                    {menu}
                    {canConfigure && (
                      <>
                        <Divider style={{ margin: '4px 0' }} />
                        <div style={{ padding: '0 4px 4px' }}>
                          <Button type="text" size="small" block icon={<SettingOutlined />} onClick={onManageModels} style={{ textAlign: 'left' }}>
                            管理模型
                          </Button>
                        </div>
                      </>
                    )}
                  </>
                )}
              />
            ) : (
              <Typography.Text type="secondary" style={{ fontSize: 11.5, paddingInline: 4 }}>
                内置引擎
              </Typography.Text>
            )}

            <Popover trigger="click" placement="topRight" content={previewContent}>
              <button type="button" className="qs-ai-icon-btn" title="预览发送上下文">
                <EyeOutlined style={{ fontSize: 13 }} />
              </button>
            </Popover>

            {loading ? (
              <Tooltip title="停止生成">
                <Button
                  className="qs-ai-send-btn"
                  type="primary"
                  danger
                  shape="circle"
                  size="small"
                  icon={<StopOutlined style={{ fontSize: 12 }} />}
                  onClick={onStop}
                />
              </Tooltip>
            ) : (
              <Tooltip title="发送（⌘/Ctrl + Enter）">
                <Button
                  className="qs-ai-send-btn"
                  type="primary"
                  shape="circle"
                  size="small"
                  disabled={!canSend}
                  icon={<ArrowUpOutlined style={{ fontSize: 13 }} />}
                  onClick={onSend}
                />
              </Tooltip>
            )}
          </Space>
        </div>
      </div>
    </div>
  );
};
