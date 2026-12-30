#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include <algorithm>
#include <cctype>
#include "regex_cache.hpp"
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

std::string lowerAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

std::string upperAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

std::string toSnakeCase(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (std::isupper(c)) {
      if (i > 0 && out.back() != '_' && !std::isupper(static_cast<unsigned char>(s[i - 1]))) {
        out.push_back('_');
      }
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if (c == '-' || c == ' ') {
      if (!out.empty() && out.back() != '_') out.push_back('_');
    } else {
      out.push_back(static_cast<char>(std::tolower(c)));
    }
  }
  return out;
}

std::string stripQuotes(std::string_view s) {
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                        (s.front() == '`' && s.back() == '`') ||
                        (s.front() == '[' && s.back() == ']'))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

bool validRange(const std::string &source, SourceRange r) {
  return r.begin < r.end && r.end <= source.size();
}

DiagnosticSeverity toDiagSeverity(int sevInt) {
  const auto sev = static_cast<LintSeverity>(sevInt);
  switch (sev) {
  case LintSeverity::Error: return DiagnosticSeverity::Error;
  case LintSeverity::Warning: return DiagnosticSeverity::Warning;
  case LintSeverity::Info: return DiagnosticSeverity::Info;
  case LintSeverity::Hint:
  case LintSeverity::Off:
  default: return DiagnosticSeverity::Hint;
  }
}

bool ruleAppliesToDialect(const CustomLintRule &rule, Dialect dialect) {
  if (rule.dialects.empty()) return true;
  const std::string active = lowerAscii(dialectName(dialect));
  for (const auto &d : rule.dialects) {
    const std::string want = lowerAscii(d);
    if (want == "*" || want == "all" || want == active) return true;
    if ((want == "postgres" || want == "pg") && active == "postgresql") return true;
    if ((want == "mssql" || want == "tsql") && active == "sqlserver") return true;
  }
  return false;
}

std::string renderTemplate(std::string_view tmpl,
                           const CustomLintRule &rule,
                           std::string_view matchText,
                           std::string_view objName,
                           std::string_view nodeKind) {
  std::string out(tmpl);
  auto replaceAll = [&](std::string_view needle, std::string_view repl) {
    std::size_t pos = 0;
    while ((pos = out.find(needle, pos)) != std::string::npos) {
      out.replace(pos, needle.size(), repl);
      pos += repl.size();
    }
  };
  const std::string mStr(matchText);
  const std::string nStr(objName.empty() ? matchText : objName);
  replaceAll("{{match}}", mStr);
  replaceAll("{{name}}", nStr);
  replaceAll("{{nodeKind}}", nodeKind);
  replaceAll("{{ruleId}}", rule.id);
  replaceAll("{{prefix}}", rule.requiredPrefix);
  replaceAll("{{lower}}", lowerAscii(nStr));
  replaceAll("{{upper}}", upperAscii(nStr));
  replaceAll("{{snake}}", toSnakeCase(nStr));
  return out;
}

Diagnostic makeCustomDiagnostic(const CustomLintRule &rule,
                                SourceRange range,
                                std::size_t stmtEnd,
                                std::string_view matchText,
                                std::string_view objName,
                                std::string_view nodeKind,
                                std::string_view defaultMsg) {
  const std::string msg = rule.message.empty()
      ? std::string(defaultMsg)
      : renderTemplate(rule.message, rule, matchText, objName, nodeKind);
  Diagnostic d{DiagnosticCode::InvalidQueryShape, range, msg, {}, {},
               toDiagSeverity(rule.severity), rule.id};
  if (rule.quickFix) {
    const auto &qft = *rule.quickFix;
    SourceRange editRange = range;
    switch (qft.position) {
    case CustomFixPosition::Replace: editRange = range; break;
    case CustomFixPosition::Before: editRange = {range.begin, range.begin}; break;
    case CustomFixPosition::After: editRange = {range.end, range.end}; break;
    case CustomFixPosition::AppendStatement: editRange = {stmtEnd, stmtEnd}; break;
    }
    const std::string title = qft.title.empty()
        ? ("Apply fix for " + rule.id)
        : renderTemplate(qft.title, rule, matchText, objName, nodeKind);
    const std::string repl = renderTemplate(qft.replacement, rule, matchText, objName, nodeKind);
    d.quickFixes.push_back(QuickFix{qft.id.empty() ? ("fix." + rule.id) : qft.id,
                                    title, qft.isPreferred, {TextEdit{editRange, repl}}});
  }
  return d;
}

