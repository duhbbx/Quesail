import React, { useMemo } from 'react';
import { Button, Checkbox, Divider, Dropdown, Popover, Segmented, Select, Space, Tooltip } from 'antd';
import type { MenuProps } from 'antd';
import {
  ApartmentOutlined,
  BookOutlined,
  BulbOutlined,
  ColumnHeightOutlined,
  ColumnWidthOutlined,
  CompassOutlined,
  DownOutlined,
  EditOutlined,
  ExpandOutlined,
  FolderOpenOutlined,
  FormatPainterOutlined,
  HistoryOutlined,
  RetweetOutlined,
  SafetyCertificateOutlined,
  SaveOutlined,
  SendOutlined,
  SnippetsOutlined,
  ToolOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import { SQL_FORMAT_PRESETS } from './sqlFormatPresets';
import { DialectOverrideSelect } from './QueryTabExtraPanels';
import type { CaseFormatOptions } from '../../types/webSyncTypes';

export type ResultLayoutMode = 'vertical' | 'horizontal' | 'editor_only';

interface QueryEditorToolbarProps {
  supportsSqlTools: boolean;
  hasAsset: boolean;
  snippetMenuItems: MenuProps['items'];
  outlineOpen: boolean;
  onToggleOutline: () => void;
  resultLayout: ResultLayoutMode;
  onChangeResultLayout: (layout: ResultLayoutMode) => void;
  onOpenSqlFile: () => void;
  onSaveSqlFile: () => void;
  onOpenSaveLibrary: () => void;
  onFormatSql: (opts?: { preset?: string; currentStatementOnly?: boolean }) => void;
  onExpandSelectStar: () => void;
  onPolicyCheck: () => void;
  onExplain: (analyze: boolean) => void;
  onOptimizeSql: () => void;
  onOpenConvertModal: () => void;
  onOpenExplainCalibrate?: () => void;
  onOpenConversionFidelity?: () => void;
  onOpenLintRulePack?: () => void;
  onOpenV16Insights?: () => void;
  onOpenRefactor?: () => void;
  continueOnError?: boolean;
  onToggleContinueOnError?: () => void;
  onOpenHistory: () => void;
  onOpenLocalHistory?: () => void;
  dialectOverride?: string;
  onChangeDialectOverride?: (d: string) => void;
  caseFormatOpts?: CaseFormatOptions;
  onChangeCaseFormatOpts?: (opts: CaseFormatOptions) => void;
  onSubmitTicket: () => void;
}

export const QueryEditorToolbar: React.FC<QueryEditorToolbarProps> = ({
  supportsSqlTools,
  hasAsset,
  snippetMenuItems,
  outlineOpen,
  onToggleOutline,
  resultLayout,
  onChangeResultLayout,
  onOpenSqlFile,
  onSaveSqlFile,
  onOpenSaveLibrary,
  onFormatSql,
  onExpandSelectStar,
  onPolicyCheck,
  onExplain,
  onOptimizeSql,
  onOpenConvertModal,
  onOpenExplainCalibrate,
  onOpenConversionFidelity,
  onOpenLintRulePack,
  onOpenV16Insights,
  onOpenRefactor,
  continueOnError,
  onToggleContinueOnError,
  onOpenHistory,
  onOpenLocalHistory,
  dialectOverride,
  onChangeDialectOverride,
  caseFormatOpts,
  onChangeCaseFormatOpts,
  onSubmitTicket
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();

  const formatMenuItems = useMemo<MenuProps['items']>(
    () => [
      { key: 'fmt-all', label: '格式化全部 SQL', onClick: () => onFormatSql() },
      { key: 'fmt-stmt', label: '格式化当前语句', onClick: () => onFormatSql({ currentStatementOnly: true }) },
      { type: 'divider' as const },
      ...SQL_FORMAT_PRESETS.map((p) => ({
        key: `fmt-${p.value}`,
        label: `按预设：${p.label}`,
        onClick: () => onFormatSql({ preset: p.value })
      }))
    ],
    [onFormatSql]
  );

  const scriptMenuItems = useMemo<MenuProps['items']>(
    () => [
      { key: 'open-sql', icon: <FolderOpenOutlined />, label: '打开 SQL', onClick: onOpenSqlFile },
      { key: 'save-sql', icon: <SaveOutlined />, label: '保存 SQL', onClick: onSaveSqlFile },
      { key: 'save-lib', icon: <BookOutlined />, label: '保存到查询库', onClick: onOpenSaveLibrary }
    ],
    [onOpenSqlFile, onSaveSqlFile, onOpenSaveLibrary]
  );

  const explainMenuItems = useMemo<MenuProps['items']>(
    () => [
      { key: 'explain', label: 'EXPLAIN (预估计划)', onClick: () => onExplain(false) },
      { key: 'explain-analyze', label: 'EXPLAIN ANALYZE (实际执行采样)', onClick: () => onExplain(true) },
      ...(onOpenExplainCalibrate
        ? [{ type: 'divider' as const }, { key: 'explain-calibrate', label: 'EXPLAIN 代价校准', onClick: onOpenExplainCalibrate }]
        : [])
    ],
    [onExplain, onOpenExplainCalibrate]
  );

  const moreMenuItems = useMemo<MenuProps['items']>(() => {
    const items: MenuProps['items'] = [];
    if (supportsSqlTools) {
      items.push(
        { key: 'expand-star', icon: <UnorderedListOutlined />, label: '展开 *', onClick: onExpandSelectStar },
        { key: 'convert-dialect', icon: <RetweetOutlined />, label: '方言转换', disabled: !hasAsset, onClick: onOpenConvertModal },
        ...(onOpenConversionFidelity
          ? [{ key: 'convert-fidelity', icon: <RetweetOutlined />, label: '转换保真报告', onClick: onOpenConversionFidelity }]
          : []),
        ...(onOpenLintRulePack
          ? [{ key: 'lint-rule-pack', icon: <SafetyCertificateOutlined />, label: '团队 Lint 规则包', onClick: onOpenLintRulePack }]
          : []),
        ...(onOpenV16Insights
          ? [{ key: 'sql-v16-insights', icon: <SafetyCertificateOutlined />, label: 'SQL 深度诊断', onClick: onOpenV16Insights }]
          : []),
        ...(onOpenRefactor
          ? [{ key: 'sql-refactor', icon: <EditOutlined />, label: t('refactor.menuLabel'), onClick: onOpenRefactor }]
          : []),
        { type: 'divider' }
      );
    }
    items.push({ key: 'history', icon: <HistoryOutlined />, label: t('workbench.history'), onClick: onOpenHistory });
    return items;
  }, [supportsSqlTools, hasAsset, onExpandSelectStar, onOpenConvertModal, onOpenConversionFidelity, onOpenLintRulePack, onOpenV16Insights, onOpenRefactor, onOpenHistory, t]);

  return (
    <div
      style={{
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'space-between',
        flexWrap: 'nowrap',
        gap: 8,
        padding: '4px 10px',
        background: themeSpec.colors.bgPanelHeader,
        borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
        flexShrink: 0,
        minHeight: 34
      }}
    >
      <div
        className="qs-toolbar-scroll"
        style={{
          display: 'flex',
          alignItems: 'center',
          gap: 4,
          flex: '1 1 auto',
          minWidth: 0,
          overflowX: 'auto',
          flexWrap: 'nowrap'
        }}
      >
        <Dropdown menu={{ items: scriptMenuItems }} trigger={['click']}>
          <Button size="small" icon={<FolderOpenOutlined />} style={{ flexShrink: 0 }}>
            脚本 <DownOutlined style={{ fontSize: 10, marginLeft: 2 }} />
          </Button>
        </Dropdown>
        <Dropdown menu={{ items: snippetMenuItems }}>
          <Button size="small" icon={<SnippetsOutlined />} style={{ flexShrink: 0 }}>
            {t('workbench.snippets')}
          </Button>
        </Dropdown>
        <Divider type="vertical" style={{ margin: '0 2px', height: 14, flexShrink: 0 }} />
        {supportsSqlTools && (
          <>
            <Dropdown.Button
              size="small"
              style={{ width: 'auto', flexShrink: 0 }}
              icon={<FormatPainterOutlined />}
              onClick={() => onFormatSql()}
              menu={{ items: formatMenuItems }}
            >
              {t('workbench.formatSql')}
            </Dropdown.Button>
            {onChangeCaseFormatOpts && (
              <Popover
                trigger="click"
                title="CASE 格式化选项"
                content={
                  <Space direction="vertical" size={6} style={{ width: 210 }}>
                    <Checkbox
                      checked={Boolean(caseFormatOpts?.indentCaseBranches)}
                      onChange={(e) => onChangeCaseFormatOpts({ ...caseFormatOpts, indentCaseBranches: e.target.checked })}
                    >
                      CASE 分支缩进
                    </Checkbox>
                    <Checkbox
                      checked={Boolean(caseFormatOpts?.alignCaseWhen)}
                      onChange={(e) => onChangeCaseFormatOpts({ ...caseFormatOpts, alignCaseWhen: e.target.checked })}
                    >
                      WHEN / THEN 对齐
                    </Checkbox>
                    <Select
                      size="small"
                      style={{ width: '100%' }}
                      value={caseFormatOpts?.caseThenStyle || 'Auto'}
                      onChange={(v) => onChangeCaseFormatOpts({ ...caseFormatOpts, caseThenStyle: v as CaseFormatOptions['caseThenStyle'] })}
                      options={[
                        { value: 'Auto', label: 'THEN: 自动' },
                        { value: 'SameLine', label: 'THEN: 同行' },
                        { value: 'NewLine', label: 'THEN: 换行' },
                        { value: 'NewLineIndented', label: 'THEN: 换行缩进' }
                      ]}
                    />
                  </Space>
                }
              >
                <Button size="small" style={{ flexShrink: 0 }}>CASE</Button>
              </Popover>
            )}
            {onChangeDialectOverride && (
              <DialectOverrideSelect value={dialectOverride || ''} onChange={onChangeDialectOverride} />
            )}
            <Dropdown.Button
              size="small"
              style={{ width: 'auto', flexShrink: 0 }}
              icon={<ApartmentOutlined />}
              onClick={() => onExplain(false)}
              menu={{ items: explainMenuItems }}
            >
              EXPLAIN
            </Dropdown.Button>
            <Button size="small" icon={<BulbOutlined />} disabled={!hasAsset} onClick={onOptimizeSql} style={{ flexShrink: 0 }}>
              优化建议
            </Button>
          </>
        )}
        <Button size="small" icon={<SafetyCertificateOutlined />} onClick={onPolicyCheck} style={{ flexShrink: 0 }}>
          {t('workbench.policyCheck')}
        </Button>
        {supportsSqlTools && (
          <Button
            size="small"
            icon={<CompassOutlined />}
            type={outlineOpen ? 'primary' : 'default'}
            ghost={outlineOpen}
            onClick={onToggleOutline}
            title={outlineOpen ? '隐藏左侧 SQL 结构导航' : '显示左侧 SQL 结构导航'}
            style={{ flexShrink: 0 }}
          >
            结构导航
          </Button>
        )}
        {onToggleContinueOnError && (
          <Tooltip title={t('pref.continueOnErrorDesc')}>
            <Button
              size="small"
              type={continueOnError ? 'primary' : 'default'}
              ghost={Boolean(continueOnError)}
              onClick={onToggleContinueOnError}
              style={{ flexShrink: 0 }}
            >
              {t('toolbar.continueOnError')}
            </Button>
          </Tooltip>
        )}
        {onOpenLocalHistory && (
          <Tooltip title="SQL 本地历史快照与恢复">
            <Button size="small" icon={<HistoryOutlined />} onClick={onOpenLocalHistory} style={{ flexShrink: 0 }}>
              本地历史
            </Button>
          </Tooltip>
        )}
        <Dropdown menu={{ items: moreMenuItems }} trigger={['click']}>
          <Button size="small" icon={<ToolOutlined />} style={{ flexShrink: 0 }}>
            更多 <DownOutlined style={{ fontSize: 10, marginLeft: 2 }} />
          </Button>
        </Dropdown>
      </div>

      <div style={{ display: 'flex', alignItems: 'center', gap: 6, flexShrink: 0 }}>
        <Button size="small" icon={<SendOutlined />} onClick={onSubmitTicket}>
          {t('workbench.submitTicket')}
        </Button>
        <Divider type="vertical" style={{ margin: '0 2px', height: 14 }} />
        <Segmented
          size="small"
          value={resultLayout}
          onChange={(val) => onChangeResultLayout(val as ResultLayoutMode)}
          options={[
            {
              value: 'vertical',
              icon: (
                <Tooltip title="结果区在下方">
                  <ColumnHeightOutlined />
                </Tooltip>
              )
            },
            {
              value: 'horizontal',
              icon: (
                <Tooltip title="结果区在右侧">
                  <ColumnWidthOutlined />
                </Tooltip>
              )
            },
            {
              value: 'editor_only',
              icon: (
                <Tooltip title="专注编辑">
                  <ExpandOutlined />
                </Tooltip>
              )
            }
          ]}
        />
      </div>
    </div>
  );
};
