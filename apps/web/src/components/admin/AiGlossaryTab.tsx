import React, { useCallback, useEffect, useState } from 'react';
import {
  Button,
  Card,
  Form,
  Input,
  Modal,
  Popconfirm,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { DeleteOutlined, EditOutlined, PlusOutlined, ReloadOutlined, SearchOutlined } from '@ant-design/icons';
import { aiMcpApi, type AIGlossaryItem } from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

const CATEGORY_OPTIONS = [
  { value: 'term', label: '业务术语', color: 'blue' },
  { value: 'metric', label: '口径指标', color: 'purple' },
  { value: 'table_desc', label: '表结构说明', color: 'cyan' },
  { value: 'sql_rule', label: 'SQL 规范', color: 'gold' }
] as const;

const CATEGORY_META = Object.fromEntries(CATEGORY_OPTIONS.map((o) => [o.value, o])) as Record<
  string,
  { value: string; label: string; color: string }
>;

export const AiGlossaryTab: React.FC = () => {
  const { assets } = useApp();
  const dbAssets = assets.filter((a) => a.assetKind === 'database');

  const [loading, setLoading] = useState(false);
  const [items, setItems] = useState<AIGlossaryItem[]>([]);
  const [query, setQuery] = useState('');
  const [assetFilter, setAssetFilter] = useState<string | undefined>(undefined);
  const [modalOpen, setModalOpen] = useState(false);
  const [saving, setSaving] = useState(false);
  const [editing, setEditing] = useState<AIGlossaryItem | null>(null);
  const [form] = Form.useForm();

  const loadList = useCallback(async () => {
    setLoading(true);
    try {
      const res = await aiMcpApi.listGlossary({ assetId: assetFilter, q: query.trim() || undefined });
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'ai-glossary-load', title: '加载业务词典失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [assetFilter, query]);

  useEffect(() => {
    void loadList();
  }, [loadList]);

  const openCreate = () => {
    setEditing(null);
    form.resetFields();
    form.setFieldsValue({ category: 'term', enabled: true, assetId: '' });
    setModalOpen(true);
  };

  const openEdit = (item: AIGlossaryItem) => {
    setEditing(item);
    form.setFieldsValue({ ...item, assetId: item.assetId || undefined });
    setModalOpen(true);
  };

  const handleSave = async () => {
    const vals = await form.validateFields();
    setSaving(true);
    try {
      await aiMcpApi.saveGlossary({
        id: editing?.id,
        term: vals.term,
        aliases: vals.aliases || '',
        category: vals.category || 'term',
        definition: vals.definition,
        sqlSnippet: vals.sqlSnippet || '',
        assetId: vals.assetId || '',
        tags: vals.tags || '',
        enabled: vals.enabled !== false
      });
      message.success(editing ? '已更新词典条目' : '已新增词典条目');
      setModalOpen(false);
      await loadList();
    } catch (err) {
      showErrorModal({ key: 'ai-glossary-save', title: '保存词典条目失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  return (
    <Card
      size="small"
      title="业务词典 / SQL RAG 知识库"
      extra={
        <Space size={8}>
          <Input
            size="small"
            allowClear
            prefix={<SearchOutlined />}
            placeholder="搜索术语、别名或定义"
            style={{ width: 200 }}
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            onPressEnter={() => void loadList()}
          />
          <Select
            size="small"
            allowClear
            placeholder="筛选关联连接"
            style={{ width: 170 }}
            value={assetFilter}
            onChange={setAssetFilter}
            options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
          />
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadList()}>
            刷新
          </Button>
          <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreate}>
            新增词条
          </Button>
        </Space>
      }
    >
      <Typography.Paragraph type="secondary" style={{ fontSize: 12, marginBottom: 10 }}>
        启用的词条会在 AI 对话、Agent 自主探查和内联 SQL 改写时自动按术语、别名与标签注入上下文（RAG），同时通过 MCP 资源 <span className="qs-mono">quesail://glossary</span> 向外部客户端暴露。
      </Typography.Paragraph>

      <Table
        rowKey="id"
        size="small"
        loading={loading}
        pagination={{ pageSize: 12, size: 'small' }}
        dataSource={items}
        locale={{ emptyText: '暂无业务词典条目，点击右上角新增' }}
        columns={[
          {
            title: '术语',
            width: 170,
            render: (_: unknown, r: AIGlossaryItem) => (
              <Space direction="vertical" size={0}>
                <Typography.Text strong>{r.term}</Typography.Text>
                {r.aliases && (
                  <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                    别名：{r.aliases}
                  </Typography.Text>
                )}
              </Space>
            )
          },
          {
            title: '类别',
            dataIndex: 'category',
            width: 110,
            render: (cat: string) => {
              const meta = CATEGORY_META[cat] || { label: cat, color: 'default' };
              return <Tag color={meta.color}>{meta.label}</Tag>;
            }
          },
          {
            title: '定义与示例 SQL',
            render: (_: unknown, r: AIGlossaryItem) => (
              <Space direction="vertical" size={2} style={{ width: '100%' }}>
                <span style={{ fontSize: 12.5 }}>{r.definition}</span>
                {r.sqlSnippet && (
                  <Typography.Text code style={{ fontSize: 11 }} ellipsis={{ tooltip: r.sqlSnippet }}>
                    {r.sqlSnippet}
                  </Typography.Text>
                )}
              </Space>
            )
          },
          {
            title: '关联连接',
            width: 140,
            render: (_: unknown, r: AIGlossaryItem) => {
              if (!r.assetId) return <Tag>全局生效</Tag>;
              const a = dbAssets.find((x) => x.id === r.assetId);
              return <Tag color="geekblue">{a ? a.assetName : r.assetId.slice(0, 8)}</Tag>;
            }
          },
          {
            title: '状态',
            width: 80,
            render: (_: unknown, r: AIGlossaryItem) => (r.enabled ? <Tag color="success">启用</Tag> : <Tag>停用</Tag>)
          },
          {
            title: '操作',
            width: 130,
            render: (_: unknown, r: AIGlossaryItem) => (
              <Space size={4}>
                <Button size="small" icon={<EditOutlined />} onClick={() => openEdit(r)}>
                  编辑
                </Button>
                <Popconfirm
                  title={`确认删除词条「${r.term}」？`}
                  onConfirm={async () => {
                    await aiMcpApi.deleteGlossary(r.id);
                    message.success('已删除词典条目');
                    await loadList();
                  }}
                >
                  <Button size="small" danger icon={<DeleteOutlined />} />
                </Popconfirm>
              </Space>
            )
          }
        ]}
      />

      <Modal
        title={editing ? `编辑词条 · ${editing.term}` : '新增业务词典 / SQL RAG 词条'}
        open={modalOpen}
        width={600}
        confirmLoading={saving}
        onCancel={() => setModalOpen(false)}
        okText="保存词条"
        onOk={() => void handleSave()}
      >
        <Form form={form} layout="vertical" size="small">
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item name="term" label="术语名称" rules={[{ required: true, message: '请输入术语名称' }]}>
              <Input placeholder="例如：GMV、活跃用户" />
            </Form.Item>
            <Form.Item name="category" label="词条类别">
              <Select options={CATEGORY_OPTIONS.map((o) => ({ value: o.value, label: o.label }))} />
            </Form.Item>
          </div>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item name="aliases" label="同义词 / 别名（逗号分隔）">
              <Input placeholder="例如：成交总额,有效订单金额" />
            </Form.Item>
            <Form.Item name="tags" label="匹配标签（逗号分隔）">
              <Input placeholder="例如：orders,kpi,finance" />
            </Form.Item>
          </div>
          <Form.Item name="definition" label="业务口径 / 规范定义" rules={[{ required: true, message: '请输入定义说明' }]}>
            <Input.TextArea rows={3} placeholder="准确描述计算口径、过滤条件或 SQL 编写要求" />
          </Form.Item>
          <Form.Item name="sqlSnippet" label="示例 SQL 片段（可选）">
            <Input.TextArea rows={3} className="qs-mono" placeholder="SELECT SUM(amount) FROM orders WHERE status = 'paid'" />
          </Form.Item>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr auto', gap: 12, alignItems: 'end' }}>
            <Form.Item name="assetId" label="限定连接（留空为全局词条）" style={{ marginBottom: 0 }}>
              <Select
                allowClear
                placeholder="全局生效"
                options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
              />
            </Form.Item>
            <Form.Item name="enabled" label="启用注入" valuePropName="checked" style={{ marginBottom: 0 }}>
              <Switch />
            </Form.Item>
          </div>
        </Form>
      </Modal>
    </Card>
  );
};
