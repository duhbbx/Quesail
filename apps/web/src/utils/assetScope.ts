import type { AssetItem } from '../types/api';

function matchesGrantPattern(value: string, pattern: string): boolean {
  const target = value.trim().toLowerCase();
  const pat = pattern.trim().toLowerCase();
  if (!pat || !target) return false;
  if (pat === '*') return true;
  if (!pat.includes('*')) return target === pat;
  const escaped = pat.replace(/[.+?^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*');
  return new RegExp(`^${escaped}$`).test(target);
}

/**
 * Inspects explicit fine-grained DB/Schema grants attached to an asset.
 * When `restricted` is true, the user is scoped to the listed database patterns
 * rather than arbitrary/default asset databases.
 */
export function getGrantedDatabases(asset?: AssetItem | null): {
  restricted: boolean;
  databases: string[];
} {
  const now = Date.now();
  const activeScopes = (asset?.grantedScopes || []).filter(
    (sc) => !sc.expireMs || sc.expireMs > now
  );
  if (activeScopes.length === 0) {
    return { restricted: false, databases: [] };
  }
  if (activeScopes.some((sc) => (sc.databaseName || '').trim() === '*')) {
    return { restricted: false, databases: [] };
  }
  const databases = Array.from(
    new Set(
      activeScopes
        .map((sc) => (sc.databaseName || '').trim())
        .filter((d) => d.length > 0 && d !== '*')
    )
  );
  if (databases.length === 0) {
    return { restricted: false, databases: [] };
  }
  return { restricted: true, databases };
}

/**
 * Checks whether a candidate database name is permitted by the asset's explicit
 * fine-grained DB/Schema grants (returns true when unrestricted).
 */
export function isDatabaseAllowedByGrants(
  asset?: AssetItem | null,
  dbName?: string
): boolean {
  const { restricted, databases } = getGrantedDatabases(asset);
  if (!restricted) return true;
  const trimmed = (dbName || '').trim();
  if (!trimmed) return false;
  return databases.some((pat) => matchesGrantPattern(trimmed, pat));
}

/**
 * Resolves the safest initial/fallback database name for an asset, ensuring
 * DB-scoped users default to an explicitly granted database instead of an
 * ungranted connection default (e.g. MongoDB "admin" when granted "test").
 */
export function resolvePreferredDatabase(
  asset?: AssetItem | null,
  currentDb?: string
): string | undefined {
  const trimmedCurrent = (currentDb || '').trim() || undefined;
  const trimmedDefault = (asset?.dbName || '').trim() || undefined;
  const { restricted, databases } = getGrantedDatabases(asset);
  if (!restricted) {
    return trimmedCurrent || trimmedDefault;
  }
  if (trimmedCurrent && databases.some((pat) => matchesGrantPattern(trimmedCurrent, pat))) {
    return trimmedCurrent;
  }
  if (trimmedDefault && databases.some((pat) => matchesGrantPattern(trimmedDefault, pat))) {
    return trimmedDefault;
  }
  const explicit = databases.find((d) => !d.includes('*'));
  return explicit || databases[0];
}
