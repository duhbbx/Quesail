import React, { useMemo, useState } from 'react';
import { Input, Space, Typography } from 'antd';
import { SearchOutlined } from '@ant-design/icons';

interface HexViewerProps {
  rawValue: string;
}

const MAX_BYTES = 65536;

function parseToBytes(input: string): Uint8Array {
  const trimmed = input.trim();
  if (/^0x[0-9a-fA-F]+$/.test(trimmed)) {
    const hex = trimmed.slice(2);
    const len = Math.min(Math.floor(hex.length / 2), MAX_BYTES);
    const out = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
      out[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
    }
    return out;
  }
  const encoded = new TextEncoder().encode(input);
  return encoded.slice(0, MAX_BYTES);
}

export const HexViewer: React.FC<HexViewerProps> = ({ rawValue }) => {
  const [searchHex, setSearchHex] = useState('');
  const bytes = useMemo(() => parseToBytes(rawValue), [rawValue]);

  const rows = useMemo(() => {
    const result: Array<{ offset: string; hexCols: string[]; ascii: string; rowIndex: number }> = [];
    for (let i = 0; i < bytes.length; i += 16) {
      const slice = bytes.slice(i, i + 16);
      const hexCols = Array.from(slice, (b) => b.toString(16).padStart(2, '0'));
      const ascii = Array.from(slice, (b) => (b >= 32 && b <= 126 ? String.fromCharCode(b) : '.')).join('');
      result.push({
        offset: i.toString(16).padStart(8, '0'),
        hexCols,
        ascii,
        rowIndex: i
      });
    }
    return result;
  }, [bytes]);

  const needle = searchHex.trim().toLowerCase();

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={8}>
      <Space style={{ width: '100%', justifyContent: 'space-between' }}>
        <Input
          size="small"
          prefix={<SearchOutlined />}
          placeholder="搜索十六进制或 ASCII (如 51 55 或 QUESAIL)"
          value={searchHex}
          onChange={(e) => setSearchHex(e.target.value)}
          style={{ width: 320 }}
          allowClear
        />
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          {bytes.length} bytes (bounded ≤ 64 KB)
        </Typography.Text>
      </Space>

      <div
        className="qs-mono"
        style={{
          border: '1px solid var(--qs-border)',
          borderRadius: 6,
          background: 'var(--qs-ed-background)',
          color: 'var(--qs-ed-foreground)',
          padding: 10,
          maxHeight: 420,
          overflow: 'auto',
          fontSize: 12,
          lineHeight: 1.65
        }}
      >
        <div
          style={{
            display: 'grid',
            gridTemplateColumns: '84px 1fr 160px',
            gap: 12,
            borderBottom: '1px solid var(--qs-borderSubtle)',
            paddingBottom: 4,
            marginBottom: 4,
            color: 'var(--qs-textMuted)',
            fontWeight: 600
          }}
        >
          <span>Offset</span>
          <span>00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F</span>
          <span>ASCII</span>
        </div>
        {rows.length === 0 ? (
          <Typography.Text type="secondary">Empty payload</Typography.Text>
        ) : (
          rows.map((r) => {
            const leftHex = r.hexCols.slice(0, 8).join(' ');
            const rightHex = r.hexCols.slice(8, 16).join(' ');
            const rowStr = `${leftHex} ${rightHex} ${r.ascii}`.toLowerCase();
            const matched = needle.length > 0 && rowStr.includes(needle);
            return (
              <div
                key={r.rowIndex}
                style={{
                  display: 'grid',
                  gridTemplateColumns: '84px 1fr 160px',
                  gap: 12,
                  background: matched ? 'var(--qs-ed-diffHighlightBg)' : 'transparent',
                  padding: '0 2px',
                  borderRadius: 3
                }}
              >
                <span style={{ color: 'var(--qs-ed-gutterText)' }}>{r.offset}</span>
                <span>
                  {leftHex.padEnd(23, ' ')}  {rightHex}
                </span>
                <span style={{ color: 'var(--qs-ed-stringLiteral)' }}>{r.ascii}</span>
              </div>
            );
          })
        )}
      </div>
    </Space>
  );
};
