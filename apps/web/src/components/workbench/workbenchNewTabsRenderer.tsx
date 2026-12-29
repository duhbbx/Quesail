import React, { Suspense } from 'react';
import { Spin } from 'antd';
import type { AssetItem } from '../../types/api';
import type { WorkspaceTab } from './workbenchTypes';

const VisualQueryBuilderTabView = React.lazy(() =>
  import('./VisualQueryBuilderTabView').then((m) => ({ default: m.VisualQueryBuilderTabView }))
);
const ObjectStorageWorkbenchTabView = React.lazy(() =>
  import('./ObjectStorageWorkbenchTabView').then((m) => ({ default: m.ObjectStorageWorkbenchTabView }))
);
const VectorWorkbenchTabView = React.lazy(() =>
  import('./VectorWorkbenchTabView').then((m) => ({ default: m.VectorWorkbenchTabView }))
);

export function renderExtendedWorkbenchTab(
  tb: WorkspaceTab,
  tabAsset: AssetItem | null,
  schemaCompletionMap: Record<string, string[]>,
  onOpenInQuery: (sql: string, title?: string, assetId?: string) => void
): React.ReactNode | null {
  const wrap = (node: React.ReactNode) => (
    <Suspense fallback={<div style={{ padding: 36, textAlign: 'center' }}><Spin tip="加载工作台模块" /></div>}>
      {node}
    </Suspense>
  );
  if (tb.kind === 'visual_query_builder') {
    return wrap(
      <VisualQueryBuilderTabView
        asset={tabAsset}
        schemaCompletionMap={schemaCompletionMap}
        onOpenInQuery={onOpenInQuery}
      />
    );
  }
  if (tb.kind === 'object_storage_workbench') {
    return wrap(<ObjectStorageWorkbenchTabView asset={tabAsset} onOpenInQuery={onOpenInQuery} />);
  }
  if (tb.kind === 'vector_workbench') {
    return wrap(<VectorWorkbenchTabView asset={tabAsset} />);
  }
  return null;
}
