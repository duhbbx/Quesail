#include "frontends_mysql.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "../parser/stack_budget.hpp"
#include <charconv>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {

bool ClickHouseParser::scalarWithAhead() const {
  if (!nameToken()) return true;
  auto cteOpenAt = [&](std::size_t asPos) {
    return at("AS", asPos) &&
           (at("(", asPos + 1) ||
            (at("MATERIALIZED", asPos + 1) && at("(", asPos + 2)) ||
            (at("NOT", asPos + 1) && at("MATERIALIZED", asPos + 2) && at("(", asPos + 3)));
  };
  if (cteOpenAt(1)) return false;
  if (!at("(", 1)) return true;
  // Preserve named CTE column lists, but parse f(x) AS alias as a call.
  auto part = std::size_t{2};
  while (cursor_ + part < tokens_.size()) {
    const auto kind = tokens_[cursor_ + part].kind;
    if (kind != TokenKind::Identifier && kind != TokenKind::Word) break;
    ++part;
    if (!at(",", part)) break;
    ++part;
  }
  return !(at(")", part) && cteOpenAt(part + 1));
}

std::optional<ModelStatement> ClickHouseParser::dialectStatement() {
  if (at("OPTIMIZE")) return DialectAstParser::parseMaintenance(*this);
  if (at("DESC") || at("DESCRIBE")) return DialectAstParser::parseSession(*this);
  if (at("REPLACE") && (at("TABLE", 1) || (at("TEMPORARY", 1) && at("TABLE", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("RENAME") && (at("TABLE", 1) || at("DATABASE", 1) || at("DICTIONARY", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("GRANT") || at("REVOKE")) return DialectAstParser::parseGrantRevoke(*this);
  if (at("UPDATE")) {
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if (at("SETTINGS", off)) return DialectAstParser::parseExtendedUpdate(*this);
    }
  }
  if (at("DELETE")) {
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if ((at("ON", off) && at("CLUSTER", off + 1)) || at("SETTINGS", off))
        return DialectAstParser::parseDialectDelete(*this);
    }
  }
  if (at("TRUNCATE")) {
    if (at("TABLES", 1) || at("DATABASE", 1) || (at("ALL", 1) && at("TABLES", 2)) ||
        (at("IF", 1) && at("EXISTS", 2)) ||
        (at("TABLE", 1) && at("IF", 2) && at("EXISTS", 3)))
      return DialectAstParser::parseMaintenance(*this);
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if ((at("ON", off) && at("CLUSTER", off + 1)) || at("SYNC", off))
        return DialectAstParser::parseMaintenance(*this);
    }
  }
  if (at("DROP")) {
    if (at("ROLE", 1) || at("USER", 1))
      return DialectAstParser::parseAdminDdl(*this);
    if ((at("HYPOTHETICAL", 1) && (at("PROJECTION", 2) || at("PROJECTIONS", 2))) ||
        (at("ALL", 1) && at("HYPOTHETICAL", 2)))
      return DialectAstParser::parseAdminDdl(*this);
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if ((at("ON", off) && at("CLUSTER", off + 1)) || at("SYNC", off))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("CREATE") && at("DATABASE", 1)) {
    for (std::size_t off = 2; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if ((at("ON", off) && at("CLUSTER", off + 1)) || at("ENGINE", off))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("EXPLAIN") && (at("ESTIMATE", 1) || at("AST", 1) || at("SYNTAX", 1) || at("PLAN", 1) ||
                      at("PIPELINE", 1) || at("QUERY", 1) || at("TABLE", 1) || at("CURRENT", 1)))
    return DialectAstParser::parseDialectExplain(*this);
  if (at("SELECT") || at("WITH")) {
    bool sawSettings = false;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("SETTINGS", i)) sawSettings = true;
      else if (sawSettings && at("FORMAT", i)) return DialectAstParser::parseSession(*this);
      if ((at("FROM", i) || at("JOIN", i)) && cursor_ + i + 1 < tokens_.size()) {
        if (at("ON", i + 1)) return DialectAstParser::parseSession(*this);
        if (at("LIMIT", i + 1) &&
            (cursor_ + i + 2 >= tokens_.size() || at("ON", i + 2) || at("USING", i + 2) ||
             at("WHERE", i + 2) || at(",", i + 2) || at(";", i + 2)))
          return DialectAstParser::parseSession(*this);
      }
    }
  }
  if (at("CREATE")) {
    std::size_t off = (at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("TEMPORARY", off)) ++off;
    if (at("TABLE", off)) {
      bool sawAs = false, sawEngine = false, sawIndex = false;
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at("AS", i)) sawAs = true;
        if (at("ENGINE", i)) sawEngine = true;
        if (at("INDEX", i)) sawIndex = true;
        if ((sawEngine && at("AS", i) && (at("SELECT", i + 1) || at("WITH", i + 1))) ||
            (sawIndex && at("GRANULARITY", i)) ||
            (at("ON", i) && at("CLUSTER", i + 1)) || (at("CLONE", i) && at("AS", i + 1)) ||
            (at("AGGREGATEFUNCTION", i) && at("(", i + 1)) ||
            (at("SIMPLEAGGREGATEFUNCTION", i) && at("(", i + 1)) ||
            (at("ENGINE", i) && !at("=", i + 1)) || (at("EMPTY", i) && at("AS", i + 1)) ||
            (sawAs && at("COMMENT", i)) ||
            (at("CONSTRAINT", i) && cursor_ + i + 2 < tokens_.size() &&
             (at("ASSUME", i + 2) ||
              (at("CHECK", i + 2) && (cursor_ + i + 3 < tokens_.size() && !at("(", i + 3))) ||
              (at("CHECK", i + 2) && at("(", i + 3) && at("SELECT", i + 4)))))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if (at("INSERT") && at("INTO", 1)) {
    const std::size_t off = at("TABLE", 2) ? 3u : 2u;
    if (at("FUNCTION", off)) return DialectAstParser::parseExtendedInsert(*this);
    int pDepth = 0;
    for (std::size_t i = off; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pDepth;
      else if (at(")", i) && pDepth > 0) {
        --pDepth;
        if (pDepth == 0 && at("(", i + 1)) return DialectAstParser::parseExtendedInsert(*this);
      } else if (pDepth > 0 && at(".", i)) return DialectAstParser::parseExtendedInsert(*this);
      else if (pDepth == 0 && (at("VALUES", i) || at("SELECT", i))) {
        if (at("VALUES", i)) {
          int vd = 0;
          for (std::size_t j = i + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
            if (at("(", j)) ++vd;
            else if (at(")", j) && vd > 0 && --vd == 0 && at("(", j + 1))
              return DialectAstParser::parseExtendedInsert(*this);
          }
        }
        break;
      }
      if (at("FORMAT", i)) return DialectAstParser::parseExtendedInsert(*this);
    }
  }
  if (at("SELECT") || at("WITH")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("FROM", i) && at("{", i + 1)) ||
          (at("(", i) && at("EXPLAIN", i + 1)) ||
          (at("WITH", i) && at("TOTALS", i + 1) && (at("ORDER", i + 2) || at("HAVING", i + 2))) ||
          (at("WITH", i) && at("CUBE", i + 1)) ||
          (at("::", i) && (tokens_[cursor_ + i + 1].kind == TokenKind::Identifier || at("BOOL", i + 1))) ||
          (at("IN", i) && at("(", i + 1) && at("SELECT", i + 2) && [&] {
            int sd = 1;
            for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j) && sd > 0; ++j) {
              if (at("(", j)) ++sd;
              else if (at(")", j)) --sd;
              else if (sd == 1 && at("LIMIT", j)) return true;
            }
            return false;
          }()) ||
          ((at("ORDER", i) || at("GROUP", i)) && at("BY", i + 1) && [&] {
            for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
              if (at("AS", j)) return true;
              if (at("WITH", j) || at("INTERPOLATE", j) || at("LIMIT", j) || at("ORDER", j) ||
                  at("HAVING", j) || at("SETTINGS", j) || at("FORMAT", j) || at("(", j) || at(")", j)) break;
            }
            return false;
          }()) ||
          (at(")", i - 1) && at("GLOBAL", i) &&
           ((at("IN", i + 1) && at("(", i + 2)) || (at("NOT", i + 1) && at("IN", i + 2) && at("(", i + 3)))))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("CREATE") || at("ALTER") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("SETTINGS", off) && (at("PROFILE", off + 1) || at("PROFILES", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("PROFILE", off) || at("PROFILES", off) || at("QUOTA", off) ||
        at("USER", off) || at("ROLE", off) ||
        (at("ROW", off) && at("POLICY", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("DROP") && cursor_ + 3 < tokens_.size() && at("PROFILE", 2))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("CREATE") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("CREATE") && at("VIEW", off)) {
      if (at("IF", off + 1) && at("NOT", off + 2) && at("EXISTS", off + 3))
        return DialectAstParser::parseAdminDdl(*this);
      std::size_t i = off + 1;
      while (cursor_ + i < tokens_.size() && (at(".", i + 1))) i += 2;
      ++i;
      if (at("(", i) && cursor_ + i + 2 < tokens_.size() &&
          (tokens_[cursor_ + i + 1].kind == TokenKind::Word || tokens_[cursor_ + i + 1].kind == TokenKind::Identifier) &&
          (tokens_[cursor_ + i + 2].kind == TokenKind::Word || tokens_[cursor_ + i + 2].kind == TokenKind::Identifier))
        return DialectAstParser::parseAdminDdl(*this);
    }
    if (at("DICTIONARY", off) || at("FUNCTION", off) ||
        (at("HYPOTHETICAL", off) && (at("PROJECTION", off + 1) || at("PROJECTIONS", off + 1))) ||
        (at("MATERIALIZED", off) && at("VIEW", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CREATE") && at("VIEW", off)) {
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
        if ((at("SQL", i) && at("SECURITY", i + 1)) || (at("ON", i) && at("CLUSTER", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t off = 2; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if (off >= 2 && at("UPDATE", off)) {
        for (std::size_t k = off + 1; cursor_ + k < tokens_.size() && !at(";", k); ++k)
          if (at("WHERE", k)) return DialectAstParser::parseAdminDdl(*this);
      }
      if ((at("ON", off) && at("CLUSTER", off + 1)) ||
          (at("DELETE", off) && at("WHERE", off + 1)) ||
          (at("MODIFY", off) && (at("COMMENT", off + 1) || at("TTL", off + 1) ||
                                 at("SETTING", off + 1) || at("QUERY", off + 1) ||
                                 (at("SQL", off + 1) && at("SECURITY", off + 2)) ||
                                 (at("COLUMN", off + 1) && at("IF", off + 2) && at("EXISTS", off + 3)) ||
                                 (at("COLUMN", off + 1) && cursor_ + off + 3 < tokens_.size() &&
                                  (at("DEFAULT", off + 3) || at("ALIAS", off + 3) ||
                                   at("MATERIALIZED", off + 3) || at("EPHEMERAL", off + 3))) ||
                                 (at("ORDER", off + 1) && at("BY", off + 2)))) ||
          (at("COMMENT", off) && at("COLUMN", off + 1)) ||
          ((at("ADD", off) || at("MODIFY", off) || at("DROP", off)) && at("COLUMN", off + 1) && at(".", off + 3)) ||
          (at("ADD", off) && at("COLUMN", off + 1) && at("IF", off + 2) && at("NOT", off + 3) && at("EXISTS", off + 4)) ||
          (at("ADD", off) && at("ALIAS", off + 1)) ||
          at("SETTINGS", off) ||
          (((at("CLEAR", off) || at("MATERIALIZE", off) || at("ADD", off) || at("DROP", off)) &&
            (at("PROJECTION", off + 1) || at("INDEX", off + 1))) ||
           ((at("CLEAR", off) || at("MATERIALIZE", off)) &&
            (at("COLUMN", off + 1) || at("STATISTICS", off + 1)))) ||
          (at("RESET", off) && at("SETTING", off + 1)) ||
          (at("REMOVE", off) && at("TTL", off + 1)) ||
          at("AFTER", off) || at("FIRST", off) || (at("CODEC", off) && at("(", off + 1)))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("PARTITION", off) && off > 2 &&
          (at("DROP", off - 1) || at("DETACH", off - 1) || at("ATTACH", off - 1) ||
           at("REPLACE", off - 1) || at("MOVE", off - 1) || at("FREEZE", off - 1) ||
           at("FETCH", off - 1) || at("CLEAR", off - 1) || at("UPDATE", off - 1) ||
           at("DELETE", off - 1)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("UPDATE")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i) && !at("SET", i); ++i)
      if (at("ON", i) && at("CLUSTER", i + 1)) return DialectAstParser::parseExtendedUpdate(*this);
  }
  if (!at("SET") || at("TRANSACTION", 1)) return MySQLParser::dialectStatement();
  ModelStatement statement;
  statement.kind = StatementKind::ClickHouseSet;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::ClickHouseSetStatement, current().range.begin);
  statement.mutExt().clickHouseSettings = settingsClause(true);
  return statement;
}

void ClickHouseParser::dialectInsertSourcePrefix(ModelStatement &statement) {
  // INSERT settings belong to the write, independently of a SELECT's own tail.
  const bool hasSettings = at("SETTINGS");
  if (hasSettings) {
    if (!statement.modifiers.empty() ||
        (statement.target && !statement.target->alias.empty()))
      fail("ClickHouse SETTINGS requires a plain INSERT target");
    statement.mutExt().clickHouseSettings = settingsClause(false);
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"VALUES", "SELECT", "WITH"};
    if (!hasSettings) nameCompletionProbe_->keywords.push_back("SETTINGS");
  }
  if (hasSettings && !at("VALUES") && !at("SELECT") && !at("WITH") && !(at("(") && queryAhead()))
    fail("expected VALUES or a query after ClickHouse INSERT SETTINGS");
}

std::optional<ClickHouseSelectTail> clickHouseSelectTail(std::string_view sql) {
  // A source edit only needs syntax. Do not bind objects or reprint the SQL.
  LanguageOptions language;
  language.extension = SqlExtension::ClickHouse;
  language.limits.statements = 1;
  language.limits.nesting = 32;
  if (sql.empty() || sql.size() > language.limits.sourceBytes) return {};
  auto c = std::make_unique<Compilation>(Dialect::MySQL, std::string(sql), language, "<clickhouse-tail>");
  c->names.dialect = c->dialect;
  std::unique_ptr<Parser> parser;
  bool parsedOk = false;
  try {
    lex(*c);
    if (!c->diagnostics.empty()) return {};
    parser = createParser(*c);
    parser->parse();
    parsedOk = c->diagnostics.empty() && parser->analysisDiagnostics().empty() &&
               parser->parsed().items.size() == 1;
  } catch (const CompilationAborted &) {
    return {};
  }
  if (parsedOk) {
    const auto &query = parser->parsed().items.front();
    if (query.kind != StatementKind::Select || query.setOperation || query.valuesQuery ||
        query.ext().mySqlQueryGroup || query.ext().mysqlSelectInto || !query.rowLocks.empty()) return {};
    ClickHouseSelectTail result;
    result.limited = query.limitSyntax != LimitSyntax::None || query.limitBy.has_value();
    auto boundary = sql.size();
    const auto recordSettings = [&](const ClickHouseSettings &settings) {
      result.settingsEnd = settings.origin.end;
      for (const auto &entry : settings.entries)
        if (asciiUpper(entry.name) == "JOIN_USE_NULLS") result.joinUseNulls = true;
    };
    if (query.ext().clickHouseOutput) {
      boundary = query.ext().clickHouseOutput->origin.begin;
      if (query.ext().clickHouseOutput->settings) recordSettings(*query.ext().clickHouseOutput->settings);
    }
    if (query.ext().clickHouseSettings) {
      boundary = query.ext().clickHouseSettings->origin.begin;
      recordSettings(*query.ext().clickHouseSettings);
    }
    for (const auto &token : c->tokens) {
      if (token.range.begin >= boundary || token.kind == TokenKind::End) break;
      if (token.kind == TokenKind::Comment) continue;
      if (token.kind == TokenKind::Symbol && token.value == ";") break;
      if (!result.bodyEnd) {
        if (token.kind != TokenKind::Word) return {};
        const auto head = asciiUpper(token.value);
        if (head != "SELECT" && head != "WITH") return {};
      }
      result.bodyEnd = token.range.end;
    }
    if (!result.bodyEnd || result.bodyEnd > boundary || boundary > sql.size()) return {};
    if (result.settingsEnd && (*result.settingsEnd <= result.bodyEnd || *result.settingsEnd > sql.size())) return {};
    return result;
  }

  // Fallback lexical scan on c->tokens when ClickHouseParser rejects unquoted
  // identifiers (e.g. system/some) or unmodeled ClickHouse clauses.
  const auto &tokens = c->tokens;
  const auto nextNonComment = [&](std::size_t idx) -> std::size_t {
    while (idx < tokens.size() && tokens[idx].kind == TokenKind::Comment) ++idx;
    return idx;
  };
  ClickHouseSelectTail result;
  int parenDepth = 0;
  bool seenFirst = false;
  bool seenSelect = false;
  bool seenSemi = false;
  bool inSettings = false;
  std::optional<std::size_t> settingsStart;
  std::optional<std::size_t> formatStart;
  std::optional<std::size_t> semiPos;

  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &tok = tokens[i];
    if (tok.kind == TokenKind::End) break;
    if (tok.kind == TokenKind::Comment) continue;
    if (seenSemi) return {};
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      ++parenDepth;
      continue;
    }
    if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      if (parenDepth == 0) return {};
      --parenDepth;
      continue;
    }
    if (parenDepth != 0) continue;
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      seenSemi = true;
      semiPos = tok.range.begin;
      inSettings = false;
      continue;
    }
    if (!seenFirst) {
      seenFirst = true;
      if (tok.kind != TokenKind::Word) return {};
      const auto head = asciiUpper(tok.value);
      if (head != "SELECT" && head != "WITH") return {};
      if (head == "SELECT") seenSelect = true;
      continue;
    }
    if (tok.kind == TokenKind::Word) {
      const auto upper = asciiUpper(tok.value);
      if (!seenSelect && (upper == "INSERT" || upper == "UPDATE" || upper == "DELETE")) return {};
      if (upper == "SELECT") seenSelect = true;
      if (upper == "UNION" || upper == "INTERSECT" || upper == "EXCEPT" || upper == "INTO") return {};
      if (upper == "FOR") {
        const auto nextIdx = nextNonComment(i + 1);
        if (nextIdx < tokens.size() && tokens[nextIdx].kind == TokenKind::Word) {
          const auto nextUpper = asciiUpper(tokens[nextIdx].value);
          if (nextUpper == "UPDATE" || nextUpper == "SHARE") return {};
        }
      }
      if (upper == "LIMIT" && !inSettings && !formatStart) result.limited = true;
      if (upper == "SETTINGS") {
        if (!settingsStart) settingsStart = tok.range.begin;
        inSettings = true;
        result.settingsEnd = tok.range.end;
        continue;
      }
      if (upper == "FORMAT") {
        const auto nextIdx = nextNonComment(i + 1);
        if (nextIdx < tokens.size()) {
          const auto &nextTok = tokens[nextIdx];
          const auto nextUpper = nextTok.kind == TokenKind::Word ? asciiUpper(nextTok.value) : std::string{};
          if ((nextTok.kind == TokenKind::Word || nextTok.kind == TokenKind::Identifier) &&
              nextUpper != "SETTINGS" && nextUpper != "FORMAT") {
            if (!formatStart) formatStart = tok.range.begin;
            inSettings = false;
            continue;
          }
        }
      }
    }
    if (inSettings) {
      result.settingsEnd = tok.range.end;
      if ((tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier) &&
          asciiUpper(tok.value) == "JOIN_USE_NULLS") {
        result.joinUseNulls = true;
      }
    }
  }
  if (parenDepth != 0 || !seenSelect) return {};
  auto boundary = sql.size();
  if (settingsStart && *settingsStart < boundary) boundary = *settingsStart;
  if (formatStart && *formatStart < boundary) boundary = *formatStart;
  if (semiPos && *semiPos < boundary) boundary = *semiPos;

  for (const auto &tok : tokens) {
    if (tok.range.begin >= boundary || tok.kind == TokenKind::End) break;
    if (tok.kind == TokenKind::Comment) continue;
    if (tok.kind == TokenKind::Symbol && tok.value == ";") break;
    result.bodyEnd = tok.range.end;
  }
  if (!result.bodyEnd || result.bodyEnd > boundary || boundary > sql.size()) return {};
  if (result.settingsEnd && (*result.settingsEnd <= result.bodyEnd || *result.settingsEnd > sql.size())) return {};
  return result;
}

