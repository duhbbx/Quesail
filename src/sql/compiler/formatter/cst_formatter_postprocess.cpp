#include "cst_formatter_postprocess.hpp"
#include "cst_formatter_tokens.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace quesail::sql::cst::fmt_post {
namespace {

using fmt_tokens::lowerAscii;
using fmt_tokens::upperAscii;

bool isIdentChar(unsigned char c) noexcept {
  return std::isalnum(c) || c == '_' || c == '$';
}

bool isCommentTrivia(SyntaxKind kind) noexcept {
  return kind == SyntaxKind::LineCommentTrivia ||
         kind == SyntaxKind::BlockCommentTrivia;
}

std::size_t trimRightPos(std::string_view s) noexcept {
  std::size_t end = s.size();
  while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r'))
    --end;
  return end;
}

std::size_t leadingSpaceCount(std::string_view s) noexcept {
  std::size_t i = 0;
  while (i < s.size() && s[i] == ' ')
    ++i;
  return i;
}

std::string_view trimLeftView(std::string_view s) noexcept {
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
    ++i;
  return s.substr(i);
}

bool startsWithWord(std::string_view trimmed, std::string_view word) {
  if (trimmed.size() < word.size()) return false;
  if (upperAscii(trimmed.substr(0, word.size())) != upperAscii(word)) return false;
  return trimmed.size() == word.size() ||
         !std::isalnum(static_cast<unsigned char>(trimmed[word.size()]));
}

// Single shared quote/comment/paren state machine for all line-level scanners.
struct CodeScanState {
  bool inSingle = false;
  bool inDouble = false;
  bool inBacktick = false;
  bool inBlock = false;
  int paren = 0;

  // Advances past quoted literals and block comments.
  // Returns true if index `i` is live code outside quotes and comments.
  bool advance(std::string_view text, std::size_t &i, bool trackParen, bool &hitLineComment) noexcept {
    hitLineComment = false;
    const char c = text[i];
    const char n = i + 1 < text.size() ? text[i + 1] : '\0';
    if (inBlock) {
      if (c == '*' && n == '/') { inBlock = false; ++i; }
      return false;
    }
    if (inSingle) {
      if (c == '\'' && n == '\'') { ++i; return false; }
      if (c == '\'') inSingle = false;
      return false;
    }
    if (inDouble) {
      if (c == '"' && n == '"') { ++i; return false; }
      if (c == '"') inDouble = false;
      return false;
    }
    if (inBacktick) {
      if (c == '`' && n == '`') { ++i; return false; }
      if (c == '`') inBacktick = false;
      return false;
    }
    if (c == '\'') { inSingle = true; return false; }
    if (c == '"') { inDouble = true; return false; }
    if (c == '`') { inBacktick = true; return false; }
    if (c == '/' && n == '*') { inBlock = true; ++i; return false; }
    if (c == '-' && n == '-') { hitLineComment = true; return false; }
    if (trackParen) {
      if (c == '(') { ++paren; return false; }
      if (c == ')' && paren > 0) { --paren; return false; }
    }
    return true;
  }
};

std::size_t findTrailingLineComment(std::string_view line) noexcept {
  CodeScanState st;
  bool lineComment = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    st.advance(line, i, /*trackParen=*/false, lineComment);
    if (lineComment) return i;
  }
  return std::string_view::npos;
}

std::string_view codeBeforeComment(std::string_view line, std::size_t &cmtOut) noexcept {
  cmtOut = findTrailingLineComment(line);
  return cmtOut == std::string_view::npos ? line : line.substr(0, cmtOut);
}

std::size_t findTopLevelWordImpl(std::string_view code, std::string_view wordUpper, bool findLast) {
  if (wordUpper.empty() || code.size() < wordUpper.size())
    return std::string_view::npos;
  CodeScanState st;
  bool lineComment = false;
  std::size_t found = std::string_view::npos;
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (!st.advance(code, i, /*trackParen=*/true, lineComment)) {
      if (lineComment) break;
      continue;
    }
    if (st.paren == 0 && i > 0 && i + wordUpper.size() <= code.size() &&
        upperAscii(code.substr(i, wordUpper.size())) == wordUpper) {
      const bool leftOk = !isIdentChar(static_cast<unsigned char>(code[i - 1]));
      const bool rightOk = (i + wordUpper.size() >= code.size() ||
                            !isIdentChar(static_cast<unsigned char>(code[i + wordUpper.size()])));
      if (leftOk && rightOk) {
        if (!findLast) return i;
        found = i;
      }
    }
  }
  return found;
}

