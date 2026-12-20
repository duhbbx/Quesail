#include "cst_formatter_doc.hpp"
#include "cst_formatter_postprocess.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace quesail::sql::cst::fmt_doc {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool isSqlKeywordUpper(std::string_view up) {
  static const std::unordered_set<std::string_view> kKeywords{
      "ADD",       "ALL",        "ALTER",     "AND",       "ANY",        "AS",
      "ASC",       "BEGIN",      "BETWEEN",   "BY",        "CACHE",      "CALL",
      "CASCADE",   "CASE",       "CAST",      "CHARSET",   "CHECK",      "CLOSE",
      "COALESCE",  "COLLATE",    "COLUMN",    "COMMIT",    "COMPRESSION","CONSTRAINT",
      "CREATE",    "CROSS",      "CONNECT",   "CONNECT_BY_ISCYCLE", "CONNECT_BY_ISLEAF", "CONNECT_BY_ROOT", "CURRENT",   "CURSOR",    "CYCLE",      "DATABASE",
      "DECLARE",   "DEFAULT",    "DELETE",    "DESC",      "DISTINCT",   "DO",
      "DROP",      "ELSE",       "ELSIF",     "END",       "ENGINE",     "ESCAPE",
      "EXCEPT",    "EXCEPTION",  "EXEC",      "EXECUTE",   "EXISTS",     "EXPLAIN",
      "FALSE",     "FETCH",      "FILTER",    "FIRST",     "FOR",        "FOREIGN",
      "FROM",      "FULL",       "FUNCTION",  "GLOBAL",    "GRANT",      "GROUP",
      "HAVING",    "IF",         "ILIKE",     "IMMEDIATE", "IN",         "INCREMENT",
      "INDEX",     "INNER",      "INSERT",    "INTERSECT", "INTO",       "IS",
      "JOIN",      "KEY",        "LAST",      "LATERAL",   "LEFT",       "LIKE",
      "LIMIT",     "LOCAL",      "LOOP",      "MATCHED",   "MATERIALIZED","MAXVALUE",
      "MERGE",     "MINVALUE",   "NATURAL",   "NEXT",      "NOCYCLE",   "NOT",        "NULL",
      "NULLIF",    "NULLS",      "OFFSET",    "ON",        "ONLY",       "OPEN",
      "OR",        "ORDER",      "ORGANIZATION","OUTER",   "OUTPUT",     "OVER",
      "PARTITION", "PERCENT",    "PRIMARY",   "PRIOR",     "PROCEDURE", "PROPERTIES", "QUALIFY",
      "RAISE",     "RANGE",      "RECURSIVE", "REFERENCES","REPLACE",    "RETURNING",
      "RETURNS",   "RIGHT",      "ROLLBACK",  "ROW",       "ROW_FORMAT", "ROWS",
      "SCHEMA",    "SELECT",     "SEQUENCE",  "SET",       "SHOW",      "SIBLINGS",  "SOME",
      "START",     "STORAGE",    "TABLE",     "TABLESPACE","TEMP",       "TEMPORARY",
      "THEN",      "TOP",        "TRUNCATE",  "TRUE",      "TRY",        "UNBOUNDED",
      "UNION",     "UNIQUE",     "UPDATE",    "USE",       "USING",      "VALUES",
      "VIEW",      "WHEN",       "WHERE",     "WHILE",     "WINDOW",     "WITH",
      "WITHOUT"};
  return kKeywords.count(up) != 0;
}

bool isSqlTypeKeywordUpper(std::string_view up) {
  static const std::unordered_set<std::string_view> kTypes{
      "BIGINT",      "BINARY",    "BIT",        "BLOB",      "BOOLEAN",
      "BYTEA",       "CHAR",      "CHARACTER",  "CLOB",      "DATE",
      "DATETIME",    "DATETIME2", "DATETIMEOFFSET", "DEC",   "DECIMAL",
      "DECFLOAT",    "DOUBLE",    "ENUM",       "FLOAT",     "INT",
      "INT2",        "INT4",      "INT8",       "INTEGER",   "INTERVAL",
      "JSON",        "JSONB",     "LARGEINT",   "MEDIUMINT", "NCHAR",
      "NUMBER",      "NUMERIC",   "NVARCHAR",   "NVARCHAR2", "RAW",
      "REAL",        "SET",       "SMALLINT",   "STRING",    "TEXT",
      "TIME",        "TIMESTAMP", "TIMESTAMPTZ","TINYINT",   "VARBINARY",
      "VARBYTE",     "VARCHAR",   "VARCHAR2",   "VECTOR"};
  return kTypes.count(up) != 0;
}

