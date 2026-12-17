import type {
  AssetItem,
  ConnectionSortMode,
  ProjectItem,
  UserConnectionGroup,
  UserConnectionLayout
} from '../types/api';

export const DEFAULT_GROUP_ID = '__default__';

export const DEFAULT_CONNECTION_LAYOUT: UserConnectionLayout = {
  groups: [],
  groupOrder: [],
  assetGroupMap: {},
  groupAssetOrder: {},
  sortMode: 'custom',
  pinnedAssetIds: []
};

export interface GroupedConnectionSection {
  id: string;
  name: string;
  isCustom: boolean;
  items: AssetItem[];
}

const VALID_SORT_MODES = new Set<ConnectionSortMode>(['custom', 'name_asc', 'name_desc', 'env', 'driver']);

const ENV_RANK: Record<string, number> = {
  prod: 0,
  production: 0,
  staging: 1,
  stage: 1,
  test: 2,
  qa: 2,
  dev: 3,
  development: 3
};

function dedupeStrings(arr?: string[]): string[] {
  if (!Array.isArray(arr)) return [];
  const seen = new Set<string>();
  const out: string[] = [];
  for (const item of arr) {
    const val = String(item || '').trim();
    if (!val || seen.has(val)) continue;
    seen.add(val);
    out.push(val);
  }
  return out;
}

export function normalizeConnectionLayout(raw?: Partial<UserConnectionLayout> | null): UserConnectionLayout {
  if (!raw || typeof raw !== 'object') {
    return {
      groups: [],
      groupOrder: [],
      assetGroupMap: {},
      groupAssetOrder: {},
      sortMode: 'custom',
      pinnedAssetIds: []
    };
  }
  const sortMode: ConnectionSortMode =
    raw.sortMode && VALID_SORT_MODES.has(raw.sortMode) ? raw.sortMode : 'custom';

  const seenGroups = new Set<string>();
  const groups: UserConnectionGroup[] = [];
  if (Array.isArray(raw.groups)) {
    for (const g of raw.groups) {
      const id = String(g?.id || '').trim();
      const name = String(g?.name || '').trim().slice(0, 64);
      if (!id || !name || id === DEFAULT_GROUP_ID || seenGroups.has(id)) continue;
      seenGroups.add(id);
      groups.push({ id, name });
    }
  }

  const assetGroupMap: Record<string, string> = {};
  if (raw.assetGroupMap && typeof raw.assetGroupMap === 'object') {
    for (const [k, v] of Object.entries(raw.assetGroupMap)) {
      const ak = String(k || '').trim();
      const gk = String(v || '').trim();
      if (ak && gk) assetGroupMap[ak] = gk;
    }
  }

  const groupAssetOrder: Record<string, string[]> = {};
  if (raw.groupAssetOrder && typeof raw.groupAssetOrder === 'object') {
    for (const [k, v] of Object.entries(raw.groupAssetOrder)) {
      const gk = String(k || '').trim();
      if (gk && Array.isArray(v)) {
        groupAssetOrder[gk] = dedupeStrings(v);
      }
    }
  }

  return {
    groups,
    groupOrder: dedupeStrings(raw.groupOrder),
    assetGroupMap,
    groupAssetOrder,
    sortMode,
    pinnedAssetIds: dedupeStrings(raw.pinnedAssetIds)
  };
}

export function hasCustomConnectionLayout(layout: UserConnectionLayout): boolean {
  return (
    layout.groups.length > 0 ||
    layout.groupOrder.length > 0 ||
    Object.keys(layout.assetGroupMap).length > 0 ||
    Object.keys(layout.groupAssetOrder).length > 0 ||
    layout.pinnedAssetIds.length > 0 ||
    layout.sortMode !== 'custom'
  );
}