std::size_t findTopLevelEquals(std::string_view code) noexcept {
  CodeScanState st;
  bool lineComment = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (!st.advance(code, i, /*trackParen=*/true, lineComment)) {
      if (lineComment) break;
      continue;
    }
    if (st.paren == 0 && code[i] == '=') {
      const char p = i > 0 ? code[i - 1] : '\0';
      const char n = i + 1 < code.size() ? code[i + 1] : '\0';
      if (p == '!' || p == '<' || p == '>' || p == ':' || p == '=' || n == '=' || n == '>')
        continue;
      return i;
    }
  }
  return std::string_view::npos;
}

// Shared recursive comment-trivia visitor over GreenNode trees.
template <typename Fn>
void forEachCommentTrivia(const GreenNode &node, Fn &&fn) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        for (const auto &tr : tk->leadingTrivia)
          if (isCommentTrivia(tr.kind)) fn(tr.text);
        for (const auto &tr : tk->trailingTrivia)
          if (isCommentTrivia(tr.kind)) fn(tr.text);
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      forEachCommentTrivia(*sub, fn);
    }
  }
}

int parseDirectiveComment(std::string_view commentText) {
  const std::string low = lowerAscii(commentText);
  const std::string_view tag = "quesail-fmt:";
  const std::size_t pos = low.find(tag);
  if (pos == std::string_view::npos) return 0;
  std::string_view rest = trimLeftView(std::string_view(low).substr(pos + tag.size()));
  if (rest.size() >= 3 && rest.substr(0, 3) == "off" &&
      (rest.size() == 3 || !std::isalnum(static_cast<unsigned char>(rest[3]))))
    return -1;
  if (rest.size() >= 2 && rest.substr(0, 2) == "on" &&
      (rest.size() == 2 || !std::isalnum(static_cast<unsigned char>(rest[2]))))
    return 1;
  return 0;
}

std::vector<std::string> splitLines(std::string_view text, std::string_view eol) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t pos = text.find(eol, start);
    if (pos == std::string_view::npos) {
      lines.emplace_back(text.substr(start));
      break;
    }
    lines.emplace_back(text.substr(start, pos - start));
    start = pos + eol.size();
  }
  return lines;
}

std::string joinLines(const std::vector<std::string> &lines, std::string_view eol) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i > 0) out.append(eol);
    out.append(lines[i]);
  }
  return out;
}

std::string matchClauseLead(std::string_view trimmed) {
  static const char *const kLeads[] = {
      "LEFT OUTER JOIN", "RIGHT OUTER JOIN", "FULL OUTER JOIN",
      "LEFT JOIN",       "RIGHT JOIN",       "INNER JOIN",
      "FULL JOIN",       "CROSS JOIN",       "NATURAL JOIN",
      "UNION ALL",       "UNION DISTINCT",   "GROUP BY",
      "ORDER BY",        "INTERSECT",        "RETURNING",
      "QUALIFY",         "SELECT",           "HAVING",
      "OFFSET",          "VALUES",           "EXCEPT",
      "UPDATE",          "DELETE",           "INSERT",
      "WHERE",           "LIMIT",            "FETCH",
      "UNION",           "FROM",             "JOIN",
      "WITH",            "SET",              "AND",
      "OR",              "ON",
  };
  const std::string up = upperAscii(trimmed);
  for (const char *kw : kLeads) {
    const std::string_view ksv(kw);
    if (up.size() >= ksv.size() && up.substr(0, ksv.size()) == ksv &&
        (up.size() == ksv.size() || up[ksv.size()] == ' ' || up[ksv.size()] == '\t'))
      return std::string(trimmed.substr(0, ksv.size()));
  }
  return {};
}