bool isNonSqlRoutineLanguage(std::string_view lowerLang) {
  return lowerLang == "python" || lowerLang == "plpython3u" || lowerLang == "plpythonu" ||
         lowerLang == "plpython2u" || lowerLang == "javascript" || lowerLang == "plv8" ||
         lowerLang == "c" || lowerLang == "internal" || lowerLang == "plperl" ||
         lowerLang == "plperlu" || lowerLang == "plruby" || lowerLang == "plr";
}

bool isDollarQuotedToken(std::string_view text, std::string_view &delimOut, std::string_view &bodyOut) {
  if (text.size() < 4 || text.front() != '$') return false;
  const std::size_t second = text.find('$', 1);
  if (second == std::string_view::npos || second + 1 >= text.size()) return false;
  const std::string_view delim = text.substr(0, second + 1);
  if (delim.size() * 2 > text.size()) return false;
  if (text.substr(text.size() - delim.size()) != delim) return false;
  for (std::size_t i = 1; i < second; ++i) {
    const unsigned char c = static_cast<unsigned char>(delim[i]);
    if (!std::isalnum(c) && c != '_') return false;
  }
  delimOut = delim;
  bodyOut = text.substr(delim.size(), text.size() - delim.size() * 2);
  return true;
}

bool containsErrorNodeOrFlag(const GreenNode &node) {
  if (node.hasErrors || node.kind == SyntaxKind::ErrorNode) {
    return true;
  }
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub && containsErrorNodeOrFlag(*sub)) {
        return true;
      }
    }
  }
  return false;
}

void collectFlatTokens(const GreenNode &node,
                       SyntaxKind currentParentKind,
                       bool insideSubquery,
                       std::vector<FlatToken> &out) {
  const bool nextSubquery =
      insideSubquery || node.kind == SyntaxKind::SubqueryExpression;
  const SyntaxKind nextParent =
      node.kind == SyntaxKind::ParenthesizedGroup ||
              node.kind == SyntaxKind::SubqueryExpression ||
              node.kind == SyntaxKind::SelectItemList ||
              node.kind == SyntaxKind::ArgumentList ||
              node.kind == SyntaxKind::ColumnDefList ||
              node.kind == SyntaxKind::SetClause ||
              node.kind == SyntaxKind::CaseExpression ||
              node.kind == SyntaxKind::OverClause
          ? node.kind
          : currentParentKind;

  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (tk && tk->kind != SyntaxKind::EndOfFile) {
        out.push_back(FlatToken{tk.get(), nextParent, nextSubquery});
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      if (sub) {
        collectFlatTokens(*sub, nextParent, nextSubquery, out);
      }
    }
  }
}

int DocArena::text(std::string s) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Text; n.text = std::move(s); nodes.push_back(std::move(n)); return id;
}
int DocArena::hardLine() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::HardLine; nodes.push_back(std::move(n)); return id;
}
int DocArena::softLine() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::SoftLine; nodes.push_back(std::move(n)); return id;
}
int DocArena::softBreak() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::SoftBreak; nodes.push_back(std::move(n)); return id;
}
int DocArena::indent(int delta, int child) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Indent; n.indentDelta = delta; n.children.push_back(child); nodes.push_back(std::move(n)); return id;
}
int DocArena::group(int child) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Group; n.children.push_back(child); nodes.push_back(std::move(n)); return id;
}
int DocArena::concat(std::vector<int> children) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Concat; n.children = std::move(children); nodes.push_back(std::move(n)); return id;
}

enum class FitMode { Flat, Break };

struct Cmd {
  int indent = 0;
  FitMode mode = FitMode::Flat;
  int docId = -1;
};

