import React, { useCallback, useEffect, useState } from 'react';
import { Alert, Button, Card, Form, Input, Segmented, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { KeyOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import type { MfaSetupResponse, MfaStatusResponse } from '../types/api';
import { PreferencesPanel } from '../components/admin/PreferencesPanel';
import { showErrorModal } from '../components/ErrorDialog';
import { KEYMAP_PRESETS, getKeymapPreset, setKeymapPreset, type KeymapPresetId } from '../utils/keymapPresets';
import { getDefaultContinueOnError, setDefaultContinueOnError } from '../utils/queryExecPrefs';
import { useI18n } from '../i18n';

export const PreferencesPage: React.FC = () => {
  const { t } = useI18n();
  const [keymapId, setKeymapId] = useState<KeymapPresetId>(() => getKeymapPreset());
  const [continueOnError, setContinueOnError] = useState<boolean>(() => getDefaultContinueOnError());
  const [mfaStatus, setMfaStatus] = useState<MfaStatusResponse | null>(null);
  const [mfaSetup, setMfaSetup] = useState<MfaSetupResponse | null>(null);
  const [mfaCode, setMfaCode] = useState('');
  const [mfaDisableCode, setMfaDisableCode] = useState('');
  const [loadingMfa, setLoadingMfa] = useState(false);

  const loadMfaStatus = useCallback(async () => {
    try {
      const st = await api.getMfaStatus();
      setMfaStatus(st);
    } catch {
      // ignore
    }
  }, []);

  useEffect(() => {
    void loadMfaStatus();
  }, [loadMfaStatus]);

  return (
    <div style={{ maxWidth: 1200, margin: '0 auto', width: '100%', display: 'flex', flexDirection: 'column', gap: 16 }}>
      <PreferencesPanel />

      <Card
        size="small"
        title={t('pref.continueOnErrorTitle')}
        extra={
          <Switch
            checked={continueOnError}
            onChange={(checked) => {
              setContinueOnError(checked);
              setDefaultContinueOnError(checked);
              message.success(checked ? '已开启默认遇错继续执行' : '已关闭默认遇错继续执行');
            }}
          />
        }
      >
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          {t('pref.continueOnErrorDesc')}
        </Typography.Text>
      </Card>

      <Card
        size="small"
        title={
          <Space size={8}>
            <KeyOutlined />
            <span>{t('pref.keymapTitle')}</span>
            <Tag color="blue">{KEYMAP_PRESETS[keymapId].label}</Tag>
          </Space>
        }
        extra={
          <Segmented
            size="small"
            value={keymapId}
            onChange={(val) => {
              const next = val as KeymapPresetId;
              setKeymapId(next);
              setKeymapPreset(next);
              message.success(`已切换为 ${KEYMAP_PRESETS[next].label} 快捷键方案`);
            }}
            options={Object.values(KEYMAP_PRESETS).map((p) => ({ value: p.id, label: p.label }))}
          />
        }
      >
        <Typography.Paragraph type="secondary" style={{ fontSize: 12, marginBottom: 10 }}>
          {KEYMAP_PRESETS[keymapId].description}（保存于当前浏览器并即时生效于已打开的 SQL 编辑器）
        </Typography.Paragraph>
        <Table
          size="small"
          pagination={false}
          rowKey="action"
          dataSource={[
            { action: '运行查询 / 选中语句', shortcut: KEYMAP_PRESETS[keymapId].run },
            { action: '格式化 SQL', shortcut: KEYMAP_PRESETS[keymapId].format },
            { action: '切换单行注释', shortcut: KEYMAP_PRESETS[keymapId].comment },
            { action: '向下复制当前行', shortcut: KEYMAP_PRESETS[keymapId].duplicateLine },
            { action: '跳转到对象定义', shortcut: KEYMAP_PRESETS[keymapId].gotoDef }
          ]}
          columns={[
            { title: '操作', dataIndex: 'action' },
            {
              title: '快捷键',
              dataIndex: 'shortcut',
              render: (v: string) => <Tag className="qs-mono">{v}</Tag>
            }
          ]}
        />
      </Card>

      <Card
        size="small"
        title={
          <Space size={8}>
            <SafetyCertificateOutlined />
            <span>{t('pref.mfaTitle')}</span>
            <Tag color={mfaStatus?.enabled ? 'green' : 'default'}>
              {mfaStatus?.enabled ? '已启用' : '未启用'}
            </Tag>
          </Space>
        }
      >
        <Space direction="vertical" size={12} style={{ width: '100%' }}>
          <Alert
            type="info"
            showIcon
            message="开启 TOTP 动态口令后，当平台启用「敏感操作二次 MFA 校验」时，审批/执行生产变更工单或激活紧急通道均支持通过手机验证器快速二次确认。"
          />
          {!mfaStatus?.enabled ? (
            <Space direction="vertical" size={10} style={{ width: '100%' }}>
              <Button
                type="primary"
                loading={loadingMfa}
                onClick={async () => {
                  setLoadingMfa(true);
                  try {
                    const res = await api.setupMfa();
                    setMfaSetup(res);
                  } catch (err) {
                    showErrorModal({ key: 'pref-mfa-setup', title: '初始化 MFA 失败', error: err });
                  } finally {
                    setLoadingMfa(false);
                  }
                }}
              >
                生成 TOTP 绑定密钥
              </Button>
              {mfaSetup && (
                <Card size="small" type="inner" title="请使用 Google Authenticator / 飞书 / 1Password 扫码或录入密钥">
                  <Space direction="vertical" size={8} style={{ width: '100%' }}>
                    <Typography.Text copyable className="qs-mono">
                      密钥 Secret：{mfaSetup.secret}
                    </Typography.Text>
                    <Typography.Text copyable type="secondary" className="qs-mono" style={{ fontSize: 12 }}>
                      {mfaSetup.otpauthUrl}
                    </Typography.Text>
                    <Space>
                      <Input
                        style={{ width: 160 }}
                        maxLength={6}
                        className="qs-mono"
                        placeholder="输入 6 位验证码"
                        value={mfaCode}
                        onChange={(e) => setMfaCode(e.target.value.replace(/\D/g, '').slice(0, 6))}
                      />
                      <Button
                        type="primary"
                        loading={loadingMfa}
                        onClick={async () => {
                          setLoadingMfa(true);
                          try {
                            await api.verifyMfa(mfaCode.trim());
                            message.success('MFA 二次验证已启用');
                            setMfaSetup(null);
                            setMfaCode('');
                            await loadMfaStatus();
                          } catch (err) {
                            showErrorModal({ key: 'pref-mfa-verify', title: '校验 MFA 动态码失败', error: err });
                          } finally {
                            setLoadingMfa(false);
                          }
                        }}
                      >
                        校验并启用
                      </Button>
                    </Space>
                  </Space>
                </Card>
              )}
            </Space>
          ) : (
            <Form layout="inline">
              <Form.Item label="停用前核验 6 位动态码">
                <Input
                  style={{ width: 160 }}
                  maxLength={6}
                  className="qs-mono"
                  placeholder="6 位数字"
                  value={mfaDisableCode}
                  onChange={(e) => setMfaDisableCode(e.target.value.replace(/\D/g, '').slice(0, 6))}
                />
              </Form.Item>
              <Form.Item>
                <Button
                  danger
                  loading={loadingMfa}
                  onClick={async () => {
                    setLoadingMfa(true);
                    try {
                      await api.disableMfa(mfaDisableCode.trim());
                      message.success('MFA 已停用');
                      setMfaDisableCode('');
                      await loadMfaStatus();
                    } catch (err) {
                      showErrorModal({ key: 'pref-mfa-disable', title: '停用 MFA 失败', error: err });
                    } finally {
                      setLoadingMfa(false);
                    }
                  }}
                >
                  停用个人 MFA
                </Button>
              </Form.Item>
            </Form>
          )}
        </Space>
      </Card>
    </div>
  );
};