// Shared idempotent space-trimming and column alignment for AS / THEN clauses.
void alignColumnPositions(std::vector<std::string> &lines,
                          const std::vector<std::size_t> &idxs,
                          const std::vector<std::size_t> &cols) {
  if (idxs.size() < 2) return;
  std::size_t targetCol = 0;
  for (std::size_t c : cols) targetCol = std::max(targetCol, c);
  for (std::size_t k = 0; k < idxs.size(); ++k) {
    if (targetCol > cols[k])
      lines[idxs[k]].insert(cols[k], targetCol - cols[k], ' ');
  }
}

std::size_t collapseSpacesBefore(std::string &line, std::size_t pos) noexcept {
  while (pos > 1 && line[pos - 1] == ' ' && line[pos - 2] == ' ') {
    line.erase(pos - 1, 1);
    --pos;
  }
  return pos;
}

// Shared balanced-parenthesis token splitter for DDL columns and DECLARE vars.
void splitBalancedToken(std::string_view s,
                        std::string_view &first,
                        std::string_view &rem,
                        char delim,
                        bool allowQuoted) noexcept {
  s = trimLeftView(s);
  if (s.empty()) { first = {}; rem = {}; return; }
  std::size_t i = 0;
  if (allowQuoted && (s[0] == '"' || s[0] == '`' || s[0] == '[')) {
    const char close = s[0] == '[' ? ']' : s[0];
    ++i;
    while (i < s.size() && s[i] != close) ++i;
    if (i < s.size()) ++i;
  } else {
    while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != delim) {
      if (s[i] == '(') {
        int depth = 1;
        ++i;
        while (i < s.size() && depth > 0) {
          if (s[i] == '(') ++depth;
          else if (s[i] == ')') --depth;
          ++i;
        }
      } else {
        ++i;
      }
    }
  }
  first = s.substr(0, i);
  rem = s.substr(i);
}

struct TypedLineEntry {
  std::size_t lineIdx = 0;
  std::string indent;
  std::string name;
  std::string type;
  std::string rest;
};

void flushTypedEntries(std::vector<std::string> &lines,
                       std::vector<TypedLineEntry> &entries,
                       bool noSpaceBeforeComma) {
  if (entries.size() >= 2) {
    std::size_t maxName = 0, maxType = 0;
    bool anyRest = false;
    for (const auto &e : entries) {
      maxName = std::max(maxName, e.name.size());
      maxType = std::max(maxType, e.type.size());
      if (!e.rest.empty()) anyRest = true;
    }
    for (const auto &e : entries) {
      std::string ln = e.indent + e.name;
      ln.append(maxName - e.name.size() + 1, ' ');
      ln += e.type;
      if (!e.rest.empty()) {
        if (anyRest) ln.append(maxType - e.type.size(), ' ');
        const char front = e.rest.front();
        if (front != ';' && (!noSpaceBeforeComma || front != ','))
          ln.push_back(' ');
        ln += e.rest;
      }
      lines[e.lineIdx] = std::move(ln);
    }
  }
  entries.clear();
}

void clampMaxEmptyLines(std::vector<std::string> &lines, unsigned maxEmpty) {
  std::vector<std::string> out;
  out.reserve(lines.size());
  unsigned emptyRun = 0;
  for (auto &line : lines) {
    if (trimLeftView(line).empty()) {
      if (++emptyRun <= maxEmpty) out.push_back(std::move(line));
    } else {
      emptyRun = 0;
      out.push_back(std::move(line));
    }
  }
  lines.swap(out);
}

int countWordOutsideQuotes(std::string_view s, std::string_view wordUpper) {
  int count = 0;
  char quote = 0;
  for (std::size_t k = 0; k < s.size();) {
    const char ch = s[k];
    if (quote) {
      if (ch == quote) {
        if (k + 1 < s.size() && s[k + 1] == quote) { k += 2; continue; }
        quote = 0;
      }
      ++k;
      continue;
    }
    if (ch == '\'' || ch == '"' || ch == '`') { quote = ch; ++k; continue; }
    if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
      const std::size_t st = k;
      while (k < s.size() && (std::isalnum(static_cast<unsigned char>(s[k])) || s[k] == '_')) ++k;
      if (k - st == wordUpper.size() && upperAscii(s.substr(st, k - st)) == wordUpper) ++count;
      continue;
    }
    ++k;
  }
  return count;
}