void ClickHouseParser::queryTail(ModelStatement &query) {
  if (at("WITH") && at("TOTALS", 1)) {
    CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take();
    take();
  }
  pagination(query);
  if (at("SETTINGS")) {
    if (query.ext().clickHouseSettings) fail("duplicate ClickHouse SETTINGS clause");
    query.mutExt().clickHouseSettings = settingsClause(false);
  } else Parser::lockingRead(query);
}

void ClickHouseParser::queryOutputTail(ModelStatement &query) {
  // FORMAT operates on the final result, never on an embedded SELECT. The
  // outer output settings remain separate from a SELECT's own settings.
  if (query.ext().clickHouseSettings && completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"FORMAT"};
  }
  auto eatIntoOutfile = [&]() {
    if (!(at("INTO") && at("OUTFILE", 1))) return;
    take(); take();
    if (current().kind == TokenKind::String) take();
    (void)(eat("TRUNCATE") || eat("APPEND"));
    if (eat("COMPRESSION")) {
      if (current().kind == TokenKind::String) take();
      if (eat("LEVEL") && current().kind == TokenKind::Number) take();
    }
  };
  eatIntoOutfile();
  if (!eat("FORMAT")) return;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::ClickHouseFormatClause, previous().range.begin);
  auto output = std::make_shared<ClickHouseOutput>();
  output->origin.begin = previous().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->clickHouseFormatName = true;
  if (at("FORMAT") || at("SETTINGS")) fail("expected a ClickHouse output format name");
  const auto format = namePart(true);
  output->format = format.text;
  output->formatRange = format.range;
  if (completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"SETTINGS"};
  }
  if (at("SETTINGS")) output->settings = settingsClause(false);
  eatIntoOutfile();
  output->origin.end = previous().range.end;
  query.mutExt().clickHouseOutput = std::move(output);
}

