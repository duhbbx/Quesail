import { measureTextPx } from './tableColumnSizing';

interface TableState {
  manualWidths: Map<string, number>;
  lastSig: string;
}

const MIN_COL_PX = 48;
const MAX_COL_PX = 960;
const AUTO_MAX_PX = 420;
const AUTO_MIN_PX = 56;
const MAX_SAMPLE_ROWS = 50;

function getFontFromEl(el: Element | null, fallbackWeight = '400'): string {
  if (!el) return `${fallbackWeight} 13px -apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC", sans-serif`;
  const cs = window.getComputedStyle(el);
  const weight = cs.fontWeight || fallbackWeight;
  const size = cs.fontSize || '13px';
  const family = cs.fontFamily || '-apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC", sans-serif';
  return `${weight} ${size} ${family}`;
}

function getHeaderTables(wrapper: HTMLElement): {
  headerTable: HTMLTableElement | null;
  bodyTable: HTMLTableElement | null;
  scrollHost: HTMLElement | null;
} {
  const splitHeader = wrapper.querySelector(':scope > .ant-spin-nested-loading .ant-table-header > table') as HTMLTableElement | null;
  const splitBody = wrapper.querySelector(':scope > .ant-spin-nested-loading .ant-table-body > table') as HTMLTableElement | null;
  if (splitHeader && splitBody) {
    return {
      headerTable: splitHeader,
      bodyTable: splitBody,
      scrollHost: splitBody.parentElement
    };
  }
  const stdTable = wrapper.querySelector(':scope > .ant-spin-nested-loading .ant-table-content > table') as HTMLTableElement | null;
  if (stdTable) {
    return {
      headerTable: stdTable,
      bodyTable: stdTable,
      scrollHost: stdTable.parentElement
    };
  }
  return { headerTable: null, bodyTable: null, scrollHost: null };
}

function ensureColgroup(table: HTMLTableElement, count: number): HTMLTableColElement[] {
  let colgroup = table.querySelector(':scope > colgroup');
  if (!colgroup) {
    colgroup = document.createElement('colgroup');
    table.insertBefore(colgroup, table.firstChild);
  }
  const cols = Array.from(colgroup.children).filter((el): el is HTMLTableColElement => el.tagName === 'COL');
  while (cols.length < count) {
    const col = document.createElement('col');
    colgroup.appendChild(col);
    cols.push(col);
  }
  while (cols.length > count) {
    const removed = cols.pop();
    removed?.remove();
  }
  return cols;
}

function applyColWidths(
  headerTable: HTMLTableElement,
  bodyTable: HTMLTableElement,
  widths: number[],
  containerWidth: number
): void {
  const headerCols = ensureColgroup(headerTable, widths.length);
  const bodyCols = bodyTable !== headerTable ? ensureColgroup(bodyTable, widths.length) : null;
  let total = 0;
  for (let i = 0; i < widths.length; i += 1) {
    const w = Math.max(MIN_COL_PX, Math.round(widths[i]));
    total += w;
    headerCols[i].style.width = `${w}px`;
    headerCols[i].style.minWidth = `${w}px`;
    if (bodyCols && bodyCols[i]) {
      bodyCols[i].style.width = `${w}px`;
      bodyCols[i].style.minWidth = `${w}px`;
    }
  }
  const widthCss = total > containerWidth ? `${total}px` : '100%';
  headerTable.style.width = widthCss;
  if (bodyTable !== headerTable) {
    bodyTable.style.width = widthCss;
  }
}

function isSpecialTh(th: HTMLTableCellElement): boolean {
  return (
    th.classList.contains('ant-table-selection-column') ||
    th.classList.contains('ant-table-row-expand-icon-cell') ||
    th.classList.contains('ant-table-cell-scrollbar')
  );
}

function isStickyTh(th: HTMLTableCellElement): boolean {
  return th.classList.contains('ant-table-cell-fix-left') || th.classList.contains('ant-table-cell-fix-right');
}

