import type { TableDetailResponse } from '../types/api';
import { formatQualifiedSqlName, quoteSqlIdentifier } from './sqlIdentifiers';

function escapeSqlLiteral(val: string): string {
  return `'${val.replace(/'/g, "''")}'`;
}

function isMySqlFamily(driverKey?: string): boolean {
  const d = (driverKey || '').toLowerCase();
  return (
    d.includes('mysql') ||
    d.includes('maria') ||
    d.includes('tidb') ||
    d.includes('doris') ||
    d.includes('starrocks')
  );
}

function isPgFamily(driverKey?: string): boolean {
  const d = (driverKey || '').toLowerCase();
  return (
    d.includes('postgres') ||
    d === 'pg' ||
    d.includes('kingbase') ||
    d.includes('opengauss') ||
    d.includes('vastbase') ||
    d.includes('highgo') ||
    d.includes('gauss') ||
    d.includes('duckdb')
  );
}

function isMssqlFamily(driverKey?: string): boolean {
  const d = (driverKey || '').toLowerCase();
  return d.includes('sqlserver') || d.includes('mssql');
}

export function buildCreateTableDdl(draft: TableDetailResponse, driverKey?: string): string {
  const mysql = isMySqlFamily(driverKey);
  const pg = isPgFamily(driverKey);
  const mssql = isMssqlFamily(driverKey);
  const d = (driverKey || '').toLowerCase();
  const isOracleOrDm = !mysql && (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8');

  const fullName = formatQualifiedSqlName([draft.schema, draft.table], driverKey);
  const cols = draft.columns.filter((c) => c.name.trim() !== '');
  const pkCols = cols.filter((c) => c.primaryKey).map((c) => quoteSqlIdentifier(c.name, driverKey));

  const colLines: string[] = cols.map((col) => {
    const qCol = quoteSqlIdentifier(col.name, driverKey);
    let colType = (col.type || 'VARCHAR(128)').trim();
    if (col.autoIncrement && pg && colType.toLowerCase().includes('bigint')) {
      colType = 'BIGSERIAL';
    } else if (col.autoIncrement && pg && colType.toLowerCase().includes('int')) {
      colType = 'SERIAL';
    }
    const parts: string[] = [`  ${qCol}`, colType];
    if (col.autoIncrement) {
      if (mysql) parts.push('AUTO_INCREMENT');
      else if (mssql) parts.push('IDENTITY(1,1)');
      else if (isOracleOrDm && !d.includes('oracle')) parts.push('IDENTITY(1, 1)');
    }
    if (!col.nullable || col.primaryKey) {
      parts.push('NOT NULL');
    } else {
      parts.push('NULL');
    }
    if (col.defaultValue !== undefined && col.defaultValue.trim() !== '') {
      parts.push(`DEFAULT ${col.defaultValue.trim()}`);
    }
    if (mysql && col.comment?.trim()) {
      parts.push(`COMMENT ${escapeSqlLiteral(col.comment.trim())}`);
    }
    return parts.join(' ');
  });

  if (pkCols.length > 0) {
    colLines.push(`  PRIMARY KEY (${pkCols.join(', ')})`);
  }

  for (const fk of draft.foreignKeys || []) {
    if (!fk.columns.length || !fk.refTable || !fk.refColumns.length) continue;
    const fkCols = fk.columns.map((c) => quoteSqlIdentifier(c, driverKey)).join(', ');
    const refTable = formatQualifiedSqlName([fk.refSchema || draft.schema, fk.refTable], driverKey);
    const refCols = fk.refColumns.map((c) => quoteSqlIdentifier(c, driverKey)).join(', ');
    const constraint = fk.name ? `CONSTRAINT ${quoteSqlIdentifier(fk.name, driverKey)} ` : '';
    let fkLine = `  ${constraint}FOREIGN KEY (${fkCols}) REFERENCES ${refTable} (${refCols})`;
    if (fk.onDelete) fkLine += ` ON DELETE ${fk.onDelete}`;
    if (fk.onUpdate) fkLine += ` ON UPDATE ${fk.onUpdate}`;
    colLines.push(fkLine);
  }

  const tailOpts: string[] = [];
  if (mysql) {
    if (draft.engine?.trim()) tailOpts.push(`ENGINE=${draft.engine.trim()}`);
    if (draft.charset?.trim()) tailOpts.push(`DEFAULT CHARSET=${draft.charset.trim()}`);
    if (draft.comment?.trim()) tailOpts.push(`COMMENT=${escapeSqlLiteral(draft.comment.trim())}`);
  }
  const createStmt = `CREATE TABLE ${fullName} (\n${colLines.join(',\n')}\n)${tailOpts.length ? ' ' + tailOpts.join(' ') : ''};`;

  const extraStmts: string[] = [];
  for (const idx of draft.indexes || []) {
    if (!idx.name.trim() || !idx.columns.length) continue;
    const qIdx = quoteSqlIdentifier(idx.name.trim(), driverKey);
    const qIdxCols = idx.columns.map((c) => quoteSqlIdentifier(c, driverKey)).join(', ');
    extraStmts.push(`CREATE ${idx.unique ? 'UNIQUE ' : ''}INDEX ${qIdx} ON ${fullName} (${qIdxCols});`);
  }

  if (!mysql && !mssql) {
    if (draft.comment?.trim()) {
      extraStmts.push(`COMMENT ON TABLE ${fullName} IS ${escapeSqlLiteral(draft.comment.trim())};`);
    }
    for (const col of cols) {
      if (col.comment?.trim()) {
        const qCol = quoteSqlIdentifier(col.name, driverKey);
        extraStmts.push(`COMMENT ON COLUMN ${fullName}.${qCol} IS ${escapeSqlLiteral(col.comment.trim())};`);
      }
    }
  }

  return [createStmt, ...extraStmts].join('\n\n');
}

export function buildRenameTableDdl(
  schema: string | undefined,
  oldTable: string,
  newTable: string,
  driverKey?: string
): string {
  const fromFull = formatQualifiedSqlName([schema, oldTable], driverKey);
  const toFull = formatQualifiedSqlName([schema, newTable], driverKey);
  const toShort = quoteSqlIdentifier(newTable, driverKey);

  if (isMySqlFamily(driverKey)) {
    return `RENAME TABLE ${fromFull} TO ${toFull};`;
  }
  if (isMssqlFamily(driverKey)) {
    return `EXEC sp_rename '${schema ? `${schema}.${oldTable}` : oldTable}', '${newTable}';`;
  }
  return `ALTER TABLE ${fromFull} RENAME TO ${toShort};`;
}

export function buildCopyTableDdl(
  schema: string | undefined,
  sourceTable: string,
  targetTable: string,
  includeData: boolean,
  driverKey?: string
): string {
  const srcFull = formatQualifiedSqlName([schema, sourceTable], driverKey);
  const dstFull = formatQualifiedSqlName([schema, targetTable], driverKey);

  if (isMySqlFamily(driverKey)) {
    if (!includeData) {
      return `CREATE TABLE ${dstFull} LIKE ${srcFull};`;
    }
    return `CREATE TABLE ${dstFull} LIKE ${srcFull};\nINSERT INTO ${dstFull} SELECT * FROM ${srcFull};`;
  }
  if (isMssqlFamily(driverKey)) {
    return includeData
      ? `SELECT * INTO ${dstFull} FROM ${srcFull};`
      : `SELECT * INTO ${dstFull} FROM ${srcFull} WHERE 1 = 0;`;
  }
  return includeData
    ? `CREATE TABLE ${dstFull} AS SELECT * FROM ${srcFull};`
    : `CREATE TABLE ${dstFull} AS SELECT * FROM ${srcFull} WHERE 1 = 0;`;
}
