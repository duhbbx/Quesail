#include "quesail/sql/optimizer/rewrite_rule_dsl.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include "regex_cache.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::SourceRange;
using compiler::TextEdit;
using compiler::Token;
using compiler::TokenKind;

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  std::size_t b = 0;
  std::size_t e = sv.size();
  while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
  while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
  return std::string(sv.substr(b, e - b));
}

// ---------------- Strict C++17 JSON parser ----------------
struct JsonNode;
using JsonArray = std::vector<JsonNode>;
using JsonObject = std::vector<std::pair<std::string, JsonNode>>;

struct JsonNode {
  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject> val = nullptr;

  const bool *asBool() const { return std::get_if<bool>(&val); }
  const std::int64_t *asInt() const { return std::get_if<std::int64_t>(&val); }
  const std::string *asString() const { return std::get_if<std::string>(&val); }
  const JsonArray *asArray() const { return std::get_if<JsonArray>(&val); }
  const JsonObject *asObject() const { return std::get_if<JsonObject>(&val); }

  const JsonNode *find(std::string_view key) const {
    const auto *obj = asObject();
    if (!obj) return nullptr;
    for (const auto &kv : *obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }
};

class StrictJsonParser {
public:
  explicit StrictJsonParser(std::string_view s) : s_(s) {}

  bool parseRoot(JsonNode &out, std::string &err) {
    if (s_.size() > kRewriteRulePackMaxBytes) {
      err = "rewrite rule pack JSON exceeds maximum size of 256 KB";
      return false;
    }
    skipWs();
    if (pos_ >= s_.size()) {
      err = "rewrite rule pack JSON is empty";
      return false;
    }
    if (!parseValue(out, 0, err)) return false;
    skipWs();
    if (pos_ != s_.size()) {
      err = "unexpected trailing content after JSON document";
      return false;
    }
    return true;
  }

private:
  void skipWs() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
      ++pos_;
    }
  }

  static void appendUtf8(std::uint32_t cp, std::string &out) {
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }

  bool parseHex4(std::uint32_t &out) {
    if (pos_ + 4 > s_.size()) return false;
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = s_[pos_++];
      v <<= 4;
      if (ch >= '0' && ch <= '9') v |= static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') v |= static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') v |= static_cast<std::uint32_t>(ch - 'A' + 10);
      else return false;
    }
    out = v;
    return true;
  }

  bool parseString(std::string &out, std::string &err) {
    skipWs();
    if (pos_ >= s_.size() || s_[pos_] != '"') {
      err = "expected JSON string";
      return false;
    }
    ++pos_;
    out.clear();
    while (pos_ < s_.size()) {
      const unsigned char uc = static_cast<unsigned char>(s_[pos_++]);
      if (uc == '"') return true;
      if (uc < 0x20u) {
        err = "unescaped control character in JSON string";
        return false;
      }
      if (uc == '\\') {
        if (pos_ >= s_.size()) {
          err = "unterminated escape sequence in JSON string";
          return false;
        }
        const char esc = s_[pos_++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          std::uint32_t cp = 0;
          if (!parseHex4(cp)) {
            err = "invalid \\u escape sequence in JSON string";
            return false;
          }
          if (cp >= 0xD800u && cp <= 0xDBFFu) {
            if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
              err = "unpaired high UTF-16 surrogate in JSON string";
              return false;
            }
            pos_ += 2;
            std::uint32_t lo = 0;
            if (!parseHex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) {
              err = "invalid low UTF-16 surrogate in JSON string";
              return false;
            }
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
          } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            err = "unexpected low UTF-16 surrogate in JSON string";
            return false;
          }
          appendUtf8(cp, out);
          break;
        }
        default:
          err = std::string("invalid escape sequence '\\") + esc + "' in JSON string";
          return false;
        }
      } else {
        out.push_back(static_cast<char>(uc));
      }
    }
    err = "unterminated JSON string";
    return false;
  }

  bool parseNumber(JsonNode &out, std::string &err) {
    const std::size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      err = "invalid JSON number";
      return false;
    }
    if (s_[pos_] == '0') {
      ++pos_;
      if (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "leading zero not allowed in JSON number";
        return false;
      }
    } else {
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    bool isFloat = false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      isFloat = true;
      ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "expected digit after decimal point in JSON number";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      isFloat = true;
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "expected digit in JSON number exponent";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    const std::string_view token = s_.substr(start, pos_ - start);
    if (isFloat) {
      const auto parsed = compiler::parseStrictDouble(token);
      if (!parsed) {
        err = "JSON number out of range";
        return false;
      }
      out.val = *parsed;
    } else {
      const auto parsed = compiler::parseStrictInt64(token);
      if (!parsed) {
        err = "JSON number out of range";
        return false;
      }
      out.val = *parsed;
    }
    return true;
  }

  bool parseObject(JsonNode &out, int depth, std::string &err) {
    ++pos_;
    JsonObject obj;
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      out.val = std::move(obj);
      return true;
    }
    for (;;) {
      std::string key;
      if (!parseString(key, err)) return false;
      skipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') {
        err = "expected ':' after JSON object key";
        return false;
      }
      ++pos_;
      JsonNode child;
      if (!parseValue(child, depth + 1, err)) return false;
      obj.emplace_back(std::move(key), std::move(child));
      skipWs();
      if (pos_ >= s_.size()) {
        err = "unterminated JSON object";
        return false;
      }
      if (s_[pos_] == '}') {
        ++pos_;
        out.val = std::move(obj);
        return true;
      }
      if (s_[pos_] != ',') {
        err = "expected ',' or '}' in JSON object";
        return false;
      }
      ++pos_;
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == '}') {
        err = "trailing comma not allowed in JSON object";
        return false;
      }
    }
  }

  bool parseArray(JsonNode &out, int depth, std::string &err) {
    ++pos_;
    JsonArray arr;
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      out.val = std::move(arr);
      return true;
    }
    for (;;) {
      JsonNode child;
      if (!parseValue(child, depth + 1, err)) return false;
      arr.push_back(std::move(child));
      skipWs();
      if (pos_ >= s_.size()) {
        err = "unterminated JSON array";
        return false;
      }
      if (s_[pos_] == ']') {
        ++pos_;
        out.val = std::move(arr);
        return true;
      }
      if (s_[pos_] != ',') {
        err = "expected ',' or ']' in JSON array";
        return false;
      }
      ++pos_;
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == ']') {
        err = "trailing comma not allowed in JSON array";
        return false;
      }
    }
  }

  bool parseValue(JsonNode &out, int depth, std::string &err) {
    if (depth > kRewriteRulePackMaxNestingDepth) {
      err = "JSON nesting depth limit (32) exceeded";
      return false;
    }
    skipWs();
    if (pos_ >= s_.size()) {
      err = "unexpected end of JSON input";
      return false;
    }
    const char c = s_[pos_];
    if (c == '"') {
      std::string str;
      if (!parseString(str, err)) return false;
      out.val = std::move(str);
      return true;
    }
    if (c == '{') return parseObject(out, depth, err);
    if (c == '[') return parseArray(out, depth, err);
    if (s_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out.val = true;
      return true;
    }
    if (s_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out.val = false;
      return true;
    }
    if (s_.substr(pos_, 4) == "null") {
      pos_ += 4;
      out.val = nullptr;
      return true;
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      return parseNumber(out, err);
    }
    err = std::string("unexpected character '") + c + "' in JSON";
    return false;
  }

  std::string_view s_;
  std::size_t pos_ = 0;
};