std::string ClickHouseParser::settingName(SourceRange &origin) {
  origin.begin = current().range.begin;
  std::string name;
  do {
    syntaxNode();
    const auto part = namePart(true);
    if (!name.empty()) name += '.';
    name += part.text;
    origin.end = part.range.end;
  } while (eat("."));
  return name;
}

NamePart ClickHouseParser::substitutionName() {
  if (completionNameAhead()) nameCompletionProbe_->clickHouseSubstitutionName = true;
  if (current().kind != TokenKind::Word) fail("expected a ClickHouse substitution name");
  const auto name = namePart(true);
  if (nameCompletionProbe_ && name.range.begin < nameCompletionProbe_->offset &&
      nameCompletionProbe_->clickHouseSubstitutions.size() < 256)
    nameCompletionProbe_->clickHouseSubstitutions[name.text] = name.range;
  return name;
}

ExprId ClickHouseParser::collectionExpression(ExprKind kind) {
  const auto function = take();
  const bool tupleAccess = kind == ExprKind::ClickHouseTupleElement;
  const bool arrayAccess = kind == ExprKind::Subscript || kind == ExprKind::ClickHouseArrayElementOrNull;
  const bool mapProjection = kind == ExprKind::ClickHouseMapProjection;
  const bool fromArrays = kind == ExprKind::ClickHouseMapFromArrays;
  expect("(");
  std::vector<ExprId> arguments;
  if (!at(")")) {
    do {
      if (arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("ClickHouse collection argument limit exceeded", DiagnosticCode::ResourceLimit);
      if (mapProjection && !arguments.empty()) fail("mapKeys and mapValues require exactly one map");
      if ((arrayAccess || fromArrays) && arguments.size() == 2)
        fail("expected exactly two arguments for this ClickHouse collection function");
      if (tupleAccess && arguments.size() == 3)
        fail("tupleElement accepts two or three arguments");
      arguments.push_back(expression());
      requireScalar(arguments.back());
      if (kind == ExprKind::Row && eat("AS")) (void)namePart(true);
    } while (eat(","));
  }
  if (kind == ExprKind::ClickHouseMap && arguments.size() % 2 != 0)
    fail("map requires alternating keys and values");
  if (fromArrays && arguments.size() != 2) fail("mapFromArrays requires keys and values");
  if (mapProjection && arguments.empty()) fail("mapKeys and mapValues require a map");
  if (arrayAccess && arguments.size() < 2) fail("expected a collection and a key or index");
  if (tupleAccess && arguments.size() < 2) fail("tupleElement requires a tuple and an index or field name");
  expect(")");
  // The bracket operator is an alias of arrayElement and uses exactly
  // the same index and map-key rules, including negative indexes.
  if (cstRecorder_ && previous().range.end > function.range.begin) {
    const auto ck = kind == ExprKind::ClickHouseMap ? cst::SyntaxKind::ClickHouseMapExpr
      : kind == ExprKind::ClickHouseTupleElement ? cst::SyntaxKind::ClickHouseTupleElementExpr
      : kind == ExprKind::ClickHouseMapFromArrays ? cst::SyntaxKind::ClickHouseMapFromArraysExpr
      : kind == ExprKind::ClickHouseMapProjection ? cst::SyntaxKind::ClickHouseMapProjectionExpr
      : kind == ExprKind::ClickHouseArrayElementOrNull ? cst::SyntaxKind::ClickHouseArrayElementExpr
      : kind == ExprKind::Subscript ? cst::SyntaxKind::SubscriptExpr
      : kind == ExprKind::ArrayConstructor ? cst::SyntaxKind::ArrayConstructorExpr : cst::SyntaxKind::RowExpr;
    cstRecorder_->recordSpan(ck, {function.range.begin, previous().range.end});
  }
  const auto spelling = kind == ExprKind::Subscript
      ? std::string(1, static_cast<char>(SubscriptKind::Index)) : function.value;
  return node(kind, {function.range.begin, previous().range.end}, spelling, {}, std::move(arguments));
}

ExprId ClickHouseParser::postfix(ExprId base) {
  if (astExpr(base).kind == ExprKind::Star) {
    while (at("APPLY") && at("(", 1)) {
      take(); expect("(");
      int pDepth = 1;
      while (pDepth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++pDepth;
        else if (at(")")) { if (--pDepth == 0) break; }
        take();
      }
      expect(")");
      ModelExpression updated = astExpr(base);
      updated.origin.end = previous().range.end;
      base = node(std::move(updated));
    }
    return base;
  }
  std::size_t depth = 0;
  while (at("[") || at(".") || at("::") ||
         ((at("(") || (at("APPLY") && at("(", 1))) && astExpr(base).kind == ExprKind::Call)) {
    if (++depth >= context_.options.limits.nesting)
      fail("ClickHouse access path is too deep", DiagnosticCode::ResourceLimit);
    requireScalar(base);
    const auto begin = astExpr(base).origin.begin;
    if (at("APPLY") && at("(", 1)) {
      take();
      expect("(");
      int pDepth = 1;
      while (pDepth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++pDepth;
        else if (at(")")) { if (--pDepth == 0) break; }
        take();
      }
      expect(")");
      ModelExpression applied = astExpr(base);
      applied.origin.end = previous().range.end;
      base = node(std::move(applied));
      continue;
    }
    if (eat("::")) {
      base = castType(base, begin);
      continue;
    }
    if (eat("(")) {
      ModelExpression combined = astExpr(base);
      if (!at(")")) {
        if (eat("DISTINCT")) combined.distinct = true;
        do {
          combined.operands.push_back(expression());
          if (eat("AS")) (void)namePart(true);
        } while (eat(","));
      }
      expect(")");
      combined.origin = {begin, previous().range.end};
      base = node(std::move(combined));
      continue;
    }
    if (eat("[")) {
      if (eat("]")) {
        const auto key = node(ExprKind::String, previous().range, "", {}, {});
        base = node(ExprKind::Subscript, {begin, previous().range.end},
                     std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, key});
        continue;
      }
      const auto index = expression();
      requireScalar(index);
      expect("]");
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::SubscriptExpr, {begin, previous().range.end});
      base = node(ExprKind::Subscript, {begin, previous().range.end},
                   std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index});
      continue;
    }

    // Unqualified/qualified names still go through normal relation binding.
    // Only an ordinal or a dot on a completed expression reaches this hook.
    expect(".");
    ExprId key = 0;
    const auto keyBegin = current().range.begin;
    const bool negative = eat("-");
    if (eat(":")) {
      std::string tag = current().kind == TokenKind::Identifier || current().kind == TokenKind::String || current().kind == TokenKind::Word ? take().value : "";
      if (tag.empty()) { const auto t = typeSpec(); tag = t.name.empty() ? std::string{} : t.name.back(); }
      else if (eat("(")) { for (int d = 1; d > 0 && current().kind != TokenKind::End; take()) { if (at("(")) ++d; else if (at(")")) --d; } }
      key = node(ExprKind::String, {keyBegin, previous().range.end}, ":" + tag, {}, {});
    } else if (eat("^")) {
      const auto field = namePart(true);
      key = node(ExprKind::String, {keyBegin, field.range.end}, "^" + field.text, {}, {});
    } else if (current().kind == TokenKind::Number) {
      if (current().value.find_first_not_of("0123456789") != std::string::npos) fail("expected an integer tuple position");
      const auto token = take();
      key = node(ExprKind::Number, token.range, token.value, {}, {});
      if (negative) key = node(ExprKind::Unary, {keyBegin, token.range.end}, "-", {}, {key});
    } else {
      if (negative || (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)) fail("expected a tuple field name or integer position");
      const auto field = namePart(true);
      key = node(ExprKind::String, field.range, field.text, {}, {});
    }
    if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ClickHouseTupleElementExpr, {begin, previous().range.end});
    base = node(ExprKind::ClickHouseTupleElement, {begin, previous().range.end}, ".", {}, {base, key});
  }
  return base;
}

