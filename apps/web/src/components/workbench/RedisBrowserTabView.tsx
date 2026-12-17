import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Segmented,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Tree,
  Typography,
  message
} from 'antd';
import type { DataNode } from 'antd/es/tree';
import {
  ClockCircleOutlined,
  CodeOutlined,
  DeleteOutlined,
  EditOutlined,
  FolderOutlined,
  FormatPainterOutlined,
  KeyOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SaveOutlined,
  SearchOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, RedisKeyItem, RedisValueResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface RedisBrowserTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
  onSubmitTicket?: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

interface PrefixTreeNode extends DataNode {
  redisKey?: string;
  isFolder?: boolean;
  children?: PrefixTreeNode[];
}

function quoteRedisArg(arg: string): string {
  return `"${arg.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
}

function buildRedisCommand(parts: string[]): string {
  return parts
    .map((p, idx) => (idx === 0 ? p.toUpperCase() : quoteRedisArg(p)))
    .join(' ');
}

function buildPrefixTree(items: RedisKeyItem[]): PrefixTreeNode[] {
  interface MutableBranch {
    segment: string;
    fullPath: string;
    children: Map<string, MutableBranch>;
    leafKey?: RedisKeyItem;
  }

  const root = new Map<string, MutableBranch>();
  for (const item of items) {
    const parts = item.key.split(':');
    let curMap = root;
    let prefix = '';
    for (let i = 0; i < parts.length; i++) {
      const seg = parts[i] || '(empty)';
      prefix = i === 0 ? seg : `${prefix}:${seg}`;
      const isLast = i === parts.length - 1;
      if (isLast) {
        curMap.set(`__leaf__${item.key}`, {
          segment: seg,
          fullPath: item.key,
          children: new Map(),
          leafKey: item
        });
      } else {
        const folderId = `__dir__${prefix}`;
        let branch = curMap.get(folderId);
        if (!branch) {
          branch = { segment: seg, fullPath: prefix, children: new Map() };
          curMap.set(folderId, branch);
        }
        curMap = branch.children;
      }
    }
  }

  const convert = (map: Map<string, MutableBranch>): PrefixTreeNode[] => {
    const nodes: PrefixTreeNode[] = [];
    for (const branch of map.values()) {
      if (branch.leafKey) {
        const leaf = branch.leafKey;
        nodes.push({
          key: `key:${leaf.key}`,
          redisKey: leaf.key,
          isLeaf: true,
          icon: <KeyOutlined />,
          title: (
            <Space size={6}>
              <span className="qs-mono" style={{ fontSize: 12 }}>
                {branch.segment}
              </span>
              <Tag color="blue" style={{ margin: 0, fontSize: 10, lineHeight: '14px' }}>
                {leaf.type}
              </Tag>
            </Space>
          )
        });
      } else {
        const children = convert(branch.children);
        nodes.push({
          key: `dir:${branch.fullPath}`,
          isFolder: true,
          icon: <FolderOutlined />,
          children,
          title: (
            <Space size={6}>
              <span style={{ fontWeight: 600, fontSize: 12 }}>{branch.segment}</span>
              <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                ({children.length})
              </Typography.Text>
            </Space>
          )
        });
      }
    }
    return nodes;
  };

  return convert(root);
}

const CLI_QUICK_CHIPS = [
  'PING',
  'DBSIZE',
  'INFO memory',
  'INFO keyspace',
  'SLOWLOG GET 10',
  'CLIENT LIST'
];

export const RedisBrowserTabView: React.FC<RedisBrowserTabViewProps> = ({
  initialAssetId,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const redisAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'redis'),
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
  const [typeFilter, setTypeFilter] = useState<string>('all');
  const [listViewMode, setListViewMode] = useState<'list' | 'tree'>('list');
  const [loadingKeys, setLoadingKeys] = useState(false);
  const [keys, setKeys] = useState<RedisKeyItem[]>([]);
  const [selectedKey, setSelectedKey] = useState<string>('');
  const [keyDetail, setKeyDetail] = useState<RedisValueResponse | null>(null);
  const [loadingDetail, setLoadingDetail] = useState(false);

  // String editor state
  const [stringDraft, setStringDraft] = useState<string>('');

  // Mutation modals state
  const [createKeyOpen, setCreateKeyOpen] = useState(false);
  const [newKeyName, setNewKeyName] = useState('');
  const [newKeyType, setNewKeyType] = useState<'string' | 'hash' | 'list' | 'set' | 'zset'>('string');
  const [newKeyVal, setNewKeyVal] = useState('');
  const [newKeyField, setNewKeyField] = useState('field1');
  const [newKeyScore, setNewKeyScore] = useState<number>(1);
  const [newKeyTtl, setNewKeyTtl] = useState<number>(-1);

  const [ttlModalOpen, setTtlModalOpen] = useState(false);
  const [ttlDraft, setTtlDraft] = useState<number>(-1);

  const [renameModalOpen, setRenameModalOpen] = useState(false);
  const [renameDraft, setRenameDraft] = useState<string>('');

  const [itemModalOpen, setItemModalOpen] = useState(false);
  const [itemField, setItemField] = useState('');
  const [itemValue, setItemValue] = useState('');
  const [itemScore, setItemScore] = useState<number>(1);
  const [itemDirection, setItemDirection] = useState<'RPUSH' | 'LPUSH'>('RPUSH');

  // CLI state
  const [cmdInput, setCmdInput] = useState<string>('PING');
  const [cmdHistory, setCmdHistory] = useState<Array<{ cmd: string; reply: string; ms: number; err?: string }>>([]);

  const canDirectWrite = canWriteAssetDirectly(
    targetAsset,
    hasCapability('query:write_direct'),
    `db${dbIdx}`
  );

  const submitOrFallbackTicket = useCallback(
    (payload: string, title: string) => {
      if (onSubmitTicket) {
        onSubmitTicket(payload, title, targetAsset?.id, `db${dbIdx}`);
      } else {
        void navigator.clipboard?.writeText(payload);
        message.info('已复制 Redis 变更命令，请在工单审批页面提交');
      }
    },
    [onSubmitTicket, targetAsset?.id, dbIdx]
  );

  const loadKeys = useCallback(async () => {
    if (!targetAsset) return;
    setLoadingKeys(true);
    try {
      const res = await api.redisListKeys(targetAsset.id, { db: dbIdx, pattern: pattern || '*', limit: 180 });
      const fetched = res.keys || [];
      setKeys(fetched);
      if (fetched.length > 0) {
        setSelectedKey((prev) => (prev && fetched.some((k) => k.key === prev) ? prev : fetched[0].key));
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

  const loadKeyDetail = useCallback(
    async (keyToLoad: string) => {
      if (!targetAsset || !keyToLoad) return;
      setLoadingDetail(true);
      try {
        const res = await api.redisGetKey(targetAsset.id, { db: dbIdx, key: keyToLoad });
        setKeyDetail(res);
        if (res.type === 'string') {
          setStringDraft(
            typeof res.value === 'string'
              ? res.value
              : res.value === null || res.value === undefined
              ? ''
              : JSON.stringify(res.value, null, 2)
          );
        }
      } catch (err) {
        showErrorModal({
          key: `redis-val:${targetAsset.id}`,
          title: `${targetAsset.assetName} 读取键值失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoadingDetail(false);
      }
    },
    [targetAsset, dbIdx]
  );

  useEffect(() => {
    if (selectedKey) {
      void loadKeyDetail(selectedKey);
    }
  }, [selectedKey, loadKeyDetail]);

  const filteredKeys = useMemo(
    () => (typeFilter === 'all' ? keys : keys.filter((k) => k.type.toLowerCase() === typeFilter)),
    [keys, typeFilter]
  );

  const prefixTreeData = useMemo(() => buildPrefixTree(filteredKeys), [filteredKeys]);

  const execRedisWriteOrTicket = async (
    parts: string[],
    ticketTitle: string,
    refreshKeys = false
  ): Promise<boolean> => {
    if (!targetAsset) return false;
    const cmdLine = buildRedisCommand(parts);
    if (!canDirectWrite) {
      submitOrFallbackTicket(cmdLine, ticketTitle);
      return false;
    }
    try {
      await api.redisRunCommand(targetAsset.id, { db: dbIdx, command: cmdLine });
      message.success('操作已执行（已写入审计日志）');
      if (refreshKeys) {
        await loadKeys();
      }
      if (selectedKey) {
        await loadKeyDetail(selectedKey);
      }
      return true;
    } catch (err) {
      showErrorModal({
        key: `redis-write:${targetAsset.id}`,
        title: '执行 Redis 写操作失败',
        error: err,
        asset: targetAsset
      });
      return false;
    }
  };

  const handleSaveString = async () => {
    if (!keyDetail) return;
    await execRedisWriteOrTicket(
      ['SET', keyDetail.key, stringDraft],
      `Redis 更新 String Key: ${keyDetail.key}`
    );
  };

  const handleApplyTtl = async () => {
    if (!keyDetail) return;
    const cmdParts =
      ttlDraft < 0
        ? ['PERSIST', keyDetail.key]
        : ['EXPIRE', keyDetail.key, String(Math.floor(ttlDraft))];
    const ok = await execRedisWriteOrTicket(
      cmdParts,
      `Redis 修改 TTL: ${keyDetail.key}`,
      true
    );
    if (ok || !canDirectWrite) setTtlModalOpen(false);
  };

  const handleRenameKey = async () => {
    if (!keyDetail || !renameDraft.trim() || renameDraft.trim() === keyDetail.key) return;
    const nextName = renameDraft.trim();
    const ok = await execRedisWriteOrTicket(
      ['RENAME', keyDetail.key, nextName],
      `Redis 重命名 Key: ${keyDetail.key} -> ${nextName}`,
      true
    );
    if (ok) {
      setSelectedKey(nextName);
    }
    setRenameModalOpen(false);
  };

  const handleDeleteKey = async () => {
    if (!keyDetail) return;
    const deleting = keyDetail.key;
    const ok = await execRedisWriteOrTicket(
      ['DEL', deleting],
      `Redis 删除 Key: ${deleting}`,
      true
    );
    if (ok) {
      setSelectedKey('');
      setKeyDetail(null);
    }
  };

  const handleCreateKey = async () => {
    const k = newKeyName.trim();
    if (!k) {
      message.warning('请输入 Key 名称');
      return;
    }
    let parts: string[];
    if (newKeyType === 'string') {
      parts = ['SET', k, newKeyVal];
    } else if (newKeyType === 'hash') {
      parts = ['HSET', k, newKeyField.trim() || 'field1', newKeyVal];
    } else if (newKeyType === 'list') {
      parts = ['RPUSH', k, newKeyVal];
    } else if (newKeyType === 'set') {
      parts = ['SADD', k, newKeyVal];
    } else {
      parts = ['ZADD', k, String(newKeyScore), newKeyVal];
    }
    const ok = await execRedisWriteOrTicket(parts, `Redis 新增 Key: ${k}`, true);
    if (ok) {
      if (newKeyTtl > 0 && targetAsset) {
        try {
          await api.redisRunCommand(targetAsset.id, {
            db: dbIdx,
            command: buildRedisCommand(['EXPIRE', k, String(Math.floor(newKeyTtl))])
          });
        } catch {
          // ignore secondary ttl set failure
        }
      }
      setSelectedKey(k);
    }
    setCreateKeyOpen(false);
  };

  const handleSaveCollectionItem = async () => {
    if (!keyDetail) return;
    let parts: string[] | null = null;
    if (keyDetail.type === 'hash') {
      if (!itemField.trim()) {
        message.warning('请输入 Hash Field 名称');
        return;
      }
      parts = ['HSET', keyDetail.key, itemField.trim(), itemValue];
    } else if (keyDetail.type === 'list') {
      parts = [itemDirection, keyDetail.key, itemValue];
    } else if (keyDetail.type === 'set') {
      parts = ['SADD', keyDetail.key, itemValue];
    } else if (keyDetail.type === 'zset') {
      parts = ['ZADD', keyDetail.key, String(itemScore), itemValue];
    } else if (keyDetail.type === 'stream') {
      parts = ['XADD', keyDetail.key, '*', itemField.trim() || 'payload', itemValue];
    }
    if (!parts) return;
    const ok = await execRedisWriteOrTicket(parts, `Redis 修改 ${keyDetail.type} Key: ${keyDetail.key}`);
    if (ok || !canDirectWrite) setItemModalOpen(false);
  };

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

  // Normalized structured rows for Hash / List / Set / ZSet / Stream
  const hashRows = useMemo(() => {
    if (!keyDetail || keyDetail.type !== 'hash' || !keyDetail.value || typeof keyDetail.value !== 'object') return [];
    return Object.entries(keyDetail.value as Record<string, unknown>).map(([field, val]) => ({
      field,
      value: typeof val === 'string' ? val : JSON.stringify(val)
    }));
  }, [keyDetail]);

  const listRows = useMemo(() => {
    if (!keyDetail || (keyDetail.type !== 'list' && keyDetail.type !== 'set') || !Array.isArray(keyDetail.value)) {
      return [];
    }
    return keyDetail.value.map((val, idx) => ({
      index: idx,
      value: typeof val === 'string' ? val : JSON.stringify(val)
    }));
  }, [keyDetail]);

  const zsetRows = useMemo(() => {
    if (!keyDetail || keyDetail.type !== 'zset' || !Array.isArray(keyDetail.value)) return [];
    return (keyDetail.value as Array<{ member: unknown; score: unknown }>).map((item, idx) => ({
      rank: idx,
      member: typeof item.member === 'string' ? item.member : JSON.stringify(item.member),
      score: String(item.score ?? '')
    }));
  }, [keyDetail]);

  const streamRows = useMemo(() => {
    if (!keyDetail || keyDetail.type !== 'stream' || !Array.isArray(keyDetail.value)) return [];
    return (keyDetail.value as Array<unknown>).map((entry, idx) => {
      if (Array.isArray(entry)) {
        const id = String(entry[0] ?? idx);
        const fields = Array.isArray(entry[1]) ? entry[1] : [];
        const obj: Record<string, unknown> = {};
        for (let i = 0; i + 1 < fields.length; i += 2) {
          obj[String(fields[i])] = fields[i + 1];
        }
        return { id, payload: JSON.stringify(obj) };
      }
      return { id: String(idx), payload: JSON.stringify(entry) };
    });
  }, [keyDetail]);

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
        {/* Top Context & Scan Toolbar */}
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
          <Space wrap size={6}>
            <Select
              size="small"
              style={{ width: 210 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: a.endpointHidden || !a.host ? a.assetName : `${a.assetName} (${a.host}:${a.port})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Select
              size="small"
              style={{ width: 84 }}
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
              style={{ width: 185 }}
            />
            <Select
              size="small"
              style={{ width: 95 }}
              value={typeFilter}
              onChange={setTypeFilter}
              options={[
                { value: 'all', label: '全部类型' },
                { value: 'string', label: 'string' },
                { value: 'hash', label: 'hash' },
                { value: 'list', label: 'list' },
                { value: 'set', label: 'set' },
                { value: 'zset', label: 'zset' },
                { value: 'stream', label: 'stream' }
              ]}
            />
            <Button size="small" icon={<ReloadOutlined spin={loadingKeys} />} onClick={() => void loadKeys()}>
              扫描键
            </Button>
            <Button
              size="small"
              type="primary"
              icon={<PlusOutlined />}
              onClick={() => {
                setNewKeyName('');
                setNewKeyVal('');
                setNewKeyTtl(-1);
                setCreateKeyOpen(true);
              }}
            >
              {canDirectWrite ? '新增 Key' : '工单新增 Key'}
            </Button>
          </Space>

          <Space size={6}>
            <Tag color={canDirectWrite ? 'green' : 'gold'} style={{ margin: 0 }}>
              {canDirectWrite ? '开发/测试可写（已审计）' : '生产/只读保护（变更走工单）'}
            </Tag>
            <Tag style={{ margin: 0 }}>{filteredKeys.length} 个 Key</Tag>
          </Space>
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
                  storageKey="quesail_wb_redis_split_v2"
                  defaultRatio={0.36}
                  minFirstPx={250}
                  minSecondPx={380}
                  first={
                    <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}` }}>
                      <div
                        style={{
                          padding: '4px 8px',
                          background: c.bgSubtle,
                          borderBottom: `1px solid ${c.borderSubtle}`,
                          display: 'flex',
                          justifyContent: 'space-between',
                          alignItems: 'center',
                          flexShrink: 0
                        }}
                      >
                        <Segmented
                          size="small"
                          value={listViewMode}
                          onChange={(v) => setListViewMode(v as 'list' | 'tree')}
                          options={[
                            { label: '平铺列表', value: 'list' },
                            { label: '前缀树', value: 'tree' }
                          ]}
                        />
                        <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                          Bounded SCAN
                        </Typography.Text>
                      </div>
                      <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: listViewMode === 'tree' ? 6 : 0 }}>
                        {listViewMode === 'list' ? (
                          <Table
                            size="small"
                            rowKey="key"
                            loading={loadingKeys}
                            pagination={false}
                            dataSource={filteredKeys}
                            onRow={(row) => ({
                              onClick: () => setSelectedKey(row.key),
                              style: {
                                cursor: 'pointer',
                                background: row.key === selectedKey ? c.bgSelected : undefined
                              }
                            })}
                            columns={[
                              {
                                title: 'Key',
                                dataIndex: 'key',
                                ellipsis: true,
                                render: (v: string) => <span className="qs-mono">{v}</span>
                              },
                              {
                                title: '类型',
                                dataIndex: 'type',
                                width: 70,
                                render: (tp: string) => <Tag color="blue">{tp}</Tag>
                              },
                              {
                                title: 'TTL',
                                dataIndex: 'ttl',
                                width: 68,
                                render: (ttl: number) => (
                                  <span className="qs-mono">{ttl < 0 ? '永久' : `${ttl}s`}</span>
                                )
                              }
                            ]}
                          />
                        ) : (
                          <Tree<PrefixTreeNode>
                            showIcon
                            blockNode
                            defaultExpandAll={filteredKeys.length <= 40}
                            selectedKeys={selectedKey ? [`key:${selectedKey}`] : []}
                            treeData={prefixTreeData}
                            onSelect={(_, info) => {
                              const node = info.node as PrefixTreeNode;
                              if (node.redisKey) {
                                setSelectedKey(node.redisKey);
                              }
                            }}
                          />
                        )}
                      </div>
                    </div>
                  }
                  second={
                    keyDetail ? (
                      <div className="qs-flat-pane" style={{ padding: 10, gap: 8 }}>
                        {/* Key Inspector Header & Operations */}
                        <div
                          style={{
                            display: 'flex',
                            justifyContent: 'space-between',
                            alignItems: 'center',
                            flexWrap: 'wrap',
                            gap: 8,
                            paddingBottom: 6,
                            borderBottom: `1px solid ${c.borderSubtle}`,
                            flexShrink: 0
                          }}
                        >
                          <Space wrap size={6}>
                            <Tag color="blue" style={{ margin: 0 }}>
                              {keyDetail.type.toUpperCase()}
                            </Tag>
                            <span className="qs-mono" style={{ fontWeight: 600, fontSize: 13 }}>
                              {keyDetail.key}
                            </span>
                            <Tag style={{ margin: 0 }}>
                              TTL: {keyDetail.ttl < 0 ? '永久 (-1)' : `${keyDetail.ttl}s`}
                            </Tag>
                            {keyDetail.memoryBytes !== undefined && keyDetail.memoryBytes > 0 && (
                              <Tag style={{ margin: 0 }}>内存: {keyDetail.memoryBytes} B</Tag>
                            )}
                          </Space>

                          <Space wrap size={6}>
                            <Button
                              size="small"
                              icon={<ReloadOutlined spin={loadingDetail} />}
                              onClick={() => void loadKeyDetail(keyDetail.key)}
                            >
                              刷新
                            </Button>
                            <Button
                              size="small"
                              icon={<ClockCircleOutlined />}
                              onClick={() => {
                                setTtlDraft(keyDetail.ttl);
                                setTtlModalOpen(true);
                              }}
                            >
                              修改 TTL
                            </Button>
                            <Button
                              size="small"
                              icon={<EditOutlined />}
                              onClick={() => {
                                setRenameDraft(keyDetail.key);
                                setRenameModalOpen(true);
                              }}
                            >
                              重命名
                            </Button>
                            <Popconfirm
                              title={
                                canDirectWrite
                                  ? `确认永久删除 Key「${keyDetail.key}」？`
                                  : `生产/只读环境将提交删除 Key「${keyDetail.key}」的变更工单`
                              }
                              onConfirm={() => void handleDeleteKey()}
                            >
                              <Button size="small" danger icon={<DeleteOutlined />}>
                                {canDirectWrite ? '删除 Key' : '工单删除'}
                              </Button>
                            </Popconfirm>
                          </Space>
                        </div>

                        {/* Type-Aware Value Editor */}
                        {keyDetail.type === 'string' ? (
                          <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6 }}>
                            <Space size={6}>
                              <Button
                                size="small"
                                icon={<FormatPainterOutlined />}
                                onClick={() => {
                                  try {
                                    setStringDraft(JSON.stringify(JSON.parse(stringDraft), null, 2));
                                  } catch {
                                    message.info('当前值不是标准 JSON 格式');
                                  }
                                }}
                              >
                                JSON 格式化
                              </Button>
                              <Button
                                size="small"
                                type="primary"
                                icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
                                onClick={() => void handleSaveString()}
                              >
                                {canDirectWrite ? '保存值' : '提交变更工单'}
                              </Button>
                            </Space>
                            <div
                              style={{
                                flex: '1 1 0',
                                minHeight: 160,
                                border: `1px solid ${c.borderSubtle}`,
                                display: 'flex',
                                flexDirection: 'column',
                                overflow: 'hidden'
                              }}
                            >
                              <CodeMirrorEditor
                                value={stringDraft}
                                language="json"
                                onChange={setStringDraft}
                              />
                            </div>
                          </div>
                        ) : keyDetail.type === 'hash' ? (
                          <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6, overflow: 'auto' }}>
                            <Space>
                              <Button
                                size="small"
                                type="primary"
                                icon={<PlusOutlined />}
                                onClick={() => {
                                  setItemField('');
                                  setItemValue('');
                                  setItemModalOpen(true);
                                }}
                              >
                                {canDirectWrite ? '新增 / 更新字段' : '工单变更字段'}
                              </Button>
                            </Space>
                            <Table
                              size="small"
                              bordered
                              rowKey="field"
                              pagination={{ pageSize: 50, size: 'small' }}
                              dataSource={hashRows}
                              columns={[
                                {
                                  title: 'Field',
                                  dataIndex: 'field',
                                  width: 200,
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                {
                                  title: 'Value',
                                  dataIndex: 'value',
                                  ellipsis: true,
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                {
                                  title: '操作',
                                  width: 130,
                                  render: (_: unknown, row: { field: string; value: string }) => (
                                    <Space size={4}>
                                      <Button
                                        size="small"
                                        type="link"
                                        onClick={() => {
                                          setItemField(row.field);
                                          setItemValue(row.value);
                                          setItemModalOpen(true);
                                        }}
                                      >
                                        编辑
                                      </Button>
                                      <Popconfirm
                                        title={`移除字段 ${row.field}？`}
                                        onConfirm={() =>
                                          void execRedisWriteOrTicket(
                                            ['HDEL', keyDetail.key, row.field],
                                            `Redis HDEL ${keyDetail.key}.${row.field}`
                                          )
                                        }
                                      >
                                        <Button size="small" type="link" danger>
                                          删除
                                        </Button>
                                      </Popconfirm>
                                    </Space>
                                  )
                                }
                              ]}
                            />
                          </div>
                        ) : keyDetail.type === 'list' || keyDetail.type === 'set' ? (
                          <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6, overflow: 'auto' }}>
                            <Space>
                              <Button
                                size="small"
                                type="primary"
                                icon={<PlusOutlined />}
                                onClick={() => {
                                  setItemValue('');
                                  setItemDirection('RPUSH');
                                  setItemModalOpen(true);
                                }}
                              >
                                {keyDetail.type === 'list' ? '插入元素' : '新增成员'}
                              </Button>
                            </Space>
                            <Table
                              size="small"
                              bordered
                              rowKey="index"
                              pagination={{ pageSize: 50, size: 'small' }}
                              dataSource={listRows}
                              columns={[
                                { title: '#', dataIndex: 'index', width: 65 },
                                {
                                  title: keyDetail.type === 'list' ? '元素值' : '成员 (Member)',
                                  dataIndex: 'value',
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                {
                                  title: '操作',
                                  width: 90,
                                  render: (_: unknown, row: { value: string }) => (
                                    <Popconfirm
                                      title="确认移除该元素？"
                                      onConfirm={() =>
                                        void execRedisWriteOrTicket(
                                          keyDetail.type === 'list'
                                            ? ['LREM', keyDetail.key, '1', row.value]
                                            : ['SREM', keyDetail.key, row.value],
                                          `Redis 移除成员: ${keyDetail.key}`
                                        )
                                      }
                                    >
                                      <Button size="small" type="link" danger>
                                        移除
                                      </Button>
                                    </Popconfirm>
                                  )
                                }
                              ]}
                            />
                          </div>
                        ) : keyDetail.type === 'zset' ? (
                          <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6, overflow: 'auto' }}>
                            <Space>
                              <Button
                                size="small"
                                type="primary"
                                icon={<PlusOutlined />}
                                onClick={() => {
                                  setItemValue('');
                                  setItemScore(1);
                                  setItemModalOpen(true);
                                }}
                              >
                                新增 / 更新成员分数
                              </Button>
                            </Space>
                            <Table
                              size="small"
                              bordered
                              rowKey="member"
                              pagination={{ pageSize: 50, size: 'small' }}
                              dataSource={zsetRows}
                              columns={[
                                { title: '#', dataIndex: 'rank', width: 60 },
                                {
                                  title: 'Member',
                                  dataIndex: 'member',
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                {
                                  title: 'Score',
                                  dataIndex: 'score',
                                  width: 120,
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                {
                                  title: '操作',
                                  width: 130,
                                  render: (_: unknown, row: { member: string; score: string }) => (
                                    <Space size={4}>
                                      <Button
                                        size="small"
                                        type="link"
                                        onClick={() => {
                                          setItemValue(row.member);
                                          setItemScore(Number(row.score || 0));
                                          setItemModalOpen(true);
                                        }}
                                      >
                                        改分
                                      </Button>
                                      <Popconfirm
                                        title={`移除成员 ${row.member}？`}
                                        onConfirm={() =>
                                          void execRedisWriteOrTicket(
                                            ['ZREM', keyDetail.key, row.member],
                                            `Redis ZREM ${keyDetail.key}`
                                          )
                                        }
                                      >
                                        <Button size="small" type="link" danger>
                                          移除
                                        </Button>
                                      </Popconfirm>
                                    </Space>
                                  )
                                }
                              ]}
                            />
                          </div>
                        ) : keyDetail.type === 'stream' ? (
                          <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6, overflow: 'auto' }}>
                            <Space>
                              <Button
                                size="small"
                                type="primary"
                                icon={<PlusOutlined />}
                                onClick={() => {
                                  setItemField('payload');
                                  setItemValue('');
                                  setItemModalOpen(true);
                                }}
                              >
                                写入 Stream 消息 (XADD)
                              </Button>
                            </Space>
                            <Table
                              size="small"
                              bordered
                              rowKey="id"
                              pagination={{ pageSize: 50, size: 'small' }}
                              dataSource={streamRows}
                              columns={[
                                { title: 'Entry ID', dataIndex: 'id', width: 170, render: (v: string) => <span className="qs-mono">{v}</span> },
                                { title: '消息内容', dataIndex: 'payload', render: (v: string) => <span className="qs-mono">{v}</span> }
                              ]}
                            />
                          </div>
                        ) : (
                          <div style={{ flex: '1 1 0', minHeight: 160, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                            <CodeMirrorEditor
                              value={JSON.stringify(keyDetail.value ?? null, null, 2)}
                              language="json"
                              readOnly
                            />
                          </div>
                        )}
                      </div>
                    ) : (
                      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
                        <Empty description="请在左侧选择一个 Key 查看或编辑内容" />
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
                    type={canDirectWrite ? 'info' : 'warning'}
                    showIcon
                    message={
                      canDirectWrite
                        ? '开发环境已开启有权限直写与全量审计日志；全库清空/系统级命令（FLUSHALL / FLUSHDB / SHUTDOWN / DEBUG / CONFIG SET）始终被安全护栏拦截。'
                        : '当前为生产或只读资产：仅允许只读检测命令；写/删/改值操作请使用「键值浏览器」自动生成变更工单审批执行。'
                    }
                  />
                  <Space wrap size={6}>
                    {CLI_QUICK_CHIPS.map((quick) => (
                      <Button
                        key={quick}
                        size="small"
                        onClick={() => {
                          setCmdInput(quick);
                          void runCli(quick);
                        }}
                      >
                        {quick}
                      </Button>
                    ))}
                  </Space>
                  <Space.Compact style={{ width: '100%' }}>
                    <Input
                      className="qs-mono"
                      placeholder="输入 Redis 命令 (如 PING, INFO memory, GET session:1)"
                      value={cmdInput}
                      onChange={(e) => setCmdInput(e.target.value)}
                      onPressEnter={() => void runCli()}
                    />
                    <Button type="primary" icon={<PlayCircleOutlined />} onClick={() => void runCli()}>
                      执行
                    </Button>
                    {!canDirectWrite && (
                      <Button
                        icon={<SendOutlined />}
                        onClick={() =>
                          submitOrFallbackTicket(cmdInput, `Redis 变更工单: ${cmdInput.slice(0, 32)}`)
                        }
                      >
                        转变更工单
                      </Button>
                    )}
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
                        <pre
                          className="qs-mono"
                          style={{
                            margin: '6px 0 0',
                            fontSize: 12,
                            whiteSpace: 'pre-wrap',
                            color: item.err ? c.danger : c.textPrimary
                          }}
                        >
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

        {/* Create New Key Modal */}
        <Modal
          title={canDirectWrite ? `新增 Redis Key (db${dbIdx})` : `工单申请新增 Redis Key (db${dbIdx})`}
          open={createKeyOpen}
          onCancel={() => setCreateKeyOpen(false)}
          onOk={() => void handleCreateKey()}
          okText={canDirectWrite ? '确认创建' : '生成变更工单'}
          cancelText="取消"
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input
              addonBefore="Key"
              placeholder="如 app:feature:flag"
              value={newKeyName}
              onChange={(e) => setNewKeyName(e.target.value)}
            />
            <Space style={{ width: '100%' }}>
              <Select
                style={{ width: 130 }}
                value={newKeyType}
                onChange={(v) => setNewKeyType(v)}
                options={[
                  { value: 'string', label: 'String' },
                  { value: 'hash', label: 'Hash' },
                  { value: 'list', label: 'List' },
                  { value: 'set', label: 'Set' },
                  { value: 'zset', label: 'ZSet' }
                ]}
              />
              <InputNumber
                addonBefore="TTL(s)"
                min={-1}
                value={newKeyTtl}
                onChange={(v) => setNewKeyTtl(Number(v ?? -1))}
                style={{ width: 165 }}
              />
            </Space>
            {newKeyType === 'hash' && (
              <Input
                addonBefore="Field"
                value={newKeyField}
                onChange={(e) => setNewKeyField(e.target.value)}
              />
            )}
            {newKeyType === 'zset' && (
              <InputNumber
                addonBefore="Score"
                value={newKeyScore}
                onChange={(v) => setNewKeyScore(Number(v ?? 0))}
                style={{ width: '100%' }}
              />
            )}
            <Input.TextArea
              rows={4}
              placeholder={newKeyType === 'zset' ? '输入 Member 值' : '输入 Key 值'}
              value={newKeyVal}
              onChange={(e) => setNewKeyVal(e.target.value)}
            />
          </Space>
        </Modal>

        {/* Edit TTL Modal */}
        <Modal
          title={`修改 TTL · ${keyDetail?.key || ''}`}
          open={ttlModalOpen}
          onCancel={() => setTtlModalOpen(false)}
          onOk={() => void handleApplyTtl()}
          okText={canDirectWrite ? '应用 TTL' : '生成变更工单'}
          cancelText="取消"
        >
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Typography.Text type="secondary">
              输入正整数秒数设置过期时间，输入 -1 表示清除过期时间（PERSIST）。
            </Typography.Text>
            <InputNumber
              style={{ width: '100%' }}
              min={-1}
              value={ttlDraft}
              onChange={(v) => setTtlDraft(Number(v ?? -1))}
              addonAfter="秒 (-1=永久)"
            />
          </Space>
        </Modal>

        {/* Rename Key Modal */}
        <Modal
          title={`重命名 Key · ${keyDetail?.key || ''}`}
          open={renameModalOpen}
          onCancel={() => setRenameModalOpen(false)}
          onOk={() => void handleRenameKey()}
          okText={canDirectWrite ? '确认重命名' : '生成变更工单'}
          cancelText="取消"
        >
          <Input
            addonBefore="新 Key 名"
            value={renameDraft}
            onChange={(e) => setRenameDraft(e.target.value)}
          />
        </Modal>

        {/* Add/Edit Collection Item Modal */}
        <Modal
          title={
            keyDetail?.type === 'hash'
              ? '新增 / 更新 Hash 字段'
              : keyDetail?.type === 'zset'
              ? '新增 / 更新 ZSet 成员'
              : keyDetail?.type === 'stream'
              ? '写入 Stream 消息 (XADD)'
              : '新增元素 / 成员'
          }
          open={itemModalOpen}
          onCancel={() => setItemModalOpen(false)}
          onOk={() => void handleSaveCollectionItem()}
          okText={canDirectWrite ? '确认写入' : '生成变更工单'}
          cancelText="取消"
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            {keyDetail?.type === 'list' && (
              <Segmented
                value={itemDirection}
                onChange={(v) => setItemDirection(v as 'RPUSH' | 'LPUSH')}
                options={[
                  { label: '尾部插入 (RPUSH)', value: 'RPUSH' },
                  { label: '头部插入 (LPUSH)', value: 'LPUSH' }
                ]}
              />
            )}
            {(keyDetail?.type === 'hash' || keyDetail?.type === 'stream') && (
              <Input
                addonBefore="Field"
                value={itemField}
                onChange={(e) => setItemField(e.target.value)}
              />
            )}
            {keyDetail?.type === 'zset' && (
              <InputNumber
                addonBefore="Score"
                style={{ width: '100%' }}
                value={itemScore}
                onChange={(v) => setItemScore(Number(v ?? 0))}
              />
            )}
            <Input.TextArea
              rows={4}
              placeholder="输入值内容"
              value={itemValue}
              onChange={(e) => setItemValue(e.target.value)}
            />
          </Space>
        </Modal>
      </div>
    </ProdWatermarkGuard>
  );
};
