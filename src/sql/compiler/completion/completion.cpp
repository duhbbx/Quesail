#include "completion_internal.hpp"
#include "quesail/sql/compiler/completion_contributors.hpp"
#include "quesail/sql/compiler/ide_routine_bridge.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "mysql_variables.hpp"
#include "postgres_body_prefix.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"

namespace quesail::sql::compiler::completion_detail {

const std::string marker = "__nvd_completion__";
bool mysql(Dialect d) {
  return dialectMatches(d, DialectCompletionTag::AnyMySqlFamily);
}
bool wordByte(unsigned char c) {
  return c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '#';
}
static char upperAscii(char c) {
  return c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c;
}
std::string fold(std::string s) {
  for (auto &c : s) c = upperAscii(c);
  return s;
}
static bool startsWithFolded(std::string_view value, std::string_view wanted) {
  if (wanted.size() > value.size()) return false;
  for (std::size_t i = 0; i < wanted.size(); ++i)
    if (upperAscii(value[i]) != wanted[i]) return false;
  return true;
}
bool fuzzyIdentifier(CompletionKind kind) {
  return kind != CompletionKind::Keyword && kind != CompletionKind::Snippet &&
         kind != CompletionKind::Type;
}
int fuzzyPenalty(std::string_view original, std::string candidate, std::string needle) {
  needle.erase(std::remove(needle.begin(), needle.end(), '_'), needle.end());
  candidate.erase(std::remove(candidate.begin(), candidate.end(), '_'), candidate.end());
  if (needle.empty() || needle.size() > candidate.size())
    return -1;
  if (candidate.rfind(needle, 0) == 0)
    return 25;
  if (matchIdentifierWordPrefixes(original, needle)) return 28;
  const auto initials = matchIdentifierInitials(original, needle);
  if (initials != InitialsMatch::None)
    return initials == InitialsMatch::Whole ? 30 : 33;
  if (candidate.find(needle) != std::string::npos)
    return 40;
  std::size_t offset = 0;
  for (std::size_t begin = 0; begin < needle.size();) {
    auto end = begin + 1;
    while (end < needle.size() && (static_cast<unsigned char>(needle[end]) & 0xc0) == 0x80)
      ++end;
    const auto character = std::string_view(needle).substr(begin, end - begin);
    offset = candidate.find(character, offset);
    if (offset == std::string::npos)
      return -1;
    offset += character.size();
    begin = end;
  }
  return 60;
}
std::optional<int> nameMatch(std::string_view label, const std::string &wanted, bool fuzzy, bool qualifiedLabel) {
  // Most candidates in FROM <space> or alias. need no normalization.
  // Fold just the compared prefix until a fuzzy match is actually needed.
  const auto last = qualifiedLabel ? label.rfind('.') : std::string_view::npos;
  const auto name = last == std::string_view::npos ? label : label.substr(last + 1);
  if (startsWithFolded(name, wanted)) return name.size() == wanted.size() ? 20 : 0;
  if (last != std::string_view::npos && startsWithFolded(label, wanted)) return 0;
  if (fuzzy) {
    const auto penalty = fuzzyPenalty(name, fold(std::string(name)), wanted);
    if (penalty>=0) return -penalty;
  }
  return {};
}
bool betterCandidate(const CompletionItem &a, const CompletionItem &b) {
  if (a.priority != b.priority)
    return a.priority > b.priority;
  // The bounded candidate buffer can be sorted repeatedly on large catalogs.
  // Keep the byte ordering of folded UTF-8 strings without allocating two
  // temporary strings per comparison. Detail is the final stable tie-breaker.
  const auto common = std::min(a.label.size(), b.label.size());
  for (std::size_t i = 0; i < common; ++i) {
    const auto first = static_cast<unsigned char>(upperAscii(a.label[i]));
    const auto second = static_cast<unsigned char>(upperAscii(b.label[i]));
    if (first != second) return first < second;
  }
  if (a.label.size() != b.label.size()) return a.label.size() < b.label.size();
  return a.detail < b.detail;
}
// A quoted candidate must lex as an identifier in the current session.
char identifierOpener(Dialect d, const LanguageOptions &language) {
  if (dialectMatches(d, DialectCompletionTag::Drill)) {
    const auto mode = language.drillQuotingState.effective(language.drillIdentifierQuote);
    return mode == DrillIdentifierQuote::Bracket ? '[' :
           mode == DrillIdentifierQuote::DoubleQuote ? '"' : '`';
  }
  if (dialectMatches(d, DialectCompletionTag::Cubrid)) return language.cubridAnsiQuotes ? '"' : '`';
  const auto style = dialectSpecFor({d, language.extension}).quoteStyle;
  return style == IdentifierQuoteStyle::Backtick ? '`'
       : style == IdentifierQuoteStyle::Bracket ? '[' : '"';
}
bool escapedIdentifier(Dialect d, const LanguageOptions &language) {
  return language.extension == SqlExtension::ClickHouse || dialectMatches(d, DialectCompletionTag::GoogleSql) ||
         (dialectMatches(d, DialectCompletionTag::Ydb) && !language.ydbAnsiLexer);
}
bool ident(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}
const char *valueTypeName(ValueType t) {
  switch (t) {
  case ValueType::Integer: return "integer";
  case ValueType::Decimal: return "decimal";
  case ValueType::String: return "string";
  case ValueType::Boolean: return "boolean";
  case ValueType::Null: return "null";
  case ValueType::Binary: return "binary";
  default: return "type unknown";
  }
}

auto Completer::quote(const std::string &name, bool preserveOpener) const -> std::string {
    auto open = identifierOpener(dialect, options.language);
    if (preserveOpener && quotedPrefix && result.replacement.begin < source.size()) {
      if (options.language.extension == SqlExtension::ClickHouse &&
          source.compare(result.replacement.begin, 3, "\xe2\x80\x9c") == 0 &&
          name.find("\xe2\x80\x9d") == std::string::npos)
        return "\xe2\x80\x9c" + name + "\xe2\x80\x9d";
      const auto typed = source[result.replacement.begin];
      // SQLite/H2 brackets cannot encode ']', and H2 folds backtick names.
      if ((typed == '"' || typed == '[' || typed == '`') &&
          !(typed == '[' && (dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::H2)) &&
            name.find(']') != std::string::npos) &&
          !(typed == '`' && dialectMatches(dialect, DialectCompletionTag::H2) && fold(name) != name))
        open = typed;
    }
    const auto close = open == '[' ? ']' : open;
    const bool escapes = escapedIdentifier(dialect, options.language);
    std::string out(1, open);
    for (const auto ch : name) {
      if (escapes && (ch == close || ch == '\\')) out += '\\';
      else if (ch == close || (ch == '\'' && options.language.extension == SqlExtension::SapIq)) out += ch;
      out += ch;
    }
    return out + close;
  }

