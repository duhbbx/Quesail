#include "completion_internal.hpp"
#include "mysql_variables.hpp"
#include "postgres_body_prefix.hpp"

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
    if ((!dialectMatches(dialect, DialectCompletionTag::Sqlite) && (!mysql(dialect) || dialectMatches(dialect, DialectCompletionTag::TiDb))) ||
        !wordAt(list,start,"CREATE")) return {};
    auto i=start+1;
    if (dialectMatches(dialect, DialectCompletionTag::Sqlite) && (wordAt(list,i,"TEMP") || wordAt(list,i,"TEMPORARY"))) ++i;
    if (dialectMatches(dialect, DialectCompletionTag::MariaDb) && wordAt(list,i,"OR") && wordAt(list,i+1,"REPLACE")) i+=2;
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
      if (!analyzed->syntaxValid || analyzed->statements.size() != 1 ||
          analyzed->model.roots.size() != 1 || analyzed->model.empty() ||
          analyzed->diagnostics.empty()) return false;
      for (const auto &diagnostic : analyzed->diagnostics)
        if (diagnostic.code != DiagnosticCode::UnknownColumn &&
            diagnostic.code != DiagnosticCode::AmbiguousColumn &&
            diagnostic.code != DiagnosticCode::UnknownTable) return false;
      // Include CTEs, set operands and nested queries. A SELECT root alone
      // says nothing about writes or variable assignments below it.
      for (const auto &query : analyzed->model) {
        stop();
        if (query.kind != StatementKind::Select || query.ddl || query.target || query.selectInto ||
            query.outputInto || query.mysqlSelectInto || query.mysqlExpressionWrites ||
            !query.oracleBulkSelectInto.empty() || query.sqlServerAssignsFromSelect() ||
            !query.rowLocks.empty() || query.clickHouseOutput || query.clickHouseSettings) return false;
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
          switch (query.expressions[id].kind) {
          case ExprKind::Parameter: {
            const auto &read = query.expressions[id];
            const auto &locals = query.context.sqlServerScalars;
            if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || !read.sqlServerOrEmpty().scalar || !locals ||
                *read.sqlServerOrEmpty().scalar >= locals->size() ||
                !sqlServerScalarNameEquals(query.context, read.value,
                                           locals->at(*read.sqlServerOrEmpty().scalar).variable.name))
              return false;
            boundBatchReads.emplace(read.origin.begin, read.origin.end);
            break;
          }
          case ExprKind::Variable:
            if (!allowUserReads || !isCanonicalMySqlUserVariable(query.expressions[id].value))
              return false;
            break;
          case ExprKind::Name: case ExprKind::Number: case ExprKind::String:
          case ExprKind::Null: case ExprKind::Boolean: case ExprKind::BinaryLiteral:
          case ExprKind::Star: case ExprKind::Unary: case ExprKind::Binary:
          case ExprKind::Between: case ExprKind::In: case ExprKind::IsNull:
          case ExprKind::Case: case ExprKind::Subquery: case ExprKind::Exists:
          case ExprKind::Row: case ExprKind::Quantified: case ExprKind::TruthTest:
          case ExprKind::LikeEscape:
            break;
          default:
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
    Compilation prefix(dialect, normalized.substr(begin, cursor - begin), std::move(language), "<completion prefix>");
    lex(prefix);
    if (!prefix.diagnostics.empty()) return begin;
    createParser(prefix)->parse();
    auto next = tokens.begin() + first + 1;
    auto boundary = begin;
    for (const auto &statement : prefix.statements) {
      const auto parsedEnd = begin + statement.range.end;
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
            const auto &nodes = prior.ast.nodes;
            messagesOnly = prior.ok() && prior.ast.body && std::all_of(nodes.begin() + 1, nodes.end(),
                [](const auto &node) {
                  return node.kind == ProceduralKind::Block || node.kind == ProceduralKind::If ||
                         node.kind == ProceduralKind::TsqlPrint;
                });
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
        if (previous.ast.origin.end == 0)
          break;
        end = begin + previous.ast.origin.end;
        // A parsed dollar-quoted body can still take LANGUAGE and other
        // attributes. A partial suffix is not a new statement.
        if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !previous.ast.edbSpl &&
            end <= cursor && normalized[end - 1] != ';' &&
            (previous.ast.postgresBody == PostgresRoutineBody::SqlString ||
             previous.ast.postgresBody == PostgresRoutineBody::PlPgSql))
          break;
        if (end > cursor || (end == cursor && normalized[end - 1] != ';')) {
          keepEnd = end;
          break;
        }
        // Only skip a client slash after the caret has passed it. The
        // preceding SQL range still ends at END; for edits and navigation.
        if (begin + previous.ast.scriptEnd() <= cursor)
          end = begin + previous.ast.scriptEnd();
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
          for (std::size_t root = 1; root < previous->statements.size(); ++root) chargeStatement();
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
        } else if (useEnd || !plainPreludeRead(significant, i, next, previous.get())) {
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
      if (body.ast.function) return;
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

void Completer::recoverProjectionStar() {
    if (result.replacement.begin != cursor || result.replacement.end != cursor || before.empty()) return;
    const bool left = before.back().range.end == cursor && isSymbol(before.back(), "*");
    if (!left && (cursor >= source.size() || source[cursor] != '*')) return;
    const auto count = before.size() - (left ? 1 : 0);
    if (!projectionStart(count)) return;
    auto next = nextCompletionToken();
    if (!left) {
      if (next == tokens.end() || !isSymbol(*next, "*") || next->range.begin != cursor) return;
      do { ++next; } while (next != tokens.end() && next->kind == TokenKind::Comment);
    }
    if (next == tokens.end() || !projectionEnd(*next)) return;
    const SourceRange star = left ? before.back().range : SourceRange{cursor, cursor + 1};
    starSpaceAfter = next->range.begin == star.end && !isSymbol(*next, ",");
    starSpaceBefore = before[count - 1].range.end == star.begin &&
                      !isSymbol(before[count - 1], ".") && !isSymbol(before[count - 1], ",");
    projectionStar = true;
    if (left) before.pop_back();
    result.replacement = star;
  }

void Completer::recoverIdentifierLookahead() {
    if (cursor >= base + code.size()) return;
    const auto length = base + code.size() - cursor;
    if (length + 2 > options.language.limits.sourceBytes) return;
    stop();
    const auto cut = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto kept = std::size_t(cut - tokens.begin());
    auto language = options.language;
    if (kept + 1 >= language.limits.tokens) return;
    language.limits.tokens -= kept;
    // A dummy left operand lets the regular clause guard inspect the suffix
    // without attributing any of its text to the prefix being completed.
    Compilation tail(dialect, "x " + code.substr(cursor - base), language, "<completion lookahead>");
    lex(tail, true, true);
    if (!tail.diagnostics.empty() || tail.tokens.empty()) return;
    if (detail::protectFollowingClause(tail.tokens, 2, 0)) {
      followingClause = true;
      result.replacement.end = cursor;
    }
    tokens.erase(cut, tokens.end());
    for (auto &token : tail.tokens) {
      if (token.range.begin < 2) continue;
      token.range.begin = cursor + (token.range.begin - 2);
      token.range.end = cursor + (token.range.end - 2);
      if (token.range.begin >= result.replacement.end) tokens.push_back(std::move(token));
    }
  }

auto Completer::scan() -> bool {
    if (source.size() > options.language.limits.sourceBytes) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    {},
                                    "completion source limit exceeded"});
      return false;
    }
    if (cursor > source.size() ||
        (cursor < source.size() &&
         (static_cast<unsigned char>(source[cursor]) & 0xc0) == 0x80)) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidEncoding,
           {cursor, cursor},
           "completion cursor must be on a UTF-8 boundary"});
      return false;
    }
    scriptPrelude();
    Compilation outer(dialect, source, options.language, "<completion>");
    auto unfinishedIdentifier = lex(outer, true, true);
    std::vector<Token> significant;
    PostgresBodyPrefix bodyPrefix;
    for (const auto &t : outer.tokens) {
      if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && t.range.end <= cursor) bodyPrefix.consume(t);
      significant.push_back(t);
    }
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    routineHeader = routineBodies &&
        (sqlServerControlBatch ||
         isRoutineStart(dialect, significant, 0, options.language));
    const bool damengTrigger = routineHeader && dialectMatches(dialect, DialectCompletionTag::Oracle) &&
        (wordAt(significant, 1, "TRIGGER") ||
         ((wordAt(significant, 1, "EDITIONABLE") || wordAt(significant, 1, "NONEDITIONABLE")) &&
          wordAt(significant, 2, "TRIGGER")) ||
         (wordAt(significant, 1, "OR") && wordAt(significant, 2, "REPLACE") &&
          (wordAt(significant, 3, "TRIGGER") ||
           ((wordAt(significant, 3, "EDITIONABLE") || wordAt(significant, 3, "NONEDITIONABLE")) &&
            wordAt(significant, 4, "TRIGGER")))));
    const auto retryWithClosed = [&](std::string closed) {
      result = Completer(dialect, std::move(closed), cursor, catalog, names,
                         options, true, false).run();
      return false;
    };
    if (mysqlPreparedLiterals() && recoverLiteral &&
        preparedSourcePrefix(significant, significant.size())) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (d.message == "unterminated quoted token" && at < cursor &&
            d.range.end == source.size() &&
            (source[at] == '\'' || (source[at] == '"' && !options.language.mysqlAnsiIdentifiers())))
          return retryWithClosed(source + source[at]);
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || d.message != "unterminated quoted token")
          continue;
        const auto context = sqlServerDynamicPrefix(significant, at);
        if (context == TsqlLiteralContext::None) continue;
        const auto opening = source[at];
        if (opening != '\'' && opening != 'N' && opening != 'n') continue;
        return retryWithClosed(source + (context == TsqlLiteralContext::Execute ? "')" : "'"));
      }
    }
    if (supportsJsonArrowCompletion() && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() ||
            d.message != "unterminated quoted token" ||
            source[at] != '\'' || !jsonArrowAt(significant, at))
          continue;
        auto litEnd = cursor;
        while (litEnd < source.size() && replacementWordByte(litEnd)) ++litEnd;
        auto closed = source;
        closed.insert(litEnd, 1, '\'');
        retryWithClosed(std::move(closed));
        if (result.replacement.end > litEnd) --result.replacement.end;
        return false;
      }
    }
    if ((dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird)) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || !routineDynamicPrefix(significant, at))
          continue;
        const bool alternative = d.message == "unterminated alternative string";
        const auto tail = std::string_view(source).substr(at);
        const auto delimiter = quesail::sql::detail::alternativeQuoteOffset(tail, dialectMatches(dialect, DialectCompletionTag::Oracle));
        const bool national = dialectMatches(dialect, DialectCompletionTag::Oracle) && tail.size() >= 2 &&
                              (tail[0] == 'n' || tail[0] == 'N') && tail[1] == '\'';
        if (alternative ? !delimiter : (d.message != "unterminated quoted token" || (tail[0] != '\'' && !national)))
          continue;
        return retryWithClosed(source + (alternative ? quesail::sql::detail::alternativeQuote(tail, delimiter).terminator : std::string("'")));
      }
    }
    if (options.language.extension == SqlExtension::DuckDb)
      for (const auto &diagnostic : outer.diagnostics) {
        const auto at = diagnostic.range.begin;
        if (diagnostic.message == "unterminated quoted token" && at < cursor &&
            source[at] == '\'' && duckDbNameListAt(significant, at)) {
          duckDbColumnLiteral = diagnostic.range;
          break;
        }
      }
    code = source;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineBodies && bodyPrefix.expectsBody()) {
      // An unfinished dollar body is lexically opaque to the outer SQL
      // parser. Recover it only at a routine or DO body boundary, and
      // keep ordinary strings and comments inside the body opaque.
      for (const auto &diagnostic : outer.diagnostics) {
        const auto start = diagnostic.range.begin;
        if (diagnostic.message != "unterminated dollar string" || start >= cursor)
          continue;
        const auto beforeBody = std::lower_bound(significant.begin(), significant.end(), start,
            [](const Token &token, std::size_t at) { return token.range.begin < at; });
        const auto headerEnd = std::size_t(beforeBody - significant.begin());
        auto headerStart = headerEnd;
        while (headerStart && !isSymbol(significant[headerStart - 1], ";")) --headerStart;
        if (!isRoutineStart(dialect, significant, headerStart, options.language)) continue;
        const auto tagEnd = source.find('$', start + 1);
        if (tagEnd == std::string::npos || tagEnd >= cursor)
          continue;
        auto delimiter = source.substr(start, tagEnd - start + 1);
        if (headerStart) {
          if (!recoverLiteral) continue;
          return retryWithClosed(source + delimiter);
        }
        missingBodyDelimiter = std::move(delimiter);
        bodyDelimiter = missingBodyDelimiter;
        base = tagEnd + 1;
        code = source.substr(base);
        break;
      }
    }
    for (const auto &t : outer.tokens)
      if (opaqueAtCursor(t)) {
        if (options.language.extension == SqlExtension::DuckDb && t.kind == TokenKind::String &&
            source[t.range.begin] == '\'' && duckDbNameListAt(significant, t.range.begin)) {
          duckDbColumnLiteral = t.range;
          break;
        }
        if (t.kind == TokenKind::String && source[t.range.begin] == '\'' &&
            jsonArrowAt(significant, t.range.begin)) {
          const bool unterminated = std::any_of(outer.diagnostics.begin(), outer.diagnostics.end(),
              [&](const Diagnostic &err) { return err.range.begin == t.range.begin; });
          std::size_t litEnd = t.range.end;
          if (unterminated) {
            litEnd = cursor;
            while (litEnd < source.size() && replacementWordByte(litEnd)) ++litEnd;
            if (recoverLiteral) {
              auto closed = source;
              closed.insert(litEnd, 1, '\'');
              retryWithClosed(std::move(closed));
              if (result.replacement.end > litEnd) --result.replacement.end;
              return false;
            }
          }
          jsonKeyLiteral = SourceRange{t.range.begin, litEnd};
          break;
        }
        if (preparedSource(significant, t) || trinoImmediateSource(significant, t) ||
            (t.kind == TokenKind::String && tiDbAdvisorSource(significant, t.range.begin))) {
          result.suppressed = true;
          completeSqlLiteral(t);
          return false;
        }
        if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineHeader && bodyPrefix.expectsBody() &&
            t.kind == TokenKind::String && source[t.range.begin] == '$') {
          auto tagEnd = source.find('$', t.range.begin + 1);
          if (tagEnd == std::string::npos)
            break;
          bodyDelimiter = source.substr(t.range.begin, tagEnd - t.range.begin + 1);
          base = tagEnd + 1;
          const auto end = t.range.end - bodyDelimiter.size();
          if (cursor < base || cursor > end) {
            result.suppressed = true;
            return false;
          }
          code = source.substr(base, end - base);
          break;
        }
        result.suppressed = true;
        if (dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird) ||
            options.language.supportsGaussProcedures(dialect))
          completeRoutineDynamicSource(significant, t);
        else if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) completeSqlServerDynamicSource(significant, t);
        return false;
      }
    std::unique_ptr<Compilation> embedded;
    if (base) {
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion code>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    if (detail::recoverCaretPunctuation(code, (embedded ? *embedded : outer).tokens, cursor - base)) {
      source.replace(base, code.size(), code);
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion punctuation>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    auto &lexed = embedded ? *embedded : outer;
    if (dialectMatches(dialect, DialectCompletionTag::Ydb)) options.language.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
    tokens = std::move(lexed.tokens);
    if (base)
      for (auto &token : tokens) {
        token.range.begin += base;
        token.range.end += base;
      }
    followingClause = detail::protectFollowingClause(tokens, cursor, options.recentInputBytes);
    if (catalog && dialectMatches(dialect, DialectCompletionTag::PostgreSql))
      detail::recoverDashedRelation(tokens, source, cursor, followingClause);
    const auto identifierEnd = [&] {
      auto end = cursor;
      while (end < base + code.size() && replacementWordByte(end))
        ++end;
      return end;
    };
    bool afterClosingQuote = false, quotedVariable = false, recoverLookahead = false;
    result.replacement = duckDbColumnLiteral.value_or(jsonKeyLiteral.value_or(SourceRange{cursor, cursor}));
    for (const auto &t : tokens) {
      if (t.range.begin > cursor || t.range.end < cursor ||
          (t.range.begin == cursor && t.kind != TokenKind::Identifier))
        continue;
      if (duckDbColumnLiteral && t.range.begin == duckDbColumnLiteral->begin) break;
      if (jsonKeyLiteral && t.range.begin == jsonKeyLiteral->begin) break;
      if (opaqueAtCursor(t) ||
          (t.kind == TokenKind::Number && t.range.begin < cursor)) {
        result.suppressed = true;
        if (base) completeRoutineDynamicSource(tokens, t);
        return false;
      }
      if (isInterSystemsSql(dialect) && isSymbol(t, "%") && t.range.end == cursor) {
        result.replacement = t.range;
        break;
      }
      if (damengTrigger && isSymbol(t, ":") && t.range.end == cursor) {
        result.replacement = t.range;
        parameterPrefix = true;
        break;
      }
      if (ident(t) || t.kind == TokenKind::Parameter ||
          t.kind == TokenKind::Variable || (mysql(dialect) && options.language.extension != SqlExtension::ClickHouse &&
                                             isSymbol(t, "@"))) {
        result.replacement = t.range;
        quotedPrefix = t.kind == TokenKind::Identifier;
        quotedVariable = t.kind == TokenKind::Variable && quotedUserVariableAt(t.range.begin);
        if (quotedPrefix || quotedVariable) {
          afterClosingQuote = cursor == t.range.end;
          // A missing close may pair with the opening quote of a later
          // identifier. Do not consume the intervening SQL on acceptance.
          if (cursor < t.range.end && t.range.end < base + code.size() &&
              replacementWordByte(t.range.end) &&
              ((unfinishedIdentifier && base + *unfinishedIdentifier >= t.range.end) ||
               (quotedVariable && std::any_of(lexed.diagnostics.begin(), lexed.diagnostics.end(),
                    [&](const auto &error) {
                      return error.message == "unterminated quoted token" &&
                             base + error.range.begin >= t.range.end;
                    })))) {
            result.replacement.end = identifierEnd();
            recoverLookahead = quotedPrefix && cursor > result.replacement.begin;
          }
        }
        parameterPrefix = t.kind == TokenKind::Parameter;
        break;
      }
    }
    // An unfinished identifier quote is intentionally recoverable; strings and
    // comments remain opaque, including their unfinished forms.
    for (const auto &d : lexed.diagnostics) {
      const auto at = base + d.range.begin;
      if (duckDbColumnLiteral && at == duckDbColumnLiteral->begin) continue;
      if (jsonKeyLiteral && at == jsonKeyLiteral->begin) continue;
      if (at >= cursor)
        continue;
      const auto ch = source[at];
      if (recoverLiteral && d.message == "unterminated quoted token" && d.range.end == code.size() &&
          (ch == '\'' || (ch == '"' && !options.language.mysqlAnsiIdentifiers())) && tiDbAdvisorSource(significant, at)) {
        auto closed = source;
        closed.insert(base + code.size(), 1, ch);
        return retryWithClosed(std::move(closed));
      }
      // Recover only an EXECUTE operand. The second pass still asks the
      // routine parser to prove this is a single dynamic command literal.
      if (recoverLiteral && dialectMatches(dialect, DialectCompletionTag::PostgreSql) && d.message == "unterminated dollar string" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at)) {
        const auto tagEnd = source.find('$', at + 1);
        if (tagEnd != std::string::npos && tagEnd < cursor) {
          auto closed = source;
          closed.insert(base + code.size(), source.substr(at, tagEnd - at + 1));
          return retryWithClosed(std::move(closed));
        }
      }
      if (recoverLiteral && d.message == "unterminated quoted token" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at) &&
          (ch == '\'' ||
           ((ch == 'E' || ch == 'e') && at + 1 < source.size() && source[at + 1] == '\''))) {
        auto closed = source;
        closed.insert(base + code.size(), 1, '\'');
        return retryWithClosed(std::move(closed));
      }
      if (const auto variable = unfinishedUserVariable(d, base)) {
        quotedVariable = true;
        result.replacement = *variable;
        if (d.message == "unterminated quoted token") result.replacement.end = identifierEnd();
        break;
      }
      if (unfinishedIdentifier && d.range.begin == *unfinishedIdentifier) {
        // A single missing close is not permission to replace a previous
        // statement or line. A warehouse token may also end at a newline.
        if (!recoverableIdentifier(at, base + d.range.end)) {
          result.suppressed = true;
          return false;
        }
        quotedPrefix = true;
        // An unfinished quote can extend the lexer diagnostic to EOF. Only
        // replace the identifier at the caret, keeping the SQL tail available
        // for scope recovery (including FROM after a projection).
        result.replacement = {at, identifierEnd()};
        recoverLookahead = true;
        break;
      }
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineHeader && ch == '$' &&
          at + 1 == cursor && d.message != "unterminated dollar string")
        continue;
      // A bare # or ## is an incomplete T-SQL table name. Recover only the
      // prefix at the caret. A hash in a MySQL comment remains opaque.
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && ch == '#' && cursor <= base + d.range.end &&
          d.message == "expected temporary table name") {
        result.replacement = {at, base + d.range.end};
        continue;
      }
      if (d.message == "unterminated quoted SQL token" ||
          d.message == "unterminated Couchbase SQL++ quoted token" ||
          ch == '\'' || ch == '"' || ch == '$' || ch == '`' ||
          (at + 1 < source.size() && source[at + 1] == '\'' &&
           (ch == 'q' || ch == 'Q' || ch == 'n' || ch == 'N' || ch == 'e' ||
            ch == 'E')) ||
          source.compare(at, 2, "/*") == 0 ||
          source.compare(at, 2, "--") == 0 || ch == '#') {
        result.suppressed = true;
        return false;
      }
      if (d.code == DiagnosticCode::InvalidEncoding) {
        result.diagnostics.push_back(d);
        return false;
      }
    }
    if (result.replacement.begin == cursor && result.replacement.end == cursor) {
      auto begin = cursor;
      while (begin > base &&
             replacementWordByte(begin - 1))
        --begin;
      const auto end = followingClause ? cursor : identifierEnd();
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && begin > base && source[begin - 1] == '@') {
        --begin;
        parameterPrefix = true;
      }
      result.replacement = {begin, end};
    }
    if (recoverLookahead) recoverIdentifierLookahead();
    prefix = source.substr(result.replacement.begin,
                           cursor - result.replacement.begin);
    if (quotedVariable && prefix.size() >= 2) {
      // Let the dialect lexer decode doubled delimiters and SQL-mode
      // dependent escapes. The candidate replaces the entire @ token.
      if (!afterClosingQuote) prefix += prefix[1];
      if (prefix.size() == 3 && prefix[1] == prefix[2]) {
        prefix = "@";
      } else {
        if (prefix.size() > maxVariablePrefix) return false;
        Compilation part(dialect, prefix, options.language, "<variable prefix>");
        lex(part, true, true);
        if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
            part.tokens.front().kind != TokenKind::Variable) return false;
        prefix = "@" + mySqlUserVariableName(part.tokens.front().value);
      }
    } else if (quotedPrefix && options.language.extension == SqlExtension::ClickHouse &&
               prefix.compare(0, 3, "\xe2\x80\x9c") == 0) {
      prefix.erase(0, 3);
      if (afterClosingQuote && prefix.size() >= 3) prefix.resize(prefix.size() - 3);
    } else if (quotedPrefix && escapedIdentifier(dialect, options.language) &&
               prefix.find('\\') != std::string::npos) {
      // Match decoded catalog names even when a prefix contains escaped
      // punctuation or Unicode. Never treat an incomplete escape as SQL.
      if (prefix.size() > 64 * 1024) return false;
      if (!afterClosingQuote) prefix += prefix.front();
      Compilation part(dialect, prefix, options.language, "<identifier prefix>");
      lex(part, true, true);
      if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
          part.tokens.front().kind != TokenKind::Identifier) {
        result.suppressed = true;
        return false;
      }
      prefix = part.tokens.front().value;
    } else if ((quotedPrefix || duckDbColumnLiteral || jsonKeyLiteral) && !prefix.empty()) {
      const char close = prefix[0] == '[' ? ']' : prefix[0];
      prefix.erase(0, 1);
      std::string unescaped;
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        unescaped += prefix[i];
        if ((prefix[i] == close || (quotedPrefix && options.language.extension == SqlExtension::SapIq &&
                                   prefix[i] == '\'')) &&
            i + 1 < prefix.size() && prefix[i + 1] == prefix[i])
          ++i;
      }
      prefix = std::move(unescaped);
      if (afterClosingQuote && !prefix.empty() && prefix.back() == close)
        prefix.pop_back();
    }
    for (const auto &t : tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End &&
          t.range.end <= result.replacement.begin)
        before.push_back(t);
    recoverProjectionStar();
    if (!before.empty() && before.back().value == ".") {
      auto i = before.size() - 1;
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2])) {
        qualifier = {canonical(before[i - 2]), ""};
        return true;
      }
      while (i > 0 && (ident(before[i - 1]) ||
          (dialectMatches(dialect, DialectCompletionTag::Oracle) &&
           before[i - 1].kind == TokenKind::Parameter && !before[i - 1].value.empty() &&
           before[i - 1].value.front() == ':'))) {
        qualifier.push_back(canonical(before[i - 1]));
        if (i < 2 || before[i - 2].value != ".")
          break;
        i -= 2;
      }
      std::reverse(qualifier.begin(), qualifier.end());
    }
    return true;
  }

