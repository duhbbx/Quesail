import type { CatalogNode, CatalogNodeKind } from '../../types/api';

export function catNodeKey(assetId: string, nodeId: string): string {
  return `cat:${assetId}::${nodeId}`;
}

export function updateNodeChildren(
  list: CatalogNode[],
  targetId: string,
  children: CatalogNode[]
): CatalogNode[] {
  return list.map((node) => {
    if (node.id === targetId) {
      return { ...node, children };
    }
    if (node.children && node.children.length > 0) {
      return { ...node, children: updateNodeChildren(node.children, targetId, children) };
    }
    return node;
  });
}

export function collectLoadedObjects(nodes: CatalogNode[], acc: CatalogNode[] = []): CatalogNode[] {
  for (const n of nodes) {
    if (
      n.kind === 'table' ||
      n.kind === 'view' ||
      n.kind === 'materialized_view' ||
      n.kind === 'mongoCollection' ||
      n.kind === 'function' ||
      n.kind === 'procedure' ||
      n.kind === 'package' ||
      n.kind === 'trigger'
    ) {
      acc.push(n);
    }
    if (n.children) {
      collectLoadedObjects(n.children, acc);
    }
  }
  return acc;
}

export const COUNTABLE_FOLDER_KINDS = new Set([
  'tables',
  'views',
  'materializedViews',
  'functions',
  'procedures',
  'packages',
  'triggers',
  'sequences',
  'events'
]);

export function isCountableFolderNode(node: CatalogNode): boolean {
  if (COUNTABLE_FOLDER_KINDS.has(node.kind)) return true;
  if (node.kind === 'folder' && node.folderKind && COUNTABLE_FOLDER_KINDS.has(node.folderKind)) {
    return true;
  }
  return false;
}

export const CONTAINER_NODE_KINDS = new Set<CatalogNodeKind>([
  'database',
  'schema',
  'folder',
  'tables',
  'views',
  'materializedViews',
  'functions',
  'procedures',
  'packages',
  'triggers',
  'sequences',
  'events',
  'columns',
  'indexes',
  'foreignKeys',
  'checks',
  'tablespaces'
]);

export function extractTableRowCount(props?: Record<string, unknown>): number | null {
  if (!props) return null;
  const candidateKeys = [
    'rowCount',
    'rows',
    'table_rows',
    'tableRows',
    'num_rows',
    'numRows',
    'n_live_tup',
    'reltuples',
    'estimatedRows'
  ];
  for (const key of candidateKeys) {
    const raw = props[key];
    if (raw === undefined || raw === null || raw === '') continue;
    const num = typeof raw === 'number' ? raw : Number(String(raw).trim());
    if (Number.isFinite(num) && num >= 0) {
      return Math.round(num);
    }
  }
  return null;
}

export function formatCompactRowCount(count: number): string {
  if (count < 1000) return `${count}`;
  if (count < 1_000_000) {
    const v = count / 1000;
    return `${v >= 100 ? v.toFixed(0) : v.toFixed(1).replace(/\.0$/, '')}K`;
  }
  if (count < 1_000_000_000) {
    const v = count / 1_000_000;
    return `${v >= 100 ? v.toFixed(0) : v.toFixed(1).replace(/\.0$/, '')}M`;
  }
  const v = count / 1_000_000_000;
  return `${v.toFixed(1).replace(/\.0$/, '')}B`;
}

export function formatTableDisplayName(rawName: string, hiddenPrefixes: string[]): string {
  if (!rawName || hiddenPrefixes.length === 0) return rawName;
  const lower = rawName.toLowerCase();
  for (const prefix of hiddenPrefixes) {
    if (prefix && lower.startsWith(prefix) && rawName.length > prefix.length) {
      return rawName.slice(prefix.length);
    }
  }
  return rawName;
}

const DRIVER_SHORT_LABELS: Array<[string, string]> = [
  ['oceanbase', 'OB'],
  ['dameng', 'DM8'],
  ['dm8', 'DM8'],
  ['elastic', 'ES'],
  ['vastbase', 'Vast'],
  ['highgo', 'HighGo'],
  ['kingbase', 'KingB'],
  ['opengauss', 'OGauss'],
  ['gauss', 'Gauss'],
  ['postgres', 'PG'],
  ['mysql', 'MySQL'],
  ['mariadb', 'Maria'],
  ['oracle', 'Oracle'],
  ['sqlite', 'SQLite'],
  ['mssql', 'MSSQL'],
  ['sqlserver', 'MSSQL'],
  ['clickhouse', 'CH'],
  ['influx', 'Influx'],
  ['redis', 'Redis'],
  ['mongo', 'Mongo'],
  ['tidb', 'TiDB'],
  ['doris', 'Doris'],
  ['starrocks', 'SR'],
  ['duckdb', 'Duck'],
  ['tdengine', 'TD'],
  ['kafka', 'Kafka'],
  ['zookeeper', 'ZK'],
  ['db2', 'Db2'],
  ['ssh', 'SSH']
];

export function driverShortLabel(driverKey: string): string {
  const k = (driverKey || '').toLowerCase();
  for (const [needle, label] of DRIVER_SHORT_LABELS) {
    if (k.includes(needle)) return label;
  }
  return driverKey.toUpperCase().slice(0, 5) || 'DB';
}
