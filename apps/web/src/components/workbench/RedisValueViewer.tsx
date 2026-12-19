import React, { useEffect, useMemo, useState } from 'react';
import { Alert, Button, Select, Space, Tag, Typography, message } from 'antd';
import { CopyOutlined, DownloadOutlined, FormatPainterOutlined, SaveOutlined, SendOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { CodeMirrorEditor, formatJsonQuick } from '../CodeMirrorEditor';
import { HexViewer } from '../HexViewer';
import { GeoJsonPreview } from './GeoJsonPreview';

export type RedisValueFormat = 'text' | 'json' | 'xml' | 'yaml' | 'markdown' | 'hex' | 'base64' | 'jwt' | 'geojson';

interface RedisValueViewerProps {
  value: string;
  editable?: boolean;
  onChange?: (next: string) => void;
  onSave?: () => void;
  canDirectWrite?: boolean;
  titleHint?: string;
  height?: number | string;
}

const FORMAT_OPTIONS: Array<{ value: RedisValueFormat; label: string }> = [
  { value: 'json', label: 'JSON' },
  { value: 'text', label: '文本' },
  { value: 'xml', label: 'XML' },
  { value: 'yaml', label: 'YAML' },
  { value: 'markdown', label: 'Markdown' },
  { value: 'hex', label: 'Hex' },
  { value: 'base64', label: 'Base64 解码' },
  { value: 'jwt', label: 'JWT 解析' },
  { value: 'geojson', label: 'GeoJSON 地图' }
];

function formatByteSize(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

function decodeBase64UrlToString(input: string): string {
  const clean = input.trim().replace(/-/g, '+').replace(/_/g, '/');
  const padded = clean.padEnd(clean.length + ((4 - (clean.length % 4)) % 4), '=');
  const bin = atob(padded);
  const bytes = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) {
    bytes[i] = bin.charCodeAt(i);
  }
  return new TextDecoder('utf-8', { fatal: false }).decode(bytes);
}

function tryDecodeJwt(raw: string): { header: Record<string, unknown>; payload: Record<string, unknown>; signature: string } | null {
  const parts = raw.trim().split('.');
  if (parts.length !== 3 || parts.some((p) => !/^[A-Za-z0-9\-_]+$/.test(p))) return null;
  try {
    const header = JSON.parse(decodeBase64UrlToString(parts[0])) as unknown;
    const payload = JSON.parse(decodeBase64UrlToString(parts[1])) as unknown;
    if (!header || typeof header !== 'object' || Array.isArray(header)) return null;
    if (!payload || typeof payload !== 'object' || Array.isArray(payload)) return null;
    return {
      header: header as Record<string, unknown>,
      payload: payload as Record<string, unknown>,
      signature: parts[2]
    };
  } catch {
    return null;
  }
}

function tryDecodeBase64(raw: string): { ok: true; text: string; isJson: boolean } | { ok: false; error: string } {
  const compact = raw.replace(/\s+/g, '');
  if (!compact || !/^[A-Za-z0-9+/\-_]+=*$/.test(compact)) {
    return { ok: false, error: '当前内容不是有效的 Base64 编码字符串' };
  }
  try {
    const text = decodeBase64UrlToString(compact);
    try {
      const parsed = JSON.parse(text) as unknown;
      if (parsed && typeof parsed === 'object') {
        return { ok: true, text: JSON.stringify(parsed, null, 2), isJson: true };
      }
    } catch {
      // plain text base64 payload
    }
    return { ok: true, text, isJson: false };
  } catch {
    return { ok: false, error: 'Base64 解码失败，请检查内容是否完整或包含非法字符' };
  }
}

function formatXmlSimple(xml: string): string {
  const trimmed = xml.trim();
  if (!trimmed.startsWith('<')) return xml;
  try {
    const tokens = trimmed.replace(/>\s*</g, '><').split(/(<[^>]+>)/g).filter(Boolean);
    let indent = 0;
    const lines: string[] = [];
    for (const tok of tokens) {
      if (tok.startsWith('</')) {
        indent = Math.max(0, indent - 1);
        lines.push(`${'  '.repeat(indent)}${tok}`);
      } else if (tok.startsWith('<') && !tok.startsWith('<?') && !tok.startsWith('<!') && !tok.endsWith('/>')) {
        lines.push(`${'  '.repeat(indent)}${tok}`);
        indent += 1;
      } else {
        lines.push(`${'  '.repeat(indent)}${tok}`);
      }
    }
    return lines.join('\n');
  } catch {
    return xml;
  }
}

export function detectRedisValueFormat(raw: string): RedisValueFormat {
  const trimmed = raw.trim();
  if (!trimmed) return 'text';
  if (tryDecodeJwt(trimmed)) return 'jwt';
  if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
    try {
      const parsed = JSON.parse(trimmed) as unknown;
      if (parsed && typeof parsed === 'object') {
        const lower = trimmed.slice(0, 300).toLowerCase();
        if (lower.includes('"featurecollection"') || lower.includes('"coordinates"')) {
          return 'geojson';
        }
        return 'json';
      }
    } catch {
      // fallback below
    }
  }
  if (trimmed.startsWith('<') && trimmed.endsWith('>')) return 'xml';
  if (/^#{1,3}\s+/m.test(trimmed)) return 'markdown';
  return 'text';
}

function renderMarkdown(md: string, subtleBg: string, borderColor: string): React.ReactNode {
  const lines = md.split(/\r?\n/);
  const nodes: React.ReactNode[] = [];
  let inCode = false;
  let codeLines: string[] = [];

  lines.forEach((line, idx) => {
    if (line.trim().startsWith('```')) {
      if (inCode) {
        nodes.push(
          <pre
            key={`code-${idx}`}
            className="qs-mono"
            style={{
              padding: 10,
              borderRadius: 6,
              overflowX: 'auto',
              fontSize: 12,
              background: subtleBg,
              border: `1px solid ${borderColor}`
            }}
          >
            {codeLines.join('\n')}
          </pre>
        );
        codeLines = [];
        inCode = false;
      } else {
        inCode = true;
      }
      return;
    }
    if (inCode) {
      codeLines.push(line);
      return;
    }
    if (line.startsWith('### ')) {
      nodes.push(<Typography.Title level={5} key={idx}>{line.slice(4)}</Typography.Title>);
    } else if (line.startsWith('## ')) {
      nodes.push(<Typography.Title level={4} key={idx}>{line.slice(3)}</Typography.Title>);
    } else if (line.startsWith('# ')) {
      nodes.push(<Typography.Title level={3} key={idx}>{line.slice(2)}</Typography.Title>);
    } else if (line.startsWith('- ') || line.startsWith('* ')) {
      nodes.push(<li key={idx} style={{ marginLeft: 18 }}>{line.slice(2)}</li>);
    } else if (!line.trim()) {
      nodes.push(<div key={idx} style={{ height: 6 }} />);
    } else {
      const parts = line.split(/(`[^`]+`)/g);
      nodes.push(
        <Typography.Paragraph key={idx} style={{ marginBottom: 6 }}>
          {parts.map((part, pIdx) =>
            part.startsWith('`') && part.endsWith('`') ? (
              <Typography.Text code key={pIdx}>
                {part.slice(1, -1)}
              </Typography.Text>
            ) : (
              <React.Fragment key={pIdx}>{part}</React.Fragment>
            )
          )}
        </Typography.Paragraph>
      );
    }
  });
  return <div>{nodes}</div>;
}

function formatJwtTimestamp(val: unknown): string | null {
  if (typeof val !== 'number' || !Number.isFinite(val)) return null;
  const d = new Date(val * 1000);
  return Number.isNaN(d.getTime()) ? null : d.toLocaleString();
}

export const RedisValueViewer: React.FC<RedisValueViewerProps> = ({
  value,
  editable = false,
  onChange,
  onSave,
  canDirectWrite = true,
  titleHint,
  height
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [format, setFormat] = useState<RedisValueFormat>(() => detectRedisValueFormat(value));

  useEffect(() => {
    setFormat(detectRedisValueFormat(value));
    // Re-detect format when switching inspected key / payload identity
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [titleHint, editable ? undefined : value]);

  const byteSize = useMemo(() => new Blob([value]).size, [value]);
  const isReadOnlyPreviewMode = editable && format !== 'text' && format !== 'json';

  const jwtParsed = useMemo(() => (format === 'jwt' ? tryDecodeJwt(value) : null), [format, value]);
  const base64Decoded = useMemo(() => (format === 'base64' ? tryDecodeBase64(value) : null), [format, value]);

  const handleCopy = () => {
    void navigator.clipboard?.writeText(value);
    message.success('已复制内容');
  };

  const handleDownload = () => {
    const ext = format === 'json' || format === 'geojson' ? 'json' : format === 'xml' ? 'xml' : format === 'yaml' ? 'yaml' : format === 'markdown' ? 'md' : 'txt';
    const safeName = (titleHint || 'redis_value').replace(/[^A-Za-z0-9_.\-:]/g, '_').slice(0, 64);
    const blob = new Blob([value], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${safeName}.${ext}`;
    a.click();
    URL.revokeObjectURL(url);
  };

  const handleFormatJson = () => {
    if (!onChange) return;
    try {
      onChange(JSON.stringify(JSON.parse(value), null, 2));
      setFormat('json');
    } catch {
      message.info('当前值不是标准 JSON 格式');
    }
  };

  const containerStyle: React.CSSProperties = height
    ? { height, display: 'flex', flexDirection: 'column', gap: 6, minHeight: 0 }
    : { flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', gap: 6 };

  return (
    <div style={containerStyle}>
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 6, flexShrink: 0 }}>
        <Space wrap size={6}>
          <Select<RedisValueFormat>
            size="small"
            style={{ width: 126 }}
            value={format}
            onChange={setFormat}
            options={FORMAT_OPTIONS}
          />
          <Tag style={{ margin: 0 }}>{formatByteSize(byteSize)}</Tag>
          {editable && (
            <Button size="small" icon={<FormatPainterOutlined />} onClick={handleFormatJson}>
              JSON 格式化
            </Button>
          )}
          {editable && onSave && (
            <Button
              size="small"
              type="primary"
              icon={canDirectWrite ? <SaveOutlined /> : <SendOutlined />}
              onClick={onSave}
            >
              {canDirectWrite ? '保存值' : '提交变更工单'}
            </Button>
          )}
        </Space>
        <Space size={6}>
          <Button size="small" icon={<CopyOutlined />} onClick={handleCopy}>
            复制
          </Button>
          <Button size="small" icon={<DownloadOutlined />} onClick={handleDownload}>
            下载
          </Button>
        </Space>
      </div>

      {isReadOnlyPreviewMode && (
        <Typography.Text type="secondary" style={{ fontSize: 12, flexShrink: 0 }}>
          当前为只读预览格式；如需编辑保存，请切换至「JSON」或「文本」视图。
        </Typography.Text>
      )}

      <div
        style={{
          flex: '1 1 0',
          minHeight: 160,
          border: `1px solid ${c.borderSubtle}`,
          borderRadius: 4,
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden',
          background: format === 'markdown' || format === 'jwt' || format === 'base64' ? c.bgSurface : undefined
        }}
      >
        {format === 'json' ? (
          <CodeMirrorEditor
            value={editable ? value : formatJsonQuick(value)}
            language="json"
            readOnly={!editable}
            onChange={editable ? onChange : undefined}
          />
        ) : format === 'text' ? (
          <CodeMirrorEditor
            value={value}
            language="text"
            readOnly={!editable}
            onChange={editable ? onChange : undefined}
          />
        ) : format === 'xml' ? (
          <CodeMirrorEditor value={formatXmlSimple(value)} language="xml" readOnly />
        ) : format === 'yaml' ? (
          <CodeMirrorEditor value={value} language="yaml" readOnly />
        ) : format === 'markdown' ? (
          <div style={{ flex: 1, overflow: 'auto', padding: 12 }}>
            {renderMarkdown(value, c.bgSubtle, c.borderSubtle)}
          </div>
        ) : format === 'hex' ? (
          <div style={{ flex: 1, overflow: 'auto' }}>
            <HexViewer rawValue={value} />
          </div>
        ) : format === 'geojson' ? (
          <div style={{ flex: 1, overflow: 'auto', padding: 8 }}>
            <GeoJsonPreview rawValue={value} />
          </div>
        ) : format === 'base64' ? (
          base64Decoded && base64Decoded.ok ? (
            <CodeMirrorEditor
              value={base64Decoded.text}
              language={base64Decoded.isJson ? 'json' : 'text'}
              readOnly
            />
          ) : (
            <div style={{ padding: 12 }}>
              <Alert type="warning" showIcon message={base64Decoded && !base64Decoded.ok ? base64Decoded.error : '无法解码'} />
            </div>
          )
        ) : jwtParsed ? (
          <div style={{ flex: 1, overflow: 'auto', padding: 12, display: 'flex', flexDirection: 'column', gap: 10 }}>
            <Space wrap size={6}>
              {formatJwtTimestamp(jwtParsed.payload.iat) && <Tag color="blue">签发 iat: {formatJwtTimestamp(jwtParsed.payload.iat)}</Tag>}
              {formatJwtTimestamp(jwtParsed.payload.nbf) && <Tag>生效 nbf: {formatJwtTimestamp(jwtParsed.payload.nbf)}</Tag>}
              {formatJwtTimestamp(jwtParsed.payload.exp) && <Tag color="gold">过期 exp: {formatJwtTimestamp(jwtParsed.payload.exp)}</Tag>}
            </Space>
            <div>
              <Typography.Text strong style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>Header</Typography.Text>
              <div style={{ height: 110, border: `1px solid ${c.borderSubtle}`, borderRadius: 4, overflow: 'hidden' }}>
                <CodeMirrorEditor value={JSON.stringify(jwtParsed.header, null, 2)} language="json" readOnly />
              </div>
            </div>
            <div>
              <Typography.Text strong style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>Payload</Typography.Text>
              <div style={{ height: 220, border: `1px solid ${c.borderSubtle}`, borderRadius: 4, overflow: 'hidden' }}>
                <CodeMirrorEditor value={JSON.stringify(jwtParsed.payload, null, 2)} language="json" readOnly />
              </div>
            </div>
            <div>
              <Typography.Text strong style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>Signature</Typography.Text>
              <Typography.Text className="qs-mono" type="secondary" copyable style={{ fontSize: 11.5, wordBreak: 'break-all' }}>
                {jwtParsed.signature}
              </Typography.Text>
            </div>
          </div>
        ) : (
          <div style={{ padding: 12 }}>
            <Alert type="warning" showIcon message="当前内容不是有效的三段式 JWT Token" />
          </div>
        )}
      </div>
    </div>
  );
};
