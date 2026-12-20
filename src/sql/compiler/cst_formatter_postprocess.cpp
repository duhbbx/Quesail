#include "cst_formatter_postprocess.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace quesail::sql::cst::fmt_post {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::size_t trimRightPos(std::string_view s) {
  std::size_t end = s.size();
  while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r'))
    --end;
  return end;
}

std::size_t leadingSpaceCount(std::string_view s) {
  std::size_t i = 0;
  while (i < s.size() && s[i] == ' ')
    ++i;
  return i;
}

std::string_view trimLeftView(std::string_view s) {
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
    ++i;
  return s.substr(i);
}

int parseDirectiveComment(std::string_view commentText) {
  // Returns -1 for off, +1 for on, 0 for none.
  const std::string low = lowerAscii(commentText);
  const std::string_view tag = "quesail-fmt:";
  const std::size_t pos = low.find(tag);
  if (pos == std::string_view::npos)
    return 0;
  std::string_view rest = low.substr(pos + tag.size());
  while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t'))
    rest.remove_prefix(1);
  if (rest.size() >= 3 && rest.substr(0, 3) == "off") {
    if (rest.size() == 3 || !std::isalnum(static_cast<unsigned char>(rest[3])))
      return -1;
  }
  if (rest.size() >= 2 && rest.substr(0, 2) == "on") {
    if (rest.size() == 2 || !std::isalnum(static_cast<unsigned char>(rest[2])))
      return 1;
  }
  return 0;
}

void scanTokenDirectives(const GreenToken &tok,
                         bool &enabledInOut,
                         bool &disabledAny,
                         bool &sawDirective) {
  auto scanTrivia = [&](const std::vector<GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind != SyntaxKind::LineCommentTrivia &&
          tr.kind != SyntaxKind::BlockCommentTrivia)
        continue;
      const int d = parseDirectiveComment(tr.text);
      if (d == -1) {
        enabledInOut = false;
        disabledAny = true;
        sawDirective = true;
      } else if (d == 1) {
        enabledInOut = true;
        sawDirective = true;
      }
    }
  };
  scanTrivia(tok.leadingTrivia);
  scanTrivia(tok.trailingTrivia);
}

void collectDirectiveTokens(const GreenNode &node,
                            bool &enabledInOut,
                            bool &disabledAny,
                            bool &sawDirective) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        scanTokenDirectives(*tk, enabledInOut, disabledAny, sawDirective);
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      if (sub)
        collectDirectiveTokens(*sub, enabledInOut, disabledAny, sawDirective);
    }
  }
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

// Finds first index of `--` line comment outside quotes and block comments.
std::size_t findTrailingLineComment(std::string_view line) {
  bool inSingle = false, inDouble = false, inBacktick = false, inBlock = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    const char n = i + 1 < line.size() ? line[i + 1] : '\0';
    if (inBlock) {
      if (c == '*' && n == '/') { inBlock = false; ++i; }
      continue;
    }
    if (inSingle) {
      if (c == '\'' && n == '\'') { ++i; continue; }
      if (c == '\'') inSingle = false;
      continue;
    }
    if (inDouble) {
      if (c == '"' && n == '"') { ++i; continue; }
      if (c == '"') inDouble = false;
      continue;
    }
    if (inBacktick) {
      if (c == '`' && n == '`') { ++i; continue; }
      if (c == '`') inBacktick = false;
      continue;
    }
    if (c == '\'') { inSingle = true; continue; }
    if (c == '"') { inDouble = true; continue; }
    if (c == '`') { inBacktick = true; continue; }
    if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
    if (c == '-' && n == '-') return i;
  }
  return std::string_view::npos;
}