std::vector<std::string> splitWords(std::string_view phrase) {
  std::vector<std::string> words;
  std::size_t i = 0;
  while (i < phrase.size()) {
    while (i < phrase.size() && std::isspace(static_cast<unsigned char>(phrase[i]))) ++i;
    if (i >= phrase.size()) break;
    const std::size_t start = i;
    while (i < phrase.size() && !std::isspace(static_cast<unsigned char>(phrase[i]))) ++i;
    words.push_back(upperAscii(std::string(phrase.substr(start, i - start))));
  }
  return words;
}

bool checkCaseStyle(std::string_view name, std::string_view style) {
  if (style.empty()) return true;
  const std::string lowStyle = lowerAscii(std::string(style));
  if (lowStyle == "lower") {
    for (unsigned char c : name) {
      if (std::isupper(c)) return false;
    }
    return true;
  }
  if (lowStyle == "upper") {
    for (unsigned char c : name) {
      if (std::islower(c)) return false;
    }
    return true;
  }
  if (lowStyle == "snake_case") {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front()))) return false;
    for (unsigned char c : name) {
      if (!(std::islower(c) || std::isdigit(c) || c == '_')) return false;
    }
    return true;
  }
  if (lowStyle == "camel_case") {
    if (name.empty() || !std::islower(static_cast<unsigned char>(name.front()))) return false;
    for (unsigned char c : name) {
      if (c == '_') return false;
    }
    return true;
  }
  return true;
}

std::string checkNamingViolations(const CustomLintRule &rule, std::string_view rawName) {
  const std::string name = stripQuotes(rawName);
  if (!rule.requiredPrefix.empty()) {
    if (lowerAscii(name).rfind(lowerAscii(rule.requiredPrefix), 0) != 0) {
      return "Identifier '" + name + "' must start with prefix '" + rule.requiredPrefix + "'";
    }
  }
  for (const auto &fp : rule.forbiddenPrefixes) {
    if (!fp.empty() && lowerAscii(name).rfind(lowerAscii(fp), 0) == 0) {
      return "Identifier '" + name + "' must not start with forbidden prefix '" + fp + "'";
    }
  }
  if (rule.maxLength > 0 && name.size() > rule.maxLength) {
    return "Identifier '" + name + "' exceeds maximum length " + std::to_string(rule.maxLength);
  }
  if (!checkCaseStyle(name, rule.caseStyle)) {
    return "Identifier '" + name + "' does not match case style '" + rule.caseStyle + "'";
  }
  if (!rule.regex.empty()) {
    if (const auto rx = getCachedRegex(rule.regex)) {
      try {
        if (!std::regex_match(name, *rx)) {
          return "Identifier '" + name + "' does not match required pattern '" + rule.regex + "'";
        }
      } catch (const std::regex_error &) {
      }
    }
  }
  return {};
}

bool matchesTarget(std::string_view ruleTarget, std::string_view objKind) {
  if (ruleTarget.empty()) return true;
  const std::string t = lowerAscii(std::string(ruleTarget));
  return t == "any" || t == "*" || t == lowerAscii(std::string(objKind));
}

bool isTableConstraintStarter(std::string_view upperWord) {
  return upperWord == "PRIMARY" || upperWord == "FOREIGN" || upperWord == "UNIQUE" ||
         upperWord == "CHECK" || upperWord == "CONSTRAINT" || upperWord == "INDEX" ||
         upperWord == "KEY" || upperWord == "FULLTEXT" || upperWord == "SPATIAL" ||
         upperWord == "PERIOD" || upperWord == "LIKE";
}

struct DeclaredColumn {
  std::string name;
  SourceRange range;
  bool hasInlineComment = false;
};

struct DeclaredObject {
  std::string kind; // table|view|index|procedure|function|trigger
  std::string name;
  std::string qualifiedName;
  SourceRange nameRange;
  std::size_t stmtEnd = 0;
  bool hasInlineTableComment = false;
  std::vector<DeclaredColumn> columns;
};