auto Completer::spelling(const std::string &n, bool force) const -> std::string {
    static const std::set<std::string> reserved = {
        "SELECT",   "FROM",       "WHERE",   "ORDER",   "GROUP",  "BY",
        "TABLE",    "VIEW",       "INDEX",   "CREATE",  "DROP",   "ALTER",
        "FUNCTION", "PROCEDURE",  "TRIGGER", "USER",    "ROLE",   "KEY",
        "PRIMARY",  "REFERENCES", "CHECK",   "DEFAULT", "NULL",   "AS",
        "JOIN",     "LEFT",       "RIGHT",   "INNER",   "OUTER",  "CROSS",
        "VALUES",   "SET",        "INSERT",  "UPDATE",  "DELETE", "BEGIN",
        "END",      "WHEN",       "CASE",    "THEN",    "ELSE",   "LIMIT",
        "OFFSET",   "TOP",        "WITH",    "UNION",   "ALL",    "IN",
        "ON",       "AND",        "OR",      "NOT",     "RETURN", "RETURNING",
        "OUTPUT"};
    if (force || n.empty()) return quote(n, force);
    // A leading dollar can start a parameter or a dollar-quoted body.
    // A hash may open a MySQL comment. Preserve SQL Server temp tables.
    std::size_t start = 0;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && n.front() == '#')
      start = n.size() > 1 && n[1] == '#' ? 2 : 1;
    const bool dameng = options.language.extension == SqlExtension::Dameng;
    bool simple = start < n.size() && (dameng || n.front() != '$') && !(n.front() >= '0' && n.front() <= '9') &&
                  !(dialectMatches(dialect, DialectCompletionTag::Oracle) && !dameng && n.front() == '_');
    for (auto i = start; i < n.size(); ++i)
      if (!wordByte(n[i]) || (!dameng && n[i] == '#') ||
          (dialectMatches(dialect, DialectCompletionTag::Cubrid) && n[i] == '$') ||
          ((options.language.extension == SqlExtension::ClickHouse ||
            options.language.extension == SqlExtension::Yellowbrick ||
            completionDialectTraits(dialect).supportsSpecialIdentChars) &&
           (static_cast<unsigned char>(n[i]) >= 128 || n[i] == '$')))
        simple = false;
    const auto upper = fold(n);
    const bool nativeReserved = needsIdentifierDelimiter(dialect, upper) ||
        (options.language.extension == SqlExtension::DuckDb && upper == "SUMMARIZE") ||
        (options.language.extension == SqlExtension::ClickHouse &&
         (upper == "SETTINGS" || upper == "FORMAT" || upper == "PREWHERE" ||
          upper == "FINAL" || upper == "SAMPLE" || upper == "GLOBAL" || upper == "QUALIFY")) ||
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) && sqlServerReservedWord(upper)) ||
        (dialectMatches(dialect, DialectCompletionTag::TiDb) && (upper == "SSL" || upper == "REQUIRE"));
    return !simple || nativeReserved || reserved.count(upper) ||
                   canonicalIdentifier(dialect, n, false) != n
               ? quote(n)
               : n;
  }

void Completer::add(std::string label, std::string insert, std::string detail,
           CompletionKind kind, int priority,
           std::size_t caret, std::size_t selection,
           SourceRange replacement,
           std::string_view filterText, std::string_view comment) {
    stop();
    auto wanted = fold(prefix);
    if (parameterPrefix && !wanted.empty() && wanted[0] == '@')
      wanted.erase(0, 1);
    auto candidate = filterText.empty() ? std::string_view(label) : filterText;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && parameterPrefix && !candidate.empty() && candidate.front() == '@')
      candidate.remove_prefix(1);
    // An explicit column filter is a single identifier even if the quoted
    // name contains dots. Only a synthesized display path needs splitting.
    const bool rawColumn = kind == CompletionKind::Column && !filterText.empty();
    const auto match = nameMatch(candidate, wanted, fuzzyIdentifier(kind) && !parameterPrefix, !rawColumn);
    if (!match) return;
    priority+=*match;
    if (*match >= 0 && !options.recentUsage.empty() &&
        (kind == CompletionKind::Column || kind == CompletionKind::Table ||
         kind == CompletionKind::View || kind == CompletionKind::MaterializedView ||
         kind == CompletionKind::Function)) {
      int usage = 0;
      auto checkKey = [&](std::string_view k) {
        if (k.empty()) return;
        if (const auto it = options.recentUsage.find(std::string(k)); it != options.recentUsage.end())
          usage = std::max(usage, it->second);
        if (const auto it = options.recentUsage.find(fold(std::string(k))); it != options.recentUsage.end())
          usage = std::max(usage, it->second);
      };
      checkKey(candidate);
      if (const auto dot = candidate.rfind('.'); dot != std::string_view::npos)
        checkKey(candidate.substr(dot + 1));
      if (usage > 0) priority += std::min(prefix.empty() ? 6 : 4, usage);
    }
    const bool relation = kind == CompletionKind::Table || kind == CompletionKind::View ||
                          kind == CompletionKind::MaterializedView || kind == CompletionKind::Alias;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && (kind == CompletionKind::Database || kind == CompletionKind::Schema) &&
        !prefix.empty() && candidate.substr(0, prefix.size()) == prefix)
      ++priority;
    if (caseSensitiveRelations && relation && !prefix.empty() && candidate.substr(0, prefix.size()) == prefix)
      ++priority;
    if (!bindingPrefix.empty() && (relation || kind == CompletionKind::Column || kind == CompletionKind::Schema)) {
      const auto name = rawColumn ? candidate : candidate.substr(candidate.rfind('.') + 1);
      if (name.substr(0, bindingPrefix.size()) == bindingPrefix ||
          candidate.substr(0, bindingPrefix.size()) == bindingPrefix) ++priority;
    }
    if (!dedup
             .insert(std::to_string(int(kind)) + ":" + insert +
                     ((kind == CompletionKind::Function ||
                       kind == CompletionKind::Procedure || kind==CompletionKind::Index || kind==CompletionKind::Trigger)
                          ? ":" + detail
                          : ""))
             .second)
      return;
    if (result.items.size() >= options.maxItems * 8 + 64) {
      // A long list of earlier fuzzy matches must not crowd out a later
      // exact match. Keep the best candidates without growing the buffer.
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      result.items.resize(options.maxItems);
      result.truncated = true;
    }
    if (replacement.begin == std::size_t(-1))
      replacement = result.replacement;
    if (caret == std::string::npos)
      caret = insert.size();
    // Only pad the original star span. A tight SELECT*FROM must keep both
    // neighbouring keywords intact for every candidate, including snippets.
    const bool star = projectionStar && replacement.begin == result.replacement.begin &&
                      replacement.end == result.replacement.end;
    if (star && starSpaceBefore && !insert.empty() && insert.front() != ' ') {
      insert.insert(insert.begin(), ' ');
      ++caret;
    }
    if (((followingClause && replacement.end == cursor) || (star && starSpaceAfter)) &&
        !insert.empty() && insert.back() != ' ')
      insert += ' ';
    result.items.push_back({std::move(label), std::move(insert),
                            std::move(detail), kind, replacement, caret,
                            selection, priority, std::string(comment)});
  }

