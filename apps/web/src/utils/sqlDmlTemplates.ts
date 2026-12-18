function normDriver(driverKey?: string): string {
  return (driverKey || '').trim().toLowerCase();
}

function usesTopLimitDialect(d: string): boolean {
  return (
    d.includes('sqlserver') ||
    d.includes('mssql') ||
    d === 'access' ||
    d.includes('sybase') ||
    d === 'ase'
  );
}

function usesFirstLimitDialect(d: string): boolean {
  return d.includes('firebird') || d.includes('informix');
}

function usesFetchFirstDialect(d: string): boolean {
  if (!d) return false;
  if (d.includes('obmysql') || d.includes('oceanbase_mysql')) return false;
  if (d.includes('oceanbase') && !d.includes('oracle')) return false;
  return d.includes('oracle') || d.includes('db2') || d.includes('derby');
}

/**
 * Builds a dialect-appropriate SELECT statement with row limiting (`TOP`, `FIRST`,
 * `FETCH FIRST ... ROWS ONLY`, or `LIMIT`).
 */
export function buildSelectRowLimitSql(
  selectClause: string,
  fromTarget: string,
  driverKey?: string,
  options?: { whereClause?: string; limit?: number }
): string {
  const limit = options?.limit && options.limit > 0 ? Math.floor(options.limit) : 100;
  const whereText = options?.whereClause?.trim();
  const whereBlock = whereText ? `\nWHERE ${whereText}` : '';
  const selectSep = selectClause.startsWith('\n') ? '' : ' ';
  const d = normDriver(driverKey);

  if (usesTopLimitDialect(d)) {
    return `SELECT TOP ${limit}${selectSep}${selectClause}\nFROM ${fromTarget}${whereBlock};`;
  }
  if (usesFirstLimitDialect(d)) {
    return `SELECT FIRST ${limit}${selectSep}${selectClause}\nFROM ${fromTarget}${whereBlock};`;
  }
  if (usesFetchFirstDialect(d)) {
    return `SELECT${selectSep}${selectClause}\nFROM ${fromTarget}${whereBlock}\nFETCH FIRST ${limit} ROWS ONLY;`;
  }
  return `SELECT${selectSep}${selectClause}\nFROM ${fromTarget}${whereBlock}\nLIMIT ${limit};`;
}