std::vector<DeclaredObject> extractDdlObjects(const std::vector<Token> &rawTokens,
                                              std::size_t sourceSize) {
  std::vector<Token> toks;
  toks.reserve(rawTokens.size());
  for (const auto &tk : rawTokens) {
    if (tk.kind != TokenKind::Comment && tk.kind != TokenKind::End) toks.push_back(tk);
  }
  auto skipQualName = [&](std::size_t &idx, std::string &lastName,
                          std::string &fullName, SourceRange &lastRange) -> bool {
    if (idx >= toks.size() ||
        (toks[idx].kind != TokenKind::Word && toks[idx].kind != TokenKind::Identifier)) {
      return false;
    }
    fullName.clear();
    for (;;) {
      lastName = stripQuotes(toks[idx].value);
      lastRange = toks[idx].range;
      if (!fullName.empty()) fullName.push_back('.');
      fullName += lowerAscii(lastName);
      if (idx + 2 < toks.size() && toks[idx + 1].kind == TokenKind::Symbol &&
          toks[idx + 1].value == "." &&
          (toks[idx + 2].kind == TokenKind::Word || toks[idx + 2].kind == TokenKind::Identifier)) {
        idx += 2;
      } else {
        ++idx;
        break;
      }
    }
    return true;
  };

  std::vector<DeclaredObject> objects;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word || upperAscii(toks[i].value) != "CREATE") continue;
    const bool atStmtStart = (i == 0 || (toks[i - 1].kind == TokenKind::Symbol && toks[i - 1].value == ";"));
    if (!atStmtStart) continue;

    std::size_t k = i + 1;
    while (k < toks.size() && toks[k].kind == TokenKind::Word) {
      const std::string uw = upperAscii(toks[k].value);
      if (uw == "OR" && k + 1 < toks.size() && upperAscii(toks[k + 1].value) == "REPLACE") {
        k += 2;
      } else if (uw == "TEMP" || uw == "TEMPORARY" || uw == "GLOBAL" || uw == "LOCAL" ||
                 uw == "UNIQUE" || uw == "MATERIALIZED" || uw == "CONCURRENTLY" ||
                 uw == "EXTERNAL") {
        ++k;
      } else {
        break;
      }
    }
    if (k >= toks.size() || toks[k].kind != TokenKind::Word) continue;
    const std::string kindUp = upperAscii(toks[k].value);
    if (kindUp != "TABLE" && kindUp != "VIEW" && kindUp != "INDEX" &&
        kindUp != "PROCEDURE" && kindUp != "FUNCTION" && kindUp != "TRIGGER") {
      continue;
    }
    ++k;
    if (k + 2 < toks.size() && toks[k].kind == TokenKind::Word &&
        upperAscii(toks[k].value) == "IF" &&
        upperAscii(toks[k + 1].value) == "NOT" &&
        upperAscii(toks[k + 2].value) == "EXISTS") {
      k += 3;
    }

    DeclaredObject obj;
    obj.kind = lowerAscii(kindUp);
    if (!skipQualName(k, obj.name, obj.qualifiedName, obj.nameRange)) continue;

    // Find statement end (right before ';', or sourceSize).
    std::size_t stmtEndTok = k;
    int paren = 0;
    while (stmtEndTok < toks.size()) {
      if (toks[stmtEndTok].kind == TokenKind::Symbol) {
        if (toks[stmtEndTok].value == "(") ++paren;
        else if (toks[stmtEndTok].value == ")" && paren > 0) --paren;
        else if (toks[stmtEndTok].value == ";" && paren == 0) break;
      }
      ++stmtEndTok;
    }
    obj.stmtEnd = (stmtEndTok < toks.size())
                      ? toks[stmtEndTok].range.begin
                      : sourceSize;

    // For CREATE TABLE (...) parse columns & inline COMMENT '...'
    if (obj.kind == "table" && k < stmtEndTok &&
        toks[k].kind == TokenKind::Symbol && toks[k].value == "(") {
      int depth = 0;
      std::size_t closeIdx = k;
      for (std::size_t j = k; j < stmtEndTok; ++j) {
        if (toks[j].kind == TokenKind::Symbol && toks[j].value == "(") ++depth;
        else if (toks[j].kind == TokenKind::Symbol && toks[j].value == ")") {
          --depth;
          if (depth == 0) {
            closeIdx = j;
            break;
          }
        }
      }
      if (closeIdx > k) {
        std::size_t itemStart = k + 1;
        depth = 0;
        for (std::size_t j = k + 1; j <= closeIdx; ++j) {
          const bool atComma = (j < closeIdx && depth == 0 &&
                                toks[j].kind == TokenKind::Symbol && toks[j].value == ",");
          const bool atEnd = (j == closeIdx);
          if (!atComma && !atEnd) {
            if (toks[j].kind == TokenKind::Symbol && toks[j].value == "(") ++depth;
            else if (toks[j].kind == TokenKind::Symbol && toks[j].value == ")" && depth > 0) --depth;
            continue;
          }
          if (itemStart < j &&
              (toks[itemStart].kind == TokenKind::Word || toks[itemStart].kind == TokenKind::Identifier)) {
            const std::string firstUp = upperAscii(toks[itemStart].value);
            if (!isTableConstraintStarter(firstUp)) {
              DeclaredColumn col;
              col.name = stripQuotes(toks[itemStart].value);
              col.range = toks[itemStart].range;
              for (std::size_t m = itemStart + 1; m + 1 < j; ++m) {
                if (toks[m].kind == TokenKind::Word &&
                    upperAscii(toks[m].value) == "COMMENT" &&
                    toks[m + 1].kind == TokenKind::String) {
                  col.hasInlineComment = true;
                  break;
                }
              }
              obj.columns.push_back(std::move(col));
            }
          }
          itemStart = j + 1;
        }
        // Check trailing table options for COMMENT '...'
        for (std::size_t m = closeIdx + 1; m + 1 < stmtEndTok; ++m) {
          if (toks[m].kind == TokenKind::Word &&
              upperAscii(toks[m].value) == "COMMENT" &&
              (toks[m + 1].kind == TokenKind::String ||
               (m + 2 < stmtEndTok && toks[m + 1].value == "=" &&
                toks[m + 2].kind == TokenKind::String))) {
            obj.hasInlineTableComment = true;
            break;
          }
        }
      }
    }
    objects.push_back(std::move(obj));
  }
  return objects;
}

