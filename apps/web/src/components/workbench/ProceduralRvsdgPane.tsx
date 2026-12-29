import React, { useState } from 'react';
import { Alert, Button, Select, Space, Tag, Typography, message } from 'antd';
import { CodeOutlined, SwapOutlined } from '@ant-design/icons';
import { webSyncApi } from '../../api/webSyncClient';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';

const DIALECT_OPTIONS = [
  { value: 'oracle', label: 'Oracle PL/SQL' },
  { value: 'postgresql', label: 'PostgreSQL PL/pgSQL' },
  { value: 'mysql', label: 'MySQL Stored Program' },
  { value: 'sqlserver', label: 'SQL Server T-SQL' },
  { value: 'db2', label: 'IBM Db2 SQL PL' }
];

const DEFAULT_SAMPLE = `CREATE OR REPLACE PROCEDURE update_bonus(p_emp_id IN NUMBER) AS
  v_cnt NUMBER := 0;
BEGIN
  SELECT COUNT(*) INTO v_cnt FROM bonus_log WHERE emp_id = p_emp_id;
  IF v_cnt = 0 THEN
    DBMS_OUTPUT.PUT_LINE('No bonus record');
  END IF;
END;`;

export const ProceduralRvsdgPane: React.FC<{
  onOpenInQuery: (sql: string, title: string) => void;
}> = ({ onOpenInQuery }) => {
  const [sourceDialect, setSourceDialect] = useState('oracle');
  const [targetDialect, setTargetDialect] = useState('postgresql');
  const [sourceSql, setSourceSql] = useState(DEFAULT_SAMPLE);
  const [targetSql, setTargetSql] = useState('');
  const [warnings, setWarnings] = useState<string[]>([]);
  const [diagnostics, setDiagnostics] = useState<string[]>([]);
  const [converting, setConverting] = useState(false);

  const handleConvert = async () => {
    if (!sourceSql.trim()) {
      message.warning('请输入源过程脚本');
      return;
    }
    setConverting(true);
    try {
      const res = await webSyncApi.convertProcedural({
        sourceDialect,
        targetDialect,
        sql: sourceSql
      });
      setTargetSql(res.convertedSql || '');
      setWarnings(res.warnings || []);
      setDiagnostics(res.diagnostics || []);
      if (res.ok) message.success(`已完成 ${sourceDialect} → ${targetDialect} RVSDG 转换`);
      else message.error(res.error || '过程脚本转换未完全成功');
    } catch (err) {
      message.error(err instanceof Error ? err.message : 'RVSDG 转换失败');
    } finally {
      setConverting(false);
    }
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', padding: 10, gap: 10 }}>
      <Space wrap>
        <span>源方言:</span>
        <Select size="small" style={{ width: 190 }} value={sourceDialect} onChange={setSourceDialect} options={DIALECT_OPTIONS} />
        <SwapOutlined />
        <span>目标方言:</span>
        <Select size="small" style={{ width: 190 }} value={targetDialect} onChange={setTargetDialect} options={DIALECT_OPTIONS} />
        <Button size="small" type="primary" loading={converting} onClick={() => void handleConvert()}>
          执行 RVSDG 转换
        </Button>
        <Button
          size="small"
          icon={<CodeOutlined />}
          disabled={!targetSql.trim()}
          onClick={() => onOpenInQuery(targetSql, `RVSDG (${sourceDialect}→${targetDialect})`)}
        >
          在查询中打开
        </Button>
        <Tag color="geekblue">5 方言过程 IR</Tag>
      </Space>

      {(warnings.length > 0 || diagnostics.length > 0) && (
        <Space direction="vertical" style={{ width: '100%' }} size={4}>
          {warnings.map((w, i) => <Alert key={`w-${i}`} type="warning" showIcon message={w} />)}
          {diagnostics.map((d, i) => <Alert key={`d-${i}`} type="info" showIcon message={d} />)}
        </Space>
      )}

      <div style={{ flex: 1, minHeight: 0 }}>
        <SplitPane
          direction="horizontal"
          storageKey="quesail_rvsdg_split_v1"
          defaultRatio={0.5}
          first={
            <div style={{ display: 'flex', flexDirection: 'column', height: '100%', gap: 4 }}>
              <Typography.Text strong style={{ fontSize: 12 }}>源过程脚本 ({sourceDialect})</Typography.Text>
              <div style={{ flex: 1, minHeight: 0 }}>
                <CodeMirrorEditor value={sourceSql} onChange={setSourceSql} language="sql" dialect={sourceDialect} />
              </div>
            </div>
          }
          second={
            <div style={{ display: 'flex', flexDirection: 'column', height: '100%', gap: 4 }}>
              <Typography.Text strong style={{ fontSize: 12 }}>转换结果 ({targetDialect})</Typography.Text>
              <div style={{ flex: 1, minHeight: 0 }}>
                <CodeMirrorEditor value={targetSql} language="sql" dialect={targetDialect} readOnly />
              </div>
            </div>
          }
        />
      </div>
    </div>
  );
};