bool readOptionalString(const JsonNode &obj,
                        std::string_view key,
                        std::string &target,
                        std::string &err) {
  const auto *n = obj.find(key);
  if (!n) return true;
  if (const auto *s = n->asString()) {
    target = *s;
    return true;
  }
  err = "field '" + std::string(key) + "' must be a string";
  return false;
}

bool readStringList(const JsonNode &obj,
                    std::string_view key,
                    std::vector<std::string> &out,
                    std::string &err) {
  const auto *n = obj.find(key);
  if (!n) return true;
  const auto *arr = n->asArray();
  if (!arr) {
    err = "field '" + std::string(key) + "' must be an array of strings";
    return false;
  }
  for (const auto &el : *arr) {
    const auto *s = el.asString();
    if (!s || s->empty()) {
      err = "field '" + std::string(key) + "' entries must be non-empty strings";
      return false;
    }
    out.push_back(*s);
  }
  return true;
}

bool parseMatchKind(std::string_view text, RewriteMatchKind &out) {
  const std::string low = lowerAscii(trimAscii(text));
  if (low == "functioncall" || low == "function_call" || low == "function") {
    out = RewriteMatchKind::FunctionCall;
    return true;
  }
  if (low == "keywordsequence" || low == "keyword_sequence" || low == "keyword") {
    out = RewriteMatchKind::KeywordSequence;
    return true;
  }
  if (low == "cstnode" || low == "cst_node" || low == "cst") {
    out = RewriteMatchKind::CstNode;
    return true;
  }
  if (low == "regex" || low == "regexp") {
    out = RewriteMatchKind::Regex;
    return true;
  }
  return false;
}

bool matchesDialectList(const std::vector<std::string> &list, Dialect dialect) {
  if (list.empty()) return true;
  const std::string active = lowerAscii(compiler::dialectName(dialect));
  for (const auto &entry : list) {
    const std::string want = lowerAscii(trimAscii(entry));
    if (want == "*" || want == "all" || want == active) return true;
    if ((want == "postgres" || want == "pg") && active == "postgresql") return true;
    if ((want == "mssql" || want == "tsql") && active == "sqlserver") return true;
  }
  return false;
}

std::string expandTemplate(std::string_view tmpl,
                           std::string_view fullMatch,
                           const std::vector<std::string> &captures,
                           std::string_view fullArgs) {
  std::string out;
  out.reserve(tmpl.size() + fullMatch.size());
  for (std::size_t i = 0; i < tmpl.size(); ++i) {
    if (tmpl[i] == '$' && i + 1 < tmpl.size()) {
      const char next = tmpl[i + 1];
      if (next == '$') {
        out.push_back('$');
        ++i;
        continue;
      }
      if (next == '0' || next == '&') {
        out.append(fullMatch);
        ++i;
        continue;
      }
      if (next >= '1' && next <= '9') {
        const std::size_t idx = static_cast<std::size_t>(next - '1');
        if (idx < captures.size()) {
          out.append(captures[idx]);
        }
        ++i;
        continue;
      }
      if (tmpl.substr(i, 7) == "${args}") {
        out.append(fullArgs);
        i += 6;
        continue;
      }
    }
    out.push_back(tmpl[i]);
  }
  return out;
}

std::vector<std::string> splitWordsUpper(std::string_view text) {
  std::vector<std::string> words;
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
    if (i >= text.size()) break;
    const std::size_t start = i;
    while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
    words.push_back(upperAscii(text.substr(start, i - start)));
  }
  return words;
}

std::vector<std::string> splitQualifiedNameUpper(std::string_view text) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t dot = text.find('.', start);
    const std::string_view seg = (dot == std::string_view::npos)
        ? text.substr(start)
        : text.substr(start, dot - start);
    const std::string trimmed = upperAscii(trimAscii(seg));
    if (!trimmed.empty()) parts.push_back(trimmed);
    if (dot == std::string_view::npos) break;
    start = dot + 1;
  }
  return parts;
}

