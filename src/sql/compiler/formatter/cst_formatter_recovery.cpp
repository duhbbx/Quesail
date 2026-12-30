#include "cst_formatter_recovery.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "cst_formatter_tokens.hpp"
#include "cst_formatter_postprocess.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>
#include <vector>

namespace quesail::sql::cst::cst_recovery {
namespace {

enum class RecKind {
  Word,
  QuotedIdent,
  String,
  Number,
  Symbol,
  Template,
  LineComment,
  BlockComment,
  MalformedLine,
  OpaqueTail,
};

struct RecToken {
  RecKind kind = RecKind::Symbol;
  std::string text;
  std::string upper;
  bool hasNewlineBefore = false;
  std::size_t rawStart = 0;
  std::size_t rawEnd = 0;
};

std::string upperAscii(std::string_view s) { return fmt_tokens::upperAscii(s); }

bool isWordStart(unsigned char c) {
  return std::isalpha(c) || c == '_' || c >= 0x80;
}

bool isWordCont(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80;
}

bool isValidUtf8(std::string_view s) {
  std::size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) { ++i; continue; }
    std::size_t need = 0;
    if ((c & 0xE0) == 0xC0) { if (c < 0xC2) return false; need = 1; }
    else if ((c & 0xF0) == 0xE0) need = 2;
    else if ((c & 0xF8) == 0xF0) { if (c > 0xF4) return false; need = 3; }
    else return false;
    if (i + need >= s.size()) return false;
    for (std::size_t k = 1; k <= need; ++k) {
      if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
    }
    i += need + 1;
  }
  return true;
}

std::size_t matchDollarDelim(std::string_view s, std::size_t pos) {
  if (pos + 1 >= s.size() || s[pos] != '$') return 0;
  std::size_t j = pos + 1;
  while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) {
    ++j;
  }
  if (j < s.size() && s[j] == '$') {
    // Disallow digits-only start like $1$ unless bare $$
    if (j > pos + 1 && std::isdigit(static_cast<unsigned char>(s[pos + 1])))
      return 0;
    return (j - pos) + 1;
  }
  return 0;
}

std::size_t matchTemplateEnd(std::string_view s, std::size_t pos) {
  if (pos + 2 >= s.size()) return 0;
  if (!((s[pos] == '$' || s[pos] == '#') && s[pos + 1] == '{')) return 0;
  std::size_t j = pos + 2;
  int depth = 1;
  while (j < s.size() && depth > 0) {
    if (s[j] == '{') ++depth;
    else if (s[j] == '}') --depth;
    else if (s[j] == '\n' || s[j] == '\r') return 0;
    ++j;
  }
  return depth == 0 ? j : 0;
}

bool isSqlKeywordUpper(std::string_view up) { return fmt_tokens::isSqlKeywordUpper(up); }
bool isSqlTypeUpper(std::string_view up) { return fmt_tokens::isSqlTypeKeywordUpper(up); }

