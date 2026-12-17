import { api, getAccessToken } from './client';
import type {
  CompleteSqlResponse,
  DiagnoseSqlResponse,
  SqlDiagnosticItem,
  SymbolInfoResponse
} from '../types/api';

export interface LspDocSnapshot {
  tabId: string;
  assetId: string;
  database?: string;
  schema?: string;
  version: number;
  sql: string;
}

export interface LspDiagnosticsEvent {
  tabId: string;
  version: number;
  diagnostics: SqlDiagnosticItem[];
  metadataFresh: boolean;
  catalogObjectCount: number;
}

interface LspServerEnvelope {
  type: 'doc.diagnostics' | 'completion.res' | 'hover.res' | 'error' | 'pong';
  reqId?: string;
  tabId?: string;
  version?: number;
  data?: unknown;
  error?: string;
}

type DiagnosticsListener = (ev: LspDiagnosticsEvent) => void;

interface PendingRpc {
  resolve: (data: unknown) => void;
  reject: (err: Error) => void;
  timer: number;
}

class SqlLspClient {
  private ws: WebSocket | null = null;
  private enabled = false;
  private connecting = false;
  private reconnectTimer: number | null = null;
  private pingTimer: number | null = null;
  private reconnectAttempt = 0;
  private seq = 0;

  private readonly openDocs = new Map<string, LspDocSnapshot>();
  private readonly diagListeners = new Map<string, Set<DiagnosticsListener>>();
  private readonly pendingReqs = new Map<string, PendingRpc>();
  private syncChannel: BroadcastChannel | null = null;

  private ensureSyncChannel(): void {
    if (this.syncChannel || typeof BroadcastChannel === 'undefined') return;
    try {
      this.syncChannel = new BroadcastChannel('quesail_lsp_sync_v1');
      this.syncChannel.onmessage = (ev) => {
        const msg = ev.data as { kind?: string; assetId?: string } | null;
        if (msg?.kind === 'metadata_invalidated' && msg.assetId && this.isConnected()) {
          for (const doc of this.openDocs.values()) {
            if (doc.assetId === msg.assetId) {
              this.syncDoc(doc, 'change');
            }
          }
        }
      };
    } catch {
      this.syncChannel = null;
    }
  }

  connect(): void {
    this.enabled = true;
    this.ensureSyncChannel();
    if (this.ws && (this.ws.readyState === WebSocket.OPEN || this.ws.readyState === WebSocket.CONNECTING)) {
      return;
    }
    if (this.connecting) return;
    void this.openSocket();
  }