void collectCommentOnTargets(const std::vector<Token> &rawTokens,
                             std::unordered_set<std::string> &tableComments,
                             std::unordered_set<std::string> &columnComments) {
  std::vector<Token> toks;
  for (const auto &tk : rawTokens) {
    if (tk.kind != TokenKind::Comment && tk.kind != TokenKind::End) toks.push_back(tk);
  }
  for (std::size_t i = 0; i + 3 < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word || upperAscii(toks[i].value) != "COMMENT" ||
        toks[i + 1].kind != TokenKind::Word || upperAscii(toks[i + 1].value) != "ON" ||
        toks[i + 2].kind != TokenKind::Word) {
      continue;
    }
    const std::string targetKind = upperAscii(toks[i + 2].value);
    if (targetKind != "TABLE" && targetKind != "COLUMN") continue;
    std::size_t k = i + 3;
    std::string fullName, lastName;
    while (k < toks.size() && (toks[k].kind == TokenKind::Word || toks[k].kind == TokenKind::Identifier)) {
      lastName = stripQuotes(toks[k].value);
      if (!fullName.empty()) fullName.push_back('.');
      fullName += lowerAscii(lastName);
      if (k + 2 < toks.size() && toks[k + 1].kind == TokenKind::Symbol && toks[k + 1].value == ".") {
        k += 2;
      } else {
        break;
      }
    }
    if (targetKind == "TABLE" && !lastName.empty()) {
      tableComments.insert(lowerAscii(lastName));
      tableComments.insert(fullName);
    } else if (targetKind == "COLUMN" && !fullName.empty()) {
      columnComments.insert(fullName);
      const std::size_t dot = fullName.rfind('.');
      if (dot != std::string::npos && dot > 0) {
        const std::size_t prevDot = fullName.rfind('.', dot - 1);
        const std::string tblCol = (prevDot == std::string::npos)
                                       ? fullName
                                       : fullName.substr(prevDot + 1);
        columnComments.insert(tblCol);
      }
    }
  }
}

