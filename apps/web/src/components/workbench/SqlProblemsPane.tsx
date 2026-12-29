import React, { useMemo, useState } from 'react';
import { Button, Segmented, Space, Table, Tag, message } from 'antd';
import { CopyOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { SqlDiagnosticItem } from '../../types/api';
import type { SqlQuickFix } from '../../types/webSyncTypes';
import { SqlQuickFixActions } from './QueryTabExtraPanels';

interface SqlProblemsPaneProps {
  diagnostics: Array<SqlDiagnosticItem & { quickFixes?: SqlQuickFix[] }>;
  onJumpToLine: (line: number) => void;
  onApplyQuickFix?: (fix: SqlQuickFix) => void;
}

function formatDiagnosticLine(d: SqlDiagnosticItem): string {
  const codePart = d.code ? ` [${d.code}]` : '';
  return `L${d.line} [${d.severity.toUpperCase()}]${codePart} ${d.message}`;
}

export const SqlProblemsPane: React.FC<SqlProblemsPaneProps> = ({ diagnostics, onJumpToLine, onApplyQuickFix }) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const [filter, setFilter] = useState<'all' | 'error' | 'warning'>('all');
  const [selectedKeys, setSelectedKeys] = useState<React.Key[]>([]);

  const indexed = useMemo(
    () => diagnostics.map((d, idx) => ({ ...d, _rowKey: `${d.line}-${d.code || idx}-${idx}` })),
    [diagnostics]
  );

  const filtered = useMemo(
    () => (filter === 'all' ? indexed : indexed.filter((d) => d.severity === filter)),
    [indexed, filter]
  );

  const errorCount = useMemo(() => diagnostics.filter((d) => d.severity === 'error').length, [diagnostics]);
  const warnCount = useMemo(() => diagnostics.filter((d) => d.severity === 'warning').length, [diagnostics]);

  const copyItems = async (items: SqlDiagnosticItem[], label: string) => {
    if (items.length === 0) return;
    const text = items.map(formatDiagnosticLine).join('\n');
    try {
      await navigator.clipboard?.writeText(text);
      message.success(`已复制 ${items.length} 条${label}`);
    } catch {
      message.warning('剪贴板不可用，请手动复制');
    }
  };

  const selectedItems = useMemo(
    () => indexed.filter((item) => selectedKeys.includes(item._rowKey)),
    [indexed, selectedKeys]
  );

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          padding: '4px 8px',
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          background: themeSpec.colors.bgPanelHeader,
          flexShrink: 0,
          gap: 8,
          flexWrap: 'wrap'
        }}
      >
        <Segmented
          size="small"
          value={filter}
          onChange={(v) => setFilter(v as 'all' | 'error' | 'warning')}
          options={[
            { value: 'all', label: `全部 (${diagnostics.length})` },
            { value: 'error', label: `错误 (${errorCount})` },
            { value: 'warning', label: `告警 (${warnCount})` }
          ]}
        />
        <Space size={6}>
          <Button
            size="small"
            icon={<CopyOutlined />}
            disabled={selectedItems.length === 0}
            onClick={() => void copyItems(selectedItems, '选中诊断')}
          >
            {`${t('problems.copySelected')}${selectedItems.length > 0 ? ` (${selectedItems.length})` : ''}`}
          </Button>
          <Button
            size="small"
            icon={<CopyOutlined />}
            disabled={filtered.length === 0}
            onClick={() => void copyItems(filtered, '诊断')}
          >
            {t('problems.copyAll')}
          </Button>
        </Space>
      </div>
      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
        <Table
          size="small"
          pagination={false}
          rowKey="_rowKey"
          dataSource={filtered}
          locale={{ emptyText: 'C++ SQL 诊断无错误或告警' }}
          rowSelection={{
            selectedRowKeys: selectedKeys,
            onChange: setSelectedKeys
          }}
          onRow={(record) => ({
            style: { cursor: 'pointer' },
            onClick: () => onJumpToLine(record.line)
          })}
          columns={[
            {
              title: '级别',
              dataIndex: 'severity',
              width: 90,
              render: (s: SqlDiagnosticItem['severity']) => (
                <Tag color={s === 'error' ? 'error' : s === 'warning' ? 'warning' : 'processing'}>
                  {s.toUpperCase()}
                </Tag>
              )
            },
            { title: '行号', dataIndex: 'line', width: 70, render: (l: number) => <span className="qs-mono">L{l}</span> },
            { title: '规则码', dataIndex: 'code', width: 170, render: (c?: string) => <span className="qs-mono">{c || '-'}</span> },
            { title: '说明 (点击跳转)', dataIndex: 'message' },
            ...(onApplyQuickFix
              ? [{
                  title: 'Quick Fix',
                  key: 'quickFixes',
                  width: 210,
                  render: (_: unknown, record: SqlDiagnosticItem & { quickFixes?: SqlQuickFix[] }) => (
                    <SqlQuickFixActions fixes={record.quickFixes} onApply={onApplyQuickFix} />
                  )
                }]
              : [])
          ]}
        />
      </div>
    </div>
  );
};
