import React, { useState } from 'react';
import { Segmented, Typography } from 'antd';
import { CloudSyncOutlined, CodeOutlined, FileSearchOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { AssetItem } from '../../types/api';
import { LiveHeteroMigrationPane } from './LiveHeteroMigrationPane';
import { ProceduralRvsdgPane } from './ProceduralRvsdgPane';
import { RewriteDslStudioPane } from './RewriteDslStudioPane';
import { SqlBatchAssessmentPane } from './SqlBatchAssessmentPane';

interface MigrationTabViewProps {
  dbAssets: AssetItem[];
  defaultSourceAssetId?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

export const MigrationTabView: React.FC<MigrationTabViewProps> = ({
  dbAssets,
  defaultSourceAssetId,
  onOpenInQuery
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const c = themeSpec.colors;
  const [studioMode, setStudioMode] = useState<'sql_assess' | 'live_migration' | 'rewrite_dsl' | 'procedural_rvsdg'>('sql_assess');

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', background: c.bgCanvas }}>
      <div
        style={{
          padding: '8px 14px',
          background: c.bgToolbar,
          borderBottom: `1px solid ${c.borderToolbar}`,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          flexWrap: 'wrap',
          gap: 12
        }}
      >
        <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
          <Typography.Text strong style={{ color: c.textPrimary, fontSize: 13 }}>
            异构迁移与评估工作台
          </Typography.Text>
          <Typography.Text style={{ color: c.textMuted, fontSize: 12 }}>
            基于 Quesail Portable 方言内核与 7 阶段迁移引擎
          </Typography.Text>
        </div>
        <Segmented
          value={studioMode}
          onChange={(v) => setStudioMode(v as 'sql_assess' | 'live_migration' | 'rewrite_dsl' | 'procedural_rvsdg')}
          options={[
            {
              label: (
                <span>
                  <FileSearchOutlined style={{ marginRight: 6 }} />
                  存量 SQL 批量评估与改写
                </span>
              ),
              value: 'sql_assess'
            },
            {
              label: (
                <span>
                  <CloudSyncOutlined style={{ marginRight: 6 }} />
                  线上异构库迁移
                </span>
              ),
              value: 'live_migration'
            },
            {
              label: (
                <span>
                  <CodeOutlined style={{ marginRight: 6 }} />
                  {t('migration.rewriteDslTab')}
                </span>
              ),
              value: 'rewrite_dsl'
            },
            {
              label: (
                <span>
                  <CodeOutlined style={{ marginRight: 6 }} />
                  过程脚本 RVSDG 转换
                </span>
              ),
              value: 'procedural_rvsdg'
            }
          ]}
        />
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'hidden' }}>
        {studioMode === 'sql_assess' ? (
          <SqlBatchAssessmentPane dbAssets={dbAssets} onOpenInQuery={onOpenInQuery} />
        ) : studioMode === 'rewrite_dsl' ? (
          <RewriteDslStudioPane onOpenInQuery={onOpenInQuery} />
        ) : studioMode === 'procedural_rvsdg' ? (
          <ProceduralRvsdgPane onOpenInQuery={onOpenInQuery} />
        ) : (
          <LiveHeteroMigrationPane
            dbAssets={dbAssets}
            defaultSourceAssetId={defaultSourceAssetId}
            onOpenInQuery={onOpenInQuery}
          />
        )}
      </div>
    </div>
  );
};