ExprId ClickHouseParser::specializedValue() {
  if ((at("AND") || at("OR") || at("NOT") || at("XOR") || at("MATCH") || at("IDENTITY") ||
       at("ILIKE") || at("LIKE") || at("ANY") || at("IGNORE")) && at("(", 1)) {
    const auto fn = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do {
      args.push_back(expression());
      if (eat("AS")) (void)namePart(true);
    } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {fn.range.begin, previous().range.end}, {},
                 {{asciiUpper(fn.value), false, fn.range}}, std::move(args));
  }
  if ((at("INF") || at("NAN")) && !at("(", 1) && !at(".", 1)) {
    const auto tok = take();
    return node(ExprKind::Number, tok.range, asciiUpper(tok.value), {}, {});
  }
  if ((at("LIKE") || at("IGNORE")) && !at("(", 1)) {
    const auto tok = take();
    return node(ExprKind::Name, tok.range, {},
                 {{tok.value, false, tok.range}}, {});
  }
  if (at("INTERVAL")) {
    const auto begin = current().range.begin;
    auto cp = makeCheckpoint();
    take();
    const auto val = expression();
    if (current().kind == TokenKind::Word) {
      const auto u = asciiUpper(current().value);
      const bool chUnit =
          u == "SECONDS" || u == "MINUTES" || u == "HOURS" || u == "DAYS" ||
          u == "WEEKS" || u == "MONTHS" || u == "QUARTERS" || u == "YEARS" ||
          u == "YYYY" || u == "YY" || u == "MM" || u == "DD" || u == "HH" ||
          u == "MI" || u == "SS" || u == "NANOSECOND" || u == "NANOSECONDS" ||
          u == "MICROSECOND" || u == "MICROSECONDS" || u == "MILLISECOND" || u == "MILLISECONDS";
      if (chUnit) {
        const auto unit = take();
        cp.commit();
        if (cstRecorder_ && unit.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::IntervalExpr, {begin, unit.range.end});
        return node(ExprKind::Interval, {begin, unit.range.end}, u, {}, {val});
      }
    }
    cp.restore();
  }
  if (at("TRIM") && at("(", 1) && (at("LEADING", 2) || at("TRAILING", 2) || at("BOTH", 2))) {
    const auto fn = take();
    expect("(");
    take(); // LEADING | TRAILING | BOTH
    std::vector<ExprId> args;
    if (!at("FROM")) args.push_back(expression());
    expect("FROM");
    args.push_back(expression());
    expect(")");
    return node(ExprKind::Call, {fn.range.begin, previous().range.end}, {},
                 {{"TRIM", false, fn.range}}, std::move(args));
  }
  if (at("POSITION") && at("(", 1)) {
    const auto fn = take();
    expect("(");
    auto first = expression(precedence("IN") + 1);
    if (eat("AS")) (void)namePart(true);
    std::vector<ExprId> args{first};
    if (eat("IN") || eat(",")) {
      args.push_back(expression());
      if (eat("AS")) (void)namePart(true);
      if (eat(",")) { args.push_back(expression()); if (eat("AS")) (void)namePart(true); }
    }
    expect(")");
    return node(ExprKind::Call, {fn.range.begin, previous().range.end}, {},
                 {{"POSITION", false, fn.range}}, std::move(args));
  }
  if (current().kind == TokenKind::Word && at("(", 1)) {
    if (current().value == "map") return collectionExpression(ExprKind::ClickHouseMap);
    if (current().value == "tuple") return collectionExpression(ExprKind::Row);
    if (current().value == "tupleElement") return collectionExpression(ExprKind::ClickHouseTupleElement);
    if (current().value == "array") return collectionExpression(ExprKind::ArrayConstructor);
    if (current().value == "mapFromArrays" || current().value == "MAP_FROM_ARRAYS")
      return collectionExpression(ExprKind::ClickHouseMapFromArrays);
    if (current().value == "mapKeys" || current().value == "mapValues")
      return collectionExpression(ExprKind::ClickHouseMapProjection);
    if (current().value == "arrayElementOrNull") return collectionExpression(ExprKind::ClickHouseArrayElementOrNull);
    if (current().value == "arrayElement") return collectionExpression(ExprKind::Subscript);
  }
  if (at("{")) {
    const bool isEmpty = at("}", 1);
    const bool isMapLit = cursor_ + 1 < tokens_.size() &&
        (tokens_[cursor_ + 1].kind == TokenKind::String ||
         tokens_[cursor_ + 1].kind == TokenKind::Number ||
         at("NULL", 1) || at("TRUE", 1) || at("FALSE", 1) || at("{", 1) || at("[", 1));
    if (isEmpty || isMapLit) {
      const auto begin = take().range.begin;
      int d = 1;
      while (d > 0 && current().kind != TokenKind::End) { if (at("{")) ++d; else if (at("}")) --d; take(); }
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ClickHouseMapExpr, {begin, previous().range.end});
      return node(ExprKind::ClickHouseMap, {begin, previous().range.end}, "{}", {}, {});
    }
    return substitutionExpression(ClickHouseTypeSlot::Regular);
  }
  return 0;
}

