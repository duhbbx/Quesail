import React, { useMemo, useState } from 'react';
import { Button, Checkbox, Dropdown, Input, Popover, Select, Space, Tag, Typography } from 'antd';
import { ColumnWidthOutlined, PushpinOutlined } from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';

interface WideTableColumnBarProps {
  columns: string[];
  pkColumns: string[];
  hiddenCols: Set<string>;
  pinnedCols: string[];
  orderBy?: string;
  orderDir: 'ASC' | 'DESC';
  onChangeHiddenCols: (next: Set<string>) => void;
  onChangePinnedCols: (next: string[]) => void;
  onChangeOrderBy: (col: string | undefined) => void;
  onChangeOrderDir: (dir: 'ASC' | 'DESC') => void;
}

export const WideTableColumnBar: React.FC<WideTableColumnBarProps> = ({
  columns,
  pkColumns,
  hiddenCols,
  pinnedCols,
  orderBy,
  orderDir,
  onChangeHiddenCols,
  onChangePinnedCols,
  onChangeOrderBy,
  onChangeOrderDir
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const [search, setSearch] = useState('');

  const prefixGroups = useMemo(() => {
    const map = new Map<string, string[]>();
    for (const col of columns) {
      const idx = col.indexOf('_');
      const group = idx > 1 ? col.slice(0, idx).toLowerCase() : 'general';
      const arr = map.get(group) || [];
      arr.push(col);
      map.set(group, arr);
    }
    return Array.from(map.entries())
      .filter(([, cols]) => cols.length >= 2)
      .slice(0, 12);
  }, [columns]);

  const filteredCols = useMemo(() => {
    const kw = search.trim().toLowerCase();
    if (!kw) return columns;
    return columns.filter((col) => col.toLowerCase().includes(kw));
  }, [columns, search]);

  const visibleCount = columns.length - hiddenCols.size;
  const pkSet = useMemo(() => new Set(pkColumns), [pkColumns]);
  const pinnedSet = useMemo(() => new Set(pinnedCols), [pinnedCols]);

  const toggleGroup = (cols: string[]) => {
    const next = new Set(hiddenCols);
    const allVisible = cols.every((col) => !next.has(col));
    for (const col of cols) {
      if (allVisible) next.add(col);
      else next.delete(col);
    }
    onChangeHiddenCols(next);
  };

  const togglePin = (col: string) => {
    if (pinnedSet.has(col)) {
      onChangePinnedCols(pinnedCols.filter((p) => p !== col));
    } else {
      onChangePinnedCols([...pinnedCols, col]);
    }
  };

  const content = (
    <div style={{ width: 340, display: 'flex', flexDirection: 'column', gap: 8 }}>
      <Space style={{ width: '100%', justifyContent: 'space-between' }}>
        <Typography.Text strong>超宽表列治理与排序</Typography.Text>
        <Button
          size="small"
          type="link"
          onClick={() => {
            onChangeHiddenCols(new Set());
            onChangePinnedCols([]);
            onChangeOrderBy(undefined);
          }}
        >
          重置
        </Button>
      </Space>
      <Space size={6} style={{ width: '100%' }}>
        <Select
          size="small"
          style={{ width: 205 }}
          allowClear
          showSearch
          placeholder="排序列"
          value={orderBy}
          onChange={onChangeOrderBy}
          options={columns.map((col) => ({ value: col, label: col }))}
        />
        <Select
          size="small"
          style={{ width: 115 }}
          value={orderDir}
          disabled={!orderBy}
          onChange={onChangeOrderDir}
          options={[
            { value: 'ASC', label: '升序 ASC' },
            { value: 'DESC', label: '降序 DESC' }
          ]}
        />
      </Space>
      <Input.Search
        size="small"
        allowClear
        placeholder={`检索列名 (${columns.length} 列)`}
        value={search}
        onChange={(e) => setSearch(e.target.value)}
      />
      <Space wrap size={4}>
        <Button size="small" onClick={() => onChangeHiddenCols(new Set())}>
          显示全部
        </Button>
        {pkColumns.length > 0 && (
          <Button
            size="small"
            onClick={() => onChangeHiddenCols(new Set(columns.filter((col) => !pkSet.has(col))))}
          >
            仅主键列
          </Button>
        )}
        {pinnedCols.length > 0 && (
          <Button size="small" onClick={() => onChangePinnedCols([])}>
            取消冻结 ({pinnedCols.length})
          </Button>
        )}
      </Space>

      {prefixGroups.length > 0 && (
        <div style={{ padding: 6, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
          <Typography.Text style={{ fontSize: 11, color: c.textMuted, display: 'block', marginBottom: 4 }}>
            前缀列分组（点击批量显隐）：
          </Typography.Text>
          <Space wrap size={4}>
            {prefixGroups.map(([grp, cols]) => {
              const allVisible = cols.every((col) => !hiddenCols.has(col));
              return (
                <Tag
                  key={grp}
                  color={allVisible ? 'blue' : undefined}
                  style={{ cursor: 'pointer', marginInlineEnd: 0 }}
                  onClick={() => toggleGroup(cols)}
                >
                  {grp} ({cols.length})
                </Tag>
              );
            })}
          </Space>
        </div>
      )}

      <div style={{ maxHeight: 220, overflowY: 'auto', display: 'flex', flexDirection: 'column', gap: 4 }}>
        {filteredCols.map((col) => (
          <div
            key={col}
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              padding: '2px 4px',
              borderRadius: 4
            }}
          >
            <Checkbox
              checked={!hiddenCols.has(col)}
              onChange={(e) => {
                const next = new Set(hiddenCols);
                if (e.target.checked) next.delete(col);
                else next.add(col);
                onChangeHiddenCols(next);
              }}
            >
              <span className="qs-mono" style={{ fontSize: 12 }}>
                {col}
              </span>
            </Checkbox>
            <Button
              size="small"
              type={pinnedSet.has(col) ? 'primary' : 'text'}
              icon={<PushpinOutlined />}
              onClick={() => togglePin(col)}
              title="左侧冻结列"
            />
          </div>
        ))}
      </div>
    </div>
  );

  return (
    <Space size={4}>
      <Popover trigger="click" placement="bottomLeft" content={content}>
        <Button size="small" icon={<ColumnWidthOutlined />}>
          列治理 ({visibleCount}/{columns.length})
        </Button>
      </Popover>
      {pinnedCols.length > 0 && (
        <Dropdown
          menu={{
            items: pinnedCols.map((p) => ({
              key: p,
              label: `取消冻结 ${p}`,
              onClick: () => togglePin(p)
            }))
          }}
        >
          <Tag color="blue" style={{ cursor: 'pointer', marginInlineEnd: 0 }}>
            <PushpinOutlined style={{ marginRight: 4 }} />
            已冻结 {pinnedCols.length} 列
          </Tag>
        </Dropdown>
      )}
    </Space>
  );
};
