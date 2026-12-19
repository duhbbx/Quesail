import { copyLineDown, toggleComment } from '@codemirror/commands';
import type { KeyBinding } from '@codemirror/view';

export type KeymapPresetId = 'default' | 'datagrip' | 'vscode' | 'navicat';

export const KEYMAP_STORAGE_KEY = 'quesail_keymap_preset';
export const KEYMAP_CHANGE_EVENT = 'quesail:keymap-change';

export interface KeymapPresetMeta {
  id: KeymapPresetId;
  label: string;
  description: string;
  run: string;
  format: string;
  comment: string;
  duplicateLine: string;
  gotoDef: string;
}

export const KEYMAP_PRESETS: Record<KeymapPresetId, KeymapPresetMeta> = {
  default: {
    id: 'default',
    label: '默认 (Quesail)',
    description: '兼顾桌面与 Web 习惯的通用 SQL 快捷键方案',
    run: 'Ctrl/Cmd + Enter',
    format: 'Shift + Alt + F',
    comment: 'Ctrl/Cmd + /',
    duplicateLine: 'Shift + Alt + ↓',
    gotoDef: 'F12'
  },
  datagrip: {
    id: 'datagrip',
    label: 'DataGrip',
    description: '贴合 JetBrains DataGrip 键位（Mod+Alt+L 格式化、Mod+D 复制行）',
    run: 'Ctrl/Cmd + Enter',
    format: 'Ctrl/Cmd + Alt + L',
    comment: 'Ctrl/Cmd + /',
    duplicateLine: 'Ctrl/Cmd + D',
    gotoDef: 'F12'
  },
  vscode: {
    id: 'vscode',
    label: 'VS Code',
    description: '贴合 VS Code 键位（Shift+Alt+F 格式化、Shift+Alt+↓ 复制行）',
    run: 'Ctrl/Cmd + Enter',
    format: 'Shift + Alt + F',
    comment: 'Ctrl/Cmd + /',
    duplicateLine: 'Shift + Alt + ↓',
    gotoDef: 'F12'
  },
  navicat: {
    id: 'navicat',
    label: 'Navicat',
    description: '贴合 Navicat 键位（Mod+R 运行查询、Mod+Shift+F 格式化）',
    run: 'Ctrl/Cmd + R',
    format: 'Ctrl/Cmd + Shift + F',
    comment: 'Ctrl/Cmd + /',
    duplicateLine: 'Ctrl/Cmd + D',
    gotoDef: 'F12'
  }
};

export function getKeymapPreset(): KeymapPresetId {
  try {
    const raw = window.localStorage.getItem(KEYMAP_STORAGE_KEY);
    if (raw === 'datagrip' || raw === 'vscode' || raw === 'navicat' || raw === 'default') {
      return raw;
    }
  } catch {
    // ignore storage errors
  }
  return 'default';
}

export function setKeymapPreset(id: KeymapPresetId): void {
  try {
    window.localStorage.setItem(KEYMAP_STORAGE_KEY, id);
  } catch {
    // ignore storage errors
  }
  if (typeof window !== 'undefined') {
    window.dispatchEvent(new CustomEvent<KeymapPresetId>(KEYMAP_CHANGE_EVENT, { detail: id }));
  }
}

export function buildPresetKeymap(opts: {
  preset: KeymapPresetId;
  onRun?: () => void;
  onFormat?: () => void;
}): KeyBinding[] {
  const { preset, onRun, onFormat } = opts;
  const bindings: KeyBinding[] = [];
  if (onRun) {
    bindings.push({
      key: preset === 'navicat' ? 'Mod-r' : 'Mod-Enter',
      preventDefault: true,
      run: () => {
        onRun();
        return true;
      }
    });
  }
  if (onFormat) {
    const fmtKey =
      preset === 'datagrip' ? 'Mod-Alt-l' : preset === 'navicat' ? 'Mod-Shift-f' : 'Shift-Alt-f';
    bindings.push({
      key: fmtKey,
      preventDefault: true,
      run: () => {
        onFormat();
        return true;
      }
    });
  }
  bindings.push({
    key: 'Mod-/',
    run: toggleComment
  });
  bindings.push({
    key: preset === 'datagrip' || preset === 'navicat' ? 'Mod-d' : 'Shift-Alt-ArrowDown',
    preventDefault: true,
    run: copyLineDown
  });
  return bindings;
}
