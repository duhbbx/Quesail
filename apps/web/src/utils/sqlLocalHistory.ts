const HISTORY_DB_NAME = 'quesail_workbench_history_v1';
const HISTORY_STORE = 'snapshots';
const MAX_SNAPSHOTS_PER_TAB = 40;

export type SqlSnapshotTrigger = 'run' | 'format' | 'manual' | 'save';

export interface SqlHistorySnapshot {
  id: string;
  tabKey: string;
  timestamp: number;
  trigger: SqlSnapshotTrigger;
  sql: string;
  lineCount: number;
  charCount: number;
}

function openHistoryDb(): Promise<IDBDatabase | null> {
  return new Promise((resolve) => {
    if (typeof window === 'undefined' || !window.indexedDB) {
      resolve(null);
      return;
    }
    try {
      const req = window.indexedDB.open(HISTORY_DB_NAME, 1);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(HISTORY_STORE)) {
          db.createObjectStore(HISTORY_STORE);
        }
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => resolve(null);
      req.onblocked = () => resolve(null);
    } catch {
      resolve(null);
    }
  });
}

export async function loadSqlLocalHistory(tabKey: string): Promise<SqlHistorySnapshot[]> {
  const db = await openHistoryDb();
  if (!db) return [];
  return new Promise((resolve) => {
    try {
      const tx = db.transaction(HISTORY_STORE, 'readonly');
      const req = tx.objectStore(HISTORY_STORE).get(tabKey);
      req.onsuccess = () => {
        db.close();
        resolve(Array.isArray(req.result) ? (req.result as SqlHistorySnapshot[]) : []);
      };
      req.onerror = () => { db.close(); resolve([]); };
    } catch {
      db.close();
      resolve([]);
    }
  });
}

export async function appendSqlLocalHistory(
  tabKey: string,
  sql: string,
  trigger: SqlSnapshotTrigger
): Promise<SqlHistorySnapshot[]> {
  if (!tabKey || !sql.trim()) return [];
  const existing = await loadSqlLocalHistory(tabKey);
  if (existing.length > 0 && existing[0].sql === sql) return existing;

  const entry: SqlHistorySnapshot = {
    id: `${Date.now()}-${Math.random().toString(36).slice(2, 7)}`,
    tabKey,
    timestamp: Date.now(),
    trigger,
    sql,
    lineCount: sql.split(/\r?\n/).length,
    charCount: sql.length
  };
  const next = [entry, ...existing.filter((x) => x.sql !== sql)].slice(0, MAX_SNAPSHOTS_PER_TAB);
  const db = await openHistoryDb();
  if (!db) return next;
  return new Promise((resolve) => {
    try {
      const tx = db.transaction(HISTORY_STORE, 'readwrite');
      tx.objectStore(HISTORY_STORE).put(next, tabKey);
      tx.oncomplete = () => { db.close(); resolve(next); };
      tx.onerror = () => { db.close(); resolve(next); };
    } catch {
      db.close();
      resolve(next);
    }
  });
}

export interface SimpleLineDiffRow {
  lineNo: number;
  kind: 'same' | 'added' | 'removed';
  text: string;
}

export function computeSimpleLineDiff(beforeSql: string, afterSql: string): SimpleLineDiffRow[] {
  const a = beforeSql.split(/\r?\n/);
  const b = afterSql.split(/\r?\n/);
  const max = Math.max(a.length, b.length);
  const rows: SimpleLineDiffRow[] = [];
  for (let i = 0; i < max && i < 300; i += 1) {
    const la = a[i];
    const lb = b[i];
    if (la === lb) {
      rows.push({ lineNo: i + 1, kind: 'same', text: la ?? '' });
    } else {
      if (la !== undefined) rows.push({ lineNo: i + 1, kind: 'removed', text: la });
      if (lb !== undefined) rows.push({ lineNo: i + 1, kind: 'added', text: lb });
    }
  }
  return rows;
}
