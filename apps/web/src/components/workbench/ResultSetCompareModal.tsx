import React, { useEffect, useMemo, useState } from 'react';
import { Checkbox, Empty, Modal, Select, Space, Table, Tag, Typography } from 'antd';
import type { ColumnsType } from 'antd/es/table';
import { CheckCircleOutlined, ExclamationCircleOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import type { QueryResultSet } from '../../types/api';

export interface CompareResultCandidate {
  id: string;
  label: string;
  result: QueryResultSet;
}

interface ResultSetCompareModalProps {
  open: boolean;
  onClose: () => void;
  candidates: CompareResultCandidate[];
  initialLeftId?: string;
  initialRightId?: string;
}

type DiffRowStatus = 'same' | 'added' | 'removed' | 'modified';

interface DiffRowRecord {
  key: string;
  rowKeyLabel: string;
  status: DiffRowStatus;
  changedCols: string[];
  values: Record<string, { left: string | null; right: string | null; changed: boolean }>;
}

const MAX_COMPARE_ROWS = 500;

function normCell(v: unknown): string | null {
  if (v === null || v === undefined) return null;
  return String(v);
}

export const ResultSetCompareModal: React.FC<ResultSetCompareModalProps> = ({
  open,
  onClose,
  candidates,
  initialLeftId,
  initialRightId
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [leftId, setLeftId] = useState<string>('');
  const [rightId, setRightId] = useState<string>('');
  const [keyColumn, setKeyColumn] = useState<string>('__row_index__');
  const [onlyDiff, setOnlyDiff] = useState<boolean>(true);

  useEffect(() => {
    if (!open || candidates.length === 0) return;
    const defLeft = initialLeftId && candidates.some((x) => x.id === initialLeftId) ? initialLeftId : candidates[0].id;
    const defRight =
      initialRightId && candidates.some((x) => x.id === initialRightId && x.id !== defLeft)
        ? initialRightId
        : (candidates.find((x) => x.id !== defLeft) || candidates[0]).id;
    setLeftId(defLeft);
    setRightId(defRight);
    setKeyColumn('__row_index__');
  }, [open, candidates, initialLeftId, initialRightId]);

  const leftCand = candidates.find((x) => x.id === leftId) || candidates[0];
  const rightCand = candidates.find((x) => x.id === rightId) || candidates[1] || candidates[0];

  const commonCols = useMemo(() => {
    if (!leftCand || !rightCand) return [];
    const rightSet = new Set(rightCand.result.columns);
    return leftCand.result.columns.filter((col) => rightSet.has(col));
  }, [leftCand, rightCand]);

  const diffReport = useMemo(() => {
    if (!leftCand || !rightCand) return null;
    const lCols = leftCand.result.columns;
    const rCols = rightCand.result.columns;
    const allCols = Array.from(new Set([...lCols, ...rCols]));
    const addedCols = rCols.filter((col) => !lCols.includes(col));
    const removedCols = lCols.filter((col) => !rCols.includes(col));

    const lRows = leftCand.result.rows.slice(0, MAX_COMPARE_ROWS);
    const rRows = rightCand.result.rows.slice(0, MAX_COMPARE_ROWS);
    const truncated = leftCand.result.rows.length > MAX_COMPARE_ROWS || rightCand.result.rows.length > MAX_COMPARE_ROWS;

    const lIdxMap = new Map(lCols.map((col, i) => [col, i]));
    const rIdxMap = new Map(rCols.map((col, i) => [col, i]));

    const buildRowMap = (rows: unknown[][], idxMap: Map<string, number>) => {
      const m = new Map<string, unknown[]>();
      const counts = new Map<string, number>();
      rows.forEach((row, i) => {
        const baseKey =
          keyColumn !== '__row_index__' && idxMap.has(keyColumn)
            ? String(row[idxMap.get(keyColumn)!] ?? 'NULL')
            : `#${i + 1}`;
        const seen = counts.get(baseKey) || 0;
        counts.set(baseKey, seen + 1);
        const finalKey = seen === 0 ? baseKey : `${baseKey} (${seen + 1})`;
        m.set(finalKey, row);
      });
      return m;
    };

    const lMap = buildRowMap(lRows, lIdxMap);
    const rMap = buildRowMap(rRows, rIdxMap);
    const allKeys = Array.from(new Set([...lMap.keys(), ...rMap.keys()]));

    let sameCount = 0;
    let addedCount = 0;
    let removedCount = 0;
    let modifiedCount = 0;
    const rows: DiffRowRecord[] = [];

    allKeys.forEach((k) => {
      const lr = lMap.get(k);
      const rr = rMap.get(k);
      const values: DiffRowRecord['values'] = {};
      const changedCols: string[] = [];

      allCols.forEach((col) => {
        const lv = lr && lIdxMap.has(col) ? normCell(lr[lIdxMap.get(col)!]) : null;
        const rv = rr && rIdxMap.has(col) ? normCell(rr[rIdxMap.get(col)!]) : null;
        const changed = !lr || !rr ? true : lv !== rv;
        if (changed && lr && rr) changedCols.push(col);
        values[col] = { left: lv, right: rv, changed };
      });

      let status: DiffRowStatus = 'same';
      if (!lr) {
        status = 'added';
        addedCount += 1;
      } else if (!rr) {
        status = 'removed';
        removedCount += 1;
      } else if (changedCols.length > 0) {
        status = 'modified';
        modifiedCount += 1;
      } else {
        sameCount += 1;
      }

      rows.push({ key: k, rowKeyLabel: k, status, changedCols, values });
    });

    const identical =
      addedCols.length === 0 &&
      removedCols.length === 0 &&
      addedCount === 0 &&
      removedCount === 0 &&
      modifiedCount === 0;

    return {
      allCols,
      addedCols,
      removedCols,
      sameCount,
      addedCount,
      removedCount,
      modifiedCount,
      identical,
      truncated,
      rows
    };
  }, [leftCand, rightCand, keyColumn]);

  const visibleRows = useMemo(() => {
    if (!diffReport) return [];
    return onlyDiff ? diffReport.rows.filter((r) => r.status !== 'same') : diffReport.rows;
  }, [diffReport, onlyDiff]);

  const tableColumns = useMemo<ColumnsType<DiffRowRecord>>(() => {
    if (!diffReport) return [];
    const cols: ColumnsType<DiffRowRecord> = [
      {
        title: keyColumn === '__row_index__' ? '行号' : keyColumn,
        dataIndex: 'rowKeyLabel',
        width: 110,
        fixed: 'left',
        render: (val: string, rec) => (
          <Space size={4}>
            <Tag
              color={
                rec.status === 'added'
                  ? 'green'
                  : rec.status === 'removed'
                  ? 'red'
                  : rec.status === 'modified'
                  ? 'gold'
                  : 'default'
              }
              style={{ margin: 0, fontSize: 10 }}
            >
              {rec.status === 'added' ? '新增' : rec.status === 'removed' ? '删除' : rec.status === 'modified' ? '变更' : '一致'}
            </Tag>
            <span className="qs-mono" style={{ fontSize: 11.5 }}>{val}</span>
          </Space>
        )
      }
    ];
    diffReport.allCols.slice(0, 20).forEach((col) => {
      cols.push({
        title: (
          <Space size={4}>
            <span>{col}</span>
            {diffReport.addedCols.includes(col) && <Tag color="green" style={{ margin: 0, fontSize: 10 }}>+</Tag>}
            {diffReport.removedCols.includes(col) && <Tag color="red" style={{ margin: 0, fontSize: 10 }}>-</Tag>}
          </Space>
        ),
        key: col,
        width: 160,
        render: (_v, rec) => {
          const cell = rec.values[col];
          if (!cell) return null;
          if (rec.status === 'added') {
            return <span className="qs-mono" style={{ color: c.success, fontSize: 11.5 }}>{cell.right ?? 'NULL'}</span>;
          }
          if (rec.status === 'removed') {
            return <span className="qs-mono" style={{ color: c.danger, fontSize: 11.5, textDecoration: 'line-through' }}>{cell.left ?? 'NULL'}</span>;
          }
          if (cell.changed) {
            return (
              <div className="qs-mono" style={{ fontSize: 11, lineHeight: '16px' }}>
                <div style={{ color: c.danger, textDecoration: 'line-through' }}>{cell.left ?? 'NULL'}</div>
                <div style={{ color: c.success }}>{cell.right ?? 'NULL'}</div>
              </div>
            );
          }
          return <span className="qs-mono" style={{ fontSize: 11.5, color: c.textSecondary }}>{cell.left ?? 'NULL'}</span>;
        }
      });
    });
    return cols;
  }, [diffReport, keyColumn, c.success, c.danger, c.textSecondary]);

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={980}
      title="双结果集差异对比"
      destroyOnHidden
    >
      {candidates.length < 2 ? (
        <Empty description="至少需要 2 个结果集（例如多语句结果或先点击「固定结果」）才能对比" />
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
          <Space size={8} wrap>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>基线结果:</Typography.Text>
            <Select
              size="small"
              style={{ width: 190 }}
              value={leftId}
              onChange={setLeftId}
              options={candidates.map((x) => ({ value: x.id, label: `${x.label} (${x.result.rows.length} 行)` }))}
            />
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>对比结果:</Typography.Text>
            <Select
              size="small"
              style={{ width: 190 }}
              value={rightId}
              onChange={setRightId}
              options={candidates.map((x) => ({ value: x.id, label: `${x.label} (${x.result.rows.length} 行)` }))}
            />
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>对齐方式:</Typography.Text>
            <Select
              size="small"
              style={{ width: 150 }}
              value={keyColumn}
              onChange={setKeyColumn}
              options={[
                { value: '__row_index__', label: '按行号逐行对比' },
                ...commonCols.map((col) => ({ value: col, label: `按列 ${col} 对齐` }))
              ]}
            />
            <Checkbox checked={onlyDiff} onChange={(e) => setOnlyDiff(e.target.checked)}>
              仅显示差异行
            </Checkbox>
          </Space>

          {diffReport && (
            <Space size={6} wrap>
              {diffReport.identical ? (
                <Tag icon={<CheckCircleOutlined />} color="green" style={{ margin: 0 }}>
                  结果完全一致（共 {diffReport.sameCount} 行，{diffReport.allCols.length} 列）
                </Tag>
              ) : (
                <Tag icon={<ExclamationCircleOutlined />} color="orange" style={{ margin: 0 }}>
                  存在差异
                </Tag>
              )}
              <Tag style={{ margin: 0 }}>一致 {diffReport.sameCount}</Tag>
              <Tag color="green" style={{ margin: 0 }}>新增 {diffReport.addedCount}</Tag>
              <Tag color="red" style={{ margin: 0 }}>删除 {diffReport.removedCount}</Tag>
              <Tag color="gold" style={{ margin: 0 }}>变更 {diffReport.modifiedCount}</Tag>
              {diffReport.addedCols.length > 0 && <Tag color="green" style={{ margin: 0 }}>新增列: {diffReport.addedCols.join(', ')}</Tag>}
              {diffReport.removedCols.length > 0 && <Tag color="red" style={{ margin: 0 }}>缺失列: {diffReport.removedCols.join(', ')}</Tag>}
              {diffReport.truncated && <Typography.Text type="secondary" style={{ fontSize: 11 }}>仅对比前 {MAX_COMPARE_ROWS} 行</Typography.Text>}
            </Space>
          )}

          <Table
            size="small"
            bordered
            rowKey="key"
            columns={tableColumns}
            dataSource={visibleRows}
            scroll={{ x: 'max-content', y: 420 }}
            pagination={{ pageSize: 50, size: 'small' }}
            locale={{ emptyText: diffReport?.identical ? '两份结果完全一致，无差异行' : '无符合筛选条件的行' }}
          />
        </div>
      )}
    </Modal>
  );
};