bool docFits(const DocArena &arena, int widthRemaining, std::vector<Cmd> work) {
  int rem = widthRemaining;
  while (!work.empty() && rem >= 0) {
    const Cmd c = work.back();
    work.pop_back();
    if (c.docId < 0 || c.docId >= static_cast<int>(arena.nodes.size())) continue;
    const auto &n = arena.nodes[c.docId];
    switch (n.kind) {
    case DocArena::Kind::Text: {
      // Any internal newline breaks flat fit.
      if (n.text.find('\n') != std::string::npos) return false;
      rem -= static_cast<int>(n.text.size());
      break;
    }
    case DocArena::Kind::HardLine:
      return c.mode == FitMode::Break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) {
        rem -= 1;
      } else {
        return true;
      }
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) return true;
      break;
    case DocArena::Kind::Indent:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent + n.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, FitMode::Flat, *it});
      }
      break;
    case DocArena::Kind::Concat:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, c.mode, *it});
      }
      break;
    }
  }
  return rem >= 0;
}

std::string renderDoc(const DocArena &arena,
                      int rootDoc,
                      const FormatStyle &style,
                      std::string_view eol) {
  std::string out;
  const int maxWidth = style.columnLimit == 0
                           ? 1000000
                           : static_cast<int>(std::clamp<unsigned>(style.columnLimit, 40, 400));
  const int tabW = static_cast<int>(std::clamp<unsigned>(style.tabWidth, 1, 16));
  int col = 0;
  auto appendIndent = [&](int spaces) {
    if (spaces <= 0) return;
    if (style.useTabs) {
      const int tabs = spaces / tabW, rem = spaces % tabW;
      if (tabs > 0) out.append(static_cast<std::size_t>(tabs), '\t');
      if (rem > 0) out.append(static_cast<std::size_t>(rem), ' ');
      col += tabs * tabW + rem;
    } else {
      out.append(static_cast<std::size_t>(spaces), ' ');
      col += spaces;
    }
  };

  std::vector<Cmd> work;
  work.push_back(Cmd{0, FitMode::Break, rootDoc});

  while (!work.empty()) {
    const Cmd c = work.back();
    work.pop_back();
    if (c.docId < 0 || c.docId >= static_cast<int>(arena.nodes.size())) continue;
    const auto &n = arena.nodes[c.docId];
    switch (n.kind) {
    case DocArena::Kind::Text:
      out += n.text;
      if (const auto nl = n.text.rfind('\n'); nl != std::string::npos) {
        col = static_cast<int>(n.text.size() - nl - 1);
      } else {
        col += static_cast<int>(n.text.size());
      }
      break;
    case DocArena::Kind::HardLine:
      out += eol;
      col = 0;
      appendIndent(c.indent);
      break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) {
        out.push_back(' ');
        col += 1;
      } else {
        out += eol;
        col = 0;
        appendIndent(c.indent);
      }
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) {
        out += eol;
        col = 0;
        appendIndent(c.indent);
      }
      break;
    case DocArena::Kind::Indent:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent + n.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group: {
      std::vector<Cmd> probe = work;
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        probe.push_back(Cmd{c.indent, FitMode::Flat, *it});
      }
      const FitMode nextMode =
          docFits(arena, maxWidth - col, std::move(probe)) ? FitMode::Flat : FitMode::Break;
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, nextMode, *it});
      }
      break;
    }
    case DocArena::Kind::Concat:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, c.mode, *it});
      }
      break;
    }
  }
  return out;
}

bool isExpressionParenPrefixUpper(std::string_view up) {
  return up == "SELECT" || up == "WHERE" || up == "AND" || up == "OR" ||
         up == "NOT" || up == "IN" || up == "EXISTS" || up == "VALUES" ||
         up == "ON" || up == "USING" || up == "AS" || up == "WHEN" ||
         up == "THEN" || up == "ELSE" || up == "OVER" || up == "FROM" ||
         up == "JOIN" || up == "HAVING" || up == "RETURNING";
}

