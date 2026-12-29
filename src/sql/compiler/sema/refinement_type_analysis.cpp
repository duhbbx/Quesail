// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/refinement_type_analysis.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace quesail::sql::compiler {
namespace {

constexpr std::size_t kMaxRecursionDepth = 64;

using SeenIssues = std::set<std::tuple<std::size_t, std::size_t, std::string>>;

struct ColumnKey {
  std::size_t table = 0, column = 0;
  QueryId scope = 0;
  bool operator<(const ColumnKey &o) const noexcept {
    return std::tie(table, column, scope) < std::tie(o.table, o.column, o.scope);
  }
};

struct DecimalShape {
  std::size_t intDigits = 0, fracDigits = 0;
  bool hasDecimalPoint = false, isNegative = false;
};

enum class CoarseCategory { Unknown, Numeric, String, Temporal, Binary, Boolean, Interval };
enum class BranchTruth { Unknown, AlwaysFalse, AlwaysTrue };

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool asciiEqualIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) return false;
  }
  return true;
}

bool isValidRange(std::string_view src, SourceRange r) noexcept {
  return r.begin < r.end && r.end <= src.size();
}
std::string_view sliceSource(std::string_view src, SourceRange r) noexcept {
  return isValidRange(src, r) ? src.substr(r.begin, r.end - r.begin) : std::string_view{};
}
bool validExpr(const ModelStatement &stmt, ExprId id) noexcept {
  return id != 0 && id < stmt.expressions.size();
}
bool isComparisonOp(std::string_view op) noexcept {
  return op == "=" || op == "<>" || op == "!=" || op == "<" ||
         op == "<=" || op == ">" || op == ">=";
}
bool isStringType(TypeFamily f) noexcept {
  return f == TypeFamily::Character || f == TypeFamily::VarCharacter || f == TypeFamily::String;
}
bool isIntegerType(TypeFamily f) noexcept { return f == TypeFamily::Integer; }
bool isDecimalType(TypeFamily f) noexcept {
  return f == TypeFamily::Decimal || f == TypeFamily::Numeric;
}
bool isTemporalType(TypeFamily f) noexcept {
  return f == TypeFamily::Date || f == TypeFamily::Timestamp;
}
bool isKnownType(const SqlType &t) noexcept {
  return t.family != TypeFamily::Unknown && t.family != TypeFamily::Null;
}

CoarseCategory coarseCategory(TypeFamily f) noexcept {
  switch (f) {
  case TypeFamily::Integer:
  case TypeFamily::Numeric:
  case TypeFamily::Decimal:
  case TypeFamily::Floating: return CoarseCategory::Numeric;
  case TypeFamily::Character:
  case TypeFamily::VarCharacter:
  case TypeFamily::String: return CoarseCategory::String;
  case TypeFamily::Date:
  case TypeFamily::Time:
  case TypeFamily::Timestamp: return CoarseCategory::Temporal;
  case TypeFamily::Bytes:
  case TypeFamily::Binary:
  case TypeFamily::VarBinary: return CoarseCategory::Binary;
  case TypeFamily::Boolean: return CoarseCategory::Boolean;
  case TypeFamily::Interval: return CoarseCategory::Interval;
  case TypeFamily::Unknown:
  case TypeFamily::Null: return CoarseCategory::Unknown;
  }
  return CoarseCategory::Unknown;
}

std::size_t utf8CodePointCount(std::string_view s) noexcept {
  std::size_t count = 0;
  for (unsigned char ch : s) if ((ch & 0xC0u) != 0x80u) ++count;
  return count;
}

void emitUnique(std::vector<RefinementIssue> &out, SeenIssues &seen,
                RefinementIssueKind kind, DiagnosticSeverity sev, const char *ruleId,
                SourceRange range, std::string message,
                std::optional<TextEdit> fix = std::nullopt, std::string fixTitle = {}) {
  auto key = std::make_tuple(range.begin, range.end, std::string(ruleId));
  if (!seen.insert(std::move(key)).second) return;
  RefinementIssue issue;
  issue.kind = kind;
  issue.severity = sev;
  issue.ruleId = ruleId;
  issue.range = range;
  issue.message = std::move(message);
  issue.suggestedFix = std::move(fix);
  issue.fixTitle = std::move(fixTitle);
  out.push_back(std::move(issue));
}

std::string columnDisplayName(const ModelStatement &stmt, const ModelExpression &ex) {
  if (!ex.name.empty()) return ex.name.back();
  if (ex.binding && ex.binding->table < stmt.tables.size()) {
    const auto &def = stmt.tables[ex.binding->table].definition;
    if (def && ex.binding->column < def->columns.size()) return def->columns[ex.binding->column].name;
  }
  return ex.value;
}

SqlType columnDefinitionType(const ColumnDefinition &col) {
  SqlType t;
  if (col.sqlType && isKnownType(*col.sqlType)) t = *col.sqlType;
  else if (col.type != ValueType::Unknown) t = categoryType(col.type, Nullability::Unknown);
  if (col.nonNullKnown && t.nullability == Nullability::Unknown) t.nullability = Nullability::NotNull;
  return t;
}

SqlType resolveExprSqlType(const ModelProgram &program, const ModelStatement &stmt,
                           const ModelExpression &ex) {
  SqlType d = program.types.get(ex.sqlType);
  if (ex.binding && ex.binding->table < stmt.tables.size()) {
    const auto &def = stmt.tables[ex.binding->table].definition;
    if (def && ex.binding->column < def->columns.size()) {
      const SqlType fb = columnDefinitionType(def->columns[ex.binding->column]);
      if (!isKnownType(d)) return fb;
      if (d.nullability == Nullability::Unknown) d.nullability = fb.nullability;
      if (!d.length) d.length = fb.length;
      if (!d.precision) d.precision = fb.precision;
      if (!d.scale) d.scale = fb.scale;
      if (d.lengthUnit == LengthUnit::Unknown) d.lengthUnit = fb.lengthUnit;
    }
  }
  return d;
}

