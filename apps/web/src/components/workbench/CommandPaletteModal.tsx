import React, { useEffect, useMemo, useState } from 'react';
import { Input, Modal, Space, Tag, Typography } from 'antd';
import {
  BgColorsOutlined,
  BookOutlined,
  BranchesOutlined,
  CloudServerOutlined,
  CloudSyncOutlined,
  ClusterOutlined,
  CodeOutlined,
  DeploymentUnitOutlined,
  DiffOutlined,
  ExperimentOutlined,
  HistoryOutlined,
  PlusOutlined,
  RadarChartOutlined,
  RobotOutlined,
  SearchOutlined,
  SwapOutlined,
  TableOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../../themes/tokens';
import type { AssetItem, CatalogNode } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';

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
  onOpenTool?: (
    tool:
      | 'query_library'
      | 'er_diagram'
      | 'schema_compare'
      | 'data_generator'
      | 'data_compare'
      | 'object_search'
      | 'redis_browser'
      | 'infra_browser'
      | 'migration'
      | 'data_tasks'
      | 'nosql_mq'
      | 'sql_notebook'
      | 'local_file_analytics'
      | 'bi_reports'
      | 'datalake_browser'
      | 'olap_ops'
      | 'online_ddl'
      | 'data_catalog'
      | 'data_quality'
      | 'schema_time_machine'
  ) => void;
  onOpenSshOps?: () => void;
  onOpenAi?: () => void;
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
  onOpenSshOps,
  onOpenAi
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
        },
        {
          id: 'tool-data-compare',
          category: '工作台工具',
          title: '打开数据对比与同步 (Data Compare)',
          subtitle: '按主键逐行比对两张表的数据差异并生成同步 SQL',
          icon: <SwapOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('data_compare')
        },
        {
          id: 'tool-object-search',
          category: '工作台工具',
          title: '全局对象搜索 (Object Search)',
          subtitle: '跨表/视图/列/函数快速检索并跳转结构与数据',
          icon: <SearchOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('object_search')
        },
        {
          id: 'tool-migration',
          category: '工作台工具',
          title: '跨库数据迁移任务 (SSE)',
          subtitle: '配置源目库、Dry-Run 预检与分阶段并发迁移监控',
          icon: <CloudSyncOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('migration')
        },
        {
          id: 'tool-data-tasks',
          category: '工作台工具',
          title: '数据任务与血缘 (脱敏导出 / 定时 SQL / 依赖图)',
          subtitle: '管理异步脱敏导出、定时 SQL 推送及数据库对象依赖血缘',
          icon: <BranchesOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('data_tasks')
        },
        {
          id: 'tool-redis-browser',
          category: '多模数据源',
          title: '打开 Redis 浏览器',
          subtitle: 'SCAN 键空间浏览、TTL 查看与带生产保护的 CLI 执行',
          icon: <ThunderboltOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('redis_browser')
        },
        {
          id: 'tool-nosql-mq',
          category: '多模数据源',
          title: '打开 NoSQL / MQ 浏览器 (MongoDB / Kafka / ZK / ClickHouse)',
          subtitle: '多模数据源集合、Topic、ZNode 与数据采样检视',
          icon: <ClusterOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('nosql_mq')
        },
        {
          id: 'tool-infra-browser',
          category: '多模数据源',
          title: '打开基础设施面板 (ES / Nacos / Consul)',
          subtitle: '统一巡检集群状态、索引与配置中心元数据',
          icon: <RadarChartOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('infra_browser')
        },
        {
          id: 'tool-sql-notebook',
          category: '研发与分析',
          title: '打开 SQL 笔记本',
          subtitle: 'Markdown + 多 SQL Cell 交互式复盘与报告导出',
          icon: <CodeOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('sql_notebook')
        },
        {
          id: 'tool-local-file-analytics',
          category: '研发与分析',
          title: '打开本地文件 SQL 分析',
          subtitle: '拖入 CSV / TSV / JSON 执行只读内存 SQL 关联分析',
          icon: <TableOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('local_file_analytics')
        },
        {
          id: 'tool-bi-reports',
          category: '研发与分析',
          title: '打开轻报表与 BI 看板',
          subtitle: '参数化单图报表与 AI 生成多卡片仪表盘',
          icon: <RadarChartOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('bi_reports')
        },
        {
          id: 'tool-datalake',
          category: '多模数据源',
          title: '打开 S3 / MinIO 数据湖查询',
          subtitle: '对象存储浏览与 DuckDB 零导入 Parquet/CSV 查询',
          icon: <CloudServerOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('datalake_browser')
        },
        {
          id: 'tool-olap-ops',
          category: '多模数据源',
          title: '打开 OLAP 运维面板 (ClickHouse / Doris / StarRocks)',
          subtitle: '分区副本、Merge 队列、物化视图与导入作业监控',
          icon: <RadarChartOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('olap_ops')
        },
        {
          id: 'tool-data-catalog',
          category: '治理与质量',
          title: '打开数据资产目录与业务词典 (Wiki)',
          subtitle: '按业务语义（如「实付金额」）搜索物理表列与负责人',
          icon: <BookOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('data_catalog')
        },
        {
          id: 'tool-data-quality',
          category: '治理与质量',
          title: '打开数据质量监控 (DQC)',
          subtitle: '配置非空率、主键唯一、行数波动与 T-1 准时性断言',
          icon: <ExperimentOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('data_quality')
        },
        {
          id: 'tool-schema-tm',
          category: '治理与质量',
          title: '打开 Schema 变更时光机',
          subtitle: '历史 DDL 快照时间轴、任意版本 Diff 与回滚 DDL 生成',
          icon: <DiffOutlined style={{ color: themeSpec.colors.accent }} />,
          run: () => onOpenTool('schema_time_machine')
        }
      );
    }

    if (onOpenAi) {
      list.push({
        id: 'tool-ai-assistant',
        category: 'AI Copilot',
        title: '打开 AI SQL 助手侧边抽屉',
        subtitle: '解释 SQL、优化性能、修复错误或生成查询语句',
        icon: <RobotOutlined style={{ color: themeSpec.colors.accent }} />,
        run: onOpenAi
      });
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
      const endpoint =
        asset.endpointHidden || !asset.host
          ? '地址已隐藏'
          : asset.port > 0
          ? `${asset.host}:${asset.port}`
          : asset.host;
      list.push({
        id: `asset-${asset.id}`,
        category: '切换数据源',
        title: asset.assetName,
        subtitle: `${asset.driverKey} · ${endpoint} · ${asset.envTier.toUpperCase()}`,
        icon: <DbDriverIcon driverKey={asset.driverKey} assetKind={asset.assetKind} size={16} />,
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
  }, [dbAssets, catalogObjects, onNewQuery, onOpenHistory, onSelectAsset, onOpenObject, onOpenTool, onOpenSshOps, onOpenAi, setThemeId, lang, themeSpec]);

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