ExprId ClickHouseParser::substitutionExpression(ClickHouseTypeSlot slot) {
  const auto begin = current().range.begin;
  expect("{");
  const auto name = substitutionName();
  expect(":");
  const auto first = cursor_;
  auto type = settingParameterType(0, slot);
  if (type.text == "Identifier")
    fail("a ClickHouse Identifier parameter needs dynamic name resolution", DiagnosticCode::UnsupportedSyntax);
  // A ClickHouse substitution is a server-side value, not a positional '?'
  // bind. Preserve its case and type without retaining interleaved comments.
  auto substitution = std::make_shared<ClickHouseSubstitution>();
  substitution->name = name.text;
  substitution->nameRange = name.range;
  substitution->type = std::move(type);
  std::string spelling = "{" + substitution->name + ":";
  for (auto i = first; i < cursor_; ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    // Whitespace and comments can separate a named Tuple field from its
    // type. Removing the separator would turn "key String" into "keyString".
    if (i > first && tokens_[i].kind == TokenKind::Word &&
        (tokens_[i - 1].kind == TokenKind::Word || tokens_[i - 1].kind == TokenKind::Identifier))
      spelling += ' ';
    spelling += context_.source.slice(tokens_[i].range);
  }
  expect("}");
  spelling += '}';
  if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ClickHouseSubstitutionExpr, {begin, previous().range.end});
  auto parameter = makeExpr(ExprKind::Parameter, {begin, previous().range.end}, std::move(spelling), {}, {});
  parameter.clickHouseMut().substitution = std::move(substitution);
  return node(std::move(parameter));
}

ExprId ClickHouseParser::limitValue() {
  return at("{") ? substitutionExpression(ClickHouseTypeSlot::RowLimit) : Parser::defaultLimitValue();
}

ClickHouseSettings::Value ClickHouseParser::settingParameterType(std::size_t depth, ClickHouseTypeSlot slot) {
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, current().range.begin);
  using Kind = ClickHouseSettings::Kind;
  if (depth_ + depth >= context_.options.limits.nesting || depth >= 64 || detail::lowCompilerStack())
    fail("ClickHouse substitution type is too deeply nested", DiagnosticCode::ResourceLimit);
  syntaxNode();
  if (completionNameAhead()) nameCompletionProbe_->clickHouseSettingType = slot;
  if (current().kind != TokenKind::Word || !unreservedNameAhead(0)) fail("expected ClickHouse substitution type");
  ClickHouseSettings::Value type;
  type.kind = Kind::ParameterType;
  const auto part = namePart(true);
  type.text = part.text;
  type.origin = part.range;
  // Keep the case of native types for the formatter. Never parse type arguments
  // as SQL expressions (notably column names or functions from the query).
  const auto &name = type.text;
  const auto number = [&](std::uint64_t minimum, std::uint64_t maximum) {
    syntaxNode();
    if (current().kind != TokenKind::Number ||
        current().value.find_first_not_of("0123456789") != std::string::npos)
      fail("expected non-negative integer in ClickHouse substitution type");
    auto token = take();
    std::uint64_t result = 0;
    const auto converted = std::from_chars(token.value.data(), token.value.data() + token.value.size(), result);
    if (converted.ec != std::errc{} || result < minimum || result > maximum) {
      if (analysisDiagnostics_.empty() || analysisDiagnostics_.size() < context_.options.limits.diagnostics)
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, token.range,
                                         "ClickHouse type argument is outside its supported range"});
      result = maximum;
    }
    type.children.push_back({Kind::Number, std::move(token.value), token.range, {}});
    return result;
  };
  const auto zone = [&] {
    syntaxNode();
    if (current().kind != TokenKind::String) fail("expected quoted time zone");
    auto token = take();
    type.children.push_back({Kind::String, std::move(token.value), token.range, {}});
  };
  if (name == "Tuple") {
    expect("(");
    std::unordered_set<std::string> fields;
    if (!at(")")) do {
      if (type.children.size() >= context_.options.limits.columnsPerQuery)
        fail("ClickHouse tuple type limit exceeded", DiagnosticCode::ResourceLimit);
      const bool named = current().kind == TokenKind::Identifier ||
          (current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
           tokens_[cursor_ + 1].kind == TokenKind::Word);
      if (!type.children.empty() && named != !fields.empty())
        fail("a ClickHouse Tuple type cannot mix named and anonymous fields");
      std::optional<NamePart> label;
      if (named) {
        label = namePart(true);
        if (!fields.insert(label->text).second)
          fail("duplicate ClickHouse tuple field");
      }
      auto field = settingParameterType(depth + 1);
      if (label) {
        field.fieldName = label->text;
        field.fieldRange = label->range;
      }
      type.children.push_back(std::move(field));
    } while (eat(","));
    expect(")");
  } else if (name == "Nullable" || name == "Array" || name == "LowCardinality" || name == "Map") {
    expect("(");
    auto inner = ClickHouseTypeSlot::Regular;
    if (name == "Map") inner = ClickHouseTypeSlot::MapKey;
    else if (name == "Nullable") inner = ClickHouseTypeSlot::NullableArgument;
    else if (name == "LowCardinality")
      inner = slot == ClickHouseTypeSlot::MapKey ? ClickHouseTypeSlot::DictionaryKey
                                                : ClickHouseTypeSlot::DictionaryValue;
    type.children.push_back(settingParameterType(depth + 1, inner));
    if (name == "Map") {
      const auto &key = type.children.front();
      const bool nullable = key.text == "Nullable" ||
          (key.text == "LowCardinality" && key.children.size() == 1 && key.children.front().text == "Nullable");
      if (nullable && (analysisDiagnostics_.empty() || analysisDiagnostics_.size() < context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, key.origin,
                                        "ClickHouse Map key types cannot be nullable"});
      expect(",");
      type.children.push_back(settingParameterType(depth + 1));
    }
    expect(")");
  } else if (name == "Decimal" && eat("(")) {
    const auto precision = number(1, clickHouseDecimalPrecision("Decimal512"));
    if (eat(",")) number(0, precision);
    expect(")");
  } else if (const auto precision = clickHouseDecimalPrecision(name)) {
    expect("(");
    number(0, precision);
    expect(")");
  } else if (name == "FixedString") {
    expect("(");
    number(1, UINT64_MAX);
    expect(")");
  } else if (name == "DateTime64" && eat("(")) {
    number(0, 9);
    if (eat(",")) zone();
    expect(")");
  } else if (name == "DateTime" && eat("(")) {
    zone();
    expect(")");
  }
  type.origin.end = previous().range.end;
  return type;
}