const TableDefinition *resolveTargetTable(const ModelStatement &stmt,
                                          const CatalogSnapshot *catalog,
                                          std::optional<TableDefinition> &owned) {
  if (stmt.targetTable && *stmt.targetTable < stmt.tables.size() &&
      stmt.tables[*stmt.targetTable].definition)
    return stmt.tables[*stmt.targetTable].definition.get();
  if (stmt.target && stmt.target->definition) return stmt.target->definition.get();
  if (catalog && stmt.target && !stmt.target->name.empty()) {
    owned = catalog->findTable(stmt.context, stmt.target->name);
    if (owned) return &*owned;
  }
  if (catalog && stmt.targetTable && *stmt.targetTable < stmt.tables.size() &&
      !stmt.tables[*stmt.targetTable].name.empty()) {
    owned = catalog->findTable(stmt.context, stmt.tables[*stmt.targetTable].name);
    if (owned) return &*owned;
  }
  return nullptr;
}

const ColumnDefinition *findColumnByName(const TableDefinition &tbl, std::string_view name) noexcept {
  for (const auto &c : tbl.columns) if (c.name == name) return &c;
  for (const auto &c : tbl.columns) if (asciiEqualIgnoreCase(c.name, name)) return &c;
  return nullptr;
}

std::string trimAscii(std::string_view s) {
  std::size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return std::string(s.substr(b, e - b));
}

bool extractNumericLiteralText(const ModelStatement &stmt, ExprId eid,
                               std::string &outText, bool &outHasDec, SourceRange &outRange) {
  if (!validExpr(stmt, eid)) return false;
  const auto &ex = stmt.expressions[eid];
  auto hasDecChar = [](std::string_view t) {
    return t.find('.') != std::string_view::npos || t.find('e') != std::string_view::npos ||
           t.find('E') != std::string_view::npos;
  };
  if (ex.kind == ExprKind::Number) {
    outText = trimAscii(ex.value);
    if (outText.empty()) return false;
    outHasDec = hasDecChar(outText);
    outRange = ex.origin;
    return true;
  }
  if (ex.kind == ExprKind::Unary && (ex.value == "-" || ex.value == "+") &&
      ex.operands.size() == 1 && validExpr(stmt, ex.operands[0])) {
    const auto &in = stmt.expressions[ex.operands[0]];
    if (in.kind == ExprKind::Number) {
      std::string num = trimAscii(in.value);
      if (num.empty()) return false;
      outText = ex.value + num;
      outHasDec = hasDecChar(num);
      outRange = ex.origin;
      return true;
    }
  }
  return false;
}

std::optional<std::int64_t> parseIntLiteral(const ModelStatement &stmt, ExprId eid) {
  std::string text;
  bool hasDec = false;
  SourceRange r;
  if (!extractNumericLiteralText(stmt, eid, text, hasDec, r) || hasDec || text.empty())
    return std::nullopt;
  std::size_t idx = (text[0] == '+' || text[0] == '-') ? 1 : 0;
  const bool neg = (text[0] == '-');
  if (idx >= text.size()) return std::nullopt;
  for (std::size_t i = idx; i < text.size(); ++i)
    if (!std::isdigit(static_cast<unsigned char>(text[i]))) return std::nullopt;
  std::string norm = neg ? ("-" + text.substr(idx)) : text.substr(idx);
  std::int64_t val = 0;
  const auto res = std::from_chars(norm.data(), norm.data() + norm.size(), val);
  return (res.ec == std::errc() && res.ptr == norm.data() + norm.size())
             ? std::optional<std::int64_t>(val)
             : std::nullopt;
}

bool isZeroLiteral(const ModelStatement &stmt, ExprId eid) {
  std::string text;
  bool hasDec = false;
  SourceRange r;
  if (!extractNumericLiteralText(stmt, eid, text, hasDec, r)) return false;
  std::size_t idx = (!text.empty() && (text[0] == '+' || text[0] == '-')) ? 1 : 0;
  bool sawDigit = false, sawDot = false;
  for (std::size_t i = idx; i < text.size(); ++i) {
    if (text[i] == '0') sawDigit = true;
    else if (text[i] == '.' && !sawDot) sawDot = true;
    else if (text[i] == 'e' || text[i] == 'E') return sawDigit;
    else return false;
  }
  return sawDigit;
}

bool isNumericLiteralExpr(const ModelStatement &stmt, ExprId eid) {
  std::string text;
  bool hasDec = false;
  SourceRange r;
  return extractNumericLiteralText(stmt, eid, text, hasDec, r);
}

bool isCleanNumericString(std::string_view s, bool allowDecimal) noexcept {
  if (s.empty()) return false;
  std::size_t idx = (s[0] == '+' || s[0] == '-') ? 1 : 0;
  bool sawDigit = false, sawDot = false;
  for (std::size_t i = idx; i < s.size(); ++i) {
    if (std::isdigit(static_cast<unsigned char>(s[i]))) sawDigit = true;
    else if (allowDecimal && s[i] == '.' && !sawDot) sawDot = true;
    else return false;
  }
  return sawDigit;
}

std::optional<std::string> formatDateFromCompactInt(std::string_view d) {
  if (d.size() != 8) return std::nullopt;
  for (char ch : d) if (!std::isdigit(static_cast<unsigned char>(ch))) return std::nullopt;
  const int m = (d[4] - '0') * 10 + (d[5] - '0');
  const int day = (d[6] - '0') * 10 + (d[7] - '0');
  if (m < 1 || m > 12 || day < 1 || day > 31) return std::nullopt;
  return std::string("'") + std::string(d.substr(0, 4)) + "-" +
         std::string(d.substr(4, 2)) + "-" + std::string(d.substr(6, 2)) + "'";
}