auto Completer::pivotCompletionSite() -> PivotSite {
    const bool literalBuckets=unpivotNullOptions();
    if ((!literalBuckets && !dialectMatches(dialect, DialectCompletionTag::SqlServer)) || parameterPrefix || !qualifier.empty()) return PivotSite::None;
    const auto nearest=openColumnList();
    if (!nearest || !*nearest) return PivotSite::None;
    const auto pivotOpen=[&](auto opening) { return opening && wordAt(before,opening-1,"PIVOT"); };
    const auto end=before.size();
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && wordAt(before,*nearest-1,"FOR")) {
      const auto outer=openingParenthesis(*nearest);
      if (outer && pivotOpen(*outer)) {
        auto slot=*nearest+1;
        for (;slot+1<end && ident(before[slot]) && isSymbol(before[slot+1],",");slot+=2) {
          stop();
          ++pivotAxisWidth;
        }
        if (slot==end) return PivotSite::Axis;
      }
    }
    if (*nearest+1==end && *nearest>=3 && pivotOpen(*nearest-2) &&
        before[*nearest-1].kind==TokenKind::Word) return PivotSite::Argument;
    if (!pivotOpen(*nearest)) return PivotSite::None;
    auto at=*nearest+1;
    if (at==end) return PivotSite::Aggregate;
    if (at+1>=end || before[at].kind!=TokenKind::Word || !isSymbol(before[at+1],"(")) return PivotSite::None;
    at+=2;
    for (;at<end && !isSymbol(before[at],")");++at) {
      if ((at&63u)==0) stop();
      if (!ident(before[at]) && !isSymbol(before[at],".") && !isSymbol(before[at],"*")) return PivotSite::None;
    }
    if (at==end) return PivotSite::None;
    ++at;
    if (literalBuckets && at<end && !wordAt(before,at,"FOR")) {
      if (wordAt(before,at,"AS")) ++at;
      if (at==end || !ident(before[at])) return PivotSite::None;
      ++at;
    }
    if (at==end) return PivotSite::For;
    if (!wordAt(before,at++,"FOR")) return PivotSite::None;
    if (at==end) return PivotSite::Axis;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && unpivotNameList(end)==at)
      return PivotSite::In;
    return at+1==end && ident(before[at])?PivotSite::In:PivotSite::None;
  }