std::string formatTokenSpelling(const std::vector<FlatToken> &tokens,
                                std::size_t idx,
                                const FormatStyle &style) {
  const GreenToken &tok = *tokens[idx].token;
  if (tok.tokenKind != TokenKind::Word) return tok.text;
  const std::string up = upperAscii(tok.text);
  const bool isKw = isSqlKeywordUpper(up), isTy = isSqlTypeKeywordUpper(up);
  const bool followedByParen = idx + 1 < tokens.size() && tokens[idx + 1].token->text == "(";
  const std::string prevUp =
      idx > 0 && tokens[idx - 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx - 1].token->text)
          : std::string{};
  const bool afterTableTargetKw =
      prevUp == "INTO" || prevUp == "TABLE" || prevUp == "UPDATE" ||
      prevUp == "FROM" || prevUp == "JOIN" || prevUp == "MERGE";
  if (followedByParen && !isTy && !afterTableTargetKw && !isExpressionParenPrefixUpper(up) &&
      (!isKw || up == "COUNT" || up == "COALESCE" || up == "NULLIF" ||
       up == "CAST" || up == "EXTRACT" || up == "REPLACE" || up == "LEFT" ||
       up == "RIGHT" || up == "IF" || up == "CHAR")) {
    const KeywordCase fc = style.functionCase != KeywordCase::Preserve
                               ? style.functionCase
                               : (isKw ? style.keywordCase : KeywordCase::Preserve);
    if (fc != KeywordCase::Preserve) return fmt_post::applyKeywordCase(tok.text, fc);
    return isKw ? tok.text : fmt_post::applyKeywordCase(tok.text, style.identifierCase);
  }
  if (isTy) {
    const KeywordCase dc = style.dataTypeCase != KeywordCase::Preserve
                               ? style.dataTypeCase
                               : (isKw ? style.keywordCase : KeywordCase::Preserve);
    return fmt_post::applyKeywordCase(tok.text, dc);
  }
  if (isKw) return fmt_post::applyKeywordCase(tok.text, style.keywordCase);
  return fmt_post::applyKeywordCase(tok.text, style.identifierCase);
}

bool isBinaryOpSymbol(std::string_view s) {
  return s == "=" || s == "<>" || s == "!=" || s == "<" || s == "<=" ||
         s == ">" || s == ">=" || s == "+" || s == "-" || s == "/" ||
         s == "%" || s == "||" || s == ":=" || s == "=>" || s == "~" ||
         s == "!~" || s == "~*" || s == "!~*" || s == "->>" || s == "->";
}

bool isOpenParen(std::string_view s) { return s == "(" || s == "[" || s == "{"; }
bool isCloseParen(std::string_view s) { return s == ")" || s == "]" || s == "}"; }

bool isValueLikePrev(const GreenToken *prev) {
  if (!prev) return false;
  if (prev->tokenKind == TokenKind::Identifier || prev->tokenKind == TokenKind::Number ||
      prev->tokenKind == TokenKind::String || prev->tokenKind == TokenKind::BinaryLiteral ||
      prev->tokenKind == TokenKind::Parameter || prev->tokenKind == TokenKind::Variable) {
    return true;
  }
  if (prev->tokenKind == TokenKind::Word) {
    const std::string up = upperAscii(prev->text);
    return !isSqlKeywordUpper(up) || up == "NULL" || up == "TRUE" || up == "FALSE" ||
           up == "END" || up == "CURRENT_TIMESTAMP" || up == "CURRENT_DATE";
  }
  return prev->text == ")" || prev->text == "]" || prev->text == "*";
}

bool isUnaryMinusOrPlus(const std::vector<FlatToken> &tokens, std::size_t idx) {
  const auto *tok = tokens[idx].token;
  if (tok->text != "-" && tok->text != "+") return false;
  if (idx == 0) return true;
  const GreenToken *prev = tokens[idx - 1].token;
  if (prev->tokenKind == TokenKind::Symbol) {
    if (isCloseParen(prev->text)) return false;
    return true;
  }
  if (prev->tokenKind == TokenKind::Word && isSqlKeywordUpper(upperAscii(prev->text))) {
    const std::string up = upperAscii(prev->text);
    if (up == "NULL" || up == "TRUE" || up == "FALSE" || up == "END") return false;
    return true;
  }
  return false;
}

