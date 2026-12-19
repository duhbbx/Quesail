import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Button, Empty, Input, Segmented, Select, Space, Tag, Typography, message } from 'antd';
import {
  CopyOutlined,
  DeleteOutlined,
  DownloadOutlined,
  FolderOutlined,
  FormOutlined,
  HistoryOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  SaveOutlined,
  SearchOutlined,
  TeamOutlined,
  UploadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { queryPortalApi, type QueryLibraryMeta } from '../../api/queryPortalClient';
import { QueryTemplateRunnerModal } from './QueryTemplateRunnerModal';
import { QueryVersionHistoryModal } from './QueryVersionHistoryModal';
import { QueryGitSyncDrawer } from './QueryGitSyncDrawer';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import { scanSqlParameters } from '../../utils/sqlParameters';
import {
  deleteQueryItem,
  exportSavedQueriesJson,
  importSavedQueriesJson,
  loadSavedQueries,
  saveQueryItem,
  type SavedQueryItem
} from './queryLibraryStore';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';

interface QueryLibraryEntry extends SavedQueryItem {
  visibility?: 'private' | 'team';
  createdBy?: string;
}

interface QueryLibraryTabViewProps {
  dbAssets: AssetItem[];
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

export const QueryLibraryTabView: React.FC<QueryLibraryTabViewProps> = ({ dbAssets, onOpenInQuery }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const fileInputRef = useRef<HTMLInputElement | null>(null);

  const [items, setItems] = useState<QueryLibraryEntry[]>(() => loadSavedQueries());
  const [selectedId, setSelectedId] = useState<string>(() => items[0]?.id || '');
  const [keyword, setKeyword] = useState('');
  const [tagFilter, setTagFilter] = useState<string>('ALL');
  const [folderFilter, setFolderFilter] = useState<string>('ALL');
  const [visFilter, setVisFilter] = useState<'all' | 'team' | 'private'>('all');
  const [metaMap, setMetaMap] = useState<Record<string, QueryLibraryMeta>>({});
  const [folderDraft, setFolderDraft] = useState('');
  const [runnerOpen, setRunnerOpen] = useState(false);
  const [historyOpen, setHistoryOpen] = useState(false);

  const [titleDraft, setTitleDraft] = useState('');
  const [descDraft, setDescDraft] = useState('');
  const [tagsDraft, setTagsDraft] = useState<string[]>([]);
  const [assetIdDraft, setAssetIdDraft] = useState<string | undefined>(undefined);
  const [visDraft, setVisDraft] = useState<'private' | 'team'>('team');
  const [sqlDraft, setSqlDraft] = useState('');
  const [gitSyncOpen, setGitSyncOpen] = useState(false);

  const refreshFromServerAndLocal = useCallback(async () => {
    const localList = loadSavedQueries();
    try {
      const [serverRes, metaRes] = await Promise.all([
        api.listSavedQueries(),
        queryPortalApi.listMeta().catch(() => ({ items: {} }))
      ]);
      setMetaMap(metaRes.items || {});
      const map = new Map<string, QueryLibraryEntry>();
      serverRes.items.forEach((s) =>
        map.set(s.id, {
          id: s.id,
          title: s.title,
          description: s.description || '',
          sql: s.sql,
          tags: s.tags || [],
          assetId: s.assetId,
          database: s.database,
          visibility: s.visibility,
          createdBy: s.createdBy,
          updatedMs: s.updatedMs
        })
      );
      localList.forEach((loc) => {
        if (!map.has(loc.id)) {
          map.set(loc.id, { ...loc, visibility: 'private' });
        }
      });
      setItems(Array.from(map.values()).sort((a, b) => b.updatedMs - a.updatedMs));
    } catch {
      setItems(localList);
    }
  }, []);

  useEffect(() => {
    void refreshFromServerAndLocal();
    const sync = () => {
      void refreshFromServerAndLocal();
    };
    window.addEventListener('quesail:query-library-changed', sync);
    return () => window.removeEventListener('quesail:query-library-changed', sync);
  }, [refreshFromServerAndLocal]);

  const selectedItem = useMemo(
    () => items.find((i) => i.id === selectedId) || items[0] || null,
    [items, selectedId]
  );

  useEffect(() => {
    if (selectedItem) {
      setTitleDraft(selectedItem.title);
      setDescDraft(selectedItem.description);
      setTagsDraft(selectedItem.tags);
      setAssetIdDraft(selectedItem.assetId);
      setVisDraft(selectedItem.visibility || 'team');
      setFolderDraft(metaMap[selectedItem.id]?.folder || '');
      setSqlDraft(selectedItem.sql);
    }
  }, [selectedItem?.id, metaMap]);

  const allFolders = useMemo(() => {
    const s = new Set<string>();
    items.forEach((it) => {
      const f = metaMap[it.id]?.folder;
      if (f) s.add(f);
    });
    return Array.from(s).sort();
  }, [items, metaMap]);

  const allTags = useMemo(() => {
    const s = new Set<string>();
    items.forEach((it) => it.tags.forEach((t) => s.add(t)));
    return Array.from(s);
  }, [items]);

  const filtered = useMemo(() => {
    const kw = keyword.trim().toLowerCase();
    return items.filter((it) => {
      if (visFilter !== 'all' && (it.visibility || 'private') !== visFilter) return false;
      if (tagFilter !== 'ALL' && !it.tags.includes(tagFilter)) return false;
      const folderVal = metaMap[it.id]?.folder || '';
      if (folderFilter === '__UNFILED__' && folderVal !== '') return false;
      if (folderFilter !== 'ALL' && folderFilter !== '__UNFILED__' && folderVal !== folderFilter) return false;
      if (!kw) return true;
      return (
        it.title.toLowerCase().includes(kw) ||
        it.description.toLowerCase().includes(kw) ||
        it.sql.toLowerCase().includes(kw) ||
        folderVal.toLowerCase().includes(kw) ||
        it.tags.some((t) => t.toLowerCase().includes(kw))
      );
    });
  }, [items, keyword, tagFilter, folderFilter, visFilter, metaMap]);

  const handleCreateNew = async () => {
    const title = `新建保存查询 ${items.length + 1}`;
    const sql = '-- 在此编写可复用的 SQL 模板\nSELECT 1;\n';
    try {
      const created = await api.upsertSavedQuery({
        title,
        description: '',
        tags: ['团队共享'],
        visibility: 'team',
        sql
      });
      await refreshFromServerAndLocal();
      setSelectedId(created.id);
      message.success('已新建团队查询脚本');
      return;
    } catch {
      const localCreated = saveQueryItem({ title, description: '', tags: ['自定义'], sql });
      setItems(loadSavedQueries());
      setSelectedId(localCreated.id);
      message.success('已新建本地查询脚本');
    }
  };

  const handleSave = async () => {
    try {
      const isSeed = selectedItem?.id?.startsWith('seed-');
      const saved = await api.upsertSavedQuery({
        id: isSeed ? undefined : selectedItem?.id,
        title: titleDraft || '未命名查询',
        description: descDraft,
        tags: tagsDraft,
        assetId: assetIdDraft,
        visibility: visDraft,
        sql: sqlDraft
      });
      await queryPortalApi
        .saveMeta(saved.id, { folder: folderDraft, sql: sqlDraft, note: descDraft || '' })
        .then((mr) => setMetaMap((prev) => ({ ...prev, [saved.id]: mr.item })))
        .catch(() => {});
      await refreshFromServerAndLocal();
      setSelectedId(saved.id);
      message.success(`已保存到服务端查询库 "${saved.title}"`);
    } catch {
      const saved = saveQueryItem({
        id: selectedItem?.id,
        title: titleDraft,
        description: descDraft,
        tags: tagsDraft,
        assetId: assetIdDraft,
        sql: sqlDraft
      });
      setItems(loadSavedQueries());
      setSelectedId(saved.id);
      message.success(`已保存 "${saved.title}"`);
    }
  };

  const handleDelete = async () => {
    if (!selectedItem) return;
    try {
      await api.deleteSavedQuery(selectedItem.id);
    } catch {
      // ignore if local-only
    }
    deleteQueryItem(selectedItem.id);
    await refreshFromServerAndLocal();
    setSelectedId('');
    message.success('已从查询库移除');
  };

  const handleExportAll = () => {
    const content = exportSavedQueriesJson();
    const blob = new Blob([content], { type: 'application/json;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-query-library-${Date.now()}.json`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出查询库 JSON');
  };

  return (
    <div className="qs-flat-pane">
      <input
        ref={fileInputRef}
        type="file"
        accept=".json"
        style={{ display: 'none' }}
        onChange={async (e) => {
          const f = e.target.files?.[0];
          e.target.value = '';
          if (!f) return;
          try {
            const text = await f.text();
            const count = importSavedQueriesJson(text);
            await refreshFromServerAndLocal();
            message.success(`已导入 ${count} 条保存查询`);
          } catch (err) {
            showErrorModal({ key: 'query-lib-import', title: '导入保存查询 JSON 失败', error: err });
          }
        }}
      />

      <div style={{ padding: '4px 8px', borderBottom: `1px solid ${c.borderSubtle}`, display: 'flex', gap: 6, flexWrap: 'wrap', alignItems: 'center' }}>
        <FolderOutlined style={{ fontSize: 12, color: c.textMuted }} />
        <Select
          size="small"
          value={folderFilter}
          onChange={setFolderFilter}
          style={{ width: 200 }}
          options={[
            { value: 'ALL', label: '全部目录' },
            { value: '__UNFILED__', label: '未分组' },
            ...allFolders.map((f) => ({ value: f, label: f }))
          ]}
        />
      </div>
      <SplitPane
        direction="horizontal"
        storageKey="quesail_wb_query_library_split_v1"
        defaultRatio={0.34}
        minFirstPx={240}
        minSecondPx={380}
        first={
          <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}` }}>
            <div style={{ padding: 8, borderBottom: `1px solid ${c.borderSubtle}`, display: 'flex', flexDirection: 'column', gap: 6 }}>
              <Space wrap size={6}>
                <Button size="small" type="primary" icon={<PlusOutlined />} onClick={() => void handleCreateNew()}>
                  新建脚本
                </Button>
                <Button size="small" icon={<UploadOutlined />} onClick={() => fileInputRef.current?.click()}>
                  导入
                </Button>
                <Button size="small" icon={<DownloadOutlined />} onClick={handleExportAll}>
                  导出
                </Button>
                <Button size="small" onClick={() => setGitSyncOpen(true)}>
                  Git 同步
                </Button>
              </Space>
              <Segmented
                size="small"
                block
                value={visFilter}
                onChange={(v) => setVisFilter(v as 'all' | 'team' | 'private')}
                options={[
                  { value: 'all', label: '全部' },
                  { value: 'team', label: '团队共享' },
                  { value: 'private', label: '我的私有' }
                ]}
              />
              <Input
                size="small"
                prefix={<SearchOutlined style={{ color: c.textMuted }} />}
                placeholder="搜索名称、SQL 内容或标签..."
                value={keyword}
                onChange={(e) => setKeyword(e.target.value)}
                allowClear
              />
              <Select
                size="small"
                style={{ width: '100%' }}
                value={tagFilter}
                onChange={setTagFilter}
                options={[
                  { value: 'ALL', label: `全部标签 (${items.length})` },
                  ...allTags.map((t) => ({ value: t, label: t }))
                ]}
              />
            </div>

            <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
              {filtered.length === 0 ? (
                <Empty style={{ marginTop: 40 }} description="未找到匹配的保存查询" />
              ) : (
                filtered.map((item) => {
                  const active = item.id === selectedItem?.id;
                  return (
                    <div
                      key={item.id}
                      onClick={() => setSelectedId(item.id)}
                      style={{
                        padding: '8px 10px',
                        cursor: 'pointer',
                        borderBottom: `1px solid ${c.borderSubtle}`,
                        background: active ? c.bgSelected : 'transparent',
                        borderLeft: `3px solid ${active ? c.accent : 'transparent'}`
                      }}
                    >
                      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 6 }}>
                        <span style={{ fontWeight: 600, fontSize: 13, color: c.textPrimary }}>{item.title}</span>
                        <Tag color={item.visibility === 'team' ? 'blue' : 'default'} style={{ margin: 0, fontSize: 10 }}>
                          {item.visibility === 'team' ? '团队' : '私有'}
                        </Tag>
                      </div>
                      {item.description && (
                        <Typography.Text type="secondary" ellipsis style={{ fontSize: 11.5, display: 'block' }}>
                          {item.description}
                        </Typography.Text>
                      )}
                      <Space size={4} wrap style={{ marginTop: 4 }}>
                        {item.tags.map((tg) => (
                          <Tag key={tg} style={{ margin: 0, fontSize: 10.5 }}>
                            {tg}
                          </Tag>
                        ))}
                        {scanSqlParameters(item.sql).params.length > 0 && (
                          <Tag color="purple" style={{ margin: 0, fontSize: 10.5 }}>
                            参数 {scanSqlParameters(item.sql).params.length}
                          </Tag>
                        )}
                      </Space>
                    </div>
                  );
                })
              )}
            </div>
          </div>
        }
        second={
          selectedItem ? (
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
                <Space wrap size={6}>
                  <Button size="small" type="primary" icon={<SaveOutlined />} onClick={() => void handleSave()}>
                    保存并同步
                  </Button>
                  <Button
                    size="small"
                    icon={<PlayCircleOutlined />}
                    onClick={() => onOpenInQuery(sqlDraft, titleDraft || selectedItem.title, assetIdDraft)}
                  >
                    在查询页打开
                  </Button>
                  <Button
                    size="small"
                    icon={<FormOutlined />}
                    onClick={() => setRunnerOpen(true)}
                  >
                    参数查数
                  </Button>
                  <Button
                    size="small"
                    icon={<HistoryOutlined />}
                    onClick={() => setHistoryOpen(true)}
                  >
                    版本历史 ({selectedItem ? (metaMap[selectedItem.id]?.revisions?.length || 0) : 0})
                  </Button>
                  <Button
                    size="small"
                    icon={<CopyOutlined />}
                    onClick={() => {
                      navigator.clipboard?.writeText(sqlDraft);
                      message.success('已复制 SQL');
                    }}
                  >
                    复制 SQL
                  </Button>
                  {scanSqlParameters(sqlDraft).params.map((prm) => (
                    <Tag key={prm} color="purple" style={{ margin: 0 }}>
                      {prm}
                    </Tag>
                  ))}
                </Space>
                <Button size="small" danger icon={<DeleteOutlined />} onClick={() => void handleDelete()}>
                  删除
                </Button>
              </div>

              <div style={{ padding: '8px 10px', borderBottom: `1px solid ${c.borderSubtle}`, display: 'flex', flexDirection: 'column', gap: 6, flexShrink: 0 }}>
                <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap' }}>
                  <Input
                    size="small"
                    addonBefore="名称"
                    value={titleDraft}
                    onChange={(e) => setTitleDraft(e.target.value)}
                    style={{ flex: 1, minWidth: 200 }}
                  />
                  <Select
                    size="small"
                    style={{ width: 140 }}
                    value={visDraft}
                    onChange={(v) => setVisDraft(v)}
                    suffixIcon={<TeamOutlined />}
                    options={[
                      { value: 'team', label: '团队共享' },
                      { value: 'private', label: '仅自己可见' }
                    ]}
                  />
                  <AssetSelect
                    assets={dbAssets}
                    size="small"
                    allowClear
                    showEnv={false}
                    placeholder="关联数据源（可选）"
                    value={assetIdDraft}
                    onChange={setAssetIdDraft}
                    style={{ width: 200 }}
                  />
                </div>
                <div style={{ display: 'flex', gap: 8, flexWrap: 'wrap' }}>
                  <Input
                    size="small"
                    addonBefore="说明"
                    value={descDraft}
                    onChange={(e) => setDescDraft(e.target.value)}
                    style={{ flex: 1, minWidth: 180 }}
                  />
                  <Input
                    size="small"
                    addonBefore={<FolderOutlined />}
                    placeholder="目录路径，如 运营报表/订单"
                    value={folderDraft}
                    onChange={(e) => setFolderDraft(e.target.value)}
                    style={{ width: 200 }}
                  />
                  <Select
                    mode="tags"
                    size="small"
                    placeholder="标签（回车新增）"
                    value={tagsDraft}
                    onChange={setTagsDraft}
                    style={{ width: 240 }}
                    options={allTags.map((tg) => ({ value: tg, label: tg }))}
                  />
                </div>
              </div>

              <div style={{ flex: '1 1 0', minHeight: 120, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                <CodeMirrorEditor
                  value={sqlDraft}
                  onChange={setSqlDraft}
                  language="sql"
                  dialect={dbAssets.find((a) => a.id === assetIdDraft)?.driverKey}
                  flat
                />
              </div>
            </div>
          ) : (
            <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
              <Empty description="请在左侧选择或新建保存的 SQL 脚本" />
            </div>
          )
        }
      />
      {selectedItem && (
        <>
          <QueryTemplateRunnerModal
            open={runnerOpen}
            onClose={() => setRunnerOpen(false)}
            queryId={selectedItem.id}
            title={titleDraft || selectedItem.title}
            sql={sqlDraft}
            defaultAssetId={assetIdDraft}
            dbAssets={dbAssets}
            savedSpecs={metaMap[selectedItem.id]?.paramSpecs || []}
            onSpecsSaved={(specs) =>
              setMetaMap((prev) => ({
                ...prev,
                [selectedItem.id]: {
                  ...(prev[selectedItem.id] || { queryId: selectedItem.id, updatedMs: Date.now() }),
                  paramSpecs: specs
                }
              }))
            }
          />
          <QueryVersionHistoryModal
            open={historyOpen}
            onClose={() => setHistoryOpen(false)}
            title={titleDraft || selectedItem.title}
            currentSql={sqlDraft}
            revisions={metaMap[selectedItem.id]?.revisions || []}
            onRestoreVersion={(sql, ver) => {
              setSqlDraft(sql);
              message.success(`已载入历史版本 v${ver}，点击「保存」可正式生效`);
            }}
          />
        </>
      )}
      <QueryGitSyncDrawer
        open={gitSyncOpen}
        onClose={() => setGitSyncOpen(false)}
        onSynced={() => void refreshFromServerAndLocal()}
      />
    </div>
  );
};
