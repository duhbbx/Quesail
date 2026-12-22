import React, { useEffect, useState } from 'react';
import { Alert, Button, Card, Input, Popconfirm, Select, Space, Table, Tabs, Tag, Typography, message } from 'antd';
import { DeleteOutlined, PlayCircleOutlined, PlusOutlined, SaveOutlined, SendOutlined } from '@ant-design/icons';
import {
  type RewriteApplyResponse,
  type SavedDialectManifest,
  type TeamRewritePack,
  sqlDslApi
} from '../../api/sqlDslClient';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';

const DEFAULT_SAMPLE_SQL = `SELECT NVL(u.nickname, 'guest'), SYSDATE\nFROM app_users u\nWHERE NVL(u.status, 0) = 1;`;

const DEFAULT_REWRITE_PACK = JSON.stringify(
  {
    name: 'oracle-to-pg-starter',
    version: '1.0',
    rules: [
      {
        id: 'nvl-to-coalesce',
        title: 'NVL 改写为 COALESCE',
        matchKind: 'function_call',
        pattern: 'NVL',
        replacement: 'COALESCE(${args})',
        priority: 100
      },
      {
        id: 'sysdate-to-now',
        title: 'SYSDATE 改写为 CURRENT_TIMESTAMP',
        matchKind: 'keyword_sequence',
        pattern: 'SYSDATE',
        replacement: 'CURRENT_TIMESTAMP',
        priority: 90
      }
    ]
  },
  null,
  2
);

const DEFAULT_MANIFEST = JSON.stringify(
  {
    id: 'custom_analytics_v1',
    displayName: 'Custom Analytics SQL',
    baseDialect: 'postgresql',
    quoteStyle: 'double_quote',
    dollarQuoting: true,
    keywords: ['TIMESLICE', 'RESAMPLE'],
    builtinFunctions: [
      {
        name: 'HLL_ESTIMATE',
        signature: 'HLL_ESTIMATE(sketch)',
        returnType: 'BIGINT',
        doc: 'Returns approximate distinct count'
      }
    ],
    typeAliases: { MY_STR: 'VARCHAR' },
    scalarFunctionRewrites: { MY_NVL: 'COALESCE' }
  },
  null,
  2
);

const DIALECT_OPTIONS = [
  { value: 'oracle', label: 'Oracle' },
  { value: 'dameng', label: 'Dameng (达梦)' },
  { value: 'postgresql', label: 'PostgreSQL' },
  { value: 'mysql', label: 'MySQL' },
  { value: 'mariadb', label: 'MariaDB' },
  { value: 'sqlserver', label: 'SQL Server' },
  { value: 'sqlite', label: 'SQLite' }
];

interface RewriteDslStudioPaneProps {
  onOpenInQuery: (sql: string, title: string) => void;
}

