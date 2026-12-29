import type { CatalogNode, CatalogNodeKind } from '../../types/api';
import type { CodeLanguage } from '../CodeMirrorEditor';

export type WorkspaceTabKind =
  | 'query'
  | 'table_data'
  | 'table_design'
  | 'object_source'
  | 'objects_list'
  | 'ssh_ops'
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
  | 'mongo_workbench'
  | 'es_workbench'
  | 'mq_workbench'
  | 'config_workbench'
  | 'graph_workbench'
  | 'timeseries_workbench'
  | 'online_ddl'
  | 'bi_reports'
  | 'local_file_analytics'
  | 'sql_notebook'
  | 'datalake_browser'
  | 'olap_ops'
  | 'data_catalog'
  | 'data_quality'
  | 'schema_time_machine'
  | 'visual_query_builder'
  | 'object_storage_workbench'
  | 'vector_workbench';

export interface WorkspaceTab {
  key: string;
  kind: WorkspaceTabKind;
  title: string;
  assetId: string;
  database?: string;
  schema?: string;
  table?: string;
  mode?: 'create' | 'edit';
  collection?: string;
  initialSection?: 'documents' | 'aggregation' | 'indexes' | 'command';
  initialWhereClause?: string;
  objectName?: string;
  objectKind?: CatalogNodeKind;
  folderKind?: string;
  sql?: string;
  ticketId?: string;
  node?: CatalogNode;
  objects?: CatalogNode[];
}

export interface InspectedCellPayload {
  column: string;
  columnType: string;
  value: string;
  rowIndex: number;
}

export function detectCellLang(colName: string, colType: string, value: string): CodeLanguage | 'hex' {
  const t = colType.toLowerCase();
  const n = colName.toLowerCase();
  const v = value.trim();
  if (t.includes('byte') || t.includes('blob') || t.includes('binary') || /^0x[0-9a-f]+$/i.test(v)) return 'hex';
  if (t.includes('json') || n.includes('json') || v.startsWith('{') || v.startsWith('[')) return 'json';
  if (t.includes('xml') || n.includes('xml') || v.startsWith('<')) return 'xml';
  if (n.includes('yaml') || n.includes('yml') || (v.includes(':') && v.includes('\n'))) return 'yaml';
  return 'text';
}
