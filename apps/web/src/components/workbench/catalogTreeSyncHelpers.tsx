import { message } from 'antd';
import type { MenuProps } from 'antd';
import { CopyOutlined, EditOutlined } from '@ant-design/icons';
import type { AssetItem, CatalogNode } from '../../types/api';
import {
  buildHostPort,
  buildPasswordlessConnectionUrl,
  buildPasswordlessJdbcUrl
} from '../../utils/connectionCopyHelper';

export interface RenameNamespaceTarget {
  asset: AssetItem;
  kind: 'database' | 'schema';
  name: string;
}

async function copyText(text: string, label: string): Promise<void> {
  try {
    await navigator.clipboard.writeText(text);
    message.success(`已复制${label}（不含密码）`);
  } catch {
    message.warning('剪贴板不可用，请手动复制');
  }
}

export function buildPasswordlessCopyMenuItem(
  asset: AssetItem,
  scope?: { database?: string; schema?: string }
): NonNullable<MenuProps['items']>[number] {
  const info = {
    driverKey: asset.driverKey,
    host: asset.host,
    port: asset.port,
    username: asset.username,
    dbName: asset.dbName
  };
  return {
    key: `copy_conn_info:${scope?.database || ''}:${scope?.schema || ''}`,
    icon: <CopyOutlined />,
    label: '复制连接信息（无密码）',
    children: [
      {
        key: 'copy_url',
        label: '复制连接 URL',
        onClick: () => void copyText(buildPasswordlessConnectionUrl(info, scope), '连接 URL')
      },
      {
        key: 'copy_jdbc',
        label: '复制 JDBC URL',
        onClick: () => void copyText(buildPasswordlessJdbcUrl(info, scope), 'JDBC URL')
      },
      {
        key: 'copy_host_port',
        label: '复制主机:端口',
        onClick: () => void copyText(buildHostPort(info), '主机:端口')
      }
    ]
  };
}

export function buildRenameNamespaceMenuItem(
  asset: AssetItem,
  node: CatalogNode,
  onOpenRename: (target: RenameNamespaceTarget) => void
): NonNullable<MenuProps['items']>[number] | null {
  if (node.kind !== 'database' && node.kind !== 'schema') return null;
  const kind: 'database' | 'schema' = node.kind === 'database' ? 'database' : 'schema';
  return {
    key: `rename_ns:${node.id}`,
    icon: <EditOutlined />,
    label: kind === 'database' ? '重命名数据库' : '重命名模式',
    onClick: () => onOpenRename({ asset, kind, name: node.name })
  };
}