auto Completer::triggerKeyword(const std::vector<Token> &list,std::size_t start) const -> std::optional<std::size_t> {
    if ((!dialectMatches(dialect, DialectCompletionTag::Sqlite) &&
         !dialectMatches(dialect, DialectCompletionTag::Db2) &&
         !mysql(dialect)) ||
        !wordAt(list,start,"CREATE")) return {};
    auto i=start+1;
    if (dialectMatches(dialect, DialectCompletionTag::Sqlite) && (wordAt(list,i,"TEMP") || wordAt(list,i,"TEMPORARY"))) ++i;
    if ((dialectMatches(dialect, DialectCompletionTag::MariaDb) ||
         dialectMatches(dialect, DialectCompletionTag::Db2)) &&
        wordAt(list,i,"OR") && wordAt(list,i+1,"REPLACE")) i+=2;
    if (mysql(dialect) && wordAt(list,i,"DEFINER")) {
      // The ordinary parser validates the account specification. Here we
      // only locate the trigger introducer inside its bounded header.
      for (++i;i<list.size() && i-start<=12 && !isSymbol(list[i],";");++i)
        if (wordAt(list,i,"TRIGGER")) return i;
      return {};
    }
    if (wordAt(list,i,"TRIGGER")) return i;
    return {};
  }

auto Completer::triggerTerminator(const std::vector<Token> &list,std::size_t at) -> std::size_t {
    std::size_t blocks=0,cases=0;
    for (;at<list.size();++at) {
      if ((at&63u)==0) stop();
      const auto &token=list[at];
      if (token.kind==TokenKind::End || (isSymbol(token,";") && !blocks)) break;
      if (wordAt(list,at,"BEGIN")) ++blocks;
      else if (wordAt(list,at,"CASE")) ++cases;
      else if (wordAt(list,at,"END")) {
        if (wordAt(list,at+1,"CASE")) {
          if (cases) --cases;
          ++at;
        } else if (wordAt(list,at+1,"IF") || wordAt(list,at+1,"LOOP") ||
                   wordAt(list,at+1,"WHILE") || wordAt(list,at+1,"REPEAT")) {
          ++at;
        } else if (cases) --cases;
        else if (blocks) --blocks;
      }
    }
    return at;
  }

auto Completer::plainPreludeRead(const std::vector<Token> &list, std::size_t begin, std::size_t end,
                                  const Compilation *analyzed) -> bool {
    // The fast path skips only simple SELECTs. After a charged compilation
    // failed to bind names, a grouped read may still leave earlier script
    // declarations usable. Never replay the failed statement into the catalog.
    if (!wordAt(list, begin, "SELECT") && !(analyzed && wordAt(list, begin, "WITH"))) return false;
    // A failed name lookup in a SELECT that merely *reads* @v must
    // not invalidate an earlier SET. Require the lowered expression and
    // the token to agree; the unchecked fast path still rejects variables.
    const bool allowUserReads = analyzed && mysql(dialect) &&
                                options.language.extension != SqlExtension::ClickHouse;
    // A missing catalog entry in one T-SQL result query cannot undeclare
    // @locals used in later queries of the batch. Only trust reads bound
    // by lowering, never a textual @ prefix, assignment, or unbound marker.
    std::set<std::pair<std::size_t, std::size_t>> boundBatchReads;
    if (analyzed) {
      if (!analyzed->syntaxValid || analyzed->model.roots.size() != 1 || analyzed->model.empty() || analyzed->diagnostics.empty()) return false;
      for (const auto &diagnostic : analyzed->diagnostics)
        if (diagnostic.code != DiagnosticCode::UnknownColumn &&
            diagnostic.code != DiagnosticCode::AmbiguousColumn &&
            diagnostic.code != DiagnosticCode::UnknownTable) return false;
      // Include CTEs, set operands and nested queries. A SELECT root alone
      // says nothing about writes or variable assignments below it.
      for (const auto &query : analyzed->model) {
        stop();
        if (query.kind != StatementKind::Select || query.ddl || query.target || query.selectInto ||
            query.ext().outputInto || query.ext().mysqlSelectInto || query.ext().mysqlExpressionWrites ||
            !query.ext().oracleBulkSelectInto.empty() || query.sqlServerAssignsFromSelect() ||
            !query.rowLocks.empty() || query.ext().clickHouseOutput || query.ext().clickHouseSettings) return false;
        for (const auto &table : query.tables) {
          if (table.postgresTableFunction || table.sqlServerFunction || table.h2RowFunction ||
              table.postgresFunction != PostgresRowFunction::None || table.inferredFunctionAlias) return false;
          if (table.sqlServerTableVariable) {
            // The local-table binder fills the definition only when the
            // row source resolves in this batch. Do not trust @missing.
            if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || !table.definition) return false;
            boundBatchReads.emplace(table.sourceNameOrigin.begin, table.sourceNameOrigin.end);
          }
        }
        for (std::size_t id = 1; id < query.expressions.size(); ++id) {
          if ((id & 63u) == 0) stop();
          const auto &curExpr = query.expressions[id];
          if (isModelParameterExpr(curExpr)) {
            const auto &locals = query.context.sqlServerScalars;
            if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || !curExpr.sqlServerOrEmpty().scalar || !locals ||
                *curExpr.sqlServerOrEmpty().scalar >= locals->size() ||
                !sqlServerScalarNameEquals(query.context, curExpr.value,
                                           locals->at(*curExpr.sqlServerOrEmpty().scalar).variable.name))
              return false;
            boundBatchReads.emplace(curExpr.origin.begin, curExpr.origin.end);
          } else if (isModelVariableExpr(curExpr)) {
            if (!allowUserReads || !isCanonicalMySqlUserVariable(curExpr.value))
              return false;
          } else if (!isModelGeneralBatchReadExpr(curExpr)) {
            return false;
          }
        }
      }
    }
    for (auto i = begin + 1; i < end; ++i) {
      if ((i & 63u) == 0) stop();
      const auto &token = list[i];
      if (isSymbol(token, "(")) {
        if (!analyzed) return false;
        // A table-valued function may not have a scalar Call node, in
        // particular if the source itself could not be resolved.
        const auto &previous = list[i - 1];
        if (previous.kind == TokenKind::Identifier) return false;
        if (previous.kind == TokenKind::Word) {
          const auto word = fold(previous.value);
          if (word != "SELECT" && word != "WHERE" && word != "AND" && word != "OR" &&
              word != "NOT" && word != "ON" && word != "IN" && word != "EXISTS" &&
              word != "FROM" && word != "JOIN" && word != "AS" && word != "BY" &&
              word != "HAVING" && word != "WHEN" && word != "THEN" && word != "ELSE") return false;
        }
      }
      if (token.kind == TokenKind::Variable &&
          (!allowUserReads || !isCanonicalMySqlUserVariable(token.value))) return false;
      if (token.kind == TokenKind::Parameter) {
        // The compilation starts at the first statement token, while the
        // completion lexer keeps byte positions in the whole script.
        const auto offset = list[begin].range.begin;
        if (!boundBatchReads.count({token.range.begin - offset, token.range.end - offset})) return false;
      }
      if (isSymbol(token, ":=") || isSymbol(token, ":")) return false;
      if (token.kind != TokenKind::Word) continue;
      const auto word = fold(token.value);
      if (word == "INTO" || word == "FOR" || word == "LOCK" || word == "WITH" ||
          word == "SET" || word == "USE" || word == "CALL" || word == "EXEC" ||
          word == "EXECUTE" || word == "BEGIN" || word == "DECLARE" ||
          word == "CREATE" || word == "DROP" || word == "ALTER" || word == "TRUNCATE" ||
          word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
          (word == "AS" && wordAt(list, i + 1, "OF"))) return false;
    }
    return true;
  }