auto Completer::pivotCompletionSuffix() -> std::string {
    if (pivotSite!=PivotSite::Argument && pivotSite!=PivotSite::Axis) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";")) return {};
    std::string result=pivotSite==PivotSite::Argument?") FOR nvd_pivot_axis":"";
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql)) {
      const auto opening=openColumnList();
      if (pivotSite==PivotSite::Axis && opening && *opening && wordAt(before,*opening-1,"FOR"))
        result+=")";
      result+=" IN (";
      if (pivotAxisWidth>1) result+="(";
      for (std::size_t i=0;i<pivotAxisWidth;++i) result+=i?", NULL":"NULL";
      if (pivotAxisWidth>1) result+=")";
      result+=" AS nvd_bucket)) nvd_pivot_result";
    } else {
      result+=unpivotNullOptions()?" IN ('nvd' AS nvd_bucket)) nvd_pivot_result":
                                      " IN ([nvd_bucket])) AS nvd_pivot_result";
    }
    return result;
  }

auto Completer::namedWindowDefinition(std::size_t opening) -> bool {
    if (!namedWindowCompletion() || opening<3 ||
        !wordAt(before,opening-1,"AS") || !ident(before[opening-2])) return false;
    auto name=opening-2;
    while (name && !wordAt(before,name-1,"WINDOW")) {
      stop();
      if (name<3 || !isSymbol(before[name-1],",") || !isSymbol(before[name-2],")")) return false;
      const auto preceding=openingParenthesis(name-2);
      if (!preceding || *preceding<3 || !wordAt(before,*preceding-1,"AS") || !ident(before[*preceding-2]))
        return false;
      name=*preceding-2;
    }
    return name && wordAt(before,name-1,"WINDOW");
  }

auto Completer::expressionSuffix() -> std::string {
    const bool pg=dialectMatches(dialect, DialectCompletionTag::PostgreSql);
    auto object=1u;
    if (wordAt(before,0,"CREATE"))
      while (wordAt(before,object,"TEMP") || wordAt(before,object,"TEMPORARY") ||
             wordAt(before,object,"UNLOGGED") || wordAt(before,object,"GLOBAL") ||
             wordAt(before,object,"LOCAL")) ++object;
    const bool tableDdl=(wordAt(before,0,"CREATE") || wordAt(before,0,"ALTER")) &&
                        wordAt(before,object,"TABLE");
    const auto dorisCast = [&](std::size_t open) {
      return open && isSymbol(before[open], "(") && (open < 2 || !isSymbol(before[open - 2], ".")) &&
          (wordAt(before, open - 1, "CAST") ||
           (wordAt(before, open - 1, "TRY_CAST") && !detail::dorisBefore4(options.language)));
    };
    const bool dorisAccess = isDorisGrammar(options.language.extension) && !before.empty() &&
        (isSymbol(before.back(), "[") || isSymbol(before.back(), ".") || isSymbol(before.back(), ",") ||
         dorisCast(before.size() - 1));
    if ((!pg && !tableDdl && !windowOpening && !dialectMatches(dialect, DialectCompletionTag::Db2) && !dorisAccess) ||
        source.find_first_of("[(",base)>=result.replacement.begin) return {};
    std::vector<std::size_t> openings;
    std::size_t lastAs = 0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (dorisAccess && wordAt(before, i, "AS")) lastAs = i + 1;
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(" || (token.value=="[" && !isInterSystemsSql(dialect))) {
        if (openings.size()>=options.language.limits.nesting) return {};
        openings.push_back(i);
      }
      else if (token.value==")" || token.value=="]") {
        if (openings.empty() || before[openings.back()].value!=(token.value==")"?"(":"[")) return {};
        openings.pop_back();
      }
    }
    std::string suffix;
    if (windowOpening) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) {
        suffix+=before[*i].value=="["?']':')';
        if (*i==*windowOpening) return suffix;
      }
      return {};
    }
    if (dorisAccess && !tableDdl) {
      // Balance only unfinished access expressions in the probe. In
      // particular, a comma in a projection is not a function argument.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (isSymbol(before[open], "[")) suffix += ']';
        // Supply a target only in the disposable probe so a partially
        // typed receiver inside CAST can still see the following FROM.
        else if (open >= lastAs && dorisCast(open)) suffix += " AS STRING)";
        else if (open && (wordAt(before, open - 1, "ELEMENT_AT") ||
                          wordAt(before, open - 1, "STRUCT_ELEMENT")) &&
                 (open < 2 || !isSymbol(before[open - 2], "."))) suffix += ')';
        else break;
      }
      return suffix;
    }
    if (dialectMatches(dialect, DialectCompletionTag::Db2) && !tableDdl) {
      // Close only the pending navigation/ranking arguments in the analysis
      // copy. An unmatched outer query is not part of the OLAP invocation.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (!isSymbol(before[open], "(") || !open) break;
        suffix += ')';
        if (before[open - 1].kind != TokenKind::Word ||
            (open >= 2 && isSymbol(before[open - 2], "."))) continue;
        const auto op = builtinOperator(dialect, {fold(before[open - 1].value)}, {false}, 0);
        if (op && op->kind == RoutineKind::Window) return suffix;
      }
      return {};
    }
    if (std::any_of(openings.begin(),openings.end(),[&](auto i) {
          return isSymbol(before[i],"(") &&
              ((tableDdl && i && wordAt(before,i-1,"CHECK")) ||
               (pg && i>=2 && wordAt(before,i-2,"WITHIN") && wordAt(before,i-1,"GROUP")));
        })) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) suffix+=before[*i].value=="["?']':')';
      return suffix;
    }
    if (!pg) return {};
    for (auto it=openings.rbegin();it!=openings.rend();++it) {
      if (before[*it].value=="[") {
        suffix+=']';
        continue;
      }
      if (*it<2 || before[*it-1].kind!=TokenKind::Word || before[*it-2].kind!=TokenKind::Symbol) break;
      const auto quantifier=fold(before[*it-1].value);
      const auto &op=before[*it-2].value;
      if ((quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL") ||
          (op!="=" && op!="<>" && op!="!=" && op!="<" && op!=">" && op!="<=" && op!=">=")) break;
      suffix+=')';
    }
    return suffix;
  }

void Completer::findCaseFrames() {
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || (isSymbol(token,"[") && !isInterSystemsSql(dialect))) {
        ++depth;
        continue;
      }
      if (isSymbol(token,")") || isSymbol(token,"]")) {
        if (depth) --depth;
        while (!caseFrames.empty() && caseFrames.back().depth>depth) caseFrames.pop_back();
        continue;
      }
      if (isSymbol(token,";")) {
        caseFrames.clear();
        continue;
      }
      auto *active=!caseFrames.empty() && caseFrames.back().depth==depth?&caseFrames.back():nullptr;
      if (wordAt(before,i,"CASE") && i) {
        const auto &previous=before[i-1];
        static const std::set<std::string> operators{
            "(", "[", ",", "=", ":=", "+", "-", "*", "/", "||", ">", "<", ">=", "<=", "<>", "!="};
        static const std::set<std::string> expressionAfter{
            "SELECT","DISTINCT","ALL","WHEN","WHERE","AND","OR","NOT","ON","HAVING","RETURN","RETURNING","DEFAULT"};
        const bool beginsExpression=(previous.kind==TokenKind::Symbol && operators.count(previous.value)) ||
            (previous.kind==TokenKind::Word && expressionAfter.count(fold(previous.value))) ||
            (active && active->anchor==i-1 &&
             (active->phase==CasePhase::Result || active->phase==CasePhase::Fallback));
        if (beginsExpression && caseFrames.size()<options.language.limits.nesting)
          caseFrames.push_back({depth,i});
        continue;
      }
      if (!active) continue;
      if (wordAt(before,i,"END")) {
        caseFrames.pop_back();
      } else if (wordAt(before,i,"WHEN") &&
                 (active->phase==CasePhase::Subject || active->phase==CasePhase::Result)) {
        *active={depth,i,CasePhase::Condition};
      } else if (wordAt(before,i,"THEN") && active->phase==CasePhase::Condition) {
        *active={depth,i,CasePhase::Result};
      } else if (wordAt(before,i,"ELSE") && active->phase==CasePhase::Result) {
        *active={depth,i,CasePhase::Fallback};
      } else if (active->phase==CasePhase::Condition && wordAt(before,i,"BETWEEN")) {
        active->pendingBetween=true;
      } else if (wordAt(before,i,"AND")) {
        active->pendingBetween=false;
      }
    }
    if (caseFrames.empty() || caseFrames.back().depth!=depth) caseFrames.clear();
    else {
      const auto outer=std::find_if(caseFrames.begin(),caseFrames.end(),[&](const auto &item) {
        return item.depth==depth;
      });
      caseFrames.erase(caseFrames.begin(),outer);
    }
  }

auto Completer::caseRecoverySuffix() const -> std::string {
    if (caseFrames.empty()) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";") &&
        !isSymbol(*next,")") && !isSymbol(*next,",") &&
        !(next->kind==TokenKind::Word && (fold(next->value)=="FROM" || fold(next->value)=="AS")))
      return {};
    std::string suffix;
    for (auto frame=caseFrames.rbegin();frame!=caseFrames.rend();++frame) {
      if (frame->phase==CasePhase::Subject) suffix+=" WHEN NULL THEN NULL";
      else if (frame->phase==CasePhase::Condition) {
        if (frame->pendingBetween) suffix+=" AND NULL";
        suffix+=" THEN NULL";
      }
      suffix+=" END";
    }
    return suffix;
  }

auto Completer::postgresOpenSubscriptTarget() -> bool {
    std::size_t depth=0;
    bool update=false, target=false;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || isSymbol(token,"[")) ++depth;
      else if ((isSymbol(token,")") || isSymbol(token,"]")) && depth) --depth;
      else if (!depth) {
        if (wordAt(before,i,"UPDATE")) update=true;
        else if (update && (wordAt(before,i,"SET") || isSymbol(token,","))) target=true;
        else if (isSymbol(token,"=")) target=false;
        else if (isSymbol(token,";") || wordAt(before,i,"FROM") || wordAt(before,i,"RETURNING") ||
                 wordAt(before,i,"WHERE")) update=target=false;
      }
    }
    return update && target;
  }