void applyRiverAlignment(std::vector<std::string> &lines, unsigned configuredWidth) {
  for (const auto &l : lines) {
    const auto t = trimLeftView(l);
    if (startsWithWord(t, "BEGIN") || startsWithWord(t, "DECLARE") ||
        startsWithWord(t, "CREATE"))
      return;
  }
  std::vector<std::string> leads(lines.size());
  std::size_t maxKw = 0;
  std::size_t clauseCount = 0;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto t = trimLeftView(lines[i]);
    if (t.empty() || t.substr(0, 2) == "--" || t.substr(0, 2) == "/*") continue;
    leads[i] = matchClauseLead(t);
    if (!leads[i].empty()) {
      maxKw = std::max(maxKw, leads[i].size());
      ++clauseCount;
    }
  }
  if (clauseCount == 0 || maxKw == 0) return;
  const std::size_t riverCol = std::min<std::size_t>(configuredWidth > 0 ? configuredWidth : maxKw, 24);
  int caseDepth = 0;
  int caseShift = 0;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto t = trimLeftView(lines[i]);
    if (t.empty()) continue;
    std::size_t cmt = 0;
    const std::string_view code = codeBeforeComment(lines[i], cmt);
    const int opens = countWordOutsideQuotes(code, "CASE");
    const int closes = countWordOutsideQuotes(code, "END");
    const int origInd = static_cast<int>(leadingSpaceCount(lines[i]));
    if (caseDepth > 0) {
      const int newInd = std::max(0, origInd + caseShift);
      lines[i] = std::string(static_cast<std::size_t>(newInd), ' ') + std::string(t);
      caseDepth = std::max(0, caseDepth + opens - closes);
      continue;
    }
    if (!leads[i].empty()) {
      const std::size_t pad = riverCol > leads[i].size() ? (riverCol - leads[i].size()) : 0;
      lines[i] = std::string(pad, ' ') + std::string(t);
      if (opens > closes) { caseShift = static_cast<int>(pad) - origInd; caseDepth = opens - closes; }
    } else if (origInd > 0 && t.substr(0, 2) != "--" && t.substr(0, 2) != "/*") {
      const std::size_t pad = riverCol + 1;
      lines[i] = std::string(pad, ' ') + std::string(t);
      if (opens > closes) { caseShift = static_cast<int>(pad) - origInd; caseDepth = opens - closes; }
    }
  }
}

void applySelectAliasAlignment(std::vector<std::string> &lines) {
  auto isSelectEnd = [](std::string_view t) {
    return startsWithWord(t, "FROM") || startsWithWord(t, "WHERE") ||
           startsWithWord(t, "GROUP") || startsWithWord(t, "ORDER") ||
           startsWithWord(t, "HAVING") || startsWithWord(t, "UNION") ||
           startsWithWord(t, "INTERSECT") || startsWithWord(t, "EXCEPT") ||
           startsWithWord(t, "LIMIT") || startsWithWord(t, "INTO");
  };
  bool inSelect = false;
  std::vector<std::size_t> idxs, cols;
  auto flush = [&]() {
    alignColumnPositions(lines, idxs, cols);
    idxs.clear();
    cols.clear();
  };
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    if (startsWithWord(t, "SELECT")) {
      flush();
      inSelect = true;
    } else if (inSelect && isSelectEnd(t)) {
      flush();
      inSelect = false;
      continue;
    }
    if (!inSelect) continue;
    std::size_t cmt = 0;
    const std::size_t asPos = findTopLevelWordImpl(codeBeforeComment(lines[i], cmt), "AS", /*findLast=*/true);
    if (asPos != std::string_view::npos) {
      idxs.push_back(i);
      cols.push_back(collapseSpacesBefore(lines[i], asPos));
    } else if (t.empty()) {
      flush();
    }
  }
  flush();
}

