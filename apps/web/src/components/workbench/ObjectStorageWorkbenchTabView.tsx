import React, { useState } from 'react';
import { Button, Empty, Input, Space, Table, Tag, Typography, message } from 'antd';
import { CodeOutlined, FolderOpenOutlined, ReloadOutlined } from '@ant-design/icons';
import { webSyncApi } from '../../api/webSyncClient';
import type { AssetItem } from '../../types/api';
import type { ObjectStorageEntryDTO } from '../../types/webSyncTypes';

interface ObjectStorageWorkbenchTabViewProps {
  asset: AssetItem | null;
  onOpenInQuery: (sql: string, title?: string, assetId?: string) => void;
}

function formatBytes(bytes: number): string {
  if (!bytes) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

export const ObjectStorageWorkbenchTabView: React.FC<ObjectStorageWorkbenchTabViewProps> = ({
  asset,
  onOpenInQuery
}) => {
  const [buckets, setBuckets] = useState<Array<{ name: string; region?: string }>>([]);
  const [bucket, setBucket] = useState(asset?.dbName || '');
  const [prefix, setPrefix] = useState('');
  const [entries, setEntries] = useState<ObjectStorageEntryDTO[]>([]);
  const [previewText, setPreviewText] = useState('');
  const [duckdbSql, setDuckdbSql] = useState('');
  const [loading, setLoading] = useState(false);

  const loadBuckets = async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await webSyncApi.objectStorageOp(asset.id, { action: 'list_buckets' });
      setBuckets(res.buckets || []);
      if (!bucket && res.buckets?.[0]?.name) setBucket(res.buckets[0].name);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载 Bucket 列表失败');
    } finally {
      setLoading(false);
    }
  };

  const listObjects = async (b = bucket, p = prefix) => {
    if (!asset || !b.trim()) {
      message.warning('请输入或选择 Bucket');
      return;
    }
    setLoading(true);
    try {
      const res = await webSyncApi.objectStorageOp(asset.id, {
        action: 'list_objects',
        bucket: b.trim(),
        prefix: p,
        maxKeys: 100
      });
      setBucket(b.trim());
      setPrefix(p);
      setEntries(res.entries || []);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '列举对象失败');
    } finally {
      setLoading(false);
    }
  };

  const previewObject = async (key: string) => {
    if (!asset || !bucket) return;
    setLoading(true);
    try {
      const res = await webSyncApi.objectStorageOp(asset.id, { action: 'preview_object', bucket, key });
      setPreviewText(res.preview || '');
      setDuckdbSql(res.duckdbSql || `SELECT * FROM 's3://${bucket}/${key}' LIMIT 100;`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '预览对象失败');
    } finally {
      setLoading(false);
    }
  };

  if (!asset) return <Empty description="请先选择对象存储数据源 (S3 / OSS / COS / MinIO / R2)" />;

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', padding: 10, gap: 10 }}>
      <Space wrap>
        <Tag color="cyan">对象存储工作台</Tag>
        <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void loadBuckets()}>
          列出 Buckets
        </Button>
        <Input size="small" style={{ width: 180 }} placeholder="Bucket 名称" value={bucket} onChange={(e) => setBucket(e.target.value)} />
        <Input size="small" style={{ width: 220 }} placeholder="前缀 prefix/" value={prefix} onChange={(e) => setPrefix(e.target.value)} />
        <Button size="small" type="primary" loading={loading} onClick={() => void listObjects()}>
          浏览对象
        </Button>
        {duckdbSql && (
          <Button size="small" icon={<CodeOutlined />} onClick={() => onOpenInQuery(duckdbSql, 'DuckDB 对象存储分析', asset.id)}>
            生成 DuckDB 分析 SQL
          </Button>
        )}
      </Space>

      {buckets.length > 0 && (
        <Space wrap size={4}>
          {buckets.map((b) => (
            <Tag key={b.name} color={b.name === bucket ? 'blue' : 'default'} style={{ cursor: 'pointer' }} onClick={() => void listObjects(b.name, '')}>
              {b.name}
            </Tag>
          ))}
        </Space>
      )}

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
        <Table<ObjectStorageEntryDTO>
          size="small"
          rowKey="key"
          loading={loading}
          dataSource={entries}
          pagination={{ pageSize: 20, size: 'small' }}
          columns={[
            {
              title: '名称',
              dataIndex: 'name',
              render: (n: string, r) =>
                r.isPrefix ? (
                  <Button size="small" type="link" icon={<FolderOpenOutlined />} onClick={() => void listObjects(bucket, r.key)}>
                    {n || r.key}
                  </Button>
                ) : (
                  <span className="qs-mono">{n || r.key}</span>
                )
            },
            { title: '大小', dataIndex: 'size', width: 100, render: (v: number, r) => (r.isPrefix ? '-' : formatBytes(v)) },
            { title: '存储类型', dataIndex: 'storageClass', width: 110 },
            { title: '更新时间', dataIndex: 'lastModified', width: 170 },
            {
              title: '操作',
              width: 110,
              render: (_, r) =>
                !r.isPrefix && (
                  <Button size="small" type="link" onClick={() => void previewObject(r.key)}>
                    预览 (256KB)
                  </Button>
                )
            }
          ]}
        />
      </div>

      {previewText && (
        <div style={{ border: '1px solid var(--qs-borderSubtle)', borderRadius: 6, padding: 8, maxHeight: 200, overflow: 'auto' }}>
          <Typography.Text strong style={{ fontSize: 12 }}>内容预览（有界前 256 KB）</Typography.Text>
          <pre className="qs-mono" style={{ margin: '4px 0 0', fontSize: 11.5, whiteSpace: 'pre-wrap' }}>{previewText}</pre>
        </div>
      )}
    </div>
  );
};
