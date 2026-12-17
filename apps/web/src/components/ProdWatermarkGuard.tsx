import React, { useMemo } from 'react';
import { Watermark } from 'antd';
import type { AssetItem } from '../types/api';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import { buildWatermarkLines, normalizeWatermarkStyle, resolveWatermarkColor } from '../utils/watermark';

interface ProdWatermarkGuardProps {
  asset: AssetItem | null | undefined;
  children: React.ReactNode;
}

export const ProdWatermarkGuard: React.FC<ProdWatermarkGuardProps> = ({ asset, children }) => {
  const { user, envPolicies, themeSpec } = useApp();
  const { t } = useI18n();

  const policy = useMemo(
    () => envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)),
    [envPolicies, asset]
  );

  const shouldRenderWatermark = Boolean(asset && (policy ? policy.watermarkOn : asset.envTier === 'prod'));
  const wmStyle = useMemo(() => normalizeWatermarkStyle(policy), [policy]);

  const content = useMemo(() => {
    if (!shouldRenderWatermark || !asset) return undefined;
    const prefix = policy?.watermarkText || t('common.prodWatermarkPrefix');
    return buildWatermarkLines({
      prefix,
      assetName: asset.assetName,
      username: user?.username || 'guest',
      style: wmStyle
    });
  }, [shouldRenderWatermark, asset, policy, t, user, wmStyle]);

  if (!shouldRenderWatermark) {
    return <>{children}</>;
  }

  const fontColor = resolveWatermarkColor(wmStyle.tone, wmStyle.opacity, themeSpec);

  return (
    <Watermark
      content={content}
      gap={[wmStyle.gapX, wmStyle.gapY]}
      rotate={wmStyle.rotate}
      zIndex={wmStyle.zIndex}
      font={{ color: fontColor, fontSize: wmStyle.fontSize, fontWeight: wmStyle.fontWeight }}
      style={{ height: '100%', display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0 }}
    >
      {children}
    </Watermark>
  );
};