std::optional<DecimalShape> parseDecimalShape(const ModelStatement &stmt, ExprId eid) {
  std::string text;
  bool hasDec = false;
  SourceRange r;
  if (!extractNumericLiteralText(stmt, eid, text, hasDec, r) ||
      text.find_first_of("eE") != std::string::npos) return std::nullopt;
  DecimalShape shape;
  std::size_t idx = 0;
  if (!text.empty() && (text[0] == '+' || text[0] == '-')) {
    shape.isNegative = (text[0] == '-');
    idx = 1;
  }
  const std::string_view body = std::string_view(text).substr(idx);
  const std::size_t dot = body.find('.');
  const std::string_view ip = (dot == std::string_view::npos) ? body : body.substr(0, dot);
  const std::string_view fp = (dot == std::string_view::npos) ? std::string_view{} : body.substr(dot + 1);
  if (fp.find('.') != std::string_view::npos) return std::nullopt;
  for (char c : ip) if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
  for (char c : fp) if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
  const std::size_t fnz = ip.find_first_not_of('0');
  shape.intDigits = (fnz == std::string_view::npos) ? 0 : (ip.size() - fnz);
  shape.fracDigits = fp.size();
  shape.hasDecimalPoint = (dot != std::string_view::npos);
  return shape;
}

std::optional<ColumnKey> columnKeyOf(const ModelStatement &stmt, ExprId eid) noexcept {
  if (!validExpr(stmt, eid)) return std::nullopt;
  const auto &ex = stmt.expressions[eid];
  if (ex.kind == ExprKind::Name && ex.binding)
    return ColumnKey{ex.binding->table, ex.binding->column, ex.binding->scope};
  return std::nullopt;
}

std::string exprIdentityKey(const ModelStatement &stmt, ExprId eid) {
  if (!validExpr(stmt, eid)) return {};
  const auto &ex = stmt.expressions[eid];
  if (ex.kind == ExprKind::Name && ex.binding) {
    return "col:" + std::to_string(ex.binding->table) + ":" +
           std::to_string(ex.binding->column) + ":" + std::to_string(ex.binding->scope);
  }
  if (ex.kind == ExprKind::Name && !ex.name.empty()) {
    std::string k = "name:";
    for (std::size_t i = 0; i < ex.name.size(); ++i) {
      if (i > 0) k.push_back('.');
      k += upperAscii(ex.name[i]);
    }
    return k;
  }
  return {};
}

bool isNullIfZeroCall(const ModelStatement &stmt, ExprId eid) {
  if (!validExpr(stmt, eid)) return false;
  const auto &ex = stmt.expressions[eid];
  return ex.kind == ExprKind::Call && !ex.name.empty() && ex.operands.size() == 2 &&
         upperAscii(ex.name.back()) == "NULLIF" && isZeroLiteral(stmt, ex.operands[1]);
}

bool containsEnumValue(const std::vector<std::string> &vals, std::string_view target) noexcept {
  return std::find(vals.begin(), vals.end(), target) != vals.end();
}

std::string flipOp(std::string_view op) {
  if (op == "<") return ">";
  if (op == "<=") return ">=";
  if (op == ">") return "<";
  if (op == ">=") return "<=";
  return std::string(op);
}