// Finds a top-level (paren depth 0, outside quotes/comments) ` AS ` keyword position.
std::size_t findTopLevelAsKeyword(std::string_view code) {
  bool inSingle = false, inDouble = false, inBacktick = false, inBlock = false;
  int paren = 0;
  std::size_t lastAs = std::string_view::npos;
  auto isIdentChar = [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '$';
  };
  for (std::size_t i = 0; i < code.size(); ++i) {
    const char c = code[i];
    const char n = i + 1 < code.size() ? code[i + 1] : '\0';
    if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
    if (inSingle) { if (c == '\'' && n == '\'') { ++i; continue; } if (c == '\'') inSingle = false; continue; }
    if (inDouble) { if (c == '"' && n == '"') { ++i; continue; } if (c == '"') inDouble = false; continue; }
    if (inBacktick) { if (c == '`' && n == '`') { ++i; continue; } if (c == '`') inBacktick = false; continue; }
    if (c == '\'') { inSingle = true; continue; }
    if (c == '"') { inDouble = true; continue; }
    if (c == '`') { inBacktick = true; continue; }
    if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
    if (c == '-' && n == '-') break;
    if (c == '(') { ++paren; continue; }
    if (c == ')' && paren > 0) { --paren; continue; }
    if (paren == 0 && (c == 'a' || c == 'A') && (n == 's' || n == 'S')) {
      const bool leftBoundary = (i == 0 || !isIdentChar(static_cast<unsigned char>(code[i - 1])));
      const bool rightBoundary = (i + 2 >= code.size() || !isIdentChar(static_cast<unsigned char>(code[i + 2])));
      if (leftBoundary && rightBoundary && i > 0) {
        lastAs = i;
      }
    }
  }
  return lastAs;
}

// Finds a top-level single `=` assignment operator (not `==`, `!=`, `<>`, `<=`, `>=`, `:=`, `=>`).
std::size_t findTopLevelEquals(std::string_view code) {
  bool inSingle = false, inDouble = false, inBacktick = false, inBlock = false;
  int paren = 0;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const char c = code[i];
    const char n = i + 1 < code.size() ? code[i + 1] : '\0';
    const char p = i > 0 ? code[i - 1] : '\0';
    if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
    if (inSingle) { if (c == '\'' && n == '\'') { ++i; continue; } if (c == '\'') inSingle = false; continue; }
    if (inDouble) { if (c == '"' && n == '"') { ++i; continue; } if (c == '"') inDouble = false; continue; }
    if (inBacktick) { if (c == '`' && n == '`') { ++i; continue; } if (c == '`') inBacktick = false; continue; }
    if (c == '\'') { inSingle = true; continue; }
    if (c == '"') { inDouble = true; continue; }
    if (c == '`') { inBacktick = true; continue; }
    if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
    if (c == '-' && n == '-') break;
    if (c == '(') { ++paren; continue; }
    if (c == ')' && paren > 0) { --paren; continue; }
    if (paren == 0 && c == '=') {
      if (p == '!' || p == '<' || p == '>' || p == ':' || p == '=' || n == '=' || n == '>')
        continue;
      return i;
    }
  }
  return std::string_view::npos;
}

std::string matchClauseLead(std::string_view trimmed) {
  static const char *const kLeads[] = {
      "LEFT OUTER JOIN",
      "RIGHT OUTER JOIN",
      "FULL OUTER JOIN",
      "LEFT JOIN",
      "RIGHT JOIN",
      "INNER JOIN",
      "FULL JOIN",
      "CROSS JOIN",
      "NATURAL JOIN",
      "UNION ALL",
      "UNION DISTINCT",
      "GROUP BY",
      "ORDER BY",
      "INTERSECT",
      "RETURNING",
      "QUALIFY",
      "SELECT",
      "HAVING",
      "OFFSET",
      "VALUES",
      "EXCEPT",
      "UPDATE",
      "DELETE",
      "INSERT",
      "WHERE",
      "LIMIT",
      "FETCH",
      "UNION",
      "FROM",
      "JOIN",
      "WITH",
      "SET",
      "AND",
      "OR",
      "ON",
  };
  const std::string up = upperAscii(trimmed);
  for (const char *kw : kLeads) {
    const std::string_view ksv(kw);
    if (up.size() >= ksv.size() && up.substr(0, ksv.size()) == ksv) {
      if (up.size() == ksv.size() || up[ksv.size()] == ' ' || up[ksv.size()] == '\t') {
        return std::string(trimmed.substr(0, ksv.size()));
      }
    }
  }
  return {};
}

bool startsWithWord(std::string_view trimmed, std::string_view word) {
  if (trimmed.size() < word.size()) return false;
  if (upperAscii(trimmed.substr(0, word.size())) != upperAscii(word)) return false;
  return trimmed.size() == word.size() ||
         !std::isalnum(static_cast<unsigned char>(trimmed[word.size()]));
}