auto Completer::sqlServerImplicitPrelude(const std::string &normalized, const std::vector<Token> &tokens,
                                      std::size_t first, LanguageOptions language) -> std::size_t {
    // Only the statement at the cursor can need recovery. Let the SQL Server
    // parser separate its prefix so an INSERT source or a subquery stays intact.
    const auto begin = tokens[first].range.begin;
    std::size_t depth = 0;
    bool candidate = false;
    for (auto i = first + 1; i < tokens.size() && tokens[i].range.end <= cursor; ++i) {
      if ((i & 63u) == 0) stop();
      if (isSymbol(tokens[i], "(")) ++depth;
      else if (isSymbol(tokens[i], ")") && depth) --depth;
      else if (!depth && sqlServerImplicitStatementStart(tokens[i])) {
        candidate = true;
        break;
      }
    }
    if (!candidate) return begin;
    language.limits.statements = std::min<std::size_t>(language.limits.statements, 256);
    const std::string prefixText = normalized.substr(begin, cursor - begin);
    const auto cstRes = cst::parseSqlCst(dialect, prefixText, language);
    if (!cstRes.green || !cstRes.diagnostics.empty()) return begin;
    auto next = tokens.begin() + first + 1;
    auto boundary = begin;
    for (const auto stmtRef : cst::ScriptRef::root(cstRes.green.get(), prefixText).statements()) {
      const auto parsedEnd = begin + stmtRef.fullRange().end;
      next = std::lower_bound(next, tokens.end(), parsedEnd, [](const Token &token, std::size_t at) {
        return token.range.begin < at;
      });
      if (next == tokens.end() || next->range.end > cursor || !sqlServerImplicitStatementStart(*next)) break;
      boundary = next->range.begin;
    }
    return boundary;
  }

auto Completer::replacementWordByte(std::size_t pos) const -> bool {
    if (pos >= source.size()) return false;
    const auto c = static_cast<unsigned char>(source[pos]);
    if (!wordByte(c)) return false;
    if (options.language.extension != SqlExtension::ClickHouse) return true;
    if (c < 128) return c != '#';
    for (int n = 0; n < 3 && pos && (static_cast<unsigned char>(source[pos]) & 0xc0) == 0x80; ++n)
      --pos;
    const auto tail = std::string_view(source).substr(pos);
    if (::quesail::sql::detail::clickHouseSpaceWidth(tail)) return false;
    if (tail.size() < 3 || tail.substr(0, 2) != "\xe2\x80") return true;
    return tail[2] != '\x98' && tail[2] != '\x99' && tail[2] != '\x9c' && tail[2] != '\x9d';
  }

static std::size_t fallbackRoutineBlockEnd(const std::vector<Token> &significant,
                                           std::size_t startIndex,
                                           std::size_t cursor) {
  using State = CompleterDialectState;
  bool sawBegin = false;
  std::size_t beginDepth = 0;
  std::size_t caseDepth = 0;
  for (std::size_t j = startIndex; j < significant.size() && significant[j].range.begin < cursor; ++j) {
    if (significant[j].kind == TokenKind::End) break;
    if (State::wordAt(significant, j, "BEGIN")) {
      sawBegin = true;
      ++beginDepth;
      continue;
    }
    if (sawBegin && State::wordAt(significant, j, "CASE")) {
      ++caseDepth;
      continue;
    }
    if (sawBegin && State::wordAt(significant, j, "END")) {
      if (j + 1 < significant.size() &&
          (State::wordAt(significant, j + 1, "IF") || State::wordAt(significant, j + 1, "LOOP"))) {
        ++j;
        continue;
      }
      if (j + 1 < significant.size() && State::wordAt(significant, j + 1, "CASE")) {
        if (caseDepth > 0) --caseDepth;
        ++j;
        continue;
      }
      const bool closesBlock = j > startIndex &&
          (State::isSymbol(significant[j - 1], ";") || State::wordAt(significant, j - 1, "BEGIN"));
      if (!closesBlock && caseDepth > 0) {
        --caseDepth;
        continue;
      }
      if (beginDepth > 0) {
        --beginDepth;
        if (beginDepth == 0) {
          std::size_t semi = j + 1;
          if (semi + 1 < significant.size() && ident(significant[semi]) &&
              State::isSymbol(significant[semi + 1], ";"))
            ++semi;
          if (semi < significant.size() && State::isSymbol(significant[semi], ";") &&
              significant[semi].range.end <= cursor) {
            return significant[semi].range.end;
          }
          return 0;
        }
      }
    }
  }
  return 0;
}