void collectDomainConstraints(const ModelStatement &stmt, ExprId eid,
                              std::map<ColumnKey, ValueDomain> &domains,
                              std::set<std::string> &nonZeroKeys, std::size_t depth = 0) {
  if (depth > kMaxRecursionDepth || !validExpr(stmt, eid)) return;
  const auto &ex = stmt.expressions[eid];

  if (ex.kind == ExprKind::Binary && upperAscii(ex.value) == "AND" && ex.operands.size() == 2) {
    collectDomainConstraints(stmt, ex.operands[0], domains, nonZeroKeys, depth + 1);
    collectDomainConstraints(stmt, ex.operands[1], domains, nonZeroKeys, depth + 1);
    return;
  }
  if (ex.kind == ExprKind::IsNull && ex.operands.size() == 1) {
    if (upperAscii(ex.value).find("NOT") != std::string::npos) {
      if (const auto key = columnKeyOf(stmt, ex.operands[0])) {
        ValueDomain d; d.nonNull = true; domains[*key].intersectWith(d);
      }
    }
    return;
  }
  if (ex.kind == ExprKind::Unary && upperAscii(ex.value) == "NOT" && ex.operands.size() == 1) {
    const auto &in = stmt.expressions[ex.operands[0]];
    if (in.kind == ExprKind::IsNull && in.operands.size() == 1 &&
        upperAscii(in.value).find("NOT") == std::string::npos) {
      if (const auto key = columnKeyOf(stmt, in.operands[0])) {
        ValueDomain d; d.nonNull = true; domains[*key].intersectWith(d);
      }
    }
    return;
  }
  if (ex.kind == ExprKind::Binary && ex.operands.size() == 2 && isComparisonOp(ex.value)) {
    const ExprId lid = ex.operands[0], rid = ex.operands[1];
    auto trackNz = [&](ExprId tId, ExprId vId, std::string_view cmp) {
      if (isZeroLiteral(stmt, vId) && (cmp == "<>" || cmp == "!=" || cmp == ">" || cmp == "<")) {
        const std::string ek = exprIdentityKey(stmt, tId);
        if (!ek.empty()) nonZeroKeys.insert(ek);
      }
    };
    trackNz(lid, rid, ex.value);
    trackNz(rid, lid, flipOp(ex.value));

    std::optional<ColumnKey> colKey;
    ExprId litId = 0;
    std::string op = ex.value;
    if ((colKey = columnKeyOf(stmt, lid))) litId = rid;
    else if ((colKey = columnKeyOf(stmt, rid))) { litId = lid; op = flipOp(ex.value); }
    if (!colKey || !validExpr(stmt, litId)) return;

    ValueDomain d;
    d.nonNull = true;
    const auto &lit = stmt.expressions[litId];
    if (const auto iv = parseIntLiteral(stmt, litId)) {
      const std::int64_t v = *iv;
      if (op == "=") {
        d.minInt = d.maxInt = v;
        d.minInclusive = d.maxInclusive = true;
        d.excludesZero = (v != 0);
      } else if (op == "<>" || op == "!=") {
        if (v == 0) d.excludesZero = true;
      } else if (op == ">") {
        d.minInt = v; d.minInclusive = false; if (v >= 0) d.excludesZero = true;
      } else if (op == ">=") {
        d.minInt = v; d.minInclusive = true; if (v > 0) d.excludesZero = true;
      } else if (op == "<") {
        d.maxInt = v; d.maxInclusive = false; if (v <= 0) d.excludesZero = true;
      } else if (op == "<=") {
        d.maxInt = v; d.maxInclusive = true; if (v < 0) d.excludesZero = true;
      }
    } else if (lit.kind == ExprKind::String && op == "=") {
      d.allowedEnumValues.push_back(lit.value);
    } else if (isZeroLiteral(stmt, litId) &&
               (op == "<>" || op == "!=" || op == ">" || op == "<")) {
      d.excludesZero = true;
    }
    domains[*colKey].intersectWith(d);
    return;
  }
  if (ex.kind == ExprKind::Between && ex.operands.size() >= 3 &&
      upperAscii(ex.value).find("NOT") == std::string::npos) {
    if (const auto key = columnKeyOf(stmt, ex.operands[0])) {
      ValueDomain d; d.nonNull = true;
      const auto lo = parseIntLiteral(stmt, ex.operands[1]);
      const auto hi = parseIntLiteral(stmt, ex.operands[2]);
      if (lo) { d.minInt = *lo; d.minInclusive = true; }
      if (hi) { d.maxInt = *hi; d.maxInclusive = true; }
      if ((lo && *lo > 0) || (hi && *hi < 0)) {
        d.excludesZero = true;
        const std::string ek = exprIdentityKey(stmt, ex.operands[0]);
        if (!ek.empty()) nonZeroKeys.insert(ek);
      }
      domains[*key].intersectWith(d);
    }
    return;
  }
  if (ex.kind == ExprKind::In && ex.operands.size() >= 2 &&
      upperAscii(ex.value).find("NOT") == std::string::npos) {
    const auto key = columnKeyOf(stmt, ex.operands[0]);
    if (!key) return;
    bool allStr = true, allInt = true;
    std::vector<std::string> strs;
    std::vector<std::int64_t> ints;
    for (std::size_t i = 1; i < ex.operands.size(); ++i) {
      if (!validExpr(stmt, ex.operands[i])) { allStr = allInt = false; break; }
      const auto &item = stmt.expressions[ex.operands[i]];
      if (item.kind == ExprKind::String) { strs.push_back(item.value); allInt = false; }
      else if (const auto iv = parseIntLiteral(stmt, ex.operands[i])) { ints.push_back(*iv); allStr = false; }
      else { allStr = allInt = false; break; }
    }
    ValueDomain d; d.nonNull = true;
    if (allStr && !strs.empty()) {
      d.allowedEnumValues = std::move(strs);
    } else if (allInt && !ints.empty()) {
      const auto mm = std::minmax_element(ints.begin(), ints.end());
      d.minInt = *mm.first; d.maxInt = *mm.second;
      d.minInclusive = d.maxInclusive = true;
      if (std::find(ints.begin(), ints.end(), 0) == ints.end()) {
        d.excludesZero = true;
        const std::string ek = exprIdentityKey(stmt, ex.operands[0]);
        if (!ek.empty()) nonZeroKeys.insert(ek);
      }
    }
    domains[*key].intersectWith(d);
  }
}

BranchTruth evalPredicate(const ModelStatement &stmt, ExprId eid,
                          const std::map<ColumnKey, ValueDomain> &domains,
                          std::size_t depth = 0) {
  if (depth > kMaxRecursionDepth || !validExpr(stmt, eid)) return BranchTruth::Unknown;
  const auto &ex = stmt.expressions[eid];
  if (ex.kind == ExprKind::Binary && upperAscii(ex.value) == "AND" && ex.operands.size() == 2) {
    const BranchTruth l = evalPredicate(stmt, ex.operands[0], domains, depth + 1);
    const BranchTruth r = evalPredicate(stmt, ex.operands[1], domains, depth + 1);
    if (l == BranchTruth::AlwaysFalse || r == BranchTruth::AlwaysFalse) return BranchTruth::AlwaysFalse;
    return (l == BranchTruth::AlwaysTrue && r == BranchTruth::AlwaysTrue)
               ? BranchTruth::AlwaysTrue : BranchTruth::Unknown;
  }
  if (ex.kind == ExprKind::IsNull && ex.operands.size() == 1) {
    const auto key = columnKeyOf(stmt, ex.operands[0]);
    const auto it = key ? domains.find(*key) : domains.end();
    if (it == domains.end() || !it->second.nonNull) return BranchTruth::Unknown;
    return (upperAscii(ex.value).find("NOT") != std::string::npos)
               ? BranchTruth::AlwaysTrue : BranchTruth::AlwaysFalse;
  }
  if (ex.kind == ExprKind::Binary && ex.operands.size() == 2 && isComparisonOp(ex.value)) {
    std::optional<ColumnKey> colKey;
    ExprId litId = 0;
    std::string op = ex.value;
    if ((colKey = columnKeyOf(stmt, ex.operands[0]))) litId = ex.operands[1];
    else if ((colKey = columnKeyOf(stmt, ex.operands[1]))) { litId = ex.operands[0]; op = flipOp(ex.value); }
    else return BranchTruth::Unknown;
    const auto it = domains.find(*colKey);
    if (it == domains.end() || !validExpr(stmt, litId)) return BranchTruth::Unknown;
    const ValueDomain &dom = it->second;
    const auto &lit = stmt.expressions[litId];
    if (lit.kind == ExprKind::String && !dom.allowedEnumValues.empty()) {
      const bool excl = dom.excludesString(lit.value);
      const bool only = dom.allowedEnumValues.size() == 1 && dom.allowedEnumValues.front() == lit.value;
      if (op == "=") return excl ? BranchTruth::AlwaysFalse : (only ? BranchTruth::AlwaysTrue : BranchTruth::Unknown);
      if (op == "<>" || op == "!=") return excl ? BranchTruth::AlwaysTrue : (only ? BranchTruth::AlwaysFalse : BranchTruth::Unknown);
      return BranchTruth::Unknown;
    }
    if (const auto iv = parseIntLiteral(stmt, litId)) {
      const std::int64_t v = *iv;
      if (op == "=") return dom.excludesInt(v) ? BranchTruth::AlwaysFalse : (dom.provesIntEqual(v) ? BranchTruth::AlwaysTrue : BranchTruth::Unknown);
      if (op == "<>" || op == "!=") return dom.excludesInt(v) ? BranchTruth::AlwaysTrue : (dom.provesIntEqual(v) ? BranchTruth::AlwaysFalse : BranchTruth::Unknown);
      ValueDomain branch;
      if (op == ">") { branch.minInt = v; branch.minInclusive = false; }
      else if (op == ">=") { branch.minInt = v; branch.minInclusive = true; }
      else if (op == "<") { branch.maxInt = v; branch.maxInclusive = false; }
      else if (op == "<=") { branch.maxInt = v; branch.maxInclusive = true; }
      ValueDomain merged = dom;
      merged.intersectWith(branch);
      if (merged.contradiction) return BranchTruth::AlwaysFalse;
      if (op == ">" && dom.minInt && (*dom.minInt > v || (*dom.minInt == v && !dom.minInclusive))) return BranchTruth::AlwaysTrue;
      if (op == ">=" && dom.minInt && *dom.minInt >= v) return BranchTruth::AlwaysTrue;
      if (op == "<" && dom.maxInt && (*dom.maxInt < v || (*dom.maxInt == v && !dom.maxInclusive))) return BranchTruth::AlwaysTrue;
      if (op == "<=" && dom.maxInt && *dom.maxInt <= v) return BranchTruth::AlwaysTrue;
    }
  }
  return BranchTruth::Unknown;
}

