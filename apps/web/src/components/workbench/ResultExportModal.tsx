import React, { useEffect, useState } from 'react';
import { Form, Input, Modal, Select, Space, Switch, Typography, message } from 'antd';
import { DownloadOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { QueryResultResponse } from '../../types/api';
import {
  type AdvancedExportFormat,
  type XlsxHeaderMode,
  inferTargetTableFromSql,
  requestAdvancedExport,
  triggerExportDownloadOrCopy
} from './queryExportHelper';

interface ResultExportModalProps {
  open: boolean;
  initialFormat?: AdvancedExportFormat;
  assetId: string;
  database?: string;
  schema?: string;
  sql: string;
  resultSet: QueryResultResponse | null;
  onClose: () => void;
  onError: (err: unknown) => void;
}

const FORMAT_OPTIONS: Array<{ value: AdvancedExportFormat; label: string }> = [
  { value: 'xlsx', label: 'Excel 工作簿 (.xlsx)' },
  { value: 'csv', label: 'CSV 逗号分隔 (.csv)' },
  { value: 'json', label: 'JSON 数组 (.json)' },
  { value: 'sql', label: 'SQL INSERT 脚本 (.sql)' },
  { value: 'markdown', label: 'Markdown 表格 (.md)' },
  { value: 'html', label: 'HTML 网页表格 (.html)' },
  { value: 'ndjson', label: 'NDJSON 按行 JSON (.ndjson)' }
];

export const ResultExportModal: React.FC<ResultExportModalProps> = ({
  open,
  initialFormat = 'xlsx',
  assetId,
  database,
  schema,
  sql,
  resultSet,
  onClose,
  onError
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const [format, setFormat] = useState<AdvancedExportFormat>(initialFormat);
  const [tableName, setTableName] = useState('exported_table');
  const [targetSchema, setTargetSchema] = useState(schema || '');
  const [sheetName, setSheetName] = useState('Sheet1');
  const [xlsxHeaderMode, setXlsxHeaderMode] = useState<XlsxHeaderMode>('name_only');
  const [comments, setComments] = useState<string[]>([]);
  const [csvNullText, setCsvNullText] = useState('');
  const [minimalQuoting, setMinimalQuoting] = useState(false);
  const [escapeFormulas, setEscapeFormulas] = useState(true);
  const [exporting, setExporting] = useState(false);

  useEffect(() => {
    if (!open || !resultSet) return;
    setFormat(initialFormat);
    const inferred = inferTargetTableFromSql(sql, schema || '');
    setTargetSchema(inferred.schema);
    setTableName(inferred.tableName);
    setSheetName(inferred.tableName || 'Sheet1');
    setComments(resultSet.columns.map(() => ''));
  }, [open, initialFormat, sql, schema, resultSet]);

  const handleConfirm = async () => {
    if (!resultSet || resultSet.columns.length === 0) return;
    setExporting(true);
    try {
      const hasAnyComment = comments.some((v) => v.trim().length > 0);
      const res = await requestAdvancedExport(assetId, {
        database,
        schema: targetSchema.trim(),
        tableName: tableName.trim() || 'exported_table',
        sheetName: sheetName.trim() || tableName.trim() || 'Sheet1',
        format,
        columns: resultSet.columns,
        columnTypes: resultSet.columnTypes,
        rows: resultSet.rows,
        options: {
          minimalIdentifierQuoting: minimalQuoting,
          escapeSpreadsheetFormulas: escapeFormulas,
          csvNullText: format === 'csv' ? csvNullText : undefined,
          xlsxHeaderMode: format === 'xlsx' ? xlsxHeaderMode : undefined,
          columnComments: format === 'xlsx' && hasAnyComment ? comments : undefined
        }
      });
      await triggerExportDownloadOrCopy(format, res, sheetName.trim() || 'quesail-export', false);
      message.success(`已导出 ${resultSet.rows.length} 行 (${format.toUpperCase()})`);
      onClose();
    } catch (err) {
      onError(err);
    } finally {
      setExporting(false);
    }
  };

  return (
    <Modal
      open={open}
      title={
        <Space>
          <DownloadOutlined />
          <span>{t('export.modalTitle')}</span>
        </Space>
      }
      width={620}
      okText={t('export.confirmBtn')}
      confirmLoading={exporting}
      onCancel={onClose}
      onOk={() => void handleConfirm()}
    >
      <Form layout="vertical" size="small">
        <Form.Item label={t('export.formatLabel')}>
          <Select value={format} onChange={(v) => setFormat(v)} options={FORMAT_OPTIONS} />
        </Form.Item>

        {format === 'xlsx' && (
          <>
            <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
              <Form.Item label={t('export.sheetName')}>
                <Input
                  value={sheetName}
                  maxLength={31}
                  placeholder="Sheet1"
                  onChange={(e) => setSheetName(e.target.value)}
                />
              </Form.Item>
              <Form.Item label={t('export.headerMode')}>
                <Select
                  value={xlsxHeaderMode}
                  onChange={(v) => setXlsxHeaderMode(v)}
                  options={[
                    { value: 'name_only', label: '仅字段名' },
                    { value: 'name_and_comment', label: '字段名 (列注释)' },
                    { value: 'two_row', label: '双行：字段名 + 列注释' }
                  ]}
                />
              </Form.Item>
            </div>
            {xlsxHeaderMode !== 'name_only' && resultSet && resultSet.columns.length > 0 && (
              <Form.Item label={t('export.columnComments')}>
                <div
                  style={{
                    maxHeight: 190,
                    overflowY: 'auto',
                    border: `1px solid ${themeSpec.colors.borderSubtle}`,
                    borderRadius: 6,
                    padding: 8,
                    background: themeSpec.colors.bgSubtle
                  }}
                >
                  {resultSet.columns.map((col, idx) => (
                    <div
                      key={`${col}-${idx}`}
                      style={{
                        display: 'grid',
                        gridTemplateColumns: '160px 1fr',
                        gap: 8,
                        alignItems: 'center',
                        marginBottom: idx < resultSet.columns.length - 1 ? 6 : 0
                      }}
                    >
                      <Typography.Text ellipsis className="qs-mono" style={{ fontSize: 12 }}>
                        {col}
                      </Typography.Text>
                      <Input
                        size="small"
                        placeholder="可选列注释"
                        value={comments[idx] || ''}
                        onChange={(e) => {
                          const next = [...comments];
                          next[idx] = e.target.value;
                          setComments(next);
                        }}
                      />
                    </div>
                  ))}
                </div>
              </Form.Item>
            )}
          </>
        )}

        {format === 'csv' && (
          <Form.Item label="NULL 值输出文本">
            <Input
              value={csvNullText}
              placeholder="留空表示空字符串，例如 NULL 或 \N"
              onChange={(e) => setCsvNullText(e.target.value)}
            />
          </Form.Item>
        )}

        {format === 'sql' && (
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item label="目标 Schema">
              <Input value={targetSchema} onChange={(e) => setTargetSchema(e.target.value)} />
            </Form.Item>
            <Form.Item label="目标表名">
              <Input value={tableName} onChange={(e) => setTableName(e.target.value)} />
            </Form.Item>
          </div>
        )}

        <Space size={24} wrap>
          {(format === 'xlsx' || format === 'csv') && (
            <Space>
              <Switch size="small" checked={escapeFormulas} onChange={setEscapeFormulas} />
              <Typography.Text style={{ fontSize: 12 }}>转义电子表格公式注入 (= + - @)</Typography.Text>
            </Space>
          )}
          {format === 'sql' && (
            <Space>
              <Switch size="small" checked={minimalQuoting} onChange={setMinimalQuoting} />
              <Typography.Text style={{ fontSize: 12 }}>最小化标识符引号</Typography.Text>
            </Space>
          )}
        </Space>
      </Form>
    </Modal>
  );
};
