import React, { useCallback, useEffect, useRef, useState } from 'react';

interface SplitPaneProps {
  direction: 'horizontal' | 'vertical';
  storageKey?: string;
  defaultRatio?: number;
  minFirstPx?: number;
  minSecondPx?: number;
  first: React.ReactNode;
  second: React.ReactNode;
  style?: React.CSSProperties;
}

function readPersistedRatio(storageKey: string | undefined, fallback: number): number {
  if (!storageKey) return fallback;
  try {
    const raw = localStorage.getItem(storageKey);
    if (!raw) return fallback;
    const parsed = Number(raw);
    if (Number.isFinite(parsed) && parsed > 0.08 && parsed < 0.92) {
      return parsed;
    }
  } catch {
    // ignore storage errors
  }
  return fallback;
}

/**
 * Draggable horizontal or vertical split pane with localStorage ratio persistence.
 */
export const SplitPane: React.FC<SplitPaneProps> = ({
  direction,
  storageKey,
  defaultRatio = 0.25,
  minFirstPx = 180,
  minSecondPx = 180,
  first,
  second,
  style
}) => {
  const containerRef = useRef<HTMLDivElement>(null);
  const [ratio, setRatio] = useState<number>(() => readPersistedRatio(storageKey, defaultRatio));
  const [dragging, setDragging] = useState(false);

  useEffect(() => {
    setRatio(readPersistedRatio(storageKey, defaultRatio));
  }, [storageKey, defaultRatio]);

  const persistRatio = useCallback(
    (next: number) => {
      if (!storageKey) return;
      try {
        localStorage.setItem(storageKey, next.toFixed(4));
      } catch {
        // ignore
      }
    },
    [storageKey]
  );

  useEffect(() => {
    if (!dragging) return;

    const handleMove = (ev: MouseEvent) => {
      const el = containerRef.current;
      if (!el) return;
      const rect = el.getBoundingClientRect();
      const total = direction === 'horizontal' ? rect.width : rect.height;
      if (total <= 0) return;

      const offset = direction === 'horizontal' ? ev.clientX - rect.left : ev.clientY - rect.top;
      const minRatio = Math.min(0.45, minFirstPx / total);
      const maxRatio = Math.max(0.55, 1 - minSecondPx / total);
      const clamped = Math.max(minRatio, Math.min(maxRatio, offset / total));
      setRatio(clamped);
      persistRatio(clamped);
    };

    const handleUp = () => {
      setDragging(false);
    };

    document.body.style.userSelect = 'none';
    document.body.style.cursor = direction === 'horizontal' ? 'col-resize' : 'row-resize';
    window.addEventListener('mousemove', handleMove);
    window.addEventListener('mouseup', handleUp);

    return () => {
      document.body.style.userSelect = '';
      document.body.style.cursor = '';
      window.removeEventListener('mousemove', handleMove);
      window.removeEventListener('mouseup', handleUp);
    };
  }, [dragging, direction, minFirstPx, minSecondPx, persistRatio]);

  const isHorizontal = direction === 'horizontal';
  const pct = `${(ratio * 100).toFixed(2)}%`;

  return (
    <div
      ref={containerRef}
      style={{
        display: 'flex',
        flexDirection: isHorizontal ? 'row' : 'column',
        flex: 1,
        minWidth: 0,
        minHeight: 0,
        width: '100%',
        height: '100%',
        overflow: 'hidden',
        ...style
      }}
    >
      <div
        style={{
          flexBasis: pct,
          flexGrow: 0,
          flexShrink: 0,
          width: isHorizontal ? pct : '100%',
          maxWidth: isHorizontal ? pct : '100%',
          height: isHorizontal ? '100%' : pct,
          maxHeight: isHorizontal ? '100%' : pct,
          minWidth: isHorizontal ? minFirstPx : 0,
          minHeight: isHorizontal ? 0 : minFirstPx,
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden'
        }}
      >
        {first}
      </div>

      <div
        role="separator"
        aria-orientation={isHorizontal ? 'vertical' : 'horizontal'}
        data-dragging={dragging ? 'true' : 'false'}
        className="qs-split-resizer"
        onMouseDown={(e) => {
          e.preventDefault();
          setDragging(true);
        }}
        onDoubleClick={() => {
          setRatio(defaultRatio);
          persistRatio(defaultRatio);
        }}
        title="拖动调整面板比例，双击恢复默认"
        style={
          isHorizontal
            ? { width: 5, cursor: 'col-resize', margin: '0 -2px', position: 'relative' }
            : { height: 5, cursor: 'row-resize', margin: '-2px 0', position: 'relative' }
        }
      />

      <div
        style={{
          flex: '1 1 0',
          width: isHorizontal ? 0 : '100%',
          height: isHorizontal ? '100%' : 0,
          minWidth: isHorizontal ? minSecondPx : 0,
          minHeight: isHorizontal ? 0 : minSecondPx,
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden'
        }}
      >
        {second}
      </div>
    </div>
  );
};
