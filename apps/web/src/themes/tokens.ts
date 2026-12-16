import { theme as antdTheme } from 'antd';
import type { ThemeConfig } from 'antd';

export type QuesailThemeId = 'light' | 'dark' | 'light-yellow' | 'light-green';

export interface QuesailThemeColors {
  bgCanvas: string;
  bgSurface: string;
  bgSubtle: string;
  bgToolbar: string;
  bgPanelHeader: string;
  bgHover: string;
  bgSelected: string;
  bgSelectedStrong: string;
  bgPressed: string;
  bgDisabled: string;
  border: string;
  borderSubtle: string;
  borderToolbar: string;
  borderFocus: string;
  textPrimary: string;
  textSecondary: string;
  textMuted: string;
  textDisabled: string;
  textSelected: string;
  accent: string;
  accentHover: string;
  accentSoft: string;
  accentBorder: string;
  accentText: string;
  accentDisabledBg: string;
  accentDisabledFg: string;
  tabInactiveBg: string;
  tabSelectedText: string;
  tabSelectedBorder: string;
  scrollTrack: string;
  scrollHandle: string;
  danger: string;
  dangerHover: string;
  warning: string;
  success: string;
  badgeProdBg: string;
  badgeProdFg: string;
  badgeStagingBg: string;
  badgeStagingFg: string;
  badgeTestBg: string;
  badgeTestFg: string;
  badgeDevBg: string;
  badgeDevFg: string;
  menuPopupBg: string;
  menuPopupSelectedBg: string;
  menuPopupSelectedFg: string;
  toolbarPopupSelectedBg: string;
  toolbarPopupSelectedFg: string;
}

export interface QuesailEditorColors {
  background: string;
  foreground: string;
  currentLineBg: string;
  selectionBg: string;
  selectionFg: string;
  gutterBg: string;
  gutterText: string;
  gutterMarker: string;
  gutterErrorMarker: string;
  gutterWarningMarker: string;
  gutterBreakpoint: string;
  gutterBookmark: string;
  keyword: string;
  stringLiteral: string;
  number: string;
  comment: string;
  operatorSymbol: string;
  identifierSchema: string;
  identifierAlias: string;
  functionName: string;
  variableName: string;
  quotedIdentifier: string;
  errorText: string;
  errorUnderline: string;
  errorBg: string;
  warningUnderline: string;
  warningBg: string;
  pairBg: string;
  diffHighlightBg: string;
  debugLineBg: string;
  foldBadgeBg: string;
  foldBadgeFg: string;
  prefixColumn: string;
}

export interface QuesailThemeSpec {
  id: QuesailThemeId;
  nameZh: string;
  nameEn: string;
  descriptionZh: string;
  descriptionEn: string;
  isDark: boolean;
  colors: QuesailThemeColors;
  editor: QuesailEditorColors;
}

