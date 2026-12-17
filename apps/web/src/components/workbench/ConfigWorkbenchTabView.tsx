import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  Modal,
  Popconfirm,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Tree,
  message
} from 'antd';
import type { DataNode } from 'antd/es/tree';
import {
  ApartmentOutlined,
  CloudServerOutlined,
  DeleteOutlined,
  FileTextOutlined,
  FolderOutlined,
  HistoryOutlined,
  KeyOutlined,
  PlusOutlined,
  ReloadOutlined,
  SaveOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, InfraInspectResponse, QueryResultResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { CodeMirrorEditor, type CodeLanguage } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface ConfigWorkbenchTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

type ConfigSubEngine = 'nacos' | 'consul' | 'etcd' | 'zookeeper';

function detectConfigEngine(driverKey?: string): ConfigSubEngine {
  const d = (driverKey || '').toLowerCase().trim();
  if (d.includes('nacos')) return 'nacos';
  if (d.includes('consul')) return 'consul';
  if (d.includes('etcd')) return 'etcd';
  return 'zookeeper';
}

function guessEditorLanguage(name: string, typeHint?: string): CodeLanguage {
  const t = `${typeHint || ''} ${name}`.toLowerCase();
  if (t.includes('json')) return 'json';
  if (t.includes('yaml') || t.includes('yml')) return 'yaml';
  if (t.includes('xml') || t.includes('html')) return 'xml';
  return 'text';
}

function queryResultToRecords(res: QueryResultResponse | null): Array<Record<string, unknown>> {
  if (!res || !Array.isArray(res.rows)) return [];
  return res.rows.map((row, idx) => {
    const rec: Record<string, unknown> = { __rowIndex: idx };
    res.columns.forEach((col, cIdx) => {
      rec[col] = row[cIdx];
    });
    return rec;
  });
}

function decodeCellText(rawVal: unknown): string {
  if (rawVal === null || rawVal === undefined) return '';
  return String(rawVal);
}

interface ZkTreeNode extends DataNode {
  zkPath: string;
  children?: ZkTreeNode[];
}

export const ConfigWorkbenchTabView: React.FC<ConfigWorkbenchTabViewProps> = ({
  initialAssetId,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const configAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'config'),
    [assets]
  );
  const candidateAssets = configAssets.length > 0 ? configAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(
    initialAssetId || candidateAssets[0]?.id || ''
  );
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );
  const engine = detectConfigEngine(targetAsset?.driverKey);

  // Common state
  const [loading, setLoading] = useState(false);
  const [filterText, setFilterText] = useState('');

  // Nacos state
  const [nacosNs, setNacosNs] = useState('public');
  const [nacosOverview, setNacosOverview] = useState<InfraInspectResponse | null>(null);
  const [nacosDataId, setNacosDataId] = useState('');
  const [nacosGroup, setNacosGroup] = useState('DEFAULT_GROUP');
  const [nacosType, setNacosType] = useState('yaml');
  const [nacosContent, setNacosContent] = useState('');
  const [nacosHistory, setNacosHistory] = useState<Array<Record<string, unknown>>>([]);
  const [nacosNewOpen, setNacosNewOpen] = useState(false);

  // Consul state
  const [consulOverview, setConsulOverview] = useState<InfraInspectResponse | null>(null);
  const [consulKey, setConsulKey] = useState('');
  const [consulValue, setConsulValue] = useState('');
  const [consulNewOpen, setConsulNewOpen] = useState(false);

  // Etcd state
  const [etcdPrefix, setEtcdPrefix] = useState('/');
  const [etcdKeysRes, setEtcdKeysRes] = useState<QueryResultResponse | null>(null);
  const [etcdStatusRes, setEtcdStatusRes] = useState<QueryResultResponse | null>(null);
  const [etcdSelectedKey, setEtcdSelectedKey] = useState('');
  const [etcdValue, setEtcdValue] = useState('');
  const [etcdNewOpen, setEtcdNewOpen] = useState(false);

  // ZooKeeper state
  const [zkTree, setZkTree] = useState<ZkTreeNode[]>([
    { key: '/', title: '/', zkPath: '/', icon: <FolderOutlined /> }
  ]);
  const [zkPath, setZkPath] = useState('/');
  const [zkStatText, setZkStatText] = useState('');
  const [zkDataText, setZkDataText] = useState('');
  const [zkVersion, setZkVersion] = useState(0);
  const [zkAclRes, setZkAclRes] = useState<QueryResultResponse | null>(null);
  const [zkNewOpen, setZkNewOpen] = useState(false);
  const [zkNewChildPath, setZkNewChildPath] = useState('/app/node1');
  const [zkNewChildData, setZkNewChildData] = useState('');

  const scopeForWrite = useMemo(() => {
    if (engine === 'nacos') return nacosNs;
    return targetAsset?.dbName || '';
  }, [engine, nacosNs, targetAsset]);

  const canDirectWrite = useMemo(
    () => canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct'), scopeForWrite),
    [targetAsset, hasCapability, scopeForWrite]
  );

  const execWorkerCmd = useCallback(
    async (cmdObj: Record<string, unknown>, dbOverride?: string): Promise<QueryResultResponse | null> => {
      if (!targetAsset) return null;
      const out = await api.runWorkbenchQuery(targetAsset.id, {
        database: dbOverride ?? targetAsset.dbName ?? '',
        sql: JSON.stringify(cmdObj),
        maxRows: 300
      });
      if (out.error) throw new Error(out.error);
      return out;
    },
    [targetAsset]
  );

  const loadNacos = useCallback(
    async (nsOverride?: string) => {
      if (!targetAsset) return;
      const ns = nsOverride ?? nacosNs;
      setLoading(true);
      try {
        const res = await api.infraInspect(targetAsset.id, { action: 'overview', namespace: ns });
        setNacosOverview(res);
      } catch (err) {
        showErrorModal({
          key: `cfg-nacos:${targetAsset.id}`,
          title: `${targetAsset.assetName} 读取 Nacos 失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, nacosNs]
  );

  const loadConsul = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'overview' });
      setConsulOverview(res);
    } catch (err) {
      showErrorModal({
        key: `cfg-consul:${targetAsset.id}`,
        title: `${targetAsset.assetName} 读取 Consul 失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  }, [targetAsset]);

  const loadEtcd = useCallback(
    async (prefixOverride?: string) => {
      if (!targetAsset) return;
      const pref = prefixOverride ?? etcdPrefix;
      setLoading(true);
      try {
        const [kRes, sRes] = await Promise.all([
          execWorkerCmd({ operation: 'prefix', prefix: pref }),
          execWorkerCmd({ operation: 'status' }).catch(() => null)
        ]);
        setEtcdKeysRes(kRes);
        setEtcdStatusRes(sRes);
      } catch (err) {
        showErrorModal({
          key: `cfg-etcd:${targetAsset.id}`,
          title: `${targetAsset.assetName} 读取 etcd 键空间失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, etcdPrefix, execWorkerCmd]
  );

  const fetchZkChildren = useCallback(
    async (parentPath: string): Promise<ZkTreeNode[]> => {
      const res = await execWorkerCmd({ operation: 'children', path: parentPath });
      const recs = queryResultToRecords(res);
      return recs.map((r) => {
        const name = String(Object.values(r).find((v) => typeof v === 'string' && v) || '');
        const full = parentPath === '/' ? `/${name}` : `${parentPath}/${name}`;
        return {
          key: full,
          title: name || full,
          zkPath: full,
          icon: <FileTextOutlined />
        };
      });
    },
    [execWorkerCmd]
  );

  const inspectZkNode = useCallback(
    async (nodePath: string) => {
      if (!targetAsset) return;
      setZkPath(nodePath);
      setLoading(true);
      try {
        const [getRes, aclRes] = await Promise.all([
          execWorkerCmd({ operation: 'get', path: nodePath }),
          execWorkerCmd({ operation: 'acl', path: nodePath }).catch(() => null)
        ]);
        setZkAclRes(aclRes);
        const rec = queryResultToRecords(getRes)[0] || {};
        const valKey = Object.keys(rec).find((k) =>
          k.includes('值') || k.toLowerCase().includes('data') || k.toLowerCase().includes('value')
        );
        const verKey = Object.keys(rec).find((k) => k.includes('版本') || k.toLowerCase() === 'version');
        setZkDataText(valKey ? decodeCellText(rec[valKey]) : JSON.stringify(rec, null, 2));
        setZkVersion(verKey ? Number(rec[verKey]) || 0 : 0);
        setZkStatText(
          Object.entries(rec)
            .filter(([k]) => k !== '__rowIndex' && k !== valKey)
            .map(([k, v]) => `${k}: ${String(v ?? '-')}`)
            .join(' · ')
        );
      } catch (err) {
        showErrorModal({
          key: `cfg-zk-get:${nodePath}`,
          title: `读取 ZooKeeper 节点 ${nodePath} 失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, execWorkerCmd]
  );

  const loadZookeeperRoot = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const children = await fetchZkChildren('/');
      setZkTree([{ key: '/', title: '/', zkPath: '/', icon: <FolderOutlined />, children }]);
      await inspectZkNode('/');
    } catch (err) {
      showErrorModal({
        key: `cfg-zk:${targetAsset.id}`,
        title: `${targetAsset.assetName} 连接 ZooKeeper 失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  }, [targetAsset, fetchZkChildren, inspectZkNode]);

  useEffect(() => {
    setFilterText('');
    setNacosDataId('');
    setNacosContent('');
    setNacosHistory([]);
    setConsulKey('');
    setConsulValue('');
    setEtcdSelectedKey('');
    setEtcdValue('');
    if (!targetAsset) return;
    if (engine === 'nacos') void loadNacos(targetAsset.dbName || 'public');
    else if (engine === 'consul') void loadConsul();
    else if (engine === 'etcd') void loadEtcd(targetAsset.dbName || '/');
    else void loadZookeeperRoot();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [targetAsset?.id, engine]);

  // Nacos handlers
  const handleSelectNacosConfig = async (dataId: string, group: string, typeHint?: string) => {
    if (!targetAsset) return;
    setNacosDataId(dataId);
    setNacosGroup(group || 'DEFAULT_GROUP');
    setNacosType(typeHint || 'yaml');
    setLoading(true);
    try {
      const [cfgRes, histRes] = await Promise.all([
        api.infraInspect(targetAsset.id, {
          action: 'get',
          namespace: nacosNs,
          dataId,
          group: group || 'DEFAULT_GROUP'
        }),
        api.infraInspect(targetAsset.id, {
          action: 'history',
          namespace: nacosNs,
          dataId,
          group: group || 'DEFAULT_GROUP'
        }).catch(() => null)
      ]);
      setNacosContent(cfgRes.raw || '');
      setNacosHistory(
        histRes && Array.isArray(histRes.items)
          ? (histRes.items as Array<Record<string, unknown>>)
          : []
      );
    } catch (err) {
      showErrorModal({
        key: `cfg-nacos-get:${dataId}`,
        title: `读取配置 ${dataId} 失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  const handlePublishNacos = async () => {
    if (!targetAsset || !nacosDataId.trim()) {
      message.warning('请填写 Data ID');
      return;
    }
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'nacos_publish',
            namespace: nacosNs,
            dataId: nacosDataId.trim(),
            group: nacosGroup.trim() || 'DEFAULT_GROUP',
            configType: nacosType,
            content: nacosContent
          },
          null,
          2
        ),
        `Nacos 发布配置: ${nacosDataId.trim()}`,
        targetAsset.id,
        nacosNs
      );
      setNacosNewOpen(false);
      return;
    }
    setLoading(true);
    try {
      await api.infraInspect(targetAsset.id, {
        action: 'publish',
        namespace: nacosNs,
        dataId: nacosDataId.trim(),
        group: nacosGroup.trim() || 'DEFAULT_GROUP',
        configType: nacosType,
        content: nacosContent
      });
      message.success(`已发布配置 ${nacosDataId.trim()}`);
      setNacosNewOpen(false);
      void loadNacos();
    } catch (err) {
      showErrorModal({
        key: `cfg-nacos-pub:${nacosDataId}`,
        title: '发布 Nacos 配置失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  const handleDeleteNacos = async () => {
    if (!targetAsset || !nacosDataId.trim()) return;
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'nacos_delete',
            namespace: nacosNs,
            dataId: nacosDataId.trim(),
            group: nacosGroup.trim() || 'DEFAULT_GROUP'
          },
          null,
          2
        ),
        `Nacos 删除配置: ${nacosDataId.trim()}`,
        targetAsset.id,
        nacosNs
      );
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, {
        action: 'delete',
        namespace: nacosNs,
        dataId: nacosDataId.trim(),
        group: nacosGroup.trim() || 'DEFAULT_GROUP'
      });
      message.success(`已删除配置 ${nacosDataId.trim()}`);
      setNacosDataId('');
      setNacosContent('');
      void loadNacos();
    } catch (err) {
      showErrorModal({
        key: `cfg-nacos-del:${nacosDataId}`,
        title: '删除 Nacos 配置失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  // Consul handlers
  const handleSelectConsulKey = async (k: string) => {
    if (!targetAsset) return;
    setConsulKey(k);
    setLoading(true);
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'get', key: k });
      setConsulValue(res.raw || '');
    } catch (err) {
      showErrorModal({
        key: `cfg-consul-get:${k}`,
        title: `读取 Consul KV ${k} 失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  const handleSaveConsulKey = async () => {
    if (!targetAsset || !consulKey.trim()) {
      message.warning('请填写 Key');
      return;
    }
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'consul_put',
            key: consulKey.trim(),
            value: consulValue
          },
          null,
          2
        ),
        `Consul 更新 KV: ${consulKey.trim()}`,
        targetAsset.id,
        ''
      );
      setConsulNewOpen(false);
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, {
        action: 'put',
        key: consulKey.trim(),
        value: consulValue
      });
      message.success(`Consul Key ${consulKey.trim()} 已保存`);
      setConsulNewOpen(false);
      void loadConsul();
    } catch (err) {
      showErrorModal({
        key: `cfg-consul-put:${consulKey}`,
        title: '保存 Consul KV 失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDeleteConsulKey = async () => {
    if (!targetAsset || !consulKey.trim()) return;
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'consul_delete',
            key: consulKey.trim()
          },
          null,
          2
        ),
        `Consul 删除 KV: ${consulKey.trim()}`,
        targetAsset.id,
        ''
      );
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, { action: 'delete', key: consulKey.trim() });
      message.success(`Consul Key ${consulKey.trim()} 已删除`);
      setConsulKey('');
      setConsulValue('');
      void loadConsul();
    } catch (err) {
      showErrorModal({
        key: `cfg-consul-del:${consulKey}`,
        title: '删除 Consul KV 失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  // Etcd handlers
  const handleSelectEtcdKey = async (k: string) => {
    if (!targetAsset) return;
    setEtcdSelectedKey(k);
    try {
      const res = await execWorkerCmd({ operation: 'get', key: k });
      const rec = queryResultToRecords(res)[0] || {};
      const valCol = Object.keys(rec).find((col) =>
        col.includes('值') || col.toLowerCase().includes('value')
      );
      setEtcdValue(valCol ? decodeCellText(rec[valCol]) : JSON.stringify(rec, null, 2));
    } catch (err) {
      showErrorModal({
        key: `cfg-etcd-get:${k}`,
        title: `读取 etcd Key ${k} 失败`,
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleSaveEtcdKey = async (isCreate: boolean) => {
    if (!targetAsset || !etcdSelectedKey.trim()) {
      message.warning('请输入 Key');
      return;
    }
    const cmdObj = {
      operation: isCreate ? 'create' : 'update',
      key: etcdSelectedKey.trim(),
      value: etcdValue
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `etcd ${isCreate ? '新建' : '更新'} Key: ${etcdSelectedKey.trim()}`,
        targetAsset.id,
        targetAsset.dbName || ''
      );
      setEtcdNewOpen(false);
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`etcd Key ${etcdSelectedKey.trim()} 已写入`);
      setEtcdNewOpen(false);
      void loadEtcd();
    } catch (err) {
      showErrorModal({
        key: `cfg-etcd-put:${etcdSelectedKey}`,
        title: '写入 etcd Key 失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDeleteEtcdKey = async () => {
    if (!targetAsset || !etcdSelectedKey.trim()) return;
    const cmdObj = { operation: 'delete', key: etcdSelectedKey.trim() };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `etcd 删除 Key: ${etcdSelectedKey.trim()}`,
        targetAsset.id,
        targetAsset.dbName || ''
      );
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`etcd Key ${etcdSelectedKey.trim()} 已删除`);
      setEtcdSelectedKey('');
      setEtcdValue('');
      void loadEtcd();
    } catch (err) {
      showErrorModal({
        key: `cfg-etcd-del:${etcdSelectedKey}`,
        title: '删除 etcd Key 失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  // ZooKeeper handlers
  const handleSaveZkData = async () => {
    if (!targetAsset || !zkPath) return;
    const cmdObj = {
      operation: 'set',
      path: zkPath,
      version: zkVersion,
      data: zkDataText
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `ZooKeeper 更新 ZNode: ${zkPath}`,
        targetAsset.id,
        '/'
      );
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`ZNode ${zkPath} 数据已更新`);
      void inspectZkNode(zkPath);
    } catch (err) {
      showErrorModal({
        key: `cfg-zk-set:${zkPath}`,
        title: '更新 ZooKeeper 节点数据失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleCreateZkNode = async () => {
    if (!targetAsset || !zkNewChildPath.trim().startsWith('/')) {
      message.warning('节点路径必须以 / 开头');
      return;
    }
    const cmdObj = {
      operation: 'create',
      path: zkNewChildPath.trim(),
      mode: 'persistent',
      data: zkNewChildData
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `ZooKeeper 创建节点: ${zkNewChildPath.trim()}`,
        targetAsset.id,
        '/'
      );
      setZkNewOpen(false);
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`ZNode ${zkNewChildPath.trim()} 已创建`);
      setZkNewOpen(false);
      void loadZookeeperRoot();
    } catch (err) {
      showErrorModal({
        key: `cfg-zk-create:${zkNewChildPath}`,
        title: '创建 ZooKeeper 节点失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDeleteZkNode = async () => {
    if (!targetAsset || !zkPath || zkPath === '/') return;
    const cmdObj = { operation: 'delete', path: zkPath, version: zkVersion };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `ZooKeeper 删除节点: ${zkPath}`,
        targetAsset.id,
        '/'
      );
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`ZNode ${zkPath} 已删除`);
      void loadZookeeperRoot();
    } catch (err) {
      showErrorModal({
        key: `cfg-zk-del:${zkPath}`,
        title: '删除 ZooKeeper 节点失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Nacos / Consul / etcd / ZooKeeper 配置与注册中心连接" />
      </div>
    );
  }

  const nacosNamespaces = Array.isArray(nacosOverview?.namespaces)
    ? (nacosOverview.namespaces as Array<Record<string, unknown>>)
    : [];
  const nacosConfigs = Array.isArray(nacosOverview?.items)
    ? (nacosOverview.items as Array<Record<string, unknown>>).filter((item) => {
        const q = filterText.trim().toLowerCase();
        return (
          !q ||
          String(item.dataId || '').toLowerCase().includes(q) ||
          String(item.group || '').toLowerCase().includes(q)
        );
      })
    : [];
  const nacosServices = Array.isArray(nacosOverview?.services)
    ? (nacosOverview.services as Array<unknown>)
    : [];

  const consulKeys = Array.isArray(consulOverview?.items)
    ? (consulOverview.items as unknown[])
        .map((k) => String(k))
        .filter((k) => !filterText.trim() || k.toLowerCase().includes(filterText.trim().toLowerCase()))
    : [];
  const consulServices =
    consulOverview?.services && typeof consulOverview.services === 'object'
      ? Object.values(consulOverview.services as Record<string, Record<string, unknown>>)
      : [];

  const etcdKeyRows = queryResultToRecords(etcdKeysRes).filter((rec) => {
    const q = filterText.trim().toLowerCase();
    return !q || Object.values(rec).some((v) => String(v ?? '').toLowerCase().includes(q));
  });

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
            <ApartmentOutlined style={{ color: c.accent }} />
            <Select
              size="small"
              style={{ width: 250 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Tag color="blue" style={{ margin: 0 }}>
              {engine.toUpperCase()}
            </Tag>
            {engine === 'nacos' && (
              <Select
                size="small"
                style={{ width: 170 }}
                value={nacosNs}
                onChange={(v) => {
                  setNacosNs(v);
                  void loadNacos(v);
                }}
                options={[
                  { value: 'public', label: 'namespace: public' },
                  ...nacosNamespaces
                    .map((ns) => ({
                      value: String(ns.namespace || 'public'),
                      label: String(ns.namespaceShowName || ns.namespace || 'public')
                    }))
                    .filter((o) => o.value && o.value !== 'public')
                ]}
              />
            )}
            {engine === 'etcd' && (
              <Input
                size="small"
                addonBefore="前缀"
                value={etcdPrefix}
                onChange={(e) => setEtcdPrefix(e.target.value)}
                onPressEnter={() => void loadEtcd()}
                style={{ width: 180 }}
              />
            )}
          </Space>

          <Space wrap size={6}>
            <Button
              size="small"
              icon={<ReloadOutlined spin={loading} />}
              onClick={() => {
                if (engine === 'nacos') void loadNacos();
                else if (engine === 'consul') void loadConsul();
                else if (engine === 'etcd') void loadEtcd();
                else void loadZookeeperRoot();
              }}
            >
              刷新
            </Button>
            {engine === 'nacos' && (
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setNacosDataId('');
                  setNacosGroup('DEFAULT_GROUP');
                  setNacosType('yaml');
                  setNacosContent('');
                  setNacosNewOpen(true);
                }}
              >
                新建配置
              </Button>
            )}
            {engine === 'consul' && (
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setConsulKey('');
                  setConsulValue('');
                  setConsulNewOpen(true);
                }}
              >
                新建 Key
              </Button>
            )}
            {engine === 'etcd' && (
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setEtcdSelectedKey('/app/config');
                  setEtcdValue('');
                  setEtcdNewOpen(true);
                }}
              >
                新建 Key
              </Button>
            )}
            {engine === 'zookeeper' && (
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setZkNewChildPath(zkPath === '/' ? '/new_node' : `${zkPath}/new_node`);
                  setZkNewChildData('');
                  setZkNewOpen(true);
                }}
              >
                新建 ZNode
              </Button>
            )}
            {!canDirectWrite && (
              <Tag color="warning" style={{ margin: 0 }}>
                配置修改需走审批工单
              </Tag>
            )}
          </Space>
        </div>

        <div style={{ flex: 1, minHeight: 0, overflow: 'hidden', display: 'flex', flexDirection: 'column' }}>
          {engine === 'nacos' && (
            <SplitPane
              direction="horizontal"
              defaultRatio={0.32}
              minFirstPx={250}
              minSecondPx={420}
              first={
                <Tabs
                  className="qs-workbench-tabs qs-workbench-tabs--inner"
                  size="small"
                  style={{ height: '100%' }}
                  items={[
                    {
                      key: 'configs',
                      label: `配置列表 (${nacosConfigs.length})`,
                      children: (
                        <div style={{ padding: 8, display: 'flex', flexDirection: 'column', gap: 8, height: '100%' }}>
                          <Input
                            size="small"
                            allowClear
                            placeholder="过滤 Data ID / Group"
                            value={filterText}
                            onChange={(e) => setFilterText(e.target.value)}
                          />
                          <div style={{ flex: 1, overflow: 'auto' }}>
                            <Table
                              size="small"
                              pagination={{ pageSize: 15, size: 'small' }}
                              rowKey={(r, i) => `${String(r.dataId || '')}:${String(r.group || '')}:${i}`}
                              dataSource={nacosConfigs}
                              onRow={(rec) => ({
                                style: {
                                  cursor: 'pointer',
                                  background:
                                    String(rec.dataId) === nacosDataId &&
                                    String(rec.group || 'DEFAULT_GROUP') === nacosGroup
                                      ? c.bgSelected
                                      : undefined
                                },
                                onClick: () =>
                                  void handleSelectNacosConfig(
                                    String(rec.dataId || ''),
                                    String(rec.group || 'DEFAULT_GROUP'),
                                    String(rec.type || 'yaml')
                                  )
                              })}
                              columns={[
                                { title: 'Data ID', dataIndex: 'dataId', ellipsis: true, render: (v: string) => <span className="qs-mono">{v}</span> },
                                { title: 'Group', dataIndex: 'group', width: 110, ellipsis: true },
                                { title: '格式', dataIndex: 'type', width: 65 }
                              ]}
                            />
                          </div>
                        </div>
                      )
                    },
                    {
                      key: 'services',
                      label: `注册服务 (${nacosServices.length})`,
                      children: (
                        <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                          <Table
                            size="small"
                            rowKey={(s, i) => `${String(s)}:${i}`}
                            dataSource={nacosServices.map((s) => ({ service: String(s) }))}
                            columns={[
                              {
                                title: '服务名称',
                                dataIndex: 'service',
                                render: (v: string) => (
                                  <Space size={6}>
                                    <CloudServerOutlined style={{ color: c.accent }} />
                                    <span className="qs-mono">{v}</span>
                                  </Space>
                                )
                              }
                            ]}
                          />
                        </div>
                      )
                    }
                  ]}
                />
              }
              second={
                <Tabs
                  className="qs-workbench-tabs qs-workbench-tabs--inner"
                  size="small"
                  style={{ height: '100%' }}
                  items={[
                    {
                      key: 'editor',
                      label: nacosDataId ? `配置详情 · ${nacosDataId}` : '配置编辑器',
                      children: (
                        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                          <Space wrap size={6}>
                            <Input
                              size="small"
                              addonBefore="Data ID"
                              value={nacosDataId}
                              onChange={(e) => setNacosDataId(e.target.value)}
                              style={{ width: 220 }}
                            />
                            <Input
                              size="small"
                              addonBefore="Group"
                              value={nacosGroup}
                              onChange={(e) => setNacosGroup(e.target.value)}
                              style={{ width: 180 }}
                            />
                            <Select
                              size="small"
                              style={{ width: 100 }}
                              value={nacosType}
                              onChange={setNacosType}
                              options={['yaml', 'json', 'xml', 'properties', 'text'].map((t) => ({
                                value: t,
                                label: t.toUpperCase()
                              }))}
                            />
                            <Button
                              size="small"
                              type="primary"
                              icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
                              onClick={() => void handlePublishNacos()}
                            >
                              {canDirectWrite ? '发布配置' : '转工单发布'}
                            </Button>
                            {nacosDataId && (
                              canDirectWrite ? (
                                <Popconfirm
                                  title={`确认删除配置 ${nacosDataId}？`}
                                  onConfirm={() => void handleDeleteNacos()}
                                >
                                  <Button size="small" danger icon={<DeleteOutlined />}>
                                    删除
                                  </Button>
                                </Popconfirm>
                              ) : (
                                <Button
                                  size="small"
                                  icon={<SendOutlined />}
                                  onClick={() => void handleDeleteNacos()}
                                >
                                  转工单删除
                                </Button>
                              )
                            )}
                          </Space>
                          <div style={{ flex: 1, minHeight: 260, display: 'flex', flexDirection: 'column' }}>
                            <CodeMirrorEditor
                              value={nacosContent}
                              onChange={setNacosContent}
                              language={guessEditorLanguage(nacosDataId, nacosType)}
                            />
                          </div>
                        </div>
                      )
                    },
                    {
                      key: 'history',
                      label: (
                        <span>
                          <HistoryOutlined /> 变更历史 ({nacosHistory.length})
                        </span>
                      ),
                      children: (
                        <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                          <Table
                            size="small"
                            rowKey={(r, i) => String(r.id || r.lastModifiedTime || i)}
                            dataSource={nacosHistory}
                            columns={[
                              { title: '版本 ID', dataIndex: 'id', width: 90 },
                              { title: '操作类型', dataIndex: 'opType', width: 90 },
                              { title: '操作人', dataIndex: 'srcUser', width: 120 },
                              { title: '变更时间', dataIndex: 'lastModifiedTime' }
                            ]}
                          />
                        </div>
                      )
                    }
                  ]}
                />
              }
            />
          )}

          {engine === 'consul' && (
            <SplitPane
              direction="horizontal"
              defaultRatio={0.32}
              minFirstPx={240}
              minSecondPx={420}
              first={
                <Tabs
                  className="qs-workbench-tabs qs-workbench-tabs--inner"
                  size="small"
                  style={{ height: '100%' }}
                  items={[
                    {
                      key: 'kv',
                      label: `KV 键目录 (${consulKeys.length})`,
                      children: (
                        <div style={{ padding: 8, display: 'flex', flexDirection: 'column', gap: 8, height: '100%' }}>
                          <Input
                            size="small"
                            allowClear
                            placeholder="过滤 Key 前缀"
                            value={filterText}
                            onChange={(e) => setFilterText(e.target.value)}
                          />
                          <div style={{ flex: 1, overflow: 'auto' }}>
                            <Table
                              size="small"
                              pagination={{ pageSize: 20, size: 'small' }}
                              rowKey={(r) => r.key}
                              dataSource={consulKeys.map((k) => ({ key: k }))}
                              onRow={(rec) => ({
                                style: {
                                  cursor: 'pointer',
                                  background: rec.key === consulKey ? c.bgSelected : undefined
                                },
                                onClick: () => void handleSelectConsulKey(rec.key)
                              })}
                              columns={[
                                {
                                  title: 'Consul Key',
                                  dataIndex: 'key',
                                  render: (v: string) => (
                                    <Space size={6}>
                                      <KeyOutlined style={{ color: c.accent }} />
                                      <span className="qs-mono">{v}</span>
                                    </Space>
                                  )
                                }
                              ]}
                            />
                          </div>
                        </div>
                      )
                    },
                    {
                      key: 'services',
                      label: `注册服务 (${consulServices.length})`,
                      children: (
                        <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                          <Table
                            size="small"
                            rowKey={(r, i) => String(r.ID || r.Service || i)}
                            dataSource={consulServices}
                            columns={[
                              { title: 'Service', dataIndex: 'Service', render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span> },
                              { title: 'Address', dataIndex: 'Address' },
                              { title: 'Port', dataIndex: 'Port', width: 70 }
                            ]}
                          />
                        </div>
                      )
                    }
                  ]}
                />
              }
              second={
                <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                  <Space wrap size={6}>
                    <Input
                      size="small"
                      addonBefore="Key"
                      value={consulKey}
                      onChange={(e) => setConsulKey(e.target.value)}
                      style={{ width: 320 }}
                    />
                    <Button
                      size="small"
                      type="primary"
                      icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
                      onClick={() => void handleSaveConsulKey()}
                    >
                      {canDirectWrite ? '保存 KV' : '转工单保存'}
                    </Button>
                    {consulKey && (
                      canDirectWrite ? (
                        <Popconfirm title={`确认删除 ${consulKey}？`} onConfirm={() => void handleDeleteConsulKey()}>
                          <Button size="small" danger icon={<DeleteOutlined />}>
                            删除
                          </Button>
                        </Popconfirm>
                      ) : (
                        <Button size="small" icon={<SendOutlined />} onClick={() => void handleDeleteConsulKey()}>
                          转工单删除
                        </Button>
                      )
                    )}
                  </Space>
                  <div style={{ flex: 1, minHeight: 260, display: 'flex', flexDirection: 'column' }}>
                    <CodeMirrorEditor
                      value={consulValue}
                      onChange={setConsulValue}
                      language={guessEditorLanguage(consulKey)}
                    />
                  </div>
                </div>
              }
            />
          )}

          {engine === 'etcd' && (
            <SplitPane
              direction="horizontal"
              defaultRatio={0.32}
              minFirstPx={240}
              minSecondPx={420}
              first={
                <Tabs
                  className="qs-workbench-tabs qs-workbench-tabs--inner"
                  size="small"
                  style={{ height: '100%' }}
                  items={[
                    {
                      key: 'keys',
                      label: `键空间 (${etcdKeyRows.length})`,
                      children: (
                        <div style={{ padding: 8, display: 'flex', flexDirection: 'column', gap: 8, height: '100%' }}>
                          <Input
                            size="small"
                            allowClear
                            placeholder="过滤 Key"
                            value={filterText}
                            onChange={(e) => setFilterText(e.target.value)}
                          />
                          <div style={{ flex: 1, overflow: 'auto' }}>
                            <Table
                              size="small"
                              pagination={{ pageSize: 20, size: 'small' }}
                              rowKey={(r) => String(r.__rowIndex)}
                              dataSource={etcdKeyRows}
                              onRow={(rec) => {
                                const firstCol = etcdKeysRes?.columns[0] || '';
                                const kName = String(rec[firstCol] ?? '');
                                return {
                                  style: {
                                    cursor: 'pointer',
                                    background: kName === etcdSelectedKey ? c.bgSelected : undefined
                                  },
                                  onClick: () => kName && void handleSelectEtcdKey(kName)
                                };
                              }}
                              columns={(etcdKeysRes?.columns || []).slice(0, 3).map((col) => ({
                                title: col,
                                dataIndex: col,
                                ellipsis: true,
                                render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                              }))}
                            />
                          </div>
                        </div>
                      )
                    },
                    {
                      key: 'status',
                      label: '集群状态',
                      children: (
                        <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                          <Table
                            size="small"
                            pagination={false}
                            rowKey={(r) => String(r.__rowIndex)}
                            dataSource={queryResultToRecords(etcdStatusRes)}
                            columns={(etcdStatusRes?.columns || []).map((col) => ({
                              title: col,
                              dataIndex: col,
                              render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                            }))}
                          />
                        </div>
                      )
                    }
                  ]}
                />
              }
              second={
                <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                  <Space wrap size={6}>
                    <Input
                      size="small"
                      addonBefore="Key"
                      value={etcdSelectedKey}
                      onChange={(e) => setEtcdSelectedKey(e.target.value)}
                      style={{ width: 320 }}
                    />
                    <Button
                      size="small"
                      type="primary"
                      icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
                      onClick={() => void handleSaveEtcdKey(false)}
                    >
                      {canDirectWrite ? '更新键值' : '转工单更新'}
                    </Button>
                    {etcdSelectedKey && (
                      canDirectWrite ? (
                        <Popconfirm title={`确认删除 ${etcdSelectedKey}？`} onConfirm={() => void handleDeleteEtcdKey()}>
                          <Button size="small" danger icon={<DeleteOutlined />}>
                            删除
                          </Button>
                        </Popconfirm>
                      ) : (
                        <Button size="small" icon={<SendOutlined />} onClick={() => void handleDeleteEtcdKey()}>
                          转工单删除
                        </Button>
                      )
                    )}
                  </Space>
                  <div style={{ flex: 1, minHeight: 260, display: 'flex', flexDirection: 'column' }}>
                    <CodeMirrorEditor
                      value={etcdValue}
                      onChange={setEtcdValue}
                      language={guessEditorLanguage(etcdSelectedKey)}
                    />
                  </div>
                </div>
              }
            />
          )}

          {engine === 'zookeeper' && (
            <SplitPane
              direction="horizontal"
              defaultRatio={0.28}
              minFirstPx={220}
              minSecondPx={420}
              first={
                <div style={{ padding: 8, height: '100%', overflow: 'auto', background: c.bgCanvas }}>
                  <Tree
                    showIcon
                    treeData={zkTree}
                    selectedKeys={[zkPath]}
                    onSelect={(keys) => {
                      const p = keys[0] ? String(keys[0]) : '';
                      if (p) void inspectZkNode(p);
                    }}
                    loadData={async (node) => {
                      const zkNode = node as unknown as ZkTreeNode;
                      const kids = await fetchZkChildren(zkNode.zkPath);
                      const attach = (list: ZkTreeNode[]): ZkTreeNode[] =>
                        list.map((item) =>
                          item.zkPath === zkNode.zkPath
                            ? { ...item, children: kids }
                            : item.children
                            ? { ...item, children: attach(item.children) }
                            : item
                        );
                      setZkTree((prev) => attach(prev));
                    }}
                  />
                </div>
              }
              second={
                <Tabs
                  className="qs-workbench-tabs qs-workbench-tabs--inner"
                  size="small"
                  style={{ height: '100%' }}
                  items={[
                    {
                      key: 'data',
                      label: `ZNode 数据 · ${zkPath}`,
                      children: (
                        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                          {zkStatText && <Alert type="info" message={zkStatText} />}
                          <Space wrap size={6}>
                            <Button
                              size="small"
                              type="primary"
                              icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
                              onClick={() => void handleSaveZkData()}
                            >
                              {canDirectWrite ? '保存节点数据' : '转工单修改'}
                            </Button>
                            {zkPath !== '/' && (
                              canDirectWrite ? (
                                <Popconfirm title={`确认删除 ZNode ${zkPath}？`} onConfirm={() => void handleDeleteZkNode()}>
                                  <Button size="small" danger icon={<DeleteOutlined />}>
                                    删除节点
                                  </Button>
                                </Popconfirm>
                              ) : (
                                <Button size="small" icon={<SendOutlined />} onClick={() => void handleDeleteZkNode()}>
                                  转工单删除
                                </Button>
                              )
                            )}
                          </Space>
                          <div style={{ flex: 1, minHeight: 240, display: 'flex', flexDirection: 'column' }}>
                            <CodeMirrorEditor
                              value={zkDataText}
                              onChange={setZkDataText}
                              language={guessEditorLanguage(zkPath, zkDataText.trim().startsWith('{') ? 'json' : undefined)}
                            />
                          </div>
                        </div>
                      )
                    },
                    {
                      key: 'acl',
                      label: 'ACL 权限',
                      children: (
                        <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                          <Table
                            size="small"
                            pagination={false}
                            rowKey={(r) => String(r.__rowIndex)}
                            dataSource={queryResultToRecords(zkAclRes)}
                            columns={(zkAclRes?.columns || []).map((col) => ({
                              title: col,
                              dataIndex: col,
                              render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                            }))}
                          />
                        </div>
                      )
                    }
                  ]}
                />
              }
            />
          )}
        </div>

        <Modal
          title="新建 Nacos 配置"
          open={nacosNewOpen}
          onCancel={() => setNacosNewOpen(false)}
          onOk={() => void handlePublishNacos()}
          okText={canDirectWrite ? '发布配置' : '转工单审批'}
          width={620}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Space wrap>
              <Input
                addonBefore="Data ID"
                value={nacosDataId}
                onChange={(e) => setNacosDataId(e.target.value)}
                style={{ width: 240 }}
              />
              <Input
                addonBefore="Group"
                value={nacosGroup}
                onChange={(e) => setNacosGroup(e.target.value)}
                style={{ width: 200 }}
              />
              <Select
                value={nacosType}
                onChange={setNacosType}
                style={{ width: 110 }}
                options={['yaml', 'json', 'xml', 'properties', 'text'].map((t) => ({ value: t, label: t }))}
              />
            </Space>
            <div style={{ height: 220 }}>
              <CodeMirrorEditor
                value={nacosContent}
                onChange={setNacosContent}
                language={guessEditorLanguage(nacosDataId, nacosType)}
              />
            </div>
          </Space>
        </Modal>

        <Modal
          title="新建 Consul KV"
          open={consulNewOpen}
          onCancel={() => setConsulNewOpen(false)}
          onOk={() => void handleSaveConsulKey()}
          okText={canDirectWrite ? '写入 KV' : '转工单审批'}
          width={560}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input addonBefore="Key 路径" value={consulKey} onChange={(e) => setConsulKey(e.target.value)} />
            <div style={{ height: 200 }}>
              <CodeMirrorEditor value={consulValue} onChange={setConsulValue} language={guessEditorLanguage(consulKey)} />
            </div>
          </Space>
        </Modal>

        <Modal
          title="新建 etcd Key"
          open={etcdNewOpen}
          onCancel={() => setEtcdNewOpen(false)}
          onOk={() => void handleSaveEtcdKey(true)}
          okText={canDirectWrite ? '创建 Key' : '转工单审批'}
          width={560}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input addonBefore="Key" value={etcdSelectedKey} onChange={(e) => setEtcdSelectedKey(e.target.value)} />
            <div style={{ height: 200 }}>
              <CodeMirrorEditor value={etcdValue} onChange={setEtcdValue} language={guessEditorLanguage(etcdSelectedKey)} />
            </div>
          </Space>
        </Modal>

        <Modal
          title="新建 ZooKeeper ZNode"
          open={zkNewOpen}
          onCancel={() => setZkNewOpen(false)}
          onOk={() => void handleCreateZkNode()}
          okText={canDirectWrite ? '创建节点' : '转工单审批'}
          width={560}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input addonBefore="节点路径" value={zkNewChildPath} onChange={(e) => setZkNewChildPath(e.target.value)} />
            <div style={{ height: 180 }}>
              <CodeMirrorEditor value={zkNewChildData} onChange={setZkNewChildData} language="text" />
            </div>
          </Space>
        </Modal>
      </div>
    </ProdWatermarkGuard>
  );
};