void checkImplicitCasts(const ModelProgram &program, const ModelStatement &stmt,
                        std::string_view src, std::vector<RefinementIssue> &out, SeenIssues &seen) {
  for (std::size_t id = 1; id < stmt.expressions.size(); ++id) {
    const auto &ex = stmt.expressions[id];
    if (ex.kind != ExprKind::Binary || ex.operands.size() != 2 || !isComparisonOp(ex.value)) continue;
    auto inspect = [&](ExprId colId, ExprId litId) {
      if (!validExpr(stmt, colId) || !validExpr(stmt, litId)) return;
      const auto &colEx = stmt.expressions[colId], &litEx = stmt.expressions[litId];
      if (colEx.kind != ExprKind::Name || !colEx.binding) return;
      const SqlType colT = resolveExprSqlType(program, stmt, colEx);
      if (!isKnownType(colT)) return;
      const std::string colName = columnDisplayName(stmt, colEx);
      std::string numText;
      bool hasDec = false;
      SourceRange litRange;
      if (isStringType(colT.family) && extractNumericLiteralText(stmt, litId, numText, hasDec, litRange)) {
        std::optional<TextEdit> fix;
        if (isValidRange(src, litRange)) fix = TextEdit{litRange, "'" + numText + "'"};
        emitUnique(out, seen, RefinementIssueKind::ImplicitCastIndexKill, DiagnosticSeverity::Warning,
                   "refinement.implicit_cast_index_kill", litRange,
                   "Comparing string column '" + colName + "' against numeric literal may trigger implicit cast and disable index usage",
                   std::move(fix), "Quote numeric literal as string");
      } else if ((isIntegerType(colT.family) || isDecimalType(colT.family)) && litEx.kind == ExprKind::String) {
        std::optional<TextEdit> fix;
        if (isCleanNumericString(litEx.value, isDecimalType(colT.family)) && isValidRange(src, litEx.origin))
          fix = TextEdit{litEx.origin, litEx.value};
        emitUnique(out, seen, RefinementIssueKind::ImplicitCastIndexKill, DiagnosticSeverity::Warning,
                   "refinement.implicit_cast_index_kill", litEx.origin,
                   "Comparing numeric column '" + colName + "' against string literal may trigger implicit cast and disable index usage",
                   std::move(fix), "Remove quotes from numeric literal");
      } else if (isTemporalType(colT.family) &&
                 extractNumericLiteralText(stmt, litId, numText, hasDec, litRange) && !hasDec) {
        std::optional<TextEdit> fix;
        if (auto iso = formatDateFromCompactInt(numText); iso && isValidRange(src, litRange))
          fix = TextEdit{litRange, *iso};
        emitUnique(out, seen, RefinementIssueKind::ImplicitCastIndexKill, DiagnosticSeverity::Warning,
                   "refinement.implicit_cast_index_kill", litRange,
                   "Comparing temporal column '" + colName + "' against integer literal may trigger implicit cast and disable index usage",
                   std::move(fix), "Format integer literal as ISO date string");
      }
    };
    inspect(ex.operands[0], ex.operands[1]);
    inspect(ex.operands[1], ex.operands[0]);
  }
}

void collectCaseGuards(const ModelStatement &stmt, ExprId eid,
                       const std::set<std::string> &inherited,
                       std::map<ExprId, std::set<std::string>> &perExpr, std::size_t depth = 0) {
  if (depth > kMaxRecursionDepth || !validExpr(stmt, eid)) return;
  if (!inherited.empty()) perExpr[eid].insert(inherited.begin(), inherited.end());
  const auto &ex = stmt.expressions[eid];
  if (ex.kind == ExprKind::Case && ex.operands.size() >= 2) {
    const bool simple = (ex.value == "simple");
    const std::size_t first = simple ? 1 : 0;
    for (std::size_t i = first; i + 1 < ex.operands.size(); i += 2) {
      std::set<std::string> branch = inherited;
      if (!simple) {
        std::map<ColumnKey, ValueDomain> tmp;
        collectDomainConstraints(stmt, ex.operands[i], tmp, branch, depth + 1);
      }
      collectCaseGuards(stmt, ex.operands[i], inherited, perExpr, depth + 1);
      collectCaseGuards(stmt, ex.operands[i + 1], branch, perExpr, depth + 1);
    }
    if (simple ? (ex.operands.size() % 2 == 0) : (ex.operands.size() % 2 == 1))
      collectCaseGuards(stmt, ex.operands.back(), inherited, perExpr, depth + 1);
    return;
  }
  for (ExprId op : ex.operands) collectCaseGuards(stmt, op, inherited, perExpr, depth + 1);
}

