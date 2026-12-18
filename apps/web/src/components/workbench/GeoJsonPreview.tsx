import React, { useMemo, useState } from 'react';
import { Button, Empty, Space, Tag, Typography } from 'antd';
import { useApp } from '../../contexts/AppContext';

interface GeoJsonPreviewProps {
  rawValue: string;
}

type LonLat = [number, number];

interface ParsedGeoShape {
  kind: 'point' | 'line' | 'polygon';
  rings: LonLat[][];
  point?: LonLat;
  label?: string;
}

function collectShapes(node: unknown, out: ParsedGeoShape[], label?: string): void {
  if (!node || typeof node !== 'object') return;
  const obj = node as Record<string, unknown>;
  const type = String(obj.type || '');
  if (type === 'FeatureCollection' && Array.isArray(obj.features)) {
    for (const f of obj.features) collectShapes(f, out);
    return;
  }
  if (type === 'Feature') {
    const props = (obj.properties as Record<string, unknown>) || {};
    const lbl = String(props.name || props.title || props.id || '');
    collectShapes(obj.geometry, out, lbl);
    return;
  }
  const coords = obj.coordinates;
  if (!Array.isArray(coords)) return;

  const toPair = (v: unknown): LonLat | null => {
    if (!Array.isArray(v) || v.length < 2) return null;
    const x = Number(v[0]);
    const y = Number(v[1]);
    return Number.isFinite(x) && Number.isFinite(y) ? [x, y] : null;
  };

  if (type === 'Point') {
    const p = toPair(coords);
    if (p) out.push({ kind: 'point', rings: [], point: p, label });
  } else if (type === 'MultiPoint') {
    for (const item of coords) {
      const p = toPair(item);
      if (p) out.push({ kind: 'point', rings: [], point: p, label });
    }
  } else if (type === 'LineString') {
    const pts = coords.map(toPair).filter((v): v is LonLat => Boolean(v));
    if (pts.length > 0) out.push({ kind: 'line', rings: [pts], label });
  } else if (type === 'MultiLineString') {
    const rings = coords
      .map((line) => (Array.isArray(line) ? line.map(toPair).filter((v): v is LonLat => Boolean(v)) : []))
      .filter((r) => r.length > 0);
    if (rings.length > 0) out.push({ kind: 'line', rings, label });
  } else if (type === 'Polygon') {
    const rings = coords
      .map((ring) => (Array.isArray(ring) ? ring.map(toPair).filter((v): v is LonLat => Boolean(v)) : []))
      .filter((r) => r.length > 0);
    if (rings.length > 0) out.push({ kind: 'polygon', rings, label });
  } else if (type === 'MultiPolygon') {
    for (const poly of coords) {
      if (!Array.isArray(poly)) continue;
      const rings = poly
        .map((ring) => (Array.isArray(ring) ? ring.map(toPair).filter((v): v is LonLat => Boolean(v)) : []))
        .filter((r) => r.length > 0);
      if (rings.length > 0) out.push({ kind: 'polygon', rings, label });
    }
  }
}

