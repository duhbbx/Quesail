import React, { useContext, useMemo } from 'react';
import { Watermark } from 'antd';
import type { AssetItem } from '../types/api';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import { buildWatermarkLines, normalizeWatermarkStyle, resolveWatermarkColor } from '../utils/watermark';

interface ProdWatermarkGuardProps {
  asset: AssetItem | null | undefined;
  fillHeight?: boolean;
  children: React.ReactNode;
}

interface WatermarkOverlayProps {
  content: string[];
  gap: [number, number];
  rotate: number;
  zIndex: number;
  topAccentColor?: string;
  font: {
    color: string;
    fontSize: number;
    fontWeight: number;
  };
}

const WatermarkAncestorContext = React.createContext<boolean>(false);

const FILL_WRAPPER_STYLE: React.CSSProperties = {
  position: 'relative',
  display: 'flex',
  flexDirection: 'column',
  flex: 1,
  minWidth: 0,
  minHeight: 0,
  height: '100%'
};

const FLOW_WRAPPER_STYLE: React.CSSProperties = {
  position: 'relative',
  display: 'flex',
  flexDirection: 'column',
  flex: '1 0 auto',
  minWidth: 0,
  minHeight: '100%'
};

const OVERLAY_WATERMARK_STYLE: React.CSSProperties = {
  width: '100%',
  height: '100%'
};

const WatermarkOverlay: React.FC<WatermarkOverlayProps> = React.memo(
  ({ content, gap, rotate, zIndex, topAccentColor, font }) => {
    const overlayStyle = useMemo<React.CSSProperties>(
      () => ({
        position: 'absolute',
        inset: 0,
        pointerEvents: 'none',
        overflow: 'hidden',
        zIndex,
        boxShadow: topAccentColor ? `inset 0 2px 0 0 ${topAccentColor}` : undefined
      }),
      [zIndex, topAccentColor]
    );

    return (
      <div aria-hidden="true" style={overlayStyle}>
        <Watermark
          content={content}
          gap={gap}
          rotate={rotate}
          zIndex={1}
          font={font}
          inherit={false}
          style={OVERLAY_WATERMARK_STYLE}
        />
      </div>
    );
  }
);

WatermarkOverlay.displayName = 'WatermarkOverlay';

export const ProdWatermarkGuard: React.FC<ProdWatermarkGuardProps> = ({
  asset,
  fillHeight = true,
  children
}) => {
  const { user, envPolicies, themeSpec, preferences } = useApp();
  const { t } = useI18n();
  const ancestorHasWatermark = useContext(WatermarkAncestorContext);

  const envTierKey = asset?.envTier === 'staging' ? 'prod' : asset?.envTier;

  const policy = useMemo(
    () => (envTierKey ? envPolicies.find((p) => p.envTier === envTierKey) : undefined),
    [envPolicies, envTierKey]
  );

  const shouldRenderWatermark = Boolean(
    asset && (policy ? policy.watermarkOn : asset.envTier === 'prod')
  );
  const showOverlay = shouldRenderWatermark && !ancestorHasWatermark;
  const effectiveHasWatermark = ancestorHasWatermark || shouldRenderWatermark;
  const showTopAccent = Boolean(
    showOverlay && preferences?.general?.prominentConnectionColorBanner !== false
  );
  const topAccentColor = showTopAccent ? themeSpec.colors.danger : undefined;

  const wmStyle = useMemo(() => normalizeWatermarkStyle(policy), [policy]);

  const gap = useMemo<[number, number]>(
    () => [wmStyle.gapX, wmStyle.gapY],
    [wmStyle.gapX, wmStyle.gapY]
  );

  const fontColor = useMemo(
    () => resolveWatermarkColor(wmStyle.tone, wmStyle.opacity, themeSpec),
    [wmStyle.tone, wmStyle.opacity, themeSpec]
  );

  const font = useMemo(
    () => ({
      color: fontColor,
      fontSize: wmStyle.fontSize,
      fontWeight: wmStyle.fontWeight
    }),
    [fontColor, wmStyle.fontSize, wmStyle.fontWeight]
  );

  const prefix = policy?.watermarkText || t('common.prodWatermarkPrefix');
  const hasAsset = Boolean(asset);
  const assetId = asset?.id;
  const assetName = asset?.assetName;
  const username = user?.username || 'guest';

  const content = useMemo(() => {
    if (!showOverlay || !hasAsset) return undefined;
    return buildWatermarkLines({
      prefix,
      assetName,
      username,
      style: wmStyle
    });
  }, [showOverlay, hasAsset, assetId, assetName, prefix, username, wmStyle]);

  return (
    <WatermarkAncestorContext.Provider value={effectiveHasWatermark}>
      <div style={fillHeight ? FILL_WRAPPER_STYLE : FLOW_WRAPPER_STYLE}>
        {children}
        {showOverlay && content && (
          <WatermarkOverlay
            content={content}
            gap={gap}
            rotate={wmStyle.rotate}
            zIndex={wmStyle.zIndex}
            topAccentColor={topAccentColor}
            font={font}
          />
        )}
      </div>
    </WatermarkAncestorContext.Provider>
  );
};
