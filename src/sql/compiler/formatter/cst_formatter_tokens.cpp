// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_formatter_tokens.hpp"
#include "cst_formatter_postprocess.hpp"
#include <cctype>
#include <unordered_set>

namespace quesail::sql::cst::fmt_tokens {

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
      "ASC",       "BEGIN",      "BETWEEN",   "BULK",      "BY",         "CACHE",
      "CALL",      "CASCADE",    "CASE",      "CAST",      "CHARSET",    "CHECK",
      "CLOSE",     "COALESCE",   "COLLATE",   "COLLECT",   "COLUMN",     "COMMIT",
      "COMPRESSION","CONSTRAINT","CONNECT",   "CONNECT_BY_ISCYCLE", "CONNECT_BY_ISLEAF",
      "CONNECT_BY_ROOT", "CREATE","CROSS",    "CURRENT",   "CURSOR",     "CYCLE",
      "DATABASE",  "DECLARE",    "DEFAULT",   "DELETE",    "DESC",       "DISTINCT",
      "DO",        "DROP",       "ELSE",      "ELSIF",     "END",        "ENGINE",
      "ESCAPE",    "EXCEPT",     "EXCEPTION", "EXCLUDE",   "EXEC",      "EXECUTE",    "EXISTS",
      "EXPLAIN",   "FALSE",      "FETCH",     "FILTER",    "FIRST",      "FOLLOWING", "FOR",
      "FOREIGN",   "FROM",       "FULL",      "FUNCTION",  "GLOBAL",     "GRANT",
      "GROUP",     "HAVING",     "IF",        "ILIKE",     "IMMEDIATE",  "IN",
      "INCREMENT", "INDEX",      "INHERIT",   "INNER",     "INSERT",    "INTERSECT",  "INTO",
      "IS",        "JOIN",       "KEY",       "LAST",      "LATERAL",    "LEFT",
      "LIKE",      "LIMIT",      "LOCAL",     "LOOP",      "MATCHED",    "MATERIALIZED",
      "MAXVALUE",  "MERGE",      "MINVALUE",  "NATURAL",   "NEXT",       "NOCYCLE",
      "NOT",       "NULL",       "NULLIF",    "NULLS",     "OFFSET",     "ON",
      "ONLY",      "OPEN",       "OR",        "ORDER",     "ORGANIZATION","OUTER",
      "OUTPUT",    "OVER",      "OVERLAPS",  "PARTITION", "PERCENT",   "PRECEDING",  "PRIMARY",    "PRIOR",
      "PROCEDURE", "PROPERTIES", "QUALIFY",   "RAISE",     "RANGE",      "RECURSIVE",
      "REFERENCES","REPLACE",    "RETURNING", "RETURNS",   "RIGHT",      "ROLLBACK",
      "ROW",       "ROW_FORMAT", "ROWS",      "SCHEMA",    "SELECT",     "SEQUENCE",
      "SET",       "SHOW",       "SIBLINGS",  "SOME",      "START",      "STORAGE",
      "TABLE",     "TABLESPACE", "TEMP",      "TEMPORARY", "THEN",       "TOP",
      "TRUNCATE",  "TRUE",       "TRY",       "UNBOUNDED", "UNION",      "UNIQUE",
      "UPDATE",    "USE",        "USING",     "VALUES",    "VIEW",       "WHEN",
      "WHERE",     "WHILE",      "WINDOW",    "WITH",      "WITHOUT"};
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

bool isExpressionParenPrefixUpper(std::string_view up) {
  static const std::unordered_set<std::string_view> kPrefixes{
      "ALL",       "AND",       "ANY",      "AS",       "BETWEEN",
      "BY",        "CASE",      "CHECK",    "COPY",     "CURRENT",
      "DELETE",    "DISTINCT",  "ELSE",     "EXCEPT",   "EXISTS",
      "EXPLAIN",   "FETCH",     "FILTER",   "FOLLOWING","FOR",
      "FROM",      "GROUP",     "GROUPS",   "HAVING",   "ILIKE",
      "IN",        "INTERSECT", "INTO",     "IS",       "JOIN",
      "LATERAL",   "LIKE",      "LIMIT",    "LOCAL",    "MATERIALIZED",
      "NOT",       "OFFSET",    "ON",       "OR",       "ORDER",
      "OVER",      "OVERLAPS",  "PARTITION", "PRECEDING","RANGE",    "RECURSIVE",
      "RETURNING", "ROWS",      "SELECT",   "SET",      "SIMILAR",
      "SOME",      "STRICT",    "TABLE",    "THEN",     "UNBOUNDED",
      "UNION",     "USING",     "VACUUM",   "VALUES",   "WHEN",
      "WHERE",     "WITH",      "WITHIN"};
  return kPrefixes.count(up) != 0;
}