struct CandidateEdit {
  SourceRange range;
  std::string replacement;
  std::string ruleId;
  std::string title;
  int priority = 0;
  std::string note;
  std::size_t ruleOrder = 0;
  FidelityRiskLevel fidelity = FidelityRiskLevel::Exact;
};

bool parseFidelityLevel(std::string_view raw, FidelityRiskLevel &out) {
  const std::string low = lowerAscii(trimAscii(raw));
  if (low == "exact") { out = FidelityRiskLevel::Exact; return true; }
  if (low == "semantic_diff" || low == "semanticdiff") { out = FidelityRiskLevel::SemanticDiff; return true; }
  if (low == "emulated") { out = FidelityRiskLevel::Emulated; return true; }
  if (low == "manual_review" || low == "manualreview") { out = FidelityRiskLevel::ManualReview; return true; }
  return false;
}

bool typeFamilyMatchesLabel(compiler::TypeFamily fam, std::string_view label) {
  const std::string low = lowerAscii(trimAscii(label));
  if (low.empty() || low == "any" || low == "*") return true;
  using TF = compiler::TypeFamily;
  if (low == "integer" || low == "int") return fam == TF::Integer;
  if (low == "decimal") return fam == TF::Decimal;
  if (low == "floating" || low == "float" || low == "double") return fam == TF::Floating;
  if (low == "numeric" || low == "number") {
    return fam == TF::Integer || fam == TF::Numeric || fam == TF::Decimal || fam == TF::Floating;
  }
  if (low == "string" || low == "text" || low == "varchar" || low == "char") {
    return fam == TF::String || fam == TF::Character || fam == TF::VarCharacter;
  }
  if (low == "boolean" || low == "bool") return fam == TF::Boolean;
  if (low == "date") return fam == TF::Date;
  if (low == "time") return fam == TF::Time;
  if (low == "timestamp") return fam == TF::Timestamp;
  if (low == "temporal") {
    return fam == TF::Date || fam == TF::Time || fam == TF::Timestamp || fam == TF::Interval;
  }
  if (low == "binary" || low == "bytes" || low == "blob") {
    return fam == TF::Binary || fam == TF::VarBinary || fam == TF::Bytes;
  }
  return false;
}

bool targetHasFeature(Dialect targetDialect, std::string_view featureName) {
  const std::string low = lowerAscii(trimAscii(featureName));
  const auto &spec = compiler::dialectSpecFor(targetDialect);
  if (low == "qualify") return spec.supportsQualify;
  if (low == "returning") return spec.supportsReturning;
  if (low == "on_conflict" || low == "onconflict") return spec.supportsOnConflict;
  if (low == "lateral") return spec.supportsLateral;
  if (low == "distinct_on") return spec.supportsDistinctOn;
  if (low == "ilike") return spec.supportsIlike;
  if (low == "cte" || low == "recursive_cte") return spec.supportsRecursiveKeyword;
  if (low == "grouping_sets") return spec.supportsGroupingSets;
  if (low == "full_outer_join") return spec.supportsFullOuterJoin;
  return true;
}

const compiler::ModelExpression *findCallExprAtRange(
    const compiler::Compilation &comp,
    SourceRange targetRange,
    const compiler::ModelStatement **outStmt) {
  const compiler::ModelExpression *best = nullptr;
  std::size_t bestSpan = static_cast<std::size_t>(-1);
  for (const auto &stmt : comp.model.queries) {
    for (const auto &expr : stmt.expressions) {
      if (expr.origin.begin <= targetRange.begin && expr.origin.end >= targetRange.end &&
          expr.origin.end >= expr.origin.begin) {
        const std::size_t span = expr.origin.end - expr.origin.begin;
        if (compiler::isModelCallExpr(expr) && span < bestSpan) {
          best = &expr;
          bestSpan = span;
          if (outStmt) *outStmt = &stmt;
        }
      }
    }
  }
  return best;
}

bool evaluateRuleGuard(const RewriteRule &rule,
                       Dialect sourceDialect,
                       Dialect targetDialect,
                       const compiler::Compilation *comp,
                       SourceRange matchRange,
                       std::string &reasonOut) {
  const auto &g = rule.where;
  if (g.empty()) return true;

  if (g.requireEmptyStringIsNull.has_value()) {
    const bool srcEmptyIsNull = compiler::dialectSpecFor(sourceDialect).emptyStringIsNull;
    if (srcEmptyIsNull != *g.requireEmptyStringIsNull) {
      reasonOut = "source dialect empty-string-is-NULL semantics do not match guard";
      return false;
    }
  }

  for (const auto &feat : g.requireTargetFeatures) {
    if (!targetHasFeature(targetDialect, feat)) {
      reasonOut = "target dialect lacks required feature '" + feat + "'";
      return false;
    }
  }

  const bool needsExpr = g.minArgs.has_value() || g.maxArgs.has_value() ||
                         !g.argTypeFamilies.empty() || !g.requireNonNullArgs.empty();
  if (!needsExpr) return true;
  if (!comp) {
    reasonOut = "semantic compilation unavailable for typed guard";
    return false;
  }

  const compiler::ModelStatement *stmt = nullptr;
  const compiler::ModelExpression *call = findCallExprAtRange(*comp, matchRange, &stmt);
  if (!call || !stmt) {
    reasonOut = "matching call expression not found in semantic model";
    return false;
  }

  const std::size_t arity = call->operands.size();
  if (g.minArgs.has_value() && arity < *g.minArgs) {
    reasonOut = "argument count " + std::to_string(arity) + " < minArgs " + std::to_string(*g.minArgs);
    return false;
  }
  if (g.maxArgs.has_value() && arity > *g.maxArgs) {
    reasonOut = "argument count " + std::to_string(arity) + " > maxArgs " + std::to_string(*g.maxArgs);
    return false;
  }

  for (std::size_t i = 0; i < g.argTypeFamilies.size() && i < arity; ++i) {
    const auto opId = call->operands[i];
    if (opId >= stmt->expressions.size()) {
      reasonOut = "operand " + std::to_string(i) + " missing from semantic model";
      return false;
    }
    const compiler::SqlType &st = comp->model.types.get(stmt->expressions[opId].sqlType);
    if (!typeFamilyMatchesLabel(st.family, g.argTypeFamilies[i])) {
      reasonOut = "operand " + std::to_string(i) + " type does not match '" + g.argTypeFamilies[i] + "'";
      return false;
    }
  }

  for (std::size_t idx : g.requireNonNullArgs) {
    if (idx >= arity) {
      reasonOut = "nonNullArgs index " + std::to_string(idx) + " out of range";
      return false;
    }
    const auto opId = call->operands[idx];
    if (opId >= stmt->expressions.size()) {
      reasonOut = "operand " + std::to_string(idx) + " missing from semantic model";
      return false;
    }
    const compiler::SqlType &st = comp->model.types.get(stmt->expressions[opId].sqlType);
    if (st.nullability != compiler::Nullability::NotNull) {
      reasonOut = "operand " + std::to_string(idx) + " is not provably NOT NULL";
      return false;
    }
  }
  return true;
}