void Completer::scriptPrelude() {
    // Keep byte coordinates unchanged: hide complete neighbouring statements
    // in this private analysis copy, and retain their declarations in an
    // operation-local catalog. Nothing here edits or executes the editor SQL.
    std::vector<Diagnostic> errors;
    std::vector<std::size_t> separators;
    std::optional<std::size_t> unfinished;
    auto normalized = normalizeConversionScript(dialect, source, options.language,
                                                 errors, &separators, nullptr, &unfinished);
    SourceRange repair;
    if (!errors.empty()) {
      // Recover only the unfinished token under the caret. Otherwise the
      // lexer error discards GO / DELIMITER and earlier declarations.
      if (errors.size() != 1) return;
      const auto &error = errors.front();
      if (error.range.begin >= source.size() || error.range.end > source.size()) return;
      const bool identifier = unfinished && *unfinished == error.range.begin;
      auto probe = source;
      const auto opening = source[error.range.begin];
      if (const auto variable = unfinishedUserVariable(error)) {
        // Stub only the variable name to preserve previous declarations.
        repair = {variable->begin + 1, variable->end};
      } else if (identifier && *unfinished < cursor) {
        // Preserve the earlier statements and the current SQL tail. Hide the
        // whole typed prefix, including escapes and spaces, so it cannot turn
        // into SQL, a comment, or a client directive in the prelude copy.
        if (!recoverableIdentifier(*unfinished, error.range.end)) return;
        repair = {*unfinished, cursor};
      } else if ((identifier || (mysql(dialect) && error.message == "unterminated quoted token")) &&
                 error.range.end == source.size() && (opening == '`' || opening == '"' || opening == '\'')) {
        auto opener = error.range.begin;
        if (opener >= cursor) {
          // The lexer may have paired the missing close with the next
          // identifier's opener (e.g. SELECT u.`na| FROM `users` u).
          // Only repair a directly adjacent prefix with a later quoted name.
          auto begin = cursor;
          while (begin && replacementWordByte(begin - 1)) --begin;
          const auto next = source.find(opening, cursor);
          if (!begin || source[begin - 1] != opening || next >= error.range.begin ||
              !replacementWordByte(next + 1)) return;
          opener = begin - 1;
        }
        if (!identifier && (!opener || !quotedUserVariableAt(opener - 1))) return;
        repair = {opener, opener + 1};
      } else if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::SqlAnywhere)) &&
                 error.message == "unterminated quoted token" && opening == '"' &&
                 error.range.begin < cursor && error.range.end == source.size()) {
        // An earlier SET may enable quoted identifiers. Keep this token
        // opaque until the active statement is lexed in its own mode.
        probe += '"';
      } else if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && error.message == "expected temporary table name" &&
                 opening == '#' && error.range.begin < cursor && cursor <= error.range.end) {
        // Keep all offsets intact, including a caret between two hashes.
        repair = {error.range.end - 1, error.range.end};
      } else return;
      std::fill(probe.begin() + repair.begin, probe.begin() + repair.end, '_');
      errors.clear();
      separators.clear();
      normalized = normalizeConversionScript(dialect, probe, options.language, errors, &separators);
      if (!errors.empty()) return;
    }
    Compilation lexed(dialect, normalized, options.language,
                      "<completion script>");
    lex(lexed, true, true);
    if (!lexed.diagnostics.empty())
      return;
    std::vector<Token> significant;
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        significant.push_back(t);
    // The leading YDB lexer directive may be hidden with a completed
    // statement. Its mode belongs to the entire script.
    if (dialectMatches(dialect, DialectCompletionTag::Ydb)) options.language.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
    auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
    auto preludeLanguage = options.language;
    std::size_t keepBegin = 0, keepEnd = normalized.size(), count = 0;
    bool inherited = false;
    const auto chargeStatement = [&] {
      if (++count > std::min<std::size_t>(options.language.limits.statements, 256))
        throw CompilationAborted{};
    };
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    for (std::size_t i = 0;
         i < significant.size() && significant[i].kind != TokenKind::End;) {
      stop();
      const auto tokenStart = significant[i].range.begin;
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer))
        while (batch != separators.end() && *batch <= tokenStart && *batch < cursor) {
          context->sqlServerBatchBoundary();
          ++batch;
        }
      if (tokenStart >= cursor)
        break;
      if (isSymbol(significant[i], ";")) {
        keepBegin = significant[i++].range.end;
        continue;
      }
      const auto begin = significant[i].range.begin;
      const bool isRoutine = isRoutineStart(dialect, significant, i, preludeLanguage);
      const auto useEnd = dialectMatches(dialect, DialectCompletionTag::SqlServer) && begin >= scannedBatch
          ? sqlServerUsePrefixEnd(significant, i, preludeLanguage) : 0;
      if (!useEnd && dialectMatches(dialect, DialectCompletionTag::SqlServer) && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        if (!isRoutine && sqlServerControlSyntax(significant, i, scannedBatch, preludeLanguage)) {
          if (cursor <= scannedBatch) {
            keepBegin = begin;
            keepEnd = scannedBatch;
            sqlServerControlBatch = true;
            break;
          }
          chargeStatement();
          // A PRINT-only batch (including IF/ELSE) cannot change the
          // database or table definitions. Keep the preceding USE across
          // GO, but retain the barrier for dynamic SQL and unknown effects.
          bool messagesOnly = false;
          if (preludeLanguage.extension == SqlExtension::None &&
              (wordAt(significant, i, "PRINT") || wordAt(significant, i, "IF") || wordAt(significant, i, "BEGIN"))) {
            const auto prior = parseRoutineForCompletion(dialect, normalized.substr(begin, scannedBatch - begin),
                                                         preludeLanguage, nullptr, true);
            messagesOnly = ideRoutineIsMessagesOnly(prior);
          }
          if (!messagesOnly) context->invalidate();
          inherited = true;
          keepBegin = scannedBatch;
          while (i < significant.size() && significant[i].range.begin < scannedBatch) ++i;
          continue;
        }
      }
      std::size_t end = begin;
      if (isRoutine) {
        chargeStatement();
        const auto length = dialectMatches(dialect, DialectCompletionTag::SqlServer) ? scannedBatch - begin : std::string::npos;
        auto previous = parseRoutineForCompletion(dialect, normalized.substr(begin, length), preludeLanguage);
        const auto prevMeta = inspectIdeRoutineHeader(previous);
        if (prevMeta.originEnd == 0) {
          std::size_t fallbackEnd = 0;
          if (!dialectMatches(dialect, DialectCompletionTag::SqlServer))
            fallbackEnd = fallbackRoutineBlockEnd(significant, i, cursor);
          if (fallbackEnd > begin) {
            end = fallbackEnd;
            if (dialectMatches(dialect, DialectCompletionTag::Oracle)) {
              std::size_t nextTok = i;
              while (nextTok < significant.size() && significant[nextTok].range.begin < end) ++nextTok;
              if (nextTok < significant.size() && isSymbol(significant[nextTok], "/") &&
                  significant[nextTok].range.end <= cursor) {
                end = significant[nextTok].range.end;
              }
            }
            // Isolate the broken preceding routine block without invalidating
            // catalog freshness so subsequent statements (e.g. SELECT * FROM)
            // still suggest tables and columns.
            keepBegin = end;
            while (i < significant.size() && significant[i].range.begin < end) ++i;
            continue;
          }
          break;
        }
        end = begin + prevMeta.originEnd;
        // A parsed dollar-quoted body can still take LANGUAGE and other
        // attributes. A partial suffix is not a new statement.
        if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) &&
            end <= cursor && normalized[end - 1] != ';' &&
            ideRoutineIsPostgresStringOrPlPgSql(previous))
          break;
        if (end > cursor || (end == cursor && normalized[end - 1] != ';')) {
          keepEnd = end;
          break;
        }
        // Only skip a client slash after the caret has passed it. The
        // preceding SQL range still ends at END; for edits and navigation.
        if (begin + prevMeta.scriptEnd <= cursor)
          end = begin + prevMeta.scriptEnd;
        if (previous.ok())
          previous = compileRoutinePrefix(dialect, normalized.substr(begin, length),
                                          preludeLanguage, context.get(), context->namesAtStatement(names));
        if (previous.ok()) {
          if (context->observe(previous))
            break;
        }
      } else {
        const auto trigger=triggerKeyword(significant,i);
        const bool packageDialect = dialectMatches(dialect, DialectCompletionTag::Oracle) || preludeLanguage.extension == SqlExtension::EdbAdvancedServer;
        auto next = packageDialect ? statementEndIndex({dialect, preludeLanguage.extension}, significant, i)
                   : trigger ? triggerTerminator(significant, *trigger + 1) : i;
        while (!useEnd && next < significant.size() &&
               significant[next].kind != TokenKind::End &&
               !isSymbol(significant[next], ";"))
          ++next;
        end = useEnd ? useEnd : (next < significant.size() ? significant[next].range.end : normalized.size());
        const bool active = end > cursor || next >= significant.size() || significant[next].kind == TokenKind::End;
        if (active) {
          keepEnd = end;
          if (!dialectMatches(dialect, DialectCompletionTag::SqlServer)) break;
          end = sqlServerImplicitPrelude(normalized, significant, i, preludeLanguage);
          if (end == begin) break;
          // The implicit prefix ends before the statement being edited.
          // Never inspect the active statement's tokens as part of a
          // completed read, even if neither statement has a semicolon.
          next = std::size_t(std::lower_bound(significant.begin() + i, significant.end(), end,
              [](const Token &token, std::size_t at) { return token.range.begin < at; }) - significant.begin());
        } else if (!useEnd && plainPreludeRead(significant, i, next)) {
          keepBegin = end;
          i = next + 1;
          continue;
        }
        chargeStatement();
        auto previous = compile(dialect, normalized.substr(begin, end - begin),
                                preludeLanguage, context.get(), context->namesAtStatement(names));
        if (dialectMatches(dialect, DialectCompletionTag::SqlServer))
          for (std::size_t root = 1; root < previous->model.roots.size(); ++root) chargeStatement();
        if (previous->ok()) {
          for (auto root : previous->model.roots) {
            const auto &statement = previous->model.at(root - 1);
            if (dialectMatches(dialect, DialectCompletionTag::TiDb)) rememberTiDbHistory(statement);
            if (context->observe(previous->model, root)) {
              context->invalidate();
              break;
            }
          }
          // Reapply deltas to the connection defaults, not to the previous
          // statement's mode. RESET must not retain an earlier override.
          preludeLanguage = options.language;
          context->applyLanguageOptions(preludeLanguage);
        } else if (useEnd || (!trigger && !plainPreludeRead(significant, i, next, previous.get()))) {
          // An unrecognized command may change schemas/session state. Do not
          // expose stale catalog suggestions past that uncertainty.
          context->invalidate();
        }
        if (active) {
          inherited = true;
          keepBegin = end;
          break;
        }
      }
      inherited = true;
      keepBegin = end;
      while (i < significant.size() && significant[i].range.begin < end)
        ++i;
    }
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer))
      while (batch != separators.end() && *batch < cursor) {
        context->sqlServerBatchBoundary();
        ++batch;
      }
    if (keepBegin > cursor || keepEnd < cursor)
      return;
    auto mask = [&](std::size_t begin, std::size_t end) {
      for (auto i = begin; i < end; ++i)
        if (normalized[i] != '\n' && normalized[i] != '\r')
          normalized[i] = ' ';
    };
    mask(0, keepBegin);
    mask(keepEnd, normalized.size());
    normalized.resize(source.size());
    if (repair.end > repair.begin)
      normalized.replace(repair.begin, repair.end - repair.begin, source, repair.begin, repair.end - repair.begin);
    clientSeparators = std::move(separators);
    source = std::move(normalized);
    context->applyLanguageOptions(options.language);
    names = context->namesAtStatement(std::move(names));
    if (inherited) {
      declarations = std::move(context);
      catalog = declarations.get();
    }
  }

