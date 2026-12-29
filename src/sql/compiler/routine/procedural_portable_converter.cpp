#include "procedural_portable_converter.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "conversion_internal.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {
namespace procedural_portable_detail {


ProcFamily classifyFamily(DialectProfile p) {
  const auto st = syntaxDialectTraits(p);
  if (st.isOracle && p.extension == SqlExtension::Dameng) return ProcFamily::Dameng;
  if (st.isOracle) return ProcFamily::Oracle;
  if (st.isPostgres) return ProcFamily::PostgreSQL;
  if (st.isMySql) return ProcFamily::MySQL;
  if (st.isSqlServer) return ProcFamily::SQLServer;
  return ProcFamily::Unsupported;
}

const char *familyLabel(ProcFamily f) {
  switch (f) {
  case ProcFamily::Oracle: return "Oracle";
  case ProcFamily::Dameng: return "Dameng";
  case ProcFamily::PostgreSQL: return "PostgreSQL";
  case ProcFamily::MySQL: return "MySQL";
  case ProcFamily::SQLServer: return "SQL Server";
  case ProcFamily::Unsupported: break;
  }
  return "Unknown";
}

bool isOracleLike(ProcFamily f) { return f == ProcFamily::Oracle || f == ProcFamily::Dameng; }

char toUpperChar(char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }
char toLowerChar(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

std::string upperStr(std::string_view sv) {
  std::string out(sv);
  for (char &c : out) c = toUpperChar(c);
  return out;
}

std::string trim(std::string_view sv) {
  std::size_t b = 0, e = sv.size();
  while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
  return std::string(sv.substr(b, e - b));
}

bool startsWithNoCase(std::string_view haystack, std::size_t pos, std::string_view needle) {
  if (pos + needle.size() > haystack.size()) return false;
  for (std::size_t i = 0; i < needle.size(); ++i) {
    if (toUpperChar(haystack[pos + i]) != toUpperChar(needle[i])) return false;
  }
  return true;
}

bool isIdentChar(char c) {
  const auto u = static_cast<unsigned char>(c);
  return std::isalnum(u) || c == '_' || c == '$' || c == '#';
}

bool isWordBoundaryBefore(std::string_view s, std::size_t pos) {
  return pos == 0 || !isIdentChar(s[pos - 1]);
}

bool isWordBoundaryAfter(std::string_view s, std::size_t pos) {
  return pos >= s.size() || !isIdentChar(s[pos]);
}

bool matchKeywordAt(std::string_view s, std::size_t pos, std::string_view kw) {
  return isWordBoundaryBefore(s, pos) && startsWithNoCase(s, pos, kw) &&
         isWordBoundaryAfter(s, pos + kw.size());
}

std::size_t skipWsAndComments(std::string_view s, std::size_t pos) {
  while (pos < s.size()) {
    if (std::isspace(static_cast<unsigned char>(s[pos]))) {
      ++pos;
    } else if (pos + 1 < s.size() && s[pos] == '-' && s[pos + 1] == '-') {
      pos += 2;
      while (pos < s.size() && s[pos] != '\n') ++pos;
    } else if (pos + 1 < s.size() && s[pos] == '/' && s[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < s.size() && !(s[pos] == '*' && s[pos + 1] == '/')) ++pos;
      pos = (pos + 1 < s.size()) ? pos + 2 : s.size();
    } else {
      break;
    }
  }
  return pos;
}

// Advances past a string literal, quoted identifier, or comment if one starts at `pos`.
// Returns the new position (> pos) if skipped, or `pos` otherwise.
std::size_t skipProtectedSpan(std::string_view s, std::size_t pos, bool allowDollarQuote) {
  if (pos >= s.size()) return pos;
  const char ch = s[pos];
  if (ch == '-' && pos + 1 < s.size() && s[pos + 1] == '-') {
    std::size_t i = pos + 2;
    while (i < s.size() && s[i] != '\n') ++i;
    return i;
  }
  if (ch == '/' && pos + 1 < s.size() && s[pos + 1] == '*') {
    std::size_t i = pos + 2;
    while (i + 1 < s.size() && !(s[i] == '*' && s[i + 1] == '/')) ++i;
    return (i + 1 < s.size()) ? i + 2 : s.size();
  }
  if (ch == '\'') {
    std::size_t i = pos + 1;
    while (i < s.size()) {
      if (s[i] == '\'' && i + 1 < s.size() && s[i + 1] == '\'') {
        i += 2;
        continue;
      }
      if (s[i] == '\'') return i + 1;
      ++i;
    }
    return s.size();
  }
  if (ch == '"' || ch == '`') {
    std::size_t i = pos + 1;
    while (i < s.size()) {
      if (s[i] == ch && i + 1 < s.size() && s[i + 1] == ch) {
        i += 2;
        continue;
      }
      if (s[i] == ch) return i + 1;
      ++i;
    }
    return s.size();
  }
  if (ch == '[') {
    std::size_t i = pos + 1;
    while (i < s.size() && s[i] != ']') ++i;
    return i < s.size() ? i + 1 : s.size();
  }
  if (allowDollarQuote && ch == '$') {
    std::size_t j = pos + 1;
    while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
    if (j < s.size() && s[j] == '$') {
      const std::string_view tag = s.substr(pos, j - pos + 1);
      const std::size_t close = s.find(tag, j + 1);
      if (close != std::string_view::npos) return close + tag.size();
    }
  }
  return pos;
}

// Finds the matching ')' for '(' at `openPos`, respecting strings and comments.
std::size_t findMatchingParen(std::string_view s, std::size_t openPos) {
  int depth = 0;
  for (std::size_t i = openPos; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (s[i] == '(') ++depth;
    else if (s[i] == ')') {
      --depth;
      if (depth == 0) return i;
    }
    ++i;
  }
  return std::string_view::npos;
}

std::string stripIdentifierQuotes(std::string_view s) {
  std::string t = trim(s);
  if (t.size() >= 2) {
    if ((t.front() == '"' && t.back() == '"') ||
        (t.front() == '`' && t.back() == '`') ||
        (t.front() == '[' && t.back() == ']')) {
      return t.substr(1, t.size() - 2);
    }
  }
  return t;
}

std::string shortObjectName(std::string_view qualified) {
  std::size_t lastDot = std::string_view::npos;
  for (std::size_t i = 0; i < qualified.size();) {
    const std::size_t next = skipProtectedSpan(qualified, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (qualified[i] == '.') lastDot = i;
    ++i;
  }
  std::string part = lastDot == std::string_view::npos
                         ? std::string(qualified)
                         : std::string(qualified.substr(lastDot + 1));
  part = stripIdentifierQuotes(part);
  std::string clean;
  for (char c : part) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') clean.push_back(toLowerChar(c));
    else clean.push_back('_');
  }
  return clean.empty() ? std::string("obj") : clean;
}

std::string readQualifiedIdent(std::string_view s, std::size_t &pos) {
  pos = skipWsAndComments(s, pos);
  const std::size_t start = pos;
  while (pos < s.size()) {
    if (s[pos] == '"' || s[pos] == '`' || s[pos] == '[') {
      const char close = s[pos] == '[' ? ']' : s[pos];
      ++pos;
      while (pos < s.size() && s[pos] != close) ++pos;
      if (pos < s.size()) ++pos;
    } else if (isIdentChar(s[pos])) {
      while (pos < s.size() && isIdentChar(s[pos])) ++pos;
    } else {
      break;
    }
    const std::size_t after = skipWsAndComments(s, pos);
    if (after < s.size() && s[after] == '.') {
      pos = skipWsAndComments(s, after + 1);
    } else {
      break;
    }
  }
  return trim(s.substr(start, pos - start));
}

// Rewrites identifiers/dotted tokens safely outside strings & comments.
std::string rewriteOutsideStrings(std::string_view src,
                                  const std::function<std::optional<std::string>(std::string_view, std::size_t, std::size_t &)> &replacer,
                                  bool allowDollarQuote) {
  std::string out;
  out.reserve(src.size() + 64);
  std::size_t i = 0;
  while (i < src.size()) {
    const std::size_t next = skipProtectedSpan(src, i, allowDollarQuote);
    if (next > i) {
      out.append(src.data() + i, next - i);
      i = next;
      continue;
    }
    std::size_t consumed = i;
    if (auto rep = replacer(src, i, consumed); rep && consumed > i) {
      out += *rep;
      i = consumed;
      continue;
    }
    out.push_back(src[i]);
    ++i;
  }
  return out;
}

std::vector<std::string> splitTopLevelArgs(std::string_view s) {
  std::vector<std::string> args;
  std::size_t start = 0;
  int depth = 0;
  for (std::size_t i = 0; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (s[i] == '(') ++depth;
    else if (s[i] == ')') --depth;
    else if (s[i] == ',' && depth == 0) {
      args.push_back(trim(s.substr(start, i - start)));
      start = i + 1;
    }
    ++i;
  }
  const std::string tail = trim(s.substr(start));
  if (!tail.empty()) args.push_back(tail);
  return args;
}


void FidelityTracker::add(FidelityLevel level, std::string category, std::string src, std::string dst, std::string detail) {
  for (const auto &e : entries) {
    if (e.category == category && e.sourceConstruct == src && e.targetConstruct == dst) return;
  }
  entries.push_back({level, 1, std::move(category), std::move(src), std::move(dst), std::move(detail), {}});
}

} // namespace procedural_portable_detail

namespace {
using namespace procedural_portable_detail;

struct ProceduralHeader {
  enum class Kind { Unknown, Procedure, Function, Trigger };
  Kind kind = Kind::Unknown;
  bool orReplace = false;
  std::string name;
  std::string paramsRaw;
  std::string returnType;
  // Trigger-specific
  std::string triggerTiming; // BEFORE | AFTER | INSTEAD OF
  std::string triggerEvents; // INSERT | UPDATE | DELETE | INSERT OR UPDATE ...
  std::string triggerTable;
  bool forEachRow = true;
  std::string triggerWhen;
  // Body sections
  std::string declareSection;
  std::string bodySection;
  bool bodyIsTriggerFuncCall = false;
  std::string calledTriggerFunc;
  // Modifiers detected
  bool hasDamengEncryption = false;
  bool hasDamengCalculate = false;
};

// Strips trailing Oracle/SQLServer client terminators ('/', 'GO') and outer whitespace.
std::string stripClientTerminator(std::string sql) {
  sql = trim(sql);
  // Strip trailing standalone '/' line
  std::size_t lastNl = sql.find_last_of("\r\n");
  if (lastNl != std::string::npos) {
    const std::string tail = trim(sql.substr(lastNl + 1));
    if (tail == "/" || upperStr(tail) == "GO") sql = trim(sql.substr(0, lastNl));
  } else if (sql == "/" || upperStr(sql) == "GO") {
    sql.clear();
  }
  return sql;
}

// Extracts Dameng routine modifiers (WITH ENCRYPTION, FOR CALCULATE) from header text.
std::string stripDamengModifiers(std::string text, bool &enc, bool &calc, FidelityTracker &ft) {
  auto out = rewriteOutsideStrings(text, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "WITH")) {
      std::size_t p = skipWsAndComments(s, i + 4);
      if (matchKeywordAt(s, p, "ENCRYPTION")) {
        enc = true;
        end = p + 10;
        return std::string("");
      }
    }
    if (matchKeywordAt(s, i, "FOR")) {
      std::size_t p = skipWsAndComments(s, i + 3);
      if (matchKeywordAt(s, p, "CALCULATE")) {
        calc = true;
        end = p + 9;
        return std::string("");
      }
    }
    return std::nullopt;
  });
  if (enc) {
    ft.add(FidelityLevel::ManualReviewRequired, "routine", "WITH ENCRYPTION", "(omitted)",
           "Dameng WITH ENCRYPTION modifier has no portable equivalent and was omitted");
    ft.notes.push_back("Dameng WITH ENCRYPTION omitted; apply target database access control/encryption policies if needed.");
  }
  if (calc) {
    ft.add(FidelityLevel::ManualReviewRequired, "routine", "FOR CALCULATE", "(omitted)",
           "Dameng FOR CALCULATE modifier was omitted during cross-dialect conversion");
    ft.notes.push_back("Dameng FOR CALCULATE omitted; verify deterministic/parallel execution flags in target dialect.");
  }
  return out;
}