function measureColumnAutoWidth(
  th: HTMLTableCellElement,
  colIndex: number,
  dataRows: HTMLTableRowElement[],
  headerFont: string,
  cellFont: string
): number {
  const headerText = (th.textContent || '').trim().slice(0, 80);
  const hasSorter = Boolean(th.querySelector('.ant-table-column-sorters, .ant-table-column-sorter'));
  const hasFilter = Boolean(th.querySelector('.ant-table-filter-trigger'));
  const headerW = measureTextPx(headerText, headerFont) + 28 + (hasSorter ? 20 : 0) + (hasFilter ? 18 : 0);

  let maxCellW = 0;
  const sampleCount = Math.min(dataRows.length, MAX_SAMPLE_ROWS);
  for (let r = 0; r < sampleCount; r += 1) {
    const cell = dataRows[r].children[colIndex] as HTMLElement | undefined;
    if (!cell) continue;
    const raw = (cell.textContent || '').trim();
    const firstLine = (raw.split(/\r?\n/, 1)[0] || '').slice(0, 120);
    const btnCount = cell.querySelectorAll('.ant-btn, button').length;
    const tagCount = cell.querySelectorAll('.ant-tag').length;
    const iconCount = cell.querySelectorAll('.anticon').length;
    const controlsExtra = btnCount * 22 + tagCount * 16 + Math.min(iconCount, 4) * 14;
    const w = measureTextPx(firstLine, cellFont) + 24 + controlsExtra;
    if (w > maxCellW) maxCellW = w;
  }

  const floor = Math.max(AUTO_MIN_PX, Math.ceil(headerW));
  return Math.round(Math.min(AUTO_MAX_PX, Math.max(floor, maxCellW)));
}