auto Completer::sqlServerOutputSuffix() -> std::string_view {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || before.empty() ||
        (!wordAt(before,0,"WITH") && !wordAt(before,0,"INSERT") && !wordAt(before,0,"MERGE"))) return {};
    bool insert=wordAt(before,0,"INSERT"), merge=wordAt(before,0,"MERGE"), output=false;
    std::size_t depth=0;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) ++depth;
      else if (isSymbol(before[i],")") && depth) --depth;
      else if (!depth) {
        if (!insert && !merge) {
          if (wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE") || wordAt(before,i,"SELECT")) return {};
          insert=wordAt(before,i,"INSERT");
          merge=wordAt(before,i,"MERGE");
        }
        if ((insert || merge) && wordAt(before,i,"OUTPUT")) output=true;
        if (output && (wordAt(before,i,"VALUES") || wordAt(before,i,"SELECT") ||
                       wordAt(before,i,"DEFAULT") || wordAt(before,i,"EXEC") ||
                       wordAt(before,i,"EXECUTE") || isSymbol(before[i],";"))) return {};
      }
    }
    if (!output || depth) return {};
    const auto next=nextCompletionToken();
    if (next==tokens.end() || next->kind==TokenKind::End) return merge?";":" DEFAULT VALUES";
    if (insert && isSymbol(*next,";")) return " DEFAULT VALUES";
    return {};
  }

auto Completer::distinguishSources(VisibleRelation &previous, VisibleRelation &next) const -> bool {
    if (previous.depth != next.depth) return false;
    const auto left = detail::baseTableOwner(dialect, options.language.extension, previous.table);
    const auto right = detail::baseTableOwner(dialect, options.language.extension, next.table);
    if (names.olapCatalogs) {
      const auto first = detail::olapTablePath(previous.table, &names);
      const auto second = detail::olapTablePath(next.table, &names);
      if (!first.catalog.empty() && !second.catalog.empty() && !first.database.empty() &&
          !second.database.empty() && relationKey(std::string(first.catalog)) != relationKey(std::string(second.catalog))) {
        previous.catalogOwner = first.catalog;
        next.catalogOwner = second.catalog;
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
      if (!first.database.empty() && !second.database.empty() &&
          relationKey(std::string(first.database)) != relationKey(std::string(second.database))) {
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
    }
    if (left.empty() || right.empty() || relationKey(std::string(left)) == relationKey(std::string(right))) return false;
    previous.owner = left;
    next.owner = right;
    return true;
  }

auto Completer::locateDorisStruct(std::size_t probe) -> bool {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || before.empty()) return false;
    const bool dot = isSymbol(before.back(), ".");
    if (!dot && (quotedPrefix || (!isSymbol(before.back(), "[") && !isSymbol(before.back(), ","))))
      return false;
    for (const auto *program : programs) {
      for (const auto &query : program->queries) {
        for (const auto &access : query.expressions) {
          stop();
          if (access.operands.size() != 2 ||
              (access.kind != ExprKind::Subscript && access.kind != ExprKind::Call)) continue;
          const auto &key = query.expressions.at(access.operands.back());
          if (key.origin.begin != probe) continue;
          if (dot) {
            if (access.kind != ExprKind::Subscript || access.value != "." ||
                key.kind != ExprKind::String || key.value != marker) continue;
          } else {
            if (key.kind != ExprKind::Name || key.name.size() != 1 || key.name.front() != marker) continue;
            if (access.kind == ExprKind::Call) {
              if (access.routineResolved) continue;
              const auto op = builtinOperator(program->sourceProfile(query), access.name, access.nameQuoted, 2);
              if (!op || !isDorisGrammar(op->nativeProfile) ||
                  (op->name != "ELEMENT_AT" && op->name != "STRUCT_ELEMENT") ||
                  (op->name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))) continue;
            }
          }
          const auto &base = query.expressions.at(access.operands.front());
          if (!base.sqlType) continue;
          const auto &type = program->types.get(base.sqlType);
          if (type.arrayDimensions || !type.structured || type.structured->kind != StructuredTypeKind::Row)
            continue;
          dorisStructCompletion = type.structured;
          dorisKeyArgument = !dot;
          result.parsedScope = true;
          return true;
        }
      }
    }
    return false;
  }

