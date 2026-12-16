import React, { useEffect, useState } from 'react';
import { Button, Drawer, Space, Tabs, Tag, message } from 'antd';
import { FileSearchOutlined } from '@ant-design/icons';
import { useI18n } from '../../i18n';
import { CodeMirrorEditor, formatJsonQuick } from '../CodeMirrorEditor';
import { HexViewer } from '../HexViewer';
import { detectCellLang, type InspectedCellPayload } from './workbenchTypes';

interface CellInspectorDrawerProps {
  cell: InspectedCellPayload | null;
  onClose: () => void;
}

/**
 * Structured drawer for inspecting cell payloads as JSON, XML, YAML, Hex, or plain text.
 */
export const CellInspectorDrawer: React.FC<CellInspectorDrawerProps> = ({ cell, onClose }) => {
  const { t } = useI18n();
  const [inspectTab, setInspectTab] = useState<string>('json');

  useEffect(() => {
    if (cell) {
      setInspectTab(detectCellLang(cell.column, cell.columnType, cell.value));
    }
  }, [cell]);

  return (
    <Drawer
      title={
        <Space>
          <FileSearchOutlined />
          <span>{t('workbench.inspectorTitle')}</span>
          {cell && <Tag className="qs-mono">{cell.column}</Tag>}
        </Space>
      }
      width={620}
      open={Boolean(cell)}
      onClose={onClose}
    >
      {cell && (
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Space>
            <Tag>Row #{cell.rowIndex + 1}</Tag>
            <Tag color="blue">{cell.columnType}</Tag>
            <Button
              size="small"
              onClick={() => {
                navigator.clipboard?.writeText(cell.value);
                message.success('已复制单元格内容');
              }}
            >
              复制内容
            </Button>
          </Space>

          <Tabs
            activeKey={inspectTab}
            onChange={setInspectTab}
            items={[
              {
                key: 'json',
                label: 'JSON',
                children: (
                  <div style={{ height: 440 }}>
                    <CodeMirrorEditor value={formatJsonQuick(cell.value)} language="json" readOnly />
                  </div>
                )
              },
              {
                key: 'xml',
                label: 'XML',
                children: (
                  <div style={{ height: 440 }}>
                    <CodeMirrorEditor value={cell.value} language="xml" readOnly />
                  </div>
                )
              },
              {
                key: 'yaml',
                label: 'YAML',
                children: (
                  <div style={{ height: 440 }}>
                    <CodeMirrorEditor value={cell.value} language="yaml" readOnly />
                  </div>
                )
              },
              {
                key: 'hex',
                label: 'Hex 三栏检视',
                children: <HexViewer rawValue={cell.value} />
              },
              {
                key: 'text',
                label: '纯文本',
                children: (
                  <div style={{ height: 440 }}>
                    <CodeMirrorEditor value={cell.value} language="text" readOnly />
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