void walkCst(const cst::RedNode &node,
             std::size_t depth,
             const std::string &source,
             const CustomLintRule &rule,
             const std::unordered_set<std::string> &wantKinds,
             const std::shared_ptr<const std::regex> &rx,
             std::vector<Diagnostic> &out) {
  if (node.isToken()) return;
  if (rule.maxDepth > 0 && depth > rule.maxDepth) return;
  const std::string kindStr = cst::syntaxKindName(node.kind());
  const std::string kindLow = lowerAscii(kindStr);
  const auto kids = node.children();
  if (wantKinds.count(kindLow) != 0 && kids.size() >= rule.minChildren) {
    const SourceRange r = node.textRange();
    if (validRange(source, r)) {
      const std::string text = source.substr(r.begin, r.end - r.begin);
      bool matched = true;
      if (!rule.textContains.empty() &&
          lowerAscii(text).find(lowerAscii(rule.textContains)) == std::string::npos) {
        matched = false;
      }
      if (matched && rx) {
        try {
          matched = std::regex_search(text, *rx);
        } catch (const std::regex_error &) {
          matched = false;
        }
      }
      if (matched) {
        out.push_back(makeCustomDiagnostic(
            rule, r, r.end, text, {}, kindStr,
            "CST node '" + kindStr + "' violates custom rule " + rule.id));
      }
    }
  }
  for (const auto &child : kids) {
    if (child && !child->isToken()) {
      walkCst(*child, depth + 1, source, rule, wantKinds, rx, out);
    }
  }
}

} // namespace

