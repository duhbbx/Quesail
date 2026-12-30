import React from 'react';
import { Button, Modal, message } from 'antd';
import type { AssetItem, QueryResultResponse, QueryResultSet } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { ConversionFidelityDrawer } from './ConversionFidelityDrawer';
import { ExplainCalibrationPanel } from './ExplainCalibrationPanel';
import { InlineAiRewriteModal } from './InlineAiRewriteModal';
import { LintRulePackModal } from './LintRulePackModal';
import { ResultSetCompareModal, type CompareResultCandidate } from './ResultSetCompareModal';
import { ShareSnapshotModal } from './ShareSnapshotModal';
import { SqlV16InsightsDrawer } from './SqlV16InsightsDrawer';

export function wrapStatementsInTransaction(stmts: string[], driverKey?: string): string {
  const cleaned = stmts.map((s) => s.trim().replace(/;+\s*$/, '') + ';').join('\n');
  const d = (driverKey || '').toLowerCase();
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb')) {
    return `START TRANSACTION;\n${cleaned}\nCOMMIT;`;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `BEGIN TRANSACTION;\n${cleaned}\nCOMMIT TRANSACTION;`;
  }
  if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8') {
    return `${cleaned}\nCOMMIT;`;
  }
  return `BEGIN;\n${cleaned}\nCOMMIT;`;
}

export interface QueryTabKernelOverlayState {
  calibrationOpen: boolean;
  fidelityOpen: boolean;
  rulePackOpen: boolean;
  v16InsightsOpen?: boolean;
}

interface QueryTabKernelOverlaysProps {
  state: QueryTabKernelOverlayState;
  onCloseCalibration: () => void;
  onCloseFidelity: () => void;
  onCloseRulePack: () => void;
  onCloseV16Insights?: () => void;
  asset: AssetItem | null;
  database?: string;
  schema?: string;
  sql: string;
  selectedSql: string;
  onApplySql: (sql: string) => void;
  txPreviewOpen: boolean;
  txStagedSqls: string[];
  txCommitting: boolean;
  onCloseTxPreview: () => void;
  onRollbackManualTx: () => void;
  onCommitManualTx: () => void;
  inlineAiOpen: boolean;
  onCloseInlineAi: () => void;
  compareOpen: boolean;
  onCloseCompare: () => void;
  resultSets: QueryResultSet[];
  pinnedResults: Array<{ id: string; title: string; set: QueryResultSet }>;
  shareOpen: boolean;
  onCloseShare: () => void;
  activeResultSet: QueryResultResponse | null;
}

export const QueryTabKernelOverlays: React.FC<QueryTabKernelOverlaysProps> = ({
  state,
  onCloseCalibration,
  onCloseFidelity,
  onCloseRulePack,
  onCloseV16Insights,
  asset,
  database,
  schema,
  sql,
  selectedSql,
  onApplySql,
  txPreviewOpen,
  txStagedSqls,
  txCommitting,
  onCloseTxPreview,
  onRollbackManualTx,
  onCommitManualTx,
  inlineAiOpen,
  onCloseInlineAi,
  compareOpen,
  onCloseCompare,
  resultSets,
  pinnedResults,
  shareOpen,
  onCloseShare,
  activeResultSet
}) => {
  const dialect = asset?.driverKey || 'postgresql';
  return (
    <>
      <Modal
        title={`手动事务脚本预览 (${txStagedSqls.length} 条写入语句)`}
        open={txPreviewOpen}
        width={720}
        onCancel={onCloseTxPreview}
        footer={[
          <Button key="close" onClick={onCloseTxPreview}>
            关闭
          </Button>,
          <Button
            key="rollback"
            danger
            onClick={() => {
              onCloseTxPreview();
              onRollbackManualTx();
            }}
          >
            ROLLBACK 回滚
          </Button>,
          <Button
            key="commit"
            type="primary"
            loading={txCommitting}
            onClick={() => {
              onCloseTxPreview();
              onCommitManualTx();
            }}
          >
            COMMIT 提交
          </Button>
        ]}
      >
        <div style={{ height: 280, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
          <CodeMirrorEditor
            value={wrapStatementsInTransaction(txStagedSqls, asset?.driverKey)}
            language="sql"
            dialect={asset?.driverKey}
            readOnly
          />
        </div>
      </Modal>
      <InlineAiRewriteModal
        open={inlineAiOpen}
        onClose={onCloseInlineAi}
        asset={asset}
        database={database}
        schema={schema}
        selectedSql={selectedSql}
        fullSql={sql}
        onApplySql={(rewritten, replaceSelection) => {
          if (replaceSelection && selectedSql && sql.includes(selectedSql)) {
            onApplySql(sql.replace(selectedSql, rewritten));
          } else {
            onApplySql(rewritten);
          }
          message.success('已应用 AI 改写 SQL');
        }}
      />
      <ResultSetCompareModal
        open={compareOpen}
        onClose={onCloseCompare}
        candidates={[
          ...resultSets.map<CompareResultCandidate>((rs, i) => ({
            id: `result-${i}`,
            label: rs.title || `结果 ${i + 1}`,
            result: rs
          })),
          ...pinnedResults.map<CompareResultCandidate>((p) => ({
            id: p.id,
            label: `固定 · ${p.title}`,
            result: p.set
          }))
        ]}
      />
      <ShareSnapshotModal
        open={shareOpen}
        onClose={onCloseShare}
        defaultTitle={`${asset?.assetName || '查询'} 结果快照`}
        assetName={asset?.assetName}
        envTier={asset?.envTier}
        payload={activeResultSet ? { ...activeResultSet, rows: activeResultSet.rows.slice(0, 200), truncated: activeResultSet.truncated || activeResultSet.rows.length > 200 } : null}
      />
      <ExplainCalibrationPanel
        open={state.calibrationOpen}
        onClose={onCloseCalibration}
        asset={asset}
        database={database}
        schema={schema}
        sql={sql}
      />
      <ConversionFidelityDrawer
        open={state.fidelityOpen}
        onClose={onCloseFidelity}
        sourceDialect={dialect}
        sql={sql}
        onApplySql={onApplySql}
      />
      <LintRulePackModal
        open={state.rulePackOpen}
        onClose={onCloseRulePack}
        dialect={dialect}
        sql={sql}
      />
      <SqlV16InsightsDrawer
        open={Boolean(state.v16InsightsOpen)}
        onClose={() => onCloseV16Insights?.()}
        dialect={dialect}
        sql={sql}
        onApplySql={onApplySql}
      />
    </>
  );
};