bool isMajorClauseLead(const std::vector<FlatToken> &tokens,
                       std::size_t idx,
                       const FormatStyle &style) {
  const auto &ft = tokens[idx];
  if (ft.token->tokenKind != TokenKind::Word) return false;
  const std::string up = upperAscii(ft.token->text);
  const std::string prevUp =
      idx > 0 && tokens[idx - 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx - 1].token->text)
          : std::string{};
  const std::string nextUp =
      idx + 1 < tokens.size() && tokens[idx + 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx + 1].token->text)
          : std::string{};

  if (up == "SELECT") {
    // INSERT INTO ... SELECT or standalone/CTE SELECT
    return true;
  }
  if (up == "FROM") {
    // Avoid breaking inside DELETE FROM / EXTRACT(... FROM ...) or GROUPING SETS
    return prevUp != "DELETE" && ft.parentKind != SyntaxKind::ArgumentList;
  }
  if (up == "WHERE" || up == "HAVING" || up == "WINDOW" || up == "RETURNING" ||
      up == "QUALIFY" || up == "VALUES" || up == "USING") {
    return true;
  }
  if (up == "SET") {
    return true;
  }
  if ((up == "GROUP" || up == "ORDER") && nextUp == "BY") {
    return ft.parentKind != SyntaxKind::OverClause &&
           ft.parentKind != SyntaxKind::ArgumentList;
  }
  if (up == "START" && nextUp == "WITH" && !isCreateDdlHeader(tokens)) return true;
  if (up == "CONNECT" && nextUp == "BY") return true;
  if (up == "ORDER" && nextUp == "SIBLINGS") return true;
  if (up == "LIMIT" || up == "OFFSET" || up == "FETCH") {
    return ft.parentKind != SyntaxKind::OverClause;
  }
  if (up == "UNION" || up == "INTERSECT" || up == "EXCEPT") {
    return style.breakBeforeSetOperator;
  }
  if (style.breakBeforeJoin) {
    if ((up == "LEFT" || up == "RIGHT" || up == "INNER" || up == "FULL" ||
         up == "CROSS" || up == "NATURAL") &&
        (nextUp == "JOIN" || nextUp == "OUTER")) {
      return true;
    }
    if (up == "JOIN" && prevUp != "LEFT" && prevUp != "RIGHT" && prevUp != "INNER" &&
        prevUp != "FULL" && prevUp != "CROSS" && prevUp != "NATURAL" &&
        prevUp != "OUTER") {
      return true;
    }
  }
  if (up == "WHEN" && idx + 1 < tokens.size() &&
      (nextUp == "MATCHED" || nextUp == "NOT")) {
    return true;
  }
  return false;
}

bool isDdlOptionLead(const std::vector<FlatToken> &tokens, std::size_t idx) {
  if (idx == 0 || tokens[idx].token->tokenKind != TokenKind::Word) return false;
  const std::string up = upperAscii(tokens[idx].token->text);
  const std::string prevUp =
      tokens[idx - 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx - 1].token->text)
          : std::string{};
  const std::string nextUp =
      idx + 1 < tokens.size() && tokens[idx + 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx + 1].token->text)
          : std::string{};
  if (up == "ORGANIZATION" && nextUp == "INDEX") return true;
  if (up == "DEFAULT" && (nextUp == "CHARSET" || nextUp == "CHARACTER")) return true;
  if (up == "CHARSET" && prevUp != "DEFAULT") return true;
  if (up == "ENGINE" || up == "ROW_FORMAT" || up == "COMPRESSION" ||
      up == "TABLESPACE" || up == "STORAGE" || up == "PROPERTIES" ||
      up == "REPLICA_NUM" || up == "BLOCK_SIZE" || up == "PCTFREE" ||
      up == "TABLET_SIZE" || up == "USE_BLOOM_FILTER" ||
      up == "ENABLE_MACRO_BLOCK_BLOOM_FILTER")
    return true;
  if ((up == "DISTRIBUTED" || up == "PARTITION") && nextUp == "BY") return true;
  if (up == "START" && nextUp == "WITH") return true;
  if (up == "INCREMENT" && nextUp == "BY") return true;
  if (up == "MINVALUE" || up == "MAXVALUE" || up == "CACHE" || up == "CYCLE") return prevUp != "NO";
  if (up == "NO" && (nextUp == "CYCLE" || nextUp == "CACHE" || nextUp == "MINVALUE" || nextUp == "MAXVALUE"))
    return true;
  return false;
}