export const QUESAIL_THEMES: Record<QuesailThemeId, QuesailThemeSpec> = {
  light: {
    id: 'light',
    nameZh: '经典浅色',
    nameEn: 'Classic Light',
    descriptionZh: 'Quesail 默认浅灰蓝经典高对比工作台配色',
    descriptionEn: 'Default slate-blue high contrast workbench palette',
    isDark: false,
    colors: {
      bgCanvas: '#f8fafc',
      bgSurface: '#ffffff',
      bgSubtle: '#f1f5f9',
      bgToolbar: '#f0f1f3',
      bgPanelHeader: '#f2f4f6',
      bgHover: '#e7edf5',
      bgSelected: '#dce8f5',
      bgSelectedStrong: '#2878d8',
      bgPressed: '#dceaf7',
      bgDisabled: '#edf2f7',
      border: '#ccd7e3',
      borderSubtle: '#dce4ed',
      borderToolbar: '#cbd2d9',
      borderFocus: '#628cba',
      textPrimary: '#253548',
      textSecondary: '#52677d',
      textMuted: '#7e8fa2',
      textDisabled: '#8795a5',
      textSelected: '#244f7e',
      accent: '#295f9b',
      accentHover: '#214e80',
      accentSoft: '#deedf9',
      accentBorder: '#bdd8ed',
      accentText: '#194c79',
      accentDisabledBg: '#99b1cb',
      accentDisabledFg: '#eef4fa',
      tabInactiveBg: '#edf2f7',
      tabSelectedText: '#245c99',
      tabSelectedBorder: '#3674b8',
      scrollTrack: '#f4f7fa',
      scrollHandle: '#c3cfdb',
      danger: '#aa3834',
      dangerHover: '#912c29',
      warning: '#b45309',
      success: '#1f7a4c',
      badgeProdBg: '#fde8e8',
      badgeProdFg: '#9b1c1c',
      badgeStagingBg: '#ffedd5',
      badgeStagingFg: '#9a3412',
      badgeTestBg: '#fef3c7',
      badgeTestFg: '#92400e',
      badgeDevBg: '#dcfce7',
      badgeDevFg: '#166534',
      menuPopupBg: 'rgba(252,253,255,0.98)',
      menuPopupSelectedBg: '#2878d8',
      menuPopupSelectedFg: '#ffffff',
      toolbarPopupSelectedBg: '#e6f1fb',
      toolbarPopupSelectedFg: '#194c79'
    },
    editor: {
      background: '#ffffff',
      foreground: '#253548',
      currentLineBg: '#f3f7fc',
      selectionBg: '#9ec5fe',
      selectionFg: '#102136',
      gutterBg: '#f8fafc',
      gutterText: '#7e8fa2',
      gutterMarker: '#9aa8b6',
      gutterErrorMarker: '#d00020',
      gutterWarningMarker: '#b57516',
      gutterBreakpoint: '#cc344b',
      gutterBookmark: '#d39200',
      keyword: '#315bb0',
      stringLiteral: '#247867',
      number: '#a76932',
      comment: '#8997a3',
      operatorSymbol: '#5b6b7c',
      identifierSchema: '#7c3aed',
      identifierAlias: '#b45309',
      functionName: '#0e7490',
      variableName: '#9c4a1a',
      quotedIdentifier: '#9b5823',
      errorText: '#bd303d',
      errorUnderline: '#d00020',
      errorBg: '#fff0f2',
      warningUnderline: '#a56309',
      warningBg: '#fff4d6',
      pairBg: '#e8f3ff',
      diffHighlightBg: '#d6eaff',
      debugLineBg: '#fff0a8',
      foldBadgeBg: '#e2ecf6',
      foldBadgeFg: '#295f9b',
      prefixColumn: '#536f89'
    }
  },
  dark: {
    id: 'dark',
    nameZh: '深色暗黑',
    nameEn: 'Dark Slate',
    descriptionZh: '沉稳深蓝灰夜间护眼工作台配色，优化暗色下 SQL 语法清晰度',
    descriptionEn: 'Calm deep slate dark theme tuned for SQL readability',
    isDark: true,
    colors: {
      bgCanvas: '#0f172a',
      bgSurface: '#162033',
      bgSubtle: '#1e293b',
      bgToolbar: '#162033',
      bgPanelHeader: '#1e293b',
      bgHover: '#273549',
      bgSelected: '#1d3b5f',
      bgSelectedStrong: '#2563eb',
      bgPressed: '#1e40af',
      bgDisabled: '#1e293b',
      border: '#334155',
      borderSubtle: '#293548',
      borderToolbar: '#334155',
      borderFocus: '#60a5fa',
      textPrimary: '#e2e8f0',
      textSecondary: '#cbd5e1',
      textMuted: '#94a3b8',
      textDisabled: '#64748b',
      textSelected: '#eff6ff',
      accent: '#2563eb',
      accentHover: '#1d4ed8',
      accentSoft: '#1d3b5f',
      accentBorder: '#60a5fa',
      accentText: '#93c5fd',
      accentDisabledBg: '#334155',
      accentDisabledFg: '#94a3b8',
      tabInactiveBg: '#1e293b',
      tabSelectedText: '#93c5fd',
      tabSelectedBorder: '#60a5fa',
      scrollTrack: '#0f172a',
      scrollHandle: '#475569',
      danger: '#dc2626',
      dangerHover: '#b91c1c',
      warning: '#d97706',
      success: '#16a34a',
      badgeProdBg: '#451a1d',
      badgeProdFg: '#fca5a5',
      badgeStagingBg: '#432818',
      badgeStagingFg: '#fdba74',
      badgeTestBg: '#422006',
      badgeTestFg: '#fde047',
      badgeDevBg: '#143326',
      badgeDevFg: '#86efac',
      menuPopupBg: '#162033',
      menuPopupSelectedBg: '#2563eb',
      menuPopupSelectedFg: '#ffffff',
      toolbarPopupSelectedBg: '#1d3b5f',
      toolbarPopupSelectedFg: '#eff6ff'
    },
    editor: {
      background: '#111b2e',
      foreground: '#e2e8f0',
      currentLineBg: '#192841',
      selectionBg: '#1d4ed8',
      selectionFg: '#ffffff',
      gutterBg: '#0f172a',
      gutterText: '#64748b',
      gutterMarker: '#64748b',
      gutterErrorMarker: '#f87171',
      gutterWarningMarker: '#fbbf24',
      gutterBreakpoint: '#ef4444',
      gutterBookmark: '#f59e0b',
      keyword: '#7dd3fc',
      stringLiteral: '#6ee7b7',
      number: '#fbbf24',
      comment: '#94a3b8',
      operatorSymbol: '#cbd5e1',
      identifierSchema: '#c4b5fd',
      identifierAlias: '#fdba74',
      functionName: '#38bdf8',
      variableName: '#f9a8d4',
      quotedIdentifier: '#fde68a',
      errorText: '#f87171',
      errorUnderline: '#f87171',
      errorBg: '#3b1720',
      warningUnderline: '#fbbf24',
      warningBg: '#382912',
      pairBg: '#1e3a5f',
      diffHighlightBg: '#1e3a5f',
      debugLineBg: '#423310',
      foldBadgeBg: '#1e3a5f',
      foldBadgeFg: '#93c5fd',
      prefixColumn: '#93c5fd'
    }
  },
  'light-yellow': {
    id: 'light-yellow',
    nameZh: '浅黄暖纸',
    nameEn: 'Warm Paper',
    descriptionZh: '柔和暖黄纸张低蓝光工作台主题，兼顾长时阅读舒适度与高对比 SQL 可读性',
    descriptionEn: 'Low-blue-light warm paper palette for extended reading',
    isDark: false,
    colors: {
      bgCanvas: '#fbf6e6',
      bgSurface: '#fffdf5',
      bgSubtle: '#f4ecd4',
      bgToolbar: '#efe4c5',
      bgPanelHeader: '#f3ead0',
      bgHover: '#ebe0c0',
      bgSelected: '#ead6a2',
      bgSelectedStrong: '#b45309',
      bgPressed: '#e3cb8e',
      bgDisabled: '#f0e8d2',
      border: '#dacba4',
      borderSubtle: '#e6dac0',
      borderToolbar: '#d3c194',
      borderFocus: '#b47b19',
      textPrimary: '#382c18',
      textSecondary: '#5f4e32',
      textMuted: '#857353',
      textDisabled: '#9e8e70',
      textSelected: '#5c3409',
      accent: '#a16207',
      accentHover: '#854d0e',
      accentSoft: '#f5e3b3',
      accentBorder: '#d9b76b',
      accentText: '#6b3e06',
      accentDisabledBg: '#d4c08f',
      accentDisabledFg: '#fcf7ea',
      tabInactiveBg: '#efe5ca',
      tabSelectedText: '#854d0e',
      tabSelectedBorder: '#b45309',
      scrollTrack: '#f7efd8',
      scrollHandle: '#cfc099',
      danger: '#aa3834',
      dangerHover: '#8f2b27',
      warning: '#b45309',
      success: '#1f7a4c',
      badgeProdBg: '#fde8e8',
      badgeProdFg: '#9b1c1c',
      badgeStagingBg: '#ffedd5',
      badgeStagingFg: '#9a3412',
      badgeTestBg: '#fef3c7',
      badgeTestFg: '#92400e',
      badgeDevBg: '#dcfce7',
      badgeDevFg: '#166534',
      menuPopupBg: '#fffcf0',
      menuPopupSelectedBg: '#b45309',
      menuPopupSelectedFg: '#ffffff',
      toolbarPopupSelectedBg: '#f5e3b3',
      toolbarPopupSelectedFg: '#6b3e06'
    },
    editor: {
      background: '#fffdf4',
      foreground: '#382c18',
      currentLineBg: '#f7efd6',
      selectionBg: '#f5cf76',
      selectionFg: '#2a1d08',
      gutterBg: '#faf3df',
      gutterText: '#857353',
      gutterMarker: '#a3916e',
      gutterErrorMarker: '#c81e2b',
      gutterWarningMarker: '#b45309',
      gutterBreakpoint: '#cc344b',
      gutterBookmark: '#b45309',
      keyword: '#854d0e',
      stringLiteral: '#166534',
      number: '#b45309',
      comment: '#8c7b5a',
      operatorSymbol: '#6e5c3e',
      identifierSchema: '#6d28d9',
      identifierAlias: '#9a3412',
      functionName: '#0f766e',
      variableName: '#9f1239',
      quotedIdentifier: '#7c2d12',
      errorText: '#b91c1c',
      errorUnderline: '#c81e2b',
      errorBg: '#fdeceb',
      warningUnderline: '#b45309',
      warningBg: '#fef3c7',
      pairBg: '#f3e2af',
      diffHighlightBg: '#f1dc9c',
      debugLineBg: '#fde68a',
      foldBadgeBg: '#f2e2b6',
      foldBadgeFg: '#854d0e',
      prefixColumn: '#78623d'
    }
  },
  'light-green': {
    id: 'light-green',
    nameZh: '浅绿护眼',
    nameEn: 'Eye-Care Green',
    descriptionZh: '豆沙浅绿护眼工作台配色，降低长时间编码与审阅数据表的视觉疲劳',
    descriptionEn: 'Soft sage green palette designed to reduce eye strain',
    isDark: false,
    colors: {
      bgCanvas: '#edf7ef',
      bgSurface: '#f8fcf9',
      bgSubtle: '#e1f0e5',
      bgToolbar: '#d9ebde',
      bgPanelHeader: '#dfefe3',
      bgHover: '#d2e7d7',
      bgSelected: '#c2e2cb',
      bgSelectedStrong: '#1f7a4c',
      bgPressed: '#b2d9bd',
      bgDisabled: '#e3efe6',
      border: '#b5d2bd',
      borderSubtle: '#c9e0cf',
      borderToolbar: '#aecab5',
      borderFocus: '#2a8a59',
      textPrimary: '#1a3426',
      textSecondary: '#3e604e',
      textMuted: '#658674',
      textDisabled: '#7c9b8a',
      textSelected: '#11472c',
      accent: '#1f7a4c',
      accentHover: '#17603b',
      accentSoft: '#cdecd7',
      accentBorder: '#96cfa9',
      accentText: '#135232',
      accentDisabledBg: '#9fc9b1',
      accentDisabledFg: '#eefaf2',
      tabInactiveBg: '#dfeee3',
      tabSelectedText: '#17603b',
      tabSelectedBorder: '#1f7a4c',
      scrollTrack: '#e7f3ea',
      scrollHandle: '#aac8b3',
      danger: '#aa3834',
      dangerHover: '#8f2b27',
      warning: '#b45309',
      success: '#15803d',
      badgeProdBg: '#fde8e8',
      badgeProdFg: '#9b1c1c',
      badgeStagingBg: '#ffedd5',
      badgeStagingFg: '#9a3412',
      badgeTestBg: '#fef3c7',
      badgeTestFg: '#92400e',
      badgeDevBg: '#dcfce7',
      badgeDevFg: '#166534',
      menuPopupBg: '#f6fbf7',
      menuPopupSelectedBg: '#1f7a4c',
      menuPopupSelectedFg: '#ffffff',
      toolbarPopupSelectedBg: '#cdecd7',
      toolbarPopupSelectedFg: '#135232'
    },
    editor: {
      background: '#f7fcf8',
      foreground: '#1a3426',
      currentLineBg: '#e4f4e8',
      selectionBg: '#99dbb0',
      selectionFg: '#0b2919',
      gutterBg: '#ecf7ef',
      gutterText: '#658674',
      gutterMarker: '#86a795',
      gutterErrorMarker: '#c81e2b',
      gutterWarningMarker: '#b45309',
      gutterBreakpoint: '#cc344b',
      gutterBookmark: '#b45309',
      keyword: '#146c43',
      stringLiteral: '#0f766e',
      number: '#b45309',
      comment: '#6b8b79',
      operatorSymbol: '#466856',
      identifierSchema: '#6d28d9',
      identifierAlias: '#a16207',
      functionName: '#1d4ed8',
      variableName: '#9a3412',
      quotedIdentifier: '#047857',
      errorText: '#b91c1c',
      errorUnderline: '#c81e2b',
      errorBg: '#fdeceb',
      warningUnderline: '#b45309',
      warningBg: '#fef3c7',
      pairBg: '#cbead4',
      diffHighlightBg: '#bfe4c9',
      debugLineBg: '#fef08a',
      foldBadgeBg: '#d4eddb',
      foldBadgeFg: '#17603b',
      prefixColumn: '#486b58'
    }
  }
};

