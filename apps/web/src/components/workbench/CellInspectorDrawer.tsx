import React, { useEffect, useState } from 'react';
import { Button, Drawer, Space, Tabs, Tag, Typography, message } from 'antd';
import { DownloadOutlined, FileSearchOutlined, SyncOutlined } from '@ant-design/icons';
import { enterpriseNextApi } from '../../api/enterpriseNextClient';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import { CodeMirrorEditor, formatJsonQuick } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { HexViewer } from '../HexViewer';
import { GeoJsonPreview } from './GeoJsonPreview';
import { decodeCellSmart } from '../../utils/cellSmartDecoders';
import { detectCellLang, type InspectedCellPayload } from './workbenchTypes';

export interface LOBStreamCursorConfig {
  assetId: string;
  database?: string;
  schema: string;
  table: string;
  pkValues: Record<string, unknown>;
}

interface CellInspectorDrawerProps {
  cell: InspectedCellPayload | null;
  lobCursor?: LOBStreamCursorConfig | null;
  onClose: () => void;
}

function renderSimpleMarkdown(md: string): React.ReactNode {
  const lines = md.split(/\r?\n/);
  const nodes: React.ReactNode[] = [];
  let inCode = false;
  let codeLines: string[] = [];

  lines.forEach((line, idx) => {
    if (line.trim().startsWith('```')) {
      if (inCode) {
        nodes.push(
          <pre key={`code-${idx}`} style={{ padding: 10, borderRadius: 6, overflowX: 'auto', fontSize: 12 }}>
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
    } else if (line.trim() === '') {
      nodes.push(<div key={idx} style={{ height: 6 }} />);
    } else {
      nodes.push(<Typography.Paragraph key={idx} style={{ marginBottom: 6 }}>{line}</Typography.Paragraph>);
    }
  });
  return <div>{nodes}</div>;
}

/**
 * Structured drawer for inspecting large cell payloads as JSON, XML, YAML, Markdown, GeoJSON map, Hex, or streamed LOB chunks.
 */
export const CellInspectorDrawer: React.FC<CellInspectorDrawerProps> = ({ cell, lobCursor, onClose }) => {
  const { t } = useI18n();
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [inspectTab, setInspectTab] = useState<string>('json');
  const [streamedText, setStreamedText] = useState<string>('');
  const [totalBytes, setTotalBytes] = useState<number>(0);
  const [nextOffset, setNextOffset] = useState<number>(0);
  const [hasMore, setHasMore] = useState<boolean>(false);
  const [streaming, setStreaming] = useState<boolean>(false);

  useEffect(() => {
    if (cell) {
      setStreamedText(cell.value);
      setTotalBytes(cell.value.length);
      setNextOffset(0);
      setHasMore(false);
      const lowerVal = cell.value.trim().slice(0, 200).toLowerCase();
      if (lowerVal.includes('"featurecollection"') || lowerVal.includes('"coordinates"')) {
        setInspectTab('geojson');
      } else if (lowerVal.startsWith('# ') || cell.columnType.toLowerCase().includes('markdown')) {
        setInspectTab('markdown');
      } else {
        setInspectTab(detectCellLang(cell.column, cell.columnType, cell.value));
      }
    }
  }, [cell]);

  const handleLoadChunk = async (reset = false) => {
    if (!cell || !lobCursor || Object.keys(lobCursor.pkValues).length === 0) {
      message.info('当前表缺少主键定位信息，无法开启大字段分块游标');
      return;
    }
    setStreaming(true);
    try {
      const offset = reset ? 0 : nextOffset;
      const res = await enterpriseNextApi.fetchLOBChunk(lobCursor.assetId, {
        database: lobCursor.database,
        schema: lobCursor.schema,
        table: lobCursor.table,
        column: cell.column,
        pkValues: lobCursor.pkValues,
        offset,
        chunkBytes: 65536
      });
      setTotalBytes(res.totalBytes);
      setStreamedText((prev) => (reset || offset === 0 ? res.data : prev + res.data));
      setNextOffset(res.nextOffset);
      setHasMore(res.hasMore);
    } catch (e: unknown) {
      showErrorModal({ title: '大字段流式读取失败', error: e });
    } finally {
      setStreaming(false);
    }
  };

  const displayValue = streamedText;

  return (
    <Drawer
      title={
        <Space>
          <FileSearchOutlined />
          <span>{t('workbench.inspectorTitle')}</span>
          {cell && <Tag className="qs-mono">{cell.column}</Tag>}
        </Space>
      }
      width={680}
      open={Boolean(cell)}
      onClose={onClose}
    >
      {cell && (
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Space wrap>
            <Tag>Row #{cell.rowIndex + 1}</Tag>
            <Tag color="blue">{cell.columnType}</Tag>
            <Tag>
              已载入 {displayValue.length.toLocaleString()} / {Math.max(totalBytes, displayValue.length).toLocaleString()} 字符
            </Tag>
            <Button
              size="small"
              onClick={() => {
                navigator.clipboard?.writeText(displayValue);
                message.success('已复制单元格内容');
              }}
            >
              复制内容
            </Button>
            <Button
              size="small"
              icon={<DownloadOutlined />}
              onClick={() => {
                const blob = new Blob([displayValue], { type: 'text/plain;charset=utf-8' });
                const url = URL.createObjectURL(blob);
                const a = document.createElement('a');
                a.href = url;
                a.download = `${cell.column}_row${cell.rowIndex + 1}.txt`;
                a.click();
                URL.revokeObjectURL(url);
              }}
            >
              下载文件
            </Button>
            {lobCursor && Object.keys(lobCursor.pkValues).length > 0 && (
              <>
                <Button size="small" icon={<SyncOutlined />} loading={streaming} onClick={() => void handleLoadChunk(true)}>
                  流式重读 (64KB)
                </Button>
                {hasMore && (
                  <Button size="small" type="primary" loading={streaming} onClick={() => void handleLoadChunk(false)}>
                    追加下一块 (64KB)
                  </Button>
                )}
              </>
            )}
          </Space>

          <Tabs
            activeKey={inspectTab}
            onChange={setInspectTab}
            items={[
              {
                key: 'json',
                label: 'JSON',
                children: (
                  <div style={{ height: 430 }}>
                    <CodeMirrorEditor value={formatJsonQuick(displayValue)} language="json" readOnly />
                  </div>
                )
              },
              {
                key: 'geojson',
                label: 'GeoJSON 地图',
                children: <GeoJsonPreview rawValue={displayValue} />
              },
              {
                key: 'markdown',
                label: 'Markdown',
                children: (
                  <div
                    style={{
                      height: 430,
                      overflow: 'auto',
                      padding: 12,
                      borderRadius: 6,
                      background: c.bgSubtle,
                      border: `1px solid ${c.borderSubtle}`
                    }}
                  >
                    {renderSimpleMarkdown(displayValue)}
                  </div>
                )
              },
              {
                key: 'xml',
                label: 'XML',
                children: (
                  <div style={{ height: 430 }}>
                    <CodeMirrorEditor value={displayValue} language="xml" readOnly />
                  </div>
                )
              },
              {
                key: 'yaml',
                label: 'YAML',
                children: (
                  <div style={{ height: 430 }}>
                    <CodeMirrorEditor value={displayValue} language="yaml" readOnly />
                  </div>
                )
              },
              {
                key: 'hex',
                label: 'Hex 三栏检视',
                children: <HexViewer rawValue={displayValue} />
              },
              {
                key: 'smart_decode',
                label: '智能解码',
                children: (() => {
                  const decoded = decodeCellSmart(displayValue);
                  if (decoded.length === 0) {
                    return (
                      <Typography.Text type="secondary" style={{ display: 'block', padding: 16 }}>
                        未识别为 Unix 时间戳、JWT、Base64、Hex、Protobuf 或 MessagePack 数据
                      </Typography.Text>
                    );
                  }
                  return (
                    <Space direction="vertical" style={{ width: '100%' }} size={10}>
                      {decoded.map((item, idx) => (
                        <div key={idx} style={{ padding: 10, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
                          <Space style={{ marginBottom: 6 }}>
                            <Tag color="blue" style={{ margin: 0 }}>{item.format}</Tag>
                            <Typography.Text strong style={{ fontSize: 12 }}>{item.summary}</Typography.Text>
                            <Button
                              size="small"
                              type="link"
                              onClick={() => {
                                void navigator.clipboard?.writeText(item.detail);
                                message.success(`已复制 ${item.format} 解码结果`);
                              }}
                            >
                              复制
                            </Button>
                          </Space>
                          <pre className="qs-mono" style={{ margin: 0, maxHeight: 220, overflow: 'auto', fontSize: 11.5, whiteSpace: 'pre-wrap' }}>
                            {item.detail}
                          </pre>
                        </div>
                      ))}
                    </Space>
                  );
                })()
              },
              {
                key: 'text',
                label: '纯文本',
                children: (
                  <div style={{ height: 430 }}>
                    <CodeMirrorEditor value={displayValue} language="text" readOnly />
                  </div>
                )
              }
            ]}
          />
        </Space>
      )}
    </Drawer>
  );
};
