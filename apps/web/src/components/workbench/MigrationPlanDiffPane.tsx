import React, { useMemo, useState } from 'react';
import { Alert, Button, Checkbox, Empty, Select, Space, Tag, Typography } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import type {
  MigrationColumnLengthPolicy,
  MigrationObjectPlan,
  MigrationPlanResult
} from '../../api/migrationClient';
import { useApp } from '../../contexts/AppContext';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';

interface MigrationPlanDiffPaneProps {
  sourceDriver?: string;
  targetDriver?: string;
  planLoading: boolean;
  planResult: MigrationPlanResult | null;
  objectConflict: 'overwrite' | 'skip' | 'rename';
  dataConflict: 'truncate_insert' | 'append' | 'upsert';
  identifierCase: 'preserve' | 'lower' | 'upper' | 'target_default';
  lengthPolicy: MigrationColumnLengthPolicy;
  selectedObjectKeys: Set<string>;
  migrateDataKeys: Set<string>;
  editedDdls: Record<string, string>;
  onChangeObjectConflict: (v: 'overwrite' | 'skip' | 'rename') => void;
  onChangeDataConflict: (v: 'truncate_insert' | 'append' | 'upsert') => void;
  onChangeIdentifierCase: (v: 'preserve' | 'lower' | 'upper' | 'target_default') => void;
  onChangeLengthMultiplier: (v: number) => void;
  onChangeSelectedObjectKeys: (next: Set<string>) => void;
  onChangeMigrateDataKeys: (next: Set<string>) => void;
  onChangeEditedDdl: (objectKey: string, ddl: string) => void;
  onRegeneratePlan: () => void;
  onNextStep: () => void;
}

