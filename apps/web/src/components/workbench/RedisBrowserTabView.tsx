import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { Alert, Button, Empty, Input, Select, Space, Table, Tabs, Tag, Typography } from 'antd';
import { CodeOutlined, PlayCircleOutlined, ReloadOutlined, SearchOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, RedisKeyItem, RedisValueResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';
import { showErrorModal } from '../ErrorDialog';

interface RedisBrowserTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
}

export const RedisBrowserTabView: React.FC<RedisBrowserTabViewProps> = ({ initialAssetId, assets }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const redisAssets = useMemo(
    () => assets.filter((a) => a.driverKey.toLowerCase().includes('redis')),
    [assets]
  );
  const candidateAssets = redisAssets.length > 0 ? redisAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(initialAssetId || candidateAssets[0]?.id || '');
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );

  const [dbIdx, setDbIdx] = useState<number>(0);
  const [pattern, setPattern] = useState<string>('*');
  const [loadingKeys, setLoadingKeys] = useState(false);
  const [keys, setKeys] = useState<RedisKeyItem[]>([]);
  const [selectedKey, setSelectedKey] = useState<string>('');
  const [keyDetail, setKeyDetail] = useState<RedisValueResponse | null>(null);

  const [cmdInput, setCmdInput] = useState<string>('PING');
  const [cmdHistory, setCmdHistory] = useState<Array<{ cmd: string; reply: string; ms: number; err?: string }>>([]);

  const loadKeys = useCallback(async () => {
    if (!targetAsset) return;
    setLoadingKeys(true);
    try {
      const res = await api.redisListKeys(targetAsset.id, { db: dbIdx, pattern: pattern || '*', limit: 120 });
      setKeys(res.keys || []);
      if (res.keys[0]) {
        setSelectedKey(res.keys[0].key);
      } else {
        setSelectedKey('');
        setKeyDetail(null);
      }
    } catch (err) {
      showErrorModal({
        key: `redis-keys:${targetAsset.id}`,
        title: `${targetAsset.assetName} 读取 Redis 键列表失败`,
        error: err,
        asset: targetAsset
      });
      setKeys([]);
    } finally {
      setLoadingKeys(false);
    }
  }, [targetAsset, dbIdx, pattern]);

  useEffect(() => {
    void loadKeys();
  }, [loadKeys]);

  useEffect(() => {
    if (!targetAsset || !selectedKey) return;
    let active = true;
    api
      .redisGetKey(targetAsset.id, { db: dbIdx, key: selectedKey })
      .then((res) => {
        if (active) setKeyDetail(res);
      })
      .catch((err) => {
        if (active) {
          showErrorModal({
            key: `redis-val:${targetAsset.id}`,
            title: `${targetAsset.assetName} 读取键值失败`,
            error: err,
            asset: targetAsset
          });
        }
      });
    return () => {
      active = false;
    };
  }, [targetAsset, dbIdx, selectedKey]);

  const formattedValue = useMemo(() => {
    if (!keyDetail) return '';
    if (typeof keyDetail.value === 'string') {
      try {
        return JSON.stringify(JSON.parse(keyDetail.value), null, 2);
      } catch {
        return keyDetail.value;
      }
    }
    return JSON.stringify(keyDetail.value, null, 2);
  }, [keyDetail]);

  const runCli = async (commandToRun?: string) => {
    const cmd = (commandToRun ?? cmdInput).trim();
    if (!targetAsset || !cmd) return;
    try {
      const res = await api.redisRunCommand(targetAsset.id, { db: dbIdx, command: cmd });
      setCmdHistory((prev) => [{ cmd: res.command, reply: res.reply, ms: res.elapsedMs }, ...prev.slice(0, 29)]);
    } catch (err) {
      const errMsg = err instanceof Error ? err.message : '执行失败';
      setCmdHistory((prev) => [{ cmd, reply: '', ms: 0, err: errMsg }, ...prev.slice(0, 29)]);
      showErrorModal({
        key: `redis-cli:${targetAsset.id}`,
        title: `${targetAsset.assetName} Redis 命令执行失败`,
        error: errMsg,
        asset: targetAsset
      });
    }
  };

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无可用 Redis 连接" />
      </div>
    );
  }

  return (
    <ProdWatermarkGuard asset={targetAsset}>
      <div className="qs-flat-pane">
        <div
          style={{
            padding: '6px 10px',
            background: c.bgPanelHeader,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 220 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.host}:${a.port})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Select
              size="small"
              style={{ width: 95 }}
              value={dbIdx}
              onChange={setDbIdx}
              options={Array.from({ length: 16 }, (_, i) => ({ value: i, label: `db${i}` }))}
            />
            <Input
              size="small"
              prefix={<SearchOutlined style={{ color: c.textMuted }} />}
              placeholder="SCAN 模式 (如 session:*)"
              value={pattern}
              onChange={(e) => setPattern(e.target.value)}
              onPressEnter={() => void loadKeys()}
              style={{ width: 200 }}
            />
            <Button size="small" icon={<ReloadOutlined spin={loadingKeys} />} onClick={() => void loadKeys()}>
              扫描键
            </Button>
          </Space>

          <Tag style={{ margin: 0 }}>{keys.length} 个 Key (Bounded SCAN)</Tag>
        </div>

        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner"
          size="small"
          style={{ flex: 1, minHeight: 0 }}
          items={[
            {
              key: 'keys',
              label: '键值浏览器',
              children: (
                <SplitPane
                  direction="horizontal"
                  storageKey="quesail_wb_redis_split_v1"
                  defaultRatio={0.38}
                  minFirstPx={240}
                  minSecondPx={360}
                  first={
                    <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}`, overflow: 'auto' }}>
                      <Table
                        size="small"
                        rowKey="key"
                        pagination={false}
                        dataSource={keys}
                        onRow={(row) => ({
                          onClick: () => setSelectedKey(row.key),
                          style: {
                            cursor: 'pointer',
                            background: row.key === selectedKey ? c.bgSelected : undefined
                          }
                        })}
                        columns={[
                          { title: 'Key', dataIndex: 'key', ellipsis: true, render: (v: string) => <span className="qs-mono">{v}</span> },
                          { title: '类型', dataIndex: 'type', width: 72, render: (tp: string) => <Tag color="blue">{tp}</Tag> },
                          {
                            title: 'TTL',
                            dataIndex: 'ttl',
                            width: 72,
                            render: (ttl: number) => <span className="qs-mono">{ttl < 0 ? '永久' : `${ttl}s`}</span>
                          }
                        ]}
                      />
                    </div>
                  }
                  second={
                    keyDetail ? (
                      <div className="qs-flat-pane" style={{ padding: 10, gap: 8 }}>
                        <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                          <Space>
                            <Tag color="blue">{keyDetail.type}</Tag>
                            <span className="qs-mono" style={{ fontWeight: 600 }}>
                              {keyDetail.key}
                            </span>
                          </Space>
                          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                            TTL: {keyDetail.ttl < 0 ? '永不过期 (-1)' : `${keyDetail.ttl} 秒`}
                          </Typography.Text>
                        </Space>
                        <div style={{ flex: '1 1 0', minHeight: 140, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                          <CodeMirrorEditor value={formattedValue} language="json" readOnly />
                        </div>
                      </div>
                    ) : (
                      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
                        <Empty description="请在左侧选择一个 Key 查看值" />
                      </div>
                    )
                  }
                />
              )
            },
            {
              key: 'cli',
              label: (
                <Space size={4}>
                  <CodeOutlined />
                  <span>Redis 命令终端</span>
                </Space>
              ),
              children: (
                <div className="qs-flat-pane" style={{ padding: 10, gap: 10, overflow: 'auto' }}>
                  <Alert
                    type="info"
                    showIcon
                    message="生产与只读 Redis 连接自动拦截 FLUSHALL / FLUSHDB / SHUTDOWN / CONFIG / DEBUG 等高危命令。"
                  />
                  <Space.Compact style={{ width: '100%' }}>
                    <Input
                      className="qs-mono"
                      placeholder="输入 Redis 命令 (如 PING, INFO memory, DBSIZE, GET session:admin:token)"
                      value={cmdInput}
                      onChange={(e) => setCmdInput(e.target.value)}
                      onPressEnter={() => void runCli()}
                    />
                    <Button type="primary" icon={<PlayCircleOutlined />} onClick={() => void runCli()}>
                      执行
                    </Button>
                  </Space.Compact>

                  <div style={{ flex: 1, minHeight: 160, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 8 }}>
                    {cmdHistory.map((item, idx) => (
                      <div
                        key={idx}
                        style={{
                          padding: 8,
                          border: `1px solid ${c.borderSubtle}`,
                          background: c.bgSubtle
                        }}
                      >
                        <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                          <span className="qs-mono" style={{ fontWeight: 600, color: c.accentText }}>
                            &gt; {item.cmd}
                          </span>
                          <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                            {item.ms} ms
                          </Typography.Text>
                        </Space>
                        <pre className="qs-mono" style={{ margin: '6px 0 0', fontSize: 12, whiteSpace: 'pre-wrap', color: item.err ? c.danger : c.textPrimary }}>
                          {item.err || item.reply}
                        </pre>
                      </div>
                    ))}
                  </div>
                </div>
              )
            }
          ]}
        />
      </div>
    </ProdWatermarkGuard>
  );
};