bool isBinaryOpSymbol(std::string_view s) {
  return s == "=" || s == "<>" || s == "!=" || s == "<" || s == "<=" ||
         s == ">" || s == ">=" || s == "+" || s == "-" || s == "/" ||
         s == "%" || s == "||" || s == ":=" || s == "=>" || s == "~" ||
         s == "!~" || s == "~*" || s == "!~*" || s == "->>" || s == "->";
}

bool isOpenParen(std::string_view s) { return s == "(" || s == "[" || s == "{"; }
bool isCloseParen(std::string_view s) { return s == ")" || s == "]" || s == "}"; }

bool isPlSqlPercentAttributeUpper(std::string_view up) {
  return up == "TYPE" || up == "ROWTYPE" || up == "NOTFOUND" || up == "FOUND" ||
         up == "ISOPEN" || up == "ROWCOUNT" || up == "BULK_ROWCOUNT" ||
         up == "BULK_EXCEPTIONS";
}

bool isValueLikeAtom(const TokenAtom &atom) {
  if (atom.kind == AtomKind::QuotedIdent || atom.kind == AtomKind::Number ||
      atom.kind == AtomKind::String || atom.kind == AtomKind::Template ||
      atom.kind == AtomKind::Other) {
    return true;
  }
  if (atom.kind == AtomKind::Word) {
    return !isSqlKeywordUpper(atom.upper) || atom.upper == "NULL" ||
           atom.upper == "TRUE" || atom.upper == "FALSE" ||
           atom.upper == "END" || atom.upper == "CURRENT_TIMESTAMP" ||
           atom.upper == "CURRENT_DATE";
  }
  return atom.text == ")" || atom.text == "]" || atom.text == "*";
}

bool isUnarySignContext(std::string_view text, const TokenAtom *prevNonComment) {
  if (text != "-" && text != "+") return false;
  if (!prevNonComment) return true;
  if (prevNonComment->kind == AtomKind::Symbol) {
    return !isCloseParen(prevNonComment->text);
  }
  if (prevNonComment->kind == AtomKind::Word &&
      isSqlKeywordUpper(prevNonComment->upper)) {
    return prevNonComment->upper != "NULL" && prevNonComment->upper != "TRUE" &&
           prevNonComment->upper != "FALSE" && prevNonComment->upper != "END";
  }
  return false;
}

bool isPrefixedStringLiteral(std::string_view prevUpper,
                             bool prevIsWord,
                             bool curIsString,
                             bool originallyAdjacent) {
  if (!prevIsWord || !curIsString || !originallyAdjacent || prevUpper.size() != 1)
    return false;
  const char ch = prevUpper[0];
  return ch == 'X' || ch == 'B' || ch == 'N' || ch == 'E' || ch == 'Q';
}

bool isSplitHexOrBinaryLiteral(std::string_view prevText,
                               bool prevIsNumber,
                               std::string_view curText,
                               bool curIsWord,
                               bool originallyAdjacent) {
  if (!prevIsNumber || prevText != "0" || !curIsWord || !originallyAdjacent ||
      curText.size() < 2)
    return false;
  const char pfx = curText[0];
  if (pfx == 'x' || pfx == 'X') {
    for (std::size_t k = 1; k < curText.size(); ++k) {
      if (!std::isxdigit(static_cast<unsigned char>(curText[k])) && curText[k] != '_')
        return false;
    }
    return true;
  }
  if (pfx == 'b' || pfx == 'B') {
    for (std::size_t k = 1; k < curText.size(); ++k) {
      if (curText[k] != '0' && curText[k] != '1' && curText[k] != '_')
        return false;
    }
    return true;
  }
  return false;
}

