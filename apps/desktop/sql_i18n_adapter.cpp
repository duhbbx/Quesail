#include "sql_i18n_adapter.hpp"
#include "quesail/i18n.hpp"
#include <QHash>
#include <QStringList>

namespace quesail::desktop {

namespace {

QString extractFirstSingleQuoted(const QString &text) {
  const int a = text.indexOf(QLatin1Char('\''));
  if (a < 0)
    return {};
  const int b = text.indexOf(QLatin1Char('\''), a + 1);
  if (b <= a + 1)
    return {};
  return text.mid(a + 1, b - a - 1);
}

QString translateRoutineKindWord(const QString &raw) {
  const QString low = raw.trimmed().toLower();
  if (low == QLatin1String("scalar"))
    return quesail::trText(QStringLiteral("标量函数"));
  if (low == QLatin1String("aggregate"))
    return quesail::trText(QStringLiteral("聚合函数"));
  if (low == QLatin1String("window"))
    return quesail::trText(QStringLiteral("窗口函数"));
  if (low == QLatin1String("procedure"))
    return quesail::trText(QStringLiteral("存储过程"));
  if (low == QLatin1String("table"))
    return quesail::trText(QStringLiteral("表值函数"));
  if (low == QLatin1String("trigger"))
    return quesail::trText(QStringLiteral("触发器函数"));
  if (low == QLatin1String("function"))
    return quesail::trText(QStringLiteral("函数"));
  return raw;
}

} // namespace

QString localizeCompletionDetail(const QString &rawDetail) {
  const QString s = rawDetail.trimmed();
  if (s.isEmpty())
    return {};

  static const QHash<QString, const char *> kExact{
      {QStringLiteral("keyword"), "关键字"},
      {QStringLiteral("SQL value keyword"), "SQL 值关键字"},
      {QStringLiteral("SELECT projection"), "SELECT 投影列"},
      {QStringLiteral("update target"), "更新目标"},
      {QStringLiteral("qualified table"), "限定表名"},
      {QStringLiteral("full-text source alias"), "全文检索源别名"},
      {QStringLiteral("OUTPUT row"), "OUTPUT 行"},
      {QStringLiteral("previous row"), "变更前行"},
      {QStringLiteral("current row"), "当前行"},
      {QStringLiteral("proposed UPSERT row"), "待写入行"},
      {QStringLiteral("query alias"), "查询别名"},
      {QStringLiteral("derived column"), "派生列"},
      {QStringLiteral("table"), "表"},
      {QStringLiteral("view"), "视图"},
      {QStringLiteral("materialized view"), "物化视图"},
      {QStringLiteral("column"), "字段"},
      {QStringLiteral("alias"), "别名"},
      {QStringLiteral("CTE"), "CTE"},
      {QStringLiteral("schema"), "Schema"},
      {QStringLiteral("database"), "数据库"},
      {QStringLiteral("function"), "函数"},
      {QStringLiteral("procedure"), "存储过程"},
      {QStringLiteral("package"), "包"},
      {QStringLiteral("sequence"), "序列"},
      {QStringLiteral("index"), "索引"},
      {QStringLiteral("trigger"), "触发器"},
      {QStringLiteral("parameter"), "参数"},
      {QStringLiteral("variable"), "变量"},
      {QStringLiteral("snippet"), "模板"},
      {QStringLiteral("trigger change mask"), "触发器变更掩码"},
      {QStringLiteral("Teradata sample number"), "Teradata 采样编号"},
      {QStringLiteral("current SQL path"), "当前 SQL 路径"},
      {QStringLiteral("current catalog"), "当前目录"},
      {QStringLiteral("current schema"), "当前 Schema"},
      {QStringLiteral("Expand all ROW fields"), "展开全部 ROW 字段"},
  };
  if (const auto it = kExact.constFind(s); it != kExact.constEnd())
    return quesail::trText(QString::fromUtf8(it.value()));

  if (s.startsWith(QLatin1String("built-in · "))) {
    const QString rest = s.mid(11);
    const QStringList parts = rest.split(QStringLiteral(" · "), Qt::SkipEmptyParts);
    if (parts.size() >= 2) {
      return quesail::trText(QStringLiteral("内置 · %1 · %2"))
          .arg(parts[0], translateRoutineKindWord(parts[1]));
    }
    return quesail::trText(QStringLiteral("内置 · %1")).arg(rest);
  }

  if (s.contains(QStringLiteral(" · "))) {
    QStringList parts = s.split(QStringLiteral(" · "));
    for (QString &p : parts) {
      const QString trimmed = p.trimmed();
      if (trimmed == QLatin1String("derived column"))
        p = quesail::trText(QStringLiteral("派生列"));
      else if (trimmed == QLatin1String("cached"))
        p = quesail::trText(QStringLiteral("缓存"));
      else if (trimmed == QLatin1String("primary key"))
        p = quesail::trText(QStringLiteral("主键"));
      else if (trimmed == QLatin1String("IDX"))
        p = quesail::trText(QStringLiteral("索引"));
    }
    return parts.join(QStringLiteral(" · "));
  }
  return rawDetail;
}

QString localizeSqlLintMessage(const QString &ruleId, const QString &rawMessage) {
  static const QHash<QString, const char *> kRuleMessages{
      {QStringLiteral("lint.dml_without_where"),
       "UPDATE/DELETE 缺少 WHERE 条件，可能修改或删除全表数据。"},
      {QStringLiteral("lint.select_star"),
       "持久化查询建议避免使用 SELECT *，请显式列出所需字段。"},
      {QStringLiteral("lint.constant_filter"),
       "WHERE 条件可恒真或恒假折叠，建议核查过滤逻辑。"},
      {QStringLiteral("lint.or_chain_to_in"),
       "同一字段存在较长的 OR 等值链，建议简化为 IN (...) 列表。"},
      {QStringLiteral("lint.non_sargable_predicate"),
       "WHERE 中对索引列使用函数或算术运算，可能导致无法走索引（非 SARGable）。"},
      {QStringLiteral("lint.null_comparison"),
       "与 NULL 进行 = 或 <> 比较结果恒为 UNKNOWN，请改用 IS NULL / IS NOT NULL。"},
      {QStringLiteral("lint.leading_wildcard_like"),
       "LIKE 前缀通配符（'%...'）通常无法利用 B-Tree 索引范围扫描。"},
      {QStringLiteral("lint.implicit_type_conversion"),
       "条件两侧存在隐式类型转换，可能导致全表扫描或意外截断。"},
      {QStringLiteral("lint.index_prefix_mismatch"),
       "查询条件跳过了联合索引的前导列，索引命中率可能受影响。"},
      {QStringLiteral("lint.deep_offset_pagination"),
       "较大的 OFFSET 深分页会扫描并丢弃大量行，建议改用游标/键集分页。"},
      {QStringLiteral("lint.group_by_non_aggregated"),
       "SELECT 中的非聚合字段未出现在 GROUP BY 中。"},
      {QStringLiteral("lint.cross_join_implicit"),
       "多表逗号隐式连接缺少 JOIN 条件，可能产生笛卡尔积。"},
      {QStringLiteral("lint.unused_cte"),
       "定义了从未被后续查询引用的 CTE（WITH 子句）。"},
      {QStringLiteral("lint.order_by_ordinal"),
       "建议在 ORDER BY 中使用明确字段名而非列序号，降低结构变更风险。"},
      {QStringLiteral("lint.insert_without_column_list"),
       "INSERT 建议显式指定目标字段列表，避免依赖表结构默认顺序。"},
      {QStringLiteral("lint.insert_column_value_mismatch"),
       "INSERT 目标字段数量与 VALUES 值列表数量不一致。"},
      {QStringLiteral("lint.distinct_order_by_mismatch"),
       "SELECT DISTINCT 与包含非投影字段的 ORDER BY 组合可能导致排序歧义。"},
      {QStringLiteral("lint.duplicate_projection_alias"),
       "SELECT 输出列存在重复的列名或别名。"},
      {QStringLiteral("lint.union_branch_arity_mismatch"),
       "集合运算（UNION / INTERSECT / EXCEPT）各分支输出列数量不一致。"},
      {QStringLiteral("lint.not_in_subquery"),
       "NOT IN 子查询结果若包含 NULL 会导致整条条件永不成立，建议改用 NOT EXISTS。"},
      {QStringLiteral("lint.implicit_comma_join"),
       "使用了逗号分隔的隐式连接，建议改写为显式 JOIN ... ON 语法。"},
      {QStringLiteral("lint.self_comparison"),
       "发现同字段/同表达式自比较条件（例如 a = a），可能为逻辑笔误。"},
      {QStringLiteral("lint.group_by_ordinal"),
       "建议在 GROUP BY 中使用显式字段名而非序号。"},
      {QStringLiteral("lint.large_in_list"),
       "IN 列表包含过多常量元素，可能影响解析与执行计划缓存命中。"},
      {QStringLiteral("lint.union_without_all"),
       "UNION 会额外执行去重排序，若确认无重复或无需去重建议改用 UNION ALL。"},
      {QStringLiteral("lint.count_const_literal"),
       "COUNT(常量) 与 COUNT(*) 语义接近，建议统一使用 COUNT(*) 表达行数统计。"},
      {QStringLiteral("lint.unbounded_order_by"),
       "子查询/视图内包含无 LIMIT 的 ORDER BY，外层不一定会保留排序且增加开销。"},
      {QStringLiteral("lint.missing_table_alias_multi_join"),
       "多表 JOIN 中存在未设置别名的表，建议补充别名并限定字段归属。"},
      {QStringLiteral("lint.deep_subquery_nesting"),
       "子查询嵌套层级过深，建议拆分为 CTE（WITH）提升可读性与可维护性。"},
      {QStringLiteral("lint.case_without_else"),
       "CASE 表达式缺少 ELSE 分支，未匹配任何分支时将隐式返回 NULL。"},
      {QStringLiteral("lint.having_without_group_by"),
       "HAVING 通常应搭配 GROUP BY 使用，过滤明细行请优先使用 WHERE。"},
      {QStringLiteral("lint.redundant_distinct_with_group_by"),
       "已存在 GROUP BY 时再使用 DISTINCT 往往属于冗余去重。"},
      {QStringLiteral("lint.mixed_order_by_direction"),
       "ORDER BY 混合使用 ASC/DESC 可能导致某些复合索引无法直接消除排序。"},
      {QStringLiteral("lint.negated_like_pattern"),
       "NOT LIKE 通常无法利用常规索引加速匹配。"},
      {QStringLiteral("lint.empty_string_comparison"),
       "空字符串 '' 与 NULL 的比较在不同数据库方言（如 Oracle/达梦 vs PG/MySQL）行为存在差异。"},
      {QStringLiteral("lint.select_for_update_without_where"),
       "SELECT ... FOR UPDATE 缺少 WHERE 条件，可能锁定整张表。"},
      {QStringLiteral("lint.truncate_table_statement"),
       "包含 TRUNCATE TABLE 清空全表操作，执行前请务必核实目标表与环境。"},
      {QStringLiteral("lint.delete_all_via_where_true"),
       "WHERE 条件恒真（如 WHERE 1=1），实际上会更新或删除全表记录。"},
      {QStringLiteral("lint.redundant_parentheses_predicate"),
       "条件表达式外层存在冗余的双重括号。"},
      {QStringLiteral("lint.offset_without_order_by"),
       "使用了 LIMIT/OFFSET 分页但未指定 ORDER BY，返回行顺序可能不稳定。"},
      {QStringLiteral("lint.proc_unused_variable"),
       "过程体中声明了未使用的局部变量。"},
      {QStringLiteral("lint.proc_uninitialized_variable"),
       "过程体中读取了可能尚未赋值的局部变量。"},
      {QStringLiteral("lint.proc_unreachable_code"),
       "控制流（如 RETURN/EXIT 后）存在不可达的过程语句。"},
      {QStringLiteral("lint.proc_unclosed_cursor"),
       "已打开的显式游标在路径退出前未关闭（缺少 CLOSE）。"},
      {QStringLiteral("lint.proc_variable_column_shadowing"),
       "过程局部变量与 SQL 引用的表字段重名，可能导致列解析被变量遮蔽。"},
      {QStringLiteral("lint.proc_select_into_no_handler"),
       "过程体中的 SELECT INTO 未见 EXCEPTION/NO_DATA_FOUND 异常处理分支。"},
      {QStringLiteral("lint.proc_commit_in_loop"),
       "在循环体内执行 COMMIT，可能破坏事务原子性或引发快照过旧/游标失效。"},
      {QStringLiteral("lint.left_join_right_filter"),
       "WHERE 对 LEFT JOIN 右表使用了排空过滤条件，可能导致外连接退化为内连接。"},
      {QStringLiteral("lint.where_aggregate_function"),
       "WHERE 子句中不能直接使用聚合函数（如 COUNT/SUM/AVG/MIN/MAX），请改用 HAVING。"},
      {QStringLiteral("lint.cross_join_with_on"),
       "CROSS JOIN 不应包含 ON 连接条件，请改用 INNER JOIN。"},
      {QStringLiteral("lint.fullwidth_punctuation"),
       "检测到字符串或注释之外存在全角标点符号，建议替换为英文半角标点。"},
      {QStringLiteral("lint.missing_statement_semicolon"),
       "与上一条语句之间缺少分号“;”，执行时将与上一条合并为同一批语句发送；建议补充“;”。"},
      {QStringLiteral("lint.implicit_alias_missing_comma"),
       "隐式别名与当前表中的真实字段名重名，可能漏写了逗号“,”。"},
      {QStringLiteral("lint.ambiguous_and_or_precedence"),
       "AND 与 OR 混用时缺少显式括号，易因优先级误判导致筛选条件偏差。"},
      {QStringLiteral("lint.in_list_contains_null"),
       "IN / NOT IN 常量列表包含 NULL，可能导致 NOT IN 恒无结果或 NULL 匹配失效。"},
      {QStringLiteral("lint.between_trap"),
       "BETWEEN 存在上下界反转或日期时间右边界漏尾数风险。"},
      {QStringLiteral("lint.coalesce_constant_short_circuit"),
       "COALESCE / IFNULL / NVL 前置非空常量会导致后续表达式永远不会生效。"},
      {QStringLiteral("lint.like_without_wildcard"),
       "LIKE 模式不包含 '%' 或 '_' 通配符，可改写为等值比较。"},
      {QStringLiteral("lint.sqlserver_non_unicode_literal"),
       "SQL Server 中与 NCHAR / NVARCHAR 字段交互的非 ASCII 字符串建议添加 N'...' 前缀，避免乱码或隐式转换。"},
      {QStringLiteral("lint.sqlserver_top_without_order_by"),
       "TOP 查询缺少 ORDER BY，返回行顺序不确定。"},
      {QStringLiteral("lint.sqlserver_nolock_hint"),
       "使用了 NOLOCK / READUNCOMMITTED 提示，可能读取到脏数据、重复行或漏行。"},
      {QStringLiteral("lint.oracle_rownum_with_order_by"),
       "ROWNUM 与 ORDER BY 同层混用会先截断行再排序，建议改用子查询或 FETCH FIRST。"},
      {QStringLiteral("lint.oracle_to_date_without_format"),
       "TO_DATE / TO_TIMESTAMP 缺少格式掩码，结果强依赖会话 NLS 设置。"},
      {QStringLiteral("lint.mysql_utf8_charset"),
       "MySQL 字符集 utf8 实际为 utf8mb3，不支持 Emoji 等四字节字符，建议改为 utf8mb4。"},
      {QStringLiteral("lint.dml_limit_without_order_by"),
       "带 LIMIT 的 UPDATE / DELETE 缺少 ORDER BY，修改/删除的行顺序不确定。"},
      {QStringLiteral("lint.pg_create_index_without_concurrently"),
       "PostgreSQL CREATE INDEX 未指定 CONCURRENTLY，大表建索引会阻塞写入。"},
      {QStringLiteral("lint.order_by_random"),
       "ORDER BY 随机函数会触发全表扫描与排序，大表查询性能风险高。"},
      {QStringLiteral("lint.natural_join"),
       "NATURAL JOIN 会按同名字段隐式关联，表结构变更后易产生静默错误。"},
      {QStringLiteral("lint.float_equality_comparison"),
       "浮点类型（FLOAT / DOUBLE）直接进行等值或不等值比较存在精度误差风险。"},
      {QStringLiteral("lint.duplicate_case_when"),
       "CASE 表达式中存在重复的 WHEN 条件，后续重复分支不可达。"},
      {QStringLiteral("lint.alter_add_not_null_without_default"),
       "ALTER TABLE 添加 NOT NULL 列时未指定默认值或自增/生成表达式，非空表执行可能失败。"},
      {QStringLiteral("lint.select_without_where_or_limit"),
       "顶层 SELECT 缺少 WHERE / HAVING 或行数量限制，可能返回全表数据。"},
      {QStringLiteral("lint.unused_cte_or_subquery_column"),
       "CTE 或子查询中定义的该字段未在外部查询中使用，可移除以简化查询。"},
  };
  if (const auto it = kRuleMessages.constFind(ruleId.trimmed()); it != kRuleMessages.constEnd())
    return quesail::trText(QString::fromUtf8(it.value()));
  return rawMessage;
}

QString localizeSqlQuickFixTitle(const QString &fixId, const QString &rawTitle) {
  const QString id = fixId.trimmed();
  if (id == QLatin1String("fix.replace_fullwidth_punctuation"))
    return quesail::trText(QStringLiteral("替换为英文半角标点"));
  if (id == QLatin1String("fix.insert_statement_semicolon"))
    return quesail::trText(QStringLiteral("在上一条语句末尾补充分号“;”"));
  if (id == QLatin1String("fix.insert_missing_comma"))
    return quesail::trText(QStringLiteral("补充遗漏的逗号“,”"));
  if (id == QLatin1String("fix.parenthesize_and_in_or"))
    return quesail::trText(QStringLiteral("为 AND 条件补充括号"));
  if (id == QLatin1String("fix.remove_null_from_in_list"))
    return quesail::trText(QStringLiteral("从 IN 列表中移除 NULL"));
  if (id == QLatin1String("fix.swap_between_bounds"))
    return quesail::trText(QStringLiteral("交换 BETWEEN 上下界"));
  if (id == QLatin1String("fix.rewrite_between_half_open"))
    return quesail::trText(QStringLiteral("改写为左闭右开时间范围 (>= AND <)"));
  if (id == QLatin1String("fix.swap_coalesce_args"))
    return quesail::trText(QStringLiteral("交换参数顺序"));
  if (id == QLatin1String("fix.like_to_equals"))
    return quesail::trText(QStringLiteral("将 LIKE 改写为等值比较"));
  if (id == QLatin1String("fix.prefix_unicode_n"))
    return quesail::trText(QStringLiteral("补充 Unicode 字符串前缀 N"));
  if (id == QLatin1String("fix.charset_utf8_to_utf8mb4"))
    return quesail::trText(QStringLiteral("将字符集 utf8 替换为 utf8mb4"));
  if (id == QLatin1String("fix.add_index_concurrently"))
    return quesail::trText(QStringLiteral("补充 CONCURRENTLY 避免阻塞写入"));
  if (id == QLatin1String("fix.remove_unused_output_column"))
    return quesail::trText(QStringLiteral("移除未使用的输出字段"));
  if (id == QLatin1String("fix.cross_join_to_inner_join"))
    return quesail::trText(QStringLiteral("将 CROSS JOIN 改为 INNER JOIN"));
  if (id == QLatin1String("fix.left_join_to_inner_join"))
    return quesail::trText(QStringLiteral("将 LEFT JOIN 改为 INNER JOIN"));
  if (id == QLatin1String("fix.did_you_mean")) {
    const QString quoted = extractFirstSingleQuoted(rawTitle);
    if (!quoted.isEmpty())
      return quesail::trText(QStringLiteral("替换为 %1")).arg(quoted);
    return quesail::trText(QStringLiteral("替换为建议名称"));
  }
  if (id == QLatin1String("fix.qualify_column") || id == QLatin1String("fix.qualify_columns"))
    return quesail::trText(QStringLiteral("为字段补充表/别名限定"));
  if (id == QLatin1String("fix.add_group_by")) {
    const QString quoted = extractFirstSingleQuoted(rawTitle);
    if (!quoted.isEmpty())
      return quesail::trText(QStringLiteral("将 %1 加入 GROUP BY")).arg(quoted);
    if (rawTitle.startsWith(QLatin1String("Add GROUP BY ")))
      return quesail::trText(QStringLiteral("添加 %1")).arg(rawTitle.mid(4));
    return quesail::trText(QStringLiteral("补全 GROUP BY 字段"));
  }
  if (id == QLatin1String("fix.rename_duplicate_alias"))
    return quesail::trText(QStringLiteral("重命名重复别名"));
  if (id == QLatin1String("fix.expand_star") || id == QLatin1String("fix.expand_star_from_catalog"))
    return quesail::trText(QStringLiteral("将 * 展开为显式字段列表"));
  if (id == QLatin1String("fix.extract_subquery_to_cte")) {
    const QString quoted = extractFirstSingleQuoted(rawTitle);
    if (!quoted.isEmpty())
      return quesail::trText(QStringLiteral("提取子查询为 CTE %1")).arg(quoted);
    return quesail::trText(QStringLiteral("提取子查询为 CTE"));
  }
  if (id == QLatin1String("fix.inline_cte")) {
    const QString quoted = extractFirstSingleQuoted(rawTitle);
    if (!quoted.isEmpty())
      return quesail::trText(QStringLiteral("内联单次引用 CTE %1")).arg(quoted);
    return quesail::trText(QStringLiteral("内联单次引用 CTE"));
  }
  if (id == QLatin1String("fix.in_list_to_or_chain")) {
    return rawTitle.contains(QLatin1String("NOT IN"))
               ? quesail::trText(QStringLiteral("将 NOT IN 列表转换为 AND 条件链"))
               : quesail::trText(QStringLiteral("将 IN 列表转换为 OR 条件链"));
  }
  if (id == QLatin1String("fix.or_chain_to_in_list"))
    return quesail::trText(QStringLiteral("将 OR 等值链折叠为 IN 列表"));
  if (id == QLatin1String("fix.case_is_null_to_coalesce"))
    return quesail::trText(QStringLiteral("将 CASE IS NULL 简化为 COALESCE"));
  if (id == QLatin1String("fix.distinct_to_group_by"))
    return quesail::trText(QStringLiteral("将 SELECT DISTINCT 转换为 GROUP BY"));
  if (id == QLatin1String("fix.comma_join_to_inner_join"))
    return quesail::trText(QStringLiteral("将隐式逗号连接改写为显式 JOIN"));
  if (id == QLatin1String("fix.sargable_year_predicate"))
    return quesail::trText(QStringLiteral("将 YEAR() 改写为可走索引的范围条件"));
  if (id == QLatin1String("fix.not_in_to_not_exists"))
    return quesail::trText(QStringLiteral("将 NOT IN 子查询改写为 NOT EXISTS"));
  if (id == QLatin1String("refactor.extract_cte"))
    return quesail::trText(QStringLiteral("提取选中子查询为 CTE"));
  if (id == QLatin1String("refactor.inline_cte"))
    return quesail::trText(QStringLiteral("内联 CTE"));
  if (id == QLatin1String("refactor.qualify_columns"))
    return quesail::trText(QStringLiteral("补全列限定符"));
  if (id == QLatin1String("refactor.implicit_join_to_explicit"))
    return quesail::trText(QStringLiteral("将隐式连接转换为显式 JOIN"));
  if (id == QLatin1String("refactor.in_to_exists"))
    return quesail::trText(QStringLiteral("将 IN 子查询转换为 EXISTS"));
  if (id == QLatin1String("refactor.safe_rename"))
    return quesail::trText(QStringLiteral("安全重命名符号"));
  return rawTitle;
}

} // namespace quesail::desktop