std::vector<Diagnostic> evaluateCustomLintRules(Dialect dialect,
                                                const std::string &source,
                                                const Compilation &compilation,
                                                const LintOptions &options) {
  std::vector<Diagnostic> out;
  if (options.customRules.empty()) return out;

  bool needCst = false;
  bool needDdl = false;
  std::vector<const CustomLintRule *> activeRules;
  for (const auto &rule : options.customRules) {
    if (!rule.enabled || static_cast<LintSeverity>(rule.severity) == LintSeverity::Off) continue;
    if (options.disabledRules.count(rule.id) != 0 ||
        (!rule.code.empty() && options.disabledRules.count(rule.code) != 0)) {
      continue;
    }
    if (!ruleAppliesToDialect(rule, dialect)) continue;
    if (rule.matchKind == CustomLintMatchKind::CstNode) needCst = true;
    if (rule.matchKind == CustomLintMatchKind::NamingConvention ||
        rule.matchKind == CustomLintMatchKind::RequireTableComment) {
      needDdl = true;
    }
    activeRules.push_back(&rule);
  }
  if (activeRules.empty()) return out;

  std::shared_ptr<const cst::RedNode> redRoot;
  if (needCst) {
    const auto parsed = cst::parseSqlCst(dialect, source, compilation.options);
    redRoot = parsed.redRoot();
  }

  std::vector<DeclaredObject> ddlObjects;
  std::unordered_set<std::string> tableComments, columnComments;
  if (needDdl) {
    ddlObjects = extractDdlObjects(compilation.tokens, source.size());
    collectCommentOnTargets(compilation.tokens, tableComments, columnComments);
  }

  std::vector<Token> codeTokens;
  codeTokens.reserve(compilation.tokens.size());
  for (const auto &tk : compilation.tokens) {
    if (tk.kind != TokenKind::Comment && tk.kind != TokenKind::End) codeTokens.push_back(tk);
  }

  for (const auto *rulePtr : activeRules) {
    const auto &rule = *rulePtr;
    switch (rule.matchKind) {
    case CustomLintMatchKind::CstNode: {
      if (!redRoot || rule.nodeKinds.empty()) break;
      std::unordered_set<std::string> wantKinds;
      for (const auto &k : rule.nodeKinds) wantKinds.insert(lowerAscii(k));
      std::shared_ptr<const std::regex> rx;
      if (!rule.textRegex.empty()) {
        rx = getCachedRegex(rule.textRegex);
        if (!rx) break;
      }
      walkCst(*redRoot, 0, source, rule, wantKinds, rx, out);
      break;
    }
    case CustomLintMatchKind::BannedFunction: {
      std::unordered_set<std::string> banned;
      for (const auto &fn : rule.functions) banned.insert(upperAscii(fn));
      if (banned.empty()) break;
      std::unordered_set<std::size_t> seenOffsets;
      for (const auto &q : compilation.model.queries) {
        for (const auto &e : q.expressions) {
          if (isModelCallExpr(e) && !e.name.empty() && validRange(source, e.origin)) {
            const std::string fnUp = upperAscii(e.name.back());
            if (banned.count(fnUp) != 0 && seenOffsets.insert(e.origin.begin).second) {
              out.push_back(makeCustomDiagnostic(
                  rule, e.origin, e.origin.end, e.name.back(), e.name.back(), "FunctionCall",
                  "Function '" + e.name.back() + "' is disallowed by rule " + rule.id));
            }
          }
        }
      }
      for (std::size_t i = 0; i + 1 < codeTokens.size(); ++i) {
        const auto &tk = codeTokens[i];
        if (tk.kind != TokenKind::Word && tk.kind != TokenKind::Identifier) continue;
        if (codeTokens[i + 1].kind != TokenKind::Symbol || codeTokens[i + 1].value != "(") continue;
        const std::string fnName = stripQuotes(tk.value);
        if (banned.count(upperAscii(fnName)) != 0 &&
            validRange(source, tk.range) && seenOffsets.insert(tk.range.begin).second) {
          out.push_back(makeCustomDiagnostic(
              rule, tk.range, tk.range.end, fnName, fnName, "FunctionCall",
              "Function '" + fnName + "' is disallowed by rule " + rule.id));
        }
      }
      break;
    }
    case CustomLintMatchKind::BannedKeyword: {
      for (const auto &phrase : rule.keywords) {
        const auto words = splitWords(phrase);
        if (words.empty() || words.size() > codeTokens.size()) continue;
        for (std::size_t i = 0; i + words.size() <= codeTokens.size(); ++i) {
          bool ok = true;
          for (std::size_t w = 0; w < words.size(); ++w) {
            const auto &tk = codeTokens[i + w];
            if (tk.kind == TokenKind::String || upperAscii(tk.value) != words[w]) {
              ok = false;
              break;
            }
          }
          if (!ok) continue;
          const SourceRange r{codeTokens[i].range.begin,
                              codeTokens[i + words.size() - 1].range.end};
          if (validRange(source, r)) {
            const std::string matched = source.substr(r.begin, r.end - r.begin);
            out.push_back(makeCustomDiagnostic(
                rule, r, r.end, matched, matched, "Keyword",
                "Disallowed keyword/pattern '" + phrase + "' (rule " + rule.id + ")"));
          }
        }
      }
      break;
    }
    case CustomLintMatchKind::NamingConvention: {
      for (const auto &obj : ddlObjects) {
        if (matchesTarget(rule.target, obj.kind)) {
          const std::string reason = checkNamingViolations(rule, obj.name);
          if (!reason.empty() && validRange(source, obj.nameRange)) {
            out.push_back(makeCustomDiagnostic(
                rule, obj.nameRange, obj.stmtEnd, obj.name, obj.name, obj.kind, reason));
          }
        }
        if (obj.kind == "table" && matchesTarget(rule.target, "column")) {
          for (const auto &col : obj.columns) {
            const std::string reason = checkNamingViolations(rule, col.name);
            if (!reason.empty() && validRange(source, col.range)) {
              out.push_back(makeCustomDiagnostic(
                  rule, col.range, obj.stmtEnd, col.name, col.name, "column", reason));
            }
          }
        }
      }
      break;
    }
    case CustomLintMatchKind::RequireTableComment: {
      for (const auto &obj : ddlObjects) {
        if (obj.kind != "table") continue;
        const bool hasTblComment = obj.hasInlineTableComment ||
                                   tableComments.count(lowerAscii(obj.name)) != 0 ||
                                   tableComments.count(obj.qualifiedName) != 0;
        if (!hasTblComment && validRange(source, obj.nameRange)) {
          out.push_back(makeCustomDiagnostic(
              rule, obj.nameRange, obj.stmtEnd, obj.name, obj.name, "table",
              "Table '" + obj.name + "' is missing a COMMENT definition"));
        }
        if (rule.requireColumnComments) {
          for (const auto &col : obj.columns) {
            const std::string colKey = lowerAscii(obj.name) + "." + lowerAscii(col.name);
            const std::string qualColKey = obj.qualifiedName + "." + lowerAscii(col.name);
            const bool hasColComment = col.hasInlineComment ||
                                       columnComments.count(colKey) != 0 ||
                                       columnComments.count(qualColKey) != 0;
            if (!hasColComment && validRange(source, col.range)) {
              out.push_back(makeCustomDiagnostic(
                  rule, col.range, obj.stmtEnd, col.name, col.name, "column",
                  "Column '" + obj.name + "." + col.name + "' is missing a COMMENT definition"));
            }
          }
        }
      }
      break;
    }
    }
  }
  return out;
}

} // namespace quesail::sql::optimizer
