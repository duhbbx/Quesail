/**
 * Dialect-aware SQL identifier quoting helpers mirroring src/core/catalog.cpp
 * (`identifierNeedsQuoting` & `quoteIdentifier`).
 */

export const RESERVED_SQL_IDENTIFIERS = new Set<string>([
  'SELECT',
  'FROM',
  'WHERE',
  'ORDER',
  'GROUP',
  'BY',
  'HAVING',
  'LIMIT',
  'OFFSET',
  'FETCH',
  'FOR',
  'UNION',
  'EXCEPT',
  'INTERSECT',
  'INTO',
  'SET',
  'VALUES',
  'RETURNING',
  'WINDOW',
  'QUALIFY',
  'PREWHERE',
  'SAMPLE',
  'AS',
  'USER',
  'TABLE',
  'INDEX',
  'KEY',
  'COLUMN',
  'CONSTRAINT',
  'COMMENT',
  'STATUS',
  'TYPE',
  'DEFAULT',
  'CHECK',
  'PRIMARY',
  'FOREIGN',
  'REFERENCES',
  'VIEW',
  'TRIGGER',
  'FUNCTION',
  'PROCEDURE',
  'SEQUENCE',
  'SCHEMA',
  'DATABASE',
  'DESC',
  'ASC',
  'JOIN',
  'ALL',
  'AND',
  'OR',
  'NOT',
  'NULL',
  'TRUE',
  'FALSE',
  'IN',
  'IS',
  'ON',
  'INSERT',
  'UPDATE',
  'DELETE',
  'CREATE',
  'ALTER',
  'DROP',
  'TRUNCATE',
  'ROWNUM',
  'ROWID',
  'SYSDATE',
  'CURRENT',
  'CASE',
  'WHEN',
  'THEN',
  'ELSE',
  'END',
  'LIKE',
  'BETWEEN',
  'EXISTS',
  'DISTINCT',
  'WITH',
  'DATE',
  'TIME',
  'TIMESTAMP',
  'VALUE',
  'LEVEL',
  'SIZE',
  'COUNT',
  'SUM',
  'MAX',
  'MIN',
  'AVG'
]);

function normDialect(dialect?: string): string {
  return (dialect || '').trim().toLowerCase();
}

function isMySqlBacktickDialect(d: string): boolean {
  if (!d) return false;
  if (
    d === 'obmysql' ||
    d === 'oceanbase_mysql' ||
    d === 'mysql' ||
    d === 'mariadb' ||
    d === 'tidb' ||
    d === 'doris' ||
    d === 'starrocks' ||
    d === 'gbase8a' ||
    d === 'manticore' ||
    d === 'databend' ||
    d === 'tdengine' ||
    d === 'bigquery' ||
    d === 'hive' ||
    d === 'spark' ||
    d === 'databricks' ||
    d === 'impala'
  ) {
    return true;
  }
  return (
    d.includes('mysql') ||
    d.includes('maria') ||
    d.includes('tidb') ||
    d.includes('doris') ||
    d.includes('starrocks') ||
    d.includes('gbase8a') ||
    d.includes('databend') ||
    d.includes('tdengine') ||
    d.includes('bigquery') ||
    d.includes('hive') ||
    d.includes('spark') ||
    d.includes('databricks') ||
    d.includes('impala') ||
    (d.includes('spanner') && !d.includes('postgres'))
  );
}

function isSqlServerBracketDialect(d: string): boolean {
  return d.includes('sqlserver') || d.includes('mssql') || d === 'access';
}

function isHighGoUnicodeDialect(d: string): boolean {
  return d.includes('highgo') || d.includes('ivorysql');
}

function isClickHouseBacktickDialect(d: string): boolean {
  return d.includes('clickhouse') || d === 'ch';
}

function isUppercaseFoldingDialect(d: string): boolean {
  if (!d) return false;
  if (d.includes('oceanbase') && !d.includes('oracle')) return false;
  if (d === 'obmysql') return false;
  return (
    d.includes('oracle') ||
    d.includes('dameng') ||
    d === 'dm' ||
    d === 'dm8' ||
    d.includes('yashan') ||
    d.includes('db2') ||
    d.includes('snowflake') ||
    d.includes('firebird')
  );
}

function isLowercaseFoldingDialect(d: string): boolean {
  if (!d) return false;
  return (
    d.includes('postgres') ||
    d === 'pg' ||
    d.includes('kingbase') ||
    d.includes('opengauss') ||
    d.includes('vastbase') ||
    d.includes('gauss') ||
    d.includes('highgo') ||
    d.includes('ivorysql') ||
    d.includes('duckdb') ||
    d.includes('redshift') ||
    d.includes('hologres') ||
    d.includes('spanner_postgres')
  );
}

export function identifierNeedsQuoting(ident: string, dialect?: string): boolean {
  if (!ident) return true;
  if (!/^[a-zA-Z_][a-zA-Z0-9_$]*$/.test(ident)) return true;
  if (RESERVED_SQL_IDENTIFIERS.has(ident.toUpperCase())) return true;

  const d = normDialect(dialect);
  if (isUppercaseFoldingDialect(d)) {
    return ident !== ident.toUpperCase();
  }
  if (isLowercaseFoldingDialect(d)) {
    return ident !== ident.toLowerCase();
  }
  return false;
}

export function quoteSqlIdentifier(
  ident: string,
  dialect?: string,
  mode: 'minimal' | 'always' = 'minimal'
): string {
  if (!ident) return ident;
  if (mode === 'minimal' && !identifierNeedsQuoting(ident, dialect)) {
    return ident;
  }

  const d = normDialect(dialect);
  if (isHighGoUnicodeDialect(d)) {
    return `U&"${ident.replace(/\\/g, '\\\\').replace(/"/g, '""')}"`;
  }
  if (isClickHouseBacktickDialect(d)) {
    return `\`${ident.replace(/\\/g, '\\\\').replace(/`/g, '\\`')}\``;
  }
  if (isSqlServerBracketDialect(d)) {
    return `[${ident.replace(/\]/g, ']]')}]`;
  }
  if (isMySqlBacktickDialect(d)) {
    return `\`${ident.replace(/`/g, '``')}\``;
  }
  return `"${ident.replace(/"/g, '""')}"`;
}

export function formatQualifiedSqlName(
  parts: Array<string | undefined | null>,
  dialect?: string,
  mode: 'minimal' | 'always' = 'minimal'
): string {
  return parts
    .map((p) => (p ?? '').trim())
    .filter(Boolean)
    .map((p) => quoteSqlIdentifier(p, dialect, mode))
    .join('.');
}

export function quoteSqlTableRef(rawRef: string, dialect?: string): string {
  const trimmed = rawRef.trim();
  if (!trimmed) return trimmed;
  if (
    trimmed.startsWith('"') ||
    trimmed.startsWith('`') ||
    trimmed.startsWith('[') ||
    trimmed.startsWith('U&"')
  ) {
    return trimmed;
  }
  const parts = trimmed.split('.').map((p) => p.trim()).filter(Boolean);
  if (parts.length === 0) return trimmed;
  return formatQualifiedSqlName(parts, dialect, 'minimal');
}
