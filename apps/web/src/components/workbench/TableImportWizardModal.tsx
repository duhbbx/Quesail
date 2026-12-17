import React, { useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  Modal,
  Progress,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CodeOutlined,
  InboxOutlined,
  PlayCircleOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, ParsedImportFileResponse, TableDataChangeOp } from '../../types/api';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

type CellVal = string | number | boolean | null;

interface TableImportWizardModalProps {
  open: boolean;
  asset: AssetItem | null;
  database?: string;
  schema: string;
  table: string;
  tableColumns: string[];
  tableColumnTypes: string[];
  isWriteRestricted: boolean;
  onClose: () => void;
  onAppendDraftRows: (rows: CellVal[][]) => void;
  onReloadTableData?: () => Promise<void> | void;
  onOpenInQuery?: (sql: string, title: string) => void;
  onSubmitTicket?: (sql: string, title: string) => void;
}

function isUniqueConstraintMsg(err: unknown): boolean {
  const m = (err instanceof Error ? err.message : String(err || '')).toLowerCase();
  return (
    m.includes('violate unique constraint') ||
    m.includes('unique constraint') ||
    m.includes('cons134') ||
    m.includes('duplicate key') ||
    m.includes('duplicate entry') ||
    m.includes('ora-00001') ||
    m.includes('唯一约束') ||
    m.includes('主键冲突')
  );
}

function coerceImportCell(raw: string | undefined, targetType?: string): CellVal {
  if (raw === undefined || raw === null) return null;
  const trimmed = String(raw).trim();
  if (trimmed === '' || /^null$/i.test(trimmed)) return null;
  const t = (targetType || '').toLowerCase();
  if (t.includes('bool')) {
    if (/^(true|1|yes|y)$/i.test(trimmed)) return true;
    if (/^(false|0|no|n)$/i.test(trimmed)) return false;
  }
  if (t.includes('int') || t.includes('decimal') || t.includes('numeric') || t.includes('float') || t.includes('double') || t.includes('number')) {
    const n = Number(trimmed);
    if (Number.isFinite(n) && trimmed !== '') return n;
  }
  return String(raw);
}