void clampMaxEmptyLines(std::vector<std::string> &lines, unsigned maxEmpty) {
  std::vector<std::string> out;
  out.reserve(lines.size());
  unsigned emptyRun = 0;
  for (auto &line : lines) {
    const bool isEmpty = trimLeftView(line).empty();
    if (isEmpty) {
      ++emptyRun;
      if (emptyRun <= maxEmpty)
        out.push_back(std::move(line));
    } else {
      emptyRun = 0;
      out.push_back(std::move(line));
    }
  }
  lines.swap(out);
}

void applyRiverAlignment(std::vector<std::string> &lines, unsigned configuredWidth) {
  // Identify top-level clause lead lines belonging to the statement.
  // Skip procedural bodies and pure DDL blocks.
  for (const auto &l : lines) {
    const auto t = trimLeftView(l);
    if (startsWithWord(t, "BEGIN") || startsWithWord(t, "DECLARE") ||
        startsWithWord(t, "CREATE")) {
      return;
    }
  }
  std::vector<std::string> leads(lines.size());
  std::size_t maxKw = 0;
  std::size_t clauseCount = 0;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto t = trimLeftView(lines[i]);
    if (t.empty() || t.substr(0, 2) == "--" || t.substr(0, 2) == "/*")
      continue;
    leads[i] = matchClauseLead(t);
    if (!leads[i].empty()) {
      maxKw = std::max(maxKw, leads[i].size());
      ++clauseCount;
    }
  }
  if (clauseCount == 0 || maxKw == 0)
    return;
  const std::size_t riverCol =
      configuredWidth > 0
          ? std::min<std::size_t>(configuredWidth, 24)
          : std::min<std::size_t>(maxKw, 24);
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto t = trimLeftView(lines[i]);
    if (t.empty()) continue;
    if (!leads[i].empty()) {
      const std::size_t pad = riverCol > leads[i].size() ? (riverCol - leads[i].size()) : 0;
      lines[i] = std::string(pad, ' ') + std::string(t);
    } else if (leadingSpaceCount(lines[i]) > 0 && t.substr(0, 2) != "--" &&
               t.substr(0, 2) != "/*") {
      // Continuation lines (e.g. vertical SELECT items) align with the clause body column.
      lines[i] = std::string(riverCol + 1, ' ') + std::string(t);
    }
  }
}

void applySelectAliasAlignment(std::vector<std::string> &lines) {
  auto flushGroup = [&](const std::vector<std::size_t> &idxs,
                        const std::vector<std::size_t> &asCols) {
    if (idxs.size() < 2) return;
    std::size_t targetCol = 0;
    for (std::size_t c : asCols) targetCol = std::max(targetCol, c);
    for (std::size_t k = 0; k < idxs.size(); ++k) {
      std::string &ln = lines[idxs[k]];
      const std::size_t col = asCols[k];
      if (targetCol > col) {
        ln.insert(col, targetCol - col, ' ');
      }
    }
  };
  bool inSelect = false;
  std::vector<std::size_t> groupIdxs;
  std::vector<std::size_t> groupCols;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    if (startsWithWord(t, "SELECT")) {
      flushGroup(groupIdxs, groupCols);
      groupIdxs.clear();
      groupCols.clear();
      inSelect = true;
    } else if (inSelect &&
               (startsWithWord(t, "FROM") || startsWithWord(t, "WHERE") ||
                startsWithWord(t, "GROUP") || startsWithWord(t, "ORDER") ||
                startsWithWord(t, "HAVING") || startsWithWord(t, "UNION") ||
                startsWithWord(t, "INTERSECT") || startsWithWord(t, "EXCEPT") ||
                startsWithWord(t, "LIMIT") || startsWithWord(t, "INTO"))) {
      flushGroup(groupIdxs, groupCols);
      groupIdxs.clear();
      groupCols.clear();
      inSelect = false;
      continue;
    }
    if (!inSelect) continue;
    const std::size_t cmt = findTrailingLineComment(lines[i]);
    const std::string_view code = cmt == std::string_view::npos
                                      ? std::string_view(lines[i])
                                      : std::string_view(lines[i]).substr(0, cmt);
    const std::size_t asPos = findTopLevelAsKeyword(code);
    if (asPos != std::string_view::npos) {
      // Trim trailing spaces before AS position so re-formatting is strictly idempotent.
      std::size_t baseEnd = asPos;
      while (baseEnd > 1 && lines[i][baseEnd - 1] == ' ' && lines[i][baseEnd - 2] == ' ') {
        lines[i].erase(baseEnd - 1, 1);
        --baseEnd;
      }
      groupIdxs.push_back(i);
      groupCols.push_back(baseEnd);
    } else if (t.empty()) {
      flushGroup(groupIdxs, groupCols);
      groupIdxs.clear();
      groupCols.clear();
    }
  }
  flushGroup(groupIdxs, groupCols);
}