export const MigrationPlanDiffPane: React.FC<MigrationPlanDiffPaneProps> = ({
  sourceDriver,
  targetDriver,
  planLoading,
  planResult,
  objectConflict,
  dataConflict,
  identifierCase,
  lengthPolicy,
  selectedObjectKeys,
  migrateDataKeys,
  editedDdls,
  onChangeObjectConflict,
  onChangeDataConflict,
  onChangeIdentifierCase,
  onChangeLengthMultiplier,
  onChangeSelectedObjectKeys,
  onChangeMigrateDataKeys,
  onChangeEditedDdl,
  onRegeneratePlan,
  onNextStep
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const ed = themeSpec.editor;

  const [stageFilter, setStageFilter] = useState<string>('all');
  const [activeObjKey, setActiveObjKey] = useState<string>('');
  const [editMode, setEditMode] = useState(false);

  const filteredPlanObjects = useMemo(() => {
    if (!planResult) return [];
    if (stageFilter === 'all') return planResult.objects;
    return planResult.objects.filter((o) => o.stage === stageFilter);
  }, [planResult, stageFilter]);

  const activeObj: MigrationObjectPlan | null = useMemo(() => {
    if (filteredPlanObjects.length === 0) return null;
    return filteredPlanObjects.find((o) => o.objectKey === activeObjKey) || filteredPlanObjects[0];
  }, [filteredPlanObjects, activeObjKey]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 10, flex: 1 }}>
      <div
        style={{
          padding: 10,
          borderRadius: 8,
          background: c.bgSurface,
          border: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          flexWrap: 'wrap',
          gap: 8,
          alignItems: 'center',
          justifyContent: 'space-between'
        }}
      >
        <Space wrap size={8}>
          <Select
            size="small"
            style={{ width: 135 }}
            value={objectConflict}
            onChange={onChangeObjectConflict}
            options={[
              { label: '对象冲突: 跳过', value: 'skip' },
              { label: '对象冲突: 覆盖', value: 'overwrite' },
              { label: '对象冲突: 重命名', value: 'rename' }
            ]}
          />
          <Select
            size="small"
            style={{ width: 155 }}
            value={dataConflict}
            onChange={onChangeDataConflict}
            options={[
              { label: '数据冲突: 追加', value: 'append' },
              { label: '数据冲突: 清空写入', value: 'truncate_insert' },
              { label: '数据冲突: Upsert', value: 'upsert' }
            ]}
          />
          <Select
            size="small"
            style={{ width: 155 }}
            value={identifierCase}
            onChange={onChangeIdentifierCase}
            options={[
              { label: '大小写: 目标默认', value: 'target_default' },
              { label: '大小写: 保持原样', value: 'preserve' },
              { label: '大小写: 全小写', value: 'lower' },
              { label: '大小写: 全大写', value: 'upper' }
            ]}
          />
          <Select
            size="small"
            style={{ width: 145 }}
            value={lengthPolicy.charLengthMultiplier || 1}
            onChange={onChangeLengthMultiplier}
            options={[
              { label: '字符长度 1x', value: 1 },
              { label: '字符长度 2x', value: 2 },
              { label: '字符长度 3x (UTF8)', value: 3 }
            ]}
          />
          <Button size="small" loading={planLoading} icon={<ReloadOutlined />} onClick={onRegeneratePlan}>
            重新生成方案
          </Button>
        </Space>
        <Button type="primary" size="small" onClick={onNextStep}>
          下一步: 执行参数配置
        </Button>
      </div>

      {planResult ? (
        <div
          style={{
            padding: 10,
            borderRadius: 8,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            flexDirection: 'column',
            gap: 8,
            flex: 1,
            minHeight: 460
          }}
        >
          <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
            <Space wrap size={6}>
              <Tag color="blue">总计 {planResult.summary.totalObjects}</Tag>
              <Tag color="success">直接兼容 {planResult.summary.directCount}</Tag>
              <Tag color="warning">降级兼容 {planResult.summary.degradedCount}</Tag>
              <Tag color="error">需人工介入 {planResult.summary.manualCount}</Tag>
            </Space>
            <Select
              size="small"
              style={{ width: 165 }}
              value={stageFilter}
              onChange={setStageFilter}
              options={[
                { label: '全部迁移阶段', value: 'all' },
                { label: '表结构', value: 'tables' },
                { label: '数据', value: 'data' },
                { label: '索引与约束', value: 'indexes_and_constraints' },
                { label: '视图', value: 'views' },
                { label: '序列', value: 'sequences' },
                { label: '函数与存储过程', value: 'routines' },
                { label: '触发器', value: 'triggers' }
              ]}
            />
          </div>

          <div style={{ height: 430 }}>
            <SplitPane
              direction="horizontal"
              storageKey="quesail_live_mig_split"
              defaultRatio={0.36}
              minFirstPx={250}
              minSecondPx={340}
              first={
                <div style={{ overflow: 'auto', height: '100%', paddingRight: 8, display: 'flex', flexDirection: 'column', gap: 6 }}>
                  {filteredPlanObjects.map((obj) => {
                    const checked = selectedObjectKeys.has(obj.objectKey);
                    const dataChecked = migrateDataKeys.has(obj.objectKey);
                    const active = activeObj?.objectKey === obj.objectKey;
                    return (
                      <div
                        key={obj.objectKey}
                        onClick={() => setActiveObjKey(obj.objectKey)}
                        style={{
                          padding: 8,
                          borderRadius: 6,
                          cursor: 'pointer',
                          background: active ? c.bgSelected : c.bgSubtle,
                          border: `1px solid ${active ? c.accentBorder : c.borderSubtle}`
                        }}
                      >
                        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 6 }}>
                          <Checkbox
                            checked={checked}
                            onClick={(e) => e.stopPropagation()}
                            onChange={(e) => {
                              const next = new Set(selectedObjectKeys);
                              if (e.target.checked) next.add(obj.objectKey);
                              else next.delete(obj.objectKey);
                              onChangeSelectedObjectKeys(next);
                            }}
                          >
                            <Typography.Text strong style={{ fontSize: 12, color: c.textPrimary }}>
                              {obj.schema}.{obj.name}
                            </Typography.Text>
                          </Checkbox>
                          <Tag
                            color={
                              obj.conversionStatus === 'direct'
                                ? 'success'
                                : obj.conversionStatus === 'degraded'
                                ? 'warning'
                                : 'error'
                            }
                          >
                            {obj.conversionStatusLabel}
                          </Tag>
                        </div>
                        <div style={{ display: 'flex', justifyContent: 'space-between', marginTop: 4, fontSize: 11, color: c.textMuted }}>
                          <span>
                            {obj.kindLabel} · {obj.stageLabel} · {obj.rowCount.toLocaleString()} 行
                          </span>
                          {obj.kind === 'table' && (
                            <Checkbox
                              checked={dataChecked}
                              onClick={(e) => e.stopPropagation()}
                              onChange={(e) => {
                                const next = new Set(migrateDataKeys);
                                if (e.target.checked) next.add(obj.objectKey);
                                else next.delete(obj.objectKey);
                                onChangeMigrateDataKeys(next);
                              }}
                            >
                              迁数据
                            </Checkbox>
                          )}
                        </div>
                      </div>
                    );
                  })}
                </div>
              }
              second={
                activeObj ? (
                  <div style={{ display: 'flex', flexDirection: 'column', gap: 8, paddingLeft: 10, height: '100%', overflow: 'auto' }}>
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
                      <Space>
                        <Typography.Text strong style={{ color: c.textPrimary }}>
                          {activeObj.schema}.{activeObj.name} → {activeObj.targetName}
                        </Typography.Text>
                        {editedDdls[activeObj.objectKey] !== undefined && <Tag color="purple">已手工改写</Tag>}
                      </Space>
                      <Button size="small" onClick={() => setEditMode((v) => !v)}>
                        {editMode ? '完成手工调整' : '编辑目标 DDL'}
                      </Button>
                    </div>

                    {(activeObj.incompatibilityReason || activeObj.migrationRecommendation) && (
                      <Alert
                        type={activeObj.conversionStatus === 'manual_required' ? 'error' : 'warning'}
                        showIcon
                        message={activeObj.incompatibilityReason || '兼容性提示'}
                        description={activeObj.migrationRecommendation}
                      />
                    )}

                    <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 8 }}>
                      <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                        <div style={{ padding: '4px 8px', background: c.bgPanelHeader, fontSize: 11, color: c.textSecondary }}>
                          源端 DDL
                        </div>
                        <CodeMirrorEditor value={activeObj.sourceDdl} dialect={sourceDriver} readOnly height="190px" />
                      </div>
                      <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                        <div style={{ padding: '4px 8px', background: c.bgPanelHeader, fontSize: 11, color: c.textSecondary }}>
                          目标端转换 DDL
                        </div>
                        <CodeMirrorEditor
                          value={editedDdls[activeObj.objectKey] ?? activeObj.convertedDdl}
                          dialect={targetDriver}
                          readOnly={!editMode}
                          onChange={(val) => onChangeEditedDdl(activeObj.objectKey, val)}
                          height="190px"
                        />
                      </div>
                    </div>

                    {activeObj.diffLines.length > 0 && (
                      <div
                        style={{
                          border: `1px solid ${c.borderSubtle}`,
                          borderRadius: 6,
                          overflow: 'hidden',
                          maxHeight: 140,
                          overflowY: 'auto',
                          fontFamily: 'monospace',
                          fontSize: 11
                        }}
                      >
                        {activeObj.diffLines.map((line, i) => (
                          <div
                            key={i}
                            style={{
                              display: 'grid',
                              gridTemplateColumns: '32px 1fr 32px 1fr',
                              background: line.kind !== 'context' ? ed.diffHighlightBg : c.bgSurface,
                              borderBottom: `1px solid ${c.borderSubtle}`,
                              padding: '2px 6px',
                              gap: 6
                            }}
                          >
                            <span style={{ color: c.textMuted }}>{line.sourceLine || ''}</span>
                            <span>{line.sourceText}</span>
                            <span style={{ color: c.textMuted }}>{line.targetLine || ''}</span>
                            <span>{line.targetText}</span>
                          </div>
                        ))}
                      </div>
                    )}
                  </div>
                ) : (
                  <Empty description="暂无匹配对象" />
                )
              }
            />
          </div>
        </div>
      ) : (
        <Empty description="请先在步骤 1 点击“生成 7 阶段迁移方案”" />
      )}
    </div>
  );
};
