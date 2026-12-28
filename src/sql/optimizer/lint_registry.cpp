#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include <cctype>
#include <optional>
#include <string>

namespace quesail::sql::optimizer {
namespace {

std::string lowerFoldRegistry(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

} // namespace

std::optional<std::string> formatColumnLineage(const compiler::ModelStatement &stmt,
                                               std::size_t projectionIndex,
                                               const compiler::ModelProgram &program) {
  if (projectionIndex >= stmt.projections.size()) return std::nullopt;
  const auto plan = buildLogicalPlan(program);
  if (!plan.root || plan.nodes.empty()) return std::nullopt;

  RelId targetRel = plan.root;
  for (std::size_t i = plan.nodes.size(); i > 1;) {
    --i;
    if (plan.nodes[i].query == stmt.id && plan.nodes[i].kind != RelKind::Scan) {
      targetRel = static_cast<RelId>(i);
      break;
    }
  }

  RelMetadataQuery mq(plan);
  const auto *lineage = mq.columnOrigins(targetRel, projectionIndex);
  if (!lineage || lineage->origins.empty()) return std::nullopt;

  std::string out = "source: ";
  for (std::size_t i = 0; i < lineage->origins.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &o = lineage->origins[i];
    if (!o.schema.empty()) out += o.schema + ".";
    if (!o.table.empty()) out += o.table + ".";
    out += o.column;
    if (o.derived) out += " (derived)";
  }
  return out;
}

LintRuleRegistry::LintRuleRegistry() {
  rules_ = {
      {"lint.dml_without_where", "QSQL001", "UPDATE/DELETE without WHERE",
       "Detect UPDATE or DELETE statements lacking a WHERE predicate.", LintCategory::Safety,
       LintSeverity::Warning, false},
      {"lint.select_star", "QSQL002", "Avoid SELECT *",
       "Prefer explicit column projections in persistent SQL queries.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.constant_filter", "QSQL003", "Constant or contradictory filter",
       "Detect WHERE predicates that fold to a constant boolean expression.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.or_chain_to_in", "QSQL004", "OR equality chain to IN",
       "Suggest replacing long equality OR chains on one column with IN (...).",
       LintCategory::Style, LintSeverity::Info, true},
      {"lint.non_sargable_predicate", "QSQL005", "Non-SARGable predicate",
       "Detect function calls wrapping indexed columns in WHERE predicates.",
       LintCategory::Performance, LintSeverity::Warning, true},
      {"lint.null_comparison", "QSQL006", "Comparison against NULL",
       "Replace = NULL / <> NULL with IS NULL / IS NOT NULL.", LintCategory::Correctness,
       LintSeverity::Warning, true},
      {"lint.leading_wildcard_like", "QSQL007", "Leading wildcard LIKE",
       "Warn on LIKE '%...' patterns that prevent B-tree index range scans.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.implicit_type_conversion", "QSQL008", "Implicit type conversion",
       "Warn when string columns are compared to unquoted numeric literals.",
       LintCategory::Performance, LintSeverity::Warning, true},
      {"lint.index_prefix_mismatch", "QSQL009", "Index prefix mismatch",
       "Warn when predicates skip leading key columns of catalog indexes.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.deep_offset_pagination", "QSQL010", "Deep OFFSET pagination",
       "Warn when large OFFSET values may cause expensive row skips.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.group_by_non_aggregated", "QSQL011", "Missing GROUP BY column",
       "Warn when non-aggregated SELECT expressions are omitted from GROUP BY.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.cross_join_implicit", "QSQL012", "Implicit Cartesian join",
       "Warn on multi-table joins missing ON or USING join conditions.", LintCategory::Safety,
       LintSeverity::Warning, false},
      {"lint.unused_cte", "QSQL013", "Unused CTE definition",
       "Detect WITH CTEs that are never referenced by downstream queries.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.order_by_ordinal", "QSQL014", "ORDER BY ordinal position",
       "Prefer explicit column names over ordinal integers in ORDER BY.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.insert_without_column_list", "QSQL015", "INSERT without column list",
       "Recommend explicit column lists in INSERT statements.", LintCategory::Maintainability,
       LintSeverity::Hint, true},
      {"lint.insert_column_value_mismatch", "QSQL016", "INSERT column/value arity mismatch",
       "Detect mismatched target column and VALUES tuple counts in INSERT.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.distinct_order_by_mismatch", "QSQL017", "DISTINCT ORDER BY mismatch",
       "Detect ORDER BY expressions outside SELECT DISTINCT output list.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.duplicate_projection_alias", "QSQL018", "Duplicate projection name",
       "Detect duplicate output column names or aliases in SELECT lists.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.union_branch_arity_mismatch", "QSQL019", "Set operation arity mismatch",
       "Detect UNION / INTERSECT / EXCEPT branches returning different column counts.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.not_in_subquery", "QSQL020", "NOT IN nullable subquery hazard",
       "Warn when NOT IN (SELECT ...) can silently evaluate empty on NULL values.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.implicit_comma_join", "QSQL021", "Implicit comma join",
       "Prefer explicit JOIN ... ON over comma-separated FROM tables.", LintCategory::Style,
       LintSeverity::Info, true},
      {"lint.self_comparison", "QSQL022", "Self comparison predicate",
       "Detect comparisons comparing a column against itself.", LintCategory::Correctness,
       LintSeverity::Warning, false},
      {"lint.group_by_ordinal", "QSQL023", "GROUP BY ordinal position",
       "Prefer explicit column names over ordinal integers in GROUP BY.",
       LintCategory::Maintainability, LintSeverity::Info, false},
      {"lint.large_in_list", "QSQL024", "Large IN literal list",
       "Suggest replacing very long IN (...) literal lists with a JOIN or temp table.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.union_without_all", "QSQL025", "UNION without ALL",
       "Suggest UNION ALL when duplicate elimination is unnecessary.",
       LintCategory::Performance, LintSeverity::Hint, false},
      {"lint.count_const_literal", "QSQL026", "COUNT with constant literal",
       "Prefer COUNT(*) over COUNT(1) or constant literals.", LintCategory::Style,
       LintSeverity::Hint, false},
      {"lint.unbounded_order_by", "QSQL027", "Unbounded subquery ORDER BY",
       "Detect ORDER BY inside subqueries/CTEs without LIMIT/FETCH.",
       LintCategory::Performance, LintSeverity::Hint, false},
      {"lint.missing_table_alias_multi_join", "QSQL028", "Unaliased table in multi-table join",
       "Encourage explicit short aliases when joining multiple relations.", LintCategory::Style,
       LintSeverity::Hint, false},
      {"lint.deep_subquery_nesting", "QSQL029", "Deep subquery nesting",
       "Suggest extracting CTEs when subqueries nest >= 3 levels.",
       LintCategory::Maintainability, LintSeverity::Info, false},
      {"lint.case_without_else", "QSQL030", "CASE expression without ELSE",
       "Highlight CASE expressions lacking an explicit ELSE fallback.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.having_without_group_by", "QSQL031", "HAVING without GROUP BY",
       "Warn when HAVING filters are used without GROUP BY.", LintCategory::Correctness,
       LintSeverity::Warning, false},
      {"lint.redundant_distinct_with_group_by", "QSQL032", "DISTINCT with GROUP BY",
       "Detect redundant SELECT DISTINCT combined with GROUP BY.", LintCategory::Performance,
       LintSeverity::Info, false},
      {"lint.mixed_order_by_direction", "QSQL033", "Mixed ORDER BY directions",
       "Recommend explicit ASC/DESC when mixing sorted directions.", LintCategory::Style,
       LintSeverity::Hint, false},
      {"lint.negated_like_pattern", "QSQL034", "Negated LIKE pattern",
       "Highlight NOT LIKE predicates that bypass index scans.", LintCategory::Performance,
       LintSeverity::Hint, false},
      {"lint.empty_string_comparison", "QSQL035", "Empty string comparison portability",
       "Flag '' comparisons that behave differently on Oracle vs ANSI SQL.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.select_for_update_without_where", "QSQL036", "SELECT FOR UPDATE without WHERE",
       "Warn on locking scans lacking a WHERE filter.", LintCategory::Safety,
       LintSeverity::Warning, false},
      {"lint.truncate_table_statement", "QSQL037", "Destructive TRUNCATE TABLE",
       "Highlight non-transactional or irreversible TRUNCATE TABLE statements.",
       LintCategory::Safety, LintSeverity::Info, false},
      {"lint.delete_all_via_where_true", "QSQL038", "Trivially true DELETE/UPDATE WHERE",
       "Warn when UPDATE/DELETE uses a constant true WHERE condition such as 1 = 1.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.redundant_parentheses_predicate", "QSQL039", "Redundant double parentheses",
       "Highlight redundant '((...))' grouping.", LintCategory::Style, LintSeverity::Hint, false},
      {"lint.offset_without_order_by", "QSQL040", "LIMIT/OFFSET without ORDER BY",
       "Flag non-deterministic LIMIT/OFFSET pagination lacking ORDER BY.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.proc_unused_variable", "QSQL041", "Unused procedural local variable",
       "Detect declared procedural local variables that are never read in the routine body.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.proc_uninitialized_variable", "QSQL042", "Read of uninitialized procedural variable",
       "Warn when a procedural local variable without default initializer is read before definite assignment.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_unreachable_code", "QSQL043", "Unreachable procedural statement",
       "Warn on statements appearing after an unconditional RETURN, RAISE, or LEAVE.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_unclosed_cursor", "QSQL044", "Unclosed procedural cursor",
       "Warn when an opened procedural cursor has no matching CLOSE statement.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.proc_variable_column_shadowing", "QSQL045", "Procedural variable shadows table column",
       "Warn when an unqualified name inside procedural SQL matches both a local variable/parameter and a referenced table column.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_select_into_no_handler", "QSQL046", "SELECT INTO without EXCEPTION handler",
       "Highlight Oracle/PLpgSQL SELECT INTO statements that lack an enclosing EXCEPTION handler.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.proc_commit_in_loop", "QSQL047", "COMMIT inside procedural loop",
       "Warn when COMMIT is executed repeatedly inside a procedural loop.",
       LintCategory::Performance, LintSeverity::Warning, false},
      {"lint.proc_constant_condition", "QSQL048", "Constant procedural branch condition",
       "Detect IF/ELSIF/WHILE conditions in procedural SQL that fold to a constant boolean via Rex simplification.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.optimizer_rewrite_available", "QSQL049", "Optimizer relational rewrite available",
       "Offer one-click SQL rewrites backed by the relational optimizer (scalar subquery unnesting, OR subquery decorrelation).",
       LintCategory::Performance, LintSeverity::Hint, true},
      {"lint.left_join_right_filter", "QSQL050", "LEFT JOIN right-table filter in WHERE",
       "Detect non-NULL-preserving WHERE predicates on LEFT JOIN right-hand tables that collapse the outer join into an inner join.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.where_aggregate_function", "QSQL051", "Aggregate function in WHERE clause",
       "Detect aggregate functions (COUNT/SUM/AVG/MIN/MAX) used directly inside WHERE instead of HAVING.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.cross_join_with_on", "QSQL052", "CROSS JOIN with ON clause",
       "Detect CROSS JOIN followed by an ON join predicate.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.fullwidth_punctuation", "QSQL053", "Full-width punctuation in SQL",
       "Detect full-width punctuation copied outside string literals or comments and offer one-click ASCII replacement.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.proc_rbar_cursor_loop", "QSQL054", "RBAR cursor loop candidate for set rewrite",
       "Detect row-by-row DML inside cursor loops without COMMIT/ROLLBACK and suggest set-based MERGE/UPDATE rewrites.",
       LintCategory::Performance, LintSeverity::Warning, false},
      {"lint.proc_dynamic_sql_taint", "QSQL055", "Unsanitized dynamic SQL taint risk",
       "Detect routine parameters flowing unsanitized into EXECUTE IMMEDIATE / EXEC / PREPARE ... FROM dynamic SQL sinks.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.missing_statement_semicolon", "QSQL056", "Missing statement terminator semicolon",
       "Highlight consecutive top-level statements without a ';' separator that will execute in the same batch.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.implicit_alias_missing_comma", "QSQL057", "Implicit alias matches table column (possible missing comma)",
       "Detect SELECT projections where an implicit alias matches a real column name from the referenced tables.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.ambiguous_and_or_precedence", "QSQL058", "Ambiguous AND/OR operator precedence",
       "Warn when AND and OR are mixed without explicit parentheses.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.in_list_contains_null", "QSQL059", "IN / NOT IN literal list contains NULL",
       "Warn when literal IN or NOT IN lists include NULL, which can cause empty results or dead comparisons.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.between_trap", "QSQL060", "BETWEEN reversed bounds or datetime upper-bound trap",
       "Detect inverted BETWEEN bounds or date-only upper bounds on timestamp/datetime columns.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.coalesce_constant_short_circuit", "QSQL061", "COALESCE/IFNULL/NVL short-circuited by constant",
       "Warn when a non-NULL literal precedes another expression in COALESCE, IFNULL, or NVL.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.like_without_wildcard", "QSQL062", "LIKE pattern without wildcards",
       "Suggest replacing LIKE/NOT LIKE without '%' or '_' wildcards with '=' or '<>'.",
       LintCategory::Style, LintSeverity::Hint, true},
      {"lint.sqlserver_non_unicode_literal", "QSQL063", "SQL Server non-Unicode literal for NCHAR/NVARCHAR",
       "Warn when a non-ASCII string literal without N'...' prefix is compared with or assigned to a national character column.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.sqlserver_top_without_order_by", "QSQL064", "SQL Server TOP without ORDER BY",
       "Flag TOP queries lacking ORDER BY whose returned rows are nondeterministic.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.sqlserver_nolock_hint", "QSQL065", "SQL Server NOLOCK / READUNCOMMITTED hint",
       "Highlight NOLOCK or READUNCOMMITTED hints that may read dirty, duplicate, or missing rows.",
       LintCategory::Safety, LintSeverity::Hint, false},
      {"lint.oracle_rownum_with_order_by", "QSQL066", "Oracle ROWNUM mixed with ORDER BY",
       "Warn when ROWNUM filters share a query block with ORDER BY, slicing rows before sorting.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.oracle_to_date_without_format", "QSQL067", "Oracle TO_DATE/TO_TIMESTAMP without format mask",
       "Warn when TO_DATE or TO_TIMESTAMP relies on session NLS format settings.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.mysql_utf8_charset", "QSQL068", "MySQL utf8 (utf8mb3) charset",
       "Recommend utf8mb4 instead of legacy utf8/utf8mb3 in MySQL-family DDL.",
       LintCategory::Maintainability, LintSeverity::Info, true},
      {"lint.dml_limit_without_order_by", "QSQL069", "UPDATE/DELETE LIMIT without ORDER BY",
       "Warn when bounded UPDATE/DELETE lacks ORDER BY, causing nondeterministic row selection.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.pg_create_index_without_concurrently", "QSQL070", "PostgreSQL CREATE INDEX without CONCURRENTLY",
       "Suggest CONCURRENTLY on CREATE INDEX to avoid blocking writes on large production tables.",
       LintCategory::Safety, LintSeverity::Hint, true},
      {"lint.mariadb_table_without_pk", "QSQL071", "MariaDB table without PRIMARY KEY",
       "Warn when CREATE TABLE in MariaDB lacks a PRIMARY KEY, which breaks Galera Cluster replication and slows InnoDB.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.mariadb_myisam_engine", "QSQL072", "MariaDB ENGINE=MyISAM usage",
       "Warn on ENGINE=MyISAM in MariaDB; prefer transactional InnoDB or crash-safe Aria.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.mariadb_analyze_eits", "QSQL073", "Suggest MariaDB EITS ANALYZE",
       "Suggest adding PERSISTENT FOR ALL to ANALYZE TABLE in MariaDB to collect Engine-Independent Table Statistics.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.doris_select_star_columnar", "QSQL074", "Doris SELECT * columnar scan",
       "Warn when SELECT * on a Doris columnar table lacks a LIMIT clause.",
       LintCategory::Performance, LintSeverity::Warning, false},
      {"lint.doris_leading_wildcard_inverted_index", "QSQL075", "Doris LIKE leading wildcard",
       "Recommend Doris INVERTED INDEX with MATCH_ANY/MATCH_ALL for leading-wildcard LIKE patterns.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.doris_prefix_index_miss", "QSQL076", "Doris short-key prefix index miss",
       "Warn when WHERE predicates on a Doris table skip the leading key column of its prefix index.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.doris_unbounded_order_by", "QSQL077", "Doris unbounded top-level ORDER BY",
       "Warn when top-level ORDER BY lacks LIMIT, causing full distributed sort across BE/FE nodes.",
       LintCategory::Performance, LintSeverity::Warning, false},
      {"lint.doris_ddl_layout_warning", "QSQL078", "Doris table key/bucket layout",
       "Warn on overly wide KEY (>8 columns) or BUCKETS 1 on HASH-distributed Doris tables.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.order_by_random", "QSQL079", "ORDER BY random function",
       "Warn when ORDER BY RAND()/RANDOM()/NEWID()/DBMS_RANDOM.VALUE forces a full scan and sort.",
       LintCategory::Performance, LintSeverity::Warning, false},
      {"lint.natural_join", "QSQL080", "NATURAL JOIN usage",
       "Warn on NATURAL JOIN because implicit column matching breaks silently when schemas evolve.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.float_equality_comparison", "QSQL081", "Floating-point equality comparison",
       "Warn when FLOAT/DOUBLE expressions are compared directly with '=', '<>', or '!='.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.duplicate_case_when", "QSQL082", "Duplicate CASE WHEN condition",
       "Warn when a CASE expression repeats an identical WHEN condition, making later branches unreachable.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.alter_add_not_null_without_default", "QSQL083", "ALTER TABLE ADD NOT NULL without DEFAULT",
       "Warn when adding a NOT NULL column without a DEFAULT or auto-generated value.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.select_without_where_or_limit", "QSQL084", "SELECT without WHERE or row limit",
       "Opt-in hint for top-level SELECT queries reading tables without WHERE, HAVING, or LIMIT/TOP/FETCH.",
       LintCategory::Performance, LintSeverity::Off, false},
      {"lint.unused_cte_or_subquery_column", "QSQL085", "Unused CTE or subquery output column",
       "Highlight output columns defined in a CTE or derived subquery that are never referenced by outer queries.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
  };
}

LintRuleRegistry &LintRuleRegistry::instance() {
  static LintRuleRegistry registry;
  return registry;
}

std::vector<LintRuleDescriptor> LintRuleRegistry::allRules() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return rules_;
}

std::optional<LintRuleDescriptor> LintRuleRegistry::findRule(std::string_view idOrCode) const {
  const std::string needle = lowerFoldRegistry(std::string(idOrCode));
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto &r : rules_) {
    if (lowerFoldRegistry(r.id) == needle || lowerFoldRegistry(r.code) == needle) {
      return r;
    }
  }
  return std::nullopt;
}

void LintRuleRegistry::registerRule(LintRuleDescriptor descriptor) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string needle = lowerFoldRegistry(descriptor.id);
  for (auto &r : rules_) {
    if (lowerFoldRegistry(r.id) == needle) {
      r = std::move(descriptor);
      return;
    }
  }
  rules_.push_back(std::move(descriptor));
}

std::optional<LintOptions> LintOptions::parseJsonConfig(std::string_view jsonText,
                                                      std::string *errorOut) {
  return parseLintRulePack(jsonText, errorOut);
}

std::optional<LintOptions> LintOptions::parseConfig(std::string_view configText,
                                                  std::string *errorOut) {
  return parseLintRulePack(configText, errorOut);
}

} // namespace quesail::sql::optimizer