function compareBySortMode(a: AssetItem, b: AssetItem, sortMode: ConnectionSortMode, customRank: Map<string, number>): number {
  switch (sortMode) {
    case 'name_asc':
      return a.assetName.localeCompare(b.assetName, 'zh-Hans-CN', { sensitivity: 'base' });
    case 'name_desc':
      return b.assetName.localeCompare(a.assetName, 'zh-Hans-CN', { sensitivity: 'base' });
    case 'env': {
      const ra = ENV_RANK[(a.envTier || '').toLowerCase()] ?? 9;
      const rb = ENV_RANK[(b.envTier || '').toLowerCase()] ?? 9;
      if (ra !== rb) return ra - rb;
      return a.assetName.localeCompare(b.assetName, 'zh-Hans-CN', { sensitivity: 'base' });
    }
    case 'driver': {
      const dc = (a.driverKey || '').localeCompare(b.driverKey || '', undefined, { sensitivity: 'base' });
      if (dc !== 0) return dc;
      return a.assetName.localeCompare(b.assetName, 'zh-Hans-CN', { sensitivity: 'base' });
    }
    case 'custom':
    default: {
      const ia = customRank.get(a.id);
      const ib = customRank.get(b.id);
      if (ia !== undefined && ib !== undefined) return ia - ib;
      if (ia !== undefined) return -1;
      if (ib !== undefined) return 1;
      return 0;
    }
  }
}

export function buildGroupedConnectionSections(
  assets: AssetItem[],
  projects: ProjectItem[],
  rawLayout?: UserConnectionLayout | null
): GroupedConnectionSection[] {
  const layout = normalizeConnectionLayout(rawLayout);
  const sectionMap = new Map<string, GroupedConnectionSection>();

  for (const g of layout.groups) {
    sectionMap.set(g.id, { id: g.id, name: g.name, isCustom: true, items: [] });
  }
  for (const p of projects) {
    if (!sectionMap.has(p.id)) {
      sectionMap.set(p.id, { id: p.id, name: p.projName, isCustom: false, items: [] });
    }
  }
  sectionMap.set(DEFAULT_GROUP_ID, {
    id: DEFAULT_GROUP_ID,
    name: '默认分组',
    isCustom: false,
    items: []
  });

  const projectIds = new Set(projects.map((p) => p.id));
  for (const asset of assets) {
    const mappedGroup = layout.assetGroupMap[asset.id];
    let targetGroupId = DEFAULT_GROUP_ID;
    if (mappedGroup && sectionMap.has(mappedGroup)) {
      targetGroupId = mappedGroup;
    } else if (asset.projectId && projectIds.has(asset.projectId) && sectionMap.has(asset.projectId)) {
      targetGroupId = asset.projectId;
    }
    sectionMap.get(targetGroupId)!.items.push(asset);
  }

  // Determine ordered section IDs: explicit groupOrder first, then custom groups, then project groups, then __default__
  const orderedIds: string[] = [];
  const seen = new Set<string>();
  const pushIfValid = (id: string) => {
    if (sectionMap.has(id) && !seen.has(id)) {
      seen.add(id);
      orderedIds.push(id);
    }
  };

  for (const id of layout.groupOrder) {
    pushIfValid(id);
  }
  for (const g of layout.groups) {
    pushIfValid(g.id);
  }
  for (const p of projects) {
    pushIfValid(p.id);
  }
  pushIfValid(DEFAULT_GROUP_ID);

  const pinnedRank = new Map<string, number>();
  layout.pinnedAssetIds.forEach((id, idx) => pinnedRank.set(id, idx));

  const visibleSections: GroupedConnectionSection[] = [];
  for (const id of orderedIds) {
    const sec = sectionMap.get(id)!;
    if (id === DEFAULT_GROUP_ID && sec.items.length === 0 && visibleSections.length > 0) {
      continue;
    }

    const customRank = new Map<string, number>();
    const savedOrder = layout.groupAssetOrder[id] || [];
    savedOrder.forEach((aid, idx) => customRank.set(aid, idx));

    const sortedItems = [...sec.items].sort((a, b) => {
      const aPinned = pinnedRank.has(a.id);
      const bPinned = pinnedRank.has(b.id);
      if (aPinned !== bPinned) return aPinned ? -1 : 1;
      if (aPinned && bPinned && layout.sortMode === 'custom') {
        const ca = customRank.get(a.id);
        const cb = customRank.get(b.id);
        if (ca !== undefined && cb !== undefined) return ca - cb;
        if (ca !== undefined) return -1;
        if (cb !== undefined) return 1;
        return (pinnedRank.get(a.id) ?? 0) - (pinnedRank.get(b.id) ?? 0);
      }
      return compareBySortMode(a, b, layout.sortMode, customRank);
    });

    visibleSections.push({
      ...sec,
      items: sortedItems
    });
  }

  return visibleSections;
}

