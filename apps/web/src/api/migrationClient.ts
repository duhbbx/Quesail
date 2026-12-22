import { request } from './client';
import type { SqlDiagnosticItem } from '../types/api';

export interface ConversionChangeItem {
  kind?: string;
  before: string;
  after: string;
}

export type ConversionMode = 'portable' | 'best_effort' | 'strict';
export type AssessmentTier = 'direct_run' | 'auto_rewritten' | 'manual_review';
export type FidelityLevel =
  | 'Exact'
  | 'SemanticallyEquivalent'
  | 'Approximate'
  | 'ManualReviewRequired'
  | 'Unsupported';

export interface SQLBatchItemInput {
  fileName: string;
  sql: string;
}

export interface SQLBatchAssessJsonRequest {
  sourceDriver: string;
  targetDriver: string;
  mode: ConversionMode;
  enableCanonicalMatrix: boolean;
  topologicalSchema: boolean;
  sourceQualifier?: string;
  targetQualifier?: string;
  sql?: string;
  fileName?: string;
  items?: SQLBatchItemInput[];
}

export interface SQLBatchFidelityEntry {
  level: FidelityLevel;
  category: string;
  sourceConstruct: string;
  targetConstruct: string;
  detail: string;
}

export interface MigrationDiffLine {
  sourceLine: number;
  targetLine: number;
  kind: 'context' | 'added' | 'removed' | 'changed' | string;
  sourceText: string;
  targetText: string;
}

export interface SQLBatchItemResult {
  index: number;
  fileName: string;
  statement: number;
  tier: AssessmentTier;
  disposition: string;
  fidelityLevel: FidelityLevel;
  sourceSql: string;
  targetSql: string;
  changes: ConversionChangeItem[];
  fidelityEntries: SQLBatchFidelityEntry[];
  diagnostics: SqlDiagnosticItem[];
  diffLines: MigrationDiffLine[];
}

export interface SQLBatchTopologicalStage {
  stage: string;
  objectName: string;
  sourceSql: string;
  targetSql: string;
  deferredForeignKey: boolean;
  fidelityLevel: FidelityLevel;
  diagnostics: SqlDiagnosticItem[];
}

export interface SQLBatchTopologicalResult {
  ok: boolean;
  targetValidated: boolean;
  cyclicForeignKeysDeferred: boolean;
  combinedSql: string;
  stages: SQLBatchTopologicalStage[];
  diagnostics: SqlDiagnosticItem[];
}

export interface SQLBatchAssessResult {
  sourceDialect: string;
  targetDialect: string;
  mode: ConversionMode;
  totalFiles: number;
  totalStatements: number;
  directRunCount: number;
  autoRewrittenCount: number;
  manualReviewCount: number;
  compatibilityScore: number;
  overallFidelity: FidelityLevel;
  fidelityCounts: {
    exact: number;
    equivalent: number;
    approximate: number;
    manualReview: number;
    unsupported: number;
  };
  categoryBreakdown: Array<{ category: string; count: number; level: FidelityLevel }>;
  combinedTargetSql: string;
  elapsedMs: number;
  items: SQLBatchItemResult[];
  topological?: SQLBatchTopologicalResult;
}

export interface MigrationSchemaSummary {
  name: string;
  objectCount: number;
  tableCount: number;
  estimatedBytes: number;
  exists: boolean;
}

export interface MigrationAssessRequest {
  sourceAssetId: string;
  targetAssetId: string;
  sourceDatabase?: string;
  targetDatabase?: string;
  sourceSchemas: string[];
  targetSchema: string;
  indexOverheadFactor?: number;
  autoCreateTargetSchema?: boolean;
  caseSensitive?: boolean;
}

export interface MigrationAssessResult {
  sourcePortrait: {
    databaseKind: string;
    version: string;
    charset: string;
    collation: string;
    objectCounts: Record<string, number>;
    totalEstimatedBytes: number;
    totalEstimatedRows: number;
    topLargestTables: Array<{
      schema: string;
      name: string;
      rowCount: number;
      sizeBytes: number;
      hasPrimaryKey: boolean;
      hasLob: boolean;
      isPartitioned: boolean;
      hasTrigger: boolean;
    }>;
    lobTableCount: number;
    partitionedTableCount: number;
    noPrimaryKeyTableCount: number;
    triggeredTableCount: number;
    circularFkTables: Array<{ tables: string[]; detail: string }>;
    compatibilityRisks: Array<{
      schema: string;
      objectName: string;
      kind: string;
      kindLabel: string;
      riskCategory: string;
      detail: string;
      recommendedHandling: string;
    }>;
    warnings: string[];
  };
  targetPortrait: {
    databaseKind: string;
    version: string;
    schemaName: string;
    exists: boolean;
    existingObjectCount: number;
    charset: string;
    collation: string;
    availableBytes: number;
    estimatedRequiredBytes: number;
    spaceStatus: string;
    detail: string;
  };
  strategy: {
    targetInitRecommendations: string[];
    recommendedOrder: string[];
    totalObjects: number;
    totalEstimatedBytes: number;
    estimatedMinSeconds: number;
    estimatedMaxSeconds: number;
  };
  preChecks: Array<{
    id: string;
    category: string;
    title: string;
    summary: string;
    detail: string;
    severity: 'pass' | 'warning' | 'blocker' | string;
    canForceOverride: boolean;
  }>;
  reportHtml: string;
}