void applyAssignmentAlignment(std::vector<std::string> &lines,
                              compiler::AssignmentAlignment mode) {
  if (mode == compiler::AssignmentAlignment::None)
    return;
  struct Entry {
    std::size_t lineIdx = 0;
    std::string prefix;
    std::string rhs;
    std::string suffix; // trailing comma / spaces / comment
  };
  auto flushGroup = [&](const std::vector<Entry> &entries) {
    if (entries.size() < 2) return;
    std::size_t maxLhs = 0;
    std::size_t maxRhs = 0;
    for (const auto &e : entries) {
      maxLhs = std::max(maxLhs, e.prefix.size());
      maxRhs = std::max(maxRhs, e.rhs.size());
    }
    for (const auto &e : entries) {
      std::string rebuilt = e.prefix;
      rebuilt.append(maxLhs - e.prefix.size(), ' ');
      rebuilt += " = ";
      if (mode == compiler::AssignmentAlignment::EqualsAndValues && maxRhs > e.rhs.size()) {
        rebuilt.append(maxRhs - e.rhs.size(), ' ');
      }
      rebuilt += e.rhs;
      rebuilt += e.suffix;
      lines[e.lineIdx] = std::move(rebuilt);
    }
  };
  bool inSet = false;
  std::vector<Entry> group;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    if (startsWithWord(t, "SET")) {
      flushGroup(group);
      group.clear();
      inSet = true;
    } else if (inSet &&
               (startsWithWord(t, "WHERE") || startsWithWord(t, "FROM") ||
                startsWithWord(t, "RETURNING") || startsWithWord(t, "ORDER") ||
                startsWithWord(t, "LIMIT") || t.empty())) {
      flushGroup(group);
      group.clear();
      inSet = false;
      continue;
    }
    if (!inSet) continue;
    const std::size_t cmt = findTrailingLineComment(lines[i]);
    const std::string_view code = cmt == std::string_view::npos
                                      ? std::string_view(lines[i])
                                      : std::string_view(lines[i]).substr(0, cmt);
    const std::string_view trailingCmt = cmt == std::string_view::npos
                                             ? std::string_view{}
                                             : std::string_view(lines[i]).substr(cmt);
    const std::size_t eq = findTopLevelEquals(code);
    if (eq == std::string_view::npos) {
      flushGroup(group);
      group.clear();
      continue;
    }
    std::string_view lhsView = code.substr(0, eq);
    lhsView = lhsView.substr(0, trimRightPos(lhsView));
    std::string_view rhsView = trimLeftView(code.substr(eq + 1));
    std::string suffix;
    // Separate trailing comma or semicolon from RHS for clean right-alignment.
    const std::size_t rhsTrim = trimRightPos(rhsView);
    std::string_view rhsCore = rhsView.substr(0, rhsTrim);
    std::string_view afterRhs = rhsView.substr(rhsTrim);
    if (!rhsCore.empty() && (rhsCore.back() == ',' || rhsCore.back() == ';')) {
      suffix.push_back(rhsCore.back());
      rhsCore.remove_suffix(1);
    }
    suffix.append(afterRhs);
    suffix.append(trailingCmt);
    // Keep only lines that had a single space around '=' originally (respect SpacesAroundOperators).
    if (eq == 0 || code[eq - 1] != ' ' || eq + 1 >= code.size() || code[eq + 1] != ' ')
      continue;
    group.push_back({i, std::string(lhsView), std::string(rhsCore), std::move(suffix)});
  }
  flushGroup(group);
}