bool isCreateDdlHeader(const std::vector<FlatToken> &tokens) {
  if (tokens.size() < 2 || tokens[0].token->tokenKind != TokenKind::Word) return false;
  if (upperAscii(tokens[0].token->text) != "CREATE") return false;
  for (std::size_t i = 1; i < std::min<std::size_t>(tokens.size(), 6); ++i) {
    if (tokens[i].token->tokenKind != TokenKind::Word) continue;
    const std::string w = upperAscii(tokens[i].token->text);
    if (w == "TABLE" || w == "SEQUENCE") return true;
    if (w == "FUNCTION" || w == "PROCEDURE" || w == "TRIGGER" || w == "VIEW") return false;
  }
  return false;
}

bool isRoutineCreateHeader(const std::vector<FlatToken> &tokens) {
  if (tokens.empty() || tokens[0].token->tokenKind != TokenKind::Word) return false;
  if (upperAscii(tokens[0].token->text) != "CREATE") return false;
  for (std::size_t i = 1; i < std::min<std::size_t>(tokens.size(), 6); ++i) {
    if (tokens[i].token->tokenKind != TokenKind::Word) continue;
    const std::string w = upperAscii(tokens[i].token->text);
    if (w == "FUNCTION" || w == "PROCEDURE" || w == "TRIGGER") return true;
  }
  return false;
}

std::string routineLanguageLower(const std::vector<FlatToken> &tokens) {
  for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
    if (tokens[i].token->tokenKind == TokenKind::Word &&
        upperAscii(tokens[i].token->text) == "LANGUAGE" &&
        tokens[i + 1].token->tokenKind == TokenKind::Word) {
      return lowerAscii(tokens[i + 1].token->text);
    }
  }
  return {};
}

bool isProceduralBlockStart(const std::vector<FlatToken> &tokens, std::size_t idx) {
  if (tokens[idx].token->tokenKind != TokenKind::Word) return false;
  const std::string up = upperAscii(tokens[idx].token->text);
  const std::string nextUp =
      idx + 1 < tokens.size() && tokens[idx + 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx + 1].token->text)
          : std::string{};
  if (up == "BEGIN") {
    // Exclude transaction statements like BEGIN; or BEGIN IMMEDIATE; / BEGIN WORK;
    if (idx + 1 == tokens.size() || tokens[idx + 1].token->kind == SyntaxKind::Semicolon)
      return false;
    if (nextUp == "IMMEDIATE" || nextUp == "DEFERRED" || nextUp == "EXCLUSIVE" ||
        nextUp == "WORK" || nextUp == "TRANSACTION")
      return false;
    return true;
  }
  return up == "DECLARE" || up == "IF" || up == "LOOP" || up == "WHILE" ||
         up == "REPEAT" || up == "TRY";
}

bool isJoinClauseLead(const std::vector<FlatToken> &tokens, std::size_t idx) {
  if (tokens[idx].token->tokenKind != TokenKind::Word) return false;
  const std::string up = upperAscii(tokens[idx].token->text);
  const std::string prevUp =
      idx > 0 && tokens[idx - 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx - 1].token->text)
          : std::string{};
  const std::string nextUp =
      idx + 1 < tokens.size() && tokens[idx + 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx + 1].token->text)
          : std::string{};
  if ((up == "LEFT" || up == "RIGHT" || up == "INNER" || up == "FULL" ||
       up == "CROSS" || up == "NATURAL") &&
      (nextUp == "JOIN" || nextUp == "OUTER"))
    return true;
  return up == "JOIN" && prevUp != "LEFT" && prevUp != "RIGHT" && prevUp != "INNER" &&
         prevUp != "FULL" && prevUp != "CROSS" && prevUp != "NATURAL" &&
         prevUp != "OUTER";
}

