import React, { useMemo } from 'react';
import { Select, Space, type SelectProps } from 'antd';
import type { AssetItem } from '../types/api';
import { DbDriverIcon } from './DbDriverIcon';
import { EnvBadge } from './EnvBadge';

export interface AssetSelectOption {
  value: string;
  label: React.ReactNode;
  searchText: string;
  disabled?: boolean;
}

export interface BuildAssetSelectOptionsConfig {
  showEnv?: boolean;
  showEnvBadge?: boolean;
  showDriver?: boolean;
  showHost?: boolean;
  formatSuffix?: (asset: AssetItem) => string;
  disabledAsset?: (asset: AssetItem) => boolean;
}

export function filterTextOption(
  input: string,
  option?: { searchText?: unknown; label?: unknown; value?: unknown }
): boolean {
  const q = input.trim().toLowerCase();
  if (!q) return true;
  const search = typeof option?.searchText === 'string' ? option.searchText : '';
  const lbl =
    typeof option?.label === 'string' || typeof option?.label === 'number'
      ? String(option.label)
      : '';
  const val =
    typeof option?.value === 'string' || typeof option?.value === 'number'
      ? String(option.value)
      : '';
  return `${search} ${lbl} ${val}`.toLowerCase().includes(q);
}

export function buildAssetSelectOptions(
  assets: AssetItem[],
  cfg: BuildAssetSelectOptionsConfig = {}
): AssetSelectOption[] {
  const {
    showEnv = true,
    showEnvBadge = false,
    showDriver = true,
    showHost = false,
    formatSuffix,
    disabledAsset
  } = cfg;
  return assets.map((a) => {
    let suffix = '';
    if (formatSuffix) {
      suffix = formatSuffix(a);
    } else {
      const parts: string[] = [];
      if (showDriver && a.driverKey) parts.push(a.driverKey);
      if (showEnv && !showEnvBadge && a.envTier) parts.push(a.envTier);
      if (showHost && !a.endpointHidden && a.host) {
        parts.push(a.port ? `${a.host}:${a.port}` : a.host);
      }
      if (parts.length > 0) suffix = ` (${parts.join(' · ')})`;
    }
    const hostText = a.endpointHidden ? '' : `${a.host || ''} ${a.port || ''}`;
    const searchText = `${a.assetName} ${a.driverKey || ''} ${a.envTier || ''} ${a.assetKind || ''} ${hostText} ${a.dbName || ''}`.toLowerCase();
    return {
      value: a.id,
      searchText,
      disabled: disabledAsset ? disabledAsset(a) : false,
      label: (
        <Space size={6} style={{ alignItems: 'center' }}>
          <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
          {showEnvBadge && <EnvBadge env={a.envTier} />}
          <span>
            {a.assetName}
            {suffix}
          </span>
        </Space>
      )
    };
  });
}

export interface AssetSelectProps<ValueType = string>
  extends Omit<SelectProps<ValueType, AssetSelectOption>, 'options' | 'filterOption'> {
  assets: AssetItem[];
  extraOptions?: AssetSelectOption[];
  showEnv?: boolean;
  showEnvBadge?: boolean;
  showDriver?: boolean;
  showHost?: boolean;
  formatSuffix?: (asset: AssetItem) => string;
  disabledAsset?: (asset: AssetItem) => boolean;
}

export function AssetSelect<ValueType = string>({
  assets,
  extraOptions,
  showEnv = true,
  showEnvBadge = false,
  showDriver = true,
  showHost = false,
  formatSuffix,
  disabledAsset,
  showSearch = true,
  popupMatchSelectWidth = false,
  ...rest
}: AssetSelectProps<ValueType>): React.ReactElement {
  const options = useMemo(() => {
    const built = buildAssetSelectOptions(assets, {
      showEnv,
      showEnvBadge,
      showDriver,
      showHost,
      formatSuffix,
      disabledAsset
    });
    return extraOptions && extraOptions.length > 0 ? [...extraOptions, ...built] : built;
  }, [assets, extraOptions, showEnv, showEnvBadge, showDriver, showHost, formatSuffix, disabledAsset]);

  return (
    <Select<ValueType, AssetSelectOption>
      showSearch={showSearch}
      popupMatchSelectWidth={popupMatchSelectWidth}
      filterOption={filterTextOption}
      options={options}
      {...rest}
    />
  );
}
