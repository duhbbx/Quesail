import React, { useEffect, useState } from 'react';
import { Alert, Button, Descriptions, Modal, Space, Tag, Typography } from 'antd';
import { RobotOutlined, RocketOutlined } from '@ant-design/icons';
import { aiMcpApi } from '../../api/aiMcpClient';
import type { AssetItem, SlowSqlEntry } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { AiMessageRenderer } from '../workbench/AiMessageRenderer';

interface SlowSqlAiModalProps {
  slow: SlowSqlEntry | null;
  asset: AssetItem | null;
  onClose: () => void;
  onOpenTicket: (sql: string, title: string) => void;
}

export const SlowSqlAiModal: React.FC<SlowSqlAiModalProps> = ({
  slow,
  asset,
  onClose,
  onOpenTicket
}) => {
  const [aiLoading, setAiLoading] = useState(false);
  const [aiReply, setAiReply] = useState('');
  const [aiSuggestedSql, setAiSuggestedSql] = useState('');
  const [aiProvider, setAiProvider] = useState('');

  useEffect(() => {
    setAiReply('');
    setAiSuggestedSql('');
    setAiProvider('');
  }, [slow?.sqlDigest]);

  const handleDeepDiagnose = async () => {
    if (!slow) return;
    setAiLoading(true);
    try {
      const res = await aiMcpApi.chat({
        assetId: asset?.id,
        database: asset?.dbName,
        mode: 'optimize',
        currentSql: slow.sampleSql,
        prompt: `该慢 SQL 平均耗时 ${slow.avgTimeMs} ms、执行 ${slow.execCount} 次、扫描 ${slow.rowsExamined} 行。请结合真实 EXPLAIN 执行计划与表结构分析性能瓶颈，给出最优改写 SQL 或建索引 DDL。`,
        autoFetchContext: true
      });
      setAiReply(res.reply || '');
      setAiSuggestedSql(res.suggestedSql || '');
      setAiProvider(res.provider || '');
    } catch (err) {
      showErrorModal({ key: 'slow-sql-ai-diag', title: '深度 AI 慢 SQL 诊断失败', error: err, asset });
    } finally {
      setAiLoading(false);
    }
  };

  const actionableSql = aiSuggestedSql || slow?.suggestedIndexSql || '';

  return (
    <Modal
      title="AI 慢 SQL 深度诊断与索引治理"
      open={Boolean(slow)}
      width={760}
      onCancel={onClose}
      footer={[
        <Button key="close" onClick={onClose}>
          关闭
        </Button>,
        actionableSql && (
          <Button
            key="ticket"
            type="primary"
            icon={<RocketOutlined />}
            onClick={() => {
              onClose();
              onOpenTicket(actionableSql, 'AI 慢 SQL 治理优化工单');
            }}
          >
            转变更 / 建索引工单
          </Button>
        )
      ].filter(Boolean)}
    >
      {slow && (
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Descriptions bordered size="small" column={3}>
            <Descriptions.Item label="执行次数">{slow.execCount}</Descriptions.Item>
            <Descriptions.Item label="平均耗时">{slow.avgTimeMs} ms</Descriptions.Item>
            <Descriptions.Item label="扫描行数">{slow.rowsExamined}</Descriptions.Item>
          </Descriptions>
          <div>
            <Typography.Text strong>慢 SQL 样本</Typography.Text>
            <div style={{ height: 100, marginTop: 6 }}>
              <CodeMirrorEditor value={slow.sampleSql} language="sql" dialect={asset?.driverKey} readOnly />
            </div>
          </div>
          <Alert
            type="info"
            showIcon
            message="启发式索引建议"
            description={slow.aiSuggestion || '建议为 WHERE 过滤列与 ORDER BY 排序列建立联合索引，避免大表全表扫描与 Filesort。'}
          />
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
            <Typography.Text strong>结合真实 EXPLAIN 的深度 AI 分析</Typography.Text>
            <Button
              size="small"
              type="primary"
              ghost
              icon={<RobotOutlined />}
              loading={aiLoading}
              onClick={() => void handleDeepDiagnose()}
            >
              {aiReply ? '重新执行深度分析' : '执行 AI 深度诊断'}
            </Button>
          </div>
          {aiReply && (
            <div style={{ padding: '10px 12px', borderRadius: 8, border: '1px solid var(--qs-borderSubtle)', background: 'var(--qs-bgSubtle)' }}>
              {aiProvider && (
                <Tag color="blue" style={{ marginBottom: 6 }}>
                  {aiProvider}
                </Tag>
              )}
              <AiMessageRenderer text={aiReply} />
            </div>
          )}
          <div>
            <Typography.Text strong>推荐优化 / 建索引 DDL</Typography.Text>
            <div style={{ height: 105, marginTop: 6 }}>
              <CodeMirrorEditor
                value={actionableSql || '-- 暂未生成推荐 DDL，可点击上方「执行 AI 深度诊断」获取改写或索引方案'}
                language="sql"
                dialect={asset?.driverKey}
                readOnly
              />
            </div>
          </div>
        </Space>
      )}
    </Modal>
  );
};