void applyDdlColumnAlignment(std::vector<std::string> &lines) {
  struct ColParts {
    std::size_t lineIdx = 0;
    std::string indent;
    std::string name;
    std::string type;
    std::string rest;
  };
  auto isTableConstraint = [](std::string_view t) {
    return startsWithWord(t, "CONSTRAINT") || startsWithWord(t, "PRIMARY") ||
           startsWithWord(t, "UNIQUE") || startsWithWord(t, "FOREIGN") ||
           startsWithWord(t, "CHECK") || startsWithWord(t, "INDEX") ||
           startsWithWord(t, "KEY") || startsWithWord(t, "FULLTEXT") ||
           startsWithWord(t, "SPATIAL") || startsWithWord(t, "EXCLUDED") ||
           startsWithWord(t, "EXCLUDE");
  };
  auto splitWord = [](std::string_view s, std::string_view &first, std::string_view &rem) {
    s = trimLeftView(s);
    if (s.empty()) { first = {}; rem = {}; return; }
    std::size_t i = 0;
    if (s[0] == '"' || s[0] == '`' || s[0] == '[') {
      const char close = s[0] == '[' ? ']' : s[0];
      ++i;
      while (i < s.size() && s[i] != close) ++i;
      if (i < s.size()) ++i;
    } else {
      while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != ',') {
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
  };
  auto flush = [&](const std::vector<ColParts> &cols) {
    if (cols.size() < 2) return;
    std::size_t maxName = 0, maxType = 0;
    bool anyRest = false;
    for (const auto &c : cols) {
      maxName = std::max(maxName, c.name.size());
      maxType = std::max(maxType, c.type.size());
      if (!c.rest.empty()) anyRest = true;
    }
    for (const auto &c : cols) {
      std::string ln = c.indent + c.name;
      ln.append(maxName - c.name.size() + 1, ' ');
      ln += c.type;
      if (!c.rest.empty()) {
        if (anyRest)
          ln.append(maxType - c.type.size(), ' ');
        if (c.rest.front() != ',' && c.rest.front() != ';')
          ln.push_back(' ');
        ln += c.rest;
      }
      lines[c.lineIdx] = std::move(ln);
    }
  };
  bool inCreateTable = false;
  bool inCols = false;
  std::vector<ColParts> cols;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view raw = lines[i];
    const std::string_view t = trimLeftView(raw);
    if (startsWithWord(t, "CREATE")) {
      const std::string up = upperAscii(t);
      inCreateTable = (up.find("TABLE") != std::string::npos);
      inCols = false;
    }
    if (inCreateTable && !inCols && !raw.empty() &&
        raw.substr(0, trimRightPos(raw)).back() == '(') {
      inCols = true;
      cols.clear();
      continue;
    }
    if (inCols) {
      if (t.empty() || t.front() == ')') {
        flush(cols);
        cols.clear();
        inCols = false;
        inCreateTable = false;
        continue;
      }
      if (t.substr(0, 2) == "--" || t.substr(0, 2) == "/*")
        continue;
      // Handle leading-comma lines: keep leading ", " prefix attached to indent
      std::size_t indLen = leadingSpaceCount(raw);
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
      if (isTableConstraint(body))
        continue;
      std::string_view name, rem1, type, rem2;
      splitWord(body, name, rem1);
      splitWord(rem1, type, rem2);
      if (name.empty() || type.empty()) continue;
      // Skip comma attached to type for clean alignment.
      std::string typeStr(type);
      std::string_view restTrim = trimLeftView(rem2);
      std::string restStr(restTrim);
      if (restStr.empty() && !typeStr.empty() && typeStr.back() == ',') {
        typeStr.pop_back();
        restStr = ",";
      }
      cols.push_back({i, std::move(indentStr), std::string(name), std::move(typeStr), std::move(restStr)});
    }
  }
  flush(cols);
}

