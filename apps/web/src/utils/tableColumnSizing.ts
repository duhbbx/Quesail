let measureCanvas: HTMLCanvasElement | null = null;
let measureCtx: CanvasRenderingContext2D | null | undefined;

const DEFAULT_FONT =
  '13px -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, "PingFang SC", "Microsoft YaHei", sans-serif';

function fallbackTextWidth(text: string): number {
  let width = 0;
  for (let i = 0; i < text.length; i += 1) {
    const code = text.charCodeAt(i);
    // Treat CJK and full-width characters wider than ASCII glyphs.
    width += code > 0xff ? 13 : 7.5;
  }
  return width;
}

export function measureTextPx(text: string, font: string = DEFAULT_FONT): number {
  if (!text) return 0;
  if (typeof document === 'undefined') return fallbackTextWidth(text);
  if (measureCtx === undefined) {
    try {
      measureCanvas = document.createElement('canvas');
      measureCtx = measureCanvas.getContext('2d');
    } catch {
      measureCtx = null;
    }
  }
  if (!measureCtx) return fallbackTextWidth(text);
  measureCtx.font = font;
  return measureCtx.measureText(text).width;
}

export interface AutoColumnWidthOptions {
  headerExtraPx?: number;
  cellExtraPx?: number;
  minPx?: number;
  maxPx?: number;
  headerFont?: string;
  cellFont?: string;
  maxSamples?: number;
}

export function computeAutoColumnWidth(
  headerText: string,
  sampleValues: Array<string | number | boolean | null | undefined>,
  opts: AutoColumnWidthOptions = {}
): number {
  const {
    headerExtraPx = 32,
    cellExtraPx = 26,
    minPx = 64,
    maxPx = 420,
    headerFont = DEFAULT_FONT,
    cellFont = DEFAULT_FONT,
    maxSamples = 80
  } = opts;

  const cleanHeader = headerText.trim().slice(0, 80);
  const headerW = measureTextPx(cleanHeader, headerFont) + headerExtraPx;

  let maxCellW = 0;
  const count = Math.min(sampleValues.length, maxSamples);
  for (let i = 0; i < count; i += 1) {
    const raw = sampleValues[i];
    const str = raw === null || raw === undefined ? 'NULL' : String(raw);
    const firstLine = str.split(/\r?\n/, 1)[0] || '';
    const sample = firstLine.slice(0, 120);
    if (!sample) continue;
    const w = measureTextPx(sample, cellFont) + cellExtraPx;
    if (w > maxCellW) maxCellW = w;
  }

  return Math.round(Math.min(maxPx, Math.max(minPx, Math.max(headerW, maxCellW))));
}
