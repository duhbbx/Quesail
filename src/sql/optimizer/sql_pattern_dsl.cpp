// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/sql_pattern_dsl.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cctype>
#include "regex_cache.hpp"
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

enum class PatTokKind { Literal, MetaSingle, MetaVariadic };

struct PatTok {
  PatTokKind kind = PatTokKind::Literal;
  std::string text;
  std::string upper;
};

struct SqlTok {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string raw;
  std::string upper;
};

std::string trimAscii(std::string_view s) {
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) --e;
  return std::string(s.substr(b, e - b));
}

bool ruleAppliesToDialect(const SqlPatternRule &rule, compiler::Dialect d) {
  if (rule.dialects.empty()) return true;
  return std::find(rule.dialects.begin(), rule.dialects.end(), d) != rule.dialects.end();
}

std::vector<SqlTok> lexSqlTokens(compiler::DialectProfile profile, std::string_view sql) {
  const auto res = compiler::lexer_bridge::lexForClient(sql, profile);
  std::vector<SqlTok> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Comment) continue;
    SqlTok st;
    st.begin = t.begin;
    st.end = t.end;
    st.raw = std::string(sql.substr(t.begin, t.end - t.begin));
    st.upper = compiler::lexer_bridge::toAsciiUpper(st.raw);
    out.push_back(std::move(st));
  }
  return out;
}

std::vector<PatTok> lexPatternTokens(compiler::DialectProfile profile, std::string_view pattern) {
  const auto raw = lexSqlTokens(profile, pattern);
  std::vector<PatTok> out;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    // Coalesce `$$$` + IDENT into MetaVariadic.
    if (i + 3 < raw.size() && raw[i].raw == "$" && raw[i + 1].raw == "$" &&
        raw[i + 2].raw == "$" &&
        raw[i + 1].begin == raw[i].end && raw[i + 2].begin == raw[i + 1].end &&
        raw[i + 3].begin == raw[i + 2].end) {
      out.push_back(PatTok{PatTokKind::MetaVariadic, raw[i + 3].raw, raw[i + 3].upper});
      i += 3;
      continue;
    }
    // Coalesce `$$$` symbol token if lexer grouped `$$$` together.
    if (i + 1 < raw.size() && raw[i].raw == "$$$" && raw[i + 1].begin == raw[i].end) {
      out.push_back(PatTok{PatTokKind::MetaVariadic, raw[i + 1].raw, raw[i + 1].upper});
      ++i;
      continue;
    }
    // Coalesce `$` + IDENT into MetaSingle.
    if (i + 1 < raw.size() && raw[i].raw == "$" && raw[i + 1].begin == raw[i].end &&
        !raw[i + 1].raw.empty() &&
        (std::isalpha(static_cast<unsigned char>(raw[i + 1].raw[0])) != 0 ||
         raw[i + 1].raw[0] == '_')) {
      out.push_back(PatTok{PatTokKind::MetaSingle, raw[i + 1].raw, raw[i + 1].upper});
      ++i;
      continue;
    }
    // Handle case where lexer kept `$VAR` or `$$$VAR` as a single token.
    if (raw[i].raw.size() > 3 && raw[i].raw.compare(0, 3, "$$$") == 0) {
      const std::string name = raw[i].raw.substr(3);
      out.push_back(PatTok{PatTokKind::MetaVariadic, name, compiler::lexer_bridge::toAsciiUpper(name)});
      continue;
    }
    if (raw[i].raw.size() > 1 && raw[i].raw[0] == '$' &&
        (std::isalpha(static_cast<unsigned char>(raw[i].raw[1])) != 0 || raw[i].raw[1] == '_')) {
      const std::string name = raw[i].raw.substr(1);
      out.push_back(PatTok{PatTokKind::MetaSingle, name, compiler::lexer_bridge::toAsciiUpper(name)});
      continue;
    }
    out.push_back(PatTok{PatTokKind::Literal, raw[i].raw, raw[i].upper});
  }
  return out;
}

