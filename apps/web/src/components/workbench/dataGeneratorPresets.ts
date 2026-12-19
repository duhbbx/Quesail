export const RULE_OPTIONS: Array<{ value: string; label: string }> = [
  { value: 'auto_inc', label: '自增序列 (起始值递增)' },
  { value: 'uuid', label: 'UUID 字符串' },
  { value: 'cn_name', label: '中文姓名' },
  { value: 'email', label: '邮箱地址' },
  { value: 'phone', label: '手机号码' },
  { value: 'int_range', label: '整数区间 (min..max)' },
  { value: 'decimal_range', label: '小数金额 (min..max)' },
  { value: 'enum_list', label: '枚举值集合 (逗号分隔)' },
  { value: 'datetime_recent', label: '近 30 天时间戳' },
  { value: 'boolean', label: '布尔值 (true/false)' },
  { value: 'json_sample', label: 'JSON 示例对象' },
  { value: 'text_lorem', label: '随机文本标签' }
];

export const CONFLICT_STRATEGY_OPTIONS: Array<{ value: string; label: string }> = [
  { value: 'retry_regenerate', label: '冲突时重新生成并继续' },
  { value: 'skip_continue', label: '跳过冲突行并继续' },
  { value: 'stop', label: '遇到冲突立即停止' }
];

export const CN_SURNAMES = ['张', '李', '王', '刘', '陈', '杨', '赵', '黄', '周', '吴', '徐', '孙'];
export const CN_GIVEN = ['伟', '芳', '敏', '静', '强', '磊', '洋', '勇', '杰', '婷', '宇', '晨', '轩', '涵'];
