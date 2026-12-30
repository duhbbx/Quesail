import React, { useEffect, useState } from 'react';
import { Alert, Button, Input, Modal, Segmented, Select, Space, Tag } from 'antd';
import { ThunderboltOutlined } from '@ant-design/icons';
import { aiMcpApi, type AIInlineEditResponse } from '../../api/aiMcpClient';
import { sqlKernelApi, type ValidateAiResponse } from '../../api/sqlKernelApi';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { SqlDiffPreview } from './AiMessageRenderer';

interface InlineAiRewriteModalProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  database?: string;
  schema?: string;
  selectedSql: string;
  fullSql: string;
  onApplySql: (rewritten: string, replaceSelection: boolean) => void;
}

const ACTION_OPTIONS = [
  { value: 'rewrite', label: '自由改写' },
  { value: 'optimize', label: '性能优化' },
  { value: 'comment', label: '添加注释' },
  { value: 'fix', label: '诊断修复' },
  { value: 'convert', label: '方言转换' }
];

const DIALECT_OPTIONS = [
  { value: 'postgresql', label: 'PostgreSQL' },
  { value: 'mysql', label: 'MySQL' },
  { value: 'oracle', label: 'Oracle' },
  { value: 'dameng', label: '达梦 DM8' },
  { value: 'sqlserver', label: 'SQL Server' },
  { value: 'clickhouse', label: 'ClickHouse' },
  { value: 'sqlite', label: 'SQLite' }
];

export const InlineAiRewriteModal: React.FC<InlineAiRewriteModalProps> = ({
  open,
  onClose,
  asset,
  database,
  schema,
  selectedSql,
  fullSql,
  onApplySql
}) => {
  const hasSelection = selectedSql.trim().length > 0;
  const sourceSql = hasSelection ? selectedSql : fullSql;

  const [action, setAction] = useState<string>('rewrite');
  const [targetDialect, setTargetDialect] = useState<string>('postgresql');
  const [instruction, setInstruction] = useState('');
  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<AIInlineEditResponse | null>(null);
  const [guardResult, setGuardResult] = useState<ValidateAiResponse | null>(null);
  const [guardLoading, setGuardLoading] = useState(false);

  useEffect(() => {
    if (open) {
      setResult(null);
      setGuardResult(null);
      setInstruction('');
      setAction('rewrite');
    }
  }, [open]);

  const handleValidateGuard = async () => {
    if (!result?.rewrittenSql) return;
    setGuardLoading(true);
    try {
      const checked = await sqlKernelApi.validateAiSql({
        dialect: action === 'convert' ? targetDialect : (asset?.driverKey || 'postgresql'),
        sql: result.rewrittenSql
      });
      setGuardResult(checked);
    } catch {
      setGuardResult(null);
    } finally {
      setGuardLoading(false);
    }
  };

  const handleGenerate = async () => {
    if (!sourceSql.trim()) return;
    setLoading(true);
    try {
      const res = await aiMcpApi.inlineEdit({
        assetId: asset?.id,
        database,
        schema,
        selectedSql: hasSelection ? selectedSql : undefined,
        fullSql,
        action,
        targetDialect: action === 'convert' ? targetDialect : undefined,
        instruction: instruction.trim() || undefined
      });
      setResult(res);
    } catch (err) {
      showErrorModal({ key: 'ai-inline-edit', title: '内联 AI SQL 改写失败', error: err, asset });
    } finally {
      setLoading(false);
    }
  };

  return (
    <Modal
      title={
        <Space size={8}>
          <ThunderboltOutlined />
          <span>内联 AI SQL 改写</span>
          <Tag color={hasSelection ? 'blue' : 'default'} style={{ margin: 0 }}>
            {hasSelection ? '仅作用于选中片段' : '作用于当前全部 SQL'}
          </Tag>
        </Space>
      }
      open={open}
      width={720}
      onCancel={onClose}
      footer={
        <Space>
          <Button onClick={onClose}>取消</Button>
          <Button loading={loading} icon={<ThunderboltOutlined />} onClick={() => void handleGenerate()}>
            生成改写
          </Button>
          <Button
            loading={guardLoading}
            disabled={!result?.rewrittenSql}
            onClick={() => void handleValidateGuard()}
          >
            防幻觉校验
          </Button>
          <Button
            type="primary"
            disabled={!result?.rewrittenSql}
            onClick={() => {
              const finalSql = guardResult?.autoRepaired ? guardResult.repairedSql : result?.rewrittenSql;
              if (!finalSql) return;
              onApplySql(finalSql, hasSelection);
              onClose();
            }}
          >
            {guardResult?.autoRepaired ? '应用修复后 SQL' : '应用到编辑器'}
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={12}>
        <Space wrap size={8}>
          <Segmented
            size="small"
            value={action}
            onChange={(v) => setAction(String(v))}
            options={ACTION_OPTIONS}
          />
          {action === 'convert' && (
            <Select
              size="small"
              style={{ width: 150 }}
              value={targetDialect}
              onChange={setTargetDialect}
              options={DIALECT_OPTIONS}
            />
          )}
        </Space>

        <Input.TextArea
          rows={2}
          autoFocus
          placeholder="输入改写指令，例如：改为参数化过滤并仅返回近 30 天汇总（按 ⌘/Ctrl+Enter 快速生成）"
          value={instruction}
          onChange={(e) => setInstruction(e.target.value)}
          onKeyDown={(e) => {
            if ((e.metaKey || e.ctrlKey) && e.key === 'Enter') {
              e.preventDefault();
              void handleGenerate();
            }
          }}
        />

        {result && (
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Alert
              type="info"
              showIcon
              message={
                <Space wrap size={6}>
                  <span>{result.explanation || '已生成改写建议'}</span>
                  <Tag style={{ margin: 0 }}>{result.provider}</Tag>
                  {(result.context?.ragMatches ?? 0) > 0 && (
                    <Tag color="geekblue" style={{ margin: 0 }}>
                      RAG 命中 {result.context?.ragMatches} 条
                    </Tag>
                  )}
                </Space>
              }
            />
            {guardResult && (
              <Alert
                showIcon
                type={guardResult.valid ? 'success' : guardResult.autoRepaired ? 'info' : 'warning'}
                message={
                  guardResult.valid
                    ? '防幻觉校验通过：未发现未知表或列'
                    : guardResult.autoRepaired
                      ? `已自动修复 ${guardResult.issues?.length || 0} 处幻觉引用`
                      : `发现 ${guardResult.issues?.length || 0} 处未知表/列，请人工确认`
                }
              />
            )}
            <SqlDiffPreview
              originalSql={sourceSql}
              suggestedSql={guardResult?.autoRepaired ? guardResult.repairedSql : result.rewrittenSql}
            />
          </Space>
        )}
      </Space>
    </Modal>
  );
};