void applyTrailingCommentAlignment(std::vector<std::string> &lines) {
  struct Mark {
    std::size_t lineIdx = 0;
    std::size_t codeEnd = 0;
    std::string comment;
  };
  auto flush = [&](const std::vector<Mark> &marks) {
    if (marks.size() < 2) return;
    std::size_t target = 0;
    for (const auto &m : marks) target = std::max(target, m.codeEnd);
    target += 2;
    for (const auto &m : marks) {
      std::string rebuilt = lines[m.lineIdx].substr(0, m.codeEnd);
      rebuilt.append(target - m.codeEnd, ' ');
      rebuilt += m.comment;
      lines[m.lineIdx] = std::move(rebuilt);
    }
  };
  std::vector<Mark> marks;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::size_t cmt = findTrailingLineComment(lines[i]);
    if (cmt == std::string_view::npos) {
      flush(marks);
      marks.clear();
      continue;
    }
    const std::string_view before = std::string_view(lines[i]).substr(0, cmt);
    if (trimLeftView(before).empty()) {
      flush(marks);
      marks.clear();
      continue;
    }
    const std::size_t codeEnd = trimRightPos(before);
    marks.push_back({i, codeEnd, lines[i].substr(cmt)});
  }
  flush(marks);
}

} // namespace

bool updateFormatDirectiveState(const GreenNode &stmtNode,
                                bool &enabledInOut,
                                bool &sawDirectiveInStmt) {
  const bool startedEnabled = enabledInOut;
  bool disabledAny = false;
  sawDirectiveInStmt = false;
  collectDirectiveTokens(stmtNode, enabledInOut, disabledAny, sawDirectiveInStmt);
  return !startedEnabled || disabledAny;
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
  bool inSingle = false, inDouble = false, inBacktick = false, inBlock = false;
  int paren = 0;
  auto isIdent = [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '$'; };
  for (std::size_t i = 0; i + wordUpper.size() <= code.size(); ++i) {
    const char c = code[i];
    const char n = i + 1 < code.size() ? code[i + 1] : '\0';
    if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
    if (inSingle) { if (c == '\'' && n == '\'') { ++i; continue; } if (c == '\'') inSingle = false; continue; }
    if (inDouble) { if (c == '"' && n == '"') { ++i; continue; } if (c == '"') inDouble = false; continue; }
    if (inBacktick) { if (c == '`' && n == '`') { ++i; continue; } if (c == '`') inBacktick = false; continue; }
    if (c == '\'') { inSingle = true; continue; }
    if (c == '"') { inDouble = true; continue; }
    if (c == '`') { inBacktick = true; continue; }
    if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
    if (c == '-' && n == '-') break;
    if (c == '(') { ++paren; continue; }
    if (c == ')' && paren > 0) { --paren; continue; }
    if (paren == 0 && upperAscii(code.substr(i, wordUpper.size())) == wordUpper) {
      const bool leftOk = (i == 0 || !isIdent(static_cast<unsigned char>(code[i - 1])));
      const bool rightOk = (i + wordUpper.size() >= code.size() ||
                            !isIdent(static_cast<unsigned char>(code[i + wordUpper.size()])));
      if (leftOk && rightOk && i > 0) return i;
    }
  }
  return std::string_view::npos;
}

void applyCaseWhenAlignment(std::vector<std::string> &lines) {
  auto flush = [&](const std::vector<std::size_t> &idxs,
                   const std::vector<std::size_t> &cols) {
    if (idxs.size() < 2) return;
    std::size_t target = 0;
    for (std::size_t c : cols) target = std::max(target, c);
    for (std::size_t k = 0; k < idxs.size(); ++k) {
      if (target > cols[k]) lines[idxs[k]].insert(cols[k], target - cols[k], ' ');
    }
  };
  int depth = 0;
  std::vector<std::vector<std::size_t>> idxsStack, colsStack;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view t = trimLeftView(lines[i]);
    if (startsWithWord(t, "CASE") || findTopLevelWord(lines[i], "CASE") != std::string_view::npos) {
      ++depth;
      idxsStack.emplace_back();
      colsStack.emplace_back();
    }
    if (depth > 0 && startsWithWord(t, "WHEN")) {
      const std::size_t cmt = findTrailingLineComment(lines[i]);
      const std::string_view code = cmt == std::string_view::npos
                                        ? std::string_view(lines[i])
                                        : std::string_view(lines[i]).substr(0, cmt);
      std::size_t thenPos = findTopLevelWord(code, "THEN");
      if (thenPos != std::string_view::npos) {
        while (thenPos > 1 && lines[i][thenPos - 1] == ' ' && lines[i][thenPos - 2] == ' ') {
          lines[i].erase(thenPos - 1, 1);
          --thenPos;
        }
        idxsStack.back().push_back(i);
        colsStack.back().push_back(thenPos);
      }
    }
    if (depth > 0 && startsWithWord(t, "END")) {
      flush(idxsStack.back(), colsStack.back());
      idxsStack.pop_back();
      colsStack.pop_back();
      --depth;
    }
  }
  while (!idxsStack.empty()) {
    flush(idxsStack.back(), colsStack.back());
    idxsStack.pop_back();
    colsStack.pop_back();
  }
}

