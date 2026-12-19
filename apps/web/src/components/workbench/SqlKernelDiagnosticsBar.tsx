import React from 'react';
import { Button, Space, Tag, Typography } from 'antd';
import { CloseOutlined, ThunderboltOutlined } from '@ant-design/icons';
import { applyUtf8TextEdits, type SqlKernelDiagnostic, type SqlKernelLintResponse } from '../../api/sqlKernelClient';

interface SqlKernelDiagnosticsBarProps {
  result: SqlKernelLintResponse | null;
  onApplyQuickFix: (nextSql: string, title: string) => void;
  getCurrentSql: () => string;
  onClose: () => void;
}

export const SqlKernelDiagnosticsBar: React.FC<SqlKernelDiagnosticsBarProps> = ({
  result,
  onApplyQuickFix,
  getCurrentSql,
  onClose
}) => {
  if (!result) return null;

  return (
    <div
      style={{
        padding: '6px 12px',
        borderTop: '1px solid var(--qs-border)',
        borderBottom: '1px solid var(--qs-border)',
        background: 'var(--qs-surface-alt)',
        maxHeight: 140,
        overflowY: 'auto'
      }}
    >
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 4 }}>
        <Space size={6} wrap>
          <Tag color={result.engine === 'quesail_sql_c' ? 'green' : 'blue'}>
            {result.engine === 'quesail_sql_c' ? 'C++ 内核检查' : '规范检查'}
          </Tag>
          <Typography.Text style={{ fontSize: 12 }}>
            错误 {result.errorCount} · 告警 {result.warningCount}
          </Typography.Text>
          {result.diagnostics.length === 0 && (
            <Typography.Text type="success" style={{ fontSize: 12 }}>未发现语法或规范问题</Typography.Text>
          )}
        </Space>
        <Button size="small" type="text" icon={<CloseOutlined />} onClick={onClose} />
      </div>
      {result.diagnostics.slice(0, 8).map((d: SqlKernelDiagnostic, idx) => (
        <div
          key={`${d.ruleId}-${d.line}-${idx}`}
          style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 8, padding: '2px 0' }}
        >
          <Space size={6} style={{ minWidth: 0, flex: 1 }}>
            <Tag color={d.severity === 'error' ? 'red' : d.severity === 'warning' ? 'orange' : 'default'}>
              L{d.line}:{d.column}
            </Tag>
            <Typography.Text ellipsis style={{ fontSize: 12 }} title={d.message}>
              {d.message}
            </Typography.Text>
          </Space>
          {d.quickFixes && d.quickFixes.length > 0 && (
            <Button
              size="small"
              type="link"
              icon={<ThunderboltOutlined />}
              onClick={() => {
                const fix = d.quickFixes![0];
                const next = applyUtf8TextEdits(getCurrentSql(), fix.edits);
                onApplyQuickFix(next, fix.title);
              }}
            >
              {d.quickFixes[0].title || '应用修复'}
            </Button>
          )}
        </div>
      ))}
    </div>
  );
};
