import React from 'react';
import { SshOpsTabView } from '../components/workbench/SshOpsTabView';

export const OpsPage: React.FC = () => {
  return (
    <div style={{ display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0, height: '100%' }}>
      <SshOpsTabView />
    </div>
  );
};
