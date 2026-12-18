import { getAccessToken, notifyAuthExpired, refreshAccessToken } from './client';

export type RealtimeStatus = 'idle' | 'connecting' | 'connected' | 'reconnecting';

export interface RealtimeEnvelope<T = unknown> {
  id: string;
  type: string;
  ts: number;
  payload?: T;
}

type EventHandler = (payload: unknown, env: RealtimeEnvelope) => void;
type StatusHandler = (status: RealtimeStatus) => void;

const LEADER_KEY = 'quesail_sse_leader_v1';
const CHANNEL_NAME = 'quesail_realtime_v1';
const LEADER_TTL_MS = 8000;
const HEARTBEAT_MS = 3000;

class RealtimeEventBus {
  private readonly tabId = `${Date.now()}-${Math.random().toString(36).slice(2, 9)}`;
  private readonly listeners = new Map<string, Set<EventHandler>>();
  private readonly statusListeners = new Set<StatusHandler>();
  private channel: BroadcastChannel | null = null;
  private abortController: AbortController | null = null;
  private reconnectTimer: number | null = null;
  private leaseTimer: number | null = null;
  private running = false;
  private isLeader = false;
  private activeUserId: string | null = null;
  private reconnectAttempt = 0;
  private status: RealtimeStatus = 'idle';
  private readonly peers = new Map<string, number>();

  private leaderKey(): string {
    return this.activeUserId ? `${LEADER_KEY}:${this.activeUserId}` : LEADER_KEY;
  }

  private channelName(): string {
    return this.activeUserId ? `${CHANNEL_NAME}:${this.activeUserId}` : CHANNEL_NAME;
  }

  getStatus(): RealtimeStatus {
    return this.status;
  }

  start(userId?: string): void {
    const normalizedUid = userId?.trim() || null;
    if (this.running) {
      if (this.activeUserId === normalizedUid) return;
      this.stop();
    }
    this.running = true;
    this.activeUserId = normalizedUid;

    if (typeof BroadcastChannel !== 'undefined') {
      try {
        this.channel = new BroadcastChannel(this.channelName());
        this.channel.onmessage = (ev) => {
          const msg = ev.data as { kind?: string; tabId?: string; env?: RealtimeEnvelope; status?: RealtimeStatus } | null;
          if (!msg) return;
          if (msg.tabId && msg.tabId !== this.tabId) {
            this.peers.set(msg.tabId, Date.now());
          }
          if (msg.kind === 'peer-ping') {
            this.channel?.postMessage({ kind: 'peer-pong', tabId: this.tabId });
          } else if (msg.kind === 'event' && msg.env) {
            this.dispatchLocal(msg.env);
          } else if (msg.kind === 'status' && msg.status && !this.isLeader) {
            this.setStatus(msg.status, false);
          } else if (msg.kind === 'leader-stepdown') {
            this.tryAcquireLeadership();
          }
        };
      } catch {
        this.channel = null;
      }
    }

    this.tryAcquireLeadership();
    this.leaseTimer = window.setInterval(() => {
      if (!this.running) return;
      if (this.isLeader) {
        this.writeLease();
      } else {
        this.tryAcquireLeadership();
      }
    }, HEARTBEAT_MS);
  }

  stop(): void {
    this.running = false;
    this.clearReconnectTimer();
    if (this.leaseTimer !== null) {
      window.clearInterval(this.leaseTimer);
      this.leaseTimer = null;
    }
    if (this.abortController) {
      this.abortController.abort();
      this.abortController = null;
    }
    if (this.isLeader) {
      this.releaseLease();
      try {
        this.channel?.postMessage({ kind: 'leader-stepdown' });
      } catch {
        // ignore
      }
    }
    this.isLeader = false;
    this.activeUserId = null;
    if (this.channel) {
      this.channel.close();
      this.channel = null;
    }
    this.reconnectAttempt = 0;
    this.setStatus('idle', false);
  }

  on<T = unknown>(eventType: string, handler: (payload: T, env: RealtimeEnvelope<T>) => void): () => void {
    let set = this.listeners.get(eventType);
    if (!set) {
      set = new Set();
      this.listeners.set(eventType, set);
    }
    const wrapped = handler as EventHandler;
    set.add(wrapped);
    return () => {
      set?.delete(wrapped);
      if (set && set.size === 0) {
        this.listeners.delete(eventType);
      }
    };
  }

  onStatus(handler: StatusHandler): () => void {
    this.statusListeners.add(handler);
    handler(this.status);
    return () => {
      this.statusListeners.delete(handler);
    };
  }

  private setStatus(next: RealtimeStatus, broadcast = true): void {
    if (this.status === next) return;
    this.status = next;
    for (const cb of this.statusListeners) {
      cb(next);
    }
    if (broadcast && this.isLeader) {
      try {
        this.channel?.postMessage({ kind: 'status', status: next });
      } catch {
        // ignore
      }
    }
  }

  private readLease(): { tabId: string; expiresAt: number } | null {
    try {
      const raw = localStorage.getItem(this.leaderKey());
      if (!raw) return null;
      return JSON.parse(raw) as { tabId: string; expiresAt: number };
    } catch {
      return null;
    }
  }

  private writeLease(): void {
    try {
      localStorage.setItem(
        this.leaderKey(),
        JSON.stringify({ tabId: this.tabId, expiresAt: Date.now() + LEADER_TTL_MS })
      );
    } catch {
      // ignore storage errors
    }
  }

  private releaseLease(): void {
    try {
      const cur = this.readLease();
      if (cur?.tabId === this.tabId) {
        localStorage.removeItem(this.leaderKey());
      }
    } catch {
      // ignore
    }
  }

