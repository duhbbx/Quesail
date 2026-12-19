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

std::optional<LintSeverity> parseSeverityString(std::string_view text) {
  const std::string low = lowerFoldRegistry(std::string(text));
  if (low == "off" || low == "none" || low == "disabled" || low == "false") return LintSeverity::Off;
  if (low == "hint") return LintSeverity::Hint;
  if (low == "info" || low == "information") return LintSeverity::Info;
  if (low == "warn" || low == "warning") return LintSeverity::Warning;
  if (low == "error" || low == "err") return LintSeverity::Error;
  return std::nullopt;
}

class MiniJsonReader {
public:
  explicit MiniJsonReader(std::string_view src) : src_(src) {}

  bool skipWs() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
      ++pos_;
    }
    return pos_ < src_.size();
  }

  bool eof() {
    skipWs();
    return pos_ >= src_.size();
  }

  bool consume(char ch) {
    if (!skipWs() || src_[pos_] != ch) return false;
    ++pos_;
    return true;
  }

  char peek() { return skipWs() ? src_[pos_] : '\0'; }

  bool readString(std::string &out) {
    if (!consume('"')) return false;
    out.clear();
    while (pos_ < src_.size()) {
      const char c = src_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= src_.size()) return false;
        const char esc = src_[pos_++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(esc); break;
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }

  bool readBool(bool &out) {
    skipWs();
    if (src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out = true;
      return true;
    }
    if (src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out = false;
      return true;
    }
    return false;
  }

  bool readUInt(std::size_t &out) {
    if (!skipWs() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) return false;
    std::size_t v = 0;
    while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
      const std::size_t d = static_cast<std::size_t>(src_[pos_] - '0');
      if (v > (std::size_t(-1) - d) / 10) return false;
      v = v * 10 + d;
      ++pos_;
    }
    out = v;
    return true;
  }

  bool skipValue(int depth = 0) {
    if (depth > 32) return false;
    const char c = peek();
    if (c == '"') {
      std::string dummy;
      return readString(dummy);
    }
    if (c == 't' || c == 'f') {
      bool b = false;
      return readBool(b);
    }
    if (c == 'n' && src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return true;
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      if (src_[pos_] == '-') ++pos_;
      if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) return false;
      while (pos_ < src_.size() &&
             (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
              src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-'))
        ++pos_;
      return true;
    }
    if (c == '[') {
      ++pos_;
      if (consume(']')) return true;
      for (;;) {
        if (!skipValue(depth + 1)) return false;
        if (consume(']')) return true;
        if (!consume(',')) return false;
      }
    }
    if (c == '{') {
      ++pos_;
      if (consume('}')) return true;
      for (;;) {
        std::string k;
        if (!readString(k) || !consume(':') || !skipValue(depth + 1)) return false;
        if (consume('}')) return true;
        if (!consume(',')) return false;
      }
    }
    return false;
  }

private:
  std::string_view src_;
  std::size_t pos_ = 0;
};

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
  auto fail = [&](std::string msg) -> std::optional<LintOptions> {
    if (errorOut) *errorOut = std::move(msg);
    return std::nullopt;
  };

  MiniJsonReader reader(jsonText);
  if (!reader.consume('{')) return fail("expected JSON object for SQL lint config");

  LintOptions opts;
  if (reader.consume('}')) {
    if (!reader.eof()) return fail("unexpected trailing content after JSON object");
    return opts;
  }

  for (;;) {
    std::string key;
    if (!reader.readString(key) || !reader.consume(':')) {
      return fail("expected JSON property name and ':'");
    }
    if (key == "enabled") {
      if (!reader.readBool(opts.enabled)) return fail("'enabled' must be a boolean");
    } else if (key == "respectInlineSuppressions") {
      if (!reader.readBool(opts.respectInlineSuppressions)) {
        return fail("'respectInlineSuppressions' must be a boolean");
      }
    } else if (key == "maxDiagnostics") {
      std::size_t n = 0;
      if (!reader.readUInt(n)) return fail("'maxDiagnostics' must be a non-negative integer");
      opts.maxDiagnostics = n;
    } else if (key == "disabledRules") {
      if (!reader.consume('[')) return fail("'disabledRules' must be a string array");
      if (!reader.consume(']')) {
        for (;;) {
          std::string ruleName;
          if (!reader.readString(ruleName)) return fail("'disabledRules' elements must be strings");
          if (!ruleName.empty()) opts.disabledRules.insert(ruleName);
          if (reader.consume(']')) break;
          if (!reader.consume(',')) return fail("expected ',' or ']' in 'disabledRules'");
        }
      }
    } else if (key == "rules") {
      if (!reader.consume('{')) return fail("'rules' must be a JSON object");
      if (!reader.consume('}')) {
        for (;;) {
          std::string ruleKey, sevStr;
          if (!reader.readString(ruleKey) || !reader.consume(':') || !reader.readString(sevStr)) {
            return fail("'rules' entries must map rule ID/code strings to severity strings");
          }
          const auto sev = parseSeverityString(sevStr);
          if (!sev) return fail("unknown lint severity '" + sevStr + "' for rule '" + ruleKey + "'");
          opts.ruleSeverities[ruleKey] = *sev;
          if (reader.consume('}')) break;
          if (!reader.consume(',')) return fail("expected ',' or '}' in 'rules'");
        }
      }
    } else if (LintRuleRegistry::instance().findRule(key)) {
      std::string sevStr;
      if (!reader.readString(sevStr)) return fail("severity override for '" + key + "' must be a string");
      const auto sev = parseSeverityString(sevStr);
      if (!sev) return fail("unknown lint severity '" + sevStr + "' for rule '" + key + "'");
      opts.ruleSeverities[key] = *sev;
    } else {
      if (!reader.skipValue()) return fail("invalid value for property '" + key + "'");
    }

    if (reader.consume('}')) break;
    if (!reader.consume(',')) return fail("expected ',' or '}' in JSON object");
  }

  if (!reader.eof()) return fail("unexpected trailing content after JSON object");
  return opts;
}

} // namespace quesail::sql::optimizer
