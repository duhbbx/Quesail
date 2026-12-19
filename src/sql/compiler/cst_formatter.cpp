#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::cst {
namespace {

using compiler::Dialect;
using compiler::FormatOptions;
using compiler::FormatStyle;
using compiler::KeywordCase;
using compiler::LineEnding;
using compiler::TokenKind;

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
      "CREATE",    "CROSS",      "CURRENT",   "CURSOR",    "CYCLE",      "DATABASE",
      "DECLARE",   "DEFAULT",    "DELETE",    "DESC",      "DISTINCT",   "DO",
      "DROP",      "ELSE",       "ELSIF",     "END",       "ENGINE",     "ESCAPE",
      "EXCEPT",    "EXCEPTION",  "EXEC",      "EXECUTE",   "EXISTS",     "EXPLAIN",
      "FALSE",     "FETCH",      "FILTER",    "FIRST",     "FOR",        "FOREIGN",
      "FROM",      "FULL",       "FUNCTION",  "GLOBAL",    "GRANT",      "GROUP",
      "HAVING",    "IF",         "ILIKE",     "IMMEDIATE", "IN",         "INCREMENT",
      "INDEX",     "INNER",      "INSERT",    "INTERSECT", "INTO",       "IS",
      "JOIN",      "KEY",        "LAST",      "LATERAL",   "LEFT",       "LIKE",
      "LIMIT",     "LOCAL",      "LOOP",      "MATCHED",   "MATERIALIZED","MAXVALUE",
      "MERGE",     "MINVALUE",   "NATURAL",   "NEXT",      "NOT",        "NULL",
      "NULLIF",    "NULLS",      "OFFSET",    "ON",        "ONLY",       "OPEN",
      "OR",        "ORDER",      "ORGANIZATION","OUTER",   "OUTPUT",     "OVER",
      "PARTITION", "PERCENT",    "PRIMARY",   "PROCEDURE", "PROPERTIES", "QUALIFY",
      "RAISE",     "RANGE",      "RECURSIVE", "REFERENCES","REPLACE",    "RETURNING",
      "RETURNS",   "RIGHT",      "ROLLBACK",  "ROW",       "ROW_FORMAT", "ROWS",
      "SCHEMA",    "SELECT",     "SEQUENCE",  "SET",       "SHOW",       "SOME",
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

struct FlatToken {
  const GreenToken *token = nullptr;
  SyntaxKind parentKind = SyntaxKind::Statement;
  bool insideSubquery = false;
};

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

void collectCommentsFromToken(const GreenToken &tok, std::vector<std::string_view> &out) {
  for (const auto &tr : tok.leadingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia) {
      out.emplace_back(tr.text);
    }
  }
  for (const auto &tr : tok.trailingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia) {
      out.emplace_back(tr.text);
    }
  }
}

void collectCommentsFromNode(const GreenNode &node, std::vector<std::string_view> &out) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        collectCommentsFromToken(*tk, out);
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      collectCommentsFromNode(*sub, out);
    }
  }
}

// Lightweight Wadler-Lindig Doc IR supporting Text, HardLine, SoftLine, Indent, and Group.
struct DocArena {
  enum class Kind { Text, HardLine, SoftLine, SoftBreak, Indent, Group, Concat };

  struct Node {
    Kind kind = Kind::Concat;
    std::string text;
    int indentDelta = 0;
    std::vector<int> children;
  };

  std::vector<Node> nodes;

  int text(std::string s) {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::Text;
    n.text = std::move(s);
    nodes.push_back(std::move(n));
    return id;
  }

  int hardLine() {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::HardLine;
    nodes.push_back(std::move(n));
    return id;
  }

  int softLine() {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::SoftLine;
    nodes.push_back(std::move(n));
    return id;
  }

  int softBreak() {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::SoftBreak;
    nodes.push_back(std::move(n));
    return id;
  }