void Completer::scopes() {
    const auto localBegin = result.replacement.begin - base,
               localEnd = result.replacement.end - base;
    const bool tsqlVariable = dialectMatches(dialect, DialectCompletionTag::SqlServer) && parameterPrefix &&
        !prefix.empty() && prefix.front() == '@';
    // Keep the @ sigil in SET. A bare identifier would parse as a
    // system setting on the left and a column reference on the right.
    const bool mysqlSetVariable = !routineHeader && mysql(dialect) && qualifier.empty() &&
        wordAt(before, 0, "SET") && !prefix.empty() && mySqlSessionVariableSite();
    const auto replacementMarker = tsqlVariable || mysqlSetVariable ? "@" + marker : marker;
    const bool usingSlot = joinColumnSlot();
    locateWildcardExclusion();
    locateDorisReplacement();
    locateDuckDbWildcard();
    unpivotInputClosings=unpivotInputDepth();
    pivotSite=pivotCompletionSite();
    windowOpening=activeWindowOpening();
    windowReference=windowReferenceAtCursor();
    findCaseFrames();
    auto replacementToken = replacementMarker;
    if (mysqlSetVariable && isSymbol(before.back(), ",") && !openColumnList()) {
      // Finish an empty top-level target in the probe only.
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
        replacementToken += " = NULL";
    }
    if (windowReference==WindowReference::Direct) replacementToken="()";
    if (windowReference==WindowReference::Copy) replacementToken.clear();
    const auto suffix=expressionSuffix();
    if (usingSlot || !suffix.empty()) {
      const bool target=dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !suffix.empty() && suffix.back()==']' &&
                        postgresOpenSubscriptTarget();
      const auto next = nextCompletionToken();
      // Complete an open list in the analysis copy, before a separator or comment.
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Symbol && next->value == ";")) {
        if (usingSlot) replacementToken += ")";
        else {
          replacementToken+=suffix;
          if (target) replacementToken+=" = NULL";
        }
      } else if (!usingSlot && isDorisGrammar(options.language.extension) &&
                 suffix == " AS STRING)" && isSymbol(*next, ")")) {
        // The editor may already have inserted the closing parenthesis.
        replacementToken += " AS STRING";
      } else if (!suffix.empty() && !usingSlot && next->kind==TokenKind::Word &&
                 (fold(next->value)=="FROM" || (target && (fold(next->value)=="WHERE" || fold(next->value)=="RETURNING")))) {
        replacementToken+=suffix;
        if (target) replacementToken+=" = NULL";
      }
    }
    if (unpivotInputClosings) {
      const auto next=nextCompletionToken();
      if (next==tokens.end() || next->kind==TokenKind::End || isSymbol(*next,";")) {
        replacementToken.append(unpivotInputClosings,')');
        if (!dialectMatches(dialect, DialectCompletionTag::Oracle)) replacementToken+=" AS nvd_unpivot_result";
      }
    }
    replacementToken+=pivotCompletionSuffix();
    replacementToken+=sqlServerOutputSuffix();
    replacementToken+=caseRecoverySuffix();
    replacementToken+=distinctOnRecoverySuffix();
    if (options.language.extension == SqlExtension::StarRocks && !before.empty() &&
        wordAt(before, before.size() - 1, "QUALIFY")) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          isSymbol(*next, ";") || isSymbol(*next, ")"))
        replacementToken += " = 1";
    }
    if (wildcardExclusionOpening || dorisReplacementOpening) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Word && fold(next->value) == "FROM"))
        replacementToken += ")";
    }
    if (options.language.extension == SqlExtension::ClickHouse) {
      const auto opening = openingParenthesis(before.size());
      if (opening && *opening > 0 && wordAt(before, *opening - 1, "INTERPOLATE")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
            (next->kind == TokenKind::Word && (fold(next->value) == "LIMIT" || fold(next->value) == "OFFSET")))
          replacementToken += ")";
      }
    }
    if (duckDbColumnLiteral || (options.language.extension == SqlExtension::DuckDb &&
        duckDbNameListAt(before, result.replacement.begin))) {
      replacementToken = "'" + marker + "'" + replacementToken.substr(marker.size());
    }
    replacementToken += duckDbWildcardRecovery();
    replacementToken.append(rowFunctionArgumentClosings(), ')');
    // The analysis copy and accepted completion use identical separators.
    // Probe offsets refer to the identifier, edit ranges to the original '*'.
    if (starSpaceBefore) replacementToken.insert(replacementToken.begin(), ' ');
    if (followingClause || starSpaceAfter) replacementToken += ' ';
    const auto probeBegin = result.replacement.begin + std::size_t(starSpaceBefore);
    const auto localProbe = probeBegin - base;
    auto patched = source;
    patched.replace(result.replacement.begin,
                    result.replacement.end - result.replacement.begin, replacementToken);
    const char *documentSuffix = "";
    if (dialectMatches(dialect, DialectCompletionTag::MySql) && result.replacement.end == source.size()) {
      std::size_t closed = 0;
      for (std::size_t i = before.size(); i > 1; --i) {
        const auto &token = before[i-1];
        if (token.kind != TokenKind::Symbol) continue;
        if (token.value == ")") {
          ++closed;
        } else if (token.value == "(") {
          if (closed) {
            --closed;
          } else {
            if (before[i-2].kind == TokenKind::Word && fold(before[i-2].value) == "JSON_TABLE")
              documentSuffix = ", '$' COLUMNS (nvd_json_value INT PATH '$')) AS nvd_json_table";
            break;
          }
        } else if (!closed && (token.value == "," || token.value == ";")) {
          break;
        }
      }
    }
    if (routineHeader) {
      patched += documentSuffix;
      // This suffix exists only in the completion copy. Recover declarations
      // from the partial AST even if the body has no END yet.
      if (!missingBodyDelimiter.empty())
        patched += ";" + missingBodyDelimiter;
      routineSite.offset = probeBegin;
      if (!dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
        if (!before.empty()) {
          const auto &last = before.back();
          // before contains only significant tokens. A comment or line
          // break after END does not change which block is being closed.
          afterRoutineEnd = last.kind == TokenKind::Word && fold(last.value) == "END";
          if (afterRoutineEnd)
            routineSite.offset = last.range.begin;
        }
      }
      NameCompletionProbe probe{probeBegin};
      routine = compileRoutineForCompletion(dialect, std::move(patched), options.language,
                                            catalog, names, probeBegin,
                                            &routineSite, &probe, sqlServerControlBatch);
      applyMySqlRoutineScope(routine.ast, names);
      // As with a schema-bound view, even a source in the current schema
      // needs a two-part spelling. Keep CTEs and table variables local.
      if (routine.ast.function && routine.ast.sqlServerSchemaBinding)
        probe.sqlServerSchemaBoundModule = true;
      nameSite = std::move(probe);
      if (nameSite.oracleOutputDestination) {
        routineSite.variableTarget = true;
        routineSite.oracleBulkDestination = *nameSite.oracleOutputDestination;
      }
      for (const auto &n : routine.model.nodes)
        if (!n.code.empty())
          programs.push_back(&n.code);
    }
    if (!routineHeader) {
      auto fragment = code;
      fragment.replace(localBegin, localEnd - localBegin, replacementToken);
      fragment += documentSuffix;
      NameCompletionProbe probe{localProbe};
      LanguageOptions probeLanguage = options.language;
      probeLanguage.expectedTokensCursor = localBegin;
      parsed = compileWithNameCompletion(dialect, std::move(fragment), probeLanguage, catalog, names, probe);
      if (auto retry = detail::recoverQueryTail(*parsed, probe)) {
        stop();
        NameCompletionProbe retryProbe{localProbe};
        auto recovered = compileWithNameCompletion(dialect, std::move(*retry), probeLanguage,
                                                   catalog, names, retryProbe);
        if (recovered->syntaxValid && !recovered->model.empty()) {
          parsed = std::move(recovered);
          probe = std::move(retryProbe);
        }
      }
      nameSite = std::move(probe);
    }
    if (parsed && !declarations && !parsed->model.empty()) {
      auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
      bool used = false;
      for (auto root : parsed->model.roots) {
        const auto &q = parsed->model.queries.at(root - 1);
        if (q.origin.end > localBegin)
          continue;
        if (q.ddl || q.package || q.transaction || q.role || q.mysqlHandler || q.mysqlSetTargets || q.mysqlLoadData ||
            q.mysqlFileOutput || q.mysqlSelectInto || q.mysqlExpressionWrites || q.oracleSession || q.oracleDatabaseLink ||
            q.sqlServerSet || q.postgresSearchPath || q.postgresRuntimeSetting || q.postgresNotification ||
            q.postgresRepack || q.postgresReindex || q.postgresPublication || q.postgresSubscription || q.postgresWalWait ||
            q.spannerChangeStream ||
            q.db2Schema || q.db2SetPath || q.db2SetIsolation || q.db2SetLockTimeout || q.firebirdSession ||
            q.kind == StatementKind::Call) {
          if (auto error = context->observe(parsed->model, root)) {
            result.diagnostics.push_back(*error);
            break;
          }
          used = true;
        }
      }
      if (used) {
        names = context->namesAtStatement(std::move(names));
        declarations = std::move(context);
        catalog = declarations.get();
      }
    }
    const auto *ordinary = parsed ? &parsed->model : nullptr;
    if (ordinary && !ordinary->empty())
      programs.push_back(ordinary);
    const ModelProgram *program = nullptr;
    const ModelStatement *chosen = nullptr;
    const ModelExpression *compositeInput = nullptr, *trinoField = nullptr;
    bool oracleRecordMember = false;
    if (locateDorisStruct(routineHeader ? probeBegin : localProbe)) return;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    if (options.language.extension == SqlExtension::ClickHouse) {
      for (const auto *p : programs) {
        for (const auto &q : p->queries) {
          for (const auto &access : q.expressions) {
            stop();
            if (!access.clickHouseOrEmpty().tupleReceiver) continue;
            bool argument = false;
            if (access.kind == ExprKind::ClickHouseTupleElement && access.operands.size() >= 2) {
              const auto &key = q.expressions.at(access.operands[1]);
              argument = access.value == "tupleElement";
              if (argument) {
                if (key.kind != ExprKind::Name || key.name.size() != 1 || key.name.front() != identifierMarker) continue;
              } else if (key.kind != ExprKind::String || key.value != identifierMarker) continue;
            } else if (!access.clickHouseOrEmpty().tupleColumnParts || access.name.empty() ||
                       access.name.back() != identifierMarker) continue;
            const auto &receiver = p->types.get(access.clickHouseOrEmpty().tupleReceiver);
            if (!receiver.structured) continue;
            const bool mapPath = access.clickHouseOrEmpty().tupleColumnParts &&
                                 receiver.structured->kind == StructuredTypeKind::Map;
            if (!mapPath && receiver.structured->kind != StructuredTypeKind::Row) continue;
            clickHouseTupleCompletion = receiver.structured;
            clickHouseTupleArgument = argument;
            result.parsedScope = true;
            return;
          }
        }
      }
    }
    if (usingSlot) {
      std::size_t matches = 0;
      for (const auto *p : programs)
        for (const auto &q : p->queries)
          for (const auto &join : q.relations) {
            stop();
            const auto count = std::count(join.usingColumns.begin(), join.usingColumns.end(), identifierMarker);
            if (!count) continue;
            matches += count;
            if (matches == 1) {
              usingQuery = &q;
              usingJoin = &join;
            }
          }
      if (matches != 1) {
        usingQuery = nullptr;
        usingJoin = nullptr;
      }
    }
    if (usingJoin) {
      result.parsedScope = true;
      return;
    }
    for (const auto *p : programs)
      for (const auto &q : p->queries)
        for (const auto &e : q.expressions)
          if (((e.kind == ExprKind::Name || e.kind == ExprKind::Db2OrderOf || e.kind == ExprKind::PostgresCompositeField ||
                e.kind == ExprKind::TrinoRowField || e.kind == ExprKind::OracleRecordField) &&
               std::find(e.name.begin(), e.name.end(), identifierMarker) !=
                   e.name.end()) ||
              (e.kind == ExprKind::Parameter && e.value == replacementMarker)) {
            program = p;
            chosen = &q;
            oracleRecordMember = e.kind == ExprKind::OracleRecordField;
            trinoField = e.kind == ExprKind::TrinoRowField || e.dialectOrEmpty().trinoRowColumnParts ? &e : nullptr;
            compositeInput = (oracleRecordMember || e.kind == ExprKind::PostgresCompositeField)
                ? &q.expressions.at(e.operands.front()) : nullptr;
            expressionSlot = true;
            if (dialectMatches(dialect, DialectCompletionTag::Oracle)) oracleSequenceCursor = std::size_t(&e - q.expressions.data());
            break;
          }
    if (!chosen)
      for (const auto *p : programs)
        for (const auto &q : p->queries) {
          const auto at = p == ordinary ? localProbe : probeBegin;
          const auto inMySqlLock = dialectMatches(dialect, DialectCompletionTag::MySql) && nameSite.kind == NameCompletionKind::LockRelation &&
              std::any_of(q.rowLocks.begin(), q.rowLocks.end(), [&](const auto &lock) {
                return lock.origin.begin <= at && at <= lock.origin.end;
              });
          if (((q.origin.begin <= at && q.origin.end >= at) || inMySqlLock) &&
            (!chosen || q.origin.end - q.origin.begin <
                            chosen->origin.end - chosen->origin.begin)) {
            program = p;
            chosen = &q;
          }
        }
    if (chosen && nameSite.sqlServerCursorUpdateColumns && chosen->sqlServerCursor && chosen->source)
      chosen = &program->at(chosen->source - 1);
    cursorQuery = chosen;
    if (dialectMatches(dialect, DialectCompletionTag::Db2) && chosen && program &&
        (nameSite.db2OrderSite == Db2OrderSite::Key || nameSite.db2OrderSite == Db2OrderSite::Designator) &&
        chosen->kind == StatementKind::Select && !chosen->setOperation && !chosen->valuesQuery) {
      // ORDER OF consumes a correlation name, not columns and not unrelated
      // catalog tables. An alias hides its source even if the CTE is in scope.
      for (const auto &entry : chosen->scope.tables) {
        stop();
        const auto &table = chosen->tables.at(entry.table);
        if (!entry.name.empty() &&
            db2OrderSource(*program, table, options.language.extension, nameSite.db2WindowOrder) ==
                Db2OrderSource::Ordered)
          db2OrderDesignators.push_back(entry.name);
      }
    }
    // CTE bodies and set operands are independent query scopes. A partially
    // typed table is still the completion marker, so set.recursive alone cannot
    // tell us that the cursor is at a legal self-reference site.
    if (chosen && qualifier.empty() && std::any_of(chosen->tables.begin(), chosen->tables.end(),
        [&](const auto &table) { return table.name.size() == 1 && table.name.front() == identifierMarker; })) {
      const bool pg = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.extension == SqlExtension::None;
      const auto mayReferenceSelf = [&] {
        if (!pg) return true;
        const auto nullable = detail::nullableJoinInputs(*chosen, [&] { stop(); });
        for (std::size_t i = 0; i < chosen->tables.size(); ++i) {
          const auto &input = chosen->tables[i];
          if (input.name.size() == 1 && input.name.front() == identifierMarker) return !nullable[i];
        }
        return false;
      };
      const auto offerSelf = [&](const std::string &name, QueryId id, bool recursive, bool aliases) {
        if (!id || id > program->queries.size()) return;
        const auto &body = program->queries[id - 1];
        if (!body.setOperation || body.setOperation->right != chosen->id || body.setOperation->recursive ||
            !detail::allowsRecursiveStep(dialect, options.language.extension, recursive, aliases, *body.setOperation))
          return;
        if (!body.ctes.empty() && (!pg || std::any_of(body.ctes.begin(), body.ctes.end(),
              [&](const auto &nested) { return nested.name == name; }))) return;
        if (pg && std::any_of(chosen->ctes.begin(), chosen->ctes.end(),
              [&](const auto &nested) { return nested.name == name; })) return;
        if (mayReferenceSelf()) nameSite.ctes.push_back(name);
      };
      for (const auto &owner : program->queries) {
        stop();
        for (const auto &cte : owner.ctes)
          offerSelf(cte.name, cte.query, owner.recursiveWith, !cte.columns.empty());
        if (pg && owner.ddl && owner.ddl->postgresRecursiveView && !owner.ddl->name.empty())
          offerSelf(owner.ddl->name.back(), owner.source, true, true);
      }
    }
    if (oracleSequenceCursor && chosen && program && chosen->kind == StatementKind::Select) {
      // A scalar subquery or one arm of a set operation is not an
      // independent projection. Mirror the direct INSERT/CTAS sources.
      for (const auto rootId : program->roots) {
        stop();
        const auto &root = program->at(rootId - 1);
        if (rootId == chosen->id || (root.source == chosen->id && detail::oracleSequenceSource(root))) {
          oracleSequenceProjection = true;
          break;
        }
      }
    }
    if (chosen && program && expressionSlot && options.snippets && prefix.empty() && !before.empty() &&
        before.back().kind == TokenKind::Symbol &&
        postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) != PostgresDistance::None) {
      const bool bits = postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) ==
                        PostgresDistance::BitVector;
      for (const auto &op : chosen->expressions) {
        stop();
        if (op.kind != ExprKind::Binary || op.value != before.back().value || op.operands.size() != 2) continue;
        const auto &right = chosen->expressions.at(op.operands.back());
        if (right.kind != ExprKind::Name || right.name.size() != 1 || right.name.front() != identifierMarker) continue;
        const auto &left = chosen->expressions.at(op.operands.front());
        auto type = program->types.get(left.sqlType);
        if (left.binding && !type.length && left.binding->scope && left.binding->scope <= program->queries.size()) {
          const auto &binding = *left.binding;
          const auto &tables = program->at(binding.scope - 1).tables;
          if (binding.table < tables.size()) {
            const auto &table = tables[binding.table].definition;
            if (table && binding.column < table->columns.size() && table->columns[binding.column].sqlType)
              type = *table->columns[binding.column].sqlType;
          }
        }
        if (options.language.extension == SqlExtension::CockroachDb && !postgresNativeType(type, "vector"))
          break;
        const auto kind = postgresVectorKind(type);
        if (kind != PostgresVectorKind::None && bits == (kind == PostgresVectorKind::Bit)) {
          distanceKind = kind;
          distanceWidth = type.length;
        }
        break;
      }
    }
    if (trinoField && chosen && program && !trinoField->name.empty() &&
        trinoField->name.back() == identifierMarker) {
      SqlType receiver;
      if (trinoField->kind == ExprKind::TrinoRowField) {
        receiver = program->types.get(chosen->expressions.at(trinoField->operands.front()).sqlType);
      } else {
        const auto *binding = trinoField->binding ? &*trinoField->binding :
            trinoField->extraOrEmpty().coalescedBindings.empty() ? nullptr : &trinoField->extraOrEmpty().coalescedBindings.front();
        if (binding) {
          const auto &table = program->at(binding->scope - 1).tables.at(binding->table).definition;
          if (table) {
            const auto &column = table->columns.at(binding->column);
            if (column.sqlType) receiver = *column.sqlType;
          }
        }
        for (std::size_t i = trinoField->dialectOrEmpty().trinoRowColumnParts; i + 1 < trinoField->name.size(); ++i) {
          if (receiver.arrayDimensions || !receiver.structured ||
              receiver.structured->kind != StructuredTypeKind::Row) break;
          const auto &row = *receiver.structured;
          const auto key = asciiUpper(trinoField->name[i]);
          std::optional<std::size_t> field;
          bool ambiguous = false;
          for (std::size_t j = 0; j < row.names.size(); ++j) {
            stop();
            if (asciiUpper(row.names[j]) != key) continue;
            ambiguous = field.has_value();
            field = j;
            if (ambiguous) break;
          }
          if (!field || ambiguous) { receiver = {}; break; }
          auto next = row.fields[*field];
          receiver = std::move(next);
        }
      }
      if (!receiver.arrayDimensions && receiver.structured && receiver.structured->kind == StructuredTypeKind::Row)
        trinoRowCompletion = std::move(receiver.structured);
    }
    if (nameSite.sqlServerMethodReceiver && chosen && program) {
      const auto range = *nameSite.sqlServerMethodReceiver;
      for (const auto &expression : chosen->expressions) {
        if (expression.origin.begin != range.begin || expression.origin.end != range.end) continue;
        sqlServerInstanceMethod = sqlServerMethodOwner(program->types.get(expression.sqlType).opaqueName);
        if (sqlServerInstanceMethod) break;
      }
    } else if (nameSite.sqlServerXmlWriteMethod && chosen && chosen->sqlServerScalarAssignment) {
      const auto &assignment = *chosen->sqlServerScalarAssignment;
      const auto &context = chosen->context;
      const SqlType *type = nullptr;
      if (assignment.localSymbol) {
        const auto local = std::find_if(context.localSymbols().begin(), context.localSymbols().end(), [&](const auto &binding) {
          return binding.symbol == assignment.localSymbol;
        });
        if (local != context.localSymbols().end()) type = local->sqlType.get();
      } else if (const auto index = sqlServerScalarIndex(context, assignment.variable.name)) {
        type = context.sqlServerScalars->at(*index).type.get();
      }
      if (type) sqlServerInstanceMethod = sqlServerMethodOwner(type->opaqueName);
    }
    if (compositeInput) {
      compositeFieldSite = punctuationCompletion = true;
      const auto field = [&](const std::string &name) {
        stop();
        add(name, spelling(name, quotedPrefix), oracleRecordMember ? "PL/SQL record field" : "composite field",
            CompletionKind::Column, 152);
      };
      if (oracleRecordMember) {
        const auto &input = *compositeInput;
        auto shape = input.oracleOrEmpty().subscriptReceiver ? input.oracleOrEmpty().subscriptReceiver->elementRecord
            : findProceduralRecordField(input.extraOrEmpty().localRecord, input.name.begin(), input.name.end()).nested;
        const auto at = program == ordinary ? localProbe : probeBegin;
        const bool bulkSelect = !chosen->oracleBulkSelectInto.empty();
        const auto &targets = bulkSelect ? chosen->oracleBulkSelectInto : chosen->returningInto;
        const bool bulkRoutineDestination = routineSite.variableTarget && routineSite.oracleBulkDestination;
        const bool returningDestination = bulkRoutineDestination || std::any_of(targets.begin(), targets.end(),
            [&](ExprId id) {
              const auto span = chosen->expressions.at(id).origin;
              return span.begin <= at && at < span.end;
            });
        const bool writable = !returningDestination || !input.localSymbol ||
            (input.localSymbol < routine.ast.symbols.size() &&
             routineSymbolWritable({dialect, options.language.extension}, routine.ast.symbols[input.localSymbol]));
        const auto bulkCollection = [](const auto &collection) {
          return collection && (collection->index.family == TypeFamily::Unknown ||
                                collection->index.family == TypeFamily::Integer);
        };
        if (shape) {
          result.truncated |= shape->columns.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; writable && i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i) {
            const auto &column = shape->columns[i];
            if (column.hidden) continue;
            if (returningDestination && (bulkRoutineDestination || bulkSelect || chosen->oracleBulkReturning) &&
                !bulkCollection(column.oracleCollection)) {
              if (!shape->nestedRecords) continue;
              const auto record = shape->nestedRecords->find(column.name);
              if (record == shape->nestedRecords->end() || !record->second ||
                  !std::all_of(record->second->columns.begin(), record->second->columns.end(), [&](const auto &member) {
                    return bulkCollection(member.oracleCollection);
                  }))
                continue;
            }
            field(column.name);
          }
        }
      } else if (compositeInput->kind == ExprKind::Row) {
        const auto count = compositeInput->operands.size();
        result.truncated |= count > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(count, options.maxCatalogEntries); ++i)
          field("f" + std::to_string(i + 1));
      } else if (const auto *shape = postgresCompositeDefinition(*program, *compositeInput, options.language)) {
        result.truncated |= shape->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i)
          if (!shape->columns[i].hidden) field(shape->columns[i].name);
      }
    }
    if (chosen && program == ordinary && ordinary && dialectMatches(dialect, DialectCompletionTag::MySql) &&
        std::any_of(ordinary->roots.begin(), ordinary->roots.end(), [&](auto id) {
          const auto &root = ordinary->at(id - 1);
          return root.mysqlExplain && root.mysqlExplain->schema && root.origin.begin < chosen->origin.begin &&
                 chosen->origin.end <= root.origin.end;
        })) {
      names.database = chosen->context.database;
      names.schema = chosen->context.schema;
    }
    std::map<std::string, std::size_t> shadowed;
    // SQLite can match an outer alias/column pair if the nearer relation
    // lacks the typed field. For a bare dot, keep the nearest list concise.
    bool sqliteLookup = dialectMatches(dialect, DialectCompletionTag::Sqlite) && qualifier.size() == 1 && !prefix.empty();
    std::size_t sqliteDepth = 0;
    std::size_t ancestors = 0;
    const std::vector<std::size_t> *visibleParent = nullptr;
    if (chosen && program != ordinary)
      routineQueryContext = &chosen->context;
    const auto at = program == ordinary ? localProbe : probeBegin;
    if (chosen && program && options.language.extension == SqlExtension::ClickHouse &&
        expressionSlot && qualifier.empty()) {
      // A CTE body has its own relation scope but can see preceding scalar
      // declarations in its enclosing WITH. Never reach into a sibling.
      for (const auto &query : program->queries) {
        stop();
        if (at < query.origin.begin || at >= query.origin.end) continue;
        for (const auto &item : query.clickHouseScalars) {
          stop();
          if (item.origin.end > at) break;
          if (clickHouseAliases.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          clickHouseAliases.push_back(item.name);
        }
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && routineQueryContext)
      oracleCollectionIndexSite = std::any_of(chosen->expressions.begin(), chosen->expressions.end(), [&](const auto &e) {
        if (!e.oracleOrEmpty().collectionSubscript) return false;
        const auto span = chosen->expressions.at(e.operands.back()).origin;
        return span.begin <= at && at < span.end;
      });
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && chosen) findOracleMacroOperand(*chosen, at);
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && chosen) {
      const auto covers=[&](const auto &projection) {
        const auto &range=chosen->expressions.at(projection.expression).origin;
        return range.begin<=at && at<range.end;
      };
      sqlServerOutput=std::any_of(chosen->returning.begin(),chosen->returning.end(),covers);
      if (!sqlServerOutput && chosen->outputInto) {
        const auto &projections=chosen->outputInto->projections;
        sqlServerOutput=std::any_of(projections.begin(),projections.end(),covers);
      }
    }
    std::vector<std::size_t> joinTables;
    const std::vector<std::size_t> noArgumentTables;
    bool joinScope = false, h2Argument = false, pageScope = false;
    std::set<std::string> blockedPageAliases;
    const bool pageRules = hasFeatureGrammar({dialect, options.language.extension},
                                             SqlFeature::PostgresPaginationScope);
    for (auto *q = chosen;
         q && ancestors++ < options.language.limits.nesting;) {
      result.parsedScope = true;
      const bool insideReturning = q->postgresReturning && q->postgresReturning->origin.begin <= at &&
                                   at <= q->postgresReturning->origin.end;
      postgresMergeReturning |= insideReturning && q->kind == StatementKind::Merge;
      const bool oracleOutput = dialectMatches(dialect, DialectCompletionTag::Oracle) && options.language.extension == SqlExtension::None &&
          std::any_of(q->returning.begin(), q->returning.end(), [&](const auto &projection) {
            const auto span = q->expressions.at(projection.expression).origin;
            return span.begin <= at && at < span.end;
          });
      oracleReturningProjection |= oracleOutput;
      // Target lists are completed separately. A branch expression (including
      // an enclosing branch of a correlated subquery) sees only existing rows.
      auto mergeMatch = MergeMatch::Matched;
      if (q->kind == StatementKind::Merge && q->targetTable) {
        for (const auto &clause : q->mergeClauses) {
          if (clause.origin.begin <= at && at < clause.origin.end) {
            mergeMatch = clause.match;
            break;
          }
        }
      }
      const bool oracleMergeOutput = oracleOutput && q->kind == StatementKind::Merge && q->targetTable;
      const auto pageBound = [&](ExprId id) {
        if (!id) return false;
        const auto span = q->expressions.at(id).origin;
        return span.begin <= at && at < span.end;
      };
      const bool boundsThisQuery = pageRules && (pageBound(q->limit) || pageBound(q->offset));
      if (boundsThisQuery) {
        pageScope = true;
        if (q == chosen) postgresPageExpression = true;
      }
      const auto *visibleHere = visibleParent;
      if (q == chosen) {
        for (const auto &table : q->tables) {
          const auto coversArgument = [&](ExprId id) {
            const auto range = q->expressions.at(id).origin;
            return range.begin <= at && at <= range.end;
          };
          const auto setArg = [&](const std::vector<std::size_t> *tbls, bool h2 = false) {
            visibleHere = tbls;
            rowSourceArgument = true;
            h2Argument |= h2;
          };
          if (table.sqliteJsonWalk && std::any_of(table.sqliteJsonWalk->arguments.begin(), table.sqliteJsonWalk->arguments.end(), coversArgument)) {
            rowSourceArgument = true; break;
          }
          if (table.snowflakeFlatten && coversArgument(table.snowflakeFlatten->syntax.input)) { setArg(&table.snowflakeFlatten->argumentTables); break; }
          if (table.h2RowFunction && std::any_of(table.h2RowFunction->arguments.begin(), table.h2RowFunction->arguments.end(), coversArgument)) { setArg(&noArgumentTables, true); break; }
          if (table.trinoUnnest && std::any_of(table.trinoUnnest->syntax.arguments.begin(), table.trinoUnnest->syntax.arguments.end(), coversArgument)) { setArg(&table.trinoUnnest->argumentTables); break; }
          if (table.postgresJsonTable && (coversArgument(table.postgresJsonTable->document) ||
              std::any_of(table.postgresJsonTable->passing.begin(), table.postgresJsonTable->passing.end(),
                          [&](const auto &argument) { return coversArgument(argument.value); }))) { setArg(&table.postgresJsonTable->argumentTables); break; }
          if (table.jsonTable && coversArgument(table.jsonTable->document)) { setArg(&table.jsonTable->documentTables); break; }
          if (table.oracleRowSource) {
            const auto &row = *table.oracleRowSource;
            const auto &input = q->expressions.at(row.syntax.value);
            const bool inside = input.kind == ExprKind::Call
                ? std::any_of(input.operands.begin(), input.operands.end(), coversArgument)
                : coversArgument(row.syntax.value);
            if (inside) { setArg(&row.argumentTables); break; }
          }
          if (table.postgresTableFunction && std::any_of(table.postgresTableFunction->members.begin(), table.postgresTableFunction->members.end(), [&](const auto &member) {
                const auto &actuals = q->expressions.at(member.call).operands;
                return std::any_of(actuals.begin(), actuals.end(), coversArgument);
              })) { setArg(&table.postgresTableFunction->argumentTables); break; }
          if (table.sqlServerFunction && std::any_of(table.sqlServerFunction->arguments.begin(), table.sqlServerFunction->arguments.end(), coversArgument)) { setArg(&table.sqlServerFunction->argumentTables); break; }
        }
      }
      if (q == chosen && !rowSourceArgument && !boundsThisQuery) {
        visibleJoinRoot = q->from;
        for (std::size_t i = 0; i < q->relations.size(); ++i) {
          stop();
          const auto condition = q->relations[i].condition;
          if (!condition) continue;
          const auto range = q->expressions.at(condition).origin;
          if (range.begin > at || range.end <= at) continue;
          // Only this join subtree is visible in its ON predicate.
          visibleJoinRoot = RelationId(i + 1);
          joinTables = relationLeaves(*q, visibleJoinRoot, [this] { stop(); });
          visibleHere = &joinTables;
          joinScope = true;
          break;
        }
      }
      for (std::size_t i = 0; i < q->tables.size(); ++i) {
        if ((mergeMatch == MergeMatch::NotMatchedTarget && q->targetTable == i) ||
            (mergeMatch == MergeMatch::NotMatchedSource && q->targetTable != i)) continue;
        if (oracleMergeOutput && i != *q->targetTable) continue;
        if (visibleHere && std::find(visibleHere->begin(), visibleHere->end(), i) == visibleHere->end())
          continue;
        const auto &t = q->tables[i];
        if (t.rowVersion && !insideReturning) continue;
        if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
          const bool inOutput=q==chosen && sqlServerOutput;
          if ((t.pseudo && (t.alias=="inserted" || t.alias=="deleted") && !inOutput) ||
              (inOutput && q->targetTable==i)) continue;
        }
        bool incomingRow = false;
        if (t.pseudo && !q->conflicts.empty()) {
          bool fromConflict = false, inAction = false;
          for (const auto &arm : q->conflicts) {
            stop();
            if (arm.incomingTable != i) continue;
            fromConflict = true;
            incomingRow = !arm.rowAlias.empty(); // MySQL also exposes unqualified incoming columns.
            inAction |= arm.actionRange.end && arm.actionRange.begin <= at && at <= arm.actionRange.end;
          }
          if (fromConflict && q == chosen && !inAction) continue;
        }
        const auto alias =
            t.alias.empty() ? (t.name.empty() ? std::string{} : t.name.back())
                            : t.alias;
        // A bound can contain a SELECT with its own FROM. Skip only the
        // rows being counted, retaining shadowing against more distant rows.
        if (boundsThisQuery) {
          if (!alias.empty()) blockedPageAliases.insert(relationKey(alias));
          continue;
        }
        if (!blockedPageAliases.empty() && blockedPageAliases.count(relationKey(alias))) continue;
        // Anonymous derived tables contribute their output columns. They
        // neither declare a qualifier nor shadow another anonymous source.
        if (alias.empty() && ((t.query && t.definition) || (q == chosen && q->oracleMultiInsert && t.pseudo))) {
          visible.push_back({{}, t, false, ancestors - 1});
          continue;
        }
        if (alias.empty() || alias == identifierMarker) continue;
        const auto shortName = relationKey(alias);
        const bool sqliteMatch = sqliteLookup && shortName == relationKey(qualifier.front());
        if (qualifier.size() == 2 && shortName == relationKey(qualifier.back())) {
          const auto owner = detail::baseTableOwner(dialect, options.language.extension, t);
          if (!owner.empty() && relationKey(std::string(owner)) != relationKey(qualifier.front())) continue;
        }
        const auto [prior, fresh] = shadowed.emplace(shortName, visible.size());
        VisibleRelation next{alias, t, incomingRow, ancestors - 1};
        if (!fresh && !distinguishSources(visible[prior->second], next)) {
          if (!sqliteMatch || ancestors <= sqliteDepth) continue;
          prior->second = visible.size();
        }
        if (sqliteMatch) {
          sqliteDepth = ancestors;
          if (!t.definition || !t.definition->complete) sqliteLookup = false;
        }
        visible.push_back(std::move(next));
      }
      for (const auto &cte : q->ctes)
        if (cte.query && cte.query <= program->queries.size() &&
            program->queries[cte.query - 1].origin.end < at)
          ctes.push_back(cte.name);
      if (h2Argument || !q->scope.parent || *q->scope.parent == 0 ||
          *q->scope.parent > program->queries.size())
        break;
      visibleParent = q->scope.parentTables ? &*q->scope.parentTables : nullptr;
      q = &program->queries[*q->scope.parent - 1];
    }
    if (chosen && chosen->inspection) return;
    // When syntax recovery produced a partial AST with FROM/CTE scope, prefer
    // it over CST-scoped fallback; fall back to cstScopeFallback only if
    // AST recovery yielded no visible relations or CTEs.
    if (visible.empty() && parsed && !parsed->syntaxValid && !parsed->recoveredStatements.empty() &&
        !rowSourceArgument && !joinScope && !pageScope && !nameSite.postgresPaginationValue)
      recoveredAstScope(*parsed, at);
    // Unified single-source CST + ScopeResolver backbone for unfinished/routine queries.
    if (!rowSourceArgument && !joinScope && !pageScope && !nameSite.postgresPaginationValue)
      visible.empty() ? cstScopeFallback() : supplementCstScope();
    detectJsonOperatorSite();
    resolveGenericRowCompletion();
  }