export interface MigrationColumnLengthPolicy {
  charLengthMultiplier?: number;
  minVarcharLength?: number;
  maxVarcharBeforeText?: number;
  promoteOverLimitToText?: boolean;
  widenCharToVarchar?: boolean;
  widenUnsignedAndNumber?: boolean;
}

export interface MigrationPlanRequest {
  sourceAssetId: string;
  targetAssetId: string;
  sourceDatabase?: string;
  targetDatabase?: string;
  sourceSchemas: string[];
  targetSchema: string;
  objectConflict?: 'overwrite' | 'skip' | 'rename';
  dataConflict?: 'truncate_insert' | 'append' | 'upsert';
  identifierCase?: 'preserve' | 'lower' | 'upper' | 'target_default';
  caseSensitiveMatching?: boolean;
  emulateSequencesWithTable?: boolean;
  lengthPolicy?: MigrationColumnLengthPolicy;
}

export interface MigrationObjectPlan {
  objectKey: string;
  schema: string;
  name: string;
  targetName: string;
  kind: string;
  kindLabel: string;
  stage: string;
  stageLabel: string;
  stageOrder: number;
  selected: boolean;
  migrateData: boolean;
  rowCount: number;
  sizeBytes: number;
  hasPrimaryKey: boolean;
  dependsOn: string[];
  sourceDdl: string;
  convertedDdl: string;
  conversionStatus: 'direct' | 'degraded' | 'manual_required' | string;
  conversionStatusLabel: string;
  disposition: string;
  conversionNotes: string[];
  incompatibilityCategory: string;
  incompatibilityReason: string;
  migrationImpact: string;
  migrationRecommendation: string;
  diffLines: MigrationDiffLine[];
  subObjects: Array<{
    objectKey: string;
    name: string;
    targetName: string;
    kind: string;
    kindLabel: string;
    selected: boolean;
    unique: boolean;
    sourceDdl: string;
    convertedDdl: string;
    conversionStatus: string;
    disposition: string;
    incompatibilityReason: string;
  }>;
}

export interface MigrationPlanResult {
  taskId: string;
  warnings: string[];
  summary: {
    totalObjects: number;
    directCount: number;
    degradedCount: number;
    manualCount: number;
    totalRows: number;
    totalBytes: number;
  };
  combinedDdl: string;
  objects: MigrationObjectPlan[];
}

export interface MigrationExecuteRequest extends MigrationPlanRequest {
  selectedObjectKeys?: string[];
  migrateDataKeys?: string[];
  editedDdls?: Record<string, string>;
  batchSize?: number;
  workerThreads?: number;
  continueOnError?: boolean;
  splitTableConstraints?: boolean;
  autoCreateTargetSchema?: boolean;
  sampleVerifyRows?: number;
  maxRowsPerSec?: number;
  resumeFailedOnly?: boolean;
  dryRun: boolean;
}

export interface MigrationExecuteResult {
  dryRun: boolean;
  dryRunForced?: boolean;
  dryRunReason?: string;
  ok: boolean;
  totalObjects: number;
  selectedObjects?: number;
  succeededObjects: number;
  failedObjects: number;
  skippedObjects: number;
  totalRowsMigrated: number;
  elapsedMs: number;
  generatedSql: string;
  failedObjectsSql: string;
  reportHtml: string;
  objectResults: Array<{
    objectKey: string;
    schema: string;
    objectName: string;
    targetName: string;
    kind: string;
    kindLabel: string;
    stageOrder: number;
    status: string;
    sourceRows: number;
    migratedRows: number;
    targetRows: number;
    elapsedMs: number;
    schemaApplied: boolean;
    errorSummary: string;
  }>;
  errors: Array<{
    objectKey: string;
    objectName: string;
    kind: string;
    phase: string;
    category: string;
    failedSql: string;
    errorCode: string;
    rawMessage: string;
    suggestedAction: string;
  }>;
  verification?: {
    rowCounts: Array<{
      schema: string;
      tableName: string;
      sourceRows: number;
      targetRows: number;
      matched: boolean;
    }>;
    sampledDiffCount: number;
    foreignKeyCheckCount: number;
  };
  analysis?: {
    healthScore: number;
    healthGrade: string;
    executiveSummary: string;
    throughputRowsPerSec: number;
    phaseTimings: Array<{
      key: string;
      label: string;
      elapsedMs: number;
      sharePercent: number;
    }>;
  };
}

export const migrationApi = {
  sqlAssessJson(payload: SQLBatchAssessJsonRequest): Promise<SQLBatchAssessResult> {
    return request('/migration/sql-assess', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
  },
  sqlAssessUpload(formData: FormData): Promise<SQLBatchAssessResult> {
    return request('/migration/sql-assess', {
      method: 'POST',
      body: formData
    });
  },
  discoverSchemas(assetId: string, database?: string): Promise<{ schemas: MigrationSchemaSummary[] }> {
    return request('/migration/schemas', {
      method: 'POST',
      body: JSON.stringify({ assetId, database })
    });
  },
  assessLive(payload: MigrationAssessRequest): Promise<MigrationAssessResult> {
    return request('/migration/assess', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
  },
  planLive(payload: MigrationPlanRequest): Promise<MigrationPlanResult> {
    return request('/migration/plan', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
  },
  executeLive(payload: MigrationExecuteRequest): Promise<MigrationExecuteResult> {
    return request('/migration/execute', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
  }
};