  int indent(int delta, int child) {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::Indent;
    n.indentDelta = delta;
    n.children.push_back(child);
    nodes.push_back(std::move(n));
    return id;
  }

  int group(int child) {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::Group;
    n.children.push_back(child);
    nodes.push_back(std::move(n));
    return id;
  }

  int concat(std::vector<int> children) {
    const int id = static_cast<int>(nodes.size());
    Node n;
    n.kind = Kind::Concat;
    n.children = std::move(children);
    nodes.push_back(std::move(n));
    return id;
  }
};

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
  const int maxWidth = static_cast<int>(std::clamp<unsigned>(style.columnLimit, 40, 400));
  const int indentStep = static_cast<int>(std::clamp<unsigned>(style.indentWidth, 1, 16));
  int col = 0;

  auto appendIndent = [&](int level) {
    if (level <= 0) return;
    if (style.useTabs) {
      out.append(static_cast<std::size_t>(level), '\t');
      col += level * indentStep;
    } else {
      const int spaces = level * indentStep;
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

std::string formatTokenSpelling(const GreenToken &tok, KeywordCase kwCase) {
  if (tok.tokenKind != TokenKind::Word) {
    return tok.text;
  }
  const std::string up = upperAscii(tok.text);
  if (!isSqlKeywordUpper(up)) {
    return tok.text;
  }
  switch (kwCase) {
  case KeywordCase::Upper: return up;
  case KeywordCase::Lower: return lowerAscii(tok.text);
  case KeywordCase::Preserve:
  default: return tok.text;
  }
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
    return true;
  }
  if (up == "LIMIT" || up == "OFFSET" || up == "FETCH") {
    return ft.parentKind != SyntaxKind::OverClause;
  }
  if (up == "UNION" || up == "INTERSECT" || up == "EXCEPT") {
    return true;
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
    // Allow WITH cte AS (SELECT ...) inline for initial SELECT inside paren group at depth 1?
    // Breaking WITH CTE's inner SELECT reads much cleaner unless single-line; breaking always on SELECT keeps formatting predictable & idempotent.
    if (up == "SELECT" && tokens[idx - 1].token->text == "(" && parenDepth == 1 &&
        !tokens[idx].insideSubquery) {
      return false;
    }
    return true;
  }
  if (style.breakBeforeBooleanOperators && parenDepth == 0 && !betweenPending &&
      (up == "AND" || up == "OR") && prevUp != "WHEN") {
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
      return false;
    }
    if (prev->tokenKind == TokenKind::Identifier) return false;
    if (prev->text == ",") return style.spaceAfterComma;
    if (prev->text == ")" || prev->text == "]") return true;
    if (isBinaryOpSymbol(prev->text)) return style.spacesAroundOperators;
    return false;
  }
  if (prev->text == ",") {
    return style.spaceAfterComma;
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
  return true;
}

CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth);