bool isFunctionCallKeywordUpper(std::string_view up) {
  return up == "COUNT" || up == "COALESCE" || up == "NULLIF" ||
         up == "CAST" || up == "EXTRACT" || up == "REPLACE" ||
         up == "LEFT" || up == "RIGHT" || up == "IF" || up == "CHAR";
}

bool isNonPredicateOr(std::string_view prevUpper,
                      std::string_view nextUpper,
                      bool inTriggerHeader) {
  if (prevUpper == "CREATE" || prevUpper == "INSERT") return true;
  if (inTriggerHeader &&
      (nextUpper == "INSERT" || nextUpper == "UPDATE" ||
       nextUpper == "DELETE" || nextUpper == "TRUNCATE")) {
    return true;
  }
  return false;
}

bool isTriggerHeaderBreakWord(std::string_view up,
                              std::string_view prevUpper,
                              std::string_view nextUpper,
                              bool isEventTrigger) {
  if (up == "BEFORE" || up == "AFTER" || up == "FROM" || up == "REFERENCING" || up == "WHEN")
    return true;
  if (up == "INSTEAD" && nextUpper == "OF") return true;
  if (isEventTrigger && up == "ON") return true;
  if (up == "NOT" && nextUpper == "DEFERRABLE") return true;
  if (up == "DEFERRABLE" && prevUpper != "NOT") return true;
  if (up == "FOR" && (nextUpper == "EACH" || nextUpper == "ROW" || nextUpper == "STATEMENT"))
    return true;
  if (up == "EXECUTE" && (nextUpper == "FUNCTION" || nextUpper == "PROCEDURE"))
    return true;
  return false;
}

bool isViewHeaderBreakWord(std::string_view up, bool nextIsOpenParen) {
  return up == "USING" || up == "TABLESPACE" || (up == "WITH" && nextIsOpenParen);
}

bool isViewBodyBoundaryAsIs(std::string_view up,
                            std::string_view nextUpper,
                            bool nextIsEnd,
                            bool nextIsOpenParen) {
  return (up == "AS" || up == "IS") &&
         (nextIsEnd || nextUpper == "SELECT" || nextUpper == "WITH" ||
          nextUpper == "VALUES" || nextUpper == "TABLE" || nextIsOpenParen);
}

bool isViewPostQueryWithData(std::string_view up,
                             std::string_view nextUpper,
                             std::string_view next2Upper) {
  return up == "WITH" && (nextUpper == "DATA" || (nextUpper == "NO" && next2Upper == "DATA"));
}

bool isSetOpWord(std::string_view up) {
  return up == "UNION" || up == "INTERSECT" || up == "EXCEPT";
}

bool isJoinStartWord(std::string_view up, std::string_view prevUp, std::string_view nextUp) {
  if ((up == "LEFT" || up == "RIGHT" || up == "INNER" || up == "FULL" ||
       up == "CROSS" || up == "NATURAL") &&
      (nextUp == "JOIN" || nextUp == "OUTER"))
    return true;
  return up == "JOIN" && prevUp != "LEFT" && prevUp != "RIGHT" && prevUp != "INNER" &&
         prevUp != "FULL" && prevUp != "CROSS" && prevUp != "NATURAL" && prevUp != "OUTER";
}

