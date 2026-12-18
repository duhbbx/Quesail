import React from 'react';
import { PreferencesPanel } from '../components/admin/PreferencesPanel';

export const PreferencesPage: React.FC = () => {
  return (
    <div style={{ maxWidth: 1200, margin: '0 auto', width: '100%' }}>
      <PreferencesPanel />
    </div>
  );
};
