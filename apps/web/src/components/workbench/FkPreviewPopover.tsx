import React, { useState } from 'react';
import { Button, Descriptions, Empty, Popover, Space, Spin, Tag, Typography } from 'antd';
import { LinkOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import type { AssetItem, TableForeignKeyDef } from '../../types/api';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';
import { buildSelectRowLimitSql } from '../../utils/sqlDmlTemplates';

interface FkPreviewPopoverProps {
  asset: AssetItem | null;
  database?: string;
  schema: string;
  fk: TableForeignKeyDef;
  refCol: string;
  value: string;
  onJumpFullTable: () => void;
}

export const FkPreviewPopover: React.FC<FkPreviewPopoverProps> = ({
  asset,
  database,
  schema,
  fk,
  refCol,
  value,
  onJumpFullTable
}) => {
  const [open, setOpen] = useState(false);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState('');
  const [record, setRecord] = useState<Array<{ col: string; val: string }> | null>(null);

  const loadPreview = async () => {
    if (!asset || !fk.refTable || !refCol) return;
    setLoading(true);
    setError('');
    try {
      const targetSchema = fk.refSchema || schema;
      const qualified = formatQualifiedSqlName([targetSchema, fk.refTable], asset.driverKey, 'always');
      const isNum = /^-?\d+(\.\d+)?$/.test(value.trim());
      const lit = isNum ? value.trim() : `'${value.replace(/'/g, "''")}'`;
      const whereClause = `${quoteSqlIdentifier(refCol, asset.driverKey)} = ${lit}`;
      const sql = buildSelectRowLimitSql('*', qualified, asset.driverKey, { whereClause, limit: 1 });
      const res = await api.runWorkbenchQuery(asset.id, {
        sql,
        database: database || undefined,
        schema: targetSchema || undefined,
        maxRows: 1
      });
      const rs = res;
      if (!rs || !rs.rows?.length) {
        setRecord([]);
      } else {
        setRecord(
          rs.columns.slice(0, 12).map((col, idx) => ({
            col,
            val: rs.rows[0][idx] === null || rs.rows[0][idx] === undefined ? '(NULL)' : String(rs.rows[0][idx])
          }))
        );
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载关联记录失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Popover
      open={open}
      trigger="click"
      onOpenChange={(next) => {
        setOpen(next);
        if (next && record === null && !loading) {
          void loadPreview();
        }
      }}
      styles={{ container: { maxWidth: 420 } }}
      title={
        <Space size={6}>
          <LinkOutlined />
          <span className="qs-mono" style={{ fontSize: 12 }}>
            {fk.refSchema ? `${fk.refSchema}.${fk.refTable}` : fk.refTable}.{refCol}
          </span>
          <Tag color="blue" style={{ margin: 0 }}>{value}</Tag>
        </Space>
      }
      content={
        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          {loading ? (
            <Spin size="small" />
          ) : error ? (
            <Typography.Text type="danger" style={{ fontSize: 12 }}>{error}</Typography.Text>
          ) : !record || record.length === 0 ? (
            <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="未查到匹配的主表记录" />
          ) : (
            <Descriptions size="small" column={1} bordered>
              {record.map((item) => (
                <Descriptions.Item key={item.col} label={<span className="qs-mono">{item.col}</span>}>
                  <Typography.Text className="qs-mono" style={{ fontSize: 12 }} ellipsis={{ tooltip: item.val }}>
                    {item.val}
                  </Typography.Text>
                </Descriptions.Item>
              ))}
            </Descriptions>
          )}
          <div style={{ textAlign: 'right' }}>
            <Button
              size="small"
              type="primary"
              onClick={() => {
                setOpen(false);
                onJumpFullTable();
              }}
            >
              打开完整关联表
            </Button>
          </div>
        </Space>
      }
    >
      <Button
        type="text"
        size="small"
        icon={<LinkOutlined />}
        style={{ padding: '0 2px', height: 18 }}
        title={`快速预览关联记录 ${fk.refTable}.${refCol}`}
        onClick={(e) => e.stopPropagation()}
      />
    </Popover>
  );
};
