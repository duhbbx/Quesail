import React from 'react';
import { Popover, Space, Tag, Typography } from 'antd';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import type { WorkspaceTab, WorkspaceTabKind } from './workbenchTypes';

interface WorkspaceTabTooltipProps {
  tab: WorkspaceTab;
  asset?: AssetItem | null;
  children: React.ReactElement;
}

const TAB_KIND_LABELS: Record<WorkspaceTabKind, string> = {
  query: 'SQL 查询',
  table_data: '表数据',
  table_design: '表结构设计',
  object_source: '对象源码',
  objects_list: '对象列表',
  ssh_ops: 'SSH 运维',
  query_library: '查询库',
  local_file_analytics: '本地文件分析',
  sql_notebook: 'SQL 笔记本',
  datalake_browser: 'S3 数据湖',
  olap_ops: 'OLAP 运维',
  data_catalog: '数据资产目录',
  data_quality: '数据质量监控',
  schema_time_machine: 'Schema 时光机',
  visual_query_builder: '可视化查询构建器',
  object_storage_workbench: '对象存储工作台',
  vector_workbench: '向量数据库工作台',
  er_diagram: 'ER 模型',
  schema_compare: '结构比对',
  data_generator: '测试数据生成',
  data_compare: '数据比对',
  object_search: '对象搜索',
  redis_browser: 'Redis 逻辑库',
  infra_browser: '基础设施',
  migration: '数据迁移',
  data_tasks: '数据任务',
  nosql_mq: 'NoSQL / MQ',
  mongo_workbench: 'MongoDB 工作台',
  es_workbench: 'ES / OpenSearch',
  mq_workbench: '消息队列',
  config_workbench: '配置中心',
  graph_workbench: '图数据库',
  timeseries_workbench: '时序数据库',
  online_ddl: '在线 DDL',
  bi_reports: '报表看板'
};

export const WorkspaceTabTooltip: React.FC<WorkspaceTabTooltipProps> = ({ tab, asset, children }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const database = tab.database || tab.node?.database || asset?.dbName || '';
  const schema = tab.schema || tab.node?.schema || '';
  const objectName = tab.table || tab.objectName || tab.node?.table || tab.node?.name || tab.collection || '';
  const endpointText = !asset
    ? ''
    : asset.endpointHidden
    ? '已隐藏（受权限保护）'
    : asset.host
    ? asset.port > 0
      ? `${asset.host}:${asset.port}`
      : asset.host
    : '';
  const kindLabel = TAB_KIND_LABELS[tab.kind] || tab.kind;

  const rows: Array<{ label: string; value: React.ReactNode }> = [
    {
      label: '类型',
      value: (
        <span>
          {kindLabel}
          {asset?.driverKey ? (
            <Typography.Text type="secondary" style={{ fontSize: 11, marginLeft: 4 }}>
              ({asset.driverKey})
            </Typography.Text>
          ) : null}
        </span>
      )
    }
  ];

  if (endpointText) {
    rows.push({
      label: '地址',
      value: asset?.endpointHidden ? (
        <Typography.Text type="secondary">{endpointText}</Typography.Text>
      ) : (
        <span className="qs-mono" style={{ wordBreak: 'break-all' }}>{endpointText}</span>
      )
    });
  }
  if (database) {
    rows.push({
      label: 'Database',
      value: <span className="qs-mono" style={{ wordBreak: 'break-all' }}>{database}</span>
    });
  }
  if (schema) {
    rows.push({
      label: 'Schema',
      value: <span className="qs-mono" style={{ wordBreak: 'break-all' }}>{schema}</span>
    });
  }
  if (objectName && objectName !== database) {
    rows.push({
      label: '对象',
      value: <span className="qs-mono" style={{ wordBreak: 'break-all' }}>{objectName}</span>
    });
  }

  const content = (
    <div style={{ minWidth: 210, maxWidth: 340, display: 'flex', flexDirection: 'column', gap: 6 }}>
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 8,
          paddingBottom: 5,
          borderBottom: `1px solid ${c.borderSubtle}`
        }}
      >
        <Space size={6} style={{ minWidth: 0 }}>
          {asset && <DbDriverIcon driverKey={asset.driverKey} assetKind={asset.assetKind} size={14} />}
          <Typography.Text strong ellipsis style={{ fontSize: 12.5, maxWidth: 200 }}>
            {asset ? asset.assetName : tab.title}
          </Typography.Text>
        </Space>
        {asset && (
          <Space size={4} style={{ flexShrink: 0 }}>
            <EnvBadge env={asset.envTier} style={{ fontSize: 10, lineHeight: '14px', padding: '0 4px' }} />
            {asset.readOnly && (
              <Tag style={{ margin: 0, fontSize: 10, lineHeight: '14px', padding: '0 4px' }}>只读</Tag>
            )}
          </Space>
        )}
      </div>

      <div style={{ display: 'grid', gridTemplateColumns: '64px minmax(0, 1fr)', gap: '3px 8px', fontSize: 12 }}>
        {rows.map((r) => (
          <React.Fragment key={r.label}>
            <span style={{ color: c.textMuted }}>{r.label}</span>
            <span style={{ color: c.textPrimary, minWidth: 0 }}>{r.value}</span>
          </React.Fragment>
        ))}
      </div>
    </div>
  );

  return (
    <Popover trigger="hover" placement="bottomLeft" mouseEnterDelay={0.25} mouseLeaveDelay={0.05} content={content}>
      {children}
    </Popover>
  );
};
