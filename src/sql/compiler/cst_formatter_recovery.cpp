#include "cst_formatter_recovery.hpp"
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

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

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

bool isSqlKeywordUpper(std::string_view up) {
  static const std::unordered_set<std::string_view> kKw{
      "ADD", "ALL", "ALTER", "AND", "ANY", "AS", "ASC", "BEGIN", "BETWEEN", "BY",
      "CALL", "CASCADE", "CASE", "CAST", "CHECK", "CLOSE", "COALESCE", "COLLATE",
      "COLUMN", "COMMIT", "CONSTRAINT", "CREATE", "CROSS", "CURRENT", "CURSOR",
      "DATABASE", "DECLARE", "DEFAULT", "DELETE", "DESC", "DISTINCT", "DO", "DROP",
      "ELSE", "ELSIF", "END", "ENGINE", "ESCAPE", "EXCEPT", "EXCEPTION", "EXEC",
      "EXECUTE", "EXISTS", "EXPLAIN", "FALSE", "FETCH", "FILTER", "FIRST", "FOR",
      "FOREIGN", "FROM", "FULL", "FUNCTION", "GLOBAL", "GRANT", "GROUP", "HAVING",
      "IF", "ILIKE", "IMMEDIATE", "IN", "INDEX", "INNER", "INSERT", "INTERSECT",
      "INTO", "IS", "JOIN", "KEY", "LAST", "LATERAL", "LEFT", "LIKE", "LIMIT",
      "LOCAL", "LOOP", "MATCHED", "MATERIALIZED", "MERGE", "NATURAL", "NEXT", "NOT",
      "NULL", "NULLIF", "NULLS", "OFFSET", "ON", "ONLY", "OPEN", "OR", "ORDER",
      "OUTER", "OUTPUT", "OVER", "PARTITION", "PERCENT", "PRIMARY", "PROCEDURE",
      "QUALIFY", "RAISE", "RANGE", "RECURSIVE", "REFERENCES", "REPLACE", "RETURNING",
      "RETURNS", "RIGHT", "ROLLBACK", "ROW", "ROWS", "SCHEMA", "SELECT", "SEQUENCE",
      "SET", "SHOW", "SOME", "START", "TABLE", "TABLESPACE", "TEMP", "TEMPORARY",
      "THEN", "TOP", "TRUNCATE", "TRUE", "TRY", "UNBOUNDED", "UNION", "UNIQUE",
      "UPDATE", "USE", "USING", "VALUES", "VIEW", "WHEN", "WHERE", "WHILE", "WINDOW",
      "WITH", "WITHOUT"};
  return kKw.count(up) != 0;
}

bool isSqlTypeUpper(std::string_view up) {
  static const std::unordered_set<std::string_view> kTypes{
      "BIGINT", "BINARY", "BIT", "BLOB", "BOOLEAN", "BYTEA", "CHAR", "CHARACTER",
      "CLOB", "DATE", "DATETIME", "DATETIME2", "DECIMAL", "DEC", "DOUBLE", "ENUM",
      "FLOAT", "INT", "INT2", "INT4", "INT8", "INTEGER", "INTERVAL", "JSON", "JSONB",
      "MEDIUMINT", "NCHAR", "NUMBER", "NUMERIC", "NVARCHAR", "NVARCHAR2", "RAW",
      "REAL", "SMALLINT", "STRING", "TEXT", "TIME", "TIMESTAMP", "TIMESTAMPTZ",
      "TINYINT", "VARBINARY", "VARCHAR", "VARCHAR2", "VECTOR"};
  return kTypes.count(up) != 0;
}

bool isExprParenPrefixUpper(std::string_view up) {
  return up == "SELECT" || up == "WHERE" || up == "AND" || up == "OR" ||
         up == "NOT" || up == "IN" || up == "EXISTS" || up == "VALUES" ||
         up == "ON" || up == "USING" || up == "AS" || up == "WHEN" ||
         up == "THEN" || up == "ELSE" || up == "OVER" || up == "FROM" ||
         up == "JOIN" || up == "HAVING" || up == "RETURNING";
}