void Completer::rememberTiDbHistory(const ModelStatement &statement) {
    if (!statement.ddl || (statement.kind != StatementKind::Drop && statement.kind != StatementKind::Truncate))
      return;
    const auto &ddl = *statement.ddl;
    const bool database = ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema;
    if (!database && ddl.object != ObjectKind::Table) return;
    const auto remember = [&](const auto &name) {
      if (!name.empty() && tiDbHistory.size() < 512)
        tiDbHistory.push_back({name, statement.context.database, database,
                               statement.kind == StatementKind::Truncate});
    };
    if (ddl.names.empty()) remember(ddl.name);
    else for (const auto &name : ddl.names) remember(name);
  }

void Completer::tiDbHistoricalNames(TiDbRecoveryAction action) {
    using Action = TiDbRecoveryAction;
    if (parameterPrefix || qualifier.size() > 1) return;
    const bool database = action == Action::FlashbackDatabase;
    for (const auto &item : tiDbHistory) {
      stop();
      if (item.databaseObject != database || (item.truncated && action == Action::RecoverTable)) continue;
      const auto &name = item.name.back();
      const auto &owner = item.name.size() == 2 ? item.name.front() : item.database;
      const auto description = item.truncated ? "earlier TRUNCATE in this script" : "earlier DROP in this script";
      const auto kind = database ? CompletionKind::Database : CompletionKind::Table;
      if (qualifier.empty()) {
        if (database || owner.empty() || fold(owner) == fold(names.database)) {
          add(name, spelling(name, quotedPrefix), description, kind, 150);
        } else if (!quotedPrefix) {
          add(owner + "." + name, spelling(owner) + "." + spelling(name), description, kind, 145);
        }
      } else if (!database && fold(qualifier.front()) == fold(owner)) {
        add(name, spelling(name, quotedPrefix), description, kind, 150);
      }
    }
  }