void checkDivisionByZero(const ModelStatement &stmt, std::string_view src,
                         const std::map<ColumnKey, ValueDomain> &domains,
                         const std::set<std::string> &nonZeroKeys,
                         std::vector<RefinementIssue> &out, SeenIssues &seen) {
  std::map<ExprId, std::set<std::string>> caseGuards;
  for (const auto &p : stmt.projections) collectCaseGuards(stmt, p.expression, {}, caseGuards);
  if (stmt.where != 0) collectCaseGuards(stmt, stmt.where, {}, caseGuards);
  if (stmt.having != 0) collectCaseGuards(stmt, stmt.having, {}, caseGuards);

  for (std::size_t id = 1; id < stmt.expressions.size(); ++id) {
    const auto &ex = stmt.expressions[id];
    ExprId divId = 0;
    if (ex.kind == ExprKind::Binary && ex.operands.size() == 2 && (ex.value == "/" || ex.value == "%"))
      divId = ex.operands[1];
    else if (ex.kind == ExprKind::Call && !ex.name.empty() && ex.operands.size() == 2 &&
             upperAscii(ex.name.back()) == "MOD")
      divId = ex.operands[1];
    if (!validExpr(stmt, divId) || isNullIfZeroCall(stmt, divId)) continue;

    const auto &divEx = stmt.expressions[divId];
    const std::string_view slice = sliceSource(src, divEx.origin);
    auto makeFix = [&]() -> std::optional<TextEdit> {
      return slice.empty() ? std::nullopt
                           : std::optional<TextEdit>(TextEdit{divEx.origin, "NULLIF(" + std::string(slice) + ", 0)"});
    };
    if (isZeroLiteral(stmt, divId)) {
      emitUnique(out, seen, RefinementIssueKind::DivisionByZeroRisk, DiagnosticSeverity::Warning,
                 "refinement.division_by_zero", divEx.origin, "Division or modulo by literal zero",
                 makeFix(), "Guard divisor with NULLIF(..., 0)");
      continue;
    }
    if (isNumericLiteralExpr(stmt, divId)) continue;
    if (const auto key = columnKeyOf(stmt, divId)) {
      const auto it = domains.find(*key);
      if (it != domains.end() && !it->second.isZeroPossible()) continue;
    }
    const std::string ek = exprIdentityKey(stmt, divId);
    if (!ek.empty() && nonZeroKeys.count(ek) > 0) continue;
    const auto cg = caseGuards.find(static_cast<ExprId>(id));
    if (!ek.empty() && cg != caseGuards.end() && cg->second.count(ek) > 0) continue;
    emitUnique(out, seen, RefinementIssueKind::DivisionByZeroRisk, DiagnosticSeverity::Hint,
               "refinement.division_by_zero", divEx.origin,
               "Divisor may be zero at runtime; guard with NULLIF(..., 0) or a non-zero predicate",
               makeFix(), "Guard divisor with NULLIF(..., 0)");
  }
}

void checkWriteValue(const ModelStatement &stmt, const ColumnDefinition &col,
                     ExprId valId, std::vector<RefinementIssue> &out, SeenIssues &seen) {
  if (!validExpr(stmt, valId)) return;
  const auto &val = stmt.expressions[valId];
  const SqlType colT = columnDefinitionType(col);
  if (val.kind == ExprKind::Null && (col.nonNullKnown || colT.nullability == Nullability::NotNull)) {
    emitUnique(out, seen, RefinementIssueKind::NotNullViolation, DiagnosticSeverity::Warning,
               "refinement.not_null_violation", val.origin,
               "Assigning NULL to NOT NULL column '" + col.name + "'");
    return;
  }
  if (val.kind == ExprKind::String && isStringType(colT.family) && colT.length && *colT.length > 0) {
    const std::size_t len = (colT.lengthUnit == LengthUnit::Bytes) ? val.value.size() : utf8CodePointCount(val.value);
    if (len > *colT.length) {
      emitUnique(out, seen, RefinementIssueKind::StringTruncationRisk, DiagnosticSeverity::Warning,
                 "refinement.string_truncation", val.origin,
                 "String literal length (" + std::to_string(len) + ") exceeds column '" + col.name +
                     "' maximum length (" + std::to_string(*colT.length) + ")");
    }
    return;
  }
  if (isDecimalType(colT.family) && colT.precision && *colT.precision > 0) {
    const int scale = colT.scale.value_or(0);
    if (scale < 0 || scale > *colT.precision) return;
    const int maxInt = *colT.precision - scale;
    const auto shape = parseDecimalShape(stmt, valId);
    if (!shape) return;
    if (shape->intDigits > static_cast<std::size_t>(maxInt)) {
      emitUnique(out, seen, RefinementIssueKind::DecimalPrecisionOverflow, DiagnosticSeverity::Warning,
                 "refinement.decimal_overflow", val.origin,
                 "Numeric literal exceeds integer digit capacity (" + std::to_string(maxInt) +
                     ") of DECIMAL(" + std::to_string(*colT.precision) + ", " + std::to_string(scale) +
                     ") column '" + col.name + "'");
    } else if (shape->fracDigits > static_cast<std::size_t>(scale)) {
      emitUnique(out, seen, RefinementIssueKind::DecimalPrecisionOverflow, DiagnosticSeverity::Warning,
                 "refinement.decimal_overflow", val.origin,
                 "Numeric literal has " + std::to_string(shape->fracDigits) +
                     " fractional digits, exceeding scale (" + std::to_string(scale) +
                     ") of DECIMAL(" + std::to_string(*colT.precision) + ", " + std::to_string(scale) +
                     ") column '" + col.name + "'");
    }
  }
}