  private tryAcquireLeadership(): void {
    if (!this.running) return;
    if (!this.channel) {
      if (!this.isLeader) {
        this.isLeader = true;
        void this.connectLoop();
      }
      return;
    }
    const cur = this.readLease();
    const now = Date.now();
    if (!cur || cur.tabId === this.tabId || cur.expiresAt <= now) {
      this.writeLease();
      const confirmed = this.readLease();
      if (confirmed?.tabId === this.tabId) {
        const becameLeader = !this.isLeader;
        this.isLeader = true;
        if (becameLeader) {
          void this.connectLoop();
        }
        return;
      }
    }
    this.isLeader = false;
  }

  private clearReconnectTimer(): void {
    if (this.reconnectTimer !== null) {
      window.clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
  }

  private dispatchLocal(env: RealtimeEnvelope): void {
    const handlers = this.listeners.get(env.type);
    if (!handlers || handlers.size === 0) return;
    for (const fn of handlers) {
      try {
        fn(env.payload, env);
      } catch {
        // isolate subscriber errors
      }
    }
  }

  private emitEnvelope(env: RealtimeEnvelope): void {
    this.dispatchLocal(env);
    if (this.isLeader) {
      try {
        this.channel?.postMessage({ kind: 'event', env });
      } catch {
        // ignore
      }
    }
  }

  private scheduleReconnect(): void {
    if (!this.running || !this.isLeader) return;
    this.clearReconnectTimer();
    const delays = [1000, 2000, 5000, 10000];
    const delay = delays[Math.min(this.reconnectAttempt, delays.length - 1)];
    this.reconnectAttempt++;
    this.setStatus('reconnecting');
    this.reconnectTimer = window.setTimeout(() => {
      this.reconnectTimer = null;
      if (this.running && this.isLeader) {
        void this.connectLoop();
      }
    }, delay);
  }

  private async connectLoop(): Promise<void> {
    if (!this.running || !this.isLeader) return;
    if (this.abortController) {
      this.abortController.abort();
    }
    const ctrl = new AbortController();
    this.abortController = ctrl;
    this.setStatus(this.reconnectAttempt === 0 ? 'connecting' : 'reconnecting');

    let token = getAccessToken();
    if (!token) {
      token = await refreshAccessToken();
      if (!token) {
        notifyAuthExpired('未登录或登录已过期');
        return;
      }
    }

    try {
      let res = await fetch('/api/v1/events/stream', {
        method: 'GET',
        headers: {
          Authorization: `Bearer ${token}`,
          Accept: 'text/event-stream'
        },
        credentials: 'include',
        signal: ctrl.signal
      });

      if (res.status === 401) {
        const refreshed = await refreshAccessToken();
        if (!refreshed) {
          notifyAuthExpired('登录已过期');
          return;
        }
        res = await fetch('/api/v1/events/stream', {
          method: 'GET',
          headers: {
            Authorization: `Bearer ${refreshed}`,
            Accept: 'text/event-stream'
          },
          credentials: 'include',
          signal: ctrl.signal
        });
      }

      if (!res.ok || !res.body) {
        this.scheduleReconnect();
        return;
      }

      this.reconnectAttempt = 0;
      this.setStatus('connected');

      const reader = res.body.getReader();
      const decoder = new TextDecoder('utf-8');
      let buf = '';

      while (this.running && !ctrl.signal.aborted) {
        const { done, value } = await reader.read();
        if (done) break;
        buf += decoder.decode(value, { stream: true });
        buf = buf.replace(/\r\n/g, '\n');

        let splitIdx = buf.indexOf('\n\n');
        while (splitIdx >= 0) {
          const block = buf.slice(0, splitIdx);
          buf = buf.slice(splitIdx + 2);
          this.parseSseBlock(block);
          splitIdx = buf.indexOf('\n\n');
        }
      }

      if (this.running && !ctrl.signal.aborted) {
        this.scheduleReconnect();
      }
    } catch {
      if (this.running && !ctrl.signal.aborted) {
        this.scheduleReconnect();
      }
    }
  }

  private parseSseBlock(block: string): void {
    const trimmed = block.trim();
    if (!trimmed) return;
    let evType = 'message';
    const dataLines: string[] = [];
    for (const line of trimmed.split('\n')) {
      if (!line || line.startsWith(':')) continue;
      if (line.startsWith('event:')) {
        evType = line.slice(6).trim();
      } else if (line.startsWith('data:')) {
        dataLines.push(line.slice(5).trimStart());
      }
    }
    if (dataLines.length === 0) return;
    const rawData = dataLines.join('\n');
    try {
      const parsed = JSON.parse(rawData) as RealtimeEnvelope;
      if (parsed && typeof parsed === 'object' && parsed.type) {
        this.emitEnvelope(parsed);
        return;
      }
      this.emitEnvelope({ id: '', type: evType, ts: Date.now(), payload: parsed });
    } catch {
      this.emitEnvelope({ id: '', type: evType, ts: Date.now(), payload: rawData });
    }
  }
  getTransportStats(): {
    tabId: string;
    isLeader: boolean;
    peerTabCount: number;
    status: RealtimeStatus;
    sharedTransport: string;
  } {
    const now = Date.now();
    try {
      this.channel?.postMessage({ kind: 'peer-ping', tabId: this.tabId });
    } catch {
      // ignore
    }
    for (const [id, ts] of this.peers.entries()) {
      if (now - ts > 15000) this.peers.delete(id);
    }
    return {
      tabId: this.tabId,
      isLeader: this.isLeader,
      peerTabCount: this.peers.size + 1,
      status: this.status,
      sharedTransport: typeof BroadcastChannel !== 'undefined' ? 'BroadcastChannel+SSE' : 'Direct-SSE'
    };
  }
}

export const realtimeEvents = new RealtimeEventBus();