export const RewriteDslStudioPane: React.FC<RewriteDslStudioPaneProps> = ({ onOpenInQuery }) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const c = themeSpec.colors;

  const [sourceDialect, setSourceDialect] = useState('oracle');
  const [targetDialect, setTargetDialect] = useState('postgresql');
  const [sampleSql, setSampleSql] = useState(DEFAULT_SAMPLE_SQL);
  const [packJson, setPackJson] = useState(DEFAULT_REWRITE_PACK);
  const [packName, setPackName] = useState('Oracle 转 PG 基础规则包');
  const [applyRes, setApplyRes] = useState<RewriteApplyResponse | null>(null);
  const [applying, setApplying] = useState(false);
  const [packs, setPacks] = useState<TeamRewritePack[]>([]);

  const [manifestJson, setManifestJson] = useState(DEFAULT_MANIFEST);
  const [manifests, setManifests] = useState<SavedDialectManifest[]>([]);
  const [registering, setRegistering] = useState(false);
  const [kernelAvailable, setKernelAvailable] = useState(true);

  const loadAll = async () => {
    try {
      const [p, m] = await Promise.all([sqlDslApi.listRewritePacks(), sqlDslApi.listManifests()]);
      setPacks(p.packs || []);
      setManifests(m.manifests || []);
      setKernelAvailable(Boolean(p.available || m.available));
    } catch {
      // ignore initial load errors
    }
  };

  useEffect(() => {
    void loadAll();
  }, []);

  const handleApply = async () => {
    setApplying(true);
    try {
      const res = await sqlDslApi.applyRewritePack({ sourceDialect, targetDialect, sql: sampleSql, rulePackJson: packJson });
      setApplyRes(res);
      if (res.ok) message.success(`改写完成，共应用 ${res.appliedEdits?.length || 0} 处规则`);
      else message.warning(res.error || '规则包解析或改写存在诊断');
    } catch (err) {
      message.error(err instanceof Error ? err.message : '执行改写规则包失败');
    } finally {
      setApplying(false);
    }
  };

  const handleSavePack = async () => {
    const id = `pack-${Date.now()}`;
    const next: TeamRewritePack[] = [
      ...packs,
      { id, name: packName.trim() || id, sourceDialect, targetDialect, content: packJson }
    ];
    try {
      const res = await sqlDslApi.saveRewritePacks(next);
      setPacks(res.packs || next);
      message.success('已保存至团队改写规则包');
    } catch (err) {
      message.error(err instanceof Error ? err.message : '保存规则包失败');
    }
  };

  const handleRegisterManifest = async () => {
    setRegistering(true);
    try {
      const res = await sqlDslApi.registerManifest(manifestJson);
      setManifests(res.manifests || []);
      message.success(`已注册自定义方言：${res.manifest.displayName}`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '注册方言清单失败');
    } finally {
      setRegistering(false);
    }
  };

  return (
    <div style={{ height: '100%', overflow: 'auto', padding: 14, background: c.bgCanvas }}>
      {!kernelAvailable && (
        <Alert
          type="warning"
          showIcon
          style={{ marginBottom: 12 }}
          message="当前后端未加载原生 libquesail_sql_c 动态库，规则包试运行与动态方言注册将在加载原生内核后生效。"
        />
      )}
      <Tabs
        items={[
          {
            key: 'rewrite',
            label: t('dsl.rewriteTab'),
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Card size="small">
                  <Space wrap>
                    <Select size="small" style={{ width: 150 }} value={sourceDialect} onChange={setSourceDialect} options={DIALECT_OPTIONS} />
                    <Typography.Text type="secondary">→</Typography.Text>
                    <Select size="small" style={{ width: 150 }} value={targetDialect} onChange={setTargetDialect} options={DIALECT_OPTIONS} />
                    <Input size="small" style={{ width: 220 }} placeholder="规则包名称" value={packName} onChange={(e) => setPackName(e.target.value)} />
                    <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={applying} onClick={() => void handleApply()}>
                      {t('dsl.applyBtn')}
                    </Button>
                    <Button size="small" icon={<SaveOutlined />} onClick={() => void handleSavePack()}>
                      保存团队规则包
                    </Button>
                    {applyRes?.rewrittenSql && (
                      <Button size="small" icon={<SendOutlined />} onClick={() => onOpenInQuery(applyRes.rewrittenSql || '', '规则改写结果')}>
                        在查询工作台打开
                      </Button>
                    )}
                  </Space>
                </Card>

                <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
                  <Card size="small" title="原始 SQL">
                    <Input.TextArea rows={8} className="qs-mono" value={sampleSql} onChange={(e) => setSampleSql(e.target.value)} />
                  </Card>
                  <Card size="small" title="改写规则包 JSON (Rewrite Rule DSL)">
                    <Input.TextArea rows={8} className="qs-mono" value={packJson} onChange={(e) => setPackJson(e.target.value)} />
                  </Card>
                </div>

                {applyRes && (
                  <Card size="small" title="改写结果预览">
                    <Space direction="vertical" size={8} style={{ width: '100%' }}>
                      {applyRes.error && <Alert type="error" showIcon message={applyRes.error} />}
                      <pre className="qs-mono" style={{ margin: 0, padding: 10, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
                        {applyRes.rewrittenSql || ''}
                      </pre>
                      {applyRes.skippedConflicts && applyRes.skippedConflicts.length > 0 && (
                        <Alert
                          type="warning"
                          showIcon
                          message={`已跳过 ${applyRes.skippedConflicts.length} 处优先级冲突规则`}
                          description={applyRes.skippedConflicts.map((s, i) => <div key={i}>{`${s.ruleId} 与 ${s.conflictingRuleId} 冲突：${s.reason}`}</div>)}
                        />
                      )}
                      {applyRes.appliedEdits && applyRes.appliedEdits.length > 0 && (
                        <Table
                          size="small"
                          pagination={false}
                          rowKey={(_, i) => `e-${i}`}
                          dataSource={applyRes.appliedEdits}
                          columns={[
                            { title: '规则 ID', dataIndex: 'ruleId', width: 180 },
                            { title: '标题', dataIndex: 'title' },
                            { title: '优先级', dataIndex: 'priority', width: 80 },
                            { title: '替换为', dataIndex: 'replacement', render: (v: string) => <Tag className="qs-mono">{v}</Tag> }
                          ]}
                        />
                      )}
                    </Space>
                  </Card>
                )}

                <Card size="small" title={`团队已保存规则包 (${packs.length})`}>
                  <Table<TeamRewritePack>
                    size="small"
                    pagination={false}
                    rowKey="id"
                    dataSource={packs}
                    columns={[
                      { title: '名称', dataIndex: 'name' },
                      { title: '方言方向', render: (_, r) => `${r.sourceDialect} → ${r.targetDialect}` },
                      { title: '更新人', dataIndex: 'updatedBy', width: 120 },
                      {
                        title: '操作',
                        width: 140,
                        render: (_, r) => (
                          <Space>
                            <Button size="small" onClick={() => { setSourceDialect(r.sourceDialect); setTargetDialect(r.targetDialect); setPackName(r.name); setPackJson(r.content); }}>
                              加载
                            </Button>
                            <Popconfirm title="删除该规则包?" onConfirm={async () => { const next = packs.filter((p) => p.id !== r.id); await sqlDslApi.saveRewritePacks(next); setPacks(next); }}>
                              <Button size="small" danger icon={<DeleteOutlined />} />
                            </Popconfirm>
                          </Space>
                        )
                      }
                    ]}
                  />
                </Card>
              </Space>
            )
          },
          {
            key: 'manifest',
            label: t('dsl.manifestTab'),
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Card
                  size="small"
                  title="自定义方言清单 JSON (Dialect Manifest)"
                  extra={
                    <Button size="small" type="primary" icon={<PlusOutlined />} loading={registering} onClick={() => void handleRegisterManifest()}>
                      {t('dsl.registerBtn')}
                    </Button>
                  }
                >
                  <Input.TextArea rows={12} className="qs-mono" value={manifestJson} onChange={(e) => setManifestJson(e.target.value)} />
                </Card>
                <Card size="small" title={`已保存方言清单 (${manifests.length})`}>
                  <Table<SavedDialectManifest>
                    size="small"
                    pagination={false}
                    rowKey="id"
                    dataSource={manifests}
                    columns={[
                      { title: '方言 ID', dataIndex: 'id', render: (v: string) => <Tag className="qs-mono">{v}</Tag> },
                      { title: '显示名称', dataIndex: 'displayName' },
                      { title: '基础方言', dataIndex: 'baseDialect', width: 120 },
                      { title: '状态', render: () => <Tag color="green">已注册</Tag>, width: 90 },
                      {
                        title: '操作',
                        width: 120,
                        render: (_, r) => (
                          <Space>
                            <Button size="small" onClick={() => setManifestJson(r.manifest)}>编辑</Button>
                            <Popconfirm title="删除该方言清单?" onConfirm={async () => { const res = await sqlDslApi.deleteManifest(r.id); setManifests(res.manifests || []); }}>
                              <Button size="small" danger icon={<DeleteOutlined />} />
                            </Popconfirm>
                          </Space>
                        )
                      }
                    ]}
                  />
                </Card>
              </Space>
            )
          }
        ]}
      />
    </div>
  );
};