export function installGlobalTableEnhancer(): () => void {
  if (typeof window === 'undefined' || typeof document === 'undefined') {
    return () => {};
  }

  const stateMap = new WeakMap<HTMLElement, TableState>();
  const pendingWrappers = new Set<HTMLElement>();
  const observedWrappers = new WeakSet<HTMLElement>();
  let rafId = 0;
  let isApplying = false;

  const getState = (wrapper: HTMLElement): TableState => {
    let st = stateMap.get(wrapper);
    if (!st) {
      st = { manualWidths: new Map(), lastSig: '' };
      stateMap.set(wrapper, st);
    }
    return st;
  };

  const attachResizerHandle = (
    wrapper: HTMLElement,
    th: HTMLTableCellElement,
    colIndex: number,
    colKey: string
  ) => {
    if (th.querySelector(':scope > [data-qs-resizer="1"]')) return;
    const handle = document.createElement('span');
    handle.className = 'qs-col-resize-handle';
    handle.dataset.qsResizer = '1';
    handle.title = '拖拽调整列宽，双击自适应';

    handle.addEventListener('click', (e) => {
      e.stopPropagation();
      e.preventDefault();
    });

    handle.addEventListener('mousedown', (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      e.stopPropagation();
      const { headerTable, bodyTable, scrollHost } = getHeaderTables(wrapper);
      if (!headerTable || !bodyTable) return;
      const theadRow = headerTable.querySelector(':scope > thead > tr');
      if (!theadRow) return;
      const ths = Array.from(theadRow.children).filter((el): el is HTMLTableCellElement => el.tagName === 'TH');
      const currentWidths = ths.map((cell) => Math.max(MIN_COL_PX, Math.round(cell.getBoundingClientRect().width || 80)));
      const startX = e.clientX;
      const startW = currentWidths[colIndex];
      const state = getState(wrapper);
      const containerW = Math.max(0, Math.round(scrollHost?.clientWidth || wrapper.clientWidth));
      document.body.classList.add('qs-col-resizing');

      const suppressClick = (ev: MouseEvent) => {
        ev.stopPropagation();
        ev.preventDefault();
      };

      const onMove = (ev: MouseEvent) => {
        const nextW = Math.min(MAX_COL_PX, Math.max(MIN_COL_PX, Math.round(startW + ev.clientX - startX)));
        currentWidths[colIndex] = nextW;
        state.manualWidths.set(colKey, nextW);
        isApplying = true;
        try {
          applyColWidths(headerTable, bodyTable, currentWidths, containerW);
        } finally {
          isApplying = false;
        }
      };

      const onUp = () => {
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
        document.body.classList.remove('qs-col-resizing');
        window.addEventListener('click', suppressClick, true);
        requestAnimationFrame(() => window.removeEventListener('click', suppressClick, true));
      };

      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    });

    handle.addEventListener('dblclick', (e) => {
      e.preventDefault();
      e.stopPropagation();
      const { headerTable, bodyTable, scrollHost } = getHeaderTables(wrapper);
      if (!headerTable || !bodyTable) return;
      const theadRow = headerTable.querySelector(':scope > thead > tr');
      if (!theadRow) return;
      const ths = Array.from(theadRow.children).filter((el): el is HTMLTableCellElement => el.tagName === 'TH');
      const dataRows = Array.from(bodyTable.querySelectorAll(':scope > tbody > tr')).filter(
        (tr): tr is HTMLTableRowElement =>
          !tr.classList.contains('ant-table-placeholder') && !tr.classList.contains('ant-table-measure-row')
      );
      const state = getState(wrapper);
      state.manualWidths.delete(colKey);
      const headerFont = getFontFromEl(th, '600');
      const cellFont = getFontFromEl(dataRows[0]?.children[colIndex] || bodyTable, '400');
      const currentWidths = ths.map((cell) => Math.max(MIN_COL_PX, Math.round(cell.getBoundingClientRect().width || 80)));
      currentWidths[colIndex] = measureColumnAutoWidth(th, colIndex, dataRows, headerFont, cellFont);
      const containerW = Math.max(0, Math.round(scrollHost?.clientWidth || wrapper.clientWidth));
      isApplying = true;
      try {
        applyColWidths(headerTable, bodyTable, currentWidths, containerW);
      } finally {
        isApplying = false;
      }
    });

    th.appendChild(handle);
  };

  const enhanceWrapper = (wrapper: HTMLElement) => {
    if (wrapper.dataset.qsNoAutoresize === '1') return;
    if (wrapper.offsetParent === null) return;
    const { headerTable, bodyTable, scrollHost } = getHeaderTables(wrapper);
    if (!headerTable || !bodyTable) return;
    const containerW = Math.round(scrollHost?.clientWidth || wrapper.clientWidth);
    if (containerW < 60) return;

    const theadRows = headerTable.querySelectorAll(':scope > thead > tr');
    if (theadRows.length !== 1) return;
    const ths = Array.from(theadRows[0].children).filter((el): el is HTMLTableCellElement => el.tagName === 'TH');
    if (ths.length === 0 || ths.some((th) => th.colSpan > 1)) return;

    const dataRows = Array.from(bodyTable.querySelectorAll(':scope > tbody > tr')).filter(
      (tr): tr is HTMLTableRowElement =>
        !tr.classList.contains('ant-table-placeholder') && !tr.classList.contains('ant-table-measure-row')
    );

    const headerSig = ths.map((th) => (th.textContent || '').trim().slice(0, 24)).join(',');
    const rowSig = dataRows
      .slice(0, 12)
      .map((r) => (r.textContent || '').length)
      .join(',');
    const sig = `${ths.length}|${headerSig}|${dataRows.length}|${rowSig}|${Math.round(containerW / 12)}`;
    const state = getState(wrapper);

    const colKeys = ths.map((th, i) => `${i}:${(th.textContent || '').trim().slice(0, 32)}`);
    ths.forEach((th, i) => {
      if (!isSpecialTh(th)) {
        attachResizerHandle(wrapper, th, i, colKeys[i]);
      }
    });

    if (state.lastSig === sig) return;
    state.lastSig = sig;

    const headerFont = getFontFromEl(ths[0], '600');
    const cellFont = getFontFromEl(dataRows[0]?.children[0] || bodyTable, '400');
    const widths: number[] = [];
    const flexibleIndices: number[] = [];

    for (let i = 0; i < ths.length; i += 1) {
      const th = ths[i];
      if (isSpecialTh(th)) {
        widths.push(Math.max(32, Math.round(th.getBoundingClientRect().width || 40)));
        continue;
      }
      const manual = state.manualWidths.get(colKeys[i]);
      if (manual !== undefined) {
        widths.push(manual);
        continue;
      }
      const autoW = measureColumnAutoWidth(th, i, dataRows, headerFont, cellFont);
      if (isStickyTh(th)) {
        widths.push(Math.max(autoW, Math.round(th.getBoundingClientRect().width || autoW)));
      } else {
        widths.push(autoW);
        flexibleIndices.push(i);
      }
    }

    const sumWidths = widths.reduce((acc, v) => acc + v, 0);
    if (sumWidths < containerW && flexibleIndices.length > 0) {
      const extra = containerW - sumWidths;
      const flexSum = flexibleIndices.reduce((acc, idx) => acc + widths[idx], 0) || flexibleIndices.length;
      let distributed = 0;
      flexibleIndices.forEach((idx, pos) => {
        const share = pos === flexibleIndices.length - 1 ? extra - distributed : Math.floor((extra * widths[idx]) / flexSum);
        widths[idx] += share;
        distributed += share;
      });
    }

    wrapper.classList.add('qs-table-enhanced');
    applyColWidths(headerTable, bodyTable, widths, containerW);
  };

  const flushQueue = () => {
    rafId = 0;
    if (isApplying) return;
    isApplying = true;
    try {
      pendingWrappers.forEach((w) => {
        if (w.isConnected) enhanceWrapper(w);
      });
      pendingWrappers.clear();
    } finally {
      isApplying = false;
    }
  };

  const scheduleWrapper = (wrapper: HTMLElement) => {
    if (!observedWrappers.has(wrapper)) {
      observedWrappers.add(wrapper);
      resizeObserver.observe(wrapper);
    }
    pendingWrappers.add(wrapper);
    if (!rafId) rafId = requestAnimationFrame(flushQueue);
  };

  const scanNode = (node: Node) => {
    if (!(node instanceof HTMLElement)) return;
    if (node.classList.contains('ant-table-wrapper')) {
      scheduleWrapper(node);
    }
    node.querySelectorAll('.ant-table-wrapper').forEach((el) => scheduleWrapper(el as HTMLElement));
    const ancestor = node.closest('.ant-table-wrapper') as HTMLElement | null;
    if (ancestor) scheduleWrapper(ancestor);
  };

  const resizeObserver = new ResizeObserver((entries) => {
    if (isApplying) return;
    for (const entry of entries) {
      if (entry.target instanceof HTMLElement) {
        pendingWrappers.add(entry.target);
      }
    }
    if (pendingWrappers.size > 0 && !rafId) {
      rafId = requestAnimationFrame(flushQueue);
    }
  });

  const mutationObserver = new MutationObserver((records) => {
    if (isApplying) return;
    for (const rec of records) {
      if (rec.type === 'childList') {
        const targetEl = rec.target instanceof HTMLElement ? rec.target : rec.target.parentElement;
        if (targetEl?.closest('[data-qs-resizer="1"]')) continue;
        const owner = targetEl?.closest('.ant-table-wrapper') as HTMLElement | null;
        if (owner) scheduleWrapper(owner);
        rec.addedNodes.forEach(scanNode);
      }
    }
  });

  document.querySelectorAll('.ant-table-wrapper').forEach((el) => scheduleWrapper(el as HTMLElement));
  mutationObserver.observe(document.body, { childList: true, subtree: true });

  return () => {
    if (rafId) cancelAnimationFrame(rafId);
    mutationObserver.disconnect();
    resizeObserver.disconnect();
    document.body.classList.remove('qs-col-resizing');
  };
}
