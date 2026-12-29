import React from 'react';
import {
  BookOutlined,
  BranchesOutlined,
  CloudServerOutlined,
  CloudSyncOutlined,
  ClusterOutlined,
  CodeOutlined,
  DatabaseOutlined,
  DeploymentUnitOutlined,
  DiffOutlined,
  EditOutlined,
  ExperimentOutlined,
  FileSearchOutlined,
  FileTextOutlined,
  LineChartOutlined,
  RadarChartOutlined,
  RocketOutlined,
  SearchOutlined,
  SwapOutlined,
  TableOutlined,
  ThunderboltOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import type { WorkspaceTabKind } from './workbenchTypes';

export function renderWorkbenchTabIcon(kind: WorkspaceTabKind): React.ReactNode {
  switch (kind) {
    case 'table_data':
      return <TableOutlined />;
    case 'table_design':
      return <EditOutlined />;
    case 'object_source':
      return <FileTextOutlined />;
    case 'objects_list':
      return <UnorderedListOutlined />;
    case 'ssh_ops':
      return <CloudServerOutlined />;
    case 'query_library':
      return <BookOutlined />;
    case 'er_diagram':
      return <DeploymentUnitOutlined />;
    case 'schema_compare':
      return <DiffOutlined />;
    case 'data_generator':
      return <ExperimentOutlined />;
    case 'data_compare':
      return <SwapOutlined />;
    case 'object_search':
      return <SearchOutlined />;
    case 'redis_browser':
      return <ThunderboltOutlined />;
    case 'infra_browser':
      return <RadarChartOutlined />;
    case 'migration':
      return <CloudSyncOutlined />;
    case 'data_tasks':
      return <BranchesOutlined />;
    case 'bi_reports':
      return <RadarChartOutlined />;
    case 'local_file_analytics':
      return <TableOutlined />;
    case 'sql_notebook':
      return <FileTextOutlined />;
    case 'datalake_browser':
      return <CloudServerOutlined />;
    case 'olap_ops':
      return <RadarChartOutlined />;
    case 'data_catalog':
      return <BookOutlined />;
    case 'data_quality':
      return <ExperimentOutlined />;
    case 'schema_time_machine':
      return <DiffOutlined />;
    case 'nosql_mq':
      return <ClusterOutlined />;
    case 'mongo_workbench':
      return <DatabaseOutlined />;
    case 'es_workbench':
      return <FileSearchOutlined />;
    case 'mq_workbench':
      return <ClusterOutlined />;
    case 'config_workbench':
      return <RadarChartOutlined />;
    case 'graph_workbench':
      return <DeploymentUnitOutlined />;
    case 'timeseries_workbench':
      return <LineChartOutlined />;
    case 'online_ddl':
      return <RocketOutlined />;
    case 'visual_query_builder':
      return <BranchesOutlined />;
    case 'object_storage_workbench':
      return <CloudServerOutlined />;
    case 'vector_workbench':
      return <RadarChartOutlined />;
    default:
      return <CodeOutlined />;
  }
}