bool isDdlOptionLeadWord(std::string_view up, std::string_view prevUp, std::string_view nextUp) {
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

bool isProceduralBlockStartWord(std::string_view up, std::string_view nextUp, bool nextIsSemi) {
  if (up == "BEGIN") {
    if (nextIsSemi || nextUp.empty()) return false;
    if (nextUp == "IMMEDIATE" || nextUp == "DEFERRED" || nextUp == "EXCLUSIVE" ||
        nextUp == "WORK" || nextUp == "TRANSACTION")
      return false;
    return true;
  }
  return up == "DECLARE" || up == "IF" || up == "LOOP" || up == "WHILE" ||
         up == "REPEAT" || up == "TRY";
}

bool isAfterTableTargetKeyword(std::string_view prevUp) {
  return prevUp == "INTO" || prevUp == "TABLE" || prevUp == "UPDATE" ||
         prevUp == "FROM" || prevUp == "JOIN" || prevUp == "MERGE";
}

bool isFuncCallOpenParenBefore(std::string_view beforeParenText,
                               bool beforeParenIsWord,
                               std::string_view beforeParenUpper) {
  return beforeParenIsWord && !beforeParenText.empty() &&
         !isExpressionParenPrefixUpper(beforeParenUpper);
}

bool isCaseColumnAlignBlockedPrev(std::string_view prevText,
                                  bool prevIsFuncCallOpenParen,
                                  bool prevIsLeadingComma) {
  return prevText.empty() || prevText == "[" || prevText == "{" ||
         (prevText == "(" && prevIsFuncCallOpenParen) ||
         (prevText == "," && prevIsLeadingComma);
}

std::string formatWordCase(std::string_view text,
                           std::string_view upper,
                           bool followedByParen,
                           bool afterTableTargetKw,
                           const compiler::FormatStyle &style) {
  const bool isKw = isSqlKeywordUpper(upper);
  const bool isTy = isSqlTypeKeywordUpper(upper) && (upper != "SET" || followedByParen);
  if (followedByParen && !isTy && !afterTableTargetKw &&
      !isExpressionParenPrefixUpper(upper) &&
      (!isKw || isFunctionCallKeywordUpper(upper))) {
    const auto fc = style.functionCase != compiler::KeywordCase::Preserve
                        ? style.functionCase
                        : (isKw ? style.keywordCase : compiler::KeywordCase::Preserve);
    if (fc != compiler::KeywordCase::Preserve) return fmt_post::applyKeywordCase(text, fc);
    return isKw ? std::string(text) : fmt_post::applyKeywordCase(text, style.identifierCase);
  }
  if (isTy) {
    const auto dc = style.dataTypeCase != compiler::KeywordCase::Preserve
                        ? style.dataTypeCase
                        : style.keywordCase;
    return fmt_post::applyKeywordCase(text, dc);
  }
  if (isKw) return fmt_post::applyKeywordCase(text, style.keywordCase);
  return fmt_post::applyKeywordCase(text, style.identifierCase);
}

bool needsSpaceBetweenAtoms(const TokenAtom &prev,
                            const TokenAtom &cur,
                            const TokenAtom *nextAfterCur,
                            bool prevIsUnarySign,
                            bool curIsUnarySign,
                            bool originallyAdjacent,
                            const compiler::FormatStyle &style) {
  if (cur.kind == AtomKind::Semicolon || cur.text == "," || cur.text == ".") {
    return false;
  }
  if (prev.text == "." || prev.text == "::" || cur.text == "::") {
    return false;
  }
  // Account specs (`root`@`%`, 'admin'@'localhost', root@localhost),
  // Oracle/Informix DBLinks (emp@remote_db), CockroachDB hints (tbl@idx, tbl@{...}),
  // Snowflake stages (@stage, @~), and recovery-mode @var / @@sys.var.
  auto isAtJoinAtom = [](const TokenAtom &a) {
    if (a.kind == AtomKind::QuotedIdent || a.kind == AtomKind::String ||
        a.kind == AtomKind::Number)
      return true;
    if (a.kind == AtomKind::Word)
      return !isSqlKeywordUpper(a.upper) || a.upper == "LOCAL" || a.upper == "GLOBAL";
    return false;
  };
  if (cur.text == "@") {
    if (prev.text == "@" && originallyAdjacent) return false;
    if (isAtJoinAtom(prev) && nextAfterCur &&
        (isAtJoinAtom(*nextAfterCur) ||
         (originallyAdjacent && (nextAfterCur->text == "{" || nextAfterCur->text == "%")))) {
      if (originallyAdjacent ||
          prev.kind == AtomKind::QuotedIdent || prev.kind == AtomKind::String ||
          nextAfterCur->kind == AtomKind::QuotedIdent || nextAfterCur->kind == AtomKind::String)
        return false;
    }
  }
  if (prev.text == "@") {
    if (cur.kind == AtomKind::QuotedIdent || cur.kind == AtomKind::String)
      return false;
    if (originallyAdjacent &&
        (isAtJoinAtom(cur) || cur.text == "{" || cur.text == "%" ||
         cur.text == "@" || cur.text == "~"))
      return false;
  }
  // OLAP collection types: ARRAY<INT>, MAP<K, V>, STRUCT<id: INT>, NESTED<...>, TUPLE<...>.
  auto isCollectionKw = [](std::string_view u) {
    return u == "ARRAY" || u == "MAP" || u == "STRUCT" || u == "TUPLE" || u == "NESTED";
  };
  if (cur.text == "<" && prev.kind == AtomKind::Word && originallyAdjacent &&
      isCollectionKw(prev.upper)) {
    return false;
  }
  if (prev.text == "<" && originallyAdjacent && cur.kind == AtomKind::Word &&
      (isCollectionKw(cur.upper) || isSqlTypeKeywordUpper(cur.upper))) {
    return false;
  }
  if (cur.text == ">" && originallyAdjacent &&
      (prev.text == ">" || (prev.kind == AtomKind::Word && isSqlTypeKeywordUpper(prev.upper)))) {
    return false;
  }
  // DuckDB prefix alias (`alias: expr`) and OLAP STRUCT field (`id: INT`), keeping
  // standalone `:bind` / `:new.col` / `::` / `:=` untouched.
  if (cur.text == ":" && originallyAdjacent &&
      (prev.kind == AtomKind::Word || prev.kind == AtomKind::QuotedIdent)) {
    return false;
  }
  if (prev.text == ":" && cur.kind == AtomKind::Word && originallyAdjacent &&
      prev.upper.empty()) {
    return false;
  }
  if (isPrefixedStringLiteral(prev.upper, prev.kind == AtomKind::Word,
                              cur.kind == AtomKind::String, originallyAdjacent)) {
    return false;
  }
  if (isSplitHexOrBinaryLiteral(prev.text, prev.kind == AtomKind::Number,
                                cur.text, cur.kind == AtomKind::Word,
                                originallyAdjacent)) {
    return false;
  }
  if (cur.text == "%" && nextAfterCur && nextAfterCur->kind == AtomKind::Word &&
      isPlSqlPercentAttributeUpper(nextAfterCur->upper)) {
    return false;
  }
  if (prev.text == "%" && cur.kind == AtomKind::Word &&
      isPlSqlPercentAttributeUpper(cur.upper)) {
    return false;
  }
  if (isOpenParen(prev.text)) {
    return style.spacesInParentheses && !isCloseParen(cur.text);
  }
  if (isCloseParen(cur.text)) {
    return style.spacesInParentheses && !isOpenParen(prev.text);
  }
  if (cur.text == "(") {
    if (prev.kind == AtomKind::Word) {
      if (isExpressionParenPrefixUpper(prev.upper)) return true;
      if (isSqlKeywordUpper(prev.upper) && !isSqlTypeKeywordUpper(prev.upper) &&
          prev.upper != "CAST" && prev.upper != "COALESCE" &&
          prev.upper != "NULLIF" && prev.upper != "REPLACE" &&
          prev.upper != "INSERT") {
        return true;
      }
      if (isSqlTypeKeywordUpper(prev.upper)) return false;
      return style.spaceBeforeFunctionParen;
    }
    if (prev.kind == AtomKind::QuotedIdent) return style.spaceBeforeFunctionParen;
    if (prev.text == ",") return style.spaceAfterComma;
    if (prev.text == ")" || prev.text == "]") return true;
    if (isBinaryOpSymbol(prev.text)) return style.spacesAroundOperators;
    return false;
  }
  if (prev.text == ",") {
    return style.spaceAfterComma;
  }
  if (cur.text == "*") {
    if (prev.text == "(") return false;
    if (isValueLikeAtom(prev)) return style.spacesAroundOperators;
    return true;
  }
  if (prev.text == "*") {
    return true;
  }
  if (curIsUnarySign) {
    if (isOpenParen(prev.text)) return style.spacesInParentheses;
    if (prev.text == ",") return style.spaceAfterComma;
    return true;
  }
  if ((prev.text == "-" || prev.text == "+") && prevIsUnarySign) {
    return false;
  }
  if (isBinaryOpSymbol(cur.text) || isBinaryOpSymbol(prev.text)) {
    return style.spacesAroundOperators;
  }
  return true;
}

} // namespace quesail::sql::cst::fmt_tokens