bool validRange(std::string_view sql, SourceRange r) {
  return r.begin <= r.end && r.end <= sql.size();
}

bool rangesOverlap(SourceRange a, SourceRange b) {
  const bool aEmpty = (a.begin == a.end);
  const bool bEmpty = (b.begin == b.end);
  if (aEmpty && bEmpty) return a.begin == b.begin;
  if (aEmpty) return a.begin > b.begin && a.begin < b.end;
  if (bEmpty) return b.begin > a.begin && b.begin < a.end;
  return a.begin < b.end && b.begin < a.end;
}

bool hasCommentInside(const std::vector<SourceRange> &commentRanges, SourceRange span) {
  for (const auto &cr : commentRanges) {
    if (cr.begin >= span.begin && cr.end <= span.end && cr.begin < cr.end) {
      return true;
    }
  }
  return false;
}

void collectFunctionCallMatches(std::string_view sql,
                                const std::vector<Token> &sigToks,
                                const RewriteRule &rule,
                                std::size_t ruleOrder,
                                std::vector<CandidateEdit> &out) {
  const auto parts = splitQualifiedNameUpper(rule.pattern);
  if (parts.empty()) return;
  const bool isQualified = parts.size() > 1;
  const std::size_t seqTokLen = parts.size() * 2 - 1; // word (. word)*

  for (std::size_t i = 0; i + seqTokLen < sigToks.size(); ++i) {
    // Do not match an unqualified function name preceded by a dot (e.g. schema.nvl).
    if (!isQualified && i > 0 && sigToks[i - 1].kind == TokenKind::Symbol &&
        sigToks[i - 1].value == ".") {
      continue;
    }

    bool nameMatched = true;
    for (std::size_t p = 0; p < parts.size(); ++p) {
      const auto &tk = sigToks[i + p * 2];
      if ((tk.kind != TokenKind::Word && tk.kind != TokenKind::Identifier) ||
          upperAscii(tk.value) != parts[p]) {
        nameMatched = false;
        break;
      }
      if (p + 1 < parts.size()) {
        const auto &dot = sigToks[i + p * 2 + 1];
        if (dot.kind != TokenKind::Symbol || dot.value != ".") {
          nameMatched = false;
          break;
        }
      }
    }
    if (!nameMatched) continue;

    const std::size_t lparenIdx = i + seqTokLen;
    if (sigToks[lparenIdx].kind != TokenKind::Symbol || sigToks[lparenIdx].value != "(") {
      continue;
    }
    const SourceRange nameStart = sigToks[i].range;
    const SourceRange lpRange = sigToks[lparenIdx].range;
    if (!validRange(sql, nameStart) || !validRange(sql, lpRange)) continue;

    int parenDepth = 1;
    int bracketDepth = 0;
    int braceDepth = 0;
    std::size_t argStartByte = lpRange.end;
    std::vector<std::string> args;
    std::size_t rparenIdx = sigToks.size();

    for (std::size_t j = lparenIdx + 1; j < sigToks.size(); ++j) {
      const auto &tk = sigToks[j];
      if (!validRange(sql, tk.range)) break;
      if (tk.kind == TokenKind::Symbol) {
        if (tk.value == "(") {
          ++parenDepth;
        } else if (tk.value == ")") {
          --parenDepth;
          if (parenDepth == 0) {
            const std::string rawArg =
                trimAscii(sql.substr(argStartByte, tk.range.begin - argStartByte));
            if (!args.empty() || !rawArg.empty()) {
              args.push_back(rawArg);
            }
            rparenIdx = j;
            break;
          }
        } else if (tk.value == "[") {
          ++bracketDepth;
        } else if (tk.value == "]" && bracketDepth > 0) {
          --bracketDepth;
        } else if (tk.value == "{") {
          ++braceDepth;
        } else if (tk.value == "}" && braceDepth > 0) {
          --braceDepth;
        } else if (tk.value == "," && parenDepth == 1 && bracketDepth == 0 && braceDepth == 0) {
          args.push_back(trimAscii(sql.substr(argStartByte, tk.range.begin - argStartByte)));
          argStartByte = tk.range.end;
        }
      }
    }
    if (rparenIdx >= sigToks.size()) continue; // Unclosed call

    const SourceRange rpRange = sigToks[rparenIdx].range;
    const SourceRange fullRange{nameStart.begin, rpRange.end};
    if (!validRange(sql, fullRange) || fullRange.begin >= fullRange.end) continue;

    const std::string_view fullMatch = sql.substr(fullRange.begin, fullRange.end - fullRange.begin);
    const std::string fullArgs = trimAscii(sql.substr(lpRange.end, rpRange.begin - lpRange.end));
    const std::string repl = expandTemplate(rule.replacement, fullMatch, args, fullArgs);

    out.push_back(CandidateEdit{fullRange, repl, rule.id, rule.title, rule.priority, rule.note, ruleOrder});
  }
}