void Completer::recoveredAstScope(const Compilation &compiled, std::size_t at) {
    const auto canonical = [&](const NamePart &part) {
      return canonicalIdentifier(dialect, compiled.ast.identifier(part.identifier), part.quoted);
    };
    const auto spanSize = [](const SelectStatement &q) {
      return q.range.end >= q.range.begin ? q.range.end - q.range.begin : std::size_t(-1);
    };
    const SelectStatement *rootMatch = nullptr;
    for (const auto &stmt : compiled.recoveredStatements) {
      if (stmt.range.begin <= at && (stmt.range.end == 0 || at <= stmt.range.end)) {
        if (!rootMatch || spanSize(stmt) <= spanSize(*rootMatch)) rootMatch = &stmt;
      }
    }
    if (!rootMatch) {
      for (auto it = compiled.recoveredStatements.rbegin(); it != compiled.recoveredStatements.rend(); ++it) {
        if (it->range.begin <= at && (!it->tables.empty() || !it->ctes.empty())) {
          rootMatch = &*it;
          break;
        }
      }
    }
    const SelectStatement *target = rootMatch;
    for (QueryId id = 1; id <= compiled.ast.queryCount(); ++id) {
      stop();
      const auto &q = compiled.ast.query(id);
      if (q.range.begin <= at && at <= q.range.end && (!q.tables.empty() || !q.ctes.empty())) {
        if (!target || spanSize(q) < spanSize(*target)) target = &q;
      }
    }
    if (!target) return;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    std::unordered_map<std::string, std::shared_ptr<TableDefinition>> cteDefs;
    const auto pushCol = [](TableDefinition &def, std::string colName) {
      if (colName.empty()) return;
      ColumnDefinition col;
      col.name = std::move(colName);
      def.columns.push_back(std::move(col));
    };
    const auto recordCtes = [&](const std::vector<CommonTableExpression> &list) {
      for (const auto &cte : list) {
        if (cte.range.end >= at) continue;
        const auto name = canonical(cte.name);
        if (name.empty() || name == identifierMarker) continue;
        ctes.push_back(name);
        auto def = std::make_shared<TableDefinition>();
        if (!cte.columns.empty()) {
          for (const auto &col : cte.columns) pushCol(*def, canonical(col));
        } else if (cte.query && cte.query <= compiled.ast.queryCount()) {
          const auto &cteQuery = compiled.ast.query(cte.query);
          for (const auto &proj : cteQuery.projections) {
            if (proj.alias) {
              pushCol(*def, canonical(*proj.alias));
              continue;
            }
            if (!proj.expression || proj.expression > compiled.ast.size()) continue;
            const auto &expr = compiled.ast.expression(proj.expression);
            if (expr.kind == ExprKind::Name && !expr.name.empty()) {
              pushCol(*def, canonical(expr.name.back()));
            } else if (expr.kind == ExprKind::Star && catalog) {
              for (const auto &src : cteQuery.tables) {
                std::vector<std::string> parts;
                for (const auto &part : src.name) parts.push_back(canonical(part));
                if (!parts.empty()) {
                  if (auto found = catalog->findTable(names, parts)) {
                    for (const auto &col : found->columns) def->columns.push_back(col);
                  }
                }
              }
            }
          }
        }
        def->arityKnown = !def->columns.empty();
        def->complete = !def->columns.empty();
        cteDefs.emplace(relationKey(name), std::move(def));
      }
    };
    if (rootMatch && rootMatch != target) recordCtes(rootMatch->ctes);
    recordCtes(target->ctes);

    std::vector<bool> allowedTables(target->tables.size(), true);
    const Relation *matchedCondition = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &rel : target->relations) {
      if (!rel.condition || rel.condition > compiled.ast.size()) continue;
      const auto r = compiled.ast.expression(rel.condition).range;
      if (r.begin <= at && at <= r.end && (r.end - r.begin) < bestSpan) {
        bestSpan = r.end - r.begin;
        matchedCondition = &rel;
      }
    }
    if (matchedCondition) {
      std::fill(allowedTables.begin(), allowedTables.end(), false);
      auto markSubtree = [&](auto &self, RelationId id, std::size_t depth) -> void {
        if (!id || id > target->relations.size() || depth > 128) return;
        const auto &rel = target->relations[id - 1];
        if (!rel.left && !rel.right) {
          if (rel.table < allowedTables.size()) allowedTables[rel.table] = true;
          return;
        }
        self(self, rel.left, depth + 1);
        self(self, rel.right, depth + 1);
      };
      markSubtree(markSubtree, matchedCondition->left, 0);
      markSubtree(markSubtree, matchedCondition->right, 0);
    } else if (!target->tables.empty() && at >= target->tables.front().range.begin) {
      for (std::size_t idx = 0; idx < target->tables.size(); ++idx) {
        if (target->tables[idx].range.end > at) allowedTables[idx] = false;
      }
    }

    std::unordered_map<std::string, std::size_t> shadowed;
    for (std::size_t idx = 0; idx < target->tables.size(); ++idx) {
      if (!allowedTables[idx]) continue;
      const auto &src = target->tables[idx];
      stop();
      ModelTable table;
      for (const auto &part : src.name) table.name.push_back(canonical(part));
      if (src.alias) {
        table.alias = canonical(*src.alias);
        table.aliasOrigin = src.alias->range;
      }
      const auto alias = table.alias.empty() ? (table.name.empty() ? std::string{} : table.name.back())
                                             : table.alias;
      if (alias.empty() || alias == identifierMarker) continue;
      if (table.name.size() == 1) {
        if (const auto it = cteDefs.find(relationKey(table.name.front())); it != cteDefs.end())
          table.definition = it->second;
      }
      if (!table.definition && catalog && !table.name.empty()) {
        if (auto found = catalog->findTable(names, table.name))
          table.definition = std::make_shared<const TableDefinition>(std::move(*found));
      }
      const auto shortName = relationKey(alias);
      const auto [prior, fresh] = shadowed.emplace(shortName, visible.size());
      VisibleRelation next{alias, std::move(table), false, 0};
      if (fresh) {
        visible.push_back(std::move(next));
      } else {
        visible[prior->second] = std::move(next);
      }
    }
    if (!visible.empty() || !ctes.empty()) result.parsedScope = true;
  }