ClickHouseSettings::Value ClickHouseParser::settingValue(bool parameter, std::size_t depth) {
  using Kind = ClickHouseSettings::Kind;
  if (depth_ + depth >= context_.options.limits.nesting || depth >= 64 || detail::lowCompilerStack())
    fail("ClickHouse setting is too deeply nested", DiagnosticCode::ResourceLimit);
  syntaxNode();
  ClickHouseSettings::Value value;
  value.origin.begin = current().range.begin;
  const bool mapCall = !parameter && current().kind == TokenKind::Word &&
                       current().value == "map" && at("(", 1);
  if (current().kind == TokenKind::String) {
    value.text = take().value;
  } else if (at("TRUE") || at("FALSE")) {
    value.kind = Kind::Boolean;
    value.text = take().value;
  } else if (at("NULL")) {
    value.kind = Kind::Null;
    value.text = take().value;
  } else if (at("DEFAULT") && !parameter) {
    value.kind = Kind::Default;
    value.text = take().value;
  } else if (at("+") || at("-") || current().kind == TokenKind::Number) {
    value.kind = Kind::Number;
    if (at("+") || at("-")) value.text = take().value;
    if (current().kind != TokenKind::Number) fail("expected number after sign in ClickHouse setting");
    value.text += take().value;
  } else if (!parameter && at("{") && cursor_ + 1 < tokens_.size() &&
             tokens_[cursor_ + 1].kind == TokenKind::Word) {
    take();
    value.kind = Kind::Substitution;
    value.text = substitutionName().text;
    expect(":");
    value.children.push_back(settingParameterType(depth + 1));
    expect("}");
  } else if (at("{") || mapCall || (parameter && (at("[") || at("(")))) {
    const bool braces = at("{"), array = at("[");
    const char *close = braces ? "}" : array ? "]" : ")";
    value.kind = braces ? Kind::Map : array ? Kind::Array : mapCall ? Kind::MapConstructor : Kind::Tuple;
    if (mapCall) namePart(true);
    take();
    const auto element = [&] {
      if (parameter) {
        value.children.push_back(settingValue(true, depth + 1));
      } else {
        // Settings maps, unlike param_ collections, require string pairs.
        syntaxNode();
        if (current().kind != TokenKind::String) fail("expected quoted string in ClickHouse settings map");
        auto token = take();
        value.children.push_back({Kind::String, std::move(token.value), token.range, {}});
      }
    };
    if (!eat(close)) {
      std::size_t count = 0;
      do {
        if (++count > context_.options.limits.columnsPerQuery)
          fail("ClickHouse setting collection limit exceeded", DiagnosticCode::ResourceLimit);
        element();
        if (braces || mapCall) {
          expect(braces ? ":" : ",");
          element();
        }
      } while (eat(","));
      expect(close);
    }
  } else if (parameter && !depth && (current().kind == TokenKind::Identifier || current().kind == TokenKind::Word)) {
    value.kind = Kind::Identifier;
    value.text = settingName(value.origin);
  } else {
    fail("expected a ClickHouse setting literal, DEFAULT, map or typed parameter");
  }
  value.origin.end = previous().range.end;
  return value;
}

std::shared_ptr<const ClickHouseSettings> ClickHouseParser::settingsClause(bool standalone) {
  auto settings = std::make_shared<ClickHouseSettings>();
  settings->standalone = standalone;
  settings->origin.begin = take().range.begin;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::ClickHouseSettingsClause, settings->origin.begin);
  const bool timeZone = standalone && at("TIME") && at("ZONE", 1);
  do {
    checkStop(context_);
    if (settings->entries.size() >= context_.options.limits.columnsPerQuery)
      fail("ClickHouse SETTINGS entry limit exceeded", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) {
      auto &keys = nameCompletionProbe_->clickHouseSettingKeys.emplace();
      for (const auto &entry : settings->entries) {
        if ((keys.size() & 255u) == 0) checkStop(context_);
        keys.insert(entry.name);
      }
    }
    auto &entry = settings->entries.emplace_back();
    if (timeZone) {
      entry.name = "session_timezone";
      entry.nameRange.begin = take().range.begin;
      entry.nameRange.end = take().range.end;
      eat("=");
    } else {
      entry.name = settingName(entry.nameRange);
      entry.queryParameter = entry.name.compare(0, 6, "param_") == 0;
      if (entry.name == "param_") fail("missing ClickHouse query parameter name after param_");
      expect("=");
    }
    if (completionNameAhead()) {
      if (timeZone) nameCompletionProbe_->clickHouseSourceSlot = true;
      else nameCompletionProbe_->clickHouseSettingValue = entry.name;
    }
    if (timeZone && current().kind != TokenKind::String) fail("expected a quoted ClickHouse time zone");
    auto value = settingValue(entry.queryParameter, 0);
    entry.kind = value.kind;
    entry.value = std::move(value.text);
    entry.valueRange = value.origin;
    entry.children = std::move(value.children);
  } while (!timeZone && eat(","));
  settings->origin.end = previous().range.end;
  return settings;
}

bool ClickHouseParser::customAliasBoundary() const {
  // Preserve an implicit alias in "SELECT x format FROM t".
  const bool arrayJoin = (at("ARRAY") && at("JOIN", 1)) ||
      ((at("INNER") || at("LEFT")) && at("ARRAY", 1) && at("JOIN", 2));
  return at("SETTINGS") || (at("FORMAT") && unreservedNameAhead(1)) || modifiedJoinAhead() || arrayJoin;
}

void ClickHouseParser::afterSelectFrom(ModelStatement &) {
  while ((at("ARRAY") && at("JOIN", 1)) ||
         ((at("INNER") || at("LEFT")) && at("ARRAY", 1) && at("JOIN", 2))) {
    CstSpanGuard joinGuard(*this, cst::SyntaxKind::JoinClause, current().range.begin);
    (void)(eat("INNER") || eat("LEFT"));
    expect("ARRAY");
    expect("JOIN");
    do {
      (void)expression();
      if (eat("AS") || (nameToken() && !at("ARRAY") && !at("INNER") && !at("LEFT") &&
                          !at("WHERE") && !at("PREWHERE") && !at("GROUP") && !at("HAVING") &&
                          !at("ORDER") && !at("LIMIT") && !at("SETTINGS") && !at("FORMAT")))
        (void)namePart();
    } while (eat(","));
  }
}

bool ClickHouseParser::modifiedJoinAhead() const {
  // GLOBAL is also a legal alias. Reserve it only before a join operator.
  const auto offset = at("GLOBAL") ? 1u : 0u;
  if (at("ANY", offset) || at("ALL", offset) || at("ASOF", offset) ||
      at("SEMI", offset) || at("ANTI", offset)) {
    const auto next = offset + 1;
    return at("JOIN", next) || at("INNER", next) || at("LEFT", next) ||
           at("RIGHT", next) || at("FULL", next) || at("CROSS", next) || at("OUTER", next);
  }
  if ((at("LEFT", offset) || at("RIGHT", offset)) &&
      (at("ASOF", offset + 1) || at("SEMI", offset + 1) || at("ANTI", offset + 1))) return true;
  return offset && (at("JOIN", offset) || at("INNER", offset) || at("LEFT", offset) ||
                    at("RIGHT", offset) || at("FULL", offset) || at("CROSS", offset) ||
                    at("ASOF", offset) || at("SEMI", offset) || at("ANTI", offset));
}

