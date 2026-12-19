const DB_NAME = 'quesail_workbench_v1';
const STORE_NAME = 'kv';
const TABS_KEY = 'tabs_v1';

export interface StoredQueryDraft {
  key: string;
  title: string;
  assetId?: string;
  database?: string;
  schema?: string;
  sql?: string;
}

interface StoredDraftEnvelope {
  savedAt: number;
  drafts: StoredQueryDraft[];
}

function openDraftDb(): Promise<IDBDatabase | null> {
  return new Promise((resolve) => {
    if (typeof window === 'undefined' || !window.indexedDB) {
      resolve(null);
      return;
    }
    try {
      const req = window.indexedDB.open(DB_NAME, 1);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(STORE_NAME)) {
          db.createObjectStore(STORE_NAME);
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

export async function loadWorkbenchDraftsIDB(): Promise<StoredQueryDraft[] | null> {
  const db = await openDraftDb();
  if (!db) return null;
  return new Promise((resolve) => {
    try {
      const tx = db.transaction(STORE_NAME, 'readonly');
      const store = tx.objectStore(STORE_NAME);
      const req = store.get(TABS_KEY);
      req.onsuccess = () => {
        const val = req.result as StoredDraftEnvelope | StoredQueryDraft[] | undefined;
        db.close();
        if (Array.isArray(val)) {
          resolve(val);
        } else if (val && Array.isArray(val.drafts)) {
          resolve(val.drafts);
        } else {
          resolve(null);
        }
      };
      req.onerror = () => {
        db.close();
        resolve(null);
      };
    } catch {
      db.close();
      resolve(null);
    }
  });
}

export async function saveWorkbenchDraftsIDB(drafts: StoredQueryDraft[]): Promise<void> {
  const db = await openDraftDb();
  if (!db) return;
  return new Promise((resolve) => {
    try {
      const tx = db.transaction(STORE_NAME, 'readwrite');
      const store = tx.objectStore(STORE_NAME);
      const payload: StoredDraftEnvelope = { savedAt: Date.now(), drafts };
      store.put(payload, TABS_KEY);
      tx.oncomplete = () => {
        db.close();
        resolve();
      };
      tx.onerror = () => {
        db.close();
        resolve();
      };
    } catch {
      db.close();
      resolve();
    }
  });
}
