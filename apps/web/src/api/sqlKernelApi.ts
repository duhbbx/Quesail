import { request } from './client';

export interface SqlKernelStatus {
  available: boolean;
  abiVersion: number;
  libPath: string;
}

export interface SqlTextEdit {
  begin: number;
  end: number;
  replacement: string;
}

export interface SqlQuickFix {
  id: string;
  title: string;
  isPreferred: boolean;
  edits: SqlTextEdit[];
}

export interface SqlKernelDiagnostic {
  code: number;
  ruleId: string;
  severity: string;
  message: string;
  line: number;
  column: number;
  endLine: number;
  endColumn: number;
  range?: { begin: number; end: number };
  quickFixes?: SqlQuickFix[];
}

export interface SqlKernelLintResponse {
  engine: 'quesail_sql_c' | 'go_fallback';
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  diagnostics: SqlKernelDiagnostic[];
  errorCount: number;
  warningCount: number;
  infoCount: number;
  hintCount: number;
  blocked: boolean;
  error?: string;
}

export interface CustomLintPackResponse {
  yamlText: string;
  enabled: boolean;
  updatedMs: number;
  updatedBy?: string;
  canEdit: boolean;
}

export interface ExplainFeedbackFinding {
  ruleId?: string;
  severity?: string;
  title?: string;
  message?: string;
  recommendation?: string;
  suggestedSql?: string;
  node?: string;
  estimatedRows?: number;
  actualRows?: number;
  ratio?: number;
  [k: string]: unknown;
}

export interface ExplainFeedbackResponse {
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  parsed: boolean;
  analyzeData: boolean;
  hasActualStats: boolean;
  joinFeedbackCount: number;
  beforeCost?: number;
  afterCost?: number;
  calibratedNodes: number;
  compatible?: boolean;
  summary?: string;
  findings?: ExplainFeedbackFinding[];
  calibratedTables?: Array<Record<string, unknown>>;
  error?: string;
}

export interface ObjectUsageItem {
  source: 'saved_query' | 'bi_report' | 'schedule' | 'pipeline' | 'catalog_object';
  id: string;
  title: string;
  snippet: string;
  line: number;
  kind?: string;
}

export interface FindUsagesResponse {
  objectName: string;
  columnName?: string;
  schema?: string;
  totalCount: number;
  usages: ObjectUsageItem[];
  catalogNote?: string;
}

export interface LocalAnalyticsTablePayload {
  name: string;
  columns: string[];
  rows: Array<Array<string | number | boolean | null>>;
}

export interface LocalAnalyticsQueryResponse {
  columns: string[];
  rows: Array<Array<string | number | boolean | null>>;
  rowCount: number;
  truncated: boolean;
  durationMs: number;
}

export interface RedisSlowlogItem {
  id: number;
  timestamp: number;
  durationUs: number;
  command: string;
  clientAddr?: string;
  clientName?: string;
}

export interface V16CatalogColumn {
  name: string;
  type?: string;
  nullable?: boolean;
}

export interface V16CatalogForeignKey {
  name?: string;
  columns: string[];
  refTable: string;
  refColumns: string[];
}

export interface V16CatalogTable {
  database?: string;
  schema?: string;
  name: string;
  columns?: V16CatalogColumn[];
  primaryKey?: string[];
  foreignKeys?: V16CatalogForeignKey[];
}

export interface V16Catalog {
  tables: V16CatalogTable[];
}

export interface ValidateAiResponse {
  ok: boolean;
  valid: boolean;
  autoRepaired: boolean;
  originalSql: string;
  repairedSql: string;
  issues: Array<{
    kind: string;
    identifier: string;
    suggestedReplacement: string;
    message: string;
    begin: number;
    end: number;
  }>;
  error?: string;
}

export interface CounterexampleTable {
  tableName: string;
  columns: string[];
  rows: Array<Array<string | null>>;
}

export interface CheckEquivalenceResponse {
  ok: boolean;
  status: string;
  proofSummary: string;
  divergenceReason: string;
  counterexample: {
    found: boolean;
    category: string;
    explanation: string;
    inputTables: CounterexampleTable[];
    lhsOutputRows: string[];
    rhsOutputRows: string[];
  };
  error?: string;
}

export interface DeepLintResponse {
  ok: boolean;
  diagnostics: SqlKernelDiagnostic[];
  error?: string;
}

export interface InferFormatStyleResponse {
  ok: boolean;
  confidence: number;
  styleJson: string;
  stats: {
    samplesAnalyzed: number;
    upperKeywords: number;
    lowerKeywords: number;
    leadingCommas: number;
    trailingCommas: number;
  };
  error?: string;
}

export interface FkJoinSuggestionsResponse {
  ok: boolean;
  suggestions: Array<{
    targetTable: string;
    hopCount: number;
    joinClauseSql: string;
    score: number;
  }>;
  error?: string;
}