bool shouldBreakBeforeToken(const std::vector<FlatToken> &tokens,
                            std::size_t idx,
                            int parenDepth,
                            bool betweenPending,
                            const FormatStyle &style) {
  if (idx == 0) return false;
  const auto *tok = tokens[idx].token;
  if (tok->kind == SyntaxKind::Semicolon) {
    return style.breakBeforeSemicolon;
  }
  if (tok->tokenKind != TokenKind::Word) return false;
  const std::string up = upperAscii(tok->text);
  const std::string prevUp =
      tokens[idx - 1].token->tokenKind == TokenKind::Word
          ? upperAscii(tokens[idx - 1].token->text)
          : std::string{};

  if (style.breakBeforeClauses && isMajorClauseLead(tokens, idx, style)) {
    if (up == "SELECT" && tokens[idx - 1].token->text == "(" && parenDepth == 1 &&
        !tokens[idx].insideSubquery) {
      return false;
    }
    return true;
  }
  if (style.breakBeforeJoinOn && parenDepth == 0 && up == "ON") {
    return true;
  }
  if (style.breakBeforeBooleanOperators &&
      style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Leading &&
      parenDepth == 0 && !betweenPending && (up == "AND" || up == "OR") && prevUp != "WHEN") {
    return true;
  }
  if (up == "ON" && parenDepth > 0) {
    return false;
  }
  if (style.ddlColumns == compiler::ListLayout::Vertical &&
      style.commaPosition != compiler::CommaPosition::Leading &&
      parenDepth == 0 && tokens[idx - 1].token->text == "," &&
      tokens.size() >= 2 &&
      tokens[0].token->tokenKind == TokenKind::Word &&
      tokens[1].token->tokenKind == TokenKind::Word &&
      upperAscii(tokens[0].token->text) == "ALTER" &&
      upperAscii(tokens[1].token->text) == "TABLE") {
    return true;
  }
  return false;
}

