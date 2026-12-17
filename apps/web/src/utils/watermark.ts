import type { QuesailThemeSpec } from '../themes/tokens';
import type { EnvPolicyItem, WatermarkStyleConfig, WatermarkTone } from '../types/api';

export const DEFAULT_WATERMARK_STYLE: WatermarkStyleConfig = {
  opacity: 0.08,
  fontSize: 13,
  fontWeight: 600,
  rotate: -24,
  gapX: 140,
  gapY: 120,
  zIndex: 20,
  tone: 'danger',
  showUserAsset: true,
  showTimestamp: true
};

const VALID_TONES = new Set<WatermarkTone>(['danger', 'warning', 'accent', 'neutral']);

function clampNum(val: unknown, fallback: number, min: number, max: number): number {
  const num = typeof val === 'number' ? val : Number(val);
  if (!Number.isFinite(num)) return fallback;
  if (num < min) return min;
  if (num > max) return max;
  return num;
}

export function normalizeWatermarkStyle(policy?: EnvPolicyItem | null): WatermarkStyleConfig {
  const raw = (policy?.policy?.watermark ?? policy?.policyJson?.watermark) as
    | Partial<WatermarkStyleConfig>
    | undefined;
  if (!raw || typeof raw !== 'object') {
    return { ...DEFAULT_WATERMARK_STYLE };
  }
  const rawTone = typeof raw.tone === 'string' ? (raw.tone.trim().toLowerCase() as WatermarkTone) : 'danger';
  return {
    opacity: Math.round(clampNum(raw.opacity, DEFAULT_WATERMARK_STYLE.opacity, 0.02, 0.45) * 100) / 100,
    fontSize: Math.round(clampNum(raw.fontSize, DEFAULT_WATERMARK_STYLE.fontSize, 10, 32)),
    fontWeight: Math.round(clampNum(raw.fontWeight, DEFAULT_WATERMARK_STYLE.fontWeight, 300, 900)),
    rotate: Math.round(clampNum(raw.rotate, DEFAULT_WATERMARK_STYLE.rotate, -90, 90)),
    gapX: Math.round(clampNum(raw.gapX, DEFAULT_WATERMARK_STYLE.gapX, 40, 400)),
    gapY: Math.round(clampNum(raw.gapY, DEFAULT_WATERMARK_STYLE.gapY, 40, 400)),
    zIndex: Math.round(clampNum(raw.zIndex, DEFAULT_WATERMARK_STYLE.zIndex, 1, 100)),
    tone: VALID_TONES.has(rawTone) ? rawTone : DEFAULT_WATERMARK_STYLE.tone,
    showUserAsset: typeof raw.showUserAsset === 'boolean' ? raw.showUserAsset : DEFAULT_WATERMARK_STYLE.showUserAsset,
    showTimestamp: typeof raw.showTimestamp === 'boolean' ? raw.showTimestamp : DEFAULT_WATERMARK_STYLE.showTimestamp
  };
}

export function withWatermarkStyle(
  policy: EnvPolicyItem,
  patch: Partial<WatermarkStyleConfig>
): EnvPolicyItem {
  const current = normalizeWatermarkStyle(policy);
  const nextStyle = normalizeWatermarkStyle({
    ...policy,
    policy: {
      ...(policy.policy || {}),
      watermark: {
        ...current,
        ...patch
      }
    }
  });
  return {
    ...policy,
    policy: {
      ...(policy.policy || {}),
      watermark: nextStyle
    }
  };
}

export function resolveWatermarkColor(
  tone: WatermarkTone,
  opacity: number,
  themeSpec: QuesailThemeSpec
): string {
  const c = themeSpec.colors;
  const base =
    tone === 'warning'
      ? c.warning
      : tone === 'accent'
      ? c.accent
      : tone === 'neutral'
      ? c.textSecondary
      : c.danger;

  const clampedOpacity = clampNum(opacity, DEFAULT_WATERMARK_STYLE.opacity, 0.02, 0.45);
  const alphaHex = Math.round(clampedOpacity * 255)
    .toString(16)
    .padStart(2, '0');

  const trimmed = (base || '').trim();
  if (trimmed.startsWith('#')) {
    const body = trimmed.slice(1);
    if (body.length === 3) {
      const expanded = body
        .split('')
        .map((ch) => ch + ch)
        .join('');
      return `#${expanded}${alphaHex}`;
    }
    if (body.length === 6) {
      return `#${body}${alphaHex}`;
    }
    if (body.length === 8) {
      return `#${body.slice(0, 6)}${alphaHex}`;
    }
  }
  return `color-mix(in srgb, ${trimmed || c.danger} ${Math.round(clampedOpacity * 100)}%, transparent)`;
}

export function buildWatermarkLines(options: {
  prefix: string;
  assetName?: string;
  username?: string;
  style: WatermarkStyleConfig;
}): string[] {
  const lines: string[] = [options.prefix.trim() || '生产环境 · PRODUCTION'];
  if (options.style.showUserAsset) {
    const asset = options.assetName || 'sample-db';
    const who = options.username || 'guest';
    lines.push(`${asset} · ${who}`);
  }
  if (options.style.showTimestamp) {
    const stamp = new Date().toISOString().slice(0, 16).replace('T', ' ');
    lines.push(stamp);
  }
  return lines;
}