void collectKeywordSequenceMatches(std::string_view sql,
                                   const std::vector<Token> &sigToks,
                                   const std::vector<SourceRange> &commentRanges,
                                   const RewriteRule &rule,
                                   std::size_t ruleOrder,
                                   std::vector<CandidateEdit> &out) {
  const auto words = splitWordsUpper(rule.pattern);
  if (words.empty()) return;

  for (std::size_t i = 0; i + words.size() <= sigToks.size(); ++i) {
    bool matched = true;
    for (std::size_t k = 0; k < words.size(); ++k) {
      const auto &tk = sigToks[i + k];
      if (tk.kind != TokenKind::Word || upperAscii(tk.value) != words[k]) {
        matched = false;
        break;
      }
    }
    if (!matched) continue;

    const SourceRange fullRange{sigToks[i].range.begin, sigToks[i + words.size() - 1].range.end};
    if (!validRange(sql, fullRange) || fullRange.begin >= fullRange.end) continue;
    if (hasCommentInside(commentRanges, fullRange)) continue;

    const std::string_view fullMatch = sql.substr(fullRange.begin, fullRange.end - fullRange.begin);
    std::vector<std::string> caps;
    caps.reserve(words.size());
    for (std::size_t k = 0; k < words.size(); ++k) {
      const auto r = sigToks[i + k].range;
      caps.emplace_back(sql.substr(r.begin, r.end - r.begin));
    }
    const std::string repl = expandTemplate(rule.replacement, fullMatch, caps, fullMatch);
    out.push_back(CandidateEdit{fullRange, repl, rule.id, rule.title, rule.priority, rule.note, ruleOrder});
  }
}

void collectCstNodeMatches(std::string_view sql,
                           const cst::RedNode &root,
                           const RewriteRule &rule,
                           std::size_t ruleOrder,
                           std::vector<CandidateEdit> &out) {
  const std::string rawPat = trimAscii(rule.pattern);
  std::string wantKind = rawPat;
  std::string wantPrefix;
  if (const std::size_t colon = rawPat.find(':'); colon != std::string::npos) {
    wantKind = trimAscii(std::string_view(rawPat).substr(0, colon));
    wantPrefix = upperAscii(trimAscii(std::string_view(rawPat).substr(colon + 1)));
  }
  const std::string wantKindLow = lowerAscii(wantKind);

  std::function<void(const cst::RedNode &)> walk = [&](const cst::RedNode &node) {
    if (node.isToken()) return;
    const std::string nodeKindLow = lowerAscii(cst::syntaxKindName(node.kind()));
    if (nodeKindLow == wantKindLow) {
      const SourceRange rng = node.textRange();
      if (validRange(sql, rng) && rng.begin < rng.end) {
        const std::string_view text = sql.substr(rng.begin, rng.end - rng.begin);
        const std::string trimmedUpper = upperAscii(trimAscii(text));
        if (wantPrefix.empty() || trimmedUpper.rfind(wantPrefix, 0) == 0) {
          std::vector<std::string> childCaps;
          for (const auto &ch : node.children()) {
            if (!ch) continue;
            if (ch->isToken() &&
                (ch->kind() == cst::SyntaxKind::WhitespaceTrivia ||
                 ch->kind() == cst::SyntaxKind::NewlineTrivia ||
                 ch->kind() == cst::SyntaxKind::LineCommentTrivia ||
                 ch->kind() == cst::SyntaxKind::BlockCommentTrivia)) {
              continue;
            }
            const SourceRange cr = ch->textRange();
            if (validRange(sql, cr) && cr.begin < cr.end) {
              childCaps.emplace_back(trimAscii(sql.substr(cr.begin, cr.end - cr.begin)));
            }
          }
          const std::string repl = expandTemplate(rule.replacement, text, childCaps, text);
          out.push_back(CandidateEdit{rng, repl, rule.id, rule.title, rule.priority, rule.note, ruleOrder});
        }
      }
    }
    for (const auto &child : node.children()) {
      if (child) walk(*child);
    }
  };
  walk(root);
}

bool collectRegexMatches(std::string_view sql,
                         const RewriteRule &rule,
                         std::size_t ruleOrder,
                         std::vector<CandidateEdit> &out,
                         std::vector<Diagnostic> &diags) {
  std::string rxErr;
  const auto rx = getCachedRegex(rule.pattern, std::regex::ECMAScript, &rxErr);
  if (!rx) {
    diags.push_back(Diagnostic{DiagnosticCode::InvalidQueryShape,
                               {0, 0},
                               "Rewrite rule '" + rule.id + "' invalid regex: " + rxErr,
                               {},
                               {},
                               DiagnosticSeverity::Error,
                               rule.id});
    return false;
  }

  const std::string sqlStr(sql);
  try {
    std::sregex_iterator it(sqlStr.begin(), sqlStr.end(), *rx);
    const std::sregex_iterator end;
    for (; it != end; ++it) {
      const auto &m = *it;
      if (m.length() == 0) continue;
      const std::size_t begin = static_cast<std::size_t>(m.position());
      const std::size_t finish = begin + static_cast<std::size_t>(m.length());
      if (finish > sql.size()) continue;
      std::vector<std::string> caps;
      for (std::size_t g = 1; g < m.size() && g <= 9; ++g) {
        caps.push_back(m[g].matched ? m[g].str() : std::string{});
      }
      const std::string_view fullMatch = sql.substr(begin, finish - begin);
      const std::string repl = expandTemplate(rule.replacement, fullMatch, caps, fullMatch);
      out.push_back(CandidateEdit{{begin, finish}, repl, rule.id, rule.title, rule.priority, rule.note, ruleOrder});
    }
  } catch (const std::regex_error &e) {
    diags.push_back(Diagnostic{DiagnosticCode::ResourceLimit,
                               {0, 0},
                               "Rewrite rule '" + rule.id + "' regex execution failed: " + e.what(),
                               {},
                               {},
                               DiagnosticSeverity::Error,
                               rule.id});
    return false;
  }
  return true;
}

} // namespace

