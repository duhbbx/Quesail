import React, { useEffect, useMemo, useState } from 'react';
import { Input, Modal, Space, Tag, Typography } from 'antd';
import {
  BgColorsOutlined,
  BookOutlined,
  CloudServerOutlined,
  CodeOutlined,
  DatabaseOutlined,
  DeploymentUnitOutlined,
  DiffOutlined,
  ExperimentOutlined,
  HistoryOutlined,
  PlusOutlined,
  SearchOutlined,
  TableOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../../themes/tokens';
import type { AssetItem, CatalogNode } from '../../types/api';

interface PaletteAction {
  id: string;
  category: string;
  title: string;
  subtitle?: string;
  icon: React.ReactNode;
  run: () => void;
}

interface CommandPaletteModalProps {
  open: boolean;
  onClose: () => void;
  dbAssets: AssetItem[];
  catalogObjects: CatalogNode[];
  onSelectAsset: (assetId: string) => void;
  onNewQuery: () => void;
  onOpenHistory: () => void;
  onOpenObject: (node: CatalogNode) => void;
  onOpenTool?: (tool: 'query_library' | 'er_diagram' | 'schema_compare' | 'data_generator') => void;
  onOpenSshOps?: () => void;
}

export const CommandPaletteModal: React.FC<CommandPaletteModalProps> = ({
  open,
  onClose,
  dbAssets,
  catalogObjects,
  onSelectAsset,
  onNewQuery,
  onOpenHistory,
  onOpenObject,
  onOpenTool,
  onOpenSshOps
}) => {
  const { themeSpec, setThemeId } = useApp();
  const { lang } = useI18n();
  const [query, setQuery] = useState('');
  const [activeIndex, setActiveIndex] = useState(0);

  useEffect(() => {
    if (open) {
      setQuery('');
      setActiveIndex(0);
    }
  }, [open]);

  const allActions = useMemo<PaletteAction[]>(() => {
    const list: PaletteAction[] = [
      {
        id: 'act-new-query',
        category: '工作台动作',
        title: '新建 SQL 查询标签页',
        subtitle: '在当前数据源下创建新的查询草稿',
        icon: <PlusOutlined style={{ color: themeSpec.colors.accent }} />,
        run: onNewQuery
      },
      {
        id: 'act-history',
        category: '工作台动作',
        title: '打开 SQL 执行历史',
        subtitle: '浏览并复用近期执行过的 SQL 语句',
        icon: <HistoryOutlined style={{ color: themeSpec.colors.accent }} />,
        run: onOpenHistory
      }
    ];

    if (onOpenTool) {
      list.push(
        {
          id: 'tool-query-lib',
          category: '工作台工具',
          title: '打开查询库 (Saved Queries)',
          subtitle: '管理与复用保存的 SQL 脚本与分析模板',
          icon: <BookOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('query_library')
        },
        {
          id: 'tool-er-diagram',
          category: '工作台工具',
          title: '打开 ER 模型图 (ER Diagram)',
          subtitle: '自动逆向库表列、主外键与 Mermaid ER 导出',
          icon: <DeploymentUnitOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('er_diagram')
        },
        {
          id: 'tool-schema-compare',
          category: '工作台工具',
          title: '打开结构对比与同步 (Schema Compare)',
          subtitle: '跨数据源对比表结构差异并生成同步 DDL',
          icon: <DiffOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('schema_compare')
        },
        {
          id: 'tool-data-generator',
          category: '工作台工具',
          title: '打开数据生成器 (Data Generator)',
          subtitle: '按字段规则批量生成测试数据与 INSERT 脚本',
          icon: <ExperimentOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('data_generator')
        }
      );
    }

    if (onOpenSshOps) {
      list.push({
        id: 'tool-ssh-ops',
        category: '工作台工具',
        title: '打开 SSH 运维终端标签页',
        subtitle: '在工作台新建或切换 SSH / SFTP / ServerOps 标签',
        icon: <CloudServerOutlined style={{ color: themeSpec.colors.accent }} />,
        run: onOpenSshOps
      });
    }

    dbAssets.forEach((asset) => {
      list.push({
        id: `asset-${asset.id}`,
        category: '切换数据源',
        title: asset.assetName,
        subtitle: `${asset.driverKey} · ${asset.host}:${asset.port} · ${asset.envTier.toUpperCase()}`,
        icon: <DatabaseOutlined style={{ color: themeSpec.colors.success }} />,
        run: () => onSelectAsset(asset.id)
      });
    });

    catalogObjects.forEach((obj) => {
      const fullName = obj.schema ? `${obj.schema}.${obj.name}` : obj.name;
      const isData = obj.kind === 'table' || obj.kind === 'view' || obj.kind === 'materialized_view';
      list.push({
        id: `obj-${obj.id}`,
        category: isData ? '打开数据对象' : '打开源码对象',
        title: fullName,
        subtitle: `${obj.kind}${obj.comment ? ` · ${obj.comment}` : ''}`,
        icon: isData ? (
          <TableOutlined style={{ color: themeSpec.colors.accent }} />
        ) : (
          <CodeOutlined style={{ color: themeSpec.colors.warning }} />
        ),
        run: () => onOpenObject(obj)
      });
    });

    Object.values(QUESAIL_THEMES).forEach((th) => {
      list.push({
        id: `theme-${th.id}`,
        category: '切换主题',
        title: lang === 'en_US' ? th.nameEn : th.nameZh,
        subtitle: lang === 'en_US' ? th.descriptionEn : th.descriptionZh,
        icon: <BgColorsOutlined style={{ color: th.colors.accent }} />,
        run: () => setThemeId(th.id as QuesailThemeId)
      });
    });

    return list;
  }, [dbAssets, catalogObjects, onNewQuery, onOpenHistory, onSelectAsset, onOpenObject, onOpenTool, onOpenSshOps, setThemeId, lang, themeSpec]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    if (!q) return allActions.slice(0, 18);
    return allActions
      .filter(
        (a) =>
          a.title.toLowerCase().includes(q) ||
          a.category.toLowerCase().includes(q) ||
          (a.subtitle || '').toLowerCase().includes(q)
      )
      .slice(0, 24);
  }, [allActions, query]);

  useEffect(() => {
    setActiveIndex(0);
  }, [filtered.length, query]);

  const executeItem = (item?: PaletteAction) => {
    if (!item) return;
    onClose();
    item.run();
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      closable={false}
      width={620}
      styles={{ body: { padding: 12 } }}
    >
      <Space direction="vertical" style={{ width: '100%' }} size={10}>
        <Input
          autoFocus
          size="large"
          prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
          placeholder="输入命令、数据源名称、表名、对象或主题名称 (↑↓ 选择，Enter 执行)"
          value={query}
          onChange={(e) => setQuery(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === 'ArrowDown') {
              e.preventDefault();
              setActiveIndex((i) => Math.min(filtered.length - 1, i + 1));
            } else if (e.key === 'ArrowUp') {
              e.preventDefault();
              setActiveIndex((i) => Math.max(0, i - 1));
            } else if (e.key === 'Enter') {
              e.preventDefault();
              executeItem(filtered[activeIndex]);
            }
          }}
        />

        <div style={{ maxHeight: 360, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 4 }}>
          {filtered.length === 0 ? (
            <Typography.Text type="secondary" style={{ padding: 16, textAlign: 'center' }}>
              未匹配到相关命令或对象
            </Typography.Text>
          ) : (
            filtered.map((item, idx) => {
              const active = idx === activeIndex;
              return (
                <div
                  key={item.id}
                  onMouseEnter={() => setActiveIndex(idx)}
                  onClick={() => executeItem(item)}
                  style={{
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    gap: 10,
                    padding: '8px 10px',
                    borderRadius: 6,
                    cursor: 'pointer',
                    background: active ? themeSpec.colors.bgSelected : 'transparent',
                    color: active ? themeSpec.colors.textSelected : themeSpec.colors.textPrimary,
                    border: `1px solid ${active ? themeSpec.colors.accentBorder : 'transparent'}`
                  }}
                >
                  <Space size={10} style={{ minWidth: 0 }}>
                    {item.icon}
                    <div style={{ minWidth: 0 }}>
                      <div style={{ fontWeight: 500, fontSize: 13 }}>{item.title}</div>
                      {item.subtitle && (
                        <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                          {item.subtitle}
                        </Typography.Text>
                      )}
                    </div>
                  </Space>
                  <Tag style={{ margin: 0 }}>{item.category}</Tag>
                </div>
              );
            })
          )}
        </div>
      </Space>
    </Modal>
  );
};