// Extracts PG dollar-quoted body (AS $$ ... $$ LANGUAGE plpgsql) if present.
bool extractDollarQuotedBody(std::string_view s, std::size_t fromPos, std::string &bodyOut) {
  for (std::size_t i = fromPos; i < s.size();) {
    if (s[i] == '$') {
      std::size_t j = i + 1;
      while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
      if (j < s.size() && s[j] == '$') {
        const std::string_view tag = s.substr(i, j - i + 1);
        const std::size_t close = s.find(tag, j + 1);
        if (close != std::string_view::npos) {
          bodyOut = trim(s.substr(j + 1, close - (j + 1)));
          return true;
        }
      }
    }
    const std::size_t next = skipProtectedSpan(s, i, false);
    i = next > i ? next : i + 1;
  }
  return false;
}

// Splits a routine body into optional DECLARE section and inner BEGIN..END statements.
void splitDeclareAndBegin(std::string_view raw, std::string &declareOut, std::string &innerBodyOut) {
  const std::string_view s = raw;
  std::size_t p = skipWsAndComments(s, 0);
  std::size_t beginPos = std::string_view::npos;

  // Search for top-level BEGIN keyword (skipping strings/comments).
  for (std::size_t i = p; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (matchKeywordAt(s, i, "BEGIN")) {
      beginPos = i;
      break;
    }
    ++i;
  }

  if (beginPos == std::string_view::npos) {
    innerBodyOut = trim(s);
    return;
  }

  std::string decl = trim(s.substr(p, beginPos - p));
  // Strip leading DECLARE keyword if present (PG/MySQL/Oracle anonymous).
  if (decl.size() >= 7 && matchKeywordAt(decl, 0, "DECLARE")) {
    decl = trim(decl.substr(7));
  }
  declareOut = decl;

  // Find matching END for the BEGIN at beginPos.
  int depth = 0;
  std::size_t endPos = std::string_view::npos;
  for (std::size_t i = beginPos; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (matchKeywordAt(s, i, "BEGIN")) {
      ++depth;
      i += 5;
      continue;
    }
    if (matchKeywordAt(s, i, "CASE")) {
      ++depth;
      i += 4;
      continue;
    }
    if (matchKeywordAt(s, i, "IF")) {
      // Only count standalone IF (not END IF)
      std::size_t b = i;
      while (b > 0 && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
      const bool afterEnd = (b >= 3 && matchKeywordAt(s, b - 3, "END"));
      if (!afterEnd) ++depth;
      i += 2;
      continue;
    }
    if (matchKeywordAt(s, i, "LOOP")) {
      std::size_t b = i;
      while (b > 0 && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
      const bool afterEnd = (b >= 3 && matchKeywordAt(s, b - 3, "END"));
      if (!afterEnd) ++depth;
      i += 4;
      continue;
    }
    if (matchKeywordAt(s, i, "END")) {
      std::size_t after = skipWsAndComments(s, i + 3);
      if (matchKeywordAt(s, after, "IF") || matchKeywordAt(s, after, "LOOP") ||
          matchKeywordAt(s, after, "CASE") || matchKeywordAt(s, after, "TRY") ||
          matchKeywordAt(s, after, "CATCH")) {
        if (matchKeywordAt(s, after, "IF") || matchKeywordAt(s, after, "LOOP") ||
            matchKeywordAt(s, after, "CASE")) {
          if (depth > 0) --depth;
        }
        i = after + 2;
        continue;
      }
      --depth;
      if (depth == 0) {
        endPos = i;
        break;
      }
      i += 3;
      continue;
    }
    ++i;
  }
  if (endPos == std::string_view::npos) {
    innerBodyOut = trim(s.substr(beginPos + 5));
  } else {
    innerBodyOut = trim(s.substr(beginPos + 5, endPos - (beginPos + 5)));
  }
}

bool parseProceduralHeader(std::string_view sql, ProceduralHeader &hdr, FidelityTracker &ft) {
  std::string cleaned = stripClientTerminator(std::string(sql));
  std::size_t p = skipWsAndComments(cleaned, 0);
  if (!matchKeywordAt(cleaned, p, "CREATE")) return false;
  p = skipWsAndComments(cleaned, p + 6);

  if (matchKeywordAt(cleaned, p, "OR")) {
    std::size_t p2 = skipWsAndComments(cleaned, p + 2);
    if (matchKeywordAt(cleaned, p2, "REPLACE")) {
      hdr.orReplace = true;
      p = skipWsAndComments(cleaned, p2 + 7);
    } else if (matchKeywordAt(cleaned, p2, "ALTER")) {
      hdr.orReplace = true;
      p = skipWsAndComments(cleaned, p2 + 5);
    }
  }
  // Skip optional modifiers before object kind (DEFINER=..., TEMP, EDITIONABLE, etc.)
  for (int guard = 0; guard < 8 && p < cleaned.size(); ++guard) {
    if (matchKeywordAt(cleaned, p, "DEFINER")) {
      p = skipWsAndComments(cleaned, p + 7);
      if (p < cleaned.size() && cleaned[p] == '=') p = skipWsAndComments(cleaned, p + 1);
      while (p < cleaned.size() && !std::isspace(static_cast<unsigned char>(cleaned[p]))) {
        const std::size_t next = skipProtectedSpan(cleaned, p, false);
        p = next > p ? next : p + 1;
      }
      p = skipWsAndComments(cleaned, p);
      continue;
    }
    if (matchKeywordAt(cleaned, p, "EDITIONABLE") || matchKeywordAt(cleaned, p, "NONEDITIONABLE") ||
        matchKeywordAt(cleaned, p, "TEMP") || matchKeywordAt(cleaned, p, "TEMPORARY") ||
        matchKeywordAt(cleaned, p, "FORCE")) {
      while (p < cleaned.size() && isIdentChar(cleaned[p])) ++p;
      p = skipWsAndComments(cleaned, p);
      continue;
    }
    break;
  }

  if (matchKeywordAt(cleaned, p, "PROCEDURE") || matchKeywordAt(cleaned, p, "PROC")) {
    hdr.kind = ProceduralHeader::Kind::Procedure;
    p += matchKeywordAt(cleaned, p, "PROCEDURE") ? 9 : 4;
  } else if (matchKeywordAt(cleaned, p, "FUNCTION")) {
    hdr.kind = ProceduralHeader::Kind::Function;
    p += 8;
  } else if (matchKeywordAt(cleaned, p, "TRIGGER")) {
    hdr.kind = ProceduralHeader::Kind::Trigger;
    p += 7;
  } else {
    return false;
  }

  hdr.name = readQualifiedIdent(cleaned, p);
  if (hdr.name.empty()) return false;
  p = skipWsAndComments(cleaned, p);

  if (hdr.kind == ProceduralHeader::Kind::Trigger) {
    // Parse timing (BEFORE / AFTER / INSTEAD OF)
    if (matchKeywordAt(cleaned, p, "BEFORE")) {
      hdr.triggerTiming = "BEFORE";
      p = skipWsAndComments(cleaned, p + 6);
    } else if (matchKeywordAt(cleaned, p, "AFTER")) {
      hdr.triggerTiming = "AFTER";
      p = skipWsAndComments(cleaned, p + 5);
    } else if (matchKeywordAt(cleaned, p, "INSTEAD")) {
      std::size_t p2 = skipWsAndComments(cleaned, p + 7);
      if (matchKeywordAt(cleaned, p2, "OF")) {
        hdr.triggerTiming = "INSTEAD OF";
        p = skipWsAndComments(cleaned, p2 + 2);
      }
    }
    // Check SQL Server style: CREATE TRIGGER trg ON tbl AFTER INSERT, UPDATE AS ...
    if (hdr.triggerTiming.empty() && matchKeywordAt(cleaned, p, "ON")) {
      p = skipWsAndComments(cleaned, p + 2);
      hdr.triggerTable = readQualifiedIdent(cleaned, p);
      p = skipWsAndComments(cleaned, p);
      if (matchKeywordAt(cleaned, p, "FOR") || matchKeywordAt(cleaned, p, "AFTER")) {
        hdr.triggerTiming = "AFTER";
        p = skipWsAndComments(cleaned, p + (matchKeywordAt(cleaned, p, "AFTER") ? 5 : 3));
      } else if (matchKeywordAt(cleaned, p, "INSTEAD")) {
        std::size_t p2 = skipWsAndComments(cleaned, p + 7);
        if (matchKeywordAt(cleaned, p2, "OF")) {
          hdr.triggerTiming = "INSTEAD OF";
          p = skipWsAndComments(cleaned, p2 + 2);
        }
      }
    }
    // Collect events up to ON / AS / BEGIN / WITH / DECLARE / FOR EACH / WHEN
    std::size_t evStart = p;
    std::size_t evEnd = p;
    while (p < cleaned.size()) {
      const std::size_t next = skipProtectedSpan(cleaned, p, false);
      if (next > p) {
        p = next;
        evEnd = p;
        continue;
      }
      if (matchKeywordAt(cleaned, p, "ON") || matchKeywordAt(cleaned, p, "AS") ||
          matchKeywordAt(cleaned, p, "BEGIN") || matchKeywordAt(cleaned, p, "DECLARE") ||
          matchKeywordAt(cleaned, p, "WITH") || matchKeywordAt(cleaned, p, "FOR") ||
          matchKeywordAt(cleaned, p, "WHEN")) {
        break;
      }
      ++p;
      evEnd = p;
    }
    hdr.triggerEvents = trim(cleaned.substr(evStart, evEnd - evStart));
    // Normalize SQL Server comma-separated events "INSERT, UPDATE" -> "INSERT OR UPDATE"
    hdr.triggerEvents = rewriteOutsideStrings(hdr.triggerEvents, [](std::string_view s, std::size_t i, std::size_t &e) -> std::optional<std::string> {
      if (s[i] == ',') {
        e = i + 1;
        return std::string(" OR ");
      }
      return std::nullopt;
    });
    if (hdr.triggerTiming.empty()) hdr.triggerTiming = "AFTER";

    p = skipWsAndComments(cleaned, p);
    if (hdr.triggerTable.empty() && matchKeywordAt(cleaned, p, "ON")) {
      p = skipWsAndComments(cleaned, p + 2);
      hdr.triggerTable = readQualifiedIdent(cleaned, p);
      p = skipWsAndComments(cleaned, p);
    }

    // Parse optional FOR EACH ROW/STATEMENT, WHEN (...), WITH ENCRYPTION, REFERENCING...
    std::size_t bodyStart = cleaned.size();
    while (p < cleaned.size()) {
      p = skipWsAndComments(cleaned, p);
      if (matchKeywordAt(cleaned, p, "FOR")) {
        std::size_t q = skipWsAndComments(cleaned, p + 3);
        if (matchKeywordAt(cleaned, q, "EACH")) {
          q = skipWsAndComments(cleaned, q + 4);
          if (matchKeywordAt(cleaned, q, "STATEMENT")) {
            hdr.forEachRow = false;
            p = q + 9;
            continue;
          }
          if (matchKeywordAt(cleaned, q, "ROW")) {
            hdr.forEachRow = true;
            p = q + 3;
            continue;
          }
        }
        if (matchKeywordAt(cleaned, q, "CALCULATE")) {
          hdr.hasDamengCalculate = true;
          p = q + 9;
          continue;
        }
      }
      if (matchKeywordAt(cleaned, p, "WITH")) {
        std::size_t q = skipWsAndComments(cleaned, p + 4);
        if (matchKeywordAt(cleaned, q, "ENCRYPTION")) {
          hdr.hasDamengEncryption = true;
          p = q + 10;
          continue;
        }
      }
      if (matchKeywordAt(cleaned, p, "WHEN")) {
        std::size_t q = skipWsAndComments(cleaned, p + 4);
        if (q < cleaned.size() && cleaned[q] == '(') {
          const std::size_t close = findMatchingParen(cleaned, q);
          if (close != std::string_view::npos) {
            hdr.triggerWhen = trim(cleaned.substr(q + 1, close - q - 1));
            p = close + 1;
            continue;
          }
        }
      }
      if (matchKeywordAt(cleaned, p, "EXECUTE")) {
        std::size_t q = skipWsAndComments(cleaned, p + 7);
        if (matchKeywordAt(cleaned, q, "FUNCTION") || matchKeywordAt(cleaned, q, "PROCEDURE")) {
          q = skipWsAndComments(cleaned, q + (matchKeywordAt(cleaned, q, "FUNCTION") ? 8 : 9));
          hdr.bodyIsTriggerFuncCall = true;
          hdr.calledTriggerFunc = readQualifiedIdent(cleaned, q);
          bodyStart = cleaned.size();
          break;
        }
      }
      if (matchKeywordAt(cleaned, p, "AS") || matchKeywordAt(cleaned, p, "IS")) {
        bodyStart = skipWsAndComments(cleaned, p + 2);
        break;
      }
      if (matchKeywordAt(cleaned, p, "DECLARE") || matchKeywordAt(cleaned, p, "BEGIN")) {
        bodyStart = p;
        break;
      }
      const std::size_t next = skipProtectedSpan(cleaned, p, false);
      p = next > p ? next : p + 1;
    }
    if (bodyStart < cleaned.size()) {
      std::string rawBody = stripDamengModifiers(cleaned.substr(bodyStart), hdr.hasDamengEncryption, hdr.hasDamengCalculate, ft);
      splitDeclareAndBegin(rawBody, hdr.declareSection, hdr.bodySection);
    } else if (hdr.hasDamengEncryption || hdr.hasDamengCalculate) {
      bool e = false, c = false;
      stripDamengModifiers(hdr.hasDamengEncryption ? "WITH ENCRYPTION" : "FOR CALCULATE", e, c, ft);
    }
    return !hdr.triggerTable.empty();
  }

  // Procedure / Function parameters
  if (p < cleaned.size() && cleaned[p] == '(') {
    const std::size_t close = findMatchingParen(cleaned, p);
    if (close != std::string_view::npos) {
      hdr.paramsRaw = trim(cleaned.substr(p + 1, close - p - 1));
      p = skipWsAndComments(cleaned, close + 1);
    }
  } else if (hdr.kind == ProceduralHeader::Kind::Procedure) {
    // SQL Server allows CREATE PROCEDURE p @a INT, @b VARCHAR(20) AS BEGIN ... END
    std::size_t paramStart = p;
    std::size_t paramEnd = p;
    while (p < cleaned.size()) {
      if (matchKeywordAt(cleaned, p, "AS") || matchKeywordAt(cleaned, p, "IS") ||
          matchKeywordAt(cleaned, p, "WITH") || matchKeywordAt(cleaned, p, "BEGIN")) {
        break;
      }
      const std::size_t next = skipProtectedSpan(cleaned, p, false);
      p = next > p ? next : p + 1;
      paramEnd = p;
    }
    hdr.paramsRaw = trim(cleaned.substr(paramStart, paramEnd - paramStart));
  }

  // Strip Dameng modifiers from remaining header + find RETURNS / AS / IS / BEGIN
  std::size_t bodyStart = cleaned.size();
  while (p < cleaned.size()) {
    p = skipWsAndComments(cleaned, p);
    if (matchKeywordAt(cleaned, p, "RETURN") || matchKeywordAt(cleaned, p, "RETURNS")) {
      const bool hasS = matchKeywordAt(cleaned, p, "RETURNS");
      std::size_t rStart = skipWsAndComments(cleaned, p + (hasS ? 7 : 6));
      std::size_t rEnd = rStart;
      p = rStart;
      while (p < cleaned.size()) {
        if (matchKeywordAt(cleaned, p, "IS") || matchKeywordAt(cleaned, p, "AS") ||
            matchKeywordAt(cleaned, p, "BEGIN") || matchKeywordAt(cleaned, p, "DETERMINISTIC") ||
            matchKeywordAt(cleaned, p, "PIPELINED") || matchKeywordAt(cleaned, p, "WITH") ||
            matchKeywordAt(cleaned, p, "FOR") || matchKeywordAt(cleaned, p, "LANGUAGE") ||
            matchKeywordAt(cleaned, p, "NOT")) {
          break;
        }
        const std::size_t next = skipProtectedSpan(cleaned, p, false);
        p = next > p ? next : p + 1;
        rEnd = p;
      }
      hdr.returnType = trim(cleaned.substr(rStart, rEnd - rStart));
      continue;
    }
    if (matchKeywordAt(cleaned, p, "WITH")) {
      std::size_t q = skipWsAndComments(cleaned, p + 4);
      if (matchKeywordAt(cleaned, q, "ENCRYPTION")) {
        hdr.hasDamengEncryption = true;
        p = q + 10;
        continue;
      }
    }
    if (matchKeywordAt(cleaned, p, "FOR")) {
      std::size_t q = skipWsAndComments(cleaned, p + 3);
      if (matchKeywordAt(cleaned, q, "CALCULATE")) {
        hdr.hasDamengCalculate = true;
        p = q + 9;
        continue;
      }
    }
    if (matchKeywordAt(cleaned, p, "AS") || matchKeywordAt(cleaned, p, "IS")) {
      bodyStart = skipWsAndComments(cleaned, p + 2);
      break;
    }
    if (matchKeywordAt(cleaned, p, "BEGIN")) {
      bodyStart = p;
      break;
    }
    const std::size_t next = skipProtectedSpan(cleaned, p, false);
    p = next > p ? next : p + 1;
  }

  std::string rawBody;
  if (bodyStart < cleaned.size()) {
    if (!extractDollarQuotedBody(cleaned, bodyStart, rawBody)) {
      rawBody = cleaned.substr(bodyStart);
    }
    rawBody = stripDamengModifiers(std::move(rawBody), hdr.hasDamengEncryption, hdr.hasDamengCalculate, ft);
  }
  if (hdr.hasDamengEncryption || hdr.hasDamengCalculate) {
    bool dummyE = false, dummyC = false;
    stripDamengModifiers(std::string(hdr.hasDamengEncryption ? "WITH ENCRYPTION " : "") +
                             (hdr.hasDamengCalculate ? "FOR CALCULATE" : ""),
                         dummyE, dummyC, ft);
  }
  splitDeclareAndBegin(rawBody, hdr.declareSection, hdr.bodySection);
  return true;
}

std::string convertParams(std::string_view raw, ProcFamily target) {
  if (trim(raw).empty()) return "";
  const auto parts = splitTopLevelArgs(raw);
  std::vector<std::string> outParts;
  for (const auto &part : parts) {
    std::string p = trim(part);
    if (p.empty()) continue;
    // Tokenize simple parameter: [IN|OUT|INOUT|IN OUT] name [IN|OUT|IN OUT] type...
    std::string mode;
    std::string name;
    std::string typeRest;
    std::size_t idx = 0;
    auto readWord = [&]() -> std::string {
      idx = skipWsAndComments(p, idx);
      const std::size_t s = idx;
      while (idx < p.size() && (isIdentChar(p[idx]) || p[idx] == '@')) ++idx;
      return p.substr(s, idx - s);
    };
    std::string w1 = readWord();
    const std::string w1u = upperStr(w1);
    if (w1u == "IN" || w1u == "OUT" || w1u == "INOUT") {
      mode = w1u;
      if (mode == "IN") {
        std::size_t save = idx;
        if (upperStr(readWord()) == "OUT") mode = "INOUT";
        else idx = save;
      }
      name = readWord();
    } else {
      name = w1;
      std::size_t save = idx;
      std::string w2 = readWord();
      std::string w2u = upperStr(w2);
      if (w2u == "IN" || w2u == "OUT" || w2u == "INOUT") {
        mode = w2u;
        if (mode == "IN") {
          std::size_t save2 = idx;
          if (upperStr(readWord()) == "OUT") mode = "INOUT";
          else idx = save2;
        }
      } else {
        idx = save;
      }
    }
    typeRest = mapDataTypes(trim(p.substr(idx)), target);
    if (target == ProcFamily::SQLServer) {
      if (!name.empty() && name[0] != '@') name = "@" + name;
      std::string out = name + (typeRest.empty() ? "" : " " + typeRest);
      if (mode == "OUT" || mode == "INOUT") out += " OUTPUT";
      outParts.push_back(out);
    } else if (isOracleLike(target)) {
      if (!name.empty() && name[0] == '@') name.erase(0, 1);
      std::string oracleMode = mode == "INOUT" ? "IN OUT" : mode;
      outParts.push_back(name + (oracleMode.empty() ? "" : " " + oracleMode) +
                         (typeRest.empty() ? "" : " " + typeRest));
    } else {
      if (!name.empty() && name[0] == '@') name.erase(0, 1);
      outParts.push_back((mode.empty() ? "" : mode + " ") + name +
                         (typeRest.empty() ? "" : " " + typeRest));
    }
  }
  std::string joined;
  for (std::size_t i = 0; i < outParts.size(); ++i) {
    if (i) joined += ", ";
    joined += outParts[i];
  }
  return joined;
}

std::string convertDeclares(std::string_view raw, ProcFamily target) {
  std::string trimmed = trim(raw);
  if (trimmed.empty()) return "";
  std::vector<std::string> lines;
  std::size_t i = 0;
  while (i < trimmed.size()) {
    // Preserve standalone block comments emitted by earlier passes (e.g. PRAGMA AUTONOMOUS_TRANSACTION warning)
    const std::size_t wsEnd = skipWsAndComments(trimmed, i);
    if (wsEnd > i) {
      std::string leading = trim(trimmed.substr(i, wsEnd - i));
      if (leading.find("/*") != std::string::npos) {
        lines.push_back(leading);
      }
      i = wsEnd;
      if (i >= trimmed.size()) break;
    }
    const std::size_t semi = findStatementSemi(trimmed, i);
    std::string stmt = trim(trimmed.substr(i, semi - i));
    i = (semi < trimmed.size()) ? semi + 1 : semi;
    if (stmt.empty()) continue;

    // Pass through already-lowered cursor declarations and pragmas verbatim
    const bool isCursorStmt =
        matchKeywordAt(stmt, 0, "CURSOR") ||
        (stmt.find("CURSOR") != std::string::npos &&
         (matchKeywordAt(stmt, 0, "DECLARE") ||
          [&]() {
            std::size_t p = 0;
            (void)readQualifiedIdent(stmt, p);
            p = skipWsAndComments(stmt, p);
            return matchKeywordAt(stmt, p, "CURSOR");
          }()));
    if (isCursorStmt || matchKeywordAt(stmt, 0, "PRAGMA")) {
      lines.push_back(stmt + ";");
      continue;
    }

    stmt = mapDataTypes(stmt, target);
    if (matchKeywordAt(stmt, 0, "DECLARE")) stmt = trim(stmt.substr(7));
    if (target == ProcFamily::MySQL || target == ProcFamily::SQLServer) {
      stmt = rewriteOutsideStrings(stmt, [target](std::string_view s, std::size_t p, std::size_t &e) -> std::optional<std::string> {
        if (p + 1 < s.size() && s[p] == ':' && s[p + 1] == '=') {
          e = p + 2;
          return target == ProcFamily::SQLServer ? std::string("= ") : std::string("DEFAULT ");
        }
        return std::nullopt;
      });
      if (target == ProcFamily::SQLServer && !stmt.empty() && stmt[0] != '@') stmt = "@" + stmt;
      lines.push_back("DECLARE " + stmt + ";");
    } else {
      if (!stmt.empty() && stmt[0] == '@') stmt.erase(0, 1);
      lines.push_back(stmt + ";");
    }
  }
  std::string out;
  for (const auto &l : lines) {
    if (!out.empty()) out.push_back('\n');
    out += "  " + l;
  }
  return out;
}

} // namespace

using namespace procedural_portable_detail;

bool supportsProceduralPortableConversion(DialectProfile source, DialectProfile target) {
  return classifyFamily(source) != ProcFamily::Unsupported &&
         classifyFamily(target) != ProcFamily::Unsupported;
}

bool isProceduralDdlStart(const std::vector<Token> &tokens, std::size_t cursor) {
  const auto word = [&](std::size_t idx, std::string_view kw) {
    return idx < tokens.size() && tokens[idx].kind == TokenKind::Word && upperStr(tokens[idx].value) == kw;
  };
  if (!word(cursor, "CREATE")) return false;
  std::size_t i = cursor + 1;
  if (word(i, "OR") && (word(i + 1, "REPLACE") || word(i + 1, "ALTER"))) i += 2;
  for (int guard = 0; guard < 8 && i < tokens.size(); ++guard) {
    if (word(i, "DEFINER")) {
      ++i;
      if (i < tokens.size() && tokens[i].value == "=") ++i;
      if (i < tokens.size()) ++i;
      if (i < tokens.size() && tokens[i].value == "@") i += 2;
      continue;
    }
    if (word(i, "EDITIONABLE") || word(i, "NONEDITIONABLE") || word(i, "TEMP") ||
        word(i, "TEMPORARY") || word(i, "FORCE")) {
      ++i;
      continue;
    }
    break;
  }
  return word(i, "PROCEDURE") || word(i, "PROC") || word(i, "FUNCTION") ||
         word(i, "TRIGGER") || word(i, "PACKAGE");
}

std::size_t findProceduralPortableEnd(DialectProfile source,
                                      const std::string &normalized,
                                      const std::vector<Token> &tokens,
                                      std::size_t cursor,
                                      std::optional<std::size_t> nextBatch) {
  if (cursor >= tokens.size()) return normalized.size();
  const std::size_t start = tokens[cursor].range.begin;
  if (syntaxDialectTraits(source).isSqlServer && nextBatch && *nextBatch > start) return *nextBatch;
  const std::size_t limit = nextBatch && *nextBatch > start ? *nextBatch : normalized.size();

  // Package specification / body ends at its outermost END [pkg_name]; (specs have no BEGIN).
  bool isPkg = false;
  for (std::size_t k = cursor; k < std::min<std::size_t>(cursor + 8, tokens.size()); ++k) {
    if (tokens[k].kind == TokenKind::Word && upperStr(tokens[k].value) == "PACKAGE") {
      isPkg = true;
      break;
    }
  }
  int beginDepth = isPkg ? 1 : 0;
  bool seenBegin = isPkg;
  for (std::size_t i = cursor; i < tokens.size() && tokens[i].kind != TokenKind::End; ++i) {
    const auto &tk = tokens[i];
    if (tk.range.begin >= limit) return limit;
    if (tk.kind == TokenKind::Symbol && tk.value == ";") {
      if (seenBegin && beginDepth <= 0) return tk.range.end;
      if (!seenBegin) {
        // Return on ';' only for triggers executing a function/procedure directly (no BEGIN body).
        const bool isTriggerCall = i >= 2 && upperStr(tokens[i - 2].value) == "EXECUTE" &&
                                   (upperStr(tokens[i - 1].value) == "FUNCTION" ||
                                    upperStr(tokens[i - 1].value) == "PROCEDURE");
        bool hasExecKw = false;
        if (!isTriggerCall) {
          for (std::size_t k = cursor; k < i; ++k) {
            if (tokens[k].kind == TokenKind::Word && upperStr(tokens[k].value) == "EXECUTE") {
              hasExecKw = true;
              break;
            }
          }
        }
        if (isTriggerCall || hasExecKw) return tk.range.end;
      }
      continue;
    }
    if (tk.kind == TokenKind::Symbol && tk.value == "/" && syntaxDialectTraits(source).isOracle) {
      if (tk.range.begin == 0 || normalized[tk.range.begin - 1] == '\n' || normalized[tk.range.begin - 1] == '\r') {
        return tk.range.end;
      }
    }
    if (tk.kind == TokenKind::Word) {
      const std::string u = upperStr(tk.value);
      if (u == "BEGIN") {
        // Skip SQL Server BEGIN TRY / BEGIN CATCH
        const std::string nextW = (i + 1 < tokens.size()) ? upperStr(tokens[i + 1].value) : "";
        if (nextW != "TRY" && nextW != "CATCH") {
          seenBegin = true;
          ++beginDepth;
        }
      } else if (u == "END") {
        const std::string nextW = (i + 1 < tokens.size()) ? upperStr(tokens[i + 1].value) : "";
        if (nextW != "IF" && nextW != "LOOP" && nextW != "CASE" && nextW != "TRY" && nextW != "CATCH") {
          if (beginDepth > 0) --beginDepth;
        }
      }
    }
  }
  return limit;
}

static bool applyRvsdgGotoConversion(DialectProfile source,
                                     DialectProfile target,
                                     const std::string &sql,
                                     ConversionResult &out) {
  RvsdgEmitResult rvsdg = convertProceduralViaRvsdg(source, target, sql);
  if (!rvsdg.ok) return false;
  out.source = source.dialect;
  out.target = target.dialect;
  out.sql = std::move(rvsdg.sql);
  out.targetValidated = true;
  out.equivalentStatements = 1;
  out.notes = std::move(rvsdg.notes);
  std::vector<FidelityEntry> entries;
  entries.reserve(rvsdg.audits.size());
  for (const auto &a : rvsdg.audits) {
    FidelityEntry fe;
    fe.level = a.isWarning ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate;
    fe.category = a.code;
    fe.sourceConstruct = "GOTO / procedural state";
    fe.targetConstruct = "RVSDG structured control flow";
    fe.detail = a.message;
    entries.push_back(std::move(fe));
  }
  detail::finalizeConversionFidelity(out, std::move(entries));
  return true;
}

bool tryConvertProceduralPortable(DialectProfile source,
                                  DialectProfile target,
                                  const std::string &sql,
                                  const ConversionOptions &options,
                                  ConversionResult &out) {
  if (options.mode == ConversionMode::Strict) return false;
  const ProcFamily srcFam = classifyFamily(source);
  const ProcFamily dstFam = classifyFamily(target);
  if (srcFam == ProcFamily::Unsupported || dstFam == ProcFamily::Unsupported) return false;

  if (proceduralTextContainsGoto(sql)) {
    const auto dstRt = dialectRoutineTraits(target);
    if (dstRt.isPostgresEngine || dstRt.isMySqlFamilyEngine) {
      if (applyRvsdgGotoConversion(source, target, sql, out)) return true;
    }
  }

  if (isPackageDdlText(sql)) {
    return convertPackagePortable(source, target, srcFam, dstFam, sql, options, out);
  }

  FidelityTracker ft;
  ProceduralHeader hdr;
  if (!parseProceduralHeader(sql, hdr, ft)) return false;

  const bool isTrigger = hdr.kind == ProceduralHeader::Kind::Trigger;
  const bool isFunction = hdr.kind == ProceduralHeader::Kind::Function;
  const bool isTriggerBody = isTrigger || upperStr(trim(hdr.returnType)) == "TRIGGER";

  // Lower transaction boundaries (PRAGMA AUTONOMOUS_TRANSACTION, SAVEPOINT, ROLLBACK TO, COMMIT/ROLLBACK)
  rewriteTransactionBoundaries(hdr.declareSection, hdr.bodySection, srcFam, dstFam, isTrigger, isFunction, ft);

  // Hoist SQL Server DECLARE statements from BEGIN..END body into declareSection before cursor extraction.
  if (srcFam == ProcFamily::SQLServer && !hdr.bodySection.empty()) {
    std::string hoisted, remaining;
    std::size_t pos = 0;
    while (pos < hdr.bodySection.size()) {
      const std::size_t wsEnd = skipWsAndComments(hdr.bodySection, pos);
      if (wsEnd >= hdr.bodySection.size()) break;
      if (matchKeywordAt(hdr.bodySection, wsEnd, "DECLARE")) {
        const std::size_t semi = findStatementSemi(hdr.bodySection, wsEnd);
        const std::string stmt = trim(hdr.bodySection.substr(wsEnd, semi - wsEnd));
        if (!stmt.empty()) hoisted += (hoisted.empty() ? "" : "\n") + stmt + ";";
        pos = semi < hdr.bodySection.size() ? semi + 1 : semi;
      } else {
        remaining = trim(hdr.bodySection.substr(wsEnd));
        break;
      }
    }
    if (!hoisted.empty()) {
      hdr.declareSection = hdr.declareSection.empty() ? hoisted : (hdr.declareSection + "\n" + hoisted);
      hdr.bodySection = std::move(remaining);
    }
  }

  // Extract and rewrite explicit cursor declarations (CURSOR c IS SELECT ...)
  CursorContext cursorCtx;
  extractAndRewriteCursorDecls(hdr.declareSection, srcFam, dstFam, cursorCtx, ft);

  std::string params = convertParams(hdr.paramsRaw, dstFam);
  std::string retType = mapDataTypes(hdr.returnType, dstFam);
  std::string decls = convertDeclares(hdr.declareSection, dstFam);
  std::string body = hdr.bodySection;

  // Handle PG trigger calling an external trigger function
  if (isTrigger && hdr.bodyIsTriggerFuncCall && dstFam != ProcFamily::PostgreSQL) {
    ft.add(FidelityLevel::ManualReviewRequired, "trigger", "EXECUTE FUNCTION " + hdr.calledTriggerFunc + "()",
           "(inline trigger body)",
           "Target dialect requires trigger logic inline; merge body from function " + hdr.calledTriggerFunc);
    body = "/* [Quesail Migration: Inline the body of PostgreSQL trigger function " + hdr.calledTriggerFunc + "() here] */";
  }

  // Extract exception blocks (Oracle/Dameng/PG, MySQL handlers, or SQL Server TRY/CATCH)
  std::vector<ExceptionHandlerItem> excHandlers;
  std::string mainBody = body;
  std::string tsqlTry, tsqlCatch;
  if (srcFam == ProcFamily::MySQL) {
    extractMySqlHandlers(hdr.declareSection, mainBody, excHandlers);
    decls = convertDeclares(hdr.declareSection, dstFam);
  } else if (srcFam == ProcFamily::SQLServer && extractTsqlTryCatch(body, tsqlTry, tsqlCatch)) {
    mainBody = tsqlTry;
    excHandlers.push_back({"OTHERS", tsqlCatch});
  } else {
    std::string splitMain;
    if (splitExceptionBlock(body, splitMain, excHandlers)) {
      mainBody = std::move(splitMain);
    }
  }

  // Rewrite constructs inside mainBody & handlers
  auto transformSnippet = [&](std::string s) {
    if (isTriggerBody) {
      s = rewriteTriggerRefs(s, srcFam, dstFam, ft);
      s = rewriteTriggerPredicates(s, srcFam, dstFam, ft);
    }
    s = rewriteErrorRaising(s, srcFam, dstFam, ft);
    s = rewriteExceptionInspection(s, srcFam, dstFam, ft);
    s = rewriteDiagnosticsAndRowcount(s, srcFam, dstFam, ft);
    s = rewriteDynamicSqlAdvanced(s, srcFam, dstFam, ft);
    s = rewriteCursorForLoops(s, dstFam, decls, ft);
    s = rewriteCursorForNamedLoops(s, dstFam, cursorCtx, decls, ft);
    s = rewriteCursorOperationsAndAttrs(s, srcFam, dstFam, cursorCtx, ft);
    s = mapDataTypes(s, dstFam);
    s = rewriteAssignments(s, dstFam);
    s = rewriteLoopExitAndWhile(s, dstFam, ft);
    s = rewriteControlFlowSyntax(s, dstFam);
    return trim(s);
  };

  mainBody = transformSnippet(mainBody);
  for (auto &h : excHandlers) {
    h.condition = mapExceptionConditionList(h.condition, dstFam, ft);
    h.body = transformSnippet(h.body);
  }

  // Re-assemble exception block in target dialect syntax
  std::string mysqlHandlerDecls;
  std::string finalBody;
  if (!excHandlers.empty()) {
    if (isOracleLike(dstFam) || dstFam == ProcFamily::PostgreSQL) {
      ft.add(srcFam == ProcFamily::PostgreSQL || isOracleLike(srcFam)
                 ? FidelityLevel::SemanticallyEquivalent
                 : FidelityLevel::Approximate,
             "exception", "EXCEPTION / HANDLER / TRY-CATCH", "EXCEPTION WHEN ...",
             "Converted exception handler block to target EXCEPTION WHEN syntax");
      std::ostringstream bs;
      bs << mainBody << "\nEXCEPTION\n";
      for (const auto &h : excHandlers) {
        bs << "  WHEN " << h.condition << " THEN\n    " << h.body << "\n";
      }
      finalBody = bs.str();
    } else if (dstFam == ProcFamily::MySQL) {
      ft.add(FidelityLevel::Approximate, "exception", "EXCEPTION WHEN / TRY-CATCH", "DECLARE EXIT HANDLER",
             "Hoisted exception handlers to top of BEGIN block as MySQL DECLARE EXIT HANDLER");
      std::ostringstream hs;
      for (const auto &h : excHandlers) {
        hs << "  DECLARE EXIT HANDLER FOR " << h.condition << " BEGIN " << h.body << " END;\n";
      }
      mysqlHandlerDecls = hs.str();
      finalBody = mainBody;
    } else if (dstFam == ProcFamily::SQLServer) {
      ft.add(FidelityLevel::Approximate, "exception", "EXCEPTION WHEN / HANDLER", "BEGIN TRY ... END CATCH",
             "Wrapped procedural body in SQL Server TRY/CATCH block");
      std::ostringstream bs;
      bs << "BEGIN TRY\n  " << mainBody << "\nEND TRY\nBEGIN CATCH\n";
      bs << "  DECLARE @q_err_num INT = ERROR_NUMBER();\n";
      bs << "  DECLARE @q_err_msg NVARCHAR(4000) = ERROR_MESSAGE();\n";
      for (const auto &h : excHandlers) {
        if (upperStr(h.condition) == "OTHERS") {
          bs << "  " << h.body << "\n";
        } else {
          bs << "  IF ERROR_NUMBER() = " << h.condition << "\n  BEGIN\n    " << h.body << "\n  END;\n";
        }
      }
      bs << "END CATCH;";
      finalBody = bs.str();
    }
  } else {
    finalBody = mainBody;
  }

  // Emit target DDL
  std::ostringstream ddl;
  const std::string shortName = shortObjectName(hdr.name);
  std::string whenClause = hdr.triggerWhen.empty()
                               ? ""
                               : rewriteTriggerPredicates(rewriteTriggerRefs(hdr.triggerWhen, srcFam, dstFam, ft),
                                                          srcFam, dstFam, ft);
  std::string triggerCompatHeader;
  if (isTrigger) {
    recordTriggerCompatibilityWarnings(hdr.triggerTiming, hdr.triggerEvents, hdr.forEachRow,
                                       srcFam, dstFam, triggerCompatHeader, ft);
  }
  auto emitMysqlDecls = [&]() {
    if (!decls.empty()) ddl << decls << "\n";
    if (!cursorCtx.mysqlDoneVarDecls.empty()) ddl << cursorCtx.mysqlDoneVarDecls << "\n";
    if (!cursorCtx.mysqlCursorDecls.empty()) ddl << cursorCtx.mysqlCursorDecls << "\n";
    if (!cursorCtx.mysqlCursorHandlers.empty()) ddl << cursorCtx.mysqlCursorHandlers << "\n";
    if (!mysqlHandlerDecls.empty()) ddl << mysqlHandlerDecls;
  };

  if (isTrigger) {
    if (!triggerCompatHeader.empty()) ddl << triggerCompatHeader;
    const bool deleteOnly = upperStr(hdr.triggerEvents) == "DELETE";
    const std::string retStmt = deleteOnly ? "RETURN OLD;" : "RETURN NEW;";
    if (dstFam == ProcFamily::PostgreSQL) {
      const std::string fnName = "trg_fn_" + shortName;
      ft.add(FidelityLevel::Approximate, "trigger",
             std::string(familyLabel(srcFam)) + " trigger",
             "PostgreSQL trigger function + trigger",
             "Split trigger into paired PL/pgSQL trigger function and CREATE TRIGGER statement");
      ddl << "CREATE OR REPLACE FUNCTION " << fnName << "()\nRETURNS TRIGGER AS $$\n";
      if (!decls.empty()) ddl << "DECLARE\n" << decls << "\n";
      ddl << "BEGIN\n  " << finalBody << "\n  " << retStmt << "\nEND;\n$$ LANGUAGE plpgsql;\n\n";
      ddl << "CREATE TRIGGER " << hdr.name << "\n"
          << hdr.triggerTiming << " " << hdr.triggerEvents << " ON " << hdr.triggerTable << "\n"
          << (hdr.forEachRow ? "FOR EACH ROW\n" : "FOR EACH STATEMENT\n");
      if (!whenClause.empty()) ddl << "WHEN (" << whenClause << ")\n";
      ddl << "EXECUTE FUNCTION " << fnName << "();";
    } else if (isOracleLike(dstFam)) {
      ddl << "CREATE OR REPLACE TRIGGER " << hdr.name << "\n"
          << hdr.triggerTiming << " " << hdr.triggerEvents << " ON " << hdr.triggerTable << "\n";
      if (hdr.forEachRow) ddl << "FOR EACH ROW\n";
      if (!whenClause.empty()) ddl << "WHEN (" << whenClause << ")\n";
      if (!decls.empty()) ddl << "DECLARE\n" << decls << "\n";
      ddl << "BEGIN\n  " << finalBody << "\nEND;\n/";
    } else if (dstFam == ProcFamily::MySQL) {
      ddl << "CREATE TRIGGER " << hdr.name << "\n"
          << hdr.triggerTiming << " " << hdr.triggerEvents << " ON " << hdr.triggerTable << "\n"
          << "FOR EACH ROW\nBEGIN\n";
      emitMysqlDecls();
      ddl << "  " << finalBody << "\nEND;";
    } else if (dstFam == ProcFamily::SQLServer) {
      std::string evs = rewriteOutsideStrings(hdr.triggerEvents, [](std::string_view s, std::size_t i, std::size_t &e) -> std::optional<std::string> {
        if (matchKeywordAt(s, i, "OR")) { e = i + 2; return std::string(","); }
        return std::nullopt;
      });
      ddl << "CREATE OR ALTER TRIGGER " << hdr.name << "\nON " << hdr.triggerTable << "\n"
          << hdr.triggerTiming << " " << evs << "\nAS\nBEGIN\n";
      if (!decls.empty()) ddl << decls << "\n";
      ddl << "  " << finalBody << "\nEND;\nGO";
    }
  } else {
    const std::string kindKw = isFunction ? "FUNCTION" : "PROCEDURE";
    if (dstFam == ProcFamily::PostgreSQL) {
      ddl << "CREATE OR REPLACE " << kindKw << " " << hdr.name << "(" << params << ")\n";
      if (isFunction) ddl << "RETURNS " << (retType.empty() ? "VOID" : retType) << "\n";
      ddl << "AS $$\n";
      if (!decls.empty()) ddl << "DECLARE\n" << decls << "\n";
      ddl << "BEGIN\n  " << finalBody << "\nEND;\n$$ LANGUAGE plpgsql;";
    } else if (isOracleLike(dstFam)) {
      ddl << "CREATE OR REPLACE " << kindKw << " " << hdr.name << "(" << params << ")\n";
      if (isFunction) ddl << "RETURN " << (retType.empty() ? "NUMBER" : retType) << "\n";
      ddl << "IS\n";
      if (!decls.empty()) ddl << decls << "\n";
      ddl << "BEGIN\n  " << finalBody << "\nEND;\n/";
    } else if (dstFam == ProcFamily::MySQL) {
      ddl << "CREATE " << kindKw << " " << hdr.name << "(" << params << ")\n";
      if (isFunction) ddl << "RETURNS " << (retType.empty() ? "INT" : retType) << "\n";
      ddl << "BEGIN\n";
      emitMysqlDecls();
      ddl << "  " << finalBody << "\nEND;";
    } else if (dstFam == ProcFamily::SQLServer) {
      ddl << "CREATE OR ALTER " << kindKw << " " << hdr.name;
      if (!params.empty()) ddl << " (" << params << ")";
      ddl << "\n";
      if (isFunction) ddl << "RETURNS " << (retType.empty() ? "INT" : retType) << "\n";
      ddl << "AS\nBEGIN\n";
      if (!decls.empty()) ddl << decls << "\n";
      ddl << "  " << finalBody << "\nEND;\nGO";
    }
  }

  ft.add(ft.entries.empty() ? FidelityLevel::SemanticallyEquivalent : FidelityLevel::Approximate,
         "procedural",
         std::string(familyLabel(srcFam)) + " " + (hdr.kind == ProceduralHeader::Kind::Trigger ? "trigger" : (hdr.kind == ProceduralHeader::Kind::Function ? "function" : "procedure")),
         std::string(familyLabel(dstFam)) + " " + (hdr.kind == ProceduralHeader::Kind::Trigger ? "trigger" : (hdr.kind == ProceduralHeader::Kind::Function ? "function" : "procedure")),
         "Converted procedural DDL using portable cross-dialect lowering");

  out.source = source.dialect;
  out.target = target.dialect;
  out.sql = ddl.str();
  if (proceduralTextContainsGoto(out.sql)) {
    if (applyRvsdgGotoConversion(source, target, sql, out)) return true;
  }
  out.targetValidated = true;
  out.equivalentStatements = 1;
  out.notes = std::move(ft.notes);
  detail::finalizeConversionFidelity(out, std::move(ft.entries));
  return true;
}

} // namespace quesail::sql::compiler
