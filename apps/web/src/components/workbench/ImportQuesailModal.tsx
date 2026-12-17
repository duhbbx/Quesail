import React, { useMemo, useRef, useState } from 'react';
import { Alert, Button, Checkbox, Input, Modal, Space, Tag, Typography, message } from 'antd';
import { FileAddOutlined, ImportOutlined, SafetyOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { QuesailImportConnectionInput, QuesailImportGroupInput } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface ParsedPreview {
  groups: QuesailImportGroupInput[];
  connections: QuesailImportConnectionInput[];
  error?: string;
}

function parseQuesailJson(raw: string): ParsedPreview {
  const trimmed = raw.trim();
  if (!trimmed) {
    return { groups: [], connections: [] };
  }
  try {
    const doc = JSON.parse(trimmed) as unknown;
    let rawGroups: unknown[] = [];
    let rawConns: unknown[] = [];

    if (Array.isArray(doc)) {
      rawConns = doc;
    } else if (doc && typeof doc === 'object') {
      const obj = doc as Record<string, unknown>;
      rawGroups = Array.isArray(obj.groups) ? obj.groups : [];
      rawConns = Array.isArray(obj.connections) ? obj.connections : [];
    } else {
      return { groups: [], connections: [], error: 'JSON 根节点必须是对象或连接数组' };
    }

    const groups: QuesailImportGroupInput[] = rawGroups
      .filter((g): g is Record<string, unknown> => Boolean(g && typeof g === 'object'))
      .map((g) => ({
        id: String(g.id ?? '').trim(),
        name: String(g.name ?? g.id ?? '').trim()
      }))
      .filter((g) => g.id || g.name);

    const connections: QuesailImportConnectionInput[] = rawConns
      .filter((c): c is Record<string, unknown> => Boolean(c && typeof c === 'object'))
      .map((c) => ({
        id: c.id ? String(c.id) : undefined,
        groupId: c.groupId ? String(c.groupId) : undefined,
        name: String(c.name ?? '').trim(),
        driver: String(c.driver ?? 'postgresql').trim(),
        host: c.host ? String(c.host) : '',
        port: typeof c.port === 'number' ? c.port : Number(c.port || 0),
        database: c.database ? String(c.database) : undefined,
        user: c.user ? String(c.user) : undefined,
        environment: c.environment ? String(c.environment) : undefined,
        readOnly: Boolean(c.readOnly)
      }))
      .filter((c) => Boolean(c.name));

    if (connections.length === 0) {
      return { groups, connections: [], error: '未解析到有效的连接配置 (connections)' };
    }
    return { groups, connections };
  } catch (err) {
    return {
      groups: [],
      connections: [],
      error: err instanceof Error ? `JSON 解析失败: ${err.message}` : 'JSON 格式无效'
    };
  }
}

export const ImportQuesailModal: React.FC = () => {
  const { importModalOpen, setImportModalOpen, refreshAssets, refreshProjects, themeSpec } = useApp();
  const fileInputRef = useRef<HTMLInputElement>(null);

  const [rawJson, setRawJson] = useState('');
  const [rewriteLocalhost, setRewriteLocalhost] = useState(true);
  const [importing, setImporting] = useState(false);

  const preview = useMemo(() => parseQuesailJson(rawJson), [rawJson]);

  const handleFileChange = async (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    if (file.size > 4 * 1024 * 1024) {
      showErrorModal({ key: 'import-file-too-large', title: '文件超出大小限制', error: '文件过大，请选择小于 4MB 的 connections.json' });
      return;
    }
    try {
      const text = await file.text();
      setRawJson(text);
    } catch {
      showErrorModal({ key: 'import-read-failed', title: '读取本地文件失败', error: '无法读取所选文件内容，请确认文件可读后重试' });
    }
  };

  const handleClose = () => {
    if (importing) return;
    setImportModalOpen(false);
  };

  const handleImport = async () => {
    if (preview.error || preview.connections.length === 0) {
      message.warning(preview.error || '请先选择或粘贴 connections.json 内容');
      return;
    }
    setImporting(true);
    try {
      const res = await api.importQuesailConnections({
        groups: preview.groups,
        connections: preview.connections,
        rewriteLocalhostToDockerHost: rewriteLocalhost
      });
      await Promise.all([refreshAssets(), refreshProjects()]);
      message.success(
        `导入完成：新增 ${res.importedAssets} 个连接、${res.importedProjects} 个分组${
          res.skippedAssets > 0 ? `（跳过 ${res.skippedAssets} 个同名连接）` : ''
        }`
      );
      setRawJson('');
      setImportModalOpen(false);
    } catch (err) {
      showErrorModal({ key: 'import-quesail-submit', title: '导入 Quesail 连接失败', error: err });
    } finally {
      setImporting(false);
    }
  };

  return (
    <Modal
      title={
        <Space size={8}>
          <ImportOutlined style={{ color: themeSpec.colors.accent }} />
          <span>导入本地 Quesail 连接 (connections.json)</span>
        </Space>
      }
      open={importModalOpen}
      onCancel={handleClose}
      onOk={() => void handleImport()}
      okText="开始导入"
      cancelText="取消"
      confirmLoading={importing}
      okButtonProps={{ disabled: Boolean(preview.error) || preview.connections.length === 0 }}
      width={660}
      destroyOnClose
    >
      <Space direction="vertical" style={{ width: '100%' }} size={12}>
        <Alert
          type="info"
          showIcon
          icon={<SafetyOutlined />}
          message="安全说明：导入流程严格不读取、不传输也不保存本地数据库或 SSH 密码/私钥；导入后可在“后台管理 → 资产管理”或右键“编辑连接 / 填写密码”中按需配置凭据。"
        />

        <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
          <Space size={8}>
            <input
              ref={fileInputRef}
              type="file"
              accept=".json,application/json"
              style={{ display: 'none' }}
              onChange={(e) => void handleFileChange(e)}
            />
            <Button icon={<FileAddOutlined />} onClick={() => fileInputRef.current?.click()}>
              选择 connections.json 文件
            </Button>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              或直接在下方粘贴 JSON 内容
            </Typography.Text>
          </Space>

          <Checkbox checked={rewriteLocalhost} onChange={(e) => setRewriteLocalhost(e.target.checked)}>
            自动将 127.0.0.1 / localhost 映射为 host.docker.internal
          </Checkbox>
        </div>

        <Input.TextArea
          className="qs-mono"
          rows={9}
          value={rawJson}
          onChange={(e) => setRawJson(e.target.value)}
          placeholder={`{\n  "version": 3,\n  "groups": [{ "id": "grp-core", "name": "核心业务库" }],\n  "connections": [\n    { "id": "conn-1", "groupId": "grp-core", "name": "local-pg", "driver": "postgresql", "host": "127.0.0.1", "port": 5432, "database": "app", "user": "postgres", "environment": "dev" }\n  ]\n}`}
          style={{ fontSize: 12 }}
        />

        {preview.error && <Alert type="error" showIcon message={preview.error} />}

        {!preview.error && preview.connections.length > 0 && (
          <div
            style={{
              padding: '8px 10px',
              borderRadius: 6,
              background: themeSpec.colors.bgSubtle,
              border: `1px solid ${themeSpec.colors.borderSubtle}`,
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              flexWrap: 'wrap',
              gap: 8
            }}
          >
            <Space size={8} wrap>
              <Tag color="blue">分组 {preview.groups.length} 个</Tag>
              <Tag color="green">连接 {preview.connections.length} 个</Tag>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                示例：{preview.connections.slice(0, 3).map((c) => `${c.name} (${c.driver})`).join('、')}
                {preview.connections.length > 3 ? ` 等` : ''}
              </Typography.Text>
            </Space>
          </div>
        )}
      </Space>
    </Modal>
  );
};