std::optional<JoinKind> ClickHouseParser::dialectJoinOperator(ModelRelation &relation) {
  using Strictness = ClickHouseJoinModifiers::Strictness;
  if (!modifiedJoinAhead() && !at("LEFT") && !at("RIGHT") && !at("FULL") &&
      !at("INNER") && !at("CROSS") && !at("ASOF") && !at("SEMI") && !at("ANTI")) return std::nullopt;
  auto &modifiers = relation.clickHouseJoin.emplace();
  modifiers.origin.begin = current().range.begin;
  modifiers.global = eat("GLOBAL");
  const auto strictness = [&] {
    if (eat("ANY")) return Strictness::Any;
    if (eat("ALL")) return Strictness::All;
    return Strictness::Default;
  };
  bool asof = false;
  modifiers.strictness = strictness();
  if (eat("ASOF") || eat("SEMI") || eat("ANTI")) asof = true;
  auto kind = JoinKind::Inner;
  if (eat("LEFT")) kind = JoinKind::Left;
  else if (eat("RIGHT")) kind = JoinKind::Right;
  else if (eat("FULL")) kind = JoinKind::Full;
  else if (eat("CROSS")) kind = JoinKind::Cross;
  else eat("INNER");
  if (!asof && (eat("ASOF") || eat("SEMI") || eat("ANTI"))) asof = true;
  if (kind == JoinKind::Left || kind == JoinKind::Right || kind == JoinKind::Full)
    eat("OUTER");
  if (modifiers.strictness == Strictness::Default) modifiers.strictness = strictness();
  if (kind == JoinKind::Left || kind == JoinKind::Right || kind == JoinKind::Full)
    eat("OUTER");
  if (kind == JoinKind::Cross && modifiers.strictness != Strictness::Default)
    fail("ClickHouse CROSS JOIN does not take a strictness modifier");
  expect("JOIN");
  if (asof && kind == JoinKind::Inner) kind = JoinKind::Left;
  modifiers.origin.end = previous().range.end;
  if (!modifiers.global && modifiers.strictness == Strictness::Default && kind != JoinKind::Full && !asof)
    relation.clickHouseJoin.reset();
  return kind;
}

bool ClickHouseParser::dialectJoinCondition(ModelRelation &relation) {
  if (relation.join == JoinKind::Cross) {
    if (at("ON") || at("USING")) fail("ClickHouse CROSS JOIN does not take ON or USING");
    return true;
  }
  if (at("ON")) return false; // Let the shared parser bind the predicate.
  if (!at("USING")) {
    if (relation.clickHouseJoin) {
      if (atSelectClauseBoundary() || atJoinBoundary() || at(";") || at(")") || current().kind == TokenKind::End)
        return true;
      fail("expected ON or USING for ClickHouse join");
    }
    return false;
  }
  if (at("(", 1)) return false;
  take();
  do {
    if (relation.usingColumns.size() >= context_.options.limits.columnsPerQuery)
      fail("ClickHouse join key limit exceeded", DiagnosticCode::ResourceLimit);
    const auto col = namePart();
    relation.usingColumns.push_back(canon(col));
    relation.usingOrigins.push_back(col.range);
  } while (eat(","));
  return true;
}

bool ClickHouseParser::dialectRowSourceAhead() const {
  if (!at("(", 1) || current().kind != TokenKind::Word) return false;
  const auto name = asciiUpper(current().value);
  return name == "MERGE" || name == "REMOTE" || name == "REMOTESECURE" ||
         name == "NUMBERS" || name == "NUMBERS_MT" || name == "ZEROS" || name == "ZEROS_MT" ||
         name == "ONE" || name == "VALUES" || name == "FILE" || name == "URL" ||
         name == "S3" || name == "HDFS" || name == "CLUSTER" || name == "CLUSTERALLREPLICAS" ||
         name == "GENERATERANDOM" || name == "FORMAT" || name == "INPUT" || name == "NULL" ||
         name == "VIEW" || name == "MYSQL" || name == "POSTGRESQL" || name == "SQLITE" ||
         name == "ODBC" || name == "JDBC" || name == "DICTIONARY" || name == "EXECUTABLE" ||
         name == "LOOP" || name == "GENERATE_SERIES" || name == "GENERATESERIES" ||
         name == "ICEBERG" || name == "DELTALAKE" || name == "HUDI" || name == "GCS" ||
         name == "AZUREBLOBSTORAGE";
}

ModelTable ClickHouseParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, at("MERGE") ? cst::SyntaxKind::ClickHouseMergeSourceClause : cst::SyntaxKind::TableSourceNode, current().range.begin);
  ModelTable source;
  if (!at("MERGE")) {
    source.sourceRange.begin = current().range.begin;
    setTableName(source, context_.dialect, {namePart(true)});
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
    if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    if (!source.alias.empty() && eat("(")) {
      do {
        const auto ca = namePart(true); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, ca.text, ca.quoted)); source.columnAliasOrigins.push_back(ca.range);
      } while (eat(","));
      expect(")");
    }
    source.sourceRange.end = previous().range.end;
    return source;
  }
  setTableName(source, context_.dialect, {namePart(true)});
  const auto begin = source.sourceNameOrigin.begin;
  expect("(");
  const auto text = [&]() {
    if (current().kind != TokenKind::String)
      fail("merge expects a quoted table pattern, optionally preceded by a quoted database name");
    auto token = take();
    return node(ExprKind::String, token.range, std::move(token.value), {}, {});
  };
  ClickHouseMergeSource merge;
  if (at("CURRENTDATABASE") && at("(", 1) && at(")", 2) && at(",", 3)) {
    const auto fn = take();
    take();
    take();
    merge.database = node(ExprKind::Call, {fn.range.begin, previous().range.end}, {},
                           {{"CURRENTDATABASE", false, fn.range}}, {});
    expect(",");
    merge.tablePattern = text();
  } else {
    merge.tablePattern = text();
    if (eat(",")) {
      merge.database = merge.tablePattern;
      merge.tablePattern = text();
    }
  }
  expect(")");
  merge.origin = {begin, previous().range.end};
  source.clickHouseMerge = merge;
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  if (eat("FINAL")) {}
  if (eat("SAMPLE")) {
    (void)expression();
    if (eat("OFFSET")) (void)expression();
  }
  source.sourceRange = {begin, previous().range.end};
  return source;
}

bool ClickHouseParser::contextualIdentifier(std::string_view word) const {
  const auto u = asciiUpper(word);
  return MySQLParser::contextualIdentifier(word) || u == "TABLE" || u == "COLUMN" ||
         u == "NOTHING" || u == "TYPE" || u == "FORMAT" || u == "KEY" || u == "VALUE" ||
         u == "DATABASE" || u == "DEFAULT" || u == "ROW" ||
         u == "FIRST" || u == "INSERT" || u == "CAST" || u == "SET";
}

bool ClickHouseParser::customTableElement(ModelDdl &d) {
  if (!at("PROJECTION") && !(at("INDEX") && cursor_ + 3 < tokens_.size())) {
    const bool isWord = current().kind == TokenKind::Word || current().kind == TokenKind::Identifier;
    if (isWord && (at("DEFAULT", 1) || at("MATERIALIZED", 1) || at("ALIAS", 1) || at("EPHEMERAL", 1))) {
      const auto u = asciiUpper(current().value);
      if (u != "CONSTRAINT" && u != "PRIMARY" && u != "UNIQUE" && u != "INDEX" &&
          u != "PROJECTION" && u != "FOREIGN" && u != "CHECK") {
        BasicColumnSpec<std::string, std::vector<std::string>> col;
        const auto colName = namePart(true);
        col.name = canon(colName);
        col.origin.begin = colName.range.begin;
        if (eat("DEFAULT")) col.defaultValue = expression();
        else (void)customColumnOption(col);
        while (customColumnOption(col)) {}
        col.origin.end = previous().range.end;
        d.definitions.push_back(std::move(col));
        return true;
      }
    }
    return false;
  }
  if (eat("PROJECTION")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (current().kind != TokenKind::End && !at("(")) take();
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    } else if (eat("INDEX")) {
      int depth = 0;
      while (current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (depth == 0) break; --depth; }
        else if (depth == 0 && (at(",") || (at("WITH") && at("SETTINGS", 1)))) break;
        take();
      }
    }
    if (at("WITH") && at("SETTINGS", 1)) {
      take(); take();
      if (eat("(")) {
        int sDepth = 1;
        while (sDepth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++sDepth;
          else if (at(")")) { if (--sDepth == 0) break; }
          take();
        }
        expect(")");
      }
    }
    return true;
  }
  return false;
}