void applyDeclareVariableAlignment(std::vector<std::string> &lines) {
  struct Decl { std::size_t idx = 0; std::string indent, name, type, rest; };
  auto skipDecl = [](std::string_view t) {
    return t.empty() || t.substr(0, 2) == "--" || t.substr(0, 2) == "/*" ||
           startsWithWord(t, "CURSOR") || startsWithWord(t, "TYPE") ||
           startsWithWord(t, "SUBTYPE") || startsWithWord(t, "FUNCTION") ||
           startsWithWord(t, "PROCEDURE") || startsWithWord(t, "PRAGMA");
  };
  auto nextToken = [](std::string_view s, std::string_view &tok, std::string_view &rem) {
    s = trimLeftView(s);
    if (s.empty()) { tok = {}; rem = {}; return; }
    std::size_t i = 0;
    while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != ';') {
      if (s[i] == '(') {
        int d = 1; ++i;
        while (i < s.size() && d > 0) { if (s[i] == '(') ++d; else if (s[i] == ')') --d; ++i; }
      } else ++i;
    }
    tok = s.substr(0, i);
    rem = s.substr(i);
  };
  auto flush = [&](const std::vector<Decl> &decls) {
    if (decls.size() < 2) return;
    std::size_t maxN = 0, maxT = 0;
    bool anyRest = false;
    for (const auto &d : decls) {
      maxN = std::max(maxN, d.name.size());
      maxT = std::max(maxT, d.type.size());
      if (!d.rest.empty()) anyRest = true;
    }
    for (const auto &d : decls) {
      std::string ln = d.indent + d.name;
      ln.append(maxN - d.name.size() + 1, ' ');
      ln += d.type;
      if (!d.rest.empty()) {
        if (anyRest) ln.append(maxT - d.type.size(), ' ');
        if (d.rest.front() != ';') ln.push_back(' ');
        ln += d.rest;
      }
      lines[d.idx] = std::move(ln);
    }
  };
  bool inDeclare = false;
  std::vector<Decl> decls;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view raw = lines[i];
    const std::string_view t = trimLeftView(raw);
    if (startsWithWord(t, "DECLARE")) {
      flush(decls); decls.clear();
      inDeclare = true;
      continue;
    }
    if (inDeclare && startsWithWord(t, "BEGIN")) {
      flush(decls); decls.clear();
      inDeclare = false;
      continue;
    }
    if (!inDeclare || skipDecl(t)) {
      if (inDeclare && t.empty()) { flush(decls); decls.clear(); }
      continue;
    }
    std::string_view name, r1, type, r2;
    nextToken(t, name, r1);
    nextToken(r1, type, r2);
    if (name.empty() || type.empty()) continue;
    std::string typeStr(type);
    std::string restStr(trimLeftView(r2));
    if (restStr.empty() && !typeStr.empty() && typeStr.back() == ';') {
      typeStr.pop_back();
      restStr = ";";
    }
    decls.push_back({i, std::string(raw.substr(0, leadingSpaceCount(raw))),
                     std::string(name), std::move(typeStr), std::move(restStr)});
  }
  flush(decls);
}

