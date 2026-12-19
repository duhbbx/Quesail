import React, { useMemo } from 'react';
import { Button, Modal, Space, message } from 'antd';
import { FileMarkdownOutlined, FilePdfOutlined, FileWordOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import {
  buildInspectionPrintHtml,
  exportInspectionDocx,
  exportInspectionMarkdown,
  exportInspectionPdf,
  type InspectionExportInput
} from '../../utils/inspectionReportExport';

interface InspectionPreviewModalProps {
  open: boolean;
  onClose: () => void;
  exportInput: InspectionExportInput | null;
}

export const InspectionPreviewModal: React.FC<InspectionPreviewModalProps> = ({
  open,
  onClose,
  exportInput
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const html = useMemo(() => {
    if (!open || !exportInput) return '';
    return buildInspectionPrintHtml(exportInput);
  }, [open, exportInput]);

  return (
    <Modal
      open={open}
      title="健康巡检报告排版预览"
      width={880}
      onCancel={onClose}
      footer={
        <Space size={8}>
          <Button onClick={onClose}>关闭</Button>
          <Button
            icon={<FileMarkdownOutlined />}
            disabled={!exportInput}
            onClick={() => {
              if (!exportInput) return;
              const name = exportInspectionMarkdown(exportInput);
              message.success(`已导出 Markdown 报告：${name}`);
            }}
          >
            导出 Markdown
          </Button>
          <Button
            icon={<FileWordOutlined />}
            disabled={!exportInput}
            onClick={() => {
              if (!exportInput) return;
              const name = exportInspectionDocx(exportInput);
              message.success(`已导出 Word 报告：${name}`);
            }}
          >
            导出 Word
          </Button>
          <Button
            type="primary"
            icon={<FilePdfOutlined />}
            disabled={!exportInput}
            onClick={() => {
              if (!exportInput) return;
              exportInspectionPdf(exportInput);
              message.info('已打开打印预览，可在目标打印机中选择「另存为 PDF」');
            }}
          >
            导出 PDF
          </Button>
        </Space>
      }
    >
      <div
        style={{
          border: `1px solid ${c.borderSubtle}`,
          background: c.bgCanvas,
          borderRadius: 6,
          overflow: 'hidden',
          height: '68vh'
        }}
      >
        {html && (
          <iframe
            title="巡检报告预览"
            srcDoc={html}
            sandbox="allow-same-origin"
            style={{ width: '100%', height: '100%', border: 0, display: 'block' }}
          />
        )}
      </div>
    </Modal>
  );
};
