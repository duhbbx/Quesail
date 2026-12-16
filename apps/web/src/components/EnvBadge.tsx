import React from 'react';
import { Tag } from 'antd';
import type { EnvTier } from '../types/api';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';

interface EnvBadgeProps {
  env: EnvTier;
  style?: React.CSSProperties;
}

export const EnvBadge: React.FC<EnvBadgeProps> = ({ env, style }) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const c = themeSpec.colors;

  const palette: Record<EnvTier, { bg: string; fg: string; label: string }> = {
    prod: { bg: c.badgeProdBg, fg: c.badgeProdFg, label: t('env.prod') },
    staging: { bg: c.badgeStagingBg, fg: c.badgeStagingFg, label: t('env.staging') },
    test: { bg: c.badgeTestBg, fg: c.badgeTestFg, label: t('env.test') },
    dev: { bg: c.badgeDevBg, fg: c.badgeDevFg, label: t('env.dev') }
  };

  const p = palette[env] || palette.dev;
  return (
    <Tag
      style={{
        backgroundColor: p.bg,
        color: p.fg,
        borderColor: 'transparent',
        fontWeight: 600,
        marginInlineEnd: 0,
        ...style
      }}
    >
      {p.label}
    </Tag>
  );
};