bool parseRewriteRulePackJson(std::string_view json,
                              RewriteRulePack &out,
                              std::string *errorOut) {
  auto fail = [&](std::string msg) {
    if (errorOut) *errorOut = std::move(msg);
    return false;
  };

  if (json.size() > kRewriteRulePackMaxBytes) {
    return fail("rewrite rule pack JSON exceeds maximum size of 256 KB");
  }

  JsonNode root;
  std::string err;
  StrictJsonParser parser(json);
  if (!parser.parseRoot(root, err)) {
    return fail(err);
  }
  if (!root.asObject()) {
    return fail("rewrite rule pack root must be a JSON object");
  }

  RewriteRulePack pack;
  if (!readOptionalString(root, "name", pack.name, err)) return fail(err);
  if (!readOptionalString(root, "version", pack.version, err)) return fail(err);
  if (!readOptionalString(root, "description", pack.description, err)) return fail(err);

  const JsonNode *rulesNode = root.find("rules");
  if (!rulesNode || !rulesNode->asArray()) {
    return fail("rewrite rule pack requires a 'rules' array");
  }

  pack.rules.reserve(rulesNode->asArray()->size());
  for (const auto &el : *rulesNode->asArray()) {
    if (!el.asObject()) {
      return fail("each entry in 'rules' must be a JSON object");
    }
    RewriteRule rule;
    if (!readOptionalString(el, "id", rule.id, err)) return fail(err);
    rule.id = trimAscii(rule.id);
    if (rule.id.empty()) {
      return fail("rewrite rule requires non-empty 'id'");
    }
    if (!readOptionalString(el, "title", rule.title, err)) return fail(err);
    if (!readOptionalString(el, "description", rule.description, err)) return fail(err);
    if (!readOptionalString(el, "note", rule.note, err)) return fail(err);
    if (!readOptionalString(el, "replacement", rule.replacement, err)) return fail(err);

    if (const auto *n = el.find("enabled")) {
      const auto *b = n->asBool();
      if (!b) return fail("rewrite rule '" + rule.id + "': 'enabled' must be a boolean");
      rule.enabled = *b;
    }
    if (const auto *n = el.find("priority")) {
      const auto *iv = n->asInt();
      if (!iv) return fail("rewrite rule '" + rule.id + "': 'priority' must be an integer");
      rule.priority = static_cast<int>(*iv);
    }
    if (const auto *n = el.find("fidelity")) {
      const auto *fs = n->asString();
      if (!fs || !parseFidelityLevel(*fs, rule.fidelity)) {
        return fail("rewrite rule '" + rule.id + "': invalid 'fidelity' level");
      }
    }
    if (const auto *w = el.find("where")) {
      if (!w->asObject()) return fail("rewrite rule '" + rule.id + "': 'where' must be an object");
      if (const auto *n = w->find("minArgs")) {
        const auto *iv = n->asInt();
        if (!iv || *iv < 0) return fail("rewrite rule '" + rule.id + "': 'where.minArgs' must be a non-negative integer");
        rule.where.minArgs = static_cast<std::size_t>(*iv);
      }
      if (const auto *n = w->find("maxArgs")) {
        const auto *iv = n->asInt();
        if (!iv || *iv < 0) return fail("rewrite rule '" + rule.id + "': 'where.maxArgs' must be a non-negative integer");
        rule.where.maxArgs = static_cast<std::size_t>(*iv);
      }
      if (!readStringList(*w, "argTypes", rule.where.argTypeFamilies, err)) return fail(err);
      if (!readStringList(*w, "targetFeatures", rule.where.requireTargetFeatures, err)) return fail(err);
      if (const auto *nn = w->find("nonNullArgs")) {
        const auto *arr = nn->asArray();
        if (!arr) return fail("rewrite rule '" + rule.id + "': 'where.nonNullArgs' must be an integer array");
        for (const auto &item : *arr) {
          const auto *iv = item.asInt();
          if (!iv || *iv < 0) return fail("rewrite rule '" + rule.id + "': 'where.nonNullArgs' entries must be >= 0");
          rule.where.requireNonNullArgs.push_back(static_cast<std::size_t>(*iv));
        }
      }
      if (const auto *es = w->find("emptyStringIsNull")) {
        const auto *bv = es->asBool();
        if (!bv) return fail("rewrite rule '" + rule.id + "': 'where.emptyStringIsNull' must be a boolean");
        rule.where.requireEmptyStringIsNull = *bv;
      }
    }

    if (!readStringList(el, "sourceDialects", rule.sourceDialects, err)) return fail(err);
    if (!readStringList(el, "source_dialects", rule.sourceDialects, err)) return fail(err);
    if (!readStringList(el, "targetDialects", rule.targetDialects, err)) return fail(err);
    if (!readStringList(el, "target_dialects", rule.targetDialects, err)) return fail(err);

    const JsonNode *mkNode = el.find("matchKind");
    if (!mkNode) mkNode = el.find("match_kind");
    if (!mkNode || !mkNode->asString()) {
      return fail("rewrite rule '" + rule.id + "' requires string 'matchKind'");
    }
    if (!parseMatchKind(*mkNode->asString(), rule.matchKind)) {
      return fail("rewrite rule '" + rule.id + "': unknown matchKind '" + *mkNode->asString() + "'");
    }

    if (!readOptionalString(el, "pattern", rule.pattern, err)) return fail(err);
    if (rule.pattern.empty()) {
      return fail("rewrite rule '" + rule.id + "' requires non-empty 'pattern'");
    }

    if (rule.matchKind == RewriteMatchKind::Regex) {
      if (rule.pattern.size() > kRewriteRuleMaxRegexLength) {
        return fail("rewrite rule '" + rule.id + "': regex pattern exceeds maximum length");
      }
      std::string rxErr;
      if (!getCachedRegex(rule.pattern, std::regex::ECMAScript, &rxErr)) {
        return fail("rewrite rule '" + rule.id + "': invalid regex: " + rxErr);
      }
    }

    pack.rules.push_back(std::move(rule));
  }

  out = std::move(pack);
  return true;
}