bool matchAt(const std::vector<PatTok> &pat,
             std::size_t pi,
             const std::vector<SqlTok> &toks,
             std::size_t si,
             std::string_view sql,
             std::map<std::string, std::string> &captures,
             std::size_t &endSiOut) {
  if (pi == pat.size()) {
    endSiOut = si;
    return true;
  }
  if (si > toks.size()) return false;

  const PatTok &pt = pat[pi];
  if (pt.kind == PatTokKind::Literal) {
    if (si >= toks.size() || toks[si].upper != pt.upper) return false;
    return matchAt(pat, pi + 1, toks, si + 1, sql, captures, endSiOut);
  }

  if (pt.kind == PatTokKind::MetaSingle) {
    if (si >= toks.size()) return false;
    std::size_t nextSi = si + 1;
    // Capture balanced parenthesized subexpression if starting with '('.
    if (toks[si].raw == "(") {
      int depth = 1;
      while (nextSi < toks.size() && depth > 0) {
        if (toks[nextSi].raw == "(") ++depth;
        else if (toks[nextSi].raw == ")") --depth;
        ++nextSi;
      }
      if (depth != 0) return false;
    } else {
      // Allow capturing qualified name `a.b` if next pattern token is NOT '.'.
      const bool patExpectsDot = (pi + 1 < pat.size() && pat[pi + 1].kind == PatTokKind::Literal &&
                                  pat[pi + 1].text == ".");
      if (!patExpectsDot) {
        while (nextSi + 1 < toks.size() && toks[nextSi].raw == ".") {
          nextSi += 2;
        }
      }
    }

    const std::string captured(sql.substr(toks[si].begin, toks[nextSi - 1].end - toks[si].begin));
    auto it = captures.find(pt.text);
    if (it != captures.end()) {
      if (compiler::lexer_bridge::toAsciiUpper(it->second) !=
          compiler::lexer_bridge::toAsciiUpper(captured)) {
        return false;
      }
      return matchAt(pat, pi + 1, toks, nextSi, sql, captures, endSiOut);
    }
    captures[pt.text] = captured;
    if (matchAt(pat, pi + 1, toks, nextSi, sql, captures, endSiOut)) return true;
    captures.erase(pt.text);
    return false;
  }

  // MetaVariadic: capture 0+ tokens respecting paren balance up to next anchor.
  int depth = 0;
  for (std::size_t k = si; k <= toks.size(); ++k) {
    if (depth == 0) {
      std::map<std::string, std::string> branchCaptures = captures;
      const std::string captured = (k == si)
                                       ? std::string{}
                                       : std::string(sql.substr(toks[si].begin,
                                                                toks[k - 1].end - toks[si].begin));
      branchCaptures[pt.text] = captured;
      if (matchAt(pat, pi + 1, toks, k, sql, branchCaptures, endSiOut)) {
        captures = std::move(branchCaptures);
        return true;
      }
    }
    if (k < toks.size()) {
      if (toks[k].raw == "(") ++depth;
      else if (toks[k].raw == ")") {
        if (depth == 0) break; // Do not cross enclosing ')'.
        --depth;
      }
    }
  }
  return false;
}

std::string substituteRewrite(std::string_view rewriteTemplate,
                              const std::map<std::string, std::string> &captures) {
  std::string out(rewriteTemplate);
  // Replace longer names first to avoid prefix collisions ($A vs $ARGS).
  std::vector<std::pair<std::string, std::string>> sorted(captures.begin(), captures.end());
  std::sort(sorted.begin(), sorted.end(),
            [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
  for (const auto &kv : sorted) {
    const std::string vKey = "$$$" + kv.first;
    std::size_t pos = 0;
    while ((pos = out.find(vKey, pos)) != std::string::npos) {
      out.replace(pos, vKey.size(), kv.second);
      pos += kv.second.size();
    }
    const std::string sKey = "$" + kv.first;
    pos = 0;
    while ((pos = out.find(sKey, pos)) != std::string::npos) {
      out.replace(pos, sKey.size(), kv.second);
      pos += kv.second.size();
    }
  }
  return out;
}

bool satisfiesRegexConstraints(const SqlPatternRule &rule,
                               const std::map<std::string, std::string> &captures) {
  for (const auto &kv : rule.metavarRegexConstraints) {
    auto it = captures.find(kv.first);
    if (it == captures.end()) return false;
    const auto re = getCachedRegex(kv.second, std::regex_constants::ECMAScript);
    if (!re) return false;
    try {
      if (!std::regex_search(it->second, *re)) return false;
    } catch (...) {
      return false;
    }
  }
  return true;
}

} // namespace

std::vector<SqlPatternMatch> matchSqlPattern(
    compiler::DialectProfile profile,
    std::string_view sql,
    const SqlPatternRule &rule) {
  std::vector<SqlPatternMatch> matches;
  if (!ruleAppliesToDialect(rule, profile.dialect) || rule.pattern.empty()) {
    return matches;
  }

  const auto pat = lexPatternTokens(profile, rule.pattern);
  const auto toks = lexSqlTokens(profile, sql);
  if (pat.empty() || toks.empty()) return matches;

  std::size_t i = 0;
  while (i < toks.size()) {
    std::map<std::string, std::string> caps;
    std::size_t endSi = i;
    if (matchAt(pat, 0, toks, i, sql, caps, endSi) && endSi > i &&
        satisfiesRegexConstraints(rule, caps)) {
      SqlPatternMatch m;
      m.ruleId = rule.id;
      m.range = compiler::SourceRange{toks[i].begin, toks[endSi - 1].end};
      m.captures = caps;
      if (!rule.rewrite.empty()) {
        m.replacement = substituteRewrite(rule.rewrite, caps);
      }
      matches.push_back(std::move(m));
      i = endSi;
    } else {
      ++i;
    }
  }
  return matches;
}

std::vector<compiler::Diagnostic> lintWithPatternRules(
    compiler::DialectProfile profile,
    std::string_view sql,
    const std::vector<SqlPatternRule> &rules) {
  std::vector<compiler::Diagnostic> diags;
  for (const auto &rule : rules) {
    const auto matches = matchSqlPattern(profile, sql, rule);
    for (const auto &m : matches) {
      compiler::Diagnostic d;
      d.code = compiler::DiagnosticCode::InvalidQueryShape;
      d.severity = rule.severity;
      d.ruleId = rule.id;
      d.range = m.range;
      d.message = !rule.message.empty() ? rule.message
                                        : (!rule.title.empty() ? rule.title : ("Matched pattern rule " + rule.id));
      if (!m.replacement.empty()) {
        compiler::QuickFix fix;
        fix.id = "pattern-fix-" + rule.id;
        fix.title = !rule.title.empty() ? rule.title : ("Rewrite with " + rule.id);
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{m.range, m.replacement});
        d.quickFixes.push_back(std::move(fix));
      }
      diags.push_back(std::move(d));
    }
  }
  return diags;
}