export function snapshotCurrentOrder(
  sections: GroupedConnectionSection[],
  layout: UserConnectionLayout
): UserConnectionLayout {
  const normalized = normalizeConnectionLayout(layout);
  const groupOrder = sections.map((s) => s.id);
  const groupAssetOrder: Record<string, string[]> = { ...normalized.groupAssetOrder };
  for (const sec of sections) {
    groupAssetOrder[sec.id] = sec.items.map((a) => a.id);
  }
  return {
    ...normalized,
    sortMode: 'custom',
    groupOrder,
    groupAssetOrder
  };
}

export function createCustomGroup(
  layout: UserConnectionLayout,
  sections: GroupedConnectionSection[],
  name: string,
  moveAssetId?: string
): { layout: UserConnectionLayout; groupId: string } {
  const trimmed = name.trim().slice(0, 64);
  const groupId = `ug-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 6)}`;
  let next = snapshotCurrentOrder(sections, layout);
  next = {
    ...next,
    groups: [...next.groups, { id: groupId, name: trimmed }],
    groupOrder: [groupId, ...next.groupOrder.filter((id) => id !== groupId)],
    groupAssetOrder: {
      ...next.groupAssetOrder,
      [groupId]: []
    }
  };

  if (moveAssetId) {
    const cleanedOrder: Record<string, string[]> = {};
    for (const [gid, ids] of Object.entries(next.groupAssetOrder)) {
      cleanedOrder[gid] = ids.filter((id) => id !== moveAssetId);
    }
    cleanedOrder[groupId] = [moveAssetId];
    next = {
      ...next,
      assetGroupMap: {
        ...next.assetGroupMap,
        [moveAssetId]: groupId
      },
      groupAssetOrder: cleanedOrder
    };
  }

  return { layout: next, groupId };
}

export function renameCustomGroup(
  layout: UserConnectionLayout,
  groupId: string,
  newName: string
): UserConnectionLayout {
  const normalized = normalizeConnectionLayout(layout);
  const trimmed = newName.trim().slice(0, 64);
  if (!trimmed) return normalized;
  return {
    ...normalized,
    groups: normalized.groups.map((g) => (g.id === groupId ? { ...g, name: trimmed } : g))
  };
}

export function deleteCustomGroup(layout: UserConnectionLayout, groupId: string): UserConnectionLayout {
  const normalized = normalizeConnectionLayout(layout);
  const nextMap: Record<string, string> = {};
  for (const [assetId, gid] of Object.entries(normalized.assetGroupMap)) {
    if (gid !== groupId) {
      nextMap[assetId] = gid;
    }
  }
  const nextOrder = { ...normalized.groupAssetOrder };
  delete nextOrder[groupId];

  return {
    ...normalized,
    groups: normalized.groups.filter((g) => g.id !== groupId),
    groupOrder: normalized.groupOrder.filter((id) => id !== groupId),
    assetGroupMap: nextMap,
    groupAssetOrder: nextOrder
  };
}

export function reorderGroups(
  layout: UserConnectionLayout,
  sections: GroupedConnectionSection[],
  dragGroupId: string,
  targetGroupId: string,
  position: 'before' | 'after'
): UserConnectionLayout {
  if (dragGroupId === targetGroupId) return normalizeConnectionLayout(layout);
  const next = snapshotCurrentOrder(sections, layout);
  const list = next.groupOrder.filter((id) => id !== dragGroupId);
  const targetIdx = list.indexOf(targetGroupId);
  if (targetIdx < 0) {
    list.push(dragGroupId);
  } else {
    const insertIdx = position === 'after' ? targetIdx + 1 : targetIdx;
    list.splice(insertIdx, 0, dragGroupId);
  }
  return {
    ...next,
    groupOrder: list
  };
}