auto Completer::preparedSource(const std::vector<Token> &list, const Token &literal) -> bool {
    if (!mysqlPreparedLiterals() || literal.kind != TokenKind::String)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    if (pos == list.end() || !preparedSourcePrefix(list, index)) return false;
    if (!routineHeader)
      return index == 3 &&
             (list.size() == 4 || (list.size() == 5 && isSymbol(list.back(), ";")));
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source, options.language, &site);
    return site.preparedSqlLiteral;
  }

auto Completer::routineDynamicPrefix(const std::vector<Token> &list, std::size_t at) const -> bool {
    if (!allowEmbeddedSql || !routineHeader ||
        !(dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird) ||
          (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && (base || options.language.supportsGaussProcedures(dialect)))))
      return false;
    auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto previousWord = [&](std::string_view word) {
      while (preceding != list.begin()) {
        --preceding;
        if (preceding->kind != TokenKind::Comment)
          return preceding->kind == TokenKind::Word && fold(preceding->value) == word;
      }
      return false;
    };
    if (dialectMatches(dialect, DialectCompletionTag::Firebird)) {
      if (preceding != list.begin() && isSymbol(*(preceding - 1), "(")) --preceding;
      return previousWord("STATEMENT") && previousWord("EXECUTE");
    }
    if (dialectMatches(dialect, DialectCompletionTag::Oracle)) {
      const auto saved = preceding;
      if (previousWord("FOR")) return true;
      preceding = saved;
      if (!previousWord("IMMEDIATE")) return false;
    }
    return previousWord("EXECUTE");
  }

auto Completer::sqlServerDynamicPrefix(const std::vector<Token> &list, std::size_t at) const -> TsqlLiteralContext {
    if (!allowEmbeddedSql || !dialectMatches(dialect, DialectCompletionTag::SqlServer)) return TsqlLiteralContext::None;
    const auto preceding = std::lower_bound(list.begin(), list.end(), at,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    auto index = std::size_t(preceding - list.begin());
    if (index >= 2 && isSymbol(list[index - 1], "(") &&
        (wordAt(list, index - 2, "EXEC") || wordAt(list, index - 2, "EXECUTE")))
      return TsqlLiteralContext::Execute;
    if (index >= 2 && isSymbol(list[index - 1], "=") && list[index - 2].kind == TokenKind::Parameter)
      index -= 2;
    if (index && ident(list[index - 1]) && fold(list[index - 1].value) == "SP_EXECUTESQL")
      return TsqlLiteralContext::SpExecuteSql;
    return TsqlLiteralContext::None;
  }

void Completer::completeSqlServerDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String ||
        sqlServerDynamicPrefix(list, literal.range.begin) == TsqlLiteralContext::None) return;
    NameCompletionProbe site{literal.range.begin};
    if (routineHeader) {
      const auto body = compileRoutineForCompletion(dialect, source, options.language, catalog,
                                                    names, literal.range.begin, nullptr, &site, sqlServerControlBatch);
      if (inspectIdeRoutineHeader(body).isFunction) return;
    } else {
      compileWithNameCompletion(dialect, source, options.language, catalog, names, site);
    }
    if (!site.sqlServerDynamicLiteral) return;
    completeSqlLiteral(literal, &site);
  }

void Completer::completeSqlLiteral(const Token &literal, NameCompletionProbe *embeddedScope) {
    const auto map = SqlLiteralMap::create(dialect, options.language, source, literal.range,
                                          literal.value.size(), [&] { stop(); });
    if (!map) return;
    const auto decodedCursor = map->decodedOffset(cursor);
    if (!decodedCursor) return;
    auto payloadOptions = options;
    payloadOptions.snippets = false;
    auto payloadNames = names;
    payloadNames.clearLocalSymbols();
    payloadNames.sqlServerTables.reset();
    payloadNames.sqlServerTablesComplete = false;
    payloadNames.sqlServerScalars.reset();
    payloadNames.sqlServerScalarsComplete = false;
    payloadNames.environment = SemanticEnvironment::Sql;
    if (embeddedScope && embeddedScope->sqlServerDynamicDatabase &&
        key(payloadNames.database) != key(*embeddedScope->sqlServerDynamicDatabase)) {
      payloadNames.database = *embeddedScope->sqlServerDynamicDatabase;
      payloadNames.schema.clear();
      payloadNames.routines.clear();
    }
    if (embeddedScope) {
      bindSqlServerDynamicLocals(payloadNames, embeddedScope->sqlServerDynamicParameters, catalog);
      payloadNames.sqlServerScalars.reset();
      for (const auto &parameter : embeddedScope->sqlServerDynamicParameters) {
        stop();
        if (parameter.readOnly) continue;
        auto id = static_cast<std::uint32_t>(payloadNames.locals.size() + 1);
        const auto valueType = parameter.type ? valueCategory(*parameter.type) : ValueType::Unknown;
        payloadNames.locals.push_back({{parameter.name}, id, valueType, parameter.type});
      }
    }
    Completer payloadCompleter(dialect, literal.value, *decodedCursor, catalog, std::move(payloadNames),
                               std::move(payloadOptions), false);
    if (embeddedScope)
      payloadCompleter.embeddedSqlParameters = std::move(embeddedScope->sqlServerDynamicParameters);
    auto nested = payloadCompleter.run();
    // Only compiler candidates pass through the literal's encoding map.
    // Never allow a host to paste an unescaped template into its contents.
    nested.statementAbbreviation = false;
    auto remap = [&](SourceRange &range) {
      const auto original = map->sourceRange(range);
      if (!original) return false;
      range = *original;
      return true;
    };
    for (auto &diagnostic : nested.diagnostics)
      if (!remap(diagnostic.range)) diagnostic.range = {cursor, cursor};
    if (!remap(nested.replacement)) nested.replacement = {cursor, cursor};
    nested.items.erase(std::remove_if(nested.items.begin(), nested.items.end(),
        [&](CompletionItem &item) {
          stop();
          if (!remap(item.replacement)) return true;
          if (item.cursor > item.insertText.size() ||
              item.selection > item.insertText.size() - item.cursor) return true;
          const auto selectionEnd = item.cursor + item.selection;
          std::string encoded;
          const std::string_view insertion = item.insertText;
          map->appendEncoded(encoded, insertion.substr(0, item.cursor));
          const auto caret = encoded.size();
          map->appendEncoded(encoded, insertion.substr(item.cursor, item.selection));
          item.selection = encoded.size() - caret;
          item.cursor = caret;
          map->appendEncoded(encoded, insertion.substr(selectionEnd));
          if (quoteCollision(map->contents(), item.replacement, encoded, map->closingDelimiter()) ||
              quoteCollision({base, base + code.size()}, item.replacement, encoded, bodyDelimiter))
            return true;
          item.insertText = std::move(encoded);
          return false;
        }), nested.items.end());
    result = std::move(nested);
  }