export interface DirtyFormatResponse {
  ok: boolean;
  sql: string;
  formattedStatementCount: number;
  untouchedStatementCount: number;
  dirtyStatementIndices: number[];
  error?: string;
}

export const sqlKernelApi = {
  status: () => request<SqlKernelStatus>('/sql/kernel/status'),
  lint: (payload: {
    dialect: string;
    sql: string;
    envTier?: string;
    lintConfigYaml?: string;
  }) =>
    request<SqlKernelLintResponse>('/sql/lint', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  validateAiSql: (payload: {
    dialect: string;
    sql: string;
    overlayScript?: string;
    catalog?: V16Catalog;
  }) =>
    request<ValidateAiResponse>('/sql/validate-ai', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  checkEquivalence: (payload: {
    dialect: string;
    lhsSql: string;
    rhsSql: string;
    catalog?: V16Catalog;
  }) =>
    request<CheckEquivalenceResponse>('/sql/check-equivalence', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  deepLint: (payload: {
    dialect: string;
    sql: string;
    patternDsl?: string;
    engineVersion?: { major: number; minor: number; patch: number };
    catalog?: V16Catalog;
  }) =>
    request<DeepLintResponse>('/sql/deep-lint', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  inferFormatStyle: (payload: { dialect: string; samples: string[] }) =>
    request<InferFormatStyleResponse>('/sql/infer-format-style', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  fkJoinSuggestions: (payload: {
    dialect: string;
    sql: string;
    maxHops?: number;
    catalog?: V16Catalog;
  }) =>
    request<FkJoinSuggestionsResponse>('/sql/fk-joins', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  dirtyFormat: (payload: {
    dialect: string;
    sql: string;
    dirtyRanges: Array<{ begin: number; end: number }>;
  }) =>
    request<DirtyFormatResponse>('/sql/dirty-format', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  workloadIndexPlan: (payload: {
    dialect: string;
    overlayScript?: string;
    catalog?: V16Catalog;
    queries: Array<{ sql: string; weight?: number }>;
    existingIndexes?: Array<{
      indexName: string;
      tableName: string;
      keyColumns: string[];
      includeColumns?: string[];
    }>;
    writeAmplificationWeight?: number;
    writeQueryFraction?: number;
    maxIndexes?: number;
  }) =>
    request<WorkloadIndexPlanResponse>('/sql/workload-indexes', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  semanticOptimize: (payload: {
    dialect: string;
    sql: string;
    overlayScript?: string;
    catalog?: V16Catalog;
    checkConstraints?: Array<{
      tableName: string;
      columnName: string;
      minInclusive?: number;
      maxInclusive?: number;
      allowedStrings?: string[];
    }>;
  }) =>
    request<SemanticOptimizeResponse>('/sql/semantic-optimize', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  multiDialectExtract: (payload: {
    dialect: string;
    sql: string;
    overlayScript?: string;
    catalog?: V16Catalog;
    targets?: string[];
  }) =>
    request<MultiDialectExtractResponse>('/sql/multi-dialect-extract', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  proceduralDeepLower: (payload: {
    sourceDialect: string;
    targetDialect: string;
    sql: string;
  }) =>
    request<ProceduralDeepLowerResponse>('/sql/procedural-lower', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  diffTestSynth: (payload: {
    sourceDialect: string;
    targetDialect: string;
    sourceSql: string;
    targetSql?: string;
    overlayScript?: string;
    catalog?: V16Catalog;
  }) =>
    request<DiffTestSynthResponse>('/sql/diff-test-synth', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  proveMigrationSafety: (payload: {
    dialect: string;
    sql: string;
    overlayScript?: string;
    catalog?: V16Catalog;
    existingViews?: Array<{ viewName: string; definitionSql: string }>;
    engineVersion?: string;
    requireOnlineDdl?: boolean;
  }) =>
    request<MigrationSafetyResponse>('/sql/migration-safety', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  explainFeedback: (payload: {
    dialect: string;
    sql?: string;
    explainText: string;
  }) =>
    request<ExplainFeedbackResponse>('/sql/explain-feedback', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  getCustomLintPack: () => request<CustomLintPackResponse>('/sql-lint/custom-pack'),
  saveCustomLintPack: (payload: { yamlText: string; enabled: boolean }) =>
    request<CustomLintPackResponse>('/sql-lint/custom-pack', {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),
  getPatternDslConfig: () => request<PatternDslConfigResponse>('/sql-lint/pattern-dsl'),
  savePatternDslConfig: (payload: { dslText: string; enabled: boolean; blockOnError: boolean }) =>
    request<PatternDslConfigResponse>('/sql-lint/pattern-dsl', {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),
  testPatternDsl: (payload: { dialect: string; sql: string; dslText: string }) =>
    request<DeepLintResponse>('/sql-lint/pattern-dsl/test', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  findUsages: (
    assetId: string,
    payload: { objectName: string; schema?: string; database?: string; columnName?: string }
  ) =>
    request<FindUsagesResponse>(`/workbench/${encodeURIComponent(assetId)}/find-usages`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  runFileAnalyticsQuery: (payload: {
    tables: LocalAnalyticsTablePayload[];
    sql: string;
    maxRows?: number;
  }) =>
    request<LocalAnalyticsQueryResponse>('/workbench/file-analytics/query', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  redisSlowlog: (assetId: string, count = 50) =>
    request<{ count: number; items: RedisSlowlogItem[] }>(
      `/multimodal/${encodeURIComponent(assetId)}/redis/slowlog`,
      {
        method: 'POST',
        body: JSON.stringify({ count })
      }
    )
};

/**
 * Applies UTF-8 byte-span text edits returned by C++ libquesail_sql_c safely
 * without corrupting multi-byte UTF-8 characters (e.g. Chinese SQL comments).
 */
export interface WorkloadIndexPlanResponse {
  ok: boolean;
  abiVersion: number;
  consolidatedRecommendations: Array<{
    tableName: string;
    keyColumns: string[];
    includeColumns: string[];
    covering: boolean;
    createIndexSql: string;
    estimatedBenefit: number;
    benefitRatio: number;
    rationale: string;
  }>;
  redundantExistingIndexes: Array<{
    indexName: string;
    tableName: string;
    coveredByIndex: string;
    reason: string;
  }>;
  netWorkloadGain: number;
  estimatedWritePenalty: number;
  queriesImproved: number;
  totalQueries: number;
  error?: string;
}

export interface SemanticOptimizeResponse {
  ok: boolean;
  abiVersion: number;
  planChanged: boolean;
  optimizedSql: string;
  transformations: Array<{
    kind: string;
    ruleName: string;
    explanation: string;
    rewrittenSqlHint: string;
  }>;
  error?: string;
}

export interface MultiDialectExtractResponse {
  ok: boolean;
  abiVersion: number;
  sharedBaseClasses: number;
  totalColoredNodes: number;
  targets: Array<{
    dialect: string;
    bestCost: number;
    eClassesExplored: number;
    selectedNodes: number;
    sql: string;
    idiomNotes: string[];
    usedColoredEGraph: boolean;
  }>;
  error?: string;
}

export interface ProceduralDeepLowerResponse {
  ok: boolean;
  abiVersion: number;
  loweredSql: string;
  handledAutonomousTx: boolean;
  handledRowtypeOrBulk: boolean;
  handledPackageState: boolean;
  mappedErrorCodes: boolean;
  notes: Array<{
    feature: string;
    code: string;
    summary: string;
    requiresRuntimeExtension: boolean;
  }>;
  audits: Array<{
    code: string;
    message: string;
    line: number;
    isWarning: boolean;
  }>;
  error?: string;
}

export interface DiffTestSynthResponse {
  ok: boolean;
  abiVersion: number;
  sourceSql: string;
  targetSql: string;
  seedDdlSource: string[];
  seedDdlTarget: string[];
  seedInserts: string[];
  hazards: Array<{
    code: string;
    category: string;
    description: string;
    probeValueHint: string;
  }>;
  verificationChecklist: string;
  error?: string;
}

export interface MigrationSafetyResponse {
  ok: boolean;
  abiVersion: number;
  zeroDowntimeSafe: boolean;
  reversible: boolean;
  roundTripEquivalent: boolean;
  statementsAnalyzed: number;
  hazards: Array<{
    code: string;
    severity: 'info' | 'warning' | 'blocking';
    statementIndex: number;
    objectName: string;
    message: string;
    remediationHint: string;
  }>;
  downMigrationStatements: string[];
  irreversibleReasons: string[];
  roundTripDiffs: string[];
  error?: string;
}

export interface PatternDslConfigResponse {
  dslText: string;
  enabled: boolean;
  blockOnError: boolean;
  updatedAt?: string;
  updatedBy?: string;
  canEdit: boolean;
}

export function applyUtf8TextEdits(sql: string, edits: SqlTextEdit[]): string {
  if (!edits || edits.length === 0) return sql;
  const encoder = new TextEncoder();
  const decoder = new TextDecoder('utf-8');
  const bytes = encoder.encode(sql);
  const sorted = [...edits].sort((a, b) => b.begin - a.begin || b.end - a.end);
  let buf = bytes;
  for (const edit of sorted) {
    const start = Math.max(0, Math.min(edit.begin, buf.length));
    const end = Math.max(start, Math.min(edit.end, buf.length));
    const repl = encoder.encode(edit.replacement);
    const next = new Uint8Array(buf.length - (end - start) + repl.length);
    next.set(buf.subarray(0, start), 0);
    next.set(repl, start);
    next.set(buf.subarray(end), start + repl.length);
    buf = next;
  }
  return decoder.decode(buf);
}