auto Completer::rowFunctionArgumentClosings() -> std::size_t {
    if (!completionDialectTraits(dialect).supportsJsonTableWalk ||
        before.size() < 3) return 0;
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End && !isSymbol(*next, ";")) return 0;
    std::size_t closed = 0, arguments = 1;
    for (auto index = before.size(); index > 2; --index) {
      stop();
      const auto &token = before[index - 1];
      if (isSymbol(token, ")")) ++closed;
      else if (isSymbol(token, "(")) {
        if (closed) {
          --closed;
          continue;
        }
        auto name = index - 2;
        // A derived table also needs an alias and possibly a join predicate.
        // Leave the complete frame to the query recovery pass.
        if ((wordAt(before, name, "LATERAL") || wordAt(before, name, "APPLY")) &&
            (wordAt(before, index, "SELECT") || wordAt(before, index, "WITH"))) return 0;
        if (!ident(before[name]) || (dialectMatches(dialect, DialectCompletionTag::Sqlite) && !sqliteJsonWalkKind(before[name].value)))
          return 0;
        if (dialectMatches(dialect, DialectCompletionTag::Oracle) && wordAt(before, name, "COLUMNS")) {
          ++arguments;
          continue;
        }
        while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
          name -= 2;
        if (!name) return 0;
        if ((dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::Oracle)) && isSymbol(before[name - 1], ","))
          return arguments;
        if (before[name - 1].kind != TokenKind::Word) return 0;
        const auto lead = fold(before[name - 1].value);
        if (lead == "FROM" || lead == "JOIN" ||
            (completionDialectTraits(dialect).supportsApplyOperator && lead=="APPLY") ||
            (!dialectMatches(dialect, DialectCompletionTag::SqlServer) && (lead == "LATERAL" || lead == "USING")))
          return arguments;
        return 0;
      } else if (isSymbol(token, ";")) break;
    }
    return 0;
  }

void Completer::findOracleMacroOperand(const ModelStatement &query, std::size_t at) {
    for (const auto &call : query.expressions) {
      stop();
      if (!call.oracleOrEmpty().macroExpansion || call.origin.begin>at || at>=call.origin.end) continue;
      for (const auto id : call.operands) {
        const auto &operand=oracleMacroActual(query,id);
        if (!operand.oracleOrEmpty().macroOperand || operand.origin.begin>at || at>=operand.origin.end) continue;
        oracleMacroOperand=operand.oracleOrEmpty().macroOperand->kind;
        if (oracleMacroOperand==OracleMacroOperandKind::ColumnNames && operand.kind==ExprKind::Call) {
          oracleMacroColumnList=std::any_of(operand.operands.begin(),operand.operands.end(), [&](auto column) {
            const auto range=query.expressions.at(column).origin;
            return range.begin<=at && at<range.end;
          });
          for (const auto arg : call.operands) {
            const auto &descriptor=oracleMacroActual(query,arg).oracleOrEmpty().macroOperand;
            if (descriptor && descriptor->relation) oracleMacroInputTables.push_back(descriptor->relation.get());
          }
        }
        return;
      }
    }
  }

auto Completer::oracleMacroOperandGrammar() -> bool {
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && oracleMacroOperand==OracleMacroOperandKind::Scalar && catalog &&
        nameSite.callArgument && !nameSite.callArgument->procedure &&
        !nameSite.callArgument->associationPresent && nameSite.callArgument->precedingNames.empty()) {
      const auto &site=*nameSite.callArgument;
      const auto &context=routineQueryContext ? *routineQueryContext : names;
      if (context.environment==SemanticEnvironment::Sql) {
        const auto candidates=catalog->findRoutines(context,site.routine,false);
        if (candidates.size()==1 && candidates.front().oracleSqlMacro && candidates.front().parameters &&
            site.index<candidates.front().parameters->size() &&
            featureStatus(dialect,options.language,oracleMacroFeature(*candidates.front().oracleSqlMacro))==FeatureStatus::Available)
          oracleMacroOperand=candidates.front().parameters->at(site.index).oracleMacroOperand;
      }
    }
    if (oracleMacroOperand==OracleMacroOperandKind::Scalar) return false;
    if (oracleMacroOperand==OracleMacroOperandKind::Relation) {
      namedCallArgumentGrammar();
      expect=Expect::Relation;
      return true;
    }
    expect=Expect::FixedKeywords;
    if (oracleMacroColumnList) {
      if (!qualifier.empty()) return true;
      std::size_t count=0;
      for (const auto *table : oracleMacroInputTables)
        for (const auto &column : table->columns) {
          stop();
          if (++count>options.maxCatalogEntries) {
            result.truncated=true;
            return true;
          }
          add(column.name, spelling(column.name, quotedPrefix), "macro table column", CompletionKind::Column, 150);
        }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto next=nextCompletionToken();
      const bool opened=next!=tokens.end() && isSymbol(*next,"(");
      add("COLUMNS", opened ? "COLUMNS" : "COLUMNS()", "SQL macro column names", CompletionKind::Snippet, 155, opened ? 7 : 8);
    }
    return true;
  }

