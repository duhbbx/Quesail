import type { QueryResultResponse } from '../../types/api';

export interface ColumnMiniStats {
  fillPct: number;
  nullPct: number;
  distinctRatio: number;
}

export function computeHeaderMiniStats(result: QueryResultResponse | null): Map<string, ColumnMiniStats> {
  const map = new Map<string, ColumnMiniStats>();
  if (!result || result.rows.length === 0) return map;
  const sample = result.rows.slice(0, 500);
  const total = sample.length;
  result.columns.forEach((col, colIdx) => {
    let nulls = 0;
    const distinct = new Set<string>();
    for (const row of sample) {
      const v = row[colIdx];
      if (v === null || v === undefined || v === '') {
        nulls += 1;
      } else {
        distinct.add(String(v));
      }
    }
    const nonNull = total - nulls;
    map.set(col, {
      fillPct: Math.round((nonNull / total) * 100),
      nullPct: Math.round((nulls / total) * 100),
      distinctRatio: nonNull > 0 ? Math.round((distinct.size / nonNull) * 100) : 0
    });
  });
  return map;
}

export function computeStickyLeftOffsets(
  frozenCols: string[],
  headers: Array<{ id: string; getSize: () => number }>,
  rowNumWidth = 54
): Map<string, number> {
  const offsets = new Map<string, number>();
  let acc = rowNumWidth;
  for (const h of headers) {
    if (frozenCols.includes(h.id)) {
      offsets.set(h.id, acc);
      acc += h.getSize();
    }
  }
  return offsets;
}
