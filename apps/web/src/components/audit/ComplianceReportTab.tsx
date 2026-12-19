import React, { useState } from 'react';
import { Button, Card, Empty, Progress, Select, Space, Table, Tag, Typography, message } from 'antd';
import { DownloadOutlined, FileProtectOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { enterpriseApi, type ComplianceReportResponse, type ComplianceSection } from '../../api/enterpriseSuiteClient';
import { showErrorModal } from '../ErrorDialog';

function triggerDownload(content: string, filename: string, mime: string) {
  const blob = new Blob([content], { type: mime });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.click();
  URL.revokeObjectURL(url);
}

export const ComplianceReportTab: React.FC = () => {
  const [standard, setStandard] = useState<'mlps2' | 'soc2' | 'iso27001'>('mlps2');
  const [days, setDays] = useState<number>(30);
  const [loading, setLoading] = useState(false);
  const [report, setReport] = useState<ComplianceReportResponse | null>(null);

  const handleGenerate = async () => {
    setLoading(true);
    try {
      const res = await enterpriseApi.generateComplianceReport({ standard, days });
      setReport(res);
      message.success('已生成合规举证报告');
    } catch (err) {
      showErrorModal({ key: 'compliance-gen', title: '生成合规报告失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <SafetyCertificateOutlined />
            <span>等保 / SOC2 / ISO27001 合规举证报告</span>
          </Space>
        }
        extra={
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 170 }}
              value={standard}
              onChange={setStandard}
              options={[
                { value: 'mlps2', label: '等保 2.0 三级' },
                { value: 'soc2', label: 'SOC 2 Type II' },
                { value: 'iso27001', label: 'ISO/IEC 27001' }
              ]}
            />
            <Select
              size="small"
              style={{ width: 110 }}
              value={days}
              onChange={setDays}
              options={[
                { value: 30, label: '近 30 天' },
                { value: 90, label: '近 90 天' },
                { value: 365, label: '近 1 年' }
              ]}
            />
            <Button size="small" type="primary" icon={<FileProtectOutlined />} loading={loading} onClick={() => void handleGenerate()}>
              生成报告
            </Button>
          </Space>
        }
      >
        {!report ? (
          <Empty description="选择合规标准并点击「生成报告」实时汇总审计链、工单、RLS、脱敏与演练证据" />
        ) : (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Space wrap size={16} style={{ width: '100%', justifyContent: 'space-between' }}>
              <Space size={16}>
                <Progress type="circle" percent={report.score} size={64} />
                <div>
                  <Typography.Text strong style={{ fontSize: 15 }}>{report.standardLabel}</Typography.Text>
                  <div><Typography.Text type="secondary" style={{ fontSize: 12 }}>生成时间：{report.generatedAt} · 统计周期：近 {report.days} 天</Typography.Text></div>
                </div>
              </Space>
              <Space wrap size={6}>
                <Button size="small" icon={<DownloadOutlined />} onClick={() => triggerDownload(report.markdownReport, `quesail-compliance-${report.standard}.md`, 'text/markdown;charset=utf-8')}>
                  导出 Markdown
                </Button>
                <Button size="small" icon={<DownloadOutlined />} onClick={() => triggerDownload(report.htmlReport, `quesail-compliance-${report.standard}.html`, 'text/html;charset=utf-8')}>
                  导出 HTML
                </Button>
                <Button size="small" icon={<DownloadOutlined />} onClick={() => triggerDownload(report.htmlReport, `quesail-compliance-${report.standard}.doc`, 'application/msword;charset=utf-8')}>
                  导出 Word
                </Button>
              </Space>
            </Space>
            <Table<ComplianceSection>
              size="small"
              rowKey="code"
              pagination={false}
              dataSource={report.sections}
              columns={[
                { title: '编号', dataIndex: 'code', width: 90, render: (v: string) => <span className="qs-mono">{v}</span> },
                { title: '控制项', dataIndex: 'title', width: 220 },
                {
                  title: '状态',
                  dataIndex: 'status',
                  width: 90,
                  render: (v: string) => <Tag color={v === 'pass' ? 'green' : 'orange'}>{v === 'pass' ? '通过' : '待加固'}</Tag>
                },
                { title: '证据指标', dataIndex: 'metrics', width: 200 },
                { title: '说明', dataIndex: 'detail' }
              ]}
            />
          </Space>
        )}
      </Card>
    </Space>
  );
};
