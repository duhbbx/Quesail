import React, { useMemo } from 'react';
import { Button, message } from 'antd';
import { CopyOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';

function renderInline(text: string, codeBg: string, codeBorder: string): React.ReactNode[] {
  const parts: React.ReactNode[] = [];
  const tokenRe = /(\*\*[^*]+\*\*|`[^`]+`)/g;
  let lastIdx = 0;
  let m: RegExpExecArray | null;
  let key = 0;
  while ((m = tokenRe.exec(text)) !== null) {
    if (m.index > lastIdx) {
      parts.push(text.slice(lastIdx, m.index));
    }
    const tok = m[0];
    if (tok.startsWith('**') && tok.endsWith('**')) {
      parts.push(<strong key={key++}>{tok.slice(2, -2)}</strong>);
    } else if (tok.startsWith('`') && tok.endsWith('`')) {
      parts.push(
        <code
          key={key++}
          className="qs-mono"
          style={{
            padding: '1px 4px',
            borderRadius: 3,
            fontSize: 11.5,
            background: codeBg,
            border: `1px solid ${codeBorder}`
          }}
        >
          {tok.slice(1, -1)}
        </code>
      );
    }
    lastIdx = m.index + tok.length;
  }
  if (lastIdx < text.length) parts.push(text.slice(lastIdx));
  return parts;
}

export const AiMessageRenderer: React.FC<{ text: string }> = ({ text }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const blocks = useMemo(() => {
    const out: Array<{ kind: 'text' | 'code'; lang?: string; content: string }> = [];
    const fenceRe = /```([a-zA-Z0-9_-]*)\n?([\s\S]*?)```/g;
    let lastIdx = 0;
    let m: RegExpExecArray | null;
    while ((m = fenceRe.exec(text)) !== null) {
      if (m.index > lastIdx) {
        out.push({ kind: 'text', content: text.slice(lastIdx, m.index) });
      }
      out.push({ kind: 'code', lang: m[1] || 'text', content: m[2].replace(/\n$/, '') });
      lastIdx = m.index + m[0].length;
    }
    if (lastIdx < text.length) {
      out.push({ kind: 'text', content: text.slice(lastIdx) });
    }
    return out;
  }, [text]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 6, fontSize: 12.5, lineHeight: 1.6, color: c.textPrimary }}>
      {blocks.map((blk, bi) => {
        if (blk.kind === 'code') {
          return (
            <div
              key={bi}
              style={{
                borderRadius: 5,
                overflow: 'hidden',
                border: `1px solid ${c.borderSubtle}`,
                background: c.bgSurface
              }}
            >
              <div
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  padding: '2px 8px',
                  fontSize: 11,
                  color: c.textMuted,
                  background: c.bgPanelHeader,
                  borderBottom: `1px solid ${c.borderSubtle}`
                }}
              >
                <span>{(blk.lang || 'code').toUpperCase()}</span>
                <Button
                  size="small"
                  type="text"
                  icon={<CopyOutlined />}
                  onClick={() => {
                    navigator.clipboard?.writeText(blk.content).then(
                      () => message.success('已复制代码'),
                      () => message.warning('复制失败')
                    );
                  }}
                >
                  复制
                </Button>
              </div>
              <pre className="qs-mono" style={{ margin: 0, padding: '6px 8px', fontSize: 11.5, overflowX: 'auto' }}>
                {blk.content}
              </pre>
            </div>
          );
        }
        return (
          <div key={bi} style={{ display: 'flex', flexDirection: 'column', gap: 2 }}>
            {blk.content.split('\n').map((line, li) => {
              const trimmed = line.trim();
              if (!trimmed) return <div key={li} style={{ height: 4 }} />;
              if (trimmed.startsWith('### ')) {
                return <div key={li} style={{ fontWeight: 600, fontSize: 13 }}>{renderInline(trimmed.slice(4), c.bgSurface, c.borderSubtle)}</div>;
              }
              if (trimmed.startsWith('## ')) {
                return <div key={li} style={{ fontWeight: 700, fontSize: 13.5 }}>{renderInline(trimmed.slice(3), c.bgSurface, c.borderSubtle)}</div>;
              }
              if (trimmed.startsWith('# ')) {
                return <div key={li} style={{ fontWeight: 700, fontSize: 14 }}>{renderInline(trimmed.slice(2), c.bgSurface, c.borderSubtle)}</div>;
              }
              if (/^[-*]\s+/.test(trimmed)) {
                return (
                  <div key={li} style={{ paddingLeft: 12 }}>
                    • {renderInline(trimmed.replace(/^[-*]\s+/, ''), c.bgSurface, c.borderSubtle)}
                  </div>
                );
              }
              return <div key={li}>{renderInline(line, c.bgSurface, c.borderSubtle)}</div>;
            })}
          </div>
        );
      })}
    </div>
  );
};

interface DiffLine {
  kind: 'same' | 'add' | 'del';
  text: string;
}

function computeLineDiff(before: string, after: string): DiffLine[] {
  const a = before.replace(/\r\n/g, '\n').split('\n');
  const b = after.replace(/\r\n/g, '\n').split('\n');
  // Cap matrix size for huge SQL scripts to keep UI instantaneous.
  if (a.length * b.length > 40000) {
    return [...a.map((text) => ({ kind: 'del' as const, text })), ...b.map((text) => ({ kind: 'add' as const, text }))];
  }
  const m = a.length;
  const n = b.length;
  const dp: number[][] = Array.from({ length: m + 1 }, () => new Array<number>(n + 1).fill(0));
  for (let i = m - 1; i >= 0; i--) {
    for (let j = n - 1; j >= 0; j--) {
      dp[i][j] = a[i] === b[j] ? dp[i + 1][j + 1] + 1 : Math.max(dp[i + 1][j], dp[i][j + 1]);
    }
  }
  const out: DiffLine[] = [];
  let i = 0;
  let j = 0;
  while (i < m && j < n) {
    if (a[i] === b[j]) {
      out.push({ kind: 'same', text: a[i++] });
      j++;
    } else if (dp[i + 1][j] >= dp[i][j + 1]) {
      out.push({ kind: 'del', text: a[i++] });
    } else {
      out.push({ kind: 'add', text: b[j++] });
    }
  }
  while (i < m) out.push({ kind: 'del', text: a[i++] });
  while (j < n) out.push({ kind: 'add', text: b[j++] });
  return out;
}

export const SqlDiffPreview: React.FC<{ originalSql: string; suggestedSql: string }> = ({ originalSql, suggestedSql }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const diffLines = useMemo(() => computeLineDiff(originalSql, suggestedSql), [originalSql, suggestedSql]);

  return (
    <div
      style={{
        marginTop: 6,
        borderRadius: 5,
        overflow: 'auto',
        maxHeight: 200,
        border: `1px solid ${c.borderSubtle}`,
        background: c.bgSurface
      }}
    >
      <div
        style={{
          padding: '3px 8px',
          fontSize: 11,
          color: c.textMuted,
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`
        }}
      >
        当前编辑器 SQL (-) vs AI 建议 SQL (+)
      </div>
      <div className="qs-mono" style={{ fontSize: 11.5, lineHeight: 1.55 }}>
        {diffLines.map((ln, idx) => {
          const bg = ln.kind === 'add' ? c.badgeDevBg : ln.kind === 'del' ? c.badgeProdBg : 'transparent';
          const fg = ln.kind === 'add' ? c.badgeDevFg : ln.kind === 'del' ? c.badgeProdFg : c.textPrimary;
          const prefix = ln.kind === 'add' ? '+' : ln.kind === 'del' ? '-' : ' ';
          return (
            <div key={idx} style={{ padding: '0 8px', whiteSpace: 'pre', background: bg, color: fg }}>
              {prefix} {ln.text}
            </div>
          );
        })}
      </div>
    </div>
  );
};