void checkDmlWrites(const ModelStatement &stmt, const CatalogSnapshot *catalog,
                    std::vector<RefinementIssue> &out, SeenIssues &seen) {
  std::optional<TableDefinition> owned;
  const TableDefinition *target = resolveTargetTable(stmt, catalog, owned);
  auto checkRow = [&](const TableDefinition &tbl, const std::vector<std::string> &cols,
                      const std::vector<ExprId> &vals) {
    std::vector<std::size_t> implicit;
    if (cols.empty()) for (std::size_t i = 0; i < tbl.columns.size(); ++i) if (!tbl.columns[i].hidden) implicit.push_back(i);
    for (std::size_t i = 0; i < vals.size(); ++i) {
      const ColumnDefinition *col = cols.empty()
          ? (i < implicit.size() ? &tbl.columns[implicit[i]] : nullptr)
          : (i < cols.size() ? findColumnByName(tbl, cols[i]) : nullptr);
      if (col) checkWriteValue(stmt, *col, vals[i], out, seen);
    }
  };
  if (target) {
    for (const auto &row : stmt.rows) checkRow(*target, stmt.columns, row);
    for (const auto &m : stmt.mergeClauses) if (m.action == MergeAction::Insert) checkRow(*target, m.columns, m.values);
  }
  auto checkAssigns = [&](const std::vector<Assignment> &assigns) {
    auto pair = [&](ExprId lid, ExprId rid) {
      if (!validExpr(stmt, lid) || !validExpr(stmt, rid)) return;
      const auto &lhs = stmt.expressions[lid];
      if (lhs.binding && lhs.binding->table < stmt.tables.size()) {
        const auto &def = stmt.tables[lhs.binding->table].definition;
        if (def && lhs.binding->column < def->columns.size()) {
          checkWriteValue(stmt, def->columns[lhs.binding->column], rid, out, seen);
          return;
        }
      }
      if (target && !lhs.name.empty())
        if (const auto *col = findColumnByName(*target, lhs.name.back()))
          checkWriteValue(stmt, *col, rid, out, seen);
    };
    for (const auto &a : assigns) {
      if (a.targets.size() == 1) pair(a.targets.front(), a.value);
      else if (a.targets.size() > 1 && validExpr(stmt, a.value) &&
               stmt.expressions[a.value].kind == ExprKind::Row &&
               stmt.expressions[a.value].operands.size() == a.targets.size()) {
        for (std::size_t i = 0; i < a.targets.size(); ++i) pair(a.targets[i], stmt.expressions[a.value].operands[i]);
      }
    }
  };
  checkAssigns(stmt.assignments);
  for (const auto &c : stmt.conflicts) checkAssigns(c.assignments);
  for (const auto &m : stmt.mergeClauses) checkAssigns(m.assignments);
}

void checkDeadBranches(const ModelStatement &stmt, const std::map<ColumnKey, ValueDomain> &domains,
                       std::vector<RefinementIssue> &out, SeenIssues &seen) {
  if (domains.empty()) return;
  for (std::size_t id = 1; id < stmt.expressions.size(); ++id) {
    const auto &ex = stmt.expressions[id];
    if (ex.kind != ExprKind::Case || ex.operands.size() < 2) continue;
    const bool simple = (ex.value == "simple");
    const std::size_t first = simple ? 1 : 0;
    const auto key = simple ? columnKeyOf(stmt, ex.operands[0]) : std::nullopt;
    const auto domIt = key ? domains.find(*key) : domains.end();
    if (simple && domIt == domains.end()) continue;

    for (std::size_t i = first; i + 1 < ex.operands.size(); i += 2) {
      const ExprId cid = ex.operands[i];
      if (!validExpr(stmt, cid)) continue;
      BranchTruth truth = BranchTruth::Unknown;
      if (simple) {
        const ValueDomain &dom = domIt->second;
        const auto &val = stmt.expressions[cid];
        if (val.kind == ExprKind::String && !dom.allowedEnumValues.empty()) {
          truth = dom.excludesString(val.value) ? BranchTruth::AlwaysFalse
                  : (dom.allowedEnumValues.size() == 1 && dom.allowedEnumValues.front() == val.value
                         ? BranchTruth::AlwaysTrue : BranchTruth::Unknown);
        } else if (const auto iv = parseIntLiteral(stmt, cid)) {
          truth = dom.excludesInt(*iv) ? BranchTruth::AlwaysFalse
                  : (dom.provesIntEqual(*iv) ? BranchTruth::AlwaysTrue : BranchTruth::Unknown);
        }
      } else {
        truth = evalPredicate(stmt, cid, domains);
      }
      if (truth != BranchTruth::Unknown) {
        emitUnique(out, seen, RefinementIssueKind::DeadBranchOrTautology, DiagnosticSeverity::Warning,
                   "refinement.dead_branch", stmt.expressions[cid].origin,
                   truth == BranchTruth::AlwaysFalse
                       ? "CASE WHEN branch is unreachable under WHERE constraints"
                       : "CASE WHEN condition is always true (tautology) under WHERE constraints");
      }
    }
  }
}

void collectSetLeaves(const ModelProgram &program, QueryId qid, std::vector<std::size_t> &leaves,
                      std::vector<bool> &visited, std::set<std::size_t> &covered, std::size_t depth = 0) {
  if (depth > kMaxRecursionDepth || qid == 0 || qid > program.queries.size()) return;
  const std::size_t idx = qid - 1;
  if (visited[idx]) return;
  visited[idx] = true;
  if (const auto &op = program.queries[idx].setOperation) {
    covered.insert(idx);
    collectSetLeaves(program, op->left, leaves, visited, covered, depth + 1);
    collectSetLeaves(program, op->right, leaves, visited, covered, depth + 1);
    return;
  }
  leaves.push_back(idx);
}