std::string applyPostLayoutTransforms(std::string formatted,
                                      const compiler::FormatStyle &style,
                                      std::string_view eol,
                                      bool insideRoutine) {
  if (formatted.empty())
    return formatted;
  const bool needRiver = style.clauseAlignment == compiler::ClauseAlignment::RiverRight &&
                         style.breakBeforeClauses;
  const bool needAlias = style.alignAliases;
  const bool needAssign = style.assignmentAlignment != compiler::AssignmentAlignment::None;
  const bool needDdl = style.alignDdlColumns;
  const bool needCaseWhen = style.alignCaseWhen;
  const bool needDeclare = style.alignDeclareVariables;
  const bool needComment = style.alignTrailingComments;
  const bool needBlankClamp = true;
  if (!needRiver && !needAlias && !needAssign && !needDdl && !needCaseWhen &&
      !needDeclare && !needComment && !needBlankClamp)
    return formatted;

  auto lines = splitLines(formatted, eol);
  if (needBlankClamp)
    clampMaxEmptyLines(lines, insideRoutine ? style.routineMaxEmptyLines
                                            : style.maxEmptyLines);
  if (needDeclare)
    applyDeclareVariableAlignment(lines);
  if (needDdl)
    applyDdlColumnAlignment(lines);
  if (needCaseWhen)
    applyCaseWhenAlignment(lines);
  if (needAssign)
    applyAssignmentAlignment(lines, style.assignmentAlignment);
  if (needAlias)
    applySelectAliasAlignment(lines);
  if (needRiver)
    applyRiverAlignment(lines, style.riverWidth);
  if (needComment)
    applyTrailingCommentAlignment(lines);
  return joinLines(lines, eol);
}

namespace {
void collectCommentsFromToken(const GreenToken &tok, std::vector<std::string_view> &out) {
  for (const auto &tr : tok.leadingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia)
      out.emplace_back(tr.text);
  }
  for (const auto &tr : tok.trailingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia)
      out.emplace_back(tr.text);
  }
}
void collectCommentsFromNode(const GreenNode &node, std::vector<std::string_view> &out) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch))
        collectCommentsFromToken(*tk, out);
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      collectCommentsFromNode(*sub, out);
    }
  }
}
} // namespace

bool verifyLosslessOutput(compiler::Dialect dialect,
                          std::string_view input,
                          std::string_view output,
                          const GreenNode &inputRoot,
                          const compiler::FormatOptions &options,
                          std::size_t &commentCountOut,
                          std::string &errorOut) {
  std::vector<std::string_view> inputComments;
  collectCommentsFromNode(inputRoot, inputComments);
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

  compiler::Compilation inComp(dialect, std::string(input), options.language, "<cst-in>");
  compiler::lex(inComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  compiler::Compilation outComp(dialect, std::string(output), options.language, "<cst-out>");
  compiler::lex(outComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  auto extractCodeTokens = [](const std::vector<compiler::Token> &toks) {
    std::vector<const compiler::Token *> res;
    res.reserve(toks.size());
    for (const auto &t : toks) {
      if (t.kind != compiler::TokenKind::Comment && t.kind != compiler::TokenKind::End)
        res.push_back(&t);
    }
    return res;
  };
  const auto inCode = extractCodeTokens(inComp.tokens);
  const auto outCode = extractCodeTokens(outComp.tokens);
  if (inCode.size() != outCode.size()) {
    errorOut = "CST formatter safety check failed: token count mismatch";
    return false;
  }
  for (std::size_t i = 0; i < inCode.size(); ++i) {
    if (inCode[i]->kind != outCode[i]->kind) {
      errorOut = "CST formatter safety check failed: token kind mismatch";
      return false;
    }
    if (inCode[i]->kind == compiler::TokenKind::Word) {
      if (upperAscii(inCode[i]->value) != upperAscii(outCode[i]->value)) {
        errorOut = "CST formatter safety check failed: word token spelling changed";
        return false;
      }
    } else if (inCode[i]->value != outCode[i]->value) {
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
  compiler::Compilation inComp(dialect, std::string(input), options.language, "<cst-map-in>");
  compiler::lex(inComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  compiler::Compilation outComp(dialect, std::string(output), options.language, "<cst-map-out>");
  compiler::lex(outComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  auto codeTokens = [](const std::vector<compiler::Token> &toks) {
    std::vector<const compiler::Token *> res;
    res.reserve(toks.size());
    for (const auto &t : toks) {
      if (t.kind != compiler::TokenKind::End) res.push_back(&t);
    }
    return res;
  };
  const auto a = codeTokens(inComp.tokens);
  const auto b = codeTokens(outComp.tokens);
  std::vector<compiler::FormatTokenMapping> mapping;
  if (a.size() != b.size()) return mapping;
  mapping.reserve(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    mapping.push_back({a[i]->range, b[i]->range});
  }
  return mapping;
}

} // namespace quesail::sql::cst::fmt_post
