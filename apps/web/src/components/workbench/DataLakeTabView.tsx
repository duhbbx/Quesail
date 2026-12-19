import React, { useCallback, useEffect, useState } from 'react';
import { Alert, Button, Card, Input, Modal, Select, Space, Switch, Table, Tag, message } from 'antd';
import { CloudOutlined, PlayCircleOutlined, PlusOutlined, ReloadOutlined } from '@ant-design/icons';
import { aiBiLakeApi, type DataLakeConnection, type DataLakeObject } from '../../api/aiBiLakeClient';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

export const DataLakeTabView: React.FC = () => {
  const [conns, setConns] = useState<DataLakeConnection[]>([]);
  const [activeId, setActiveId] = useState('');
  const [prefix, setPrefix] = useState('');
  const [objects, setObjects] = useState<DataLakeObject[]>([]);
  const [loading, setLoading] = useState(false);
  const [sql, setSql] = useState("SELECT * FROM read_parquet('s3://bucket/path/file.parquet') LIMIT 50;");
  const [duckPreview, setDuckPreview] = useState('');

  const [addOpen, setAddOpen] = useState(false);
  const [draft, setDraft] = useState({ name: '', endpoint: 'http://127.0.0.1:9000', region: 'us-east-1', bucket: '', accessKey: '', secretKey: '', usePathStyle: true });

  const loadConns = useCallback(async () => {
    try {
      const res = await aiBiLakeApi.listDataLakeConns();
      const items = res.items || [];
      setConns(items);
      if (!activeId && items[0]) setActiveId(items[0].id);
    } catch {
      // ignore
    }
  }, [activeId]);

  useEffect(() => {
    void loadConns();
  }, [loadConns]);

  const listObjs = async () => {
    if (!activeId) return;
    setLoading(true);
    try {
      const res = await aiBiLakeApi.listDataLakeObjects(activeId, prefix);
      setObjects(res.objects || []);
    } catch (err) {
      showErrorModal({ key: 'lake-list', title: '列举对象存储文件失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  const runQuery = async () => {
    if (!activeId) return;
    try {
      const res = await aiBiLakeApi.queryDataLake(activeId, sql);
      setDuckPreview(res.duckdbSql || '');
      message.success('已生成 DuckDB httpfs 查询语句');
    } catch (err) {
      showErrorModal({ key: 'lake-query', title: '数据湖 SQL 校验失败', error: err });
    }
  };

  const saveConn = async () => {
    try {
      const res = await aiBiLakeApi.saveDataLakeConn(draft);
      setAddOpen(false);
      setActiveId(res.item.id);
      message.success('数据湖连接已保存');
      void loadConns();
    } catch (err) {
      showErrorModal({ key: 'lake-save', title: '保存数据湖连接失败', error: err });
    }
  };

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 10, padding: 12, overflow: 'auto' }}>
      <Alert type="info" showIcon message="S3 / OSS / MinIO 数据湖浏览与 DuckDB 零导入 SQL 查询" />
      <Card
        size="small"
        title={
          <Space size={8}>
            <CloudOutlined />
            <span>对象存储连接</span>
          </Space>
        }
        extra={
          <Space wrap size={6}>
            <Select
              size="small"
              style={{ width: 200 }}
              value={activeId || undefined}
              onChange={setActiveId}
              placeholder="选择 Bucket"
              options={conns.map((c) => ({ value: c.id, label: `${c.name} (${c.bucket})` }))}
            />
            <Input size="small" style={{ width: 150 }} placeholder="Prefix 前缀" value={prefix} onChange={(e) => setPrefix(e.target.value)} />
            <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void listObjs()}>列举文件</Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={() => setAddOpen(true)}>新建连接</Button>
          </Space>
        }
      >
        <Table<DataLakeObject>
          size="small"
          rowKey="key"
          pagination={{ pageSize: 6, hideOnSinglePage: true }}
          dataSource={objects}
          columns={[
            { title: '对象路径', dataIndex: 'key', render: (v: string) => <span className="qs-mono">{v}</span> },
            { title: '格式', dataIndex: 'format', width: 90, render: (v: string) => <Tag color="blue">{v.toUpperCase()}</Tag> },
            { title: '大小 (Bytes)', dataIndex: 'size', width: 110 },
            {
              title: '操作',
              width: 130,
              render: (_, r) => (
                <Button
                  size="small"
                  type="link"
                  onClick={() => {
                    const fn = r.format === 'csv' ? 'read_csv_auto' : r.format === 'json' || r.format === 'ndjson' ? 'read_json_auto' : 'read_parquet';
                    setSql(`SELECT *\nFROM ${fn}('${r.s3Uri}')\nLIMIT 50;`);
                  }}
                >
                  生成查询 SQL
                </Button>
              )
            }
          ]}
        />
      </Card>

      <Card
        size="small"
        title="DuckDB 零导入 SQL 编辑器"
        extra={<Button size="small" type="primary" icon={<PlayCircleOutlined />} onClick={() => void runQuery()}>构建执行语句</Button>}
      >
        <div style={{ height: 140, border: '1px solid var(--qs-borderSubtle)', borderRadius: 6, overflow: 'hidden' }}>
          <CodeMirrorEditor value={sql} onChange={setSql} language="sql" height="140px" />
        </div>
        {duckPreview && (
          <pre className="qs-mono" style={{ marginTop: 8, marginBottom: 0, padding: 8, borderRadius: 6, background: 'var(--qs-bgSubtle)', fontSize: 12, whiteSpace: 'pre-wrap' }}>
            {duckPreview}
          </pre>
        )}
      </Card>

      <Modal open={addOpen} onCancel={() => setAddOpen(false)} title="新建 S3 / OSS / MinIO 连接" onOk={() => void saveConn()}>
        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          <Input addonBefore="名称" value={draft.name} onChange={(e) => setDraft((p) => ({ ...p, name: e.target.value }))} />
          <Input addonBefore="Endpoint" value={draft.endpoint} onChange={(e) => setDraft((p) => ({ ...p, endpoint: e.target.value }))} />
          <Input addonBefore="Bucket" value={draft.bucket} onChange={(e) => setDraft((p) => ({ ...p, bucket: e.target.value }))} />
          <Input addonBefore="Region" value={draft.region} onChange={(e) => setDraft((p) => ({ ...p, region: e.target.value }))} />
          <Input addonBefore="AccessKey" value={draft.accessKey} onChange={(e) => setDraft((p) => ({ ...p, accessKey: e.target.value }))} />
          <Input.Password addonBefore="SecretKey" value={draft.secretKey} onChange={(e) => setDraft((p) => ({ ...p, secretKey: e.target.value }))} />
          <Space size={6}>
            <span>Path-Style (MinIO)</span>
            <Switch checked={draft.usePathStyle} onChange={(v) => setDraft((p) => ({ ...p, usePathStyle: v }))} />
          </Space>
        </Space>
      </Modal>
    </div>
  );
};