int formatHealthyStatement(Dialect dialect,
                           const GreenNode &stmtNode,
                           const FormatStyle &style,
                           const FormatOptions &options,
                           unsigned depth,
                           DocArena &arena,
                           std::vector<int> &leadingFileParts) {
  std::vector<FlatToken> tokens;
  collectFlatTokens(stmtNode, SyntaxKind::Statement, false, tokens);
  if (tokens.empty()) {
    return arena.text("");
  }

  const bool isCreateDdl = isCreateDdlHeader(tokens);
  const bool isRoutineStmt = isRoutineCreateHeader(tokens);
  const std::string routineLang = isRoutineStmt ? routineLanguageLower(tokens) : std::string{};
  const bool formatDollarBody =
      style.formatRoutineBodies && depth < 4 && !isNonSqlRoutineLanguage(routineLang);

  // Detect standalone procedural block (e.g. DECLARE ... BEGIN ... END; or BEGIN ... END;)
  bool hasProceduralRoot = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].token->tokenKind == TokenKind::Word) {
      const std::string w = upperAscii(tokens[i].token->text);
      if (w == "DECLARE" || (w == "BEGIN" && isProceduralBlockStart(tokens, i))) {
        hasProceduralRoot = true;
        break;
      }
    }
  }

  std::vector<int> docs;
  bool atLineStart = true;
  bool firstTokenPending = true;
  int parenDepth = 0;
  int typeModParenDepth = -1;
  bool betweenPending = false;
  int caseDepth = 0;
  int blockDepth = 0;
  bool inDeclareSection = false;
  bool sawBodyCloseParen = false;

  auto emitCommentTrivia = [&](const GreenTrivia &tr,
                               bool isLeading,
                               std::size_t idxInTrivia,
                               const std::vector<GreenTrivia> &allTrivia,
                               bool beforeFirstToken) {
    if (tr.kind == SyntaxKind::LineCommentTrivia) {
      if (!atLineStart) {
        docs.push_back(arena.text(" "));
      }
      if (beforeFirstToken) {
        leadingFileParts.push_back(arena.text(tr.text));
        leadingFileParts.push_back(arena.hardLine());
      } else {
        docs.push_back(arena.text(tr.text));
        docs.push_back(arena.hardLine());
      }
      atLineStart = true;
      return;
    }
    if (tr.kind == SyntaxKind::BlockCommentTrivia) {
      bool hasNewlineAfter = false;
      for (std::size_t j = idxInTrivia + 1; j < allTrivia.size(); ++j) {
        if (allTrivia[j].kind == SyntaxKind::NewlineTrivia) {
          hasNewlineAfter = true;
          break;
        }
        if (allTrivia[j].kind != SyntaxKind::WhitespaceTrivia) break;
      }
      if (beforeFirstToken) {
        leadingFileParts.push_back(arena.text(tr.text));
        if (hasNewlineAfter) {
          leadingFileParts.push_back(arena.hardLine());
          atLineStart = true;
        } else {
          leadingFileParts.push_back(arena.text(" "));
          atLineStart = false;
        }
        return;
      }
      if (!atLineStart) {
        docs.push_back(arena.text(" "));
      }
      docs.push_back(arena.text(tr.text));
      if (hasNewlineAfter && !isLeading) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (hasNewlineAfter) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else {
        atLineStart = false;
      }
    }
  };

  // Emit leading comments of first token at base indent before opening the statement body.
  if (!tokens.empty()) {
    const auto &lead = tokens[0].token->leadingTrivia;
    for (std::size_t j = 0; j < lead.size(); ++j) {
      if (lead[j].kind == SyntaxKind::LineCommentTrivia ||
          lead[j].kind == SyntaxKind::BlockCommentTrivia) {
        emitCommentTrivia(lead[j], true, j, lead, /*beforeFirstToken=*/true);
      }
    }
  }

  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const GreenToken *tok = tokens[i].token;
    const std::string up =
        tok->tokenKind == TokenKind::Word ? upperAscii(tok->text) : std::string{};
    const bool isLeadingCommaTarget =
        style.commaPosition == compiler::CommaPosition::Leading &&
        tok->text == "," &&
        typeModParenDepth < 0 &&
        (tokens[i].parentKind == SyntaxKind::SelectItemList ||
         tokens[i].parentKind == SyntaxKind::ColumnDefList ||
         tokens[i].parentKind == SyntaxKind::SetClause);
    const bool isEmptyParenOpen =
        isOpenParen(tok->text) && i + 1 < tokens.size() && isCloseParen(tokens[i + 1].token->text);
    const bool isEmptyParenClose =
        isCloseParen(tok->text) && i > 0 && isOpenParen(tokens[i - 1].token->text);
    const bool breakVerticalDdl =
        style.ddlColumns == compiler::ListLayout::Vertical && i > 0 &&
        typeModParenDepth < 0 && !isEmptyParenOpen && !isEmptyParenClose &&
        ((tokens[i - 1].token->text == "(" && tokens[i].parentKind == SyntaxKind::ColumnDefList &&
          !isCloseParen(tok->text)) ||
         (isCloseParen(tok->text) && tokens[i - 1].parentKind == SyntaxKind::ColumnDefList &&
          tokens[i - 1].token->text != "("));
    const bool isProceduralEnd =
        hasProceduralRoot && up == "END" && caseDepth == 0 && blockDepth > 0;
    const bool isProceduralClauseBreak =
        hasProceduralRoot && i > 0 && parenDepth == 0 &&
        (up == "BEGIN" || up == "DECLARE" || up == "EXCEPTION" || up == "ELSIF" ||
         (up == "ELSE" && caseDepth == 0 && blockDepth > 0) ||
         isProceduralEnd);
    const bool breakAfterInternalSemi =
        hasProceduralRoot && i > 0 && tokens[i - 1].token->kind == SyntaxKind::Semicolon &&
        parenDepth == 0 && (blockDepth > 0 || inDeclareSection);
    const bool isDdlOptionBreak =
        isCreateDdl && i > 0 && parenDepth == 0 &&
        (sawBodyCloseParen || (tokens.size() >= 2 && tokens[1].token->tokenKind == TokenKind::Word &&
                               upperAscii(tokens[1].token->text) == "SEQUENCE")) &&
        isDdlOptionLead(tokens, i);
    const bool breakCaseBranch =
        style.indentCaseBranches && caseDepth > 0 &&
        (up == "WHEN" || up == "ELSE" || up == "END");

    // Leading comments on subsequent tokens
    bool hadLeadingComment = false;
    if (i > 0) {
      for (std::size_t j = 0; j < tok->leadingTrivia.size(); ++j) {
        const auto &tr = tok->leadingTrivia[j];
        if (tr.kind == SyntaxKind::LineCommentTrivia ||
            tr.kind == SyntaxKind::BlockCommentTrivia) {
          hadLeadingComment = true;
          emitCommentTrivia(tr, true, j, tok->leadingTrivia, false);
        }
      }
    }

    if (isCloseParen(tok->text) && parenDepth > 0) {
      --parenDepth;
      if (typeModParenDepth == parenDepth) typeModParenDepth = -1;
      if (isCreateDdl && parenDepth == 0) sawBodyCloseParen = true;
    }
    if (up == "END") {
      if (caseDepth > 0) {
        --caseDepth;
      } else if (isProceduralEnd && blockDepth > 0) {
        // Consume matching END IF / END LOOP / END WHILE / END REPEAT without double decrement.
        --blockDepth;
      }
    }

    if (i > 0) {
      if (!atLineStart && isDdlOptionBreak) {
        if (style.ddlOptions == compiler::ListLayout::Vertical) {
          docs.push_back(arena.indent(1, arena.hardLine()));
          atLineStart = true;
        } else if (style.ddlOptions == compiler::ListLayout::Fit) {
          docs.push_back(arena.indent(1, arena.softLine()));
          atLineStart = false;
        } else if (needsSpaceBetween(tokens, i - 1, i, style)) {
          docs.push_back(arena.text(" "));
        }
      } else if (!atLineStart &&
          (breakVerticalDdl || breakCaseBranch || isProceduralClauseBreak || breakAfterInternalSemi ||
           shouldBreakBeforeToken(tokens, i, parenDepth, betweenPending, style))) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (!atLineStart && isLeadingCommaTarget) {
        const bool forceHard =
            (tokens[i].parentKind == SyntaxKind::ColumnDefList &&
             style.ddlColumns == compiler::ListLayout::Vertical) ||
            (tokens[i].parentKind == SyntaxKind::SelectItemList &&
             style.selectList == compiler::ListLayout::Vertical);
        docs.push_back(forceHard ? arena.hardLine() : arena.softLine());
        atLineStart = true;
      } else if (atLineStart) {
        // Already at new line (from trailing LineCommentTrivia or clause break)
      } else if (hadLeadingComment) {
        // Inline block comment just before tok needs a single space before tok unless paren/comma
        if (tok->text != "," && tok->kind != SyntaxKind::Semicolon && !isCloseParen(tok->text)) {
          docs.push_back(arena.text(" "));
        }
      } else if (needsSpaceBetween(tokens, i - 1, i, style)) {
        if (typeModParenDepth < 0 && tokens[i - 1].token->text == "," &&
            style.commaPosition != compiler::CommaPosition::Leading &&
            (tokens[i].parentKind == SyntaxKind::SelectItemList ||
             tokens[i].parentKind == SyntaxKind::ColumnDefList ||
             tokens[i].parentKind == SyntaxKind::SetClause)) {
          const bool forceHard =
              (tokens[i].parentKind == SyntaxKind::ColumnDefList &&
               style.ddlColumns == compiler::ListLayout::Vertical) ||
              (tokens[i].parentKind == SyntaxKind::SelectItemList &&
               style.selectList == compiler::ListLayout::Vertical);
          docs.push_back(forceHard ? arena.hardLine() : arena.softLine());
        } else {
          docs.push_back(arena.text(" "));
        }
      }
    }

    // Track BETWEEN ... AND so the BETWEEN's AND stays inline
    if (up == "BETWEEN") {
      betweenPending = true;
    } else if (betweenPending && up == "AND") {
      betweenPending = false;
    } else if (up == "SELECT" || up == "WHERE" || up == "HAVING" || up == "OR" ||
               up == "GROUP" || up == "ORDER" || up == "LIMIT") {
      betweenPending = false;
    }

    // Determine indentation adjustments for clauses / CASE / procedural blocks / continuations
    int lineIndent = 0;
    if (atLineStart && !firstTokenPending) {
      if (isProceduralEnd || up == "BEGIN" || up == "DECLARE" || up == "EXCEPTION" ||
          (isProceduralClauseBreak && (up == "ELSIF" || up == "ELSE"))) {
        lineIndent = std::max(0, blockDepth - (up == "ELSIF" || up == "ELSE" ? 1 : 0));
      } else if (inDeclareSection || (hasProceduralRoot && blockDepth > 0)) {
        lineIndent = inDeclareSection ? 1 : blockDepth;
      } else if (breakCaseBranch) {
        lineIndent = parenDepth + caseDepth + (up == "END" ? 0 : 1);
      } else if (isLeadingCommaTarget) {
        lineIndent = parenDepth + (parenDepth == 0 ? 1 : 0);
      } else if (style.indentSubqueries && parenDepth > 0) {
        lineIndent = parenDepth;
      } else if (up == "AND" || up == "OR") {
        lineIndent = 1;
      } else if (tok->tokenKind == TokenKind::Word && isMajorClauseLead(tokens, i, style)) {
        lineIndent = 0;
      } else {
        lineIndent = 1;
      }
    }

    std::string spelled = formatTokenSpelling(*tok, style.keywordCase);
    if (formatDollarBody && tok->tokenKind == TokenKind::String) {
      std::string_view delim, body;
      if (isDollarQuotedToken(spelled, delim, body) && !body.empty()) {
        FormatStyle innerStyle = style;
        innerStyle.finalNewline = false;
        const auto innerFmt = formatSqlCstPreservingTriviaImpl(
            dialect, body, innerStyle, options, nullptr, depth + 1);
        if (innerFmt.ok && !innerFmt.sql.empty() && innerFmt.verbatimErrorStatements == 0) {
          std::string rebuilt;
          rebuilt.reserve(delim.size() * 2 + innerFmt.sql.size() + 2);
          rebuilt.append(delim);
          rebuilt.push_back('\n');
          rebuilt.append(innerFmt.sql);
          if (innerFmt.sql.back() != '\n') rebuilt.push_back('\n');
          rebuilt.append(delim);
          spelled = std::move(rebuilt);
        }
      }
    }
    if (atLineStart && lineIndent > 0 && !docs.empty() &&
        arena.nodes[docs.back()].kind == DocArena::Kind::HardLine) {
      docs.back() = arena.indent(lineIndent, arena.hardLine());
    } else if (lineIndent > 0 && !docs.empty() &&
               arena.nodes[docs.back()].kind == DocArena::Kind::SoftLine) {
      docs.back() = arena.indent(lineIndent, arena.softLine());
    }

    docs.push_back(arena.text(std::move(spelled)));
    atLineStart = false;
    firstTokenPending = false;

    if (up == "DECLARE" && hasProceduralRoot) {
      inDeclareSection = true;
    } else if (up == "BEGIN" && hasProceduralRoot && isProceduralBlockStart(tokens, i)) {
      inDeclareSection = false;
      ++blockDepth;
    } else if (hasProceduralRoot && blockDepth > 0 &&
               (up == "IF" || up == "LOOP" || up == "WHILE" || up == "REPEAT" || up == "TRY")) {
      const std::string prevW =
          i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word
              ? upperAscii(tokens[i - 1].token->text)
              : std::string{};
      if (prevW != "END" && prevW != "ELSIF") {
        ++blockDepth;
      }
    }
    if (up == "CASE") {
      ++caseDepth;
    }
    if (isOpenParen(tok->text)) {
      if (typeModParenDepth < 0 && i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word &&
          isSqlTypeKeywordUpper(upperAscii(tokens[i - 1].token->text))) {
        typeModParenDepth = parenDepth;
      }
      ++parenDepth;
    }

    // Trailing comments attached to this token
    for (std::size_t j = 0; j < tok->trailingTrivia.size(); ++j) {
      const auto &tr = tok->trailingTrivia[j];
      if (tr.kind == SyntaxKind::LineCommentTrivia ||
          tr.kind == SyntaxKind::BlockCommentTrivia) {
        emitCommentTrivia(tr, false, j, tok->trailingTrivia, false);
      }
    }
  }

  // Wrap each HardLine-delimited segment in its own Group so SoftLine inside
  // a clause (e.g. short SELECT a, b) stays flat when it fits within columnLimit,
  // instead of breaking unconditionally whenever the statement has multiple clauses.
  std::vector<int> segments;
  std::vector<int> currentSeg;
  auto flushSeg = [&] {
    if (currentSeg.empty()) return;
    if (currentSeg.size() == 1)
      segments.push_back(currentSeg.front());
    else
      segments.push_back(arena.group(arena.concat(std::move(currentSeg))));
    currentSeg.clear();
  };
  for (int docId : docs) {
    const auto &nd = arena.nodes[docId];
    const bool isHardBreak =
        nd.kind == DocArena::Kind::HardLine ||
        (nd.kind == DocArena::Kind::Indent && nd.children.size() == 1 &&
         arena.nodes[nd.children.front()].kind == DocArena::Kind::HardLine);
    if (isHardBreak) {
      flushSeg();
      segments.push_back(docId);
    } else {
      currentSeg.push_back(docId);
    }
  }
  flushSeg();
  return arena.concat(std::move(segments));
}