void applyAssignmentAlignment(std::vector<std::string> &lines,
                              compiler::AssignmentAlignment mode) {
  if (mode == compiler::AssignmentAlignment::None) return;
  struct Entry {
    std::size_t lineIdx = 0;
    std::string prefix;
    std::string rhs;
    std::string suffix;
  };
  std::vector<Entry> group;
  auto flush = [&]() {
    if (group.size() >= 2) {
      std::size_t maxLhs = 0, maxRhs = 0;
      for (const auto &e : group) {
        maxLhs = std::max(maxLhs, e.prefix.size());
        maxRhs = std::max(maxRhs, e.rhs.size());
      }
      for (const auto &e : group) {
        std::string rebuilt = e.prefix;
        rebuilt.append(maxLhs - e.prefix.size(), ' ');
        rebuilt += " = ";
        if (mode == compiler::AssignmentAlignment::EqualsAndValues && maxRhs > e.rhs.size())
          rebuilt.append(maxRhs - e.rhs.size(), ' ');
        rebuilt += e.rhs;
        rebuilt += e.suffix;
        lines[e.lineIdx] = std::move(rebuilt);
      }
    }
    group.clear();
  };
  bool inSet = false;
  int caseDepth = 0;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    if (startsWithWord(t, "SET")) {
      flush();
      inSet = true;
      caseDepth = 0;
    } else if (inSet &&
               (startsWithWord(t, "WHERE") || startsWithWord(t, "FROM") ||
                startsWithWord(t, "RETURNING") || startsWithWord(t, "ORDER") ||
                startsWithWord(t, "LIMIT") || t.empty())) {
      flush();
      inSet = false;
      caseDepth = 0;
      continue;
    }
    if (!inSet) continue;
    std::size_t cmt = 0;
    const std::string_view code = codeBeforeComment(lines[i], cmt);
    const std::string_view trailingCmt = cmt == std::string_view::npos
                                             ? std::string_view{}
                                             : std::string_view(lines[i]).substr(cmt);
    const int caseOpens = countWordOutsideQuotes(code, "CASE");
    const int caseCloses = countWordOutsideQuotes(code, "END");
    const std::size_t codeEnd = trimRightPos(code);
    const bool lineEndsStmt = codeEnd > 0 && code[codeEnd - 1] == ';';
    if (caseDepth > 0 || caseOpens > caseCloses ||
        startsWithWord(t, "WHEN") || startsWithWord(t, "ELSE") ||
        startsWithWord(t, "END") || startsWithWord(t, "AND") ||
        startsWithWord(t, "OR") || startsWithWord(t, "THEN") ||
        startsWithWord(t, "ON") || startsWithWord(t, "CASE")) {
      flush();
      caseDepth = std::max(0, caseDepth + caseOpens - caseCloses);
      if (lineEndsStmt && caseDepth == 0) inSet = false;
      continue;
    }
    const std::size_t eq = findTopLevelEquals(code);
    if (eq == std::string_view::npos) { flush(); continue; }
    if (eq == 0 || code[eq - 1] != ' ' || eq + 1 >= code.size() || code[eq + 1] != ' ')
      continue;
    std::string_view lhsView = code.substr(0, eq);
    lhsView = lhsView.substr(0, trimRightPos(lhsView));
    const std::string_view rhsView = trimLeftView(code.substr(eq + 1));
    const std::size_t rhsTrim = trimRightPos(rhsView);
    std::string_view rhsCore = rhsView.substr(0, rhsTrim);
    std::string suffix;
    if (!rhsCore.empty() && (rhsCore.back() == ',' || rhsCore.back() == ';')) {
      suffix.push_back(rhsCore.back());
      rhsCore.remove_suffix(1);
    }
    suffix.append(rhsView.substr(rhsTrim));
    suffix.append(trailingCmt);
    group.push_back({i, std::string(lhsView), std::string(rhsCore), std::move(suffix)});
    if (lineEndsStmt && !startsWithWord(t, "SET")) {
      flush();
      inSet = false;
    }
  }
  flush();
}