std::string applyPatternRewrites(
    compiler::DialectProfile profile,
    std::string_view sql,
    const std::vector<SqlPatternRule> &rules,
    std::size_t *appliedCountOut) {
  std::string current(sql);
  std::size_t totalApplied = 0;
  for (const auto &rule : rules) {
    if (rule.rewrite.empty()) continue;
    const auto matches = matchSqlPattern(profile, current, rule);
    if (matches.empty()) continue;
    // Apply right-to-left.
    for (std::size_t k = matches.size(); k > 0; --k) {
      const auto &m = matches[k - 1];
      if (m.range.end <= current.size() && m.range.end >= m.range.begin) {
        current.replace(m.range.begin, m.range.end - m.range.begin, m.replacement);
        ++totalApplied;
      }
    }
  }
  if (appliedCountOut) *appliedCountOut = totalApplied;
  return current;
}

std::vector<SqlPatternRule> parseSqlPatternRulePack(
    std::string_view dslText,
    std::string *errorOut) {
  std::vector<SqlPatternRule> rules;
  SqlPatternRule cur;
  bool inRule = false;

  auto flush = [&]() {
    if (!inRule) return;
    if (!cur.id.empty() && !cur.pattern.empty()) {
      rules.push_back(cur);
    } else if (errorOut && errorOut->empty()) {
      *errorOut = "Incomplete rule block missing id or pattern.";
    }
    cur = SqlPatternRule{};
    inRule = false;
  };

  std::istringstream iss{std::string(dslText)};
  std::string line;
  while (std::getline(iss, line)) {
    const std::string t = trimAscii(line);
    if (t.empty() || t.front() == '#' || t.compare(0, 2, "--") == 0) continue;

    if (t.compare(0, 5, "rule ") == 0) {
      flush();
      cur.id = trimAscii(std::string_view(t).substr(5));
      inRule = true;
      continue;
    }
    if (!inRule) continue;

    if (t.compare(0, 6, "title:") == 0) {
      cur.title = trimAscii(std::string_view(t).substr(6));
    } else if (t.compare(0, 8, "message:") == 0) {
      cur.message = trimAscii(std::string_view(t).substr(8));
    } else if (t.compare(0, 8, "pattern:") == 0) {
      cur.pattern = trimAscii(std::string_view(t).substr(8));
    } else if (t.compare(0, 8, "rewrite:") == 0) {
      cur.rewrite = trimAscii(std::string_view(t).substr(8));
    } else if (t.compare(0, 9, "severity:") == 0) {
      const std::string sv = compiler::lexer_bridge::toAsciiUpper(trimAscii(std::string_view(t).substr(9)));
      if (sv == "ERROR") cur.severity = compiler::DiagnosticSeverity::Error;
      else if (sv == "INFO") cur.severity = compiler::DiagnosticSeverity::Info;
      else if (sv == "HINT") cur.severity = compiler::DiagnosticSeverity::Hint;
      else cur.severity = compiler::DiagnosticSeverity::Warning;
    } else if (t.compare(0, 6, "where ") == 0) {
      // Syntax: where $VAR ~ <regex>
      const std::string rest = trimAscii(std::string_view(t).substr(6));
      const std::size_t tilde = rest.find('~');
      if (tilde != std::string::npos) {
        std::string var = trimAscii(std::string_view(rest).substr(0, tilde));
        if (!var.empty() && var.front() == '$') var.erase(var.begin());
        while (!var.empty() && var.front() == '$') var.erase(var.begin());
        const std::string rx = trimAscii(std::string_view(rest).substr(tilde + 1));
        if (!var.empty() && !rx.empty()) {
          cur.metavarRegexConstraints[var] = rx;
        }
      }
    }
  }
  flush();
  return rules;
}

} // namespace quesail::sql::optimizer
