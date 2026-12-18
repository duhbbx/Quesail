import React, { useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Divider,
  Form,
  Input,
  Row,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { PlayCircleOutlined, SaveOutlined, SyncOutlined } from '@ant-design/icons';
import {
  enterpriseNextApi,
  type EnterpriseSSOConfig,
  type OrgSyncRunItem
} from '../../api/enterpriseNextClient';
import { showErrorModal } from '../ErrorDialog';

const SAMPLE_SYNC_JSON = JSON.stringify(
  [
    { username: 'zhangsan', displayName: '张三', email: 'zhangsan@corp.io', departments: ['dba'], status: 'active' },
    { username: 'former_emp', displayName: '离职测试', departments: ['dev'], status: 'offboarded' }
  ],
  null,
  2
);

export const EnterpriseSsoOrgSyncPanel: React.FC = () => {
  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const [syncing, setSyncing] = useState(false);
  const [cfg, setCfg] = useState<EnterpriseSSOConfig | null>(null);
  const [runs, setRuns] = useState<OrgSyncRunItem[]>([]);
  const [syncProvider, setSyncProvider] = useState<'feishu' | 'dingtalk' | 'wecom'>('feishu');
  const [syncPayloadText, setSyncPayloadText] = useState(SAMPLE_SYNC_JSON);

  const loadAll = async () => {
    setLoading(true);
    try {
      const [cRes, rRes] = await Promise.all([
        enterpriseNextApi.getEnterpriseSSOConfig(),
        enterpriseNextApi.listOrgSyncRuns()
      ]);
      setCfg(cRes.config);
      setRuns(rRes.items || []);
    } catch (e: unknown) {
      showErrorModal({ title: '加载企业 IM SSO 与组织同步配置失败', error: e });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadAll();
  }, []);

  const handleSave = async () => {
    if (!cfg) return;
    setSaving(true);
    try {
      const res = await enterpriseNextApi.saveEnterpriseSSOConfig(cfg);
      setCfg(res.config);
      message.success('企业 IM 扫码 SSO、SAML 2.0 与组织同步策略已保存');
    } catch (e: unknown) {
      showErrorModal({ title: '保存企业 SSO 配置失败', error: e });
    } finally {
      setSaving(false);
    }
  };

  const handleRunSync = async () => {
    setSyncing(true);
    try {
      const members = JSON.parse(syncPayloadText) as Array<{
        username: string;
        displayName?: string;
        email?: string;
        departments?: string[];
        status: 'active' | 'offboarded';
      }>;
      const res = await enterpriseNextApi.runOrgSync({ provider: syncProvider, members });
      setRuns((prev) => [res.run, ...prev]);
      message.success(
        `同步完成：新建 ${res.run.createdUsers}，禁用离职 ${res.run.disabledUsers}，回收授权 ${res.run.revokedGrants}`
      );
    } catch (e: unknown) {
      showErrorModal({ title: '执行组织架构同步失败', error: e });
    } finally {
      setSyncing(false);
    }
  };

  if (!cfg) {
    return <Card loading={loading} size="small" title="国内 IM 扫码 / SAML 2.0 / 组织同步" />;
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Row gutter={12}>
        <Col xs={24} md={8}>
          <Card
            size="small"
            title="飞书扫码登录 (Feishu)"
            extra={
              <Switch
                size="small"
                checked={cfg.feishu.enabled}
                onChange={(v) => setCfg({ ...cfg, feishu: { ...cfg.feishu, enabled: v } })}
              />
            }
          >
            <Form layout="vertical" size="small">
              <Form.Item label="App ID">
                <Input
                  value={cfg.feishu.appId}
                  onChange={(e) => setCfg({ ...cfg, feishu: { ...cfg.feishu, appId: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="App Secret">
                <Input.Password
                  value={cfg.feishu.appSecret || ''}
                  onChange={(e) => setCfg({ ...cfg, feishu: { ...cfg.feishu, appSecret: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="回调 Redirect URI">
                <Input
                  value={cfg.feishu.redirectUri}
                  placeholder={`${window.location.origin}/login?im_provider=feishu`}
                  onChange={(e) => setCfg({ ...cfg, feishu: { ...cfg.feishu, redirectUri: e.target.value } })}
                />
              </Form.Item>
            </Form>
          </Card>
        </Col>

        <Col xs={24} md={8}>
          <Card
            size="small"
            title="钉钉扫码登录 (DingTalk)"
            extra={
              <Switch
                size="small"
                checked={cfg.dingtalk.enabled}
                onChange={(v) => setCfg({ ...cfg, dingtalk: { ...cfg.dingtalk, enabled: v } })}
              />
            }
          >
            <Form layout="vertical" size="small">
              <Form.Item label="AppKey / Client ID">
                <Input
                  value={cfg.dingtalk.appId}
                  onChange={(e) => setCfg({ ...cfg, dingtalk: { ...cfg.dingtalk, appId: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="AppSecret">
                <Input.Password
                  value={cfg.dingtalk.appSecret || ''}
                  onChange={(e) => setCfg({ ...cfg, dingtalk: { ...cfg.dingtalk, appSecret: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="回调 Redirect URI">
                <Input
                  value={cfg.dingtalk.redirectUri}
                  placeholder={`${window.location.origin}/login?im_provider=dingtalk`}
                  onChange={(e) => setCfg({ ...cfg, dingtalk: { ...cfg.dingtalk, redirectUri: e.target.value } })}
                />
              </Form.Item>
            </Form>
          </Card>
        </Col>

        <Col xs={24} md={8}>
          <Card
            size="small"
            title="企业微信扫码 (WeCom)"
            extra={
              <Switch
                size="small"
                checked={cfg.wecom.enabled}
                onChange={(v) => setCfg({ ...cfg, wecom: { ...cfg.wecom, enabled: v } })}
              />
            }
          >
            <Form layout="vertical" size="small">
              <Form.Item label="CorpID">
                <Input
                  value={cfg.wecom.corpId}
                  onChange={(e) => setCfg({ ...cfg, wecom: { ...cfg.wecom, corpId: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="AgentID">
                <Input
                  value={cfg.wecom.agentId}
                  onChange={(e) => setCfg({ ...cfg, wecom: { ...cfg.wecom, agentId: e.target.value } })}
                />
              </Form.Item>
              <Form.Item label="Secret">
                <Input.Password
                  value={cfg.wecom.appSecret || ''}
                  onChange={(e) => setCfg({ ...cfg, wecom: { ...cfg.wecom, appSecret: e.target.value } })}
                />
              </Form.Item>
            </Form>
          </Card>
        </Col>
      </Row>

      <Card
        size="small"
        title="SAML 2.0 企业身份联邦与组织架构自动回收"
        extra={
          <Space>
            <Switch
              size="small"
              checked={cfg.saml.enabled}
              onChange={(v) => setCfg({ ...cfg, saml: { ...cfg.saml, enabled: v } })}
            />
            <Typography.Text style={{ fontSize: 12 }}>启用 SAML 2.0</Typography.Text>
            <Button type="primary" size="small" icon={<SaveOutlined />} loading={saving} onClick={handleSave}>
              保存全部企业 SSO 配置
            </Button>
          </Space>
        }
      >
        <Row gutter={12}>
          <Col xs={24} md={8}>
            <Typography.Text style={{ fontSize: 12 }}>IdP SSO URL</Typography.Text>
            <Input
              size="small"
              value={cfg.saml.idpSsoUrl}
              onChange={(e) => setCfg({ ...cfg, saml: { ...cfg.saml, idpSsoUrl: e.target.value } })}
            />
          </Col>
          <Col xs={24} md={8}>
            <Typography.Text style={{ fontSize: 12 }}>SP Entity ID</Typography.Text>
            <Input
              size="small"
              value={cfg.saml.spEntityId}
              onChange={(e) => setCfg({ ...cfg, saml: { ...cfg.saml, spEntityId: e.target.value } })}
            />
          </Col>
          <Col xs={24} md={8}>
            <Typography.Text style={{ fontSize: 12 }}>部门/组属性名 (Group Attribute)</Typography.Text>
            <Input
              size="small"
              value={cfg.saml.groupAttribute}
              onChange={(e) => setCfg({ ...cfg, saml: { ...cfg.saml, groupAttribute: e.target.value } })}
            />
          </Col>
        </Row>
        <Space wrap style={{ marginTop: 10 }}>
          <Space size={6}>
            <Switch
              size="small"
              checked={cfg.orgSync.autoCreateUsers}
              onChange={(v) => setCfg({ ...cfg, orgSync: { ...cfg.orgSync, autoCreateUsers: v } })}
            />
            <Typography.Text style={{ fontSize: 12 }}>新员工自动建号与部门角色映射</Typography.Text>
          </Space>
          <Space size={6}>
            <Switch
              size="small"
              checked={cfg.orgSync.autoRevokeGrantsOnOffboard}
              onChange={(v) => setCfg({ ...cfg, orgSync: { ...cfg.orgSync, autoRevokeGrantsOnOffboard: v } })}
            />
            <Typography.Text style={{ fontSize: 12 }}>员工离职自动禁用账号、清空库授权与活跃提权会话</Typography.Text>
          </Space>
          <Button size="small" onClick={() => window.open('/api/v1/auth/saml/metadata', '_blank')}>
            查看 SAML SP Metadata XML
          </Button>
        </Space>

        <Divider style={{ margin: '12px 0' }} />

        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          <Alert
            type="info"
            showIcon
            message="立即触发组织架构增量同步 (含离职自动权限回收校验)"
          />
          <Space>
            <Select
              size="small"
              style={{ width: 140 }}
              value={syncProvider}
              onChange={setSyncProvider}
              options={[
                { label: '飞书通讯录', value: 'feishu' },
                { label: '钉钉通讯录', value: 'dingtalk' },
                { label: '企业微信通讯录', value: 'wecom' }
              ]}
            />
            <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={syncing} onClick={handleRunSync}>
              执行组织架构同步
            </Button>
            <Button size="small" icon={<SyncOutlined />} onClick={() => void loadAll()}>
              刷新记录
            </Button>
          </Space>
          <Input.TextArea rows={4} value={syncPayloadText} onChange={(e) => setSyncPayloadText(e.target.value)} />

          <Table
            size="small"
            pagination={{ pageSize: 5 }}
            rowKey="id"
            dataSource={runs}
            columns={[
              { title: '数据源', dataIndex: 'provider', width: 90, render: (v: string) => <Tag color="blue">{v}</Tag> },
              { title: '拉取人数', dataIndex: 'totalFetched', width: 85 },
              { title: '新建/更新', render: (_, r) => `${r.createdUsers} / ${r.updatedUsers}`, width: 95 },
              { title: '离职禁用', dataIndex: 'disabledUsers', width: 85 },
              { title: '回收库授权', dataIndex: 'revokedGrants', width: 95 },
              { title: '终止提权会话', dataIndex: 'revokedSessions', width: 110 },
              { title: '回收详情', dataIndex: 'detail', ellipsis: true }
            ]}
          />
        </Space>
      </Card>
    </Space>
  );
};