void applyDdlColumnAlignment(std::vector<std::string> &lines) {
  auto isTableConstraint = [](std::string_view t) {
    return startsWithWord(t, "CONSTRAINT") || startsWithWord(t, "PRIMARY") ||
           startsWithWord(t, "UNIQUE") || startsWithWord(t, "FOREIGN") ||
           startsWithWord(t, "CHECK") || startsWithWord(t, "INDEX") ||
           startsWithWord(t, "KEY") || startsWithWord(t, "FULLTEXT") ||
           startsWithWord(t, "SPATIAL") || startsWithWord(t, "EXCLUDED") ||
           startsWithWord(t, "EXCLUDE");
  };
  bool inCreateTable = false, inCols = false;
  std::vector<TypedLineEntry> cols;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view raw = lines[i];
    const std::string_view t = trimLeftView(raw);
    if (startsWithWord(t, "CREATE")) {
      inCreateTable = (upperAscii(t).find("TABLE") != std::string::npos);
      inCols = false;
    }
    if (inCreateTable && !inCols && !raw.empty() &&
        raw.substr(0, trimRightPos(raw)).back() == '(') {
      inCols = true;
      cols.clear();
      continue;
    }
    if (!inCols) continue;
    if (t.empty() || t.front() == ')') {
      flushTypedEntries(lines, cols, /*noSpaceBeforeComma=*/true);
      inCols = false;
      inCreateTable = false;
      continue;
    }
    if (t.substr(0, 2) == "--" || t.substr(0, 2) == "/*") continue;
    const std::size_t indLen = leadingSpaceCount(raw);
    std::string_view body = raw.substr(indLen);
    std::string indentStr(raw.substr(0, indLen));
    if (!body.empty() && body.front() == ',') {
      indentStr.push_back(',');
      body.remove_prefix(1);
      while (!body.empty() && body.front() == ' ') {
        indentStr.push_back(' ');
        body.remove_prefix(1);
      }
    }
    if (isTableConstraint(body)) continue;
    std::string_view name, rem1, type, rem2;
    splitBalancedToken(body, name, rem1, ',', /*allowQuoted=*/true);
    splitBalancedToken(rem1, type, rem2, ',', /*allowQuoted=*/true);
    if (name.empty() || type.empty()) continue;
    std::string typeStr(type);
    std::string restStr(trimLeftView(rem2));
    if (restStr.empty() && typeStr.back() == ',') {
      typeStr.pop_back();
      restStr = ",";
    }
    cols.push_back({i, std::move(indentStr), std::string(name), std::move(typeStr), std::move(restStr)});
  }
  flushTypedEntries(lines, cols, /*noSpaceBeforeComma=*/true);
}

void applyTrailingCommentAlignment(std::vector<std::string> &lines) {
  struct Mark {
    std::size_t lineIdx = 0;
    std::size_t codeEnd = 0;
    std::string comment;
  };
  std::vector<Mark> marks;
  auto flush = [&]() {
    if (marks.size() >= 2) {
      std::size_t target = 0;
      for (const auto &m : marks) target = std::max(target, m.codeEnd);
      target += 2;
      for (const auto &m : marks) {
        std::string rebuilt = lines[m.lineIdx].substr(0, m.codeEnd);
        rebuilt.append(target - m.codeEnd, ' ');
        rebuilt += m.comment;
        lines[m.lineIdx] = std::move(rebuilt);
      }
    }
    marks.clear();
  };
  for (std::size_t i = 0; i < lines.size(); ++i) {
    std::size_t cmt = 0;
    const std::string_view before = codeBeforeComment(lines[i], cmt);
    if (cmt == std::string_view::npos || trimLeftView(before).empty()) {
      flush();
      continue;
    }
    marks.push_back({i, trimRightPos(before), lines[i].substr(cmt)});
  }
  flush();
}

std::vector<compiler::Token> lexForCheck(compiler::Dialect dialect,
                                         std::string_view text,
                                         const compiler::FormatOptions &options,
                                         const char *tag,
                                         bool includeComments) {
  compiler::Compilation comp(dialect, std::string(text), options.language, tag);
  compiler::lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  std::vector<compiler::Token> out;
  out.reserve(comp.tokens.size());
  for (auto &t : comp.tokens) {
    if (t.kind == compiler::TokenKind::End) continue;
    if (!includeComments && t.kind == compiler::TokenKind::Comment) continue;
    out.push_back(std::move(t));
  }
  return out;
}

} // namespace