export function buildAntdThemeConfig(spec: QuesailThemeSpec): ThemeConfig {
  const { colors, isDark } = spec;
  return {
    algorithm: isDark ? antdTheme.darkAlgorithm : antdTheme.defaultAlgorithm,
    cssVar: { prefix: 'qs' },
    token: {
      colorPrimary: colors.accent,
      colorPrimaryHover: colors.accentHover,
      colorPrimaryBg: colors.accentSoft,
      colorPrimaryBorder: colors.accentBorder,
      colorBgLayout: colors.bgCanvas,
      colorBgContainer: colors.bgSurface,
      colorBgElevated: colors.bgSurface,
      colorFillAlter: colors.bgSubtle,
      colorFillSecondary: colors.bgHover,
      colorBorder: colors.border,
      colorBorderSecondary: colors.borderSubtle,
      colorText: colors.textPrimary,
      colorTextSecondary: colors.textSecondary,
      colorTextTertiary: colors.textMuted,
      colorTextDisabled: colors.textDisabled,
      colorError: colors.danger,
      colorWarning: colors.warning,
      colorSuccess: colors.success,
      borderRadius: 6,
      fontFamily:
        "-apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, 'PingFang SC', 'Microsoft YaHei', sans-serif",
      fontFamilyCode:
        "'JetBrains Mono', 'Fira Code', 'SFMono-Regular', Menlo, Monaco, Consolas, monospace"
    },
    components: {
      Layout: {
        headerBg: colors.bgToolbar,
        siderBg: colors.bgPanelHeader,
        bodyBg: colors.bgCanvas
      },
      Menu: {
        itemBg: 'transparent',
        itemSelectedBg: colors.bgSelected,
        itemSelectedColor: colors.textSelected,
        itemHoverBg: colors.bgHover
      },
      Table: {
        headerBg: colors.bgPanelHeader,
        rowHoverBg: colors.bgHover,
        borderColor: colors.borderSubtle
      },
      Card: {
        headerBg: colors.bgPanelHeader
      },
      Tabs: {
        cardBg: colors.tabInactiveBg
      }
    }
  };
}

export function applyThemeCssVariables(spec: QuesailThemeSpec): void {
  const root = document.documentElement;
  root.dataset.quesailTheme = spec.id;
  root.style.colorScheme = spec.isDark ? 'dark' : 'light';

  for (const [k, v] of Object.entries(spec.colors)) {
    root.style.setProperty(`--qs-${k}`, v);
  }
  for (const [k, v] of Object.entries(spec.editor)) {
    root.style.setProperty(`--qs-ed-${k}`, v);
  }
}