const char *fidelityRiskLevelName(FidelityRiskLevel level) noexcept {
  switch (level) {
  case FidelityRiskLevel::Exact: return "exact";
  case FidelityRiskLevel::SemanticDiff: return "semantic_diff";
  case FidelityRiskLevel::Emulated: return "emulated";
  case FidelityRiskLevel::ManualReview: return "manual_review";
  }
  return "exact";
}

RewritePackResult previewRewriteRulePackWithContext(
    Dialect sourceDialect,
    Dialect targetDialect,
    std::string_view sql,
    const RewriteRulePack &pack,
    const compiler::CatalogSnapshot *catalog,
    const compiler::LanguageOptions &options) {
  RewritePackResult result;
  result.ok = true;
  result.rewrittenSql = std::string(sql);

  bool needsTokens = false;
  bool needsCst = false;
  std::vector<std::size_t> activeIndices;
  activeIndices.reserve(pack.rules.size());

  for (std::size_t i = 0; i < pack.rules.size(); ++i) {
    const auto &rule = pack.rules[i];
    if (!rule.enabled) continue;
    if (!matchesDialectList(rule.sourceDialects, sourceDialect)) continue;
    if (!matchesDialectList(rule.targetDialects, targetDialect)) continue;
    activeIndices.push_back(i);
    if (rule.matchKind == RewriteMatchKind::FunctionCall ||
        rule.matchKind == RewriteMatchKind::KeywordSequence) {
      needsTokens = true;
    } else if (rule.matchKind == RewriteMatchKind::CstNode) {
      needsCst = true;
    }
  }

  if (activeIndices.empty() || sql.empty()) {
    return result;
  }

  std::shared_ptr<compiler::Compilation> comp;
  std::vector<Token> sigToks;
  std::vector<SourceRange> commentRanges;
  if (needsTokens) {
    compiler::NameResolutionContext names;
    names.dialect = sourceDialect;
    comp = compiler::compile(sourceDialect, std::string(sql), options, catalog, names);
    if (comp) {
      sigToks.reserve(comp->tokens.size());
      for (const auto &tk : comp->tokens) {
        if (tk.kind == TokenKind::End) continue;
        if (tk.kind == TokenKind::Comment) {
          commentRanges.push_back(tk.range);
          continue;
        }
        sigToks.push_back(tk);
      }
    }
  }

  std::shared_ptr<const cst::RedNode> cstRoot;
  if (needsCst) {
    const auto cstRes = cst::parseSqlCst(sourceDialect, sql);
    cstRoot = cstRes.redRoot();
  }

  std::vector<CandidateEdit> candidates;
  for (const std::size_t idx : activeIndices) {
    const auto &rule = pack.rules[idx];
    std::vector<CandidateEdit> ruleMatches;
    switch (rule.matchKind) {
    case RewriteMatchKind::FunctionCall:
      collectFunctionCallMatches(sql, sigToks, rule, idx, ruleMatches);
      break;
    case RewriteMatchKind::KeywordSequence:
      collectKeywordSequenceMatches(sql, sigToks, commentRanges, rule, idx, ruleMatches);
      break;
    case RewriteMatchKind::CstNode:
      if (cstRoot) {
        collectCstNodeMatches(sql, *cstRoot, rule, idx, ruleMatches);
      }
      break;
    case RewriteMatchKind::Regex:
      if (!collectRegexMatches(sql, rule, idx, ruleMatches, result.diagnostics)) {
        result.ok = false;
      }
      break;
    }
    for (auto &cand : ruleMatches) {
      cand.fidelity = rule.fidelity;
      std::string guardReason;
      if (!evaluateRuleGuard(rule, sourceDialect, targetDialect, comp.get(), cand.range, guardReason)) {
        result.skippedGuards.push_back(RewriteSkippedGuard{
            cand.range, cand.ruleId, cand.title, std::move(guardReason)});
        continue;
      }
      candidates.push_back(std::move(cand));
    }
  }

  // Resolve conflicts deterministically: highest priority first, then earlier
  // start offset, then longer span, then declaration order in pack.
  std::sort(candidates.begin(), candidates.end(),
            [](const CandidateEdit &a, const CandidateEdit &b) {
              if (a.priority != b.priority) return a.priority > b.priority;
              if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
              const std::size_t aLen = a.range.end - a.range.begin;
              const std::size_t bLen = b.range.end - b.range.begin;
              if (aLen != bLen) return aLen > bLen;
              return a.ruleOrder < b.ruleOrder;
            });

  std::vector<CandidateEdit> accepted;
  accepted.reserve(candidates.size());
  for (auto &cand : candidates) {
    bool conflicted = false;
    for (const auto &acc : accepted) {
      if (rangesOverlap(cand.range, acc.range)) {
        result.skippedConflicts.push_back(RewriteSkippedConflict{
            cand.range,
            cand.ruleId,
            cand.title,
            acc.ruleId,
            "overlaps higher-priority or earlier edit from rule '" + acc.ruleId + "'"});
        conflicted = true;
        break;
      }
    }
    if (!conflicted) {
      accepted.push_back(std::move(cand));
    }
  }

  // Sort accepted edits ascending by byte offset and build rewritten SQL in one pass.
  std::sort(accepted.begin(), accepted.end(),
            [](const CandidateEdit &a, const CandidateEdit &b) {
              if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
              return a.range.end < b.range.end;
            });

  std::string out;
  out.reserve(sql.size() + 64);
  std::size_t cursor = 0;
  result.appliedEdits.reserve(accepted.size());
  for (const auto &acc : accepted) {
    if (acc.range.begin > cursor) {
      out.append(sql.substr(cursor, acc.range.begin - cursor));
    }
    out.append(acc.replacement);
    cursor = acc.range.end;
    result.appliedEdits.push_back(RewriteAppliedEdit{
        TextEdit{acc.range, acc.replacement},
        acc.ruleId,
        acc.title,
        acc.priority,
        acc.note,
        acc.fidelity});
  }
  if (cursor < sql.size()) {
    out.append(sql.substr(cursor));
  }
  result.rewrittenSql = std::move(out);
  return result;
}