bool updateFormatDirectiveState(const GreenNode &stmtNode,
                                bool &enabledInOut,
                                bool &sawDirectiveInStmt) {
  bool disabledAny = false;
  sawDirectiveInStmt = false;
  forEachCommentTrivia(stmtNode, [&](std::string_view text) {
    const int d = parseDirectiveComment(text);
    if (d == -1) {
      enabledInOut = false;
      disabledAny = true;
      sawDirectiveInStmt = true;
    } else if (d == 1) {
      enabledInOut = true;
      sawDirectiveInStmt = true;
    }
  });
  return disabledAny || !enabledInOut;
}

std::string applyKeywordCase(std::string_view text, compiler::KeywordCase kc) {
  switch (kc) {
  case compiler::KeywordCase::Upper:
    return upperAscii(text);
  case compiler::KeywordCase::Lower:
    return lowerAscii(text);
  case compiler::KeywordCase::Capitalize: {
    std::string out = lowerAscii(text);
    for (char &c : out) {
      if (std::isalpha(static_cast<unsigned char>(c))) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        break;
      }
    }
    return out;
  }
  case compiler::KeywordCase::Preserve:
  default:
    return std::string(text);
  }
}

std::size_t findTopLevelWord(std::string_view code, std::string_view wordUpper) {
  return findTopLevelWordImpl(code, wordUpper, /*findLast=*/false);
}

void applyCaseWhenAlignment(std::vector<std::string> &lines) {
  std::vector<std::vector<std::size_t>> idxsStack, colsStack;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    std::size_t cmt = 0;
    const std::string_view code = codeBeforeComment(lines[i], cmt);
    const int opens = countWordOutsideQuotes(code, "CASE");
    const int closes = countWordOutsideQuotes(code, "END");
    if (!idxsStack.empty() && startsWithWord(t, "WHEN")) {
      const std::size_t thenPos = findTopLevelWord(code, "THEN");
      if (thenPos != std::string_view::npos) {
        idxsStack.back().push_back(i);
        colsStack.back().push_back(collapseSpacesBefore(lines[i], thenPos));
      }
    }
    if (opens > closes) {
      for (int k = 0; k < opens - closes; ++k) { idxsStack.emplace_back(); colsStack.emplace_back(); }
    } else if (closes > opens) {
      for (int k = 0; k < closes - opens && !idxsStack.empty(); ++k) {
        alignColumnPositions(lines, idxsStack.back(), colsStack.back());
        idxsStack.pop_back();
        colsStack.pop_back();
      }
    }
  }
  while (!idxsStack.empty()) {
    alignColumnPositions(lines, idxsStack.back(), colsStack.back());
    idxsStack.pop_back();
    colsStack.pop_back();
  }
}

void applyDeclareVariableAlignment(std::vector<std::string> &lines) {
  auto skipDecl = [](std::string_view t) {
    return t.empty() || t.substr(0, 2) == "--" || t.substr(0, 2) == "/*" ||
           startsWithWord(t, "CURSOR") || startsWithWord(t, "TYPE") ||
           startsWithWord(t, "SUBTYPE") || startsWithWord(t, "FUNCTION") ||
           startsWithWord(t, "PROCEDURE") || startsWithWord(t, "PRAGMA");
  };
  bool inDeclare = false;
  std::vector<TypedLineEntry> decls;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view raw = lines[i];
    const std::string_view t = trimLeftView(raw);
    if (startsWithWord(t, "DECLARE")) {
      flushTypedEntries(lines, decls, /*noSpaceBeforeComma=*/false);
      inDeclare = true;
      continue;
    }
    if (inDeclare && startsWithWord(t, "BEGIN")) {
      flushTypedEntries(lines, decls, /*noSpaceBeforeComma=*/false);
      inDeclare = false;
      continue;
    }
    if (!inDeclare || skipDecl(t)) {
      if (inDeclare && t.empty())
        flushTypedEntries(lines, decls, /*noSpaceBeforeComma=*/false);
      continue;
    }
    std::string_view name, r1, type, r2;
    splitBalancedToken(t, name, r1, ';', /*allowQuoted=*/false);
    splitBalancedToken(r1, type, r2, ';', /*allowQuoted=*/false);
    if (name.empty() || type.empty()) continue;
    std::string typeStr(type);
    std::string restStr(trimLeftView(r2));
    if (restStr.empty() && typeStr.back() == ';') {
      typeStr.pop_back();
      restStr = ";";
    }
    decls.push_back({i, std::string(raw.substr(0, leadingSpaceCount(raw))),
                     std::string(name), std::move(typeStr), std::move(restStr)});
  }
  flushTypedEntries(lines, decls, /*noSpaceBeforeComma=*/false);
}