export const TableImportWizardModal: React.FC<TableImportWizardModalProps> = ({
  open,
  asset,
  database,
  schema,
  table,
  tableColumns,
  tableColumnTypes,
  isWriteRestricted,
  onClose,
  onAppendDraftRows,
  onReloadTableData,
  onOpenInQuery,
  onSubmitTicket
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [inputTab, setInputTab] = useState<'file' | 'paste'>('file');
  const [selectedFile, setSelectedFile] = useState<File | null>(null);
  const [parsedFile, setParsedFile] = useState<ParsedImportFileResponse | null>(null);
  const [parsing, setParsing] = useState(false);

  const [pasteText, setPasteText] = useState('');
  const [sourceColumns, setSourceColumns] = useState<string[]>([]);
  const [sourceRows, setSourceRows] = useState<string[][]>([]);
  const [colMapping, setColMapping] = useState<Record<number, string>>({});
  const [conflictMode, setConflictMode] = useState<'skip_continue' | 'stop'>('skip_continue');

  const [importing, setImporting] = useState(false);
  const [progress, setProgress] = useState<{ done: number; total: number; inserted: number; skipped: number } | null>(null);

  useEffect(() => {
    if (!open) {
      setSelectedFile(null);
      setParsedFile(null);
      setPasteText('');
      setSourceColumns([]);
      setSourceRows([]);
      setColMapping({});
      setProgress(null);
      setImporting(false);
    }
  }, [open]);

  const autoMapColumns = (srcCols: string[]) => {
    const lowerTarget = new Map<string, string>();
    tableColumns.forEach((tc) => lowerTarget.set(tc.toLowerCase(), tc));
    const mapping: Record<number, string> = {};
    srcCols.forEach((sc, idx) => {
      const matched = lowerTarget.get(sc.trim().toLowerCase());
      if (matched) mapping[idx] = matched;
    });
    setColMapping(mapping);
  };

  const handleFileUpload = async (file: File, sheet?: string) => {
    setSelectedFile(file);
    setParsing(true);
    setProgress(null);
    try {
      const res = await api.parseImportFile(file, { sheet, maxRows: 2000 });
      setParsedFile(res);
      setSourceColumns(res.columns || []);
      setSourceRows(res.rows || []);
      autoMapColumns(res.columns || []);
      message.success(
        res.format === 'sql'
          ? `已解析 SQL 文件，共 ${res.statements?.length || 0} 条语句`
          : `已解析 ${res.fileName}，共 ${res.totalRows} 行数据`
      );
    } catch (err) {
      showErrorModal({
        key: `import-parse-err:${file.name}`,
        title: `解析文件 ${file.name} 失败`,
        error: err,
        asset: asset || undefined
      });
    } finally {
      setParsing(false);
    }
  };

  // Parse manual paste text when on paste tab
  useEffect(() => {
    if (inputTab !== 'paste') return;
    const raw = pasteText.trim();
    if (!raw) {
      setSourceColumns([]);
      setSourceRows([]);
      setColMapping({});
      return;
    }
    try {
      if (raw.startsWith('[')) {
        const arr = JSON.parse(raw);
        if (Array.isArray(arr) && arr.length > 0) {
          const cols = Array.from(new Set(arr.flatMap((o) => (o && typeof o === 'object' ? Object.keys(o) : []))));
          const rows = arr.slice(0, 500).map((o) => cols.map((k) => (o?.[k] == null ? '' : String(o[k]))));
          setParsedFile(null);
          setSourceColumns(cols);
          setSourceRows(rows);
          autoMapColumns(cols);
          return;
        }
      }
      const lines = raw.split(/\r?\n/).filter((l) => l.trim().length > 0);
      if (lines.length >= 2) {
        const sep = lines[0].includes('\t') ? '\t' : ',';
        const cols = lines[0].split(sep).map((s) => s.trim());
        const rows = lines.slice(1, 501).map((line) => line.split(sep).map((s) => s.trim()));
        setParsedFile(null);
        setSourceColumns(cols);
        setSourceRows(rows);
        autoMapColumns(cols);
      }
    } catch {
      // ignore partial paste
    }
  }, [inputTab, pasteText]);

  const mappedTargetIndices = useMemo(() => {
    const out: Array<{ srcIdx: number; targetCol: string; targetIdx: number; targetType: string }> = [];
    const colIdxMap = new Map<string, number>();
    tableColumns.forEach((tc, idx) => colIdxMap.set(tc, idx));
    Object.entries(colMapping).forEach(([sIdxStr, targetCol]) => {
      if (!targetCol) return;
      const tIdx = colIdxMap.get(targetCol);
      if (tIdx !== undefined) {
        out.push({
          srcIdx: Number(sIdxStr),
          targetCol,
          targetIdx: tIdx,
          targetType: tableColumnTypes[tIdx] || 'TEXT'
        });
      }
    });
    return out;
  }, [colMapping, tableColumns, tableColumnTypes]);

  const mappedObjects = useMemo(() => {
    if (mappedTargetIndices.length === 0) return [];
    return sourceRows.map((row) => {
      const rec: Record<string, CellVal> = {};
      mappedTargetIndices.forEach((m) => {
        rec[m.targetCol] = coerceImportCell(row[m.srcIdx], m.targetType);
      });
      return rec;
    });
  }, [sourceRows, mappedTargetIndices]);

  const insertSqlPreview = useMemo(() => {
    if (parsedFile?.format === 'sql' && parsedFile.statements) {
      return parsedFile.statements.join('\n\n');
    }
    if (mappedObjects.length === 0 || mappedTargetIndices.length === 0) return '';
    const dialect = asset?.driverKey;
    const fullName = formatQualifiedSqlName([schema, table], dialect);
    const cols = mappedTargetIndices.map((m) => quoteSqlIdentifier(m.targetCol, dialect)).join(', ');
    return mappedObjects
      .slice(0, 200)
      .map((obj) => {
        const vals = mappedTargetIndices
          .map((m) => {
            const v = obj[m.targetCol];
            if (v === null || v === undefined) return 'NULL';
            if (typeof v === 'number' || typeof v === 'boolean') return String(v);
            return `'${String(v).replace(/'/g, "''")}'`;
          })
          .join(', ');
        return `INSERT INTO ${fullName} (${cols}) VALUES (${vals});`;
      })
      .join('\n');
  }, [asset?.driverKey, mappedObjects, mappedTargetIndices, parsedFile, schema, table]);

  const handleDirectCommitImport = async () => {
    if (!asset || mappedObjects.length === 0 || isWriteRestricted) return;
    setImporting(true);
    const stats = { done: 0, total: mappedObjects.length, inserted: 0, skipped: 0 };
    setProgress({ ...stats });

    const commitSlice = async (changes: TableDataChangeOp[]): Promise<void> => {
      if (changes.length === 0) return;
      try {
        const res = await api.commitTableData(asset.id, {
          database,
          schema,
          table,
          dryRun: false,
          changes
        });
        stats.done += changes.length;
        stats.inserted += res.affectedRows > 0 ? res.affectedRows : changes.length;
        setProgress({ ...stats });
      } catch (err) {
        if (!isUniqueConstraintMsg(err) || conflictMode === 'stop') {
          throw err;
        }
        if (changes.length > 1) {
          const mid = Math.ceil(changes.length / 2);
          await commitSlice(changes.slice(0, mid));
          await commitSlice(changes.slice(mid));
          return;
        }
        stats.done += 1;
        stats.skipped += 1;
        setProgress({ ...stats });
      }
    };

    try {
      const allChanges: TableDataChangeOp[] = mappedObjects.map((obj) => ({ op: 'insert', values: obj }));
      for (let i = 0; i < allChanges.length; i += 50) {
        await commitSlice(allChanges.slice(i, i + 50));
      }
      if (stats.skipped > 0) {
        message.warning(`导入完成：成功 ${stats.inserted} 行，跳过唯一冲突 ${stats.skipped} 行`);
      } else {
        message.success(`已直接向 ${schema}.${table} 导入 ${stats.inserted} 行数据`);
      }
      await onReloadTableData?.();
    } catch (err) {
      showErrorModal({
        key: `import-commit-err:${asset.id}:${table}`,
        title: `直接导入 ${schema}.${table} 失败（已成功 ${stats.inserted} 行）`,
        error: err,
        asset
      });
    } finally {
      setImporting(false);
    }
  };

  const isSqlMode = parsedFile?.format === 'sql';

  return (
    <Modal
      title={`数据导入向导：${schema}.${table}`}
      open={open}
      width={840}
      onCancel={onClose}
      footer={[
        <Button key="close" onClick={onClose}>
          关闭
        </Button>,
        onOpenInQuery && insertSqlPreview && (
          <Button
            key="open-sql"
            icon={<CodeOutlined />}
            onClick={() => {
              onClose();
              onOpenInQuery(insertSqlPreview, `导入 ${table}`);
            }}
          >
            在查询页打开 SQL
          </Button>
        ),
        onSubmitTicket && insertSqlPreview && (
          <Button
            key="ticket"
            icon={<SendOutlined />}
            onClick={() => {
              onClose();
              onSubmitTicket(insertSqlPreview, `批量导入 ${schema}.${table}`);
            }}
          >
            转工单审批
          </Button>
        ),
        !isSqlMode && (
          <Button
            key="append"
            disabled={mappedObjects.length === 0 || importing}
            onClick={() => {
              const draftRows: CellVal[][] = mappedObjects.map((obj) =>
                tableColumns.map((col) => (col in obj ? obj[col] : null))
              );
              onAppendDraftRows(draftRows);
              onClose();
              message.success(`已向当前表格追加 ${draftRows.length} 行草稿`);
            }}
          >
            追加到编辑草稿 ({mappedObjects.length} 行)
          </Button>
        ),
        !isSqlMode && (
          <Button
            key="direct-import"
            type="primary"
            icon={<PlayCircleOutlined />}
            loading={importing}
            disabled={isWriteRestricted || mappedObjects.length === 0}
            onClick={() => void handleDirectCommitImport()}
          >
            直接分批入库 ({mappedObjects.length} 行)
          </Button>
        )
      ].filter(Boolean)}
    >
      <Space direction="vertical" style={{ width: '100%' }} size={10}>
        <Tabs
          size="small"
          activeKey={inputTab}
          onChange={(k) => setInputTab(k as 'file' | 'paste')}
          items={[
            {
              key: 'file',
              label: '上传文件 (.xlsx / .csv / .json / .sql)',
              children: (
                <div
                  style={{
                    border: `1px dashed ${c.border}`,
                    borderRadius: 6,
                    padding: '14px 16px',
                    backgroundColor: c.bgSubtle,
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    gap: 12,
                    flexWrap: 'wrap'
                  }}
                >
                  <Space>
                    <InboxOutlined style={{ fontSize: 22, color: c.accent }} />
                    <div>
                      <Typography.Text strong style={{ fontSize: 12.5 }}>
                        {selectedFile ? selectedFile.name : '选择 Excel (.xlsx)、CSV、TSV、JSON 或 SQL 脚本'}
                      </Typography.Text>
                      <div>
                        <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                          最大支持 10 MB · 支持自动识别列名并按目标字段映射
                        </Typography.Text>
                      </div>
                    </div>
                  </Space>
                  <Space size={8}>
                    {parsedFile?.sheets && parsedFile.sheets.length > 1 && selectedFile && (
                      <Select
                        size="small"
                        style={{ width: 150 }}
                        value={parsedFile.selectedSheet}
                        onChange={(sh) => void handleFileUpload(selectedFile, sh)}
                        options={parsedFile.sheets.map((s) => ({ value: s, label: `工作表: ${s}` }))}
                      />
                    )}
                    <label>
                      <input
                        type="file"
                        accept=".xlsx,.csv,.tsv,.json,.jsonl,.sql,.txt"
                        style={{ display: 'none' }}
                        onChange={(e) => {
                          const f = e.target.files?.[0];
                          e.target.value = '';
                          if (f) void handleFileUpload(f);
                        }}
                      />
                      <Button size="small" type="primary" loading={parsing} onClick={(e) => {
                        const input = (e.currentTarget.previousElementSibling as HTMLInputElement | null);
                        input?.click();
                      }}>
                        选择文件
                      </Button>
                    </label>
                  </Space>
                </div>
              )
            },
            {
              key: 'paste',
              label: '粘贴 CSV / JSON 文本',
              children: (
                <Input.TextArea
                  rows={5}
                  className="qs-mono"
                  placeholder={`${tableColumns.slice(0, 4).join(',')}\nval1,val2,val3,val4`}
                  value={pasteText}
                  onChange={(e) => setPasteText(e.target.value)}
                />
              )
            }
          ]}
        />

        {progress && (
          <div style={{ padding: '6px 10px', borderRadius: 4, backgroundColor: c.bgSubtle }}>
            <Progress
              size="small"
              percent={progress.total > 0 ? Math.round((progress.done / progress.total) * 100) : 0}
              status={importing ? 'active' : 'success'}
            />
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              已处理 {progress.done} / {progress.total} 行 · 成功写入 {progress.inserted} 行
              {progress.skipped > 0 ? ` · 冲突跳过 ${progress.skipped} 行` : ''}
            </Typography.Text>
          </div>
        )}

        {isSqlMode && parsedFile?.statements ? (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
            <Alert
              type="info"
              showIcon
              message={`已提取 ${parsedFile.statements.length} 条 SQL 语句，可点击下方「在查询页打开 SQL」或「转工单审批」执行`}
            />
            <div style={{ height: 220, overflow: 'hidden' }}>
              <CodeMirrorEditor value={insertSqlPreview} language="sql" readOnly height="220px" />
            </div>
          </div>
        ) : sourceColumns.length > 0 ? (
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
              <Typography.Text strong style={{ fontSize: 12 }}>
                字段映射（源字段 {sourceColumns.length} 列 → 已映射 {mappedTargetIndices.length} 列）
              </Typography.Text>
              <Select
                size="small"
                style={{ width: 170 }}
                value={conflictMode}
                onChange={setConflictMode}
                options={[
                  { value: 'skip_continue', label: '冲突策略：跳过冲突继续' },
                  { value: 'stop', label: '冲突策略：遇错立即停止' }
                ]}
              />
            </div>
            <Table
              size="small"
              pagination={false}
              scroll={{ y: 150 }}
              rowKey="srcIdx"
              dataSource={sourceColumns.map((sc, idx) => ({
                srcIdx: idx,
                srcName: sc,
                sample: sourceRows[0]?.[idx] ?? ''
              }))}
              columns={[
                { title: '源列名', dataIndex: 'srcName', width: 180, render: (v: string) => <span className="qs-mono">{v}</span> },
                { title: '首行样例', dataIndex: 'sample', ellipsis: true },
                {
                  title: '目标表列',
                  width: 240,
                  render: (_, rec: { srcIdx: number }) => (
                    <Select
                      size="small"
                      allowClear
                      showSearch
                      placeholder="忽略该列"
                      style={{ width: '100%' }}
                      value={colMapping[rec.srcIdx] || undefined}
                      onChange={(nextCol) =>
                        setColMapping((prev) => ({
                          ...prev,
                          [rec.srcIdx]: nextCol || ''
                        }))
                      }
                      options={tableColumns.map((tc, i) => ({
                        value: tc,
                        label: `${tc} (${tableColumnTypes[i] || 'TEXT'})`
                      }))}
                    />
                  )
                }
              ]}
            />
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              映射结果预览（前 {Math.min(10, mappedObjects.length)} / {mappedObjects.length} 行）：
            </Typography.Text>
            <Table
              size="small"
              pagination={false}
              scroll={{ x: 'max-content', y: 140 }}
              rowKey={(_, i) => `imp-prev-${i}`}
              dataSource={mappedObjects.slice(0, 10)}
              columns={mappedTargetIndices.map((m) => ({
                title: m.targetCol,
                dataIndex: m.targetCol,
                render: (v: CellVal) =>
                  v === null ? <Tag style={{ margin: 0, fontSize: 10 }}>NULL</Tag> : <span className="qs-mono">{String(v)}</span>
              }))}
            />
          </Space>
        ) : (
          <Empty description="请上传数据文件或粘贴 CSV / JSON 文本" image={Empty.PRESENTED_IMAGE_SIMPLE} />
        )}
      </Space>
    </Modal>
  );
};
