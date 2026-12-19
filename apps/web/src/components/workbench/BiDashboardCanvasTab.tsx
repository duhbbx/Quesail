import React, { useCallback, useEffect, useState } from 'react';
import { Button, Card, Col, Empty, Input, Modal, Row, Select, Space, Tag, Typography, message } from 'antd';
import { DeleteOutlined, PlusOutlined, ReloadOutlined, RobotOutlined, SaveOutlined } from '@ant-design/icons';
import { aiBiLakeApi, type BIDashboard, type BIDashboardCard } from '../../api/aiBiLakeClient';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface BiDashboardCanvasTabProps {
  dbAssets: AssetItem[];
  defaultAssetId?: string;
}

export const BiDashboardCanvasTab: React.FC<BiDashboardCanvasTabProps> = ({ dbAssets, defaultAssetId }) => {
  const [dashboards, setDashboards] = useState<BIDashboard[]>([]);
  const [active, setActive] = useState<BIDashboard | null>(null);
  const [genOpen, setGenOpen] = useState(false);
  const [prompt, setPrompt] = useState('电商核心订单与 GMV 经营总览');
  const [tableHint, setTableHint] = useState('orders');
  const [saving, setSaving] = useState(false);

  const load = useCallback(async () => {
    try {
      const res = await aiBiLakeApi.listDashboards();
      const list = res.items || [];
      setDashboards(list);
      if (!active && list[0]) setActive(list[0]);
    } catch {
      // ignore
    }
  }, [active]);

  useEffect(() => {
    void load();
  }, [load]);

  const handleGenerate = async () => {
    try {
      const res = await aiBiLakeApi.generateDashboard({
        prompt,
        assetId: defaultAssetId || dbAssets[0]?.id,
        table: tableHint
      });
      setActive(res.item);
      setGenOpen(false);
      message.success('已生成 4 卡片分析看板，点击「保存看板」持久化');
    } catch (err) {
      showErrorModal({ key: 'bi-gen-err', title: '生成仪表盘失败', error: err });
    }
  };

  const handleSave = async () => {
    if (!active) return;
    setSaving(true);
    try {
      const res = await aiBiLakeApi.saveDashboard(active);
      setActive(res.item);
      message.success('仪表盘已保存');
      void load();
    } catch (err) {
      showErrorModal({ key: 'bi-dash-save', title: '保存仪表盘失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const updateCard = (id: string, patch: Partial<BIDashboardCard>) => {
    setActive((prev) =>
      prev ? { ...prev, cards: prev.cards.map((c) => (c.id === id ? { ...c, ...patch } : c)) } : prev
    );
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card size="small">
        <Space wrap style={{ width: '100%', justifyContent: 'space-between' }}>
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 220 }}
              placeholder="选择已保存仪表盘"
              value={active?.id}
              onChange={(id: string) => {
                const found = dashboards.find((d) => d.id === id);
                if (found) setActive(found);
              }}
              options={dashboards.map((d) => ({ value: d.id, label: d.title }))}
            />
            <Button size="small" icon={<RobotOutlined />} type="primary" onClick={() => setGenOpen(true)}>
              AI 生成看板
            </Button>
            <Button size="small" icon={<ReloadOutlined />} onClick={() => void load()}>刷新</Button>
          </Space>
          <Space size={6}>
            {active && (
              <>
                <Button
                  size="small"
                  icon={<PlusOutlined />}
                  onClick={() =>
                    setActive((p) =>
                      p
                        ? {
                            ...p,
                            cards: [
                              ...p.cards,
                              { id: `card-${Date.now()}`, title: '新指标卡片', span: 12, chartKind: 'bar', sqlText: 'SELECT 1 AS metric;' }
                            ]
                          }
                        : p
                    )
                  }
                >
                  添加卡片
                </Button>
                <Button size="small" type="primary" icon={<SaveOutlined />} loading={saving} onClick={() => void handleSave()}>
                  保存看板
                </Button>
              </>
            )}
          </Space>
        </Space>
      </Card>

      {!active ? (
        <Empty description="点击「AI 生成看板」一键创建多卡片经营仪表盘" />
      ) : (
        <Row gutter={[12, 12]}>
          {active.cards.map((card) => (
            <Col key={card.id} xs={24} md={card.span}>
              <Card
                size="small"
                title={
                  <Space size={6}>
                    <Tag color="blue" style={{ margin: 0 }}>{card.chartKind.toUpperCase()}</Tag>
                    <Input
                      size="small"
                      variant="borderless"
                      style={{ width: 160 }}
                      value={card.title}
                      onChange={(e) => updateCard(card.id, { title: e.target.value })}
                    />
                  </Space>
                }
                extra={
                  <Space size={4}>
                    <Select
                      size="small"
                      value={card.span}
                      style={{ width: 72 }}
                      onChange={(v: 6 | 12 | 24) => updateCard(card.id, { span: v })}
                      options={[
                        { value: 6, label: '1/4' },
                        { value: 12, label: '1/2' },
                        { value: 24, label: '整行' }
                      ]}
                    />
                    <Button
                      size="small"
                      type="text"
                      danger
                      icon={<DeleteOutlined />}
                      onClick={() => setActive((p) => (p ? { ...p, cards: p.cards.filter((x) => x.id !== card.id) } : p))}
                    />
                  </Space>
                }
              >
                <Input.TextArea
                  rows={3}
                  className="qs-mono"
                  style={{ fontSize: 12 }}
                  value={card.sqlText}
                  onChange={(e) => updateCard(card.id, { sqlText: e.target.value })}
                />
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                  自动刷新周期：{active.refreshSec || 0}s
                </Typography.Text>
              </Card>
            </Col>
          ))}
        </Row>
      )}

      <Modal open={genOpen} onCancel={() => setGenOpen(false)} title="Text-to-Dashboard 一句话生成多卡片看板" onOk={() => void handleGenerate()}>
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Input addonBefore="主题需求" value={prompt} onChange={(e) => setPrompt(e.target.value)} />
          <Input addonBefore="核心业务表" value={tableHint} onChange={(e) => setTableHint(e.target.value)} />
        </Space>
      </Modal>
    </Space>
  );
};
