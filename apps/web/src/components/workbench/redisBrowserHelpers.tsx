import { Space, Tag, Typography } from 'antd';
import type { DataNode } from 'antd/es/tree';
import { FolderOutlined, KeyOutlined } from '@ant-design/icons';
import type { RedisKeyItem } from '../../types/api';

export function parseRedisDbIndex(raw?: string): number {
  const cleaned = String(raw || '').trim().toLowerCase().replace(/^db/, '');
  const n = Number.parseInt(cleaned, 10);
  return Number.isFinite(n) && n >= 0 ? n : 0;
}

export interface PrefixTreeNode extends DataNode {
  redisKey?: string;
  isFolder?: boolean;
  children?: PrefixTreeNode[];
}

export function quoteRedisArg(arg: string): string {
  return `"${arg.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
}

export function buildRedisCommand(parts: string[]): string {
  return parts
    .map((p, idx) => (idx === 0 ? p.toUpperCase() : quoteRedisArg(p)))
    .join(' ');
}

export function buildPrefixTree(items: RedisKeyItem[]): PrefixTreeNode[] {
  interface MutableBranch {
    segment: string;
    fullPath: string;
    children: Map<string, MutableBranch>;
    leafKey?: RedisKeyItem;
  }

  const root = new Map<string, MutableBranch>();
  for (const item of items) {
    const parts = item.key.split(':');
    let curMap = root;
    let prefix = '';
    for (let i = 0; i < parts.length; i++) {
      const seg = parts[i] || '(empty)';
      prefix = i === 0 ? seg : `${prefix}:${seg}`;
      const isLast = i === parts.length - 1;
      if (isLast) {
        curMap.set(`__leaf__${item.key}`, {
          segment: seg,
          fullPath: item.key,
          children: new Map(),
          leafKey: item
        });
      } else {
        const folderId = `__dir__${prefix}`;
        let branch = curMap.get(folderId);
        if (!branch) {
          branch = { segment: seg, fullPath: prefix, children: new Map() };
          curMap.set(folderId, branch);
        }
        curMap = branch.children;
      }
    }
  }

  const convert = (map: Map<string, MutableBranch>): PrefixTreeNode[] => {
    const nodes: PrefixTreeNode[] = [];
    for (const branch of map.values()) {
      if (branch.leafKey) {
        const leaf = branch.leafKey;
        nodes.push({
          key: `key:${leaf.key}`,
          redisKey: leaf.key,
          isLeaf: true,
          icon: <KeyOutlined />,
          title: (
            <Space size={4}>
              <span className="qs-mono" style={{ fontSize: 12 }}>
                {branch.segment}
              </span>
              <Tag color="blue" style={{ margin: 0, fontSize: 10, lineHeight: '14px' }}>
                {leaf.type}
              </Tag>
            </Space>
          )
        });
      } else {
        const children = convert(branch.children);
        nodes.push({
          key: `dir:${branch.fullPath}`,
          isFolder: true,
          icon: <FolderOutlined />,
          children,
          title: (
            <Space size={4}>
              <span style={{ fontWeight: 600, fontSize: 12 }}>{branch.segment}</span>
              <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                ({children.length})
              </Typography.Text>
            </Space>
          )
        });
      }
    }
    return nodes;
  };

  return convert(root);
}

export const CLI_QUICK_CHIPS = [
  'PING',
  'DBSIZE',
  'INFO memory',
  'INFO keyspace',
  'SLOWLOG GET 10',
  'CLIENT LIST'
];