bool isBinaryOp(std::string_view s) {
  return s == "=" || s == "<>" || s == "!=" || s == "<" || s == "<=" ||
         s == ">" || s == ">=" || s == "+" || s == "-" || s == "/" ||
         s == "%" || s == "||" || s == ":=" || s == "=>" || s == "~" ||
         s == "!~" || s == "~*" || s == "!~*" || s == "->>" || s == "->";
}

std::vector<RecToken> resilientScan(std::string_view src, bool &hadLexError) {
  std::vector<RecToken> out;
  hadLexError = false;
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
    // Block comment /* ... */
    if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      bool closed = false;
      while (i + 1 < src.size()) {
        if (src[i] == '*' && src[i + 1] == '/') { i += 2; closed = true; break; }
        ++i;
      }
      if (!closed) {
        hadLexError = true;
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      out.push_back({RecKind::BlockComment, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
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
      while (i < src.size()) {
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
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      out.push_back({RecKind::String, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Quoted identifier ("..." or `...`)
    if (src[i] == '"' || src[i] == '`') {
      const char q = src[i++];
      bool closed = false;
      while (i < src.size()) {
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
        out.push_back({RecKind::OpaqueTail, std::string(src.substr(start)), {}, sawNl, start, src.size()});
        break;
      }
      out.push_back({RecKind::QuotedIdent, std::string(src.substr(start, i - start)), {}, sawNl, start, i});
      sawNl = false;
      continue;
    }
    // Number literal
    if (std::isdigit(c)) {
      while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.'))
        ++i;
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

std::string formatWordCase(const std::vector<RecToken> &toks,
                           std::size_t idx,
                           const compiler::FormatStyle &style) {
  const auto &t = toks[idx];
  const bool isKw = isSqlKeywordUpper(t.upper);
  const bool isTy = isSqlTypeUpper(t.upper);
  const bool followedByParen = idx + 1 < toks.size() && toks[idx + 1].text == "(";
  if (followedByParen && !isTy && !isExprParenPrefixUpper(t.upper) &&
      (!isKw || t.upper == "COUNT" || t.upper == "COALESCE" || t.upper == "NULLIF" ||
       t.upper == "CAST" || t.upper == "EXTRACT" || t.upper == "REPLACE" ||
       t.upper == "LEFT" || t.upper == "RIGHT" || t.upper == "IF" || t.upper == "CHAR")) {
    const auto fc = style.functionCase != compiler::KeywordCase::Preserve
                        ? style.functionCase
                        : (isKw ? style.keywordCase : compiler::KeywordCase::Preserve);
    if (fc != compiler::KeywordCase::Preserve) return fmt_post::applyKeywordCase(t.text, fc);
    return isKw ? t.text : fmt_post::applyKeywordCase(t.text, style.identifierCase);
  }
  if (isTy) {
    const auto dc = style.dataTypeCase != compiler::KeywordCase::Preserve
                        ? style.dataTypeCase
                        : (isKw ? style.keywordCase : compiler::KeywordCase::Preserve);
    return fmt_post::applyKeywordCase(t.text, dc);
  }
  if (isKw) return fmt_post::applyKeywordCase(t.text, style.keywordCase);
  return fmt_post::applyKeywordCase(t.text, style.identifierCase);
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

bool isPlSqlPercentAttribute(std::string_view up) {
  return up == "TYPE" || up == "ROWTYPE" || up == "NOTFOUND" || up == "FOUND" ||
         up == "ISOPEN" || up == "ROWCOUNT" || up == "BULK_ROWCOUNT" ||
         up == "BULK_EXCEPTIONS";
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
  if (c.text == ";" || c.text == "," || c.text == ".") return false;
  if (p.text == "." || p.text == "::" || c.text == "::") return false;
  if (c.text == "%" && curIdx + 1 < toks.size() &&
      toks[curIdx + 1].kind == RecKind::Word &&
      isPlSqlPercentAttribute(toks[curIdx + 1].upper))
    return false;
  if (p.text == "%" && c.kind == RecKind::Word && isPlSqlPercentAttribute(c.upper))
    return false;
  // Keep ${schema}.table and table.#{col} glued across dot naturally (handled above),
  // and never put spaces inside template tokens (they are atomic).
  if (p.text == "(" || p.text == "[" || p.text == "{")
    return style.spacesInParentheses && c.text != ")" && c.text != "]" && c.text != "}";
  if (c.text == ")" || c.text == "]" || c.text == "}")
    return style.spacesInParentheses && p.text != "(" && p.text != "[" && p.text != "{";
  if (c.text == "(") {
    if (p.kind == RecKind::Word) {
      if (isExprParenPrefixUpper(p.upper)) return true;
      if (isSqlTypeUpper(p.upper)) return false;
      return style.spaceBeforeFunctionParen;
    }
    if (p.kind == RecKind::QuotedIdent) return style.spaceBeforeFunctionParen;
    if (p.text == ",") return style.spaceAfterComma;
    if (p.text == ")" || p.text == "]") return true;
    if (isBinaryOp(p.text)) return style.spacesAroundOperators;
    return false;
  }
  if (p.text == ",") return style.spaceAfterComma;
  if (c.text == "*") {
    if (p.text == "(") return false;
    if (p.kind == RecKind::Word && isSqlKeywordUpper(p.upper) &&
        p.upper != "NULL" && p.upper != "TRUE" && p.upper != "FALSE" && p.upper != "END")
      return true;
    if (p.kind == RecKind::Number || p.kind == RecKind::QuotedIdent ||
        p.kind == RecKind::Word || p.text == ")")
      return style.spacesAroundOperators;
    return true;
  }
  if (p.text == "*") return true;
  if (isUnarySign(toks, curIdx)) {
    if (p.text == "(" || p.text == "[" || p.text == "{") return style.spacesInParentheses;
    if (p.text == ",") return style.spaceAfterComma;
    return true;
  }
  if ((p.text == "-" || p.text == "+") && isUnarySign(toks, prevIdx)) return false;
  if (isBinaryOp(c.text) || isBinaryOp(p.text)) return style.spacesAroundOperators;
  return true;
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

bool hasUnterminatedLexicalConstruct(std::string_view text) {
  bool hadErr = false;
  (void)resilientScan(text, hadErr);
  return hadErr;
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
  const auto tokens = resilientScan(source, hadLexErr);
  res.hadLexError = hadLexErr;
  if (tokens.empty()) {
    res.ok = true;
    return res;
  }

  const int iw = static_cast<int>(std::clamp<unsigned>(style.indentWidth, 1, 16));
  const int ciw = static_cast<int>(std::clamp<unsigned>(style.continuationIndentWidth, 0, 16));
  const unsigned blankStmts = std::min<unsigned>(style.blankLinesBetweenStatements, 2);

  std::string out;
  out.reserve(source.size() + 64);
  bool atLineStart = true;
  bool forceBreakNext = false;
  int forceBreakIndent = 0;
  int parenDepth = 0;
  int typeModDepth = -1;
  int caseDepth = 0;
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
      if (tok.hasNewlineBefore && !atLineStart) {
        emitLine(inRoutine || inDeclare || blockDepth > 0 || inException ? curProcIndent() : 0);
      } else if (!atLineStart) {
        out.push_back(' ');
      }
      out.append(tok.text);
      if (tok.kind == RecKind::LineComment) {
        out.append(eol);
        atLineStart = true;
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
    const bool isCreateOrReplace =
        tok.kind == RecKind::Word && up == "OR" &&
        (prevCodeUp == "CREATE" || nextCodeUp == "REPLACE");
    if (tok.text == ")" || tok.text == "]") {
      if (parenDepth > 0) --parenDepth;
      if (typeModDepth == parenDepth) typeModDepth = -1;
    }
    const bool isEndWord = tok.kind == RecKind::Word && up == "END";
    if (isEndWord) {
      if (caseDepth > 0) --caseDepth;
      else if (blockDepth > 0) --blockDepth;
      if (blockDepth == 0 && (nextCodeUp.empty() || nextCodeUp != "IF" &&
          nextCodeUp != "LOOP" && nextCodeUp != "CASE")) {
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
        (up == "BEGIN" || up == "EXCEPTION" || up == "ELSIF" ||
         (up == "ELSE" && caseDepth == 0) || isEndWord ||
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
        parenDepth == 0 && afterComma && tok.kind != RecKind::Symbol;
    const bool isLeadingCommaBreak =
        style.commaPosition == compiler::CommaPosition::Leading && tok.text == "," &&
        typeModDepth < 0 &&
        ((isCreateTable && style.ddlColumns == compiler::ListLayout::Vertical && parenDepth == 1) ||
         (!isCreateTable && !inProc && style.selectList == compiler::ListLayout::Vertical && parenDepth == 0));

    if (forceBreakNext) {
      doBreak = true;
      ind = forceBreakIndent;
    } else if (afterSemi && inProc) {
      doBreak = true;
      if (isEndWord || up == "EXCEPTION" || up == "BEGIN")
        ind = std::max(0, blockDepth - (up == "BEGIN" ? 0 : 0)) * iw;
      else if (up == "ELSIF" || (up == "ELSE" && caseDepth == 0))
        ind = std::max(0, blockDepth - 1) * iw;
      else if (inException && up == "WHEN")
        ind = std::max(1, blockDepth) * iw;
      else
        ind = curProcIndent() + (inException && up != "WHEN" ? iw : 0);
      if (atLineStart) {
        out.append(makeIndent(ind, style));
        doBreak = false;
      }
    } else if (afterSemi && !atLineStart) {
      for (unsigned b = 0; b < blankStmts; ++b) out.append(eol);
      doBreak = true;
      ind = 0;
    } else if (isRoutineBodyKw) {
      doBreak = !atLineStart;
      ind = 0;
    } else if (isProcBoundary && !atLineStart) {
      doBreak = true;
      if (up == "BEGIN" || up == "EXCEPTION")
        ind = std::max(0, inDeclare ? 0 : blockDepth - (up == "EXCEPTION" ? 1 : 0)) * iw;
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
                 parenDepth == 0 && !betweenPending && !isCreateOrReplace &&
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
      } else if (style.indentCaseBranches && caseDepth > 0 && tok.kind == RecKind::Word &&
                 (up == "WHEN" || up == "ELSE" || up == "END")) {
        doBreak = true;
        ind = (parenDepth + caseDepth + (up == "END" ? 0 : 1)) * iw;
      } else if (tok.text == ";" && style.breakBeforeSemicolon) {
        doBreak = true;
        ind = 0;
      }
    }

    if (doBreak) {
      if (atLineStart) out.append(makeIndent(ind, style));
      else emitLine(ind);
    } else if (atLineStart && inProc && !isEndWord && up != "BEGIN" && up != "EXCEPTION" &&
               !isRoutineBodyKw && tok.text != "/") {
      out.append(makeIndent(curProcIndent() + (inException && up != "WHEN" ? iw : 0), style));
    } else if (!atLineStart && lastEmitIdx < tokens.size() &&
               needsSpace(tokens, lastEmitIdx, i, style)) {
      out.push_back(' ');
    }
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
      out.append(formatWordCase(tokens, i, style));
    } else {
      out.append(tok.text);
    }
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
    } else if (tok.kind == RecKind::Word && up == "EXCEPTION" && inProc && parenDepth == 0 &&
               nextCodeUp != ";") {
      inException = true;
      forceBreakNext = true;
      forceBreakIndent = std::max(1, blockDepth) * iw;
    } else if (inProc && parenDepth == 0 && tok.kind == RecKind::Word &&
               (up == "THEN" || up == "LOOP" || (up == "ELSE" && caseDepth == 0))) {
      if (up == "LOOP" && prevCodeUp != "END") ++blockDepth;
      forceBreakNext = true;
      forceBreakIndent = std::max(1, blockDepth) * iw;
    } else if (inProc && parenDepth == 0 && tok.kind == RecKind::Word &&
               up == "IF" && prevCodeUp != "END" && prevCodeUp != "ELSIF") {
      ++blockDepth;
    }
    if (tok.kind == RecKind::Word && style.breakBeforeBooleanOperators &&
        style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Trailing &&
        parenDepth == 0 && !betweenPending && !isCreateOrReplace && (up == "AND" || up == "OR")) {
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
    if (tok.kind == RecKind::Word && up == "CASE") ++caseDepth;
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
      caseDepth = 0;
      betweenPending = false;
      isCreateTable = false;
      sawJoin = false;
      inExecuteImmediate = false;
      if (blockDepth == 0 && !inDeclare && !inException) {
        inRoutine = false;
        routineBodyOpened = false;
      }
    }
  }

  while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
    out.pop_back();
  if (!sawOpaqueTail) {
    out = fmt_post::applyPostLayoutTransforms(std::move(out), style, eol);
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
