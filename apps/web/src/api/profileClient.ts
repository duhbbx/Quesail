import { getAccessToken } from './client';

export interface ProfileRequestPayload {
  title?: string;
  columns: string[];
  columnTypes?: string[];
  rows: unknown[][];
  topLimit?: number;
  histogramBins?: number;
}

export interface ProfileQualityFlag {
  code: string;
  label: string;
  detail: string;
  severity: 'info' | 'warning' | 'critical';
}

export interface ProfileHistogramBin {
  lower: number;
  upper: number;
  count: number;
  percent: number;
  hasOutliers: boolean;
  label: string;
}

export interface ProfileTopValue {
  value: string;
  count: number;
  percent: number;
}

export interface ColumnProfileDTO {
  columnIndex: number;
  columnName: string;
  declaredType: string;
  inferredKind: string;
  totalRows: number;
  nonNullCount: number;
  nullCount: number;
  emptyStringCount: number;
  whitespaceOnlyCount: number;
  validNonEmptyCount: number;
  fillRatePercent: number;
  nullRatePercent: number;
  emptyRatePercent: number;
  distinctCount: number;
  cardinalityPercent: number;
  cardinalityTag: string;
  hasNumeric: boolean;
  numericCount: number;
  zeroCount: number;
  negativeCount: number;
  positiveCount: number;
  minNum: number;
  p05: number;
  q1: number;
  median: number;
  q3: number;
  p95: number;
  maxNum: number;
  mean: number;
  stdDev: number;
  iqr: number;
  outlierLowerFence: number;
  outlierUpperFence: number;
  lowOutlierCount: number;
  highOutlierCount: number;
  histogram: ProfileHistogramBin[];
  hasTextLength: boolean;
  minLength: number;
  maxLength: number;
  avgLength: number;
  topValues: ProfileTopValue[];
  qualityFlags: ProfileQualityFlag[];
  maxSeverity: 'info' | 'warning' | 'critical';
  hasQualityWarning: boolean;
}

export interface DatasetProfileReportDTO {
  title: string;
  totalRows: number;
  sampledRows: number;
  columnCount: number;
  avgFillRatePercent: number;
  alertColumnCount: number;
  highNullColumnCount: number;
  outlierColumnCount: number;
  truncated: boolean;
  columns: ColumnProfileDTO[];
  markdown: string;
  csv: string;
}

export interface ColumnDriftDTO {
  columnName: string;
  driftKind: 'unchanged' | 'drifted' | 'added' | 'removed';
  significantDrift: boolean;
  leftFillRate: number;
  rightFillRate: number;
  fillRateDelta: number;
  leftDistinct: number;
  rightDistinct: number;
  leftCardinality: number;
  rightCardinality: number;
  cardinalityDelta: number;
  hasNumericMean: boolean;
  leftMean: number;
  rightMean: number;
  meanDeltaPercent: number;
  leftTop1: string;
  rightTop1: string;
  topValueChanged: boolean;
  summary: string;
}

export interface DatasetProfileDiffDTO {
  leftTitle: string;
  rightTitle: string;
  leftRows: number;
  rightRows: number;
  driftedCount: number;
  addedCount: number;
  removedCount: number;
  columns: ColumnDriftDTO[];
  markdown: string;
}

async function profileFetch<T>(url: string, body: unknown): Promise<T> {
  const token = getAccessToken();
  const res = await fetch(url, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      ...(token ? { Authorization: `Bearer ${token}` } : {})
    },
    body: JSON.stringify(body)
  });
  const text = await res.text();
  let data: unknown = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    data = null;
  }
  if (!res.ok) {
    const errObj = (data || {}) as { message?: string; error?: string };
    throw new Error(errObj.message || errObj.error || `请求失败 (HTTP ${res.status})`);
  }
  return data as T;
}

export const profileApi = {
  computeProfile: (payload: ProfileRequestPayload) =>
    profileFetch<DatasetProfileReportDTO>('/api/v1/query/profile', payload),
  diffProfiles: (left: ProfileRequestPayload, right: ProfileRequestPayload) =>
    profileFetch<DatasetProfileDiffDTO>('/api/v1/query/profile-diff', { left, right })
};
