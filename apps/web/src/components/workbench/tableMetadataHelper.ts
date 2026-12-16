import { api } from '../../api/client';
import type { AssetItem, CatalogNode, TableDetailResponse } from '../../types/api';

export interface DiscoveredTableRef {
  database?: string;
  schema: string;
  table: string;
  comment?: string;
}

async function runChunked<T, R>(
  items: T[],
  concurrency: number,
  worker: (item: T) => Promise<R>
): Promise<R[]> {
  const results: R[] = [];
  for (let i = 0; i < items.length; i += concurrency) {
    const chunk = items.slice(i, i + concurrency);
    const settled = await Promise.all(chunk.map(worker));
    results.push(...settled);
  }
  return results;
}

/**
 * Discovers bounded table references (schema + table) for an asset using schema metadata
 * with a bounded catalog tree fallback when schema tables are not pre-populated.
 */
export async function discoverAssetTableDetails(
  asset: AssetItem,
  database?: string,
  maxTables = 30
): Promise<{ refs: DiscoveredTableRef[]; details: TableDetailResponse[] }> {
  const targetDb = database || asset.dbName;
  const schemaResp = await api.getWorkbenchSchema(asset.id, targetDb);
  const refsMap = new Map<string, DiscoveredTableRef>();
  const schemaColsFallback = new Map<string, Array<{ name: string; type: string }>>();

  for (const tbl of schemaResp.tables || []) {
    if (tbl.kind === 'view') continue;
    const schemaName = tbl.schema || schemaResp.schemas[0] || 'public';
    const key = `${schemaName}.${tbl.name}`;
    if (!refsMap.has(key)) {
      refsMap.set(key, {
        database: targetDb,
        schema: schemaName,
        table: tbl.name,
        comment: tbl.comment
      });
      schemaColsFallback.set(key, tbl.columns || []);
    }
  }

  // Fallback to catalog tree walk if schema endpoint returned no tables
  if (refsMap.size === 0) {
    const root = await api.getWorkbenchCatalog(asset.id, undefined);
    const collectTableNodes = async (nodes: CatalogNode[], depth: number): Promise<void> => {
      for (const n of nodes) {
        if (refsMap.size >= maxTables) return;
        if (n.kind === 'table') {
          const sc = n.schema || targetDb || 'public';
          const tblName = n.table || n.name;
          const key = `${sc}.${tblName}`;
          if (!refsMap.has(key)) {
            refsMap.set(key, {
              database: n.database || targetDb,
              schema: sc,
              table: tblName,
              comment: n.comment
            });
          }
        } else if (
          depth < 3 &&
          n.hasChildren !== false &&
          (n.kind === 'database' ||
            n.kind === 'schema' ||
            (n.kind === 'folder' && (n.folderKind === 'tables' || n.name.toLowerCase().includes('table'))))
        ) {
          try {
            const sub = await api.getWorkbenchCatalog(asset.id, n);
            await collectTableNodes(sub.nodes || [], depth + 1);
          } catch {
            // ignore non-expandable nodes
          }
        }
      }
    };
    await collectTableNodes(root.nodes || [], 0);
  }

  const refs = Array.from(refsMap.values()).slice(0, maxTables);
  const details = await runChunked(refs, 6, async (ref): Promise<TableDetailResponse> => {
    try {
      return await api.getTableDetail(asset.id, {
        database: ref.database,
        schema: ref.schema,
        table: ref.table
      });
    } catch {
      const cols = schemaColsFallback.get(`${ref.schema}.${ref.table}`) || [];
      return {
        database: ref.database,
        schema: ref.schema,
        table: ref.table,
        comment: ref.comment,
        columns: cols.map((c) => ({
          name: c.name,
          type: c.type || 'VARCHAR',
          nullable: true,
          primaryKey: false
        })),
        indexes: [],
        foreignKeys: [],
        constraints: [],
        partitions: []
      };
    }
  });

  return { refs, details };
}