std::string applyPostLayoutTransforms(std::string formatted,
                                      const compiler::FormatStyle &style,
                                      std::string_view eol,
                                      bool insideRoutine) {
  if (formatted.empty()) return formatted;
  auto lines = splitLines(formatted, eol);
  clampMaxEmptyLines(lines, insideRoutine ? style.routineMaxEmptyLines
                                          : style.maxEmptyLines);
  if (style.alignDeclareVariables) applyDeclareVariableAlignment(lines);
  if (style.alignDdlColumns) applyDdlColumnAlignment(lines);
  if (style.alignCaseWhen) applyCaseWhenAlignment(lines);
  if (style.assignmentAlignment != compiler::AssignmentAlignment::None)
    applyAssignmentAlignment(lines, style.assignmentAlignment);
  if (style.alignAliases) applySelectAliasAlignment(lines);
  if (style.clauseAlignment == compiler::ClauseAlignment::RiverRight &&
      style.breakBeforeClauses)
    applyRiverAlignment(lines, style.riverWidth);
  if (style.alignTrailingComments) applyTrailingCommentAlignment(lines);
  return joinLines(lines, eol);
}

bool verifyLosslessOutput(compiler::Dialect dialect,
                          std::string_view input,
                          std::string_view output,
                          const GreenNode &inputRoot,
                          const compiler::FormatOptions &options,
                          std::size_t &commentCountOut,
                          std::string &errorOut) {
  std::vector<std::string_view> inputComments;
  forEachCommentTrivia(inputRoot, [&](std::string_view text) {
    inputComments.emplace_back(text);
  });
  commentCountOut = inputComments.size();

  std::size_t cursor = 0;
  for (const auto &cmt : inputComments) {
    const std::size_t found = output.find(cmt, cursor);
    if (found == std::string_view::npos) {
      errorOut = "CST formatter safety check failed: comment was altered or dropped";
      return false;
    }
    cursor = found + cmt.size();
  }

  const auto inCode = lexForCheck(dialect, input, options, "<cst-in>", /*includeComments=*/false);
  const auto outCode = lexForCheck(dialect, output, options, "<cst-out>", /*includeComments=*/false);
  if (inCode.size() != outCode.size()) {
    errorOut = "CST formatter safety check failed: token count mismatch";
    return false;
  }
  for (std::size_t i = 0; i < inCode.size(); ++i) {
    if (inCode[i].kind != outCode[i].kind) {
      errorOut = "CST formatter safety check failed: token kind mismatch";
      return false;
    }
    if (inCode[i].kind == compiler::TokenKind::Word) {
      if (upperAscii(inCode[i].value) != upperAscii(outCode[i].value)) {
        errorOut = "CST formatter safety check failed: word token spelling changed";
        return false;
      }
    } else if (inCode[i].value != outCode[i].value) {
      errorOut = "CST formatter safety check failed: non-keyword token value changed";
      return false;
    }
  }
  return true;
}

std::vector<compiler::FormatTokenMapping> buildCstTokenMapping(
    compiler::Dialect dialect,
    std::string_view input,
    std::string_view output,
    const compiler::FormatOptions &options) {
  const auto a = lexForCheck(dialect, input, options, "<cst-map-in>", /*includeComments=*/true);
  const auto b = lexForCheck(dialect, output, options, "<cst-map-out>", /*includeComments=*/true);
  std::vector<compiler::FormatTokenMapping> mapping;
  if (a.size() != b.size()) return mapping;
  mapping.reserve(a.size());
  for (std::size_t i = 0; i < a.size(); ++i)
    mapping.push_back({a[i].range, b[i].range});
  return mapping;
}

} // namespace quesail::sql::cst::fmt_post
