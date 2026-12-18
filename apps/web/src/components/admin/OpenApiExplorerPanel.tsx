import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Button,
  Card,
  Collapse,
  Empty,
  Input,
  Select,
  Space,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ApiOutlined,
  CopyOutlined,
  DownloadOutlined,
  ExportOutlined,
  ReloadOutlined,
  SearchOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import type { OpenApiDocument } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface EndpointRow {
  key: string;
  path: string;
  method: string;
  tag: string;
  summary: string;
  description?: string;
  operationId?: string;
  parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
  responses?: Record<string, { description?: string }>;
}

const METHOD_COLOR: Record<string, string> = {
  get: 'blue',
  post: 'green',
  put: 'orange',
  patch: 'gold',
  delete: 'red'
};

export const OpenApiExplorerPanel: React.FC = () => {
  const [doc, setDoc] = useState<OpenApiDocument | null>(null);
  const [loading, setLoading] = useState(false);
  const [selectedTag, setSelectedTag] = useState<string>('');
  const [selectedMethod, setSelectedMethod] = useState<string>('');
  const [keyword, setKeyword] = useState('');

  const loadSpec = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.getOpenApiSpec();
      setDoc(res);
    } catch (err) {
      showErrorModal({ key: 'openapi-load', title: '加载 OpenAPI 3.0 规范失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadSpec();
  }, [loadSpec]);

  const rows = useMemo<EndpointRow[]>(() => {
    if (!doc?.paths) return [];
    const list: EndpointRow[] = [];
    for (const [path, methods] of Object.entries(doc.paths)) {
      for (const [method, meta] of Object.entries(methods || {})) {
        list.push({
          key: `${method.toUpperCase()} ${path}`,
          path,
          method: method.toLowerCase(),
          tag: meta.tags?.[0] || 'General',
          summary: meta.summary || '',
          description: meta.description,
          operationId: meta.operationId,
          parameters: meta.parameters,
          responses: meta.responses
        });
      }
    }
    return list.sort((a, b) => a.path.localeCompare(b.path) || a.method.localeCompare(b.method));
  }, [doc]);

  const tagOptions = useMemo(() => {
    const tags = new Set<string>();
    rows.forEach((r) => tags.add(r.tag));
    return Array.from(tags)
      .sort()
      .map((t) => ({ value: t, label: t }));
  }, [rows]);

  const filtered = useMemo(() => {
    const kw = keyword.trim().toLowerCase();
    return rows.filter((r) => {
      if (selectedTag && r.tag !== selectedTag) return false;
      if (selectedMethod && r.method !== selectedMethod) return false;
      if (!kw) return true;
      return (
        r.path.toLowerCase().includes(kw) ||
        r.summary.toLowerCase().includes(kw) ||
        r.tag.toLowerCase().includes(kw) ||
        (r.operationId || '').toLowerCase().includes(kw)
      );
    });
  }, [rows, selectedTag, selectedMethod, keyword]);

  const copyCurl = async (ep: EndpointRow) => {
    const origin = typeof window !== 'undefined' ? window.location.origin : 'http://localhost:8080';
    const cmd = `curl -X ${ep.method.toUpperCase()} "${origin}/api/v1${ep.path}" -H "Authorization: Bearer <YOUR_JWT_TOKEN>"`;
    try {
      await navigator.clipboard.writeText(cmd);
      message.success(`已复制 curl 示例：${ep.method.toUpperCase()} /api/v1${ep.path}`);
    } catch {
      message.info(cmd);
    }
  };

  return (
    <Card
      size="small"
      loading={loading}
      title={
        <Space size={8}>
          <ApiOutlined />
          <span>{doc?.info?.title || 'Quesail OpenAPI 3.0.3 接口文档'}</span>
          {doc?.openapi && <Tag color="blue">OpenAPI {doc.openapi}</Tag>}
          <Tag>共 {filtered.length} 个端点</Tag>
        </Space>
      }
      extra={
        <Space size={8} wrap>
          <Button icon={<ReloadOutlined />} onClick={() => void loadSpec()}>
            刷新规范
          </Button>
          <Button
            icon={<DownloadOutlined />}
            onClick={() => window.open('/api/v1/openapi.json', '_blank', 'noopener,noreferrer')}
          >
            下载 JSON
          </Button>
          <Button
            icon={<DownloadOutlined />}
            onClick={() => window.open('/api/v1/openapi.yaml', '_blank', 'noopener,noreferrer')}
          >
            下载 YAML
          </Button>
          <Button
            type="primary"
            icon={<ExportOutlined />}
            onClick={() => window.open('/api/v1/docs', '_blank', 'noopener,noreferrer')}
          >
            打开独立文档页
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        {doc?.info?.description && (
          <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
            {doc.info.description}
          </Typography.Text>
        )}
        <Space wrap>
          <Select
            allowClear
            style={{ width: 200 }}
            placeholder="按功能域分组筛选"
            value={selectedTag || undefined}
            onChange={(v) => setSelectedTag(v || '')}
            options={tagOptions}
          />
          <Select
            allowClear
            style={{ width: 130 }}
            placeholder="HTTP 方法"
            value={selectedMethod || undefined}
            onChange={(v) => setSelectedMethod(v || '')}
            options={['get', 'post', 'put', 'patch', 'delete'].map((m) => ({
              value: m,
              label: m.toUpperCase()
            }))}
          />
          <Input
            allowClear
            prefix={<SearchOutlined />}
            style={{ width: 280 }}
            placeholder="搜索路径、摘要或 operationId"
            value={keyword}
            onChange={(e) => setKeyword(e.target.value)}
          />
        </Space>

        {filtered.length === 0 ? (
          <Empty description="没有匹配的 API 端点" />
        ) : (
          <Collapse
            size="small"
            items={filtered.map((ep) => ({
              key: ep.key,
              label: (
                <Space size={8} wrap>
                  <Tag color={METHOD_COLOR[ep.method] || 'default'} style={{ margin: 0, minWidth: 58, textAlign: 'center' }}>
                    {ep.method.toUpperCase()}
                  </Tag>
                  <span className="qs-mono" style={{ fontWeight: 600 }}>
                    /api/v1{ep.path}
                  </span>
                  <span>{ep.summary}</span>
                  <Tag style={{ margin: 0 }}>{ep.tag}</Tag>
                </Space>
              ),
              extra: (
                <Button
                  size="small"
                  icon={<CopyOutlined />}
                  onClick={(e) => {
                    e.stopPropagation();
                    void copyCurl(ep);
                  }}
                >
                  复制 curl
                </Button>
              ),
              children: (
                <Space direction="vertical" size={8} style={{ width: '100%' }}>
                  <Space wrap size={16}>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      Operation ID：<span className="qs-mono">{ep.operationId || '-'}</span>
                    </Typography.Text>
                    {ep.description && (
                      <Typography.Text style={{ fontSize: 12 }}>{ep.description}</Typography.Text>
                    )}
                  </Space>
                  {ep.parameters && ep.parameters.length > 0 && (
                    <div>
                      <Typography.Text strong style={{ fontSize: 12 }}>
                        路径参数：
                      </Typography.Text>
                      <Space wrap size={6} style={{ marginLeft: 8 }}>
                        {ep.parameters.map((pm) => (
                          <Tag key={pm.name} color="blue" style={{ margin: 0 }}>
                            {pm.name} ({pm.in} · {pm.schema?.type || 'string'})
                          </Tag>
                        ))}
                      </Space>
                    </div>
                  )}
                  {ep.responses && (
                    <div>
                      <Typography.Text strong style={{ fontSize: 12 }}>
                        响应码：
                      </Typography.Text>
                      <Space wrap size={6} style={{ marginLeft: 8 }}>
                        {Object.entries(ep.responses).map(([code, r]) => (
                          <Tag key={code} color={code.startsWith('2') ? 'success' : 'warning'} style={{ margin: 0 }}>
                            {code}: {r.description}
                          </Tag>
                        ))}
                      </Space>
                    </div>
                  )}
                </Space>
              )
            }))}
          />
        )}
      </Space>
    </Card>
  );
};
