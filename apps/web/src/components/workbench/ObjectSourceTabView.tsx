import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Alert, Button, Space, Spin, Tag, Typography, message } from 'antd';
import {
  BugOutlined,
  CheckOutlined,
  CopyOutlined,
  FormatPainterOutlined,
  ReloadOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  CatalogNode,
  ObjectSourceResponse,
  SqlDiagnosticItem
} from '../../types/api';
import { CodeMirrorEditor, formatSqlQuick } from '../CodeMirrorEditor';

interface ObjectSourceTabViewProps {
  asset: AssetItem | null;
  node: CatalogNode;
}

export const ObjectSourceTabView: React.FC<ObjectSourceTabViewProps> = ({ asset, node }) => {
  const navigate = useNavigate();
  const { envPolicies, themeSpec } = useApp();

  const [loading, setLoading] = useState(false);
  const [sourceInfo, setSourceInfo] = useState<ObjectSourceResponse | null>(null);
  const [sql, setSql] = useState('');
  const [diagnostics, setDiagnostics] = useState<SqlDiagnosticItem[]>([]);
  const [jumpToLine, setJumpToLine] = useState<{ line: number; nonce: number } | null>(null);
  const [applying, setApplying] = useState(false);

  const loadSource = useCallback(async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await api.getObjectSource(asset.id, node);
      setSourceInfo(res);
      setSql(res.sourceSql || res.ddl || '');
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载对象源码失败');
    } finally {
      setLoading(false);
    }
  }, [asset, node]);

  useEffect(() => {
    void loadSource();
  }, [loadSource]);

  useEffect(() => {
    if (!asset || !sql.trim()) {
      setDiagnostics([]);
      return;
    }
    const timer = window.setTimeout(async () => {
      try {
        const res = await api.diagnoseSql(asset.id, {
          driver: asset.driverKey,
          database: node.database || asset.dbName,
          sql
        });
        setDiagnostics(res.diagnostics || []);
      } catch {
        // ignore background lint error
      }
    }, 450);
    return () => window.clearTimeout(timer);
  }, [asset, node.database, sql]);

  const activePolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)),
    [envPolicies, asset]
  );

  const canDirectApply = Boolean(
    asset &&
      sourceInfo?.editable !== false &&
      !asset.readOnly &&
      asset.envTier !== 'prod' &&
      !activePolicy?.requireTicket &&
      (activePolicy ? activePolicy.allowDirectDdl : true)
  );

  const handleFormat = async () => {
    if (!asset || !sql.trim()) return;
    try {
      const res = await api.formatSql(asset.id, { driver: asset.driverKey, sql });
      setSql(res.formattedSql || formatSqlQuick(sql));
    } catch {
      setSql(formatSqlQuick(sql));
    }
  };

  const handleApplyDirect = async () => {
    if (!asset || !sql.trim()) return;
    setApplying(true);
    try {
      await api.runWorkbenchQuery(asset.id, {
        database: node.database || asset.dbName,
        sql
      });
      message.success(`${node.name} 源码已直接编译/应用`);
      await loadSource();
    } catch (err) {
      message.error(err instanceof Error ? err.message : '应用对象源码失败');
    } finally {
      setApplying(false);
    }
  };

  if (loading && !sourceInfo) {
    return (
      <div className="qs-panel-card" style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Spin />
      </div>
    );
  }

  return (
    <div
      className="qs-panel-card"
      style={{
        padding: 10,
        display: 'flex',
        flexDirection: 'column',
        gap: 8,
        height: '100%',
        minHeight: 0
      }}
    >
      <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8, alignItems: 'center' }}>
        <Space wrap size={6}>
          <Tag color="blue">{(sourceInfo?.kind || node.kind).toUpperCase()}</Tag>
          <Typography.Text strong className="qs-mono">
            {node.schema ? `${node.schema}.${node.name}` : node.name}
          </Typography.Text>
          {sourceInfo?.health === 'invalid' && <Tag color="error">失效对象</Tag>}
          {sourceInfo?.health === 'warning' && <Tag color="warning">存在告警</Tag>}
          {sourceInfo?.health === 'healthy' && <Tag color="success">正常</Tag>}
        </Space>

        <Space wrap size={6}>
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadSource()}>
            刷新源码
          </Button>
          <Button size="small" icon={<FormatPainterOutlined />} onClick={() => void handleFormat()}>
            格式化 (C++)
          </Button>
          <Button
            size="small"
            icon={<CopyOutlined />}
            onClick={() => {
              navigator.clipboard?.writeText(sql);
              message.success('已复制源码 / DDL');
            }}
          >
            复制源码
          </Button>
          {canDirectApply && (
            <Button
              size="small"
              type="primary"
              icon={<CheckOutlined />}
              loading={applying}
              onClick={() => void handleApplyDirect()}
            >
              直接应用
            </Button>
          )}
          <Button
            size="small"
            type={canDirectApply ? 'default' : 'primary'}
            icon={<SendOutlined />}
            onClick={() =>
              navigate('/tickets', {
                state: {
                  prefillSql: sql,
                  assetId: asset?.id,
                  kind: 'sql_change',
                  title: `对象源码变更: ${node.schema ? `${node.schema}.${node.name}` : node.name}`
                }
              })
            }
          >
            提交变更工单
          </Button>
        </Space>
      </div>

      {sourceInfo?.statusMessage && (
        <Alert
          type={sourceInfo.health === 'invalid' ? 'error' : 'warning'}
          showIcon
          message={sourceInfo.statusMessage}
          style={{ padding: '4px 10px' }}
        />
      )}

      <div
        style={{
          flex: 1,
          minHeight: 140,
          height: '100%',
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden'
        }}
      >
        <CodeMirrorEditor
          value={sql}
          onChange={setSql}
          diagnostics={diagnostics}
          jumpToLine={jumpToLine}
          language="sql"
          dialect={asset?.driverKey}
          readOnly={sourceInfo?.editable === false}
        />
      </div>

      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          gap: 6,
          padding: '4px 8px',
          borderRadius: 6,
          background: themeSpec.colors.bgSubtle,
          border: `1px solid ${themeSpec.colors.borderSubtle}`,
          overflowX: 'auto'
        }}
      >
        <BugOutlined
          style={{
            color: diagnostics.some((d) => d.severity === 'error')
              ? themeSpec.colors.danger
              : diagnostics.length > 0
              ? themeSpec.colors.warning
              : themeSpec.colors.success
          }}
        />
        {diagnostics.length === 0 ? (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            源码诊断通过
          </Typography.Text>
        ) : (
          diagnostics.map((d, i) => (
            <Tag
              key={i}
              color={d.severity === 'error' ? 'error' : 'warning'}
              style={{ cursor: 'pointer', margin: 0 }}
              onClick={() => setJumpToLine({ line: d.line, nonce: Date.now() })}
            >
              L{d.line}: {d.message}
            </Tag>
          ))
        )}
      </div>
    </div>
  );
};