void checkUnionBranchTypes(const ModelProgram &program, std::vector<RefinementIssue> &out, SeenIssues &seen) {
  std::set<std::size_t> covered;
  for (std::size_t qi = 0; qi < program.queries.size(); ++qi) {
    const auto &stmt = program.queries[qi];
    if (!stmt.setOperation || covered.count(qi) > 0) continue;
    std::vector<std::size_t> leaves;
    std::vector<bool> visited(program.queries.size(), false);
    collectSetLeaves(program, stmt.id != 0 ? stmt.id : static_cast<QueryId>(qi + 1), leaves, visited, covered);
    if (leaves.size() < 2) continue;
    const std::size_t cols = program.queries[leaves[0]].projections.size();
    for (std::size_t c = 0; c < cols; ++c) {
      SqlType refT;
      CoarseCategory refCat = CoarseCategory::Unknown;
      for (std::size_t leafIdx : leaves) {
        const auto &b = program.queries[leafIdx];
        if (c >= b.projections.size() || !validExpr(b, b.projections[c].expression)) continue;
        const auto &pe = b.expressions[b.projections[c].expression];
        const SqlType bt = resolveExprSqlType(program, b, pe);
        const CoarseCategory bcat = coarseCategory(bt.family);
        if (bcat == CoarseCategory::Unknown) continue;
        if (refCat == CoarseCategory::Unknown) { refT = bt; refCat = bcat; continue; }
        if (bcat != refCat) {
          SourceRange r = (pe.origin.begin == 0 && pe.origin.end == 0) ? stmt.setOperation->origin : pe.origin;
          emitUnique(out, seen, RefinementIssueKind::UnionBranchTypeMismatch, DiagnosticSeverity::Warning,
                     "refinement.union_type_mismatch", r,
                     std::string("Set operation column ") + std::to_string(c + 1) +
                         " has incompatible type " + typeFamilyName(bt.family) +
                         " vs " + typeFamilyName(refT.family));
        }
      }
    }
  }
}

} // namespace

void ValueDomain::intersectWith(const ValueDomain &other) {
  if (contradiction || other.contradiction) { contradiction = true; return; }
  nonNull = nonNull || other.nonNull;
  excludesZero = excludesZero || other.excludesZero;
  if (other.minInt && (!minInt || *other.minInt > *minInt || (*other.minInt == *minInt && !other.minInclusive))) {
    minInt = other.minInt; minInclusive = other.minInclusive;
  }
  if (other.maxInt && (!maxInt || *other.maxInt < *maxInt || (*other.maxInt == *maxInt && !other.maxInclusive))) {
    maxInt = other.maxInt; maxInclusive = other.maxInclusive;
  }
  if (minInt && maxInt &&
      (*minInt > *maxInt || (*minInt == *maxInt && (!minInclusive || !maxInclusive)) ||
       (!minInclusive && !maxInclusive && *minInt < std::numeric_limits<std::int64_t>::max() && (*minInt + 1) >= *maxInt))) {
    contradiction = true;
  }
  if (excludesZero && provesIntEqual(0)) contradiction = true;
  if (other.maxStringLen && (!maxStringLen || *other.maxStringLen < *maxStringLen)) maxStringLen = other.maxStringLen;
  if (!other.allowedEnumValues.empty()) {
    if (allowedEnumValues.empty()) {
      allowedEnumValues = other.allowedEnumValues;
    } else {
      std::vector<std::string> merged;
      for (const auto &v : allowedEnumValues) if (containsEnumValue(other.allowedEnumValues, v)) merged.push_back(v);
      allowedEnumValues = std::move(merged);
      if (allowedEnumValues.empty()) contradiction = true;
    }
  }
}

bool ValueDomain::excludesInt(std::int64_t value) const noexcept {
  if (contradiction || (value == 0 && excludesZero)) return true;
  if (minInt && (value < *minInt || (value == *minInt && !minInclusive))) return true;
  if (maxInt && (value > *maxInt || (value == *maxInt && !maxInclusive))) return true;
  return false;
}

bool ValueDomain::excludesString(std::string_view value) const noexcept {
  return contradiction || (!allowedEnumValues.empty() && !containsEnumValue(allowedEnumValues, value));
}

bool ValueDomain::provesIntEqual(std::int64_t value) const noexcept {
  return !contradiction && minInt && maxInt && minInclusive && maxInclusive && *minInt == value && *maxInt == value;
}

bool ValueDomain::isZeroPossible() const noexcept { return !excludesInt(0); }

RefinementAnalysisResult analyzeRefinementTypes(const ModelProgram &program,
                                                const CatalogSnapshot *catalog,
                                                std::string_view sourceSql) {
  RefinementAnalysisResult result;
  SeenIssues seen;
  for (const auto &stmt : program.queries) {
    ++result.analyzedQueries;
    std::map<ColumnKey, ValueDomain> domains;
    std::set<std::string> nonZeroKeys;
    if (stmt.where != 0) collectDomainConstraints(stmt, stmt.where, domains, nonZeroKeys);
    for (const auto &rel : stmt.relations) {
      if (rel.join == JoinKind::Inner && rel.condition != 0)
        collectDomainConstraints(stmt, rel.condition, domains, nonZeroKeys);
    }
    result.refinedColumns += domains.size();
    checkImplicitCasts(program, stmt, sourceSql, result.issues, seen);
    checkDivisionByZero(stmt, sourceSql, domains, nonZeroKeys, result.issues, seen);
    checkDmlWrites(stmt, catalog, result.issues, seen);
    checkDeadBranches(stmt, domains, result.issues, seen);
  }
  checkUnionBranchTypes(program, result.issues, seen);
  return result;
}

} // namespace quesail::sql::compiler