export const GeoJsonPreview: React.FC<GeoJsonPreviewProps> = ({ rawValue }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const [zoom, setZoom] = useState(1);

  const parsed = useMemo(() => {
    try {
      const json = JSON.parse(rawValue);
      const shapes: ParsedGeoShape[] = [];
      collectShapes(json, shapes);
      if (shapes.length === 0) return null;
      let minX = Infinity;
      let maxX = -Infinity;
      let minY = Infinity;
      let maxY = -Infinity;
      const visit = ([x, y]: LonLat) => {
        if (x < minX) minX = x;
        if (x > maxX) maxX = x;
        if (y < minY) minY = y;
        if (y > maxY) maxY = y;
      };
      for (const s of shapes) {
        if (s.point) visit(s.point);
        for (const r of s.rings) for (const pt of r) visit(pt);
      }
      if (!Number.isFinite(minX)) return null;
      return { shapes, minX, maxX, minY, maxY };
    } catch {
      return null;
    }
  }, [rawValue]);

  if (!parsed) {
    return <Empty description="当前内容不是有效的 GeoJSON 几何对象或 FeatureCollection" />;
  }

  const width = 520;
  const height = 340;
  const pad = 28;
  const spanX = Math.max(parsed.maxX - parsed.minX, 0.0001);
  const spanY = Math.max(parsed.maxY - parsed.minY, 0.0001);
  const scale = Math.min((width - pad * 2) / spanX, (height - pad * 2) / spanY) * zoom;
  const cx = (parsed.minX + parsed.maxX) / 2;
  const cy = (parsed.minY + parsed.maxY) / 2;
  const project = ([x, y]: LonLat): [number, number] => [
    width / 2 + (x - cx) * scale,
    height / 2 - (y - cy) * scale
  ];

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
        <Space size={6}>
          <Tag color="blue">要素数: {parsed.shapes.length}</Tag>
          <Tag>
            BBox: [{parsed.minX.toFixed(4)}, {parsed.minY.toFixed(4)}] → [{parsed.maxX.toFixed(4)}, {parsed.maxY.toFixed(4)}]
          </Tag>
        </Space>
        <Space size={4}>
          <Button size="small" onClick={() => setZoom((z) => Math.max(0.5, Number((z * 0.8).toFixed(2))))}>
            缩小
          </Button>
          <Button size="small" onClick={() => setZoom(1)}>
            重置
          </Button>
          <Button size="small" onClick={() => setZoom((z) => Math.min(8, Number((z * 1.25).toFixed(2))))}>
            放大
          </Button>
        </Space>
      </div>

      <div style={{ borderRadius: 6, border: `1px solid ${c.borderSubtle}`, background: c.bgSubtle, overflow: 'hidden' }}>
        <svg viewBox={`0 0 ${width} ${height}`} style={{ width: '100%', height: 340, display: 'block' }}>
          {[0.25, 0.5, 0.75].map((f) => (
            <React.Fragment key={f}>
              <line x1={width * f} y1={0} x2={width * f} y2={height} stroke={c.borderSubtle} strokeDasharray="3 3" />
              <line x1={0} y1={height * f} x2={width} y2={height * f} stroke={c.borderSubtle} strokeDasharray="3 3" />
            </React.Fragment>
          ))}
          {parsed.shapes.map((s, idx) => {
            if (s.kind === 'point' && s.point) {
              const [px, py] = project(s.point);
              return (
                <g key={idx}>
                  <circle cx={px} cy={py} r={5} fill={c.accent} stroke={c.bgSurface} strokeWidth={1.5}>
                    <title>{s.label || `Point (${s.point[0]}, ${s.point[1]})`}</title>
                  </circle>
                  {s.label && (
                    <text x={px + 8} y={py + 4} fill={c.textPrimary} fontSize={11}>
                      {s.label}
                    </text>
                  )}
                </g>
              );
            }
            const dAttr = s.rings
              .map((ring) =>
                ring
                  .map((pt, pi) => {
                    const [px, py] = project(pt);
                    return `${pi === 0 ? 'M' : 'L'}${px.toFixed(1)},${py.toFixed(1)}`;
                  })
                  .join(' ') + (s.kind === 'polygon' ? ' Z' : '')
              )
              .join(' ');
            return (
              <path
                key={idx}
                d={dAttr}
                fill={s.kind === 'polygon' ? c.accentSoft : 'none'}
                stroke={c.accent}
                strokeWidth={2}
              >
                {s.label && <title>{s.label}</title>}
              </path>
            );
          })}
        </svg>
      </div>
      <Typography.Text style={{ fontSize: 11, color: c.textMuted }}>
        离线坐标投影预览 · 悬停几何图形可查看 Feature 属性标识
      </Typography.Text>
    </div>
  );
};