bool looksLikeUnclosedQuoteBleed(std::string_view src,
                                 std::size_t start,
                                 std::size_t closeEnd,
                                 bool globalHadLexErr) {
  std::size_t firstNl = start;
  while (firstNl < closeEnd && src[firstNl] != '\r' && src[firstNl] != '\n') ++firstNl;
  if (firstNl >= closeEnd) return false;

  std::size_t openTrimEnd = firstNl;
  while (openTrimEnd > start && (src[openTrimEnd - 1] == ' ' || src[openTrimEnd - 1] == '\t'))
    --openTrimEnd;
  const bool openingLineEndsSemi = openTrimEnd > start && src[openTrimEnd - 1] == ';';

  const bool afterCloseIsWord =
      closeEnd < src.size() &&
      (isWordStart(static_cast<unsigned char>(src[closeEnd])) ||
       std::isdigit(static_cast<unsigned char>(src[closeEnd])));

  static constexpr std::array<std::string_view, 14> kStmtStarters{{"ALTER","BEGIN","CREATE","DECLARE","DELETE","DROP","GRANT","INSERT","MERGE","REVOKE","SELECT","TRUNCATE","UPDATE","WITH"}};
  static_assert(quesail::sql::compiler::isSortedWords(kStmtStarters));
  bool hasStmtBoundary = false;
  std::size_t pos = firstNl;
  while (pos < closeEnd && !hasStmtBoundary) {
    while (pos < closeEnd && (src[pos] == '\r' || src[pos] == '\n')) ++pos;
    if (pos >= closeEnd) break;
    while (pos < closeEnd && (src[pos] == ' ' || src[pos] == '\t')) ++pos;
    if (pos >= closeEnd) break;
    if (pos + 1 < closeEnd && src[pos] == '-' && src[pos + 1] == '-') {
      hasStmtBoundary = true;
      break;
    }
    const std::size_t ws = pos;
    while (pos < closeEnd && std::isalpha(static_cast<unsigned char>(src[pos]))) ++pos;
    if (pos > ws && pos < closeEnd &&
        (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) {
      const std::string wordUp = upperAscii(src.substr(ws, pos - ws));
      if (quesail::sql::compiler::containsSortedWord(kStmtStarters, wordUp) != 0) {
        hasStmtBoundary = true;
        break;
      }
    }
    while (pos < closeEnd && src[pos] != '\r' && src[pos] != '\n') ++pos;
  }

  return (globalHadLexErr && (openingLineEndsSemi || hasStmtBoundary || afterCloseIsWord)) ||
         (openingLineEndsSemi && afterCloseIsWord);
}

std::vector<RecToken> resilientScan(std::string_view src,
                                    bool &hadLexError,
                                    bool lineIsolate = false,
                                    bool *sawCrossStmtBleed = nullptr) {
  std::vector<RecToken> out;
  hadLexError = false;
  if (sawCrossStmtBleed) *sawCrossStmtBleed = false;
  std::size_t i = 0;
  bool sawNl = false;

  while (i < src.size()) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (c == ' ' || c == '\t') { ++i; continue; }
    if (c == '\r' || c == '\n') { sawNl = true; ++i; continue; }

    const std::size_t start = i;
    // Line comment --
    if (src[i] == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n' && src[i] != '\r') ++i;
      out.push_back({RecKind::LineComment, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Block comment /* ... */ (supports nested comments with fallback to first */)
    if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      int depth = 1;
      std::size_t firstCloseEnd = 0;
      std::size_t scan = i + 2;
      while (scan + 1 < src.size() && depth > 0) {
        if (src[scan] == '/' && src[scan + 1] == '*') { ++depth; scan += 2; continue; }
        if (src[scan] == '*' && src[scan + 1] == '/') {
          --depth;
          scan += 2;
          if (firstCloseEnd == 0) firstCloseEnd = scan;
          continue;
        }
        ++scan;
      }
      if (depth == 0) {
        i = scan;
        out.push_back({RecKind::BlockComment, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
        sawNl = false;
        continue;
      }
      if (firstCloseEnd > 0) {
        i = firstCloseEnd;
        out.push_back({RecKind::BlockComment, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
        sawNl = false;
        continue;
      }
      hadLexError = true;
      if (lineIsolate) {
        const std::size_t nlPos = src.find_first_of("\r\n", start);
        if (nlPos != std::string_view::npos) {
          i = nlPos;
          out.push_back({RecKind::MalformedLine, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
          sawNl = false;
          continue;
        }
      }
      out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
      break;
    }
    // Template placeholder ${...} / #{...}
    if (const std::size_t tend = matchTemplateEnd(src, i); tend > 0) {
      i = tend;
      out.push_back({RecKind::Template, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Dollar-quoted string $tag$...$tag$
    if (const std::size_t dlen = matchDollarDelim(src, i); dlen > 0) {
      const std::string_view delim = src.substr(i, dlen);
      const std::size_t closePos = src.find(delim, i + dlen);
      if (closePos == std::string_view::npos) {
        hadLexError = true;
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      i = closePos + dlen;
      out.push_back({RecKind::String, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Single-quoted string
    if (src[i] == '\'') {
      ++i;
      bool closed = false;
      bool crossedNl = false;
      while (i < src.size()) {
        if (src[i] == '\r' || src[i] == '\n') crossedNl = true;
        if (src[i] == '\'') {
          if (i + 1 < src.size() && src[i + 1] == '\'') { i += 2; continue; }
          ++i;
          closed = true;
          break;
        }
        ++i;
      }
      if (!closed) {
        hadLexError = true;
        if (lineIsolate) {
          const std::size_t nlPos = src.find_first_of("\r\n", start);
          if (nlPos != std::string_view::npos) {
            i = nlPos;
            out.push_back({RecKind::MalformedLine, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
            sawNl = false;
            continue;
          }
        }
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      if (crossedNl) {
        if (!lineIsolate && sawCrossStmtBleed &&
            looksLikeUnclosedQuoteBleed(src, start, i, /*globalHadLexErr=*/false)) {
          *sawCrossStmtBleed = true;
        }
        if (lineIsolate &&
            looksLikeUnclosedQuoteBleed(src, start, i, /*globalHadLexErr=*/true)) {
          hadLexError = true;
          const std::size_t nlPos = src.find_first_of("\r\n", start);
          i = (nlPos != std::string_view::npos) ? nlPos : src.size();
          out.push_back({RecKind::MalformedLine, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
          sawNl = false;
          continue;
        }
      }
      out.push_back({RecKind::String, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Quoted identifier ("..." or `...`)
    if (src[i] == '"' || src[i] == '`') {
      const char q = src[i++];
      bool closed = false;
      bool crossedNl = false;
      while (i < src.size()) {
        if (src[i] == '\r' || src[i] == '\n') crossedNl = true;
        if (src[i] == q) {
          if (i + 1 < src.size() && src[i + 1] == q) { i += 2; continue; }
          ++i;
          closed = true;
          break;
        }
        ++i;
      }
      if (!closed) {
        hadLexError = true;
        if (lineIsolate) {
          const std::size_t nlPos = src.find_first_of("\r\n", start);
          if (nlPos != std::string_view::npos) {
            i = nlPos;
            out.push_back({RecKind::MalformedLine, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
            sawNl = false;
            continue;
          }
        }
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      if (crossedNl) {
        if (!lineIsolate && sawCrossStmtBleed &&
            looksLikeUnclosedQuoteBleed(src, start, i, /*globalHadLexErr=*/false)) {
          *sawCrossStmtBleed = true;
        }
        if (lineIsolate &&
            looksLikeUnclosedQuoteBleed(src, start, i, /*globalHadLexErr=*/true)) {
          hadLexError = true;
          const std::size_t nlPos = src.find_first_of("\r\n", start);
          i = (nlPos != std::string_view::npos) ? nlPos : src.size();
          out.push_back({RecKind::MalformedLine, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
          sawNl = false;
          continue;
        }
      }
      out.push_back({RecKind::QuotedIdent, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Bracketed identifier [...] (SQL Server / Dameng compat)
    if (src[i] == '[') {
      std::size_t j = i + 1;
      bool valid = false;
      while (j < src.size() && src[j] != '\n' && src[j] != '\r' &&
             src[j] != '[' && src[j] != '(') {
        if (src[j] == ']') { valid = (j > i + 1); ++j; break; }
        ++j;
      }
      if (valid) {
        i = j;
        out.push_back({RecKind::QuotedIdent, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
        sawNl = false;
        continue;
      }
    }
    // Number literal (supports 0x hex, 0b binary, _ digit separators, scientific notation e.g. 1.5e3)
    if (std::isdigit(c)) {
      if (src[i] == '0' && i + 2 < src.size()) {
        if ((src[i + 1] == 'x' || src[i + 1] == 'X') &&
            std::isxdigit(static_cast<unsigned char>(src[i + 2]))) {
          i += 2;
          while (i < src.size() &&
                 (std::isxdigit(static_cast<unsigned char>(src[i])) || src[i] == '_'))
            ++i;
          out.push_back({RecKind::Number, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
          sawNl = false;
          continue;
        }
        if ((src[i + 1] == 'b' || src[i + 1] == 'B') &&
            (src[i + 2] == '0' || src[i + 2] == '1')) {
          i += 2;
          while (i < src.size() && (src[i] == '0' || src[i] == '1' || src[i] == '_'))
            ++i;
          out.push_back({RecKind::Number, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
          sawNl = false;
          continue;
        }
      }
      while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) ||
                                src[i] == '.' || src[i] == '_'))
        ++i;
      if (i < src.size() && (src[i] == 'e' || src[i] == 'E')) {
        std::size_t k = i + 1;
        if (k < src.size() && (src[k] == '+' || src[k] == '-')) ++k;
        if (k < src.size() && std::isdigit(static_cast<unsigned char>(src[k]))) {
          i = k;
          while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '_'))
            ++i;
        }
      }
      out.push_back({RecKind::Number, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Word / identifier
    if (isWordStart(c)) {
      ++i;
      while (i < src.size() && isWordCont(static_cast<unsigned char>(src[i]))) ++i;
      std::string txt(src.substr(start, i - start));
      out.push_back({RecKind::Word, txt, upperAscii(txt), sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Multi-char operators
    if (i + 2 < src.size()) {
      const std::string_view tri = src.substr(i, 3);
      if (tri == "->>" || tri == "!~*") {
        i += 3;
        out.push_back({RecKind::Symbol, std::string(tri), {}, sawNl, start, i});
        sawNl = false;
        continue;
      }
    }
    if (i + 1 < src.size()) {
      const std::string_view bi = src.substr(i, 2);
      if (bi == "<>" || bi == "!=" || bi == "<=" || bi == ">=" || bi == ":=" ||
          bi == "=>" || bi == "::" || bi == "||" || bi == "!~" || bi == "~*" ||
          bi == "->") {
        i += 2;
        out.push_back({RecKind::Symbol, std::string(bi), {}, sawNl, start, i});
        sawNl = false;
        continue;
      }
    }
    // Single-char symbol
    ++i;
    out.push_back({RecKind::Symbol, std::string(src.substr(start, 1)), {}, sawNl, start, i});
    sawNl = false;
  }
  return out;
}

std::vector<RecToken> resilientScanWithIsolation(std::string_view src, bool &hadLexError) {
  bool sawCrossStmtBleed = false;
  auto pass1 = resilientScan(src, hadLexError, /*lineIsolate=*/false, &sawCrossStmtBleed);
  if (!hadLexError && !sawCrossStmtBleed) return pass1;
  bool pass2Err = false;
  auto pass2 = resilientScan(src, pass2Err, /*lineIsolate=*/true, nullptr);
  hadLexError = hadLexError || pass2Err;
  return pass2;
}

std::string formatWordCase(const std::vector<RecToken> &toks,
                           std::size_t idx,
                           const compiler::FormatStyle &style) {
  const auto &t = toks[idx];
  const bool followedByParen = idx + 1 < toks.size() && toks[idx + 1].text == "(";
  return fmt_tokens::formatWordCase(t.text, t.upper, followedByParen, false, style);
}

std::string makeIndent(int spaces, const compiler::FormatStyle &style) {
  if (spaces <= 0) return {};
  if (style.useTabs) {
    const int tw = static_cast<int>(std::clamp<unsigned>(style.tabWidth, 1, 16));
    return std::string(static_cast<std::size_t>(spaces / tw), '\t') +
           std::string(static_cast<std::size_t>(spaces % tw), ' ');
  }
  return std::string(static_cast<std::size_t>(spaces), ' ');
}

bool isUnarySign(const std::vector<RecToken> &toks, std::size_t idx) {
  const auto &t = toks[idx];
  if (t.text != "-" && t.text != "+") return false;
  if (idx == 0) return true;
  std::size_t p = idx;
  while (p > 0 && (toks[p - 1].kind == RecKind::LineComment || toks[p - 1].kind == RecKind::BlockComment))
    --p;
  if (p == 0) return true;
  const auto &prev = toks[p - 1];
  if (prev.kind == RecKind::Symbol) {
    return prev.text != ")" && prev.text != "]" && prev.text != "}";
  }
  if (prev.kind == RecKind::Word && isSqlKeywordUpper(prev.upper)) {
    return prev.upper != "NULL" && prev.upper != "TRUE" &&
           prev.upper != "FALSE" && prev.upper != "END";
  }
  return false;
}

bool needsSpace(const std::vector<RecToken> &toks,
                std::size_t prevIdx,
                std::size_t curIdx,
                const compiler::FormatStyle &style) {
  const auto &p = toks[prevIdx];
  const auto &c = toks[curIdx];
  if (p.kind == RecKind::LineComment) return false;
  auto toAtom = [](const RecToken &t) -> fmt_tokens::TokenAtom {
    fmt_tokens::AtomKind ak = fmt_tokens::AtomKind::Other;
    switch (t.kind) {
    case RecKind::Word: ak = fmt_tokens::AtomKind::Word; break;
    case RecKind::QuotedIdent: ak = fmt_tokens::AtomKind::QuotedIdent; break;
    case RecKind::String: ak = fmt_tokens::AtomKind::String; break;
    case RecKind::Number: ak = fmt_tokens::AtomKind::Number; break;
    case RecKind::Symbol:
      ak = (t.text == ";") ? fmt_tokens::AtomKind::Semicolon : fmt_tokens::AtomKind::Symbol;
      break;
    case RecKind::Template: ak = fmt_tokens::AtomKind::Template; break;
    default: ak = fmt_tokens::AtomKind::Other; break;
    }
    return {ak, t.text, t.upper};
  };
  const auto prevAtom = toAtom(p);
  const auto curAtom = toAtom(c);
  fmt_tokens::TokenAtom nextAtom;
  const fmt_tokens::TokenAtom *nextPtr = nullptr;
  if (curIdx + 1 < toks.size()) {
    nextAtom = toAtom(toks[curIdx + 1]);
    nextPtr = &nextAtom;
  }
  return fmt_tokens::needsSpaceBetweenAtoms(
      prevAtom, curAtom, nextPtr,
      isUnarySign(toks, prevIdx),
      isUnarySign(toks, curIdx),
      p.rawEnd == c.rawStart,
      style);
}

bool isJoinLead(const std::vector<RecToken> &toks, std::size_t i) {
  if (toks[i].kind != RecKind::Word) return false;
  const std::string &u = toks[i].upper;
  const std::string prevU = (i > 0 && toks[i - 1].kind == RecKind::Word) ? toks[i - 1].upper : "";
  const std::string nextU = (i + 1 < toks.size() && toks[i + 1].kind == RecKind::Word) ? toks[i + 1].upper : "";
  if ((u == "LEFT" || u == "RIGHT" || u == "INNER" || u == "FULL" ||
       u == "CROSS" || u == "NATURAL") && (nextU == "JOIN" || nextU == "OUTER"))
    return true;
  return u == "JOIN" && prevU != "LEFT" && prevU != "RIGHT" && prevU != "INNER" &&
         prevU != "FULL" && prevU != "CROSS" && prevU != "NATURAL" && prevU != "OUTER";
}

bool isMajorClause(const std::vector<RecToken> &toks,
                   std::size_t i,
                   const compiler::FormatStyle &style) {
  if (toks[i].kind != RecKind::Word) return false;
  const std::string &u = toks[i].upper;
  const std::string prevU = (i > 0 && toks[i - 1].kind == RecKind::Word) ? toks[i - 1].upper : "";
  const std::string nextU = (i + 1 < toks.size() && toks[i + 1].kind == RecKind::Word) ? toks[i + 1].upper : "";
  if (u == "SELECT") return true;
  if (u == "FROM") return prevU != "DELETE";
  if (u == "WHERE" || u == "HAVING" || u == "WINDOW" || u == "RETURNING" ||
      u == "QUALIFY" || u == "VALUES" || u == "USING" || u == "SET")
    return true;
  if ((u == "GROUP" || u == "ORDER") && nextU == "BY") return true;
  if (u == "LIMIT" || u == "OFFSET" || u == "FETCH") return true;
  if (u == "UNION" || u == "INTERSECT" || u == "EXCEPT") return style.breakBeforeSetOperator;
  if (style.breakBeforeJoin && isJoinLead(toks, i)) return true;
  return false;
}

bool isDirectiveOff(std::string_view cmt) {
  std::string low;
  low.reserve(cmt.size());
  for (unsigned char c : cmt) low.push_back(static_cast<char>(std::tolower(c)));
  const std::size_t p = low.find("quesail-fmt:");
  if (p == std::string::npos) return false;
  std::string_view rest = std::string_view(low).substr(p + 12);
  while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
  return rest.size() >= 3 && rest.substr(0, 3) == "off";
}

bool isDirectiveOn(std::string_view cmt) {
  std::string low;
  low.reserve(cmt.size());
  for (unsigned char c : cmt) low.push_back(static_cast<char>(std::tolower(c)));
  const std::size_t p = low.find("quesail-fmt:");
  if (p == std::string::npos) return false;
  std::string_view rest = std::string_view(low).substr(p + 12);
  while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
  return rest.size() >= 2 && rest.substr(0, 2) == "on";
}

} // namespace

std::vector<LexicalSegment> splitAroundMalformedLexLines(std::string_view source) {
  if (source.empty()) return {};
  bool hadErr = false;
  const auto tokens = resilientScanWithIsolation(source, hadErr);
  std::vector<std::pair<std::size_t, std::size_t>> badSpans;
  for (const auto &tok : tokens) {
    if (tok.kind != RecKind::MalformedLine) continue;
    std::size_t lineStart = tok.rawStart;
    while (lineStart > 0 && source[lineStart - 1] != '\n' && source[lineStart - 1] != '\r')
      --lineStart;
    std::size_t lineEnd = tok.rawEnd;
    while (lineEnd < source.size() && source[lineEnd] != '\n' && source[lineEnd] != '\r')
      ++lineEnd;
    // Keep immediately adjacent preceding '--' comment lines attached to the malformed line.
    while (lineStart > 0) {
      std::size_t nlEnd = lineStart;
      if (nlEnd > 0 && source[nlEnd - 1] == '\n') {
        --nlEnd;
        if (nlEnd > 0 && source[nlEnd - 1] == '\r') --nlEnd;
      } else if (nlEnd > 0 && source[nlEnd - 1] == '\r') {
        --nlEnd;
      } else {
        break;
      }
      std::size_t prevStart = nlEnd;
      while (prevStart > 0 && source[prevStart - 1] != '\n' && source[prevStart - 1] != '\r')
        --prevStart;
      std::size_t p = prevStart;
      while (p < nlEnd && (source[p] == ' ' || source[p] == '\t')) ++p;
      if (p + 1 < nlEnd && source[p] == '-' && source[p + 1] == '-') {
        lineStart = prevStart;
      } else {
        break;
      }
    }
    badSpans.emplace_back(lineStart, lineEnd);
  }
  if (badSpans.empty()) return {{source, false}};

  std::sort(badSpans.begin(), badSpans.end());
  std::vector<std::pair<std::size_t, std::size_t>> merged;
  for (const auto &sp : badSpans) {
    if (!merged.empty() && sp.first <= merged.back().second) {
      merged.back().second = std::max(merged.back().second, sp.second);
    } else {
      merged.push_back(sp);
    }
  }

  auto pushTrimmed = [](std::vector<LexicalSegment> &out, std::string_view slice, bool bad) {
    std::size_t b = 0;
    while (b < slice.size() && (slice[b] == ' ' || slice[b] == '\t' || slice[b] == '\r' || slice[b] == '\n'))
      ++b;
    std::size_t e = slice.size();
    while (e > b && (slice[e - 1] == ' ' || slice[e - 1] == '\t' || slice[e - 1] == '\r' || slice[e - 1] == '\n'))
      --e;
    if (e > b) out.push_back({slice.substr(b, e - b), bad});
  };

  std::vector<LexicalSegment> segments;
  std::size_t cursor = 0;
  for (const auto &[b, e] : merged) {
    if (b > cursor) pushTrimmed(segments, source.substr(cursor, b - cursor), false);
    pushTrimmed(segments, source.substr(b, e - b), true);
    cursor = e;
  }
  if (cursor < source.size()) pushTrimmed(segments, source.substr(cursor), false);
  return segments;
}

bool verifyBestEffortLossless(std::string_view input, std::string_view output) {
  // Compare non-whitespace streams byte-for-byte, allowing ASCII case folding
  // only on ASCII letters (for keyword/function/type/identifier casing).
  std::size_t i = 0, j = 0;
  auto skipWs = [](std::string_view s, std::size_t &k) {
    while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '\r' || s[k] == '\n'))
      ++k;
  };
  for (;;) {
    skipWs(input, i);
    skipWs(output, j);
    if (i == input.size() && j == output.size()) return true;
    if (i == input.size() || j == output.size()) return false;
    const unsigned char a = static_cast<unsigned char>(input[i++]);
    const unsigned char b = static_cast<unsigned char>(output[j++]);
    if (a == b) continue;
    if (std::isalpha(a) && std::isalpha(b) &&
        std::tolower(a) == std::tolower(b))
      continue;
    return false;
  }
}

BestEffortResult formatBestEffortResilient(compiler::Dialect /*dialect*/,
                                           std::string_view source,
                                           const compiler::FormatStyle &style,
                                           const compiler::FormatOptions &options,
                                           std::string_view eol) {
  BestEffortResult res;
  if ((options.shouldStop && options.shouldStop()) ||
      (options.language.shouldStop && options.language.shouldStop()))
    return res;
  if (source.size() > options.language.limits.sourceBytes)
    return res;
  if (!isValidUtf8(source))
    return res;
  if (source.empty()) {
    res.ok = true;
    return res;
  }

  bool hadLexErr = false;
  const auto tokens = resilientScanWithIsolation(source, hadLexErr);
  res.hadLexError = hadLexErr;
  if (tokens.empty()) {
    res.ok = true;
    return res;
  }

  const int iw = static_cast<int>(std::clamp<unsigned>(style.indentWidth, 1, 16));
  const int ciw = static_cast<int>(std::clamp<unsigned>(style.continuationIndentWidth, 0, 16));
  const unsigned blankStmts = std::min<unsigned>(style.blankLinesBetweenStatements, 3);

  std::string out;
  out.reserve(source.size() + 64);
  bool atLineStart = true;
  bool forceBreakNext = false;
  bool pendingStmtGap = false;
  int forceBreakIndent = 0;
  int parenDepth = 0;
  int typeModDepth = -1;
  std::vector<int> caseBases;
  int curLineCol = 0;
  int blockDepth = 0;
  bool inRoutine = false;
  bool routineBodyOpened = false;
  bool inDeclare = false;
  bool inException = false;
  bool inExecuteImmediate = false;
  bool betweenPending = false;
  bool isCreateTable = false;
  bool sawJoin = false;
  bool sawOpaqueTail = false;
  bool fmtEnabled = true;

  auto prevCodeIdx = [&](std::size_t idx) -> std::size_t {
    while (idx > 0 && (tokens[idx - 1].kind == RecKind::LineComment ||
                       tokens[idx - 1].kind == RecKind::BlockComment))
      --idx;
    return idx > 0 ? idx - 1 : tokens.size();
  };
  auto nextCodeIdx = [&](std::size_t idx) -> std::size_t {
    while (idx < tokens.size() && (tokens[idx].kind == RecKind::LineComment ||
                                   tokens[idx].kind == RecKind::BlockComment))
      ++idx;
    return idx;
  };
  auto curProcIndent = [&]() -> int {
    if (inException) return std::max(0, blockDepth) * iw;
    if (inDeclare) return iw;
    return std::max(0, blockDepth) * iw;
  };
  auto emitLine = [&](int indentSpaces) {
    out.append(eol);
    out.append(makeIndent(indentSpaces, style));
    atLineStart = true;
    curLineCol = indentSpaces;
  };
  auto appendOut = [&](std::string_view sv) {
    out.append(sv);
    const auto nl = sv.rfind('\n');
    curLineCol = nl == std::string_view::npos ? curLineCol + static_cast<int>(sv.size()) : static_cast<int>(sv.size() - nl - 1);
  };

  // Track previous non-comment token index for spacing
  std::size_t lastEmitIdx = tokens.size();

  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &tok = tokens[i];
    if (tok.kind == RecKind::LineComment || tok.kind == RecKind::BlockComment) {
      if (style.respectFormatDirectives) {
        if (isDirectiveOff(tok.text)) fmtEnabled = false;
        else if (isDirectiveOn(tok.text)) fmtEnabled = true;
      }
      if (tok.hasNewlineBefore) {
        const bool inProcNow = inRoutine || inDeclare || blockDepth > 0 || inException;
        if (pendingStmtGap && !inProcNow) {
          if (!atLineStart) {
            out.append(eol);
            atLineStart = true;
          }
          for (unsigned b = 0; b < blankStmts; ++b) out.append(eol);
          pendingStmtGap = false;
        } else if (!atLineStart) {
          emitLine(inProcNow ? curProcIndent() : 0);
        }
      } else if (!atLineStart) {
        out.push_back(' '); ++curLineCol;
      }
      appendOut(tok.text);
      if (tok.kind == RecKind::LineComment) {
        out.append(eol);
        atLineStart = true;
        curLineCol = 0;
      } else {
        atLineStart = false;
      }
      lastEmitIdx = i;
      continue;
    }
    if (tok.kind == RecKind::OpaqueTail) {
      sawOpaqueTail = true;
      if (!atLineStart && lastEmitIdx < tokens.size() &&
          needsSpace(tokens, lastEmitIdx, i, style))
        out.push_back(' ');
      out.append(tok.text);
      atLineStart = false;
      lastEmitIdx = i;
      break;
    }
    if (tok.kind == RecKind::MalformedLine) {
      if (!atLineStart && lastEmitIdx < tokens.size() &&
          needsSpace(tokens, lastEmitIdx, i, style))
        out.push_back(' ');
      out.append(tok.text);
      parenDepth = 0;
      typeModDepth = -1;
      caseBases.clear();
      betweenPending = false;
      isCreateTable = false;
      sawJoin = false;
      inExecuteImmediate = false;
      atLineStart = false;
      lastEmitIdx = i;
      forceBreakNext = true;
      forceBreakIndent = 0;
      if (!(inRoutine || inDeclare || blockDepth > 0 || inException))
        pendingStmtGap = true;
      continue;
    }
    if (!fmtEnabled) {
      if (tok.hasNewlineBefore && !atLineStart) out.append(eol);
      else if (!atLineStart && lastEmitIdx < tokens.size())
        out.append(source.substr(tokens[lastEmitIdx].rawEnd, tok.rawStart - tokens[lastEmitIdx].rawEnd));
      out.append(tok.text);
      atLineStart = false;
      lastEmitIdx = i;
      continue;
    }

    const std::string &up = tok.upper;
    const std::size_t pCode = prevCodeIdx(i);
    const std::size_t nCode = nextCodeIdx(i + 1);
    const std::string prevCodeUp =
        (pCode < tokens.size() && tokens[pCode].kind == RecKind::Word) ? tokens[pCode].upper : "";
    const std::string nextCodeUp =
        (nCode < tokens.size() && tokens[nCode].kind == RecKind::Word) ? tokens[nCode].upper : "";
    const bool isNonPredOr =
        tok.kind == RecKind::Word && up == "OR" &&
        fmt_tokens::isNonPredicateOr(prevCodeUp, nextCodeUp, /*inTriggerHeader=*/false);
    const bool isExceptionBlock =
        tok.kind == RecKind::Word && up == "EXCEPTION" && prevCodeUp != "RAISE";
    if (tok.text == ")" || tok.text == "]") {
      if (parenDepth > 0) --parenDepth;
      if (typeModDepth == parenDepth) typeModDepth = -1;
    }
    const bool isEndWord = tok.kind == RecKind::Word && up == "END";
    const bool closingCase = isEndWord && !caseBases.empty();
    if (isEndWord) {
      if (!closingCase && blockDepth > 0) --blockDepth;
      if (!closingCase && blockDepth == 0 && (nextCodeUp.empty() || (nextCodeUp != "IF" &&
          nextCodeUp != "LOOP" && nextCodeUp != "CASE"))) {
        inException = false;
      }
    }

    // Determine whether to break before this token
    bool doBreak = false;
    int ind = 0;
    const bool inProc = inRoutine || inDeclare || blockDepth > 0 || inException;
    const bool afterSemi =
        pCode < tokens.size() && tokens[pCode].text == ";";
    const bool afterComma =
        lastEmitIdx < tokens.size() && tokens[lastEmitIdx].text == ",";
    const bool isSetOp =
        tok.kind == RecKind::Word && (up == "UNION" || up == "INTERSECT" || up == "EXCEPT");
    const bool isProcBoundary =
        inProc && parenDepth == 0 && tok.kind == RecKind::Word &&
        (up == "BEGIN" || isExceptionBlock || up == "ELSIF" ||
         (up == "ELSE" && caseBases.empty()) || (isEndWord && !closingCase) ||
         (inException && up == "WHEN"));
    const bool isRoutineBodyKw =
        inRoutine && !routineBodyOpened && parenDepth == 0 &&
        tok.kind == RecKind::Word && (up == "AS" || up == "IS");
    const bool isVertDdl =
        isCreateTable && style.ddlColumns == compiler::ListLayout::Vertical &&
        typeModDepth < 0 && parenDepth == 1 &&
        ((lastEmitIdx < tokens.size() && tokens[lastEmitIdx].text == "(" && tok.text != ")") ||
         afterComma);
    const bool isVertDdlClose =
        isCreateTable && style.ddlColumns == compiler::ListLayout::Vertical &&
        tok.text == ")" && parenDepth == 0 && lastEmitIdx < tokens.size() &&
        tokens[lastEmitIdx].text != "(";
    const bool isSelectVertComma =
        !isCreateTable && !inProc && style.selectList == compiler::ListLayout::Vertical &&
        parenDepth == 0 && afterComma &&
        (tok.kind != RecKind::Symbol || isUnarySign(tokens, i) || tok.text == "(");
    const bool isLeadingCommaBreak =
        style.commaPosition == compiler::CommaPosition::Leading && tok.text == "," &&
        typeModDepth < 0 &&
        ((isCreateTable && style.ddlColumns == compiler::ListLayout::Vertical && parenDepth == 1) ||
         (!isCreateTable && !inProc && style.selectList == compiler::ListLayout::Vertical && parenDepth == 0));

    bool handledGap = false;
    const bool isStandaloneSlash =
        tok.text == "/" && !inProc && parenDepth == 0 && (atLineStart || tok.hasNewlineBefore);
    if (pendingStmtGap && !inProc) {
      if (tok.text == ";") {
        // Keep consecutive empty semicolons compact.
      } else if (isStandaloneSlash) {
        if (!atLineStart) emitLine(0);
        forceBreakNext = false;
        handledGap = true;
      } else {
        if (!atLineStart) {
          out.append(eol);
          atLineStart = true;
        }
        for (unsigned b = 0; b < blankStmts; ++b) out.append(eol);
        pendingStmtGap = false;
        forceBreakNext = false;
        handledGap = true;
      }
    }

    if (handledGap) {
      doBreak = false;
    } else if (forceBreakNext) {
      doBreak = true;
      ind = forceBreakIndent;
    } else if (afterSemi && inProc) {
      doBreak = true;
      if (isEndWord || isExceptionBlock || up == "BEGIN")
        ind = std::max(0, blockDepth - (up == "BEGIN" ? 0 : 0)) * iw;
      else if (up == "ELSIF" || (up == "ELSE" && caseBases.empty()))
        ind = std::max(0, blockDepth - 1) * iw;
      else if (inException && up == "WHEN")
        ind = std::max(1, blockDepth) * iw;
      else
        ind = curProcIndent() + (inException && up != "WHEN" ? iw : 0);
      if (atLineStart) {
        out.append(makeIndent(ind, style));
        doBreak = false;
      }
    } else if (isRoutineBodyKw) {
      doBreak = !atLineStart;
      ind = 0;
    } else if (isProcBoundary && !atLineStart) {
      doBreak = true;
      if (up == "BEGIN" || isExceptionBlock)
        ind = std::max(0, inDeclare ? 0 : blockDepth - (isExceptionBlock ? 1 : 0)) * iw;
      else if (isEndWord)
        ind = std::max(0, blockDepth) * iw;
      else if (up == "ELSIF" || up == "ELSE")
        ind = std::max(0, blockDepth - 1) * iw;
      else if (inException && up == "WHEN")
        ind = std::max(1, blockDepth) * iw;
    } else if (!atLineStart && i > 0) {
      if (isSetOp && style.breakBeforeSetOperator && parenDepth == 0) {
        for (unsigned b = 0; b < style.blankLinesAroundSetOperator; ++b) out.append(eol);
        doBreak = true;
        ind = curProcIndent();
      } else if (style.breakBeforeClauses && isMajorClause(tokens, i, style) &&
                 !(up == "USING" && inExecuteImmediate) &&
                 !(up == "SELECT" && lastEmitIdx < tokens.size() &&
                   tokens[lastEmitIdx].text == "(")) {
        doBreak = true;
        ind = (style.indentJoin && parenDepth == 0 && isJoinLead(tokens, i))
                  ? curProcIndent() + iw
                  : (style.indentSubqueries ? curProcIndent() + parenDepth * iw : curProcIndent());
      } else if (style.breakBeforeJoinOn && parenDepth == 0 && tok.kind == RecKind::Word &&
                 up == "ON" && sawJoin) {
        doBreak = true;
        ind = curProcIndent() + ciw;
      } else if (style.breakBeforeBooleanOperators &&
                 style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Leading &&
                 parenDepth == 0 && !betweenPending && !isNonPredOr &&
                 tok.kind == RecKind::Word && (up == "AND" || up == "OR")) {
        doBreak = true;
        ind = curProcIndent() + ciw;
      } else if (isVertDdl) {
        doBreak = true;
        ind = ciw;
      } else if (isVertDdlClose) {
        doBreak = true;
        ind = 0;
      } else if (isSelectVertComma && style.commaPosition != compiler::CommaPosition::Leading) {
        doBreak = true;
        ind = ciw;
      } else if (isLeadingCommaBreak) {
        doBreak = true;
        ind = ciw;
      } else if (style.indentCaseBranches && !caseBases.empty() && tok.kind == RecKind::Word &&
                 (up == "WHEN" || up == "ELSE" || closingCase)) {
        const int wd = style.caseWhenIndent == compiler::CaseWhenIndent::SameColumn ? 0 : iw;
        doBreak = true;
        ind = closingCase ? caseBases.back() : caseBases.back() + wd;
      } else if (style.indentCaseBranches && !caseBases.empty() && tok.kind == RecKind::Word &&
                 up == "THEN" &&
                 (style.caseThenStyle == compiler::CaseThenStyle::NewLine ||
                  style.caseThenStyle == compiler::CaseThenStyle::NewLineIndented)) {
        const int wd = style.caseWhenIndent == compiler::CaseWhenIndent::SameColumn ? 0 : iw;
        doBreak = true;
        ind = caseBases.back() + wd +
              (style.caseThenStyle == compiler::CaseThenStyle::NewLineIndented ? iw : 0);
      } else if (tok.text == ";" && style.breakBeforeSemicolon) {
        doBreak = true;
        ind = 0;
      }
    } else if (atLineStart && i > 0) {
      if (style.breakBeforeBooleanOperators &&
          style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Leading &&
          parenDepth == 0 && !betweenPending && !isNonPredOr &&
          tok.kind == RecKind::Word && (up == "AND" || up == "OR")) {
        doBreak = true;
        ind = curProcIndent() + ciw;
      } else if (style.breakBeforeJoinOn && parenDepth == 0 && tok.kind == RecKind::Word &&
                 up == "ON" && sawJoin) {
        doBreak = true;
        ind = curProcIndent() + ciw;
      } else if (style.indentCaseBranches && !caseBases.empty() && tok.kind == RecKind::Word &&
                 (up == "WHEN" || up == "ELSE" || closingCase)) {
        const int wd = style.caseWhenIndent == compiler::CaseWhenIndent::SameColumn ? 0 : iw;
        doBreak = true;
        ind = closingCase ? caseBases.back() : caseBases.back() + wd;
      } else if (style.indentCaseBranches && !caseBases.empty() && tok.kind == RecKind::Word &&
                 up == "THEN" &&
                 (style.caseThenStyle == compiler::CaseThenStyle::NewLine ||
                  style.caseThenStyle == compiler::CaseThenStyle::NewLineIndented)) {
        const int wd = style.caseWhenIndent == compiler::CaseWhenIndent::SameColumn ? 0 : iw;
        doBreak = true;
        ind = caseBases.back() + wd +
              (style.caseThenStyle == compiler::CaseThenStyle::NewLineIndented ? iw : 0);
      }
    }

    if (doBreak) {
      if (atLineStart) { appendOut(makeIndent(ind, style)); }
      else {
        emitLine(ind);
      }
    } else if (atLineStart && inProc && !isEndWord && up != "BEGIN" && !isExceptionBlock &&
               !isRoutineBodyKw && tok.text != "/") {
      appendOut(makeIndent(curProcIndent() + (inException && up != "WHEN" ? iw : 0), style));
    } else if (!atLineStart && lastEmitIdx < tokens.size() &&
               needsSpace(tokens, lastEmitIdx, i, style)) {
      out.push_back(' '); ++curLineCol;
    }
    const bool caseWasAtStart = atLineStart;
    forceBreakNext = false;
    forceBreakIndent = 0;

    if (tok.kind == RecKind::Word) {
      if (up == "CREATE") {
        isCreateTable = false;
        for (std::size_t k = i + 1; k < std::min(tokens.size(), i + 6); ++k) {
          if (tokens[k].kind != RecKind::Word) continue;
          if (tokens[k].upper == "TABLE") { isCreateTable = true; break; }
          if (tokens[k].upper == "FUNCTION" || tokens[k].upper == "PROCEDURE" ||
              tokens[k].upper == "PROC" || tokens[k].upper == "TRIGGER" ||
              tokens[k].upper == "PACKAGE") {
            inRoutine = true;
            routineBodyOpened = false;
            break;
          }
        }
      }
      if (up == "EXECUTE" && nextCodeUp == "IMMEDIATE") inExecuteImmediate = true;
      if (up == "FROM" && parenDepth == 0) sawJoin = false;
      if (isJoinLead(tokens, i) && parenDepth == 0) sawJoin = true;
      if (up == "BETWEEN") betweenPending = true;
      else if (betweenPending && up == "AND") betweenPending = false;
      else if (up == "SELECT" || up == "WHERE" || up == "HAVING" || up == "OR" ||
               up == "GROUP" || up == "ORDER" || up == "LIMIT") betweenPending = false;
      appendOut(formatWordCase(tokens, i, style));
    } else {
      appendOut(tok.text);
    }
    if (closingCase) caseBases.pop_back();
    atLineStart = false;
    lastEmitIdx = i;

    if (isRoutineBodyKw) {
      routineBodyOpened = true;
      inDeclare = true;
      forceBreakNext = true;
      forceBreakIndent = iw;
    } else if (tok.kind == RecKind::Word && up == "DECLARE" && parenDepth == 0) {
      inDeclare = true;
      forceBreakNext = true;
      forceBreakIndent = iw;
    } else if (tok.kind == RecKind::Word && up == "BEGIN" && parenDepth == 0) {
      inDeclare = false;
      inException = false;
      ++blockDepth;
      forceBreakNext = true;
      forceBreakIndent = blockDepth * iw;
    } else if (isExceptionBlock && inProc && parenDepth == 0 &&
               nextCodeUp != ";") {
      inException = true;
      forceBreakNext = true;
      forceBreakIndent = std::max(1, blockDepth) * iw;
    } else if (inProc && parenDepth == 0 && tok.kind == RecKind::Word &&
               ((up == "THEN" && caseBases.empty()) || up == "LOOP" || (up == "ELSE" && caseBases.empty()))) {
      if (up == "LOOP" && prevCodeUp != "END") ++blockDepth;
      forceBreakNext = true;
      forceBreakIndent = std::max(1, blockDepth) * iw;
    } else if (inProc && parenDepth == 0 && tok.kind == RecKind::Word &&
               up == "IF" && prevCodeUp != "END" && prevCodeUp != "ELSIF") {
      ++blockDepth;
    }
    if (tok.kind == RecKind::Word && style.breakBeforeBooleanOperators &&
        style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Trailing &&
        parenDepth == 0 && !betweenPending && !isNonPredOr && (up == "AND" || up == "OR")) {
      forceBreakNext = true;
      forceBreakIndent = curProcIndent() + ciw;
    }
    if (tok.kind == RecKind::Word &&
        style.clauseBodyStyle == compiler::ClauseBodyStyle::NewLineIndented &&
        parenDepth == 0 && i + 1 < tokens.size() &&
        (up == "SELECT" || up == "FROM" || up == "WHERE" || up == "HAVING" ||
         up == "SET" || up == "VALUES")) {
      forceBreakNext = true;
      forceBreakIndent = curProcIndent() + ciw;
    }
    if (tok.kind == RecKind::Word && up == "CASE") {
      const std::size_t p2 = pCode < tokens.size() ? prevCodeIdx(pCode) : tokens.size();
      const bool fnParen = p2 < tokens.size() && fmt_tokens::isFuncCallOpenParenBefore(tokens[p2].text, tokens[p2].kind == RecKind::Word, tokens[p2].upper);
      const bool blocked = pCode >= tokens.size() || fmt_tokens::isCaseColumnAlignBlockedPrev(tokens[pCode].text, fnParen, style.commaPosition == compiler::CommaPosition::Leading && curLineCol <= curProcIndent() + 2);
      caseBases.push_back((!caseWasAtStart && !blocked && curLineCol >= 4) ? curLineCol - 4 : curProcIndent());
    }
    if (tok.text == "(" || tok.text == "[") {
      if (typeModDepth < 0 && i > 0 && tokens[i - 1].kind == RecKind::Word &&
          isSqlTypeUpper(tokens[i - 1].upper)) {
        typeModDepth = parenDepth;
      }
      ++parenDepth;
    }
    // Critical recovery invariant: reset unbalanced paren/state on `;`
    // so a malformed statement never corrupts following statements.
    if (tok.text == ";") {
      parenDepth = 0;
      typeModDepth = -1;
      caseBases.clear();
      betweenPending = false;
      isCreateTable = false;
      sawJoin = false;
      inExecuteImmediate = false;
      if (blockDepth == 0 && !inDeclare && !inException) {
        inRoutine = false;
        routineBodyOpened = false;
        pendingStmtGap = true;
      }
    } else if (isStandaloneSlash) {
      pendingStmtGap = true;
    }
  }

  while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
    out.pop_back();
  if (!sawOpaqueTail) {
    compiler::FormatStyle postStyle = style;
    postStyle.maxEmptyLines = std::max(style.maxEmptyLines, style.blankLinesBetweenStatements);
    out = fmt_post::applyPostLayoutTransforms(std::move(out), postStyle, eol);
  }
  if (style.finalNewline && !out.empty())
    out.append(eol);
  if (out.size() > options.maxOutputBytes)
    return res;
  if (!verifyBestEffortLossless(source, out))
    return res;

  res.ok = true;
  res.sql = std::move(out);
  return res;
}

} // namespace quesail::sql::cst::cst_recovery
