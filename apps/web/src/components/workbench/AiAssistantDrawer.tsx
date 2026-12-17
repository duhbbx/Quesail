import React, { useEffect, useState } from 'react';
import { Button, Drawer, Form, Input, InputNumber, Space, Tag, Typography, message } from 'antd';
import {
  BugOutlined,
  CodeOutlined,
  InfoCircleOutlined,
  PlusOutlined,
  RobotOutlined,
  SendOutlined,
  SettingOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AiChatRequest, AssetItem } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

interface ChatMsg {
  id: string;
  role: 'user' | 'assistant';
  text: string;
  suggestedSql?: string;
  provider?: string;
}

interface AiAssistantDrawerProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  database?: string;
  currentSql: string;
  schemaSummary: string;
  onInsertSql: (sql: string) => void;
  onOpenInNewTab: (sql: string, title?: string) => void;
}

export const AiAssistantDrawer: React.FC<AiAssistantDrawerProps> = ({
  open,
  onClose,
  asset,
  database,
  currentSql,
  schemaSummary,
  onInsertSql,
  onOpenInNewTab
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const [prompt, setPrompt] = useState('');
  const [loading, setLoading] = useState(false);
  const [showConfig, setShowConfig] = useState(false);
  const [canConfigureFromApi, setCanConfigureFromApi] = useState<boolean | undefined>(undefined);
  const [providerName, setProviderName] = useState('quesail-builtin-copilot');
  const [cfgBaseUrl, setCfgBaseUrl] = useState('');
  const [cfgModel, setCfgModel] = useState('gpt-4o-mini');
  const [cfgApiKey, setCfgApiKey] = useState('');
  const [cfgTemp, setCfgTemp] = useState(0.2);
  const [hasApiKey, setHasApiKey] = useState(false);

  const [messages, setMessages] = useState<ChatMsg[]>([
    {
      id: 'welcome',
      role: 'assistant',
      provider: 'quesail-copilot',
      text: '你好，我是 Quesail AI SQL 助手。可以结合当前连接的表结构为你生成 SQL、解释语句、给出索引优化建议或诊断 SQL 报错。'
    }
  ]);

  useEffect(() => {
    if (open) {
      api
        .getAiConfig()
        .then((cfg) => {
          setCanConfigureFromApi(cfg.canConfigure);
          setCfgBaseUrl(cfg.baseUrl || '');
          setCfgModel(cfg.model || 'gpt-4o-mini');
          setCfgTemp(cfg.temperature ?? 0.2);
          setHasApiKey(cfg.hasApiKey);
          setProviderName(cfg.hasApiKey || cfg.baseUrl ? cfg.model : 'quesail-builtin-copilot');
        })
        .catch(() => {
          // ignore
        });
    }
  }, [open]);

  const sendRequest = async (mode: AiChatRequest['mode'], customPrompt?: string) => {
    const userText = (customPrompt ?? prompt).trim();
    if (!userText && mode === 'chat') return;
    const displayLabel =
      userText ||
      (mode === 'optimize'
        ? '请审查并优化当前编辑器 SQL'
        : mode === 'explain'
        ? '请解释当前 SQL 的语义与性能影响'
        : '请诊断当前 SQL 的报错并给出修复建议');

    setMessages((prev) => [...prev, { id: `u-${Date.now()}`, role: 'user', text: displayLabel }]);
    if (!customPrompt) setPrompt('');
    setLoading(true);
    try {
      const res = await api.aiChat({
        assetId: asset?.id,
        database,
        mode,
        prompt: displayLabel,
        currentSql,
        schemaSummary
      });
      setMessages((prev) => [
        ...prev,
        {
          id: `a-${Date.now()}`,
          role: 'assistant',
          text: res.reply,
          suggestedSql: res.suggestedSql,
          provider: res.provider
        }
      ]);
      setProviderName(res.provider);
    } catch (err) {
      showErrorModal({ key: 'ai-chat-request', title: 'AI SQL 助手请求失败', error: err, asset });
    } finally {
      setLoading(false);
    }
  };

  const handleSaveConfig = async () => {
    try {
      const res = await api.saveAiConfig({
        provider: 'openai-compatible',
        baseUrl: cfgBaseUrl,
        model: cfgModel,
        apiKey: cfgApiKey || undefined,
        temperature: cfgTemp
      });
      setHasApiKey(res.hasApiKey);
      setCfgApiKey('');
      setShowConfig(false);
      message.success('AI 模型配置已加密保存（仅服务端 Vault 保存 API Key）');
    } catch (err) {
      showErrorModal({ key: 'ai-save-config', title: '保存 AI 模型配置失败', error: err });
    }
  };

  const canConfigure =
    canConfigureFromApi ?? (hasCapability('settings:manage') || hasCapability('ai:configure'));

  return (
    <Drawer
      title={
        <Space>
          <RobotOutlined style={{ color: c.accent }} />
          <span>AI SQL 助手</span>
          <Tag style={{ margin: 0, fontSize: 10.5 }}>{providerName}</Tag>
        </Space>
      }
      width={480}
      open={open}
      onClose={onClose}
      extra={
        canConfigure ? (
          <Button size="small" icon={<SettingOutlined />} onClick={() => setShowConfig((s) => !s)}>
            模型配置
          </Button>
        ) : (
          <Tag style={{ margin: 0 }}>仅管理员可配置</Tag>
        )
      }
    >
      <div style={{ display: 'flex', flexDirection: 'column', height: '100%', gap: 10 }}>
        {canConfigure && showConfig && (
          <div
            style={{
              padding: 10,
              border: `1px solid ${c.borderSubtle}`,
              background: c.bgSubtle
            }}
          >
            <Form layout="vertical" size="small">
              <Form.Item label="OpenAI 兼容接口地址 (如 DeepSeek / 通义 / 本地 Ollama)">
                <Input
                  placeholder="https://api.openai.com/v1 或 http://host.docker.internal:11434/v1"
                  value={cfgBaseUrl}
                  onChange={(e) => setCfgBaseUrl(e.target.value)}
                />
              </Form.Item>
              <Space style={{ width: '100%' }}>
                <Form.Item label="模型名" style={{ flex: 1 }}>
                  <Input value={cfgModel} onChange={(e) => setCfgModel(e.target.value)} />
                </Form.Item>
                <Form.Item label="Temperature">
                  <InputNumber min={0} max={1.5} step={0.1} value={cfgTemp} onChange={(v) => setCfgTemp(Number(v ?? 0.2))} />
                </Form.Item>
              </Space>
              <Form.Item label={hasApiKey ? 'API Key (已加密保存，留空保持不变)' : 'API Key'}>
                <Input.Password
                  placeholder="sk-..."
                  value={cfgApiKey}
                  onChange={(e) => setCfgApiKey(e.target.value)}
                />
              </Form.Item>
              <Button type="primary" size="small" onClick={() => void handleSaveConfig()}>
                加密保存配置
              </Button>
            </Form>
          </div>
        )}

        {/* Quick Copilot Actions */}
        <Space wrap size={6}>
          <Button size="small" icon={<ThunderboltOutlined />} onClick={() => void sendRequest('optimize')}>
            SQL 审查优化
          </Button>
          <Button size="small" icon={<InfoCircleOutlined />} onClick={() => void sendRequest('explain')}>
            解释当前 SQL
          </Button>
          <Button size="small" icon={<BugOutlined />} onClick={() => void sendRequest('fix_error')}>
            诊断修复
          </Button>
        </Space>

        {/* Chat History */}
        <div style={{ flex: 1, minHeight: 0, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 10 }}>
          {messages.map((m) => (
            <div
              key={m.id}
              style={{
                padding: 10,
                border: `1px solid ${m.role === 'user' ? c.accentBorder : c.borderSubtle}`,
                background: m.role === 'user' ? c.accentSoft : c.bgSubtle
              }}
            >
              <div style={{ fontSize: 11, color: c.textMuted, marginBottom: 4 }}>
                {m.role === 'user' ? '我' : `Quesail Copilot (${m.provider || 'assistant'})`}
              </div>
              <div style={{ whiteSpace: 'pre-wrap', fontSize: 12.5, lineHeight: 1.6, color: c.textPrimary }}>
                {m.text}
              </div>
              {m.suggestedSql && (
                <div style={{ marginTop: 8 }}>
                  <div style={{ height: 140, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                    <CodeMirrorEditor value={m.suggestedSql} language="sql" dialect={asset?.driverKey} readOnly />
                  </div>
                  <Space size={6} style={{ marginTop: 6 }}>
                    <Button size="small" icon={<CodeOutlined />} onClick={() => onInsertSql(m.suggestedSql!)}>
                      插入当前编辑器
                    </Button>
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlusOutlined />}
                      onClick={() => onOpenInNewTab(m.suggestedSql!, 'AI 生成查询')}
                    >
                      新建查询页打开
                    </Button>
                  </Space>
                </div>
              )}
            </div>
          ))}
        </div>

        {/* Prompt Composer */}
        <div style={{ display: 'flex', gap: 6, flexShrink: 0 }}>
          <Input.TextArea
            rows={2}
            placeholder="描述需求（如：按天统计 orders 表金额最高的客户 Top 10）..."
            value={prompt}
            onChange={(e) => setPrompt(e.target.value)}
            onKeyDown={(e) => {
              if ((e.metaKey || e.ctrlKey) && e.key === 'Enter') {
                e.preventDefault();
                void sendRequest('generate_sql');
              }
            }}
          />
          <Button
            type="primary"
            icon={<SendOutlined />}
            loading={loading}
            onClick={() => void sendRequest('generate_sql')}
            style={{ height: 'auto' }}
          >
            发送
          </Button>
        </div>
        <Typography.Text type="secondary" style={{ fontSize: 11 }}>
          当前上下文：{asset?.assetName || '未选连接'} ({asset?.driverKey || 'sql'}) · ⌘/Ctrl+Enter 发送
        </Typography.Text>
      </div>
    </Drawer>
  );
};
