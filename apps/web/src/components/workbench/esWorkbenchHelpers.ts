export interface EsHitRow {
  _id: string;
  _index: string;
  _score: string | number;
  _source: Record<string, unknown>;
  rawDoc: Record<string, unknown>;
}

export interface EsMappingField {
  path: string;
  type: string;
  analyzer?: string;
}

export function flattenMappingProps(
  propsObj: Record<string, unknown>,
  prefix: string,
  out: EsMappingField[]
): void {
  for (const [key, rawDef] of Object.entries(propsObj)) {
    if (!rawDef || typeof rawDef !== 'object') continue;
    const def = rawDef as Record<string, unknown>;
    const fullPath = prefix ? `${prefix}.${key}` : key;
    if (typeof def.type === 'string') {
      out.push({
        path: fullPath,
        type: def.type,
        analyzer: typeof def.analyzer === 'string' ? def.analyzer : undefined
      });
    } else if (def.properties && typeof def.properties === 'object') {
      out.push({ path: fullPath, type: 'object' });
    }
    if (def.properties && typeof def.properties === 'object') {
      flattenMappingProps(def.properties as Record<string, unknown>, fullPath, out);
    }
    if (def.fields && typeof def.fields === 'object') {
      flattenMappingProps(def.fields as Record<string, unknown>, fullPath, out);
    }
  }
}

export function extractMappingFields(mappingData: unknown): EsMappingField[] {
  if (!mappingData || typeof mappingData !== 'object') return [];
  const fields: EsMappingField[] = [];
  for (const idxObj of Object.values(mappingData as Record<string, unknown>)) {
    if (!idxObj || typeof idxObj !== 'object') continue;
    const mappings = (idxObj as Record<string, unknown>).mappings as Record<string, unknown> | undefined;
    const props = mappings?.properties as Record<string, unknown> | undefined;
    if (props && typeof props === 'object') {
      flattenMappingProps(props, '', fields);
    }
  }
  return fields;
}

export function parseSearchHits(rawText: string): { total: string; hits: EsHitRow[] } {
  if (!rawText.trim()) return { total: '0', hits: [] };
  try {
    const parsed = JSON.parse(rawText) as Record<string, unknown>;
    const hitsObj = (parsed.hits || {}) as Record<string, unknown>;
    const totalVal = hitsObj.total;
    let totalLabel = '0';
    if (typeof totalVal === 'number') {
      totalLabel = String(totalVal);
    } else if (totalVal && typeof totalVal === 'object') {
      totalLabel = String((totalVal as Record<string, unknown>).value ?? 0);
    }
    const rawHits = Array.isArray(hitsObj.hits) ? hitsObj.hits : [];
    const rows: EsHitRow[] = rawHits
      .filter((h): h is Record<string, unknown> => Boolean(h && typeof h === 'object'))
      .map((h) => ({
        _id: String(h._id ?? ''),
        _index: String(h._index ?? ''),
        _score: h._score !== null && h._score !== undefined ? Number(h._score) : '-',
        _source:
          h._source && typeof h._source === 'object' && !Array.isArray(h._source)
            ? (h._source as Record<string, unknown>)
            : {},
        rawDoc: h
      }));
    return { total: totalLabel, hits: rows };
  } catch {
    return { total: '0', hits: [] };
  }
}

export function isRestWriteRequest(method: string, path: string): boolean {
  const m = method.toUpperCase().trim();
  if (m === 'GET' || m === 'HEAD') return false;
  if (m === 'POST') {
    const clean = path.split('?')[0].toLowerCase().trim();
    if (
      clean.endsWith('/_search') ||
      clean.endsWith('/_count') ||
      clean.endsWith('/_analyze') ||
      clean.endsWith('/_msearch')
    ) {
      return false;
    }
  }
  return true;
}