auto Completer::run() -> CompletionResult {
    try {
      const auto initialDatabase = names.database;
      if (!scan())
        return result;
      stop();
      caseSensitiveRelations = mysql(dialect) && (!catalog || !catalog->relationNameEquals("A", "a"));
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && options.language.extension == SqlExtension::None) {
        const bool exact = names.sqlServerQueryCaseSensitive.value_or(false);
        caseSensitiveRelations = catalog ? !catalog->relationNameEquals("A", "a") : exact;
        sqlServerExactColumns = catalog ? !catalog->columnNameEquals("A", "a") : exact;
        if (sqlServerExactColumns) bindingPrefix = prefix;
      }
      // Rank by the spelling the binder would see. A quoted "Name" and
      // unquoted Name may refer to different columns in the same relation.
      if ((dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::SapHana)) &&
          !detail::foldQueryNames(dialect, options.language.extension))
        bindingPrefix = canonicalName(prefix, quotedPrefix);
      followingDot = completionSymbolFollows('.');
      scopes();
      if (projectionStar && !projectionMarker()) {
        result.replacement = {cursor, cursor};
        return result;
      }
      // A blank T-SQL declaration starts a new binding. Do not fill it
      // with a variable already in scope, or overwrite an existing name.
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !before.empty() && wordAt(before, before.size() - 1, "DECLARE") &&
          prefix.empty() && !quotedPrefix && result.replacement.begin == result.replacement.end) {
        const auto next = nextCompletionToken();
        result.metadataFresh = catalog && catalog->current();
        if (options.snippets && !options.columnListOnly && (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))) {
          const bool lower = options.keywordCase == KeywordCase::Lower;
          add("@name INT", lower ? "@name int" : "@name INT",
              "declare a scalar variable", CompletionKind::Snippet, 150, 1, 4);
          if (options.maxItems > 1)
            add("@rows TABLE", lower ? "@rows table (id int)" : "@rows TABLE (id INT)",
                "declare a table variable", CompletionKind::Snippet, 145, 1, 4);
        }
        result.suppressed = result.items.empty();
        return result;
      }
      bool historicalAlias = false;
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          !quotedPrefix && !followingDot && cursor == result.replacement.end && !before.empty() &&
          wordAt(before, before.size() - 1, "AS") && (fold(prefix) == "O" || fold(prefix) == "OF")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") || isSymbol(*next, ")"))
          historicalAlias = selectContinuationGrammar(true);
      }
      if ((!historicalAlias && nameSite.kind == NameCompletionKind::AliasDeclaration) || routineSite.sqlServerDeclarationName) {
        result.suppressed = true;
        return result;
      }
      // A declaration can also be a partial clause (e.g. FROM t wh).
      // Allow keyword continuations after two letters, but never replace a
      // one-letter alias or the remaining text of a name being edited.
      const bool typingAlias = !historicalAlias && options.automatic && nameSite.implicitAlias && !prefix.empty();
      if (typingAlias && (prefix.size() == 1 || quotedPrefix || result.replacement.end > cursor)) {
        result.items.clear();
        result.suppressed = true;
        return result;
      }
      const bool memberSite = bool(dorisStructCompletion) || bool(clickHouseTupleCompletion) ||
                              jsonOperatorSite.active || genericStructCompletion;
      if (memberSite) {
        punctuationCompletion = true;
        expect = Expect::FixedKeywords;
      } else if (!historicalAlias) grammar();
      const bool windowList=windowOpening && openColumnList()==windowOpening &&
          (*windowOpening+1==before.size() || isSymbol(before.back(),","));
      if (options.columnListOnly && !rowSourceArgument && !distinctOnOpening() && !sqlServerSerializationList &&
          expect != Expect::JoinColumn && expect != Expect::JoinedUpdateColumn &&
          expect != Expect::WriteColumn && expect != Expect::ReferenceColumn && expect != Expect::ColumnList &&
          !windowList && !punctuationCompletion && pivotSite!=PivotSite::Aggregate &&
          !(expect == Expect::Expression && (expressionSlot || nameSite.expression)) &&
          !(expect == Expect::Relation && nameSite.kind != NameCompletionKind::None))
        return result;
      result.metadataFresh = catalog && catalog->current();
      if (runProviderStage(CompletionStage::PreDispatch)) {
        std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
        if (result.items.size() > options.maxItems) {
          result.truncated = true;
          result.items.resize(options.maxItems);
        }
        return result;
      }
      const bool exasolLocal = dialectMatches(dialect, DialectCompletionTag::Exasol) && qualifier.size() == 1 && before.size() >= 2 &&
          wordAt(before, before.size() - 2, "LOCAL") && isSymbol(before.back(), ".");
      // A user-variable token is already in its own namespace. Do not
      // spend the completion budget enumerating columns or functions,
      // even if a quoted catalog identifier happens to begin with @.
      const bool sessionVariable = mysql(dialect) && !memberSite && !typingAlias &&
          qualifier.empty() && !prefix.empty() && mySqlSessionVariableSite() &&
          (expect == Expect::Expression || expect == Expect::ScalarVariable || expect == Expect::VariableTarget);
      const auto callOwner = sessionVariable ? std::nullopt : callQualifier();
      const bool ownerSite = !sessionVariable && !callOwner && relationQualifierSite();
      const bool aliasSite = !sessionVariable && !memberSite && !callOwner && !ownerSite && completeExpressionQualifier();
      // No expression lookup here: the probe itself is a declared name,
      // so catalog/fuzzy matches can include the text just typed.
      const bool aliasKeywordsOnly = typingAlias && expect == Expect::Expression;
      aliasExpectedTokens.reset();
      if (aliasKeywordsOnly && result.replacement.begin >= base &&
          result.replacement.end >= result.replacement.begin) {
        const std::size_t localBegin = result.replacement.begin - base;
        const std::size_t localEnd = result.replacement.end - base;
        if (localEnd <= code.size()) {
          std::string stripped = code;
          stripped.erase(localBegin, localEnd - localBegin);
          aliasExpectedTokens = expectedTokensAtCursor(
              dialect, std::move(stripped), localBegin, options.language);
        }
      }
      if (sessionVariable) {
        mySqlSessionVariables();
      } else if (jsonOperatorSite.active) {
        jsonOperatorChoices();
      } else if (genericStructCompletion) {
        columns();
      } else if (dorisStructCompletion) {
        dorisStructChoices();
      } else if (clickHouseTupleCompletion) {
        clickHouseTupleChoices();
      } else if (aliasKeywordsOnly) {
        keywords();
        result.suppressed = result.items.empty();
      } else if (callOwner) callQualifiers(*callOwner);
      else if (aliasSite) variables();
      else if (ownerSite) relationQualifiers();
      else if (exasolLocal) exasolLocalAliases();
      else if (expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn) columns();
      else if (expect == Expect::JoinColumn) joinColumns();
      else if (expect == Expect::WriteColumn || expect == Expect::ReferenceColumn) targetColumns();
      else if (expect == Expect::ColumnList) {
        ColumnBudget budget(*this);
        for (const auto &column:listColumns) {
          if (!assignedColumns.empty() && assignedColumns.count(key(column))) {
            stop();
            continue;
          }
          if (!budget.visit()) break;
          if (!budget.accept(column)) continue;
          const auto comment = listColumnComments.find(column);
          add(column, spelling(column, quotedPrefix), columnListDetail, CompletionKind::Column, 145,
              std::string::npos, 0, result.replacement,
              column, comment == listColumnComments.end() ? std::string_view{} : std::string_view(comment->second));
        }
        using Slot = NameCompletionProbe::ArrayKeySlot;
        if (options.snippets && nameSite.mysqlArraySlot != Slot::None && qualifier.empty() &&
            !quotedPrefix && !parameterPrefix) {
          const auto next = nextCompletionToken();
          if (next == tokens.end() || next->kind == TokenKind::End ||
              (next->kind == TokenKind::Symbol && (next->value == ")" || next->value == "," || next->value == ";"))) {
            const bool lower = options.keywordCase == KeywordCase::Lower ||
                (options.keywordCase == KeywordCase::Preserve && !prefix.empty() && prefix != fold(prefix));
            const bool wrap = nameSite.mysqlArraySlot == Slot::Key;
            std::string body = lower ? "cast(doc as unsigned array)" : "CAST(doc AS UNSIGNED ARRAY)";
            if (wrap) body = "(" + body + ")";
            add("CAST AS UNSIGNED ARRAY", body, "多值索引 · 替换选中的 JSON 表达式",
                CompletionKind::Snippet, 138, wrap ? 6 : 5, 3);
          }
        }
        if (indexExpressionList && !nameSite.tiDbPartialIndexColumn) functions();
      }
      else if (expect == Expect::OutputColumn) outputAliases();
      else if (expect == Expect::CatalogObject) {
        if (nameSite.duckDbDropTableMacro) objects(objectKind, true);
        else objects(objectKind);
      }
      else if (expect == Expect::RoutineObject) {
        objects(CatalogObjectKind::Function);
        objects(CatalogObjectKind::Procedure);
      }
      else if(expect==Expect::Type && !(castTypeSlot && dialectMatches(dialect, DialectCompletionTag::MySql)))objects(CatalogObjectKind::Type);
      else if (expect == Expect::Relation)
        relations();
      else if (expect == Expect::Procedure) {
        functions(Invocation::Procedure);
        if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::TriggerFunction)
        functions(Invocation::TriggerFunction);
      else if (expect == Expect::ExecuteModule) {
        if (!followingDot) catalogPrefixes();
        functions(Invocation::Procedure);
        functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::CursorName)
        cursorNames(dialectMatches(dialect, DialectCompletionTag::Oracle));
      else if (expect == Expect::VariableTarget || expect == Expect::ScalarVariable) {
        variables();
        if (expect == Expect::ScalarVariable) oracleSequenceValues();
      }
      else if (expect == Expect::Statement) {
        if (routineSite.oracleProcedureName ||
            (options.language.extension == SqlExtension::Dameng && !prefix.empty() && !parameterPrefix && !routineHeader)) {
          functions(Invocation::Procedure);
          if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
        }
        if (routineHeader && (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) ||
                              (mysql(dialect) && !prefix.empty() && qualifier.empty())))
          variables();
      } else if (expect != Expect::Type && expect != Expect::CreateObject && expect != Expect::QueryStart && expect != Expect::ObjectDeclaration && expect != Expect::InspectionKeyword && expect != Expect::FixedKeywords &&
                 expect != Expect::SelectContinuation && expect != Expect::PredicateOperator) {
        if (!oracleCollectionIndexSite) {
          if (expect == Expect::Expression && qualifier.empty() && !parameterPrefix && !quotedPrefix)
            runProviderStage(CompletionStage::JoinHints);
          outputAliases();
          columns();
        }
        variables();
        if (!nameSite.oracleReturningColumn) {
          functions();
          sqlServerFunctionPrefixes();
          if (expect == Expect::Expression) oracleSequenceValues();
        }
      }
      const bool showRelation = expect == Expect::Relation && mysql(dialect) &&
                                wordAt(before, 0, "SHOW") && wordAt(before, 1, "CREATE");
      if (!sessionVariable && !memberSite && !aliasKeywordsOnly && !exasolLocal &&
          !callOwner && !ownerSite && !aliasSite && !showRelation) {
        keywords();
        runProviderStage(CompletionStage::DialectPack); runProviderStage(CompletionStage::DialectKeyword);
        snippets();
        runProviderStage(CompletionStage::Snippets);
        runProviderStage(CompletionStage::Fallback);
        if (names.database != initialDatabase) result.statementAbbreviation = false;
      }
      if (expect == Expect::Expression && !sessionVariable && !memberSite &&
          !aliasKeywordsOnly && !ownerSite && !callOwner && !result.items.empty()) {
        std::vector<CompletionVisibleRelation> relSnap;
        relSnap.reserve(visible.size());
        for (const auto &rel : visible)
          relSnap.push_back({rel.alias, rel.table.name, rel.owner, relationPrefix(rel), rel.depth, definition(rel)});
        CompletionContext rankCtx{dialect, {dialect, options.language.extension}, &dialectSpecFor({dialect, options.language.extension}),
            source, cursor, result.replacement, prefix, quotedPrefix, parameterPrefix, routineHeader,
            !caseFrames.empty(), castTypeSlot, aliasKeywordsOnly, options.automatic, options.snippets,
            options.keywordCase, currentSiteKind(), cstContext_ ? cstContext_->clause : CstClauseKind::Unknown,
            &qualifier, &tokens, &before, cstContext_ ? &*cstContext_ : nullptr, &ctes,
            relSnap.empty() ? nullptr : &relSnap, catalog, &names, &options};
        auto &registry = CompletionProviderRegistry::instance();
        const auto expectedHint = registry.inferExpectedType(rankCtx);
        if (expectedHint.hasHint()) registry.rankCandidates(expectedHint, result.items, prefix);
      }
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      if (result.items.size() > options.maxItems) {
        result.truncated = true;
        result.items.resize(options.maxItems);
      }
    } catch (const CompilationAborted &) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped,
           {},
           "completion cancelled or resource budget exhausted"});
    } catch (const std::exception &e) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, {}, e.what()});
    }
    return result;
  }

} // namespace quesail::sql::compiler::completion_detail

namespace quesail::sql::compiler {
using completion_detail::Completer;
CompletionResult completeSql(Dialect d, std::string source, std::size_t cursor,
                             const CatalogSnapshot *catalog,
                             NameResolutionContext names,
                             CompletionOptions options) {
  return Completer(d, std::move(source), cursor, catalog, std::move(names),
                   std::move(options))
      .run();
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