export function moveGroupByDelta(
  layout: UserConnectionLayout,
  sections: GroupedConnectionSection[],
  groupId: string,
  delta: -1 | 1
): UserConnectionLayout {
  const next = snapshotCurrentOrder(sections, layout);
  const list = [...next.groupOrder];
  const idx = list.indexOf(groupId);
  if (idx < 0) return next;
  const swapIdx = idx + delta;
  if (swapIdx < 0 || swapIdx >= list.length) return next;
  [list[idx], list[swapIdx]] = [list[swapIdx], list[idx]];
  return {
    ...next,
    groupOrder: list
  };
}

export function moveAssetToGroup(
  layout: UserConnectionLayout,
  sections: GroupedConnectionSection[],
  assetId: string,
  targetGroupId: string,
  targetAssetId?: string,
  position: 'before' | 'after' = 'before'
): UserConnectionLayout {
  const next = snapshotCurrentOrder(sections, layout);
  const nextOrderMap: Record<string, string[]> = {};
  for (const [gid, ids] of Object.entries(next.groupAssetOrder)) {
    nextOrderMap[gid] = ids.filter((id) => id !== assetId);
  }

  const targetList = [...(nextOrderMap[targetGroupId] || [])];
  if (targetAssetId && targetAssetId !== assetId) {
    const idx = targetList.indexOf(targetAssetId);
    if (idx >= 0) {
      targetList.splice(position === 'after' ? idx + 1 : idx, 0, assetId);
    } else {
      targetList.push(assetId);
    }
  } else {
    targetList.push(assetId);
  }
  nextOrderMap[targetGroupId] = targetList;

  return {
    ...next,
    assetGroupMap: {
      ...next.assetGroupMap,
      [assetId]: targetGroupId
    },
    groupAssetOrder: nextOrderMap
  };
}

export function moveAssetWithinGroup(
  layout: UserConnectionLayout,
  sections: GroupedConnectionSection[],
  assetId: string,
  groupId: string,
  action: 'up' | 'down' | 'top' | 'bottom'
): UserConnectionLayout {
  const next = snapshotCurrentOrder(sections, layout);
  const pinnedSet = new Set(next.pinnedAssetIds);
  const fullList = [...(next.groupAssetOrder[groupId] || [])];
  if (!fullList.includes(assetId)) {
    fullList.push(assetId);
  }

  // Keep pinned and unpinned partitions separate so intra-partition moves always reflect visually
  const isPinned = pinnedSet.has(assetId);
  const pinnedBucket = fullList.filter((id) => pinnedSet.has(id));
  const unpinnedBucket = fullList.filter((id) => !pinnedSet.has(id));
  const bucket = isPinned ? pinnedBucket : unpinnedBucket;
  const idx = bucket.indexOf(assetId);
  if (idx < 0) return next;

  if (action === 'up' && idx > 0) {
    [bucket[idx - 1], bucket[idx]] = [bucket[idx], bucket[idx - 1]];
  } else if (action === 'down' && idx < bucket.length - 1) {
    [bucket[idx + 1], bucket[idx]] = [bucket[idx], bucket[idx + 1]];
  } else if (action === 'top' && idx > 0) {
    bucket.splice(idx, 1);
    bucket.unshift(assetId);
  } else if (action === 'bottom' && idx < bucket.length - 1) {
    bucket.splice(idx, 1);
    bucket.push(assetId);
  }

  return {
    ...next,
    groupAssetOrder: {
      ...next.groupAssetOrder,
      [groupId]: [...pinnedBucket, ...unpinnedBucket]
    }
  };
}

export function togglePinAsset(layout: UserConnectionLayout, assetId: string): { layout: UserConnectionLayout; pinned: boolean } {
  const normalized = normalizeConnectionLayout(layout);
  const exists = normalized.pinnedAssetIds.includes(assetId);
  const nextPinned = exists
    ? normalized.pinnedAssetIds.filter((id) => id !== assetId)
    : [assetId, ...normalized.pinnedAssetIds];
  return {
    layout: {
      ...normalized,
      pinnedAssetIds: nextPinned
    },
    pinned: !exists
  };
}

export function setLayoutSortMode(
  layout: UserConnectionLayout,
  sortMode: ConnectionSortMode
): UserConnectionLayout {
  const normalized = normalizeConnectionLayout(layout);
  return {
    ...normalized,
    sortMode
  };
}