bool verifyLosslessOutput(Dialect dialect,
                          std::string_view input,
                          std::string_view output,
                          const GreenNode &inputRoot,
                          const FormatOptions &options,
                          std::size_t &commentCountOut,
                          std::string &errorOut) {
  std::vector<std::string_view> inputComments;
  collectCommentsFromNode(inputRoot, inputComments);
  commentCountOut = inputComments.size();

  // 1. Exact sequential preservation of every comment trivia
  std::size_t cursor = 0;
  for (const auto &cmt : inputComments) {
    const std::size_t found = output.find(cmt, cursor);
    if (found == std::string_view::npos) {
      errorOut = "CST formatter safety check failed: comment was altered or dropped";
      return false;
    }
    cursor = found + cmt.size();
  }

  // 2. Non-comment lexical token parity check
  compiler::Compilation inComp(dialect, std::string(input), options.language, "<cst-in>");
  compiler::lex(inComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  compiler::Compilation outComp(dialect, std::string(output), options.language, "<cst-out>");
  compiler::lex(outComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  auto extractCodeTokens = [](const std::vector<compiler::Token> &toks) {
    std::vector<const compiler::Token *> res;
    res.reserve(toks.size());
    for (const auto &t : toks) {
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) {
        res.push_back(&t);
      }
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
    if (inCode[i]->kind == TokenKind::Word) {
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
    Dialect dialect,
    std::string_view input,
    std::string_view output,
    const FormatOptions &options) {
  compiler::Compilation inComp(dialect, std::string(input), options.language, "<cst-map-in>");
  compiler::lex(inComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  compiler::Compilation outComp(dialect, std::string(output), options.language, "<cst-map-out>");
  compiler::lex(outComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  auto codeTokens = [](const std::vector<compiler::Token> &toks) {
    std::vector<const compiler::Token *> res;
    res.reserve(toks.size());
    for (const auto &t : toks) {
      if (t.kind != TokenKind::End) res.push_back(&t);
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

CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth) {
  CstFormatResult res;
  if (depth > 4) {
    res.error = "Routine body formatting recursion limit exceeded";
    return res;
  }
  if (source.empty()) {
    res.ok = true;
    return res;
  }

  GreenNodeCache localCache;
  GreenNodeCache *useCache = cache ? cache : &localCache;
  const CstParseResult parsed =
      parseSqlCst(dialect, source, options.language, useCache, /*preferMainParserEvents=*/true);
  if (!parsed.green || parsed.green->kind != SyntaxKind::Script) {
    res.error = "Failed to build SQL CST";
    return res;
  }

  std::string_view eol = "\n";
  if (style.lineEnding == LineEnding::CRLF) {
    eol = "\r\n";
  } else if (style.lineEnding == LineEnding::Preserve &&
             source.find("\r\n") != std::string_view::npos) {
    eol = "\r\n";
  }

  std::vector<const GreenNode *> statements;
  std::vector<const GreenToken *> eofTokens;
  for (const auto &ch : parsed.green->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub && sub->kind == SyntaxKind::Statement) {
        statements.push_back(sub.get());
      }
    } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
      if (tk && tk->kind == SyntaxKind::EndOfFile) {
        eofTokens.push_back(tk.get());
      }
    }
  }

  std::vector<std::string> renderedChunks;
  renderedChunks.reserve(statements.size() + 1);

  for (const GreenNode *stmt : statements) {
    if (options.shouldStop && options.shouldStop()) {
      res.error = "Formatting cancelled or timed out";
      return res;
    }

    if (containsErrorNodeOrFlag(*stmt)) {
      std::string verbatim = trimOuterWhitespacePreservingComments(stmt->toText());
      if (!verbatim.empty()) {
        renderedChunks.push_back(std::move(verbatim));
        ++res.verbatimErrorStatements;
      }
      continue;
    }

    DocArena arena;
    std::vector<int> leadingParts;
    const int bodyDoc =
        formatHealthyStatement(dialect, *stmt, style, options, depth, arena, leadingParts);
    std::string chunk;
    if (!leadingParts.empty()) {
      chunk += renderDoc(arena, arena.concat(std::move(leadingParts)), style, eol);
    }
    chunk += renderDoc(arena, bodyDoc, style, eol);
    while (!chunk.empty() && (chunk.back() == '\n' || chunk.back() == '\r')) {
      chunk.pop_back();
    }
    if (!chunk.empty()) {
      renderedChunks.push_back(std::move(chunk));
      ++res.formattedStatements;
    }
  }

  // Trailing file-level comments attached to EndOfFile (leading or trailing trivia)
  std::string trailingComments;
  auto appendEofComments = [&](const std::vector<GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind == SyntaxKind::LineCommentTrivia ||
          tr.kind == SyntaxKind::BlockCommentTrivia) {
        if (!trailingComments.empty()) trailingComments += eol;
        trailingComments += tr.text;
      }
    }
  };
  for (const GreenToken *eof : eofTokens) {
    appendEofComments(eof->leadingTrivia);
    appendEofComments(eof->trailingTrivia);
  }
  if (!trailingComments.empty()) {
    renderedChunks.push_back(std::move(trailingComments));
  }

  std::string assembled;
  assembled.reserve(source.size() + 64);
  const unsigned blankBetween = std::min<unsigned>(style.blankLinesBetweenStatements, 2);
  for (std::size_t i = 0; i < renderedChunks.size(); ++i) {
    if (i > 0) {
      assembled += eol;
      // Avoid inserting extra blank lines if previous chunk already ended inside a line comment
      const bool isTrailingCommentBlock =
          (!trailingComments.empty() && i + 1 == renderedChunks.size());
      const unsigned blanks = isTrailingCommentBlock ? 0 : blankBetween;
      for (unsigned b = 0; b < blanks; ++b) {
        assembled += eol;
      }
    }
    assembled += renderedChunks[i];
  }
  if (style.finalNewline && !assembled.empty()) {
    assembled += eol;
  }

  if (assembled.size() > options.maxOutputBytes) {
    res.error = "Formatted output exceeded maxOutputBytes limit";
    return res;
  }

  std::size_t commentCount = 0;
  std::string verifyErr;
  if (!verifyLosslessOutput(dialect, source, assembled, *parsed.green, options, commentCount,
                            verifyErr)) {
    res.error = std::move(verifyErr);
    return res;
  }

  res.ok = true;
  res.sql = std::move(assembled);
  res.preservedComments = commentCount;
  return res;
}

} // namespace

CstFormatResult formatSqlCstPreservingTrivia(Dialect dialect,
                                             std::string_view source,
                                             const FormatStyle &style,
                                             const FormatOptions &options,
                                             GreenNodeCache *cache) {
  return formatSqlCstPreservingTriviaImpl(dialect, source, style, options, cache, 0);
}

compiler::FormatResult formatSqlPreferred(Dialect dialect,
                                          std::string source,
                                          const FormatStyle &style,
                                          FormatOptions options,
                                          GreenNodeCache *cache) {
  const auto cstFmt =
      formatSqlCstPreservingTrivia(dialect, source, style, options, cache);
  if (cstFmt.ok &&
      !(cstFmt.formattedStatements == 0 && cstFmt.verbatimErrorStatements > 0)) {
    compiler::FormatResult out;
    out.mapping = buildCstTokenMapping(dialect, source, cstFmt.sql, options);
    out.sql = cstFmt.sql;
    out.syntaxSupported = true;
    return out;
  }
  return compiler::formatSql(dialect, std::move(source), style, std::move(options));
}

compiler::FormatResult formatSqlRangePreferred(Dialect dialect,
                                               std::string source,
                                               compiler::SourceRange range,
                                               const FormatStyle &style,
                                               FormatOptions options,
                                               GreenNodeCache *cache) {
  const auto cstRes =
      formatStatementRangePreservingTrivia(dialect, source, range, style, options, cache);
  if (cstRes.ok) {
    compiler::FormatResult out;
    out.mapping = buildCstTokenMapping(dialect, source, cstRes.newText, options);
    out.sql = cstRes.newText;
    out.syntaxSupported = true;
    return out;
  }
  return compiler::formatSqlRange(dialect, std::move(source), range, style, std::move(options));
}

} // namespace quesail::sql::cst