auto Completer::duckDbNameListAt(const std::vector<Token> &significant, std::size_t offset) const -> bool {
    auto i = std::size_t(std::lower_bound(significant.begin(), significant.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; }) - significant.begin());
    while (i >= 2 && isSymbol(significant[i - 1], ",") &&
           significant[i - 2].kind == TokenKind::String)
      i -= 2;
    if (i < 3 || !isSymbol(significant[i - 1], "[") || !isSymbol(significant[i - 2], "("))
      return false;
    i -= 2;
    while (i > 1 && isSymbol(significant[i - 1], "(")) --i;
    return wordAt(significant, i - 1, "COLUMNS") &&
        (i < 2 || !isSymbol(significant[i - 2], "."));
  }

auto Completer::projectionMarker() -> bool {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return false;
    // The SQL Server probe can lower a qualified marker to a method
    // placeholder. Compare its full source span rather than its spelling.
    const auto offset = routineQueryContext ? 0 : base;
    if (before.size() < qualifier.size() * 2) return false;
    const auto probe = result.replacement.begin + std::size_t(starSpaceBefore);
    const auto begin = qualifier.empty() ? probe :
        before[before.size() - qualifier.size() * 2].range.begin;
    const auto end = probe + marker.size();
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      if (expr.origin.begin + offset == begin && expr.origin.end + offset == end &&
          !projection.sqlServerAssignment) return true;
    }
    return false;
  }

} // namespace quesail::sql::compiler::completion_detail

namespace quesail::sql::compiler::completion_detail {
CompletionResult runCompleteSqlWithCstFastPath(Dialect, std::string, std::size_t,
                                               const CatalogSnapshot *, NameResolutionContext, CompletionOptions);
} // namespace quesail::sql::compiler::completion_detail
namespace quesail::sql::compiler {
CompletionResult completeSql(Dialect d, std::string source, std::size_t cursor,
                             const CatalogSnapshot *catalog, NameResolutionContext names,
                             CompletionOptions options) {
  auto &contributorRegistry = globalCompletionContributorRegistry();
  const bool hasContributors = contributorRegistry.count() > 0;
  std::string sourceSnapshot;
  const SqlExtension extension = options.language.extension;
  const KeywordCase keywordCase = options.keywordCase;
  const bool automatic = options.automatic;
  const std::size_t maxItems = options.maxItems;
  if (hasContributors) sourceSnapshot = source;

  CompletionResult result = completion_detail::runCompleteSqlWithCstFastPath(
      d, std::move(source), cursor, catalog, std::move(names), std::move(options));

  if (hasContributors && !result.suppressed) {
    const bool stopped = std::any_of(
        result.diagnostics.begin(), result.diagnostics.end(),
        [](const Diagnostic &diag) { return diag.code == DiagnosticCode::Stopped; });
    if (!stopped) {
      std::size_t prefixBegin = result.replacement.begin;
      std::size_t prefixEnd = std::min(cursor, result.replacement.end);
      if (prefixBegin > prefixEnd || prefixEnd > sourceSnapshot.size()) {
        prefixEnd = std::min(cursor, sourceSnapshot.size());
        prefixBegin = prefixEnd;
        while (prefixBegin > 0 &&
               completion_detail::wordByte(static_cast<unsigned char>(sourceSnapshot[prefixBegin - 1]))) {
          --prefixBegin;
        }
      }
      CompletionContributorContext ctx;
      ctx.profile = DialectProfile{d, extension};
      ctx.source = sourceSnapshot;
      ctx.cursor = std::min(cursor, sourceSnapshot.size());
      ctx.prefix = std::string_view(sourceSnapshot).substr(prefixBegin, prefixEnd - prefixBegin);
      ctx.replacement = result.replacement;
      ctx.catalog = catalog;
      ctx.keywordCase = keywordCase;
      ctx.automatic = automatic;
      contributorRegistry.runPipeline(ctx, result.items, maxItems);
    }
  }
  return result;
}
const char *completionKindName(CompletionKind k) {
  switch (k) {
  case CompletionKind::Keyword: return "keyword";
  case CompletionKind::Snippet: return "snippet";
  case CompletionKind::Schema: return "schema";
  case CompletionKind::Table: return "table";
  case CompletionKind::View: return "view";
  case CompletionKind::Column: return "column";
  case CompletionKind::Alias: return "alias";
  case CompletionKind::Function: return "function";
  case CompletionKind::Procedure: return "procedure";
  case CompletionKind::Cursor: return "cursor";
  case CompletionKind::Label: return "label";
  case CompletionKind::Statistic: return "statistic";
  case CompletionKind::PreparedStatement: return "prepared-statement";
  case CompletionKind::Variable: return "variable";
  case CompletionKind::RoutineParameter: return "parameter";
  case CompletionKind::Type: return "type";
  case CompletionKind::Database: return "database";
  case CompletionKind::MaterializedView: return "materializedView";
  case CompletionKind::Index: return "index";
  case CompletionKind::Sequence: return "sequence";
  case CompletionKind::Trigger: return "trigger";
  case CompletionKind::Synonym: return "synonym";
  case CompletionKind::Package: return "package";
  case CompletionKind::Event: return "event";
  case CompletionKind::TableGroup: return "tableGroup";
  }
  return "unknown";
}
} // namespace quesail::sql::compiler