  disconnect(): void {
    this.enabled = false;
    this.connecting = false;
    if (this.syncChannel) {
      this.syncChannel.close();
      this.syncChannel = null;
    }
    if (this.reconnectTimer !== null) {
      window.clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
    this.stopHeartbeat();
    if (this.ws) {
      try {
        this.ws.close(1000, 'logout');
      } catch {
        // ignore
      }
      this.ws = null;
    }
    for (const [reqId, p] of this.pendingReqs) {
      window.clearTimeout(p.timer);
      p.reject(new Error('SQL LSP disconnected'));
      this.pendingReqs.delete(reqId);
    }
    this.openDocs.clear();
  }

  isConnected(): boolean {
    return Boolean(this.ws && this.ws.readyState === WebSocket.OPEN);
  }

  notifyMetadataInvalidated(assetId: string): void {
    this.ensureSyncChannel();
    try {
      this.syncChannel?.postMessage({ kind: 'metadata_invalidated', assetId });
    } catch {
      // ignore cross-tab broadcast failure
    }
  }

  getStats(): {
    connected: boolean;
    openDocs: number;
    pendingRequests: number;
    reconnectAttempt: number;
  } {
    return {
      connected: this.isConnected(),
      openDocs: this.openDocs.size,
      pendingRequests: this.pendingReqs.size,
      reconnectAttempt: this.reconnectAttempt
    };
  }

  onDiagnostics(tabId: string, cb: DiagnosticsListener): () => void {
    let set = this.diagListeners.get(tabId);
    if (!set) {
      set = new Set();
      this.diagListeners.set(tabId, set);
    }
    set.add(cb);
    return () => {
      set?.delete(cb);
      if (set && set.size === 0) {
        this.diagListeners.delete(tabId);
      }
    };
  }

  syncDoc(doc: LspDocSnapshot, kind: 'open' | 'change' = 'change'): void {
    this.openDocs.set(doc.tabId, doc);
    if (!this.isConnected()) return;
    this.sendRaw({
      type: kind === 'open' ? 'doc.open' : 'doc.change',
      tabId: doc.tabId,
      assetId: doc.assetId,
      database: doc.database,
      schema: doc.schema,
      version: doc.version,
      sql: doc.sql
    });
  }

  closeDoc(tabId: string): void {
    this.openDocs.delete(tabId);
    if (!this.isConnected()) return;
    this.sendRaw({ type: 'doc.close', tabId });
  }

  async requestCompletion(
    tabId: string,
    assetId: string,
    payload: {
      driver?: string;
      database?: string;
      schema?: string;
      sql: string;
      cursor: number;
      maxItems?: number;
      automatic?: boolean;
      version?: number;
    },
    signal?: AbortSignal
  ): Promise<CompleteSqlResponse | null> {
    if (signal?.aborted) return null;
    if (!this.isConnected()) {
      return api.completeSql(assetId, payload, signal);
    }

    try {
      const data = (await this.callWS(
        {
          type: 'completion.req',
          tabId,
          assetId,
          database: payload.database,
          schema: payload.schema,
          version: payload.version ?? 0,
          sql: payload.sql,
          cursor: payload.cursor,
          maxItems: payload.maxItems ?? 128,
          automatic: Boolean(payload.automatic)
        },
        6000,
        signal
      )) as CompleteSqlResponse | null;
      return data;
    } catch (err) {
      if ((err as { name?: string })?.name === 'AbortError' || signal?.aborted) {
        return null;
      }
      return api.completeSql(assetId, payload, signal);
    }
  }

  async requestHover(
    tabId: string,
    assetId: string,
    payload: {
      driver?: string;
      database?: string;
      schema?: string;
      sql: string;
      cursor: number;
      symbol?: string;
      version?: number;
    }
  ): Promise<SymbolInfoResponse | null> {
    if (!this.isConnected()) {
      return api.lookupSymbol(assetId, payload);
    }

    try {
      const data = (await this.callWS(
        {
          type: 'hover.req',
          tabId,
          assetId,
          database: payload.database,
          schema: payload.schema,
          version: payload.version ?? 0,
          sql: payload.sql,
          cursor: payload.cursor,
          symbol: payload.symbol
        },
        5000
      )) as SymbolInfoResponse | null;
      return data;
    } catch {
      return api.lookupSymbol(assetId, payload);
    }
  }

  private async openSocket(): Promise<void> {
    if (!this.enabled || !getAccessToken()) return;
    this.connecting = true;
    try {
      const { ticket } = await api.issueWsTicket();
      if (!this.enabled) {
        this.connecting = false;
        return;
      }
      const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
      const url = `${proto}//${window.location.host}/api/v1/workbench/lsp?ticket=${encodeURIComponent(ticket)}`;
      const ws = new WebSocket(url);
      this.ws = ws;

      ws.onopen = () => {
        this.connecting = false;
        this.reconnectAttempt = 0;
        this.startHeartbeat();
        for (const doc of this.openDocs.values()) {
          this.sendRaw({
            type: 'doc.open',
            tabId: doc.tabId,
            assetId: doc.assetId,
            database: doc.database,
            schema: doc.schema,
            version: doc.version,
            sql: doc.sql
          });
        }
      };

      ws.onmessage = (ev) => {
        if (typeof ev.data !== 'string') return;
        try {
          const msg = JSON.parse(ev.data) as LspServerEnvelope;
          this.handleServerMessage(msg);
        } catch {
          // ignore malformed frame
        }
      };

      ws.onclose = () => {
        this.connecting = false;
        this.stopHeartbeat();
        if (this.ws === ws) {
          this.ws = null;
        }
        for (const [reqId, p] of this.pendingReqs) {
          window.clearTimeout(p.timer);
          p.reject(new Error('SQL LSP closed'));
          this.pendingReqs.delete(reqId);
        }
        if (this.enabled) {
          this.scheduleReconnect();
        }
      };

      ws.onerror = () => {
        // onclose will trigger reconnect; active RPC callers fall back to HTTP cleanly
      };
    } catch {
      this.connecting = false;
      if (this.enabled) {
        this.scheduleReconnect();
      }
    }
  }

  private scheduleReconnect(): void {
    if (!this.enabled || this.reconnectTimer !== null) return;
    const delays = [1000, 2000, 5000, 10000];
    const delay = delays[Math.min(this.reconnectAttempt, delays.length - 1)];
    this.reconnectAttempt++;
    this.reconnectTimer = window.setTimeout(() => {
      this.reconnectTimer = null;
      if (this.enabled) {
        void this.openSocket();
      }
    }, delay);
  }

  private startHeartbeat(): void {
    this.stopHeartbeat();
    this.pingTimer = window.setInterval(() => {
      if (this.isConnected()) {
        this.sendRaw({ type: 'ping' });
      }
    }, 25000);
  }

  private stopHeartbeat(): void {
    if (this.pingTimer !== null) {
      window.clearInterval(this.pingTimer);
      this.pingTimer = null;
    }
  }

  private sendRaw(msg: Record<string, unknown>): void {
    if (!this.ws || this.ws.readyState !== WebSocket.OPEN) return;
    try {
      this.ws.send(JSON.stringify(msg));
    } catch {
      // ignore write failures
    }
  }

  private callWS(msg: Record<string, unknown>, timeoutMs: number, signal?: AbortSignal): Promise<unknown> {
    return new Promise((resolve, reject) => {
      if (!this.isConnected()) {
        reject(new Error('SQL LSP not connected'));
        return;
      }
      const reqId = `lsp-${++this.seq}`;
      const onAbort = () => {
        const entry = this.pendingReqs.get(reqId);
        if (entry) {
          window.clearTimeout(entry.timer);
          this.pendingReqs.delete(reqId);
        }
        const abortErr = new Error('Aborted');
        abortErr.name = 'AbortError';
        reject(abortErr);
      };

      const timer = window.setTimeout(() => {
        signal?.removeEventListener('abort', onAbort);
        this.pendingReqs.delete(reqId);
        reject(new Error('SQL LSP timeout'));
      }, timeoutMs);

      this.pendingReqs.set(reqId, {
        resolve: (data) => {
          signal?.removeEventListener('abort', onAbort);
          resolve(data);
        },
        reject: (err) => {
          signal?.removeEventListener('abort', onAbort);
          reject(err);
        },
        timer
      });

      signal?.addEventListener('abort', onAbort, { once: true });
      this.sendRaw({ ...msg, reqId });
    });
  }

  private handleServerMessage(msg: LspServerEnvelope): void {
    if (msg.type === 'pong') return;

    if (msg.type === 'doc.diagnostics' && msg.tabId) {
      const payload = (msg.data || {}) as DiagnoseSqlResponse;
      const list = Array.isArray(payload.diagnostics) ? payload.diagnostics : [];
      const event: LspDiagnosticsEvent = {
        tabId: msg.tabId,
        version: Number(msg.version || 0),
        metadataFresh: Boolean(payload.metadataFresh),
        catalogObjectCount: Number(payload.catalogObjectCount || 0),
        diagnostics: list.map((d) => ({
          line: Number(d.line || 1),
          column: d.column,
          endLine: d.endLine,
          endColumn: d.endColumn,
          severity: String(d.severity || 'info').toLowerCase() as 'error' | 'warning' | 'info',
          code: d.code,
          message: String(d.message || '')
        }))
      };
      const listeners = this.diagListeners.get(msg.tabId);
      if (listeners) {
        for (const fn of listeners) {
          fn(event);
        }
      }
      return;
    }

    if ((msg.type === 'completion.res' || msg.type === 'hover.res') && msg.reqId) {
      const entry = this.pendingReqs.get(msg.reqId);
      if (!entry) return;
      this.pendingReqs.delete(msg.reqId);
      window.clearTimeout(entry.timer);
      if (msg.error) {
        entry.reject(new Error(msg.error));
      } else {
        entry.resolve(msg.data ?? null);
      }
    }
  }
}

export const sqlLspClient = new SqlLspClient();
