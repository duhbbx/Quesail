export const SQL_FORMAT_PRESETS = [
  { value: 'Readable', label: '易读 (Readable)' },
  { value: 'Compact', label: '紧凑 (Compact)' },
  { value: 'Expanded', label: '展开 (Expanded)' },
  { value: 'River', label: '河流对齐 (River)' },
  { value: 'Navicat', label: 'Navicat' },
  { value: 'DataGrip', label: 'DataGrip' },
  { value: 'PgFormatter', label: 'pgFormatter' },
  { value: 'OneLine', label: '单行压缩 (OneLine)' }
] as const;

export type SqlFormatPresetId = (typeof SQL_FORMAT_PRESETS)[number]['value'];

export interface SqlFormatPrefPayload {
  preset?: string;
  keywordCase?: string;
  indentWidth?: number;
  commaStyle?: string;
  blankLinesBetweenStatements?: number;
  routineMaxEmptyLines?: number;
  formatOnSave?: boolean;
  indentCaseBranches?: boolean;
  alignCaseWhen?: boolean;
  caseWhenIndent?: 'Indented' | 'SameColumn';
  caseThenStyle?: 'Auto' | 'SameLine' | 'NewLine' | 'NewLineIndented';
}