RewritePackResult previewRewriteRulePack(Dialect sourceDialect,
                                         Dialect targetDialect,
                                         std::string_view sql,
                                         const RewriteRulePack &pack) {
  return previewRewriteRulePackWithContext(sourceDialect, targetDialect, sql, pack, nullptr, {});
}

RewritePackResult applyRewriteRulePack(Dialect sourceDialect,
                                       Dialect targetDialect,
                                       std::string_view sql,
                                       const RewriteRulePack &pack) {
  return previewRewriteRulePack(sourceDialect, targetDialect, sql, pack);
}

RewritePackResult applyRewriteRulePackWithContext(
    Dialect sourceDialect,
    Dialect targetDialect,
    std::string_view sql,
    const RewriteRulePack &pack,
    const compiler::CatalogSnapshot *catalog,
    const compiler::LanguageOptions &options) {
  return previewRewriteRulePackWithContext(sourceDialect, targetDialect, sql, pack, catalog, options);
}

RewriteRulePack builtinMigrationRewritePack() {
  RewriteRulePack pack;
  pack.name = "quesail-builtin-migration";
  pack.version = "1.0.0";
  pack.description = "Typed cross-dialect migration rules with fidelity classifications.";

  RewriteRule nvl;
  nvl.id = "oracle-nvl-to-coalesce";
  nvl.title = "NVL to COALESCE";
  nvl.sourceDialects = {"oracle"};
  nvl.targetDialects = {"postgresql", "mysql", "sqlserver", "sqlite"};
  nvl.priority = 10;
  nvl.matchKind = RewriteMatchKind::FunctionCall;
  nvl.fidelity = FidelityRiskLevel::Exact;
  nvl.where.minArgs = 2;
  nvl.where.maxArgs = 2;
  nvl.pattern = "NVL";
  nvl.replacement = "COALESCE(${args})";
  pack.rules.push_back(std::move(nvl));

  RewriteRule ifnull;
  ifnull.id = "mysql-ifnull-to-coalesce";
  ifnull.title = "IFNULL to COALESCE";
  ifnull.sourceDialects = {"mysql", "sqlite"};
  ifnull.targetDialects = {"postgresql", "oracle", "sqlserver"};
  ifnull.priority = 10;
  ifnull.matchKind = RewriteMatchKind::FunctionCall;
  ifnull.fidelity = FidelityRiskLevel::Exact;
  ifnull.where.minArgs = 2;
  ifnull.where.maxArgs = 2;
  ifnull.pattern = "IFNULL";
  ifnull.replacement = "COALESCE(${args})";
  pack.rules.push_back(std::move(ifnull));

  RewriteRule isnull;
  isnull.id = "tsql-isnull-to-coalesce";
  isnull.title = "ISNULL to COALESCE";
  isnull.sourceDialects = {"sqlserver"};
  isnull.targetDialects = {"postgresql", "mysql", "oracle", "sqlite"};
  isnull.priority = 10;
  isnull.matchKind = RewriteMatchKind::FunctionCall;
  isnull.fidelity = FidelityRiskLevel::SemanticDiff;
  isnull.where.minArgs = 2;
  isnull.where.maxArgs = 2;
  isnull.pattern = "ISNULL";
  isnull.replacement = "COALESCE(${args})";
  isnull.note = "ISNULL coerces result to first argument length/type; COALESCE promotes common type.";
  pack.rules.push_back(std::move(isnull));

  RewriteRule len;
  len.id = "tsql-len-to-length";
  len.title = "LEN to LENGTH";
  len.sourceDialects = {"sqlserver"};
  len.targetDialects = {"postgresql", "oracle", "sqlite", "mysql"};
  len.priority = 10;
  len.matchKind = RewriteMatchKind::FunctionCall;
  len.fidelity = FidelityRiskLevel::SemanticDiff;
  len.where.minArgs = 1;
  len.where.maxArgs = 1;
  len.where.argTypeFamilies = {"string"};
  len.pattern = "LEN";
  len.replacement = "LENGTH(${args})";
  len.note = "T-SQL LEN() ignores trailing spaces; target LENGTH() counts them.";
  pack.rules.push_back(std::move(len));

  return pack;
}

} // namespace quesail::sql::optimizer
