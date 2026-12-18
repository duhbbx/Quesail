import React, { useState } from 'react';
import { Segmented, Space, Typography } from 'antd';
import { CloudServerOutlined, DesktopOutlined } from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import { SshOpsTabView } from '../components/workbench/SshOpsTabView';
import { GuacBastionView } from '../components/workbench/GuacBastionView';

export const OpsPage: React.FC = () => {
  const { assets, themeSpec } = useApp();
  const c = themeSpec.colors;
  const [mode, setMode] = useState<'ssh' | 'guac'>('ssh');

  return (
    <div style={{ display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0, height: '100%' }}>
      <div
        style={{
          padding: '6px 12px',
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          flexShrink: 0
        }}
      >
        <Space size={10}>
          <Typography.Text strong style={{ fontSize: 13 }}>
            企业堡垒机与主机运维中心
          </Typography.Text>
          <Segmented
            size="small"
            value={mode}
            onChange={(v) => setMode(v as 'ssh' | 'guac')}
            options={[
              {
                value: 'ssh',
                icon: <CloudServerOutlined />,
                label: 'SSH 终端与批量运维'
              },
              {
                value: 'guac',
                icon: <DesktopOutlined />,
                label: '图形桌面堡垒机 (RDP / VNC)'
              }
            ]}
          />
        </Space>
      </div>
      <div style={{ flex: 1, minHeight: 0, overflow: 'hidden' }}>
        {mode === 'ssh' ? <SshOpsTabView /> : <GuacBastionView assets={assets} />}
      </div>
    </div>
  );
};
