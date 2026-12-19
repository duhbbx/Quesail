import React, { useEffect, useRef, useState } from 'react';
import { Button, Input, Select, Space, Table, Tag, Typography, message } from 'antd';
import { ClearOutlined, CopyOutlined, PlayCircleOutlined, ReloadOutlined, StopOutlined } from '@ant-design/icons';
import { getAccessToken } from '../../api/client';
import { sqlKernelApi, type RedisSlowlogItem } from '../../api/sqlKernelClient';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface PubSubMessage {
  id: number;
  pattern: string;
  channel: string;
  payload: string;
  ts: number;
}

export const RedisSlowlogTab: React.FC<{ asset: AssetItem | null }> = ({ asset }) => {
  const [count, setCount] = useState(50);
  const [loading, setLoading] = useState(false);
  const [items, setItems] = useState<RedisSlowlogItem[]>([]);

  const load = async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await sqlKernelApi.redisSlowlog(asset.id, count);
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'redis-slowlog-err', title: '加载 Redis 慢日志失败', error: err, asset });
    } finally {
      setLoading(false);
    }
  };

  return (
    <Space direction="vertical" size={10} style={{ width: '100%' }}>
      <Space wrap>
        <Select
          size="small"
          value={count}
          style={{ width: 120 }}
          onChange={setCount}
          options={[20, 50, 100, 128].map((n) => ({ value: n, label: `最近 ${n} 条` }))}
        />
        <Button size="small" type="primary" icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>
          拉取 Slowlog
        </Button>
      </Space>
      <Table<RedisSlowlogItem>
        size="small"
        rowKey="id"
        pagination={{ pageSize: 8, hideOnSinglePage: true }}
        dataSource={items}
        columns={[
          { title: 'ID', dataIndex: 'id', width: 64 },
          {
            title: '耗时',
            dataIndex: 'durationUs',
            width: 110,
            sorter: (a, b) => a.durationUs - b.durationUs,
            render: (us: number) => {
              const ms = us / 1000;
              return <Tag color={ms >= 50 ? 'red' : ms >= 10 ? 'orange' : 'green'}>{ms >= 1 ? `${ms.toFixed(2)} ms` : `${us} µs`}</Tag>;
            }
          },
          {
            title: '命令',
            dataIndex: 'command',
            render: (cmd: string) => (
              <Space size={4}>
                <Typography.Text className="qs-mono" style={{ fontSize: 12 }} ellipsis={{ tooltip: cmd }}>
                  {cmd}
                </Typography.Text>
                <Button
                  size="small"
                  type="text"
                  icon={<CopyOutlined />}
                  onClick={() => {
                    void navigator.clipboard?.writeText(cmd);
                    message.success('已复制命令');
                  }}
                />
              </Space>
            )
          },
          { title: '来源', dataIndex: 'clientAddr', width: 140, ellipsis: true }
        ]}
      />
    </Space>
  );
};

export const RedisPubSubTab: React.FC<{ asset: AssetItem | null }> = ({ asset }) => {
  const [pattern, setPattern] = useState('*');
  const [streaming, setStreaming] = useState(false);
  const [messages, setMessages] = useState<PubSubMessage[]>([]);
  const abortRef = useRef<AbortController | null>(null);
  const seqRef = useRef(0);

  useEffect(() => {
    return () => {
      abortRef.current?.abort();
    };
  }, []);

  const stop = () => {
    abortRef.current?.abort();
    abortRef.current = null;
    setStreaming(false);
  };

  const start = async () => {
    if (!asset) return;
    stop();
    const ctrl = new AbortController();
    abortRef.current = ctrl;
    setStreaming(true);
    try {
      const token = getAccessToken();
      const url = `/api/v1/multimodal/${encodeURIComponent(asset.id)}/redis/pubsub?pattern=${encodeURIComponent(pattern.trim() || '*')}&durationSec=45`;
      const resp = await fetch(url, {
        headers: token ? { Authorization: `Bearer ${token}` } : {},
        signal: ctrl.signal
      });
      if (!resp.ok || !resp.body) {
        throw new Error(`订阅失败 (HTTP ${resp.status})`);
      }
      const reader = resp.body.getReader();
      const decoder = new TextDecoder();
      let buf = '';
      let done = false;
      while (!done) {
        const chunk = await reader.read();
        done = chunk.done;
        if (chunk.value) {
          buf += decoder.decode(chunk.value, { stream: true });
          const frames = buf.split('\n\n');
          buf = frames.pop() || '';
          for (const frame of frames) {
            if (!frame.includes('event: message')) continue;
            const dataLine = frame.split('\n').find((l) => l.startsWith('data: '));
            if (!dataLine) continue;
            try {
              const parsed = JSON.parse(dataLine.slice(6)) as Omit<PubSubMessage, 'id'>;
              seqRef.current += 1;
              setMessages((prev) => [{ id: seqRef.current, ...parsed }, ...prev].slice(0, 200));
            } catch {
              // ignore malformed chunk
            }
          }
        }
      }
    } catch (err) {
      if (!ctrl.signal.aborted) {
        showErrorModal({ key: 'redis-pubsub-err', title: 'Redis Pub/Sub 监听中断', error: err, asset });
      }
    } finally {
      if (abortRef.current === ctrl) {
        abortRef.current = null;
        setStreaming(false);
      }
    }
  };

  return (
    <Space direction="vertical" size={10} style={{ width: '100%' }}>
      <Space wrap>
        <Input
          size="small"
          style={{ width: 220 }}
          addonBefore="Pattern"
          value={pattern}
          disabled={streaming}
          onChange={(e) => setPattern(e.target.value)}
          placeholder="orders:* 或 *"
        />
        {!streaming ? (
          <Button size="small" type="primary" icon={<PlayCircleOutlined />} onClick={() => void start()}>
            开始监听
          </Button>
        ) : (
          <Button size="small" danger icon={<StopOutlined />} onClick={stop}>
            停止监听
          </Button>
        )}
        <Button size="small" icon={<ClearOutlined />} onClick={() => setMessages([])}>
          清空
        </Button>
        {streaming && <Tag color="processing">实时监听中（最长 45s / 200 条）</Tag>}
      </Space>
      <div
        style={{
          height: 260,
          overflowY: 'auto',
          border: '1px solid var(--qs-borderSubtle)',
          borderRadius: 6,
          padding: 8,
          background: 'var(--qs-bgSubtle)'
        }}
      >
        {messages.length === 0 ? (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            点击「开始监听」实时接收匹配频道的 Pub/Sub 消息。
          </Typography.Text>
        ) : (
          messages.map((m) => (
            <div key={m.id} style={{ padding: '4px 0', borderBottom: '1px solid var(--qs-borderSubtle)' }}>
              <Space size={6} wrap>
                <Tag color="blue" style={{ margin: 0 }}>{m.channel}</Tag>
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                  {new Date(m.ts).toLocaleTimeString()}
                </Typography.Text>
              </Space>
              <div className="qs-mono" style={{ fontSize: 12, marginTop: 2, wordBreak: 'break-all' }}>
                {m.payload}
              </div>
            </div>
          ))
        )}
      </div>
    </Space>
  );
};