std::string trimOuterWhitespacePreservingComments(std::string_view text) {
  std::size_t begin = 0;
  while (begin < text.size() &&
         (text[begin] == ' ' || text[begin] == '\t' ||
          text[begin] == '\r' || text[begin] == '\n')) {
    ++begin;
  }
  std::size_t end = text.size();
  while (end > begin &&
         (text[end - 1] == ' ' || text[end - 1] == '\t' ||
          text[end - 1] == '\r' || text[end - 1] == '\n')) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

bool needsSpaceBetween(const std::vector<FlatToken> &tokens,
                       std::size_t prevIdx,
                       std::size_t curIdx,
                       const FormatStyle &style) {
  const GreenToken *prev = tokens[prevIdx].token;
  const GreenToken *cur = tokens[curIdx].token;

  if (cur->kind == SyntaxKind::Semicolon || cur->text == "," || cur->text == ".") {
    return false;
  }
  if (prev->text == "." || prev->text == "::" || cur->text == "::") {
    return false;
  }
  if (isOpenParen(prev->text)) {
    return style.spacesInParentheses && !isCloseParen(cur->text);
  }
  if (isCloseParen(cur->text)) {
    return style.spacesInParentheses && !isOpenParen(prev->text);
  }
  if (cur->text == "(") {
    // Function call foo(...) or type DECIMAL(10, 2) stays tight; keyword (...) gets a space
    // except COUNT/COALESCE/NULLIF/CAST/EXTRACT.
    if (prev->tokenKind == TokenKind::Word) {
      const std::string up = upperAscii(prev->text);
      if (up == "SELECT" || up == "WHERE" || up == "AND" || up == "OR" ||
          up == "NOT" || up == "IN" || up == "EXISTS" || up == "VALUES" ||
          up == "ON" || up == "USING" || up == "AS" || up == "WHEN" ||
          up == "THEN" || up == "ELSE" || up == "OVER" || up == "FROM" ||
          up == "JOIN" || up == "HAVING" || up == "RETURNING") {
        return true;
      }
      if (isSqlKeywordUpper(up) && !isSqlTypeKeywordUpper(up) &&
          up != "CAST" && up != "COALESCE" &&
          up != "NULLIF" && up != "REPLACE" && up != "INSERT") {
        return true;
      }
      if (isSqlTypeKeywordUpper(up)) return false;
      return style.spaceBeforeFunctionParen;
    }
    if (prev->tokenKind == TokenKind::Identifier) return style.spaceBeforeFunctionParen;
    if (prev->text == ",") return style.spaceAfterComma;
    if (prev->text == ")" || prev->text == "]") return true;
    if (isBinaryOpSymbol(prev->text)) return style.spacesAroundOperators;
    return false;
  }
  if (prev->text == "," ) {
    return style.spaceAfterComma;
  }
  if (cur->text == "%" && curIdx + 1 < tokens.size() &&
      tokens[curIdx + 1].token->tokenKind == TokenKind::Word) {
    const std::string nx = upperAscii(tokens[curIdx + 1].token->text);
    if (nx == "TYPE" || nx == "ROWTYPE" || nx == "NOTFOUND" || nx == "FOUND" ||
        nx == "ISOPEN" || nx == "ROWCOUNT" || nx == "BULK_ROWCOUNT" ||
        nx == "BULK_EXCEPTIONS")
      return false;
  }
  if (prev->text == "%" && cur->tokenKind == TokenKind::Word) {
    const std::string cu = upperAscii(cur->text);
    if (cu == "TYPE" || cu == "ROWTYPE" || cu == "NOTFOUND" || cu == "FOUND" ||
        cu == "ISOPEN" || cu == "ROWCOUNT" || cu == "BULK_ROWCOUNT" ||
        cu == "BULK_EXCEPTIONS")
      return false;
  }
  if (cur->text == "*") {
    if (prev->text == "(") return false;
    if (isValueLikePrev(prev)) return style.spacesAroundOperators;
    return true;
  }
  if (prev->text == "*") {
    return true;
  }
  if (isUnaryMinusOrPlus(tokens, curIdx)) {
    // Preceding keyword/comma/paren dictates spacing
    if (isOpenParen(prev->text)) return style.spacesInParentheses;
    if (prev->text == ",") return style.spaceAfterComma;
    return true;
  }
  if ((prev->text == "-" || prev->text == "+") && isUnaryMinusOrPlus(tokens, prevIdx)) {
    return false;
  }
  if (isBinaryOpSymbol(cur->text) || isBinaryOpSymbol(prev->text)) {
    return style.spacesAroundOperators;
  }
  // Keep prefixed string literals glued (e.g. X'1F', B'1010', N'abc', E'\n', Q'[...]').
  if (prev->tokenKind == TokenKind::Word && cur->tokenKind == TokenKind::String &&
      prev->trailingTrivia.empty() && cur->leadingTrivia.empty() &&
      prev->text.size() == 1) {
    const unsigned char ch = static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(prev->text[0])));
    if (ch == 'X' || ch == 'B' || ch == 'N' || ch == 'E' || ch == 'Q') {
      return false;
    }
  }
  // Keep hex / binary numeric literals glued when split by non-MySQL lexers (e.g. 0x1F, 0b1010).
  if (prev->tokenKind == TokenKind::Number && prev->text == "0" &&
      cur->tokenKind == TokenKind::Word && prev->trailingTrivia.empty() &&
      cur->leadingTrivia.empty() && cur->text.size() >= 2) {
    const char pfx = cur->text[0];
    if (pfx == 'x' || pfx == 'X') {
      bool allHex = true;
      for (std::size_t k = 1; k < cur->text.size(); ++k) {
        if (!std::isxdigit(static_cast<unsigned char>(cur->text[k])) && cur->text[k] != '_') {
          allHex = false;
          break;
        }
      }
      if (allHex) return false;
    } else if (pfx == 'b' || pfx == 'B') {
      bool allBin = true;
      for (std::size_t k = 1; k < cur->text.size(); ++k) {
        if (cur->text[k] != '0' && cur->text[k] != '1' && cur->text[k] != '_') {
          allBin = false;
          break;
        }
      }
      if (allBin) return false;
    }
  }
  return true;
}

} // namespace quesail::sql::cst::fmt_doc