bool ClickHouseParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0) || !at("(")) return false;
  const auto name = asciiUpper(type.name.front());
  const bool wrapper = name == "ARRAY" || name == "NULLABLE" || name == "LOWCARDINALITY" ||
                       name == "MAP" || name == "TUPLE" || name == "NESTED" ||
                       name == "DYNAMIC" || name == "JSON" ||
                       name == "SIMPLEAGGREGATEFUNCTION" || name == "AGGREGATEFUNCTION";
  const bool enumType = name == "ENUM" || name == "ENUM8" || name == "ENUM16";
  const bool temporal = name == "DATETIME" || name == "DATETIME64";
  const bool decimal = name == "DECIMAL" || name == "DECIMAL32" || name == "DECIMAL64" ||
                       name == "DECIMAL128" || name == "DECIMAL256";
  const bool fixedStr = name == "FIXEDSTRING";
  if (!wrapper && !enumType && !temporal && !decimal && !fixedStr) return false;
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);

  auto consumeBalanced = [&]() {
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      if (depth > 0) take();
    }
  };
  expect("(");
  if (enumType) {
    while (!at(")") && current().kind != TokenKind::End) {
      if (current().kind != TokenKind::String)
        fail("expected ClickHouse Enum member string literal");
      auto label = take();
      type.arguments.push_back({label.kind, label.value});
      if (eat("=")) {
        std::string sign;
        if (eat("-")) sign = "-";
        else if (eat("+")) sign = "+";
        if (current().kind != TokenKind::Number)
          fail("expected integer value for ClickHouse Enum member");
        auto num = take();
        type.arguments.push_back({num.kind, sign + num.value});
      }
      if (!eat(",")) break;
    }
    expect(")");
    return true;
  }
  if (temporal || decimal || fixedStr) {
    while (!at(")") && current().kind != TokenKind::End) {
      if (current().kind == TokenKind::Number || current().kind == TokenKind::String) {
        auto tok = take();
        type.arguments.push_back({tok.kind, std::move(tok.value)});
      } else if (at("-") || at("+")) {
        auto sign = take().value;
        if (current().kind != TokenKind::Number) fail("expected number after sign in ClickHouse type");
        auto tok = take();
        type.arguments.push_back({tok.kind, sign + tok.value});
      } else {
        fail("expected literal argument in ClickHouse type");
      }
      if (!eat(",")) break;
    }
    if (temporal && !type.arguments.empty() && type.arguments.back().kind == TokenKind::String)
      type.arguments.pop_back();
    expect(")");
    return true;
  }
  if (name == "ARRAY" || name == "NULLABLE" || name == "LOWCARDINALITY") {
    auto inner = typeSpec();
    if (name == "ARRAY") {
      type.name = std::move(inner.name); type.nameQuoted = std::move(inner.nameQuoted);
      type.arguments = std::move(inner.arguments);
      type.modifiers = std::move(inner.modifiers);
      type.structured = std::move(inner.structured);
      type.arrayDimensions = inner.arrayDimensions + 1;
    } else {
      auto s = std::make_shared<typename BasicTypeSpec<std::vector<std::string>>::Structured>();
      s->kind = StructuredTypeKind::Row;
      s->fields.push_back(std::move(inner));
      s->olapDialect = SqlExtension::ClickHouse;
      type.structured = std::move(s);
    }
    expect(")");
    return true;
  }
  if (name == "MAP") {
    auto s = std::make_shared<typename BasicTypeSpec<std::vector<std::string>>::Structured>();
    s->kind = StructuredTypeKind::Map;
    s->olapDialect = SqlExtension::ClickHouse;
    s->fields.push_back(typeSpec());
    expect(",");
    s->fields.push_back(typeSpec());
    type.structured = std::move(s);
    expect(")");
    return true;
  }
  if (name == "TUPLE" || name == "NESTED") {
    auto s = std::make_shared<typename BasicTypeSpec<std::vector<std::string>>::Structured>();
    s->kind = StructuredTypeKind::Row;
    s->olapDialect = SqlExtension::ClickHouse;
    if (!at(")")) {
      do {
        if ((current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) &&
            cursor_ + 1 < tokens_.size() &&
            (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
            tokens_[cursor_ + 1].value != "," && tokens_[cursor_ + 1].value != ")") {
          auto fieldName = namePart(true);
          s->names.push_back({canonicalIdentifier(context_.dialect, fieldName.text, fieldName.quoted)});
        }
        s->fields.push_back(typeSpec());
      } while (eat(","));
    }
    type.structured = std::move(s);
    expect(")");
    return true;
  }
  // AggregateFunction / SimpleAggregateFunction: allow function name + nested types/literals.
  consumeBalanced();
  expect(")");
  return true;
}

bool ClickHouseParser::createDialectDdl(ModelStatement &, ModelDdl &d) {
  if (d.object != ObjectKind::Table || !at("AS") || at("SELECT", 1) || at("WITH", 1) || at("(", 1))
    return false;
  take();
  d.likeTable = canon(referencedName(NameCompletionKind::Table));
  if (eat("(")) {
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  }
  while (customTableOption(d)) {}
  return true;
}
ExprId ClickHouseParser::dialectPredicate(ExprId left, int minimum) {
  if (current().kind == TokenKind::Parameter && current().value == "?" && minimum <= 15) {
    const auto begin = astExpr(left).origin.begin;
    take();
    const auto thenExpr = expression();
    expect(":");
    const auto elseExpr = expression();
    auto call = makeExpr(ExprKind::Call, {begin, previous().range.end}, {},
              {{"if", false, {begin, begin}}}, {left, thenExpr, elseExpr});
    return node(std::move(call));
  }
  if ((at("ILIKE") || (at("NOT") && at("ILIKE", 1))) && minimum <= precedence("LIKE")) {
    const auto begin = astExpr(left).origin.begin;
    const bool negated = eat("NOT");
    expect("ILIKE");
    const auto pattern = expression(precedence("LIKE") + 1);
    std::vector<ExprId> args{left, pattern};
    if (eat("ESCAPE")) {
      args.push_back(expression(precedence("LIKE") + 1));
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::LikeEscapeExpr, {begin, previous().range.end});
      return node(ExprKind::LikeEscape, {begin, previous().range.end},
                   negated ? "NOT ILIKE" : "ILIKE", {}, std::move(args));
    }
    return node(ExprKind::Binary, {begin, previous().range.end},
                 negated ? "NOT ILIKE" : "ILIKE", {}, std::move(args));
  }
  if (((at("IN") && !at("(", 1)) || (at("NOT") && at("IN", 1) && !at("(", 2))) &&
      minimum <= precedence("IN")) {
    const auto begin = astExpr(left).origin.begin;
    const bool negated = eat("NOT");
    expect("IN");
    const bool bareSetRef = current().kind == TokenKind::Word && !at("(", 1) && !at(".", 1) && !at("[", 1);
    ExprId right = 0;
    if (bareSetRef) {
      const auto tok = take();
      right = node(ExprKind::String, tok.range, tok.value, {}, {});
    } else {
      right = primary();
    }
    return node(ExprKind::Binary, {begin, previous().range.end}, negated ? "NOT IN" : "IN", {}, {left, right});
  }
  if (!at("GLOBAL") || (!at("IN", 1) && !(at("NOT", 1) && at("IN", 2)))) return 0;
  if (minimum > precedence("IN")) return 0;
  const auto begin = astExpr(left).origin.begin;
  take();
  const bool negated = eat("NOT");
  expect("IN");
  ExprId right = 0;
  if (eat("(")) {
    if (queryAhead()) {
      const auto q = nestedQuery();
      expect(")");
      auto sub = makeExpr(ExprKind::Subquery, {previous().range.begin, previous().range.end}, {}, {}, {});
      sub.query = q;
      right = node(std::move(sub));
    } else {
      std::vector<ExprId> items;
      if (!at(")")) do { items.push_back(expression()); } while (eat(","));
      expect(")");
      right = node(ExprKind::Row, {previous().range.begin, previous().range.end}, {}, {}, std::move(items));
    }
  } else {
    right = primary();
  }
  if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::InExpr, {begin, previous().range.end});
  return node(ExprKind::Binary, {begin, previous().range.end}, negated ? "NOT IN" : "IN", {}, {left, right});
}
std::pair<std::string, int> ClickHouseParser::binaryOperator() const {
  if (at("==")) return {"=", Parser::precedence("=")};
  return MySQLParser::binaryOperator();
}
} // namespace quesail::sql::compiler
