#include "cst_formatter_internal.hpp"

namespace quesail::sql::compiler::cst_fmt_detail {

std::string trim(std::string_view s) {
  const auto a = s.find_first_not_of(" \t\r\n");
  return a == std::string_view::npos
             ? std::string{}
             : std::string(s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1));
}
std::string upper(std::string_view text) { return asciiUpper(text); }
unsigned width(std::string_view text, unsigned tab) {
  unsigned result = 0;
  for (std::size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c == '\t') {
      result += tab - result % tab;
      ++i;
      continue;
    }
    unsigned cp = c, bytes = 1;
    if (c >= 0xf0) {
      cp = c & 7;
      bytes = 4;
    } else if (c >= 0xe0) {
      cp = c & 15;
      bytes = 3;
    } else if (c >= 0xc0) {
      cp = c & 31;
      bytes = 2;
    }
    for (unsigned j = 1; j < bytes && i + j < text.size(); ++j)
      cp = (cp << 6) | (static_cast<unsigned char>(text[i + j]) & 63);
    i += bytes;
    if (cp >= 0x300 && cp <= 0x36f)
      continue;
    result +=
        (cp >= 0x1100 &&
         (cp <= 0x115f || (cp >= 0x2e80 && cp <= 0xa4cf) ||
          (cp >= 0xac00 && cp <= 0xd7af) || (cp >= 0xf900 && cp <= 0xfaff) ||
          (cp >= 0xff01 && cp <= 0xff60) || (cp >= 0x1f300 && cp <= 0x1faff)))
            ? 2
            : 1;
  }
  return result;
}
void stop(const FormatOptions &options) {
  if ((options.shouldStop && options.shouldStop()) ||
      (options.language.shouldStop && options.language.shouldStop()))
    throw Failure{DiagnosticCode::Stopped, "SQL formatting stopped", {}};
}
// Client-side substitution is intentionally restricted to layout. Never
// interpret a template as a native bind parameter, expression or SQL text.
// Accept dotted names and simple options such as #{row.id,jdbcType=BIGINT}.
std::size_t templateEnd(std::string_view src, std::size_t pos) {
  std::size_t i = pos + 2;
  const auto spaces = [&] {
    while (i < src.size() && (src[i] == ' ' || src[i] == '\t'))
      ++i;
  };
  const auto name = [&] {
    spaces();
    for (;;) {
      const auto begin = i;
      while (i < src.size()) {
        const auto ch = static_cast<unsigned char>(src[i]);
        if (ch != '_' && ch < 128 && !(ch >= 'A' && ch <= 'Z') &&
            !(ch >= 'a' && ch <= 'z') && !(i > begin && ch >= '0' && ch <= '9'))
          break;
        ++i;
      }
      if (i == begin)
        return false;
      if (i == src.size() || src[i] != '.')
        break;
      ++i;
    }
    spaces();
    return true;
  };
  if (!name())
    return pos;
  while (src[pos] == '#' && i < src.size() && src[i] == ',') {
    ++i;
    if (!name() || i == src.size() || src[i++] != '=' || !name())
      return pos;
  }
  return i < src.size() && src[i] == '}' ? i + 1 : pos;
}

std::vector<FToken> tokenize(Dialect d, const std::string &source,
                             const FormatOptions &options) {
  stop(options);
  if (source.size() > options.language.limits.sourceBytes)
    throw Failure{DiagnosticCode::ResourceLimit,
                  "SQL formatting source limit exceeded",
                  {}};
  Compilation first(d, source, options.language, "<format>");
  try {
    lex(first, true, true);
  } catch (const CompilationAborted &) {
  }
  for (const auto &error : first.diagnostics)
    if (error.code == DiagnosticCode::InvalidEncoding ||
        error.code == DiagnosticCode::ResourceLimit ||
        error.code == DiagnosticCode::Stopped)
      throw Failure{error.code, error.message, error.range};
  std::vector<FToken> opaque;
  std::string masked = source;
  if (d == Dialect::Firebird) {
    std::vector<FirebirdClientToken> clientTokens;
    std::vector<Diagnostic> diagnostics;
    masked = normalizeConversionScript(d, source, options.language, diagnostics, nullptr, &clientTokens);
    if (!diagnostics.empty()) {
      const auto &error = diagnostics.front();
      throw Failure{error.code, error.message, error.range};
    }
    for (const auto &token : clientTokens) {
      const auto [begin, end] = token.range;
      opaque.push_back({token.directive ? TokenKind::Word : TokenKind::Symbol, token.range,
                        source.substr(begin, end - begin), {}, token.directive ? 1 : 2});
      if (!token.directive) masked[begin] = ' ';
    }
  }
  auto protectedAt = [&](std::size_t pos) {
    auto it = std::upper_bound(first.tokens.begin(), first.tokens.end(), pos,
                               [](auto offset, const Token &token) {
                                 return offset < token.range.begin;
                               });
    if (it == first.tokens.begin())
      return false;
    --it;
    return pos < it->range.end && protectsClientDelimiter(d, *it);
  };
  struct Segment {
    std::size_t begin, end;
    std::string delimiter;
  };
  std::vector<Segment> segments;
  std::string delimiter = ";";
  auto segmentBegin = ::quesail::sql::detail::sqlTextStart(source);
  if (mysql(d) && options.language.extension != SqlExtension::ClickHouse)
    for (auto begin = segmentBegin; begin < source.size();) {
      const auto end = ::quesail::sql::detail::clientLineEnd(source, begin);
      auto contentEnd = end;
      if (contentEnd > begin && source[contentEnd - 1] == '\r')
        --contentEnd;
      auto text =
          trim(std::string_view(source).substr(begin, contentEnd - begin));
      if (text.size() > 9 &&
          upper(std::string_view(text).substr(0, 9)) == "DELIMITER" &&
          (text[9] == ' ' || text[9] == '\t' ||
           ::quesail::sql::detail::compactMySqlReset(text, delimiter)) &&
          !protectedAt(begin + source.substr(begin, contentEnd - begin)
                                   .find_first_not_of(" \t"))) {
        auto next = trim(std::string_view(text).substr(9));
        if (!::quesail::sql::detail::supportedMySqlDelimiter(next))
          throw Failure{DiagnosticCode::UnsupportedSyntax,
                        "unsupported DELIMITER directive",
                        {begin, contentEnd}};
        segments.push_back({segmentBegin, begin, delimiter});
        // The writer removes trailing horizontal whitespace at line breaks.
        // Exclude that padding from the directive token and its source map.
        auto directiveEnd = contentEnd;
        while (directiveEnd > begin && (source[directiveEnd - 1] == ' ' || source[directiveEnd - 1] == '\t'))
          --directiveEnd;
        opaque.push_back({TokenKind::Word,
                          {begin, directiveEnd},
                          source.substr(begin, directiveEnd - begin),
                          {},
                          1});
        std::fill(masked.begin() + begin, masked.begin() + contentEnd, ' ');
        delimiter = next;
        segmentBegin = end < source.size() ? end + 1 : end;
      }
      begin = end < source.size() ? end + 1 : end;
    }
  segments.push_back({segmentBegin, source.size(), delimiter});
  if (mysql(d) && options.language.extension != SqlExtension::ClickHouse) {
    for (const auto &segment : segments) {
      if (segment.delimiter != ";") continue;
      for (auto pos = segment.begin; pos < segment.end; ++pos) {
        if (source[pos] != '\\') continue;
        const auto width = ::quesail::sql::detail::mySqlGoWidth(source, pos);
        if (!width || protectedAt(pos)) continue;
        opaque.push_back({TokenKind::Symbol, {pos, pos + width}, source.substr(pos, width), {}, 2});
        std::fill_n(masked.begin() + pos, width, ' ');
      }
    }
  }
  if (mysql(d) && options.language.extension != SqlExtension::ClickHouse)
    for (const auto &segment : segments)
      if (segment.delimiter != ";")
        for (auto pos = source.find(segment.delimiter, segment.begin);
             pos != std::string::npos &&
             pos + segment.delimiter.size() <= segment.end;
             pos =
                 source.find(segment.delimiter, pos + segment.delimiter.size()))
          if (!protectedAt(pos)) {
            opaque.push_back({TokenKind::Symbol,
                              {pos, pos + segment.delimiter.size()},
                              segment.delimiter,
                              {},
                              2});
            std::fill(masked.begin() + pos,
                      masked.begin() + pos + segment.delimiter.size(), ' ');
          }
  // Keep the temporary spelling byte-aligned with the original source.
  // Opaque literals, comments (including MySQL #), and client directives
  // keep their original token boundaries even when they contain braces.
  for (auto pos = masked.find_first_of("$#"); pos != std::string::npos;
       pos = masked.find_first_of("$#", pos + 1)) {
    if (pos + 1 >= masked.size() || masked[pos + 1] != '{' ||
        (mysql(d) && masked[pos] == '#') || protectedAt(pos))
      continue;
    const auto end = templateEnd(masked, pos);
    if (end > pos) {
      std::fill(masked.begin() + pos, masked.begin() + end, 'x');
      pos = end - 1;
    }
  }
  Compilation tokens(d, std::move(masked), options.language, "<format>");
  try {
    lex(tokens, true, false);
  } catch (const CompilationAborted &) {
  }
  for (const auto &error : tokens.diagnostics)
    throw Failure{error.code, error.message, error.range};
  std::vector<FToken> result;
  result.reserve(tokens.tokens.size() + opaque.size());
  PostgresBodyPrefix bodyPrefix;
  for (const auto &t : tokens.tokens) {
    if (t.kind == TokenKind::End) continue;
    result.push_back(
        {t.kind, t.range,
         source.substr(t.range.begin, t.range.end - t.range.begin),
         t.kind == TokenKind::Word ? upper(t.value) : std::string{}});
    if (d == Dialect::PostgreSQL) {
      result.back().postgresBodyLiteral = t.kind == TokenKind::String && bodyPrefix.expectsBody();
      bodyPrefix.consume(t);
    }
  }
  result.insert(result.end(), opaque.begin(), opaque.end());
  std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {
    return a.range.begin < b.range.begin;
  });
  if (result.size() > options.language.limits.tokens)
    throw Failure{
        DiagnosticCode::ResourceLimit, "SQL format token limit exceeded", {}};
  return result;
}
bool preserveModuleArguments(std::vector<FToken> &tokens, const Compilation &parsed) {
  std::vector<const VirtualTableArgument *> opaque;
  for (const auto &stmt : parsed.statements) {
    if (!stmt.ddl || !stmt.ddl->virtualTable) continue;
    for (const auto &arg : stmt.ddl->virtualTable->arguments)
      if (!arg.payload.empty()) opaque.push_back(&arg);
  }
  if (opaque.empty()) return false;
  std::vector<FToken> preserved;
  preserved.reserve(tokens.size());
  auto first = tokens.begin();
  for (const auto *arg : opaque) {
    for (; first != tokens.end() && first->range.end <= arg->origin.begin; ++first)
      preserved.push_back(std::move(*first));
    while (first != tokens.end() && first->range.end <= arg->origin.end) ++first;
    preserved.push_back({TokenKind::Word, arg->origin, arg->payload, {}, 3, true});
  }
  preserved.insert(preserved.end(), std::make_move_iterator(first), std::make_move_iterator(tokens.end()));
  tokens = std::move(preserved);
  return true;
}

FormatResult runFormat(Dialect dialect, std::string source,
                       const FormatStyle &style, FormatOptions options,
                       unsigned depth, bool postgresProceduralBody) {
  FormatResult result;
  try {
    // Programmatic callers receive the same option bounds as file users.
    parseFormatStyle(dumpFormatStyle(style));
    stop(options);
    auto originalStop = options.language.shouldStop;
    auto formatStop = options.shouldStop;
    options.language.shouldStop = [originalStop, formatStop] {
      return (originalStop && originalStop()) || (formatStop && formatStop());
    };
    auto tokens = tokenize(dialect, source, options);
    if (postgresProceduralBody) {
      // PL/pgSQL directives are a prefix, separate from the SQL token stream
      // that starts at the declaration or block. Preserve their comments.
      const auto codeToken = [&](std::size_t i) {
        while (i < tokens.size() && tokens[i].kind == TokenKind::Comment) ++i;
        return i;
      };
      for (auto i = codeToken(0); i < tokens.size() && tokens[i].symbol("#");) {
        const auto name = codeToken(i + 1);
        const auto value = name < tokens.size() ? codeToken(name + 1) : tokens.size();
        if (value == tokens.size() || tokens[value].kind != TokenKind::Word ||
            !(tokens[name].is("VARIABLE_CONFLICT") || tokens[name].is("PRINT_STRICT_PARAMS") ||
              tokens[name].is("OPTION"))) break;
        tokens[i].pgDirectiveEnd = value;
        i = codeToken(value + 1);
      }
    }
    auto language = options.language;
    language.shouldStop = [options] {
      return (options.shouldStop && options.shouldStop()) ||
             (options.language.shouldStop && options.language.shouldStop());
    };
    // Analyze client terminators as separators without shifting source ranges.
    // Layout still emits the exact spelling from the opaque token.
    std::string analysisSource;
    for (const auto &token : tokens) {
      if (token.opaque != 2 || token.raw.empty() || token.raw.front() != '\\') continue;
      if (analysisSource.empty()) analysisSource = source;
      analysisSource[token.range.begin] = ';';
      std::fill(analysisSource.begin() + token.range.begin + 1,
                analysisSource.begin() + token.range.end, ' ');
    }
    auto ast = analysisSource.empty() ? compile(dialect, source, language)
                                      : compile(dialect, std::move(analysisSource), language);
    result.syntaxSupported = ast->syntaxValid;
    const auto markContextualKeywords = [&](SourceRange range) {
      auto token = std::lower_bound(tokens.begin(), tokens.end(), range.begin,
          [](const auto &item, std::size_t offset) { return item.range.begin < offset; });
      for (; token != tokens.end() && token->range.begin < range.end; ++token)
        token->contextualKeyword = token->kind == TokenKind::Word;
    };
    for (const auto &statement : ast->statements)
      if (const auto &package = statement.package)
        for (const auto &member : package->declarations)
          if (member.oracleSqlMacro) markContextualKeywords(member.oracleSqlMacro->origin);
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None)
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &constraint = ast->ast.expression(id).sqlServerJsonClause;
        if (constraint) markContextualKeywords(constraint->origin);
      }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &expression = ast->ast.expression(id);
        if (expression.kind == ExprKind::OracleReturningColumn)
          markContextualKeywords({expression.range.begin, expression.range.begin + expression.value.size()});
      }
    const bool routineHeader = !depth && !result.syntaxSupported &&
        std::any_of(tokens.begin(), tokens.end(), [dialect, &language](const auto &token) {
          return token.is("FUNCTION") || token.is("PROCEDURE") || token.is("PROC") ||
                 token.is("PACKAGE") || token.is("EVENT") || (dialect == Dialect::Firebird && token.is("BLOCK")) ||
                 (dialect == Dialect::PostgreSQL && token.is("DO")) ||
                 (dialect == Dialect::SQLServer && (token.is("IF") || token.is("WHILE") || token.is("BEGIN") ||
                                                   token.is("PRINT") || token.is("THROW") || token.is("RETURN"))) ||
                 ((dialect == Dialect::Oracle || language.supportsGaussProcedures(dialect)) &&
                  (token.is("DECLARE") || token.is("BEGIN"))) ||
                 (language.extension == SqlExtension::Dameng && token.is("TRIGGER"));
        });
    std::vector<SourceRange> routineIdentifiers;
    if (routineHeader) {
      auto script = checkSqlScript(dialect, source, language);
      result.syntaxSupported = (script.routines != 0 || script.sqlServerControlBatches != 0) && script.ok();
      routineIdentifiers = std::move(script.sqlServerRoutineIdentifiers);
      for (const auto range : script.gaussProcedureBoundaries) {
        const auto token = std::lower_bound(tokens.begin(), tokens.end(), range.begin,
            [](const auto &item, std::size_t offset) { return item.range.begin < offset; });
        if (token != tokens.end() && token->range.begin == range.begin && token->range.end == range.end)
          token->gaussProcedureBoundary = true;
      }
      for (const auto range : script.oracleSqlMacroAttributes) markContextualKeywords(range);
      for (const auto range : script.oracleReturningModifiers) markContextualKeywords(range);
      for (const auto header : script.oracleForallHeaders) {
        auto token = std::lower_bound(tokens.begin(), tokens.end(), header.begin,
            [](const auto &item, std::size_t offset) { return item.range.begin < offset; });
        for (; token != tokens.end() && token->range.begin < header.end; ++token)
          if (token->is("FORALL") || token->is("INDICES") || token->is("SAVE") || token->is("EXCEPTIONS"))
            token->contextualKeyword = true;
        if (token != tokens.end() && token->range.begin == header.end)
          token->oracleForallDmlStart = true;
      }
    }
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None) {
      auto nextCode = [&](std::size_t i) {
        while (i < tokens.size() && tokens[i].kind == TokenKind::Comment) ++i;
        return i;
      };
      for (std::size_t i = 0; i < tokens.size(); ++i) {
        if ((i & 255u) == 0) stop(options);
        if (!tokens[i].is("BULK")) continue;
        const auto collect = nextCode(i + 1);
        if (collect == tokens.size() || !tokens[collect].is("COLLECT")) continue;
        const auto into = nextCode(collect + 1);
        if (into < tokens.size() && tokens[into].is("INTO")) {
          tokens[i].contextualKeyword = true;
          tokens[collect].contextualKeyword = true;
        }
      }
    }
    for (const auto &error : ast->diagnostics)
      if (error.code == DiagnosticCode::ResourceLimit ||
          error.code == DiagnosticCode::Stopped)
        throw Failure{error.code, error.message, error.range};
    const bool moduleArguments = dialect == Dialect::SQLite && preserveModuleArguments(tokens, *ast);
    const auto markTypeModifier = [&](const auto &type) {
      if (isOlapExtension(options.language.extension) && (type.structured || type.arrayDimensions)) {
        // Only mark a range confirmed by the parser, never expression
        // comparisons or shifts which happen to use the same symbols.
        auto part = std::lower_bound(tokens.begin(), tokens.end(), type.origin.begin,
            [](const auto &entry, std::size_t offset) { return entry.range.begin < offset; });
        for (; part != tokens.end() && part->range.begin < type.origin.end; ++part) {
          part->collectionType = true;
          if (part->symbol("(")) part->inlineTypeModifier = true;
        }
        return;
      }
      // Length and precision stay with their type, even in a vertical DDL list.
      // String-valued lists such as ENUM and SET can still use ordinary wrapping.
      if (type.arguments.empty() || type.arguments.size() > 2 ||
          std::any_of(type.arguments.begin(), type.arguments.end(),
                      [](const TypeArgument &argument) { return argument.kind == TokenKind::String; }))
        return;
      auto token = std::lower_bound(tokens.begin(), tokens.end(), type.origin.begin,
          [](const auto &entry, std::size_t offset) { return entry.range.begin < offset; });
      for (; token != tokens.end() && token->range.begin < type.origin.end; ++token) {
        if (token->symbol("(")) {
          token->inlineTypeModifier = true;
          break;
        }
      }
    };
    for (const auto &statement : ast->statements) {
      if (const auto &execute = statement.sqlServerExecute) {
        const auto range = execute->resultSetsOrigin;
        auto token = std::lower_bound(tokens.begin(), tokens.end(), range.begin,
            [](const auto &entry, std::size_t offset) { return entry.range.begin < offset; });
        for (; token != tokens.end() && token->range.begin < range.end; ++token)
          token->contextualKeyword = token->is("RESULT") || token->is("SETS") ||
              token->is("OBJECT") || token->is("TYPE") || token->is("NONE") ||
              token->is("UNDEFINED") || token->is("XML");
        if (execute->resultDefinitions)
          for (const auto &definition : *execute->resultDefinitions)
            if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape))
              for (const auto &column : *columns) markTypeModifier(column.type);
      }
      if (statement.inspection && statement.inspection->dorisFunction)
        for (const auto &parameter : statement.inspection->dorisFunction->arguments)
          markTypeModifier(parameter);
      if (!statement.ddl) continue;
      for (const auto &column : statement.ddl->definitions) markTypeModifier(column.type);
      for (const auto &action : statement.ddl->actions) {
        if (action.column) markTypeModifier(action.column->type);
        if (action.type) markTypeModifier(*action.type);
      }
    }
    std::unordered_set<std::size_t> names;
    for (auto range : routineIdentifiers)
      names.insert(range.begin);
    for (auto range : ast->identifierRanges)
      names.insert(range.begin);
    for(ExprId id=1;id<=ast->ast.size();++id) {
      const auto &expression=ast->ast.expression(id);
      if(expression.kind!=ExprKind::TypedLiteral || !expression.castType || expression.castType->name.size()!=1)continue;
      const auto &part=expression.castType->name[0];const auto spelling=asciiUpper(ast->ast.identifier(part.identifier));
      if (!part.quoted && (spelling == "DATE" || spelling == "TIME" || spelling == "TIMESTAMP" ||
          spelling == "INTERVAL" || (ast->options.extension == SqlExtension::Dameng && spelling == "DATETIME")))
        names.erase(part.range.begin);
    }
    const auto tokenAt = [&](std::size_t offset) {
      return std::lower_bound(tokens.begin(), tokens.end(), offset,
          [](const auto &token, std::size_t at) { return token.range.begin < at; });
    };
    if (style.alignAliases || options.language.extension == SqlExtension::DuckDb) {
      // Only a parser-confirmed implicit alias is eligible. AS itself is
      // already aligned, including when comments separate AS from the name.
      const auto markPrefix = [&](const auto alias) {
        if (options.language.extension != SqlExtension::DuckDb) return false;
        auto separator = alias + 1;
        while (separator != tokens.end() && separator->kind == TokenKind::Comment) ++separator;
        if (separator == tokens.end() || !separator->symbol(":")) return false;
        separator->duckDbAliasColon = true;
        return true;
      };
      const auto markAliases = [&](const SelectStatement &statement) {
        if (options.language.extension == SqlExtension::DuckDb) {
          for (const auto &table : statement.tables) {
            if (!table.alias || table.inferredFunctionAlias) continue;
            const auto begin = table.alias->range.begin;
            const auto alias = tokenAt(begin);
            if (alias != tokens.end() && alias->range.begin == begin) markPrefix(alias);
          }
        }
        for (const auto &projection : statement.projections) {
          if (!projection.alias) continue;
          const auto begin = projection.alias->range.begin;
          const auto alias = tokenAt(begin);
          if (alias == tokens.end() || alias->range.begin != begin) continue;
          if (markPrefix(alias) || !style.alignAliases) continue;
          auto prev = alias;
          while (prev != tokens.begin() && (prev - 1)->kind == TokenKind::Comment) --prev;
          if (prev != tokens.begin() && !(prev - 1)->is("AS")) alias->projectionAlias = true;
        }
      };
      for (const auto &statement : ast->statements) markAliases(statement);
      for (QueryId id = 1; id <= ast->ast.queryCount(); ++id) markAliases(ast->ast.query(id));
    }
    for (const auto &list : ast->ddlOptionLists) {
      const auto first = tokenAt(list.front().begin);
      if (first == tokens.end() || first->range.begin != list.front().begin) continue;
      first->ddlOptionListEnd = tokenAt(list.back().end) - tokens.begin();
      for (const auto &option : list) {
        const auto token = tokenAt(option.begin);
        if (token == tokens.end() || token->range.begin != option.begin) continue;
        token->contextualKeyword = true;
        token->ddlOptionEnd = tokenAt(option.end) - tokens.begin();
      }
    }
    for (const auto keyword : ast->ddlOptionKeywords) {
      const auto token = tokenAt(keyword.begin);
      if (token != tokens.end() && token->range.begin == keyword.begin)
        token->contextualKeyword = true;
    }
    const FToken *previous = nullptr;
    for (auto &token : tokens) {
      // Routine bodies may be parsed separately. Qualified T-SQL names and
      // CLR/XML methods still retain their spelling under keyword casing.
      token.identifier = names.count(token.range.begin) ||
          (dialect == Dialect::SQLServer && token.kind == TokenKind::Word && previous &&
           (previous->symbol(".") || previous->symbol("::")));
      if (token.kind != TokenKind::Comment) previous = &token;
    }
    if (options.language.extension == SqlExtension::ClickHouse) {
      const auto atOffset = [&](std::size_t offset) {
        return std::lower_bound(tokens.begin(), tokens.end(), offset,
            [](const auto &token, std::size_t at) { return token.range.begin < at; });
      };
      const auto mark = [&](const auto &statement) {
        for (const auto &relation : statement.relations) {
          if (!relation.clickHouseJoin) continue;
          const auto span = relation.clickHouseJoin->origin;
          for (auto token = atOffset(span.begin); token != tokens.end() && token->range.begin < span.end; ++token) {
            if (token->kind != TokenKind::Word) continue;
            token->contextualKeyword = true;
            token->clickHouseJoinHead = token->range.begin == span.begin;
            token->clickHouseJoinTail = !token->clickHouseJoinHead;
          }
        }
        for (const auto &order : statement.orderBy) {
          const auto &fill = order.clickHouseFill;
          if (!fill) continue;
          const auto fillToken = atOffset(fill->fillKeyword.begin);
          if (fillToken != tokens.end() && fillToken->range.begin == fill->fillKeyword.begin)
            fillToken->contextualKeyword = true;
          for (const auto word : {fill->fromKeyword, fill->toKeyword, fill->stepKeyword, fill->stalenessKeyword}) {
            if (word.begin == word.end) continue;
            const auto token = atOffset(word.begin);
            if (token != tokens.end() && token->range.begin == word.begin)
              token->contextualKeyword = token->clickHouseFillBound = true;
          }
        }
        const auto outputKeyword = [&](std::size_t offset) {
          const auto token = atOffset(offset);
          if (token != tokens.end() && token->range.begin == offset)
            token->contextualKeyword = token->clickHouseSettings = true;
        };
        if (statement.clickHouseSettings && !statement.clickHouseSettings->standalone)
          outputKeyword(statement.clickHouseSettings->origin.begin);
        if (statement.clickHouseOutput) {
          outputKeyword(statement.clickHouseOutput->origin.begin);
          if (statement.clickHouseOutput->settings) outputKeyword(statement.clickHouseOutput->settings->origin.begin);
        }
        if (statement.clickHouseInterpolation) {
          const auto at = statement.clickHouseInterpolation->origin.begin;
          const auto token = atOffset(at);
          if (token != tokens.end() && token->range.begin == at)
            token->contextualKeyword = token->clickHouseInterpolation = true;
        }
      };
      for (const auto &statement : ast->statements) mark(statement);
      for (QueryId id = 1; id <= ast->ast.queryCount(); ++id) mark(ast->ast.query(id));
    }
    if (options.language.extension == SqlExtension::DuckDb ||
        options.language.extension == SqlExtension::ClickHouse ||
        isOlapExtension(options.language.extension)) {
      // Only literals need a gap after SELECT or an argument separator.
      // A postfix lookup on the same line stays attached to its receiver.
      if (isDorisGrammar(options.language.extension)) {
        for (ExprId id = 1; id <= ast->ast.size(); ++id) {
          const auto &value = ast->ast.expression(id);
          if (value.castType && (value.kind == ExprKind::Cast || value.kind == ExprKind::Convert)) {
            markTypeModifier(*value.castType);
            const auto head = tokenAt(value.range.begin);
            if (head != tokens.end() && head->range.begin == value.range.begin &&
                (head->is("CAST") || head->is("TRY_CAST")))
              head->contextualKeyword = true;
          }
          if (value.kind != ExprKind::ArrayConstructor || value.value != "[]") continue;
          const auto at = tokenAt(value.range.begin);
          if (at != tokens.end() && at->range.begin == value.range.begin && at->symbol("["))
            at->arrayLiteralStart = true;
        }
      }
      const auto markProjection = [&](const Projection &projection) {
        for (const auto origin : {projection.exclusionKeyword, projection.replacementKeyword, projection.renameKeyword}) {
          if (!origin.end) continue;
          const auto at = std::lower_bound(tokens.begin(), tokens.end(), origin.begin,
              [](const auto &entry, auto position) { return entry.range.begin < position; });
          if (at != tokens.end() && at->range.begin == origin.begin) at->wildcardModifier = true;
        }
      };
      const auto mark = [&](const SelectStatement &statement) {
        for (const auto &projection : statement.projections) markProjection(projection);
      };
      for (const auto &statement : ast->statements) mark(statement);
      for (QueryId id = 1; id <= ast->ast.queryCount(); ++id) mark(ast->ast.query(id));
      if (options.language.extension == SqlExtension::DuckDb)
        for (ExprId id = 1; id <= ast->ast.size(); ++id) {
          const auto &selection = ast->ast.expression(id).duckDbColumns;
          if (selection && selection->wildcard) markProjection(*selection->wildcard);
        }
    }
    if (mysql(dialect))
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &value = ast->ast.expression(id);
        if (value.mySqlLiteralIntroducer != "N") continue;
        const auto intro = std::lower_bound(tokens.begin(), tokens.end(), value.range.begin,
            [](const auto &entry, auto at) { return entry.range.begin < at; });
        if (intro != tokens.end() && intro->range.begin == value.range.begin)
          intro->adjacentStringIntroducer = true;
      }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None)
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &value = ast->ast.expression(id);
        if (!value.mySqlJsonValue || asciiUpper(value.mySqlJsonValue->pathIntroducer) != "N") continue;
        const auto start = ast->ast.expression(value.operands[1]).range.begin;
        const auto intro = std::lower_bound(tokens.begin(), tokens.end(), start,
            [](const auto &entry, auto at) { return entry.range.begin < at; });
        if (intro != tokens.end() && intro->range.begin == start)
          intro->adjacentStringIntroducer = true;
      }
    if (jsonMembershipDialect(dialect) && options.language.extension == SqlExtension::None)
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &predicate = ast->ast.expression(id);
        if (predicate.kind != ExprKind::Binary || predicate.value != "MEMBER OF") continue;
        const auto left = ast->ast.expression(predicate.operands.front()).range.end;
        const auto right = ast->ast.expression(predicate.operands.back()).range.begin;
        auto first = std::lower_bound(tokens.begin(), tokens.end(), left,
            [](const auto &entry, auto at) { return entry.range.begin < at; });
        for (; first != tokens.end() && first->range.begin < right; ++first)
          if (first->is("MEMBER") || first->is("OF")) first->contextualKeyword = true;
      }
    if (mysql(dialect)) {
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &expr = ast->ast.expression(id);
        if (!expr.mysqlGroupConcat || !expr.mysqlGroupConcat->separatorKeyword.end) continue;
        const auto at = expr.mysqlGroupConcat->separatorKeyword.begin;
        auto token = std::lower_bound(tokens.begin(), tokens.end(), at,
            [](const auto &entry, auto position) { return entry.range.begin < position; });
        if (token != tokens.end() && token->range.begin == at)
          token->contextualKeyword = true;
      }
    }
    if (dialect == Dialect::Oracle) {
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &expr = ast->ast.expression(id);
        if (!expr.oracleListAgg || expr.oracleListAgg->overflow == ListAggOverflow::Default) continue;
        const auto &range = expr.oracleListAgg->overflowRange;
        auto token = std::lower_bound(tokens.begin(), tokens.end(), range.begin,
            [](const auto &entry, auto position) { return entry.range.begin < position; });
        for (; token != tokens.end() && token->range.begin < range.end; ++token)
          if (token->kind == TokenKind::Word && !token->identifier && (token->up == "OVERFLOW" ||
              token->up == "TRUNCATE" || token->up == "ERROR" || token->up == "WITHOUT" || token->up == "COUNT"))
            token->contextualKeyword = true;
      }
    }
    if (dialect == Dialect::SQLServer || dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle ||
        mysql(dialect) || dialect == Dialect::SQLite || dialect == Dialect::Db2) {
      const auto tokenAt = [&](std::size_t offset) {
        return std::lower_bound(tokens.begin(), tokens.end(), offset,
            [](const auto &entry, auto position) { return entry.range.begin < position; });
      };
      for (ExprId id = 1; id <= ast->ast.size(); ++id) {
        const auto &expression = ast->ast.expression(id);
        // NTH_VALUE(...) FROM LAST is a value-position modifier. A later FROM
        // in the same projection still starts the query's source clause.
        if (expression.kind == ExprKind::Window && expression.windowValuePosition) {
          const auto position = tokenAt(expression.windowValuePosition->origin.begin);
          if (position != tokens.end() && position->is("FROM"))
            position->windowPositionFrom = true;
        }
        if (expression.kind == ExprKind::Db2SpecialRegister && expression.value == "CURRENT LOCK TIMEOUT") {
          for (auto token = tokenAt(expression.range.begin);
               token != tokens.end() && token->range.begin < expression.range.end; ++token)
            token->contextualKeyword |= token->kind == TokenKind::Word && !token->identifier;
        }
        if (expression.kind != ExprKind::SqlTrim) continue;
        auto token = tokenAt(expression.range.begin);
        if (token == tokens.end()) continue;
        token->identifier = false;
        token->contextualKeyword = true;
        for (++token; token != tokens.end() && token->range.begin < expression.range.end; ++token) {
          if (token->kind == TokenKind::Comment || token->symbol("(")) continue;
          if (token->is("BOTH") || token->is("LEADING") || token->is("TRAILING"))
            token->contextualKeyword = true;
          break;
        }
      }
      const auto markContext = [&](const Statement &statement) {
        if (options.language.extension == SqlExtension::DuckDb && statement.inspection &&
            (statement.inspection->kind == InspectionKind::DuckDbSummarize ||
             statement.inspection->kind == InspectionKind::Describe)) {
          const auto head = tokenAt(statement.range.begin);
          if (head != tokens.end() && head->range.begin == statement.range.begin && head->kind == TokenKind::Word) {
            head->identifier = false;
            head->contextualKeyword = true;
          }
        }
        if (statement.postgresExplain || statement.cockroachExplain) {
          const auto keyword = tokenAt(statement.range.begin);
          if (keyword != tokens.end() && keyword->is("EXPLAIN")) keyword->contextualKeyword = true;
        }
        if (statement.postgresExplain)
          for (const auto &option : statement.postgresExplain->options)
            for (auto token = tokenAt(option.origin.begin);
                 token != tokens.end() && token->range.begin < option.origin.end; ++token)
              token->contextualKeyword |= token->kind == TokenKind::Word && !token->identifier;
        if (statement.ddl && statement.ddl->object == ObjectKind::Type) {
          const auto &name = statement.ddl->name;
          if (!name.empty())
            for (auto token = tokenAt(statement.range.begin);
                 token != tokens.end() && token->range.begin < name.front().range.begin; ++token)
              if (token->is("TYPE")) token->contextualKeyword = true;
          if (statement.ddl->postgresEnumLabels && !name.empty())
            for (auto token = tokenAt(name.back().range.end);
                 token != tokens.end() && token->range.begin < statement.range.end; ++token) {
              if (token->is("ENUM")) token->contextualKeyword = true;
              if (token->symbol("(")) break;
            }
          if (statement.ddl->postgresTypeAlter && !name.empty())
            for (auto token = tokenAt(name.back().range.end);
                 token != tokens.end() && token->range.begin < statement.range.end; ++token)
              if (token->kind == TokenKind::Word && !token->identifier &&
                  (token->is("ATTRIBUTE") || token->is("OWNER") || token->is("VALUE") ||
                   token->is("BEFORE") || token->is("AFTER") || token->is("TYPE") ||
                   token->is("RESTRICT") || token->is("CASCADE")))
                token->contextualKeyword = true;
        }
        if (statement.ddl && dialect == Dialect::MariaDB) {
          const auto markStorage = [&](const auto &column) {
            if (!column.mariaDbPersistent) return;
            const auto token = tokenAt(column.mariaDbPersistent->begin);
            if (token != tokens.end() && token->range.begin == column.mariaDbPersistent->begin)
              token->contextualKeyword = true;
          };
          for (const auto &column : statement.ddl->definitions) markStorage(column);
          for (const auto &action : statement.ddl->actions)
            if (action.column) markStorage(*action.column);
        }
        if (statement.ddl && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlColumnPlacement)) {
          for (const auto &action : statement.ddl->actions) {
            if (!action.mysqlPlacement) continue;
            const auto token = tokenAt(action.mysqlPlacement->origin.begin);
            if (token != tokens.end() && token->range.begin == action.mysqlPlacement->origin.begin)
              token->contextualKeyword = true;
          }
        }
        if (statement.ddl && isDorisGrammar(options.language.extension)) {
          const auto markRole = [&](const auto &column) {
            if (!column.dorisRole) return;
            const auto token = tokenAt(column.dorisRole->origin.begin);
            if (token != tokens.end() && token->range.begin == column.dorisRole->origin.begin)
              token->contextualKeyword = true;
          };
          for (const auto &column : statement.ddl->definitions) markRole(column);
          for (const auto &action : statement.ddl->actions) {
            if (action.column) markRole(*action.column);
            if (!action.dorisChange) continue;
            const auto &change = *action.dorisChange;
            if (change.group && change.group->end != action.origin.end) continue;
            for (auto token = tokenAt(change.origin.begin);
                 token != tokens.end() && token->range.begin < change.origin.end; ++token) {
              if (token->is("AFTER") || token->is("FIRST") || token->is("PROPERTIES") ||
                  token->is("TO") || token->is("FROM")) token->contextualKeyword = true;
            }
          }
        }
        if (statement.ddl && statement.ddl->oracleView) {
          const auto &view = *statement.ddl->oracleView;
          if (view.alteredReliance || view.action == OracleViewAction::Editionable ||
              view.action == OracleViewAction::Noneditionable) {
            auto end = tokenAt(view.origin.end);
            const auto start = tokenAt(view.origin.begin);
            while (end != start) {
              const auto token = --end;
              if (token->kind == TokenKind::Comment) continue;
              if (token->is("RELY") || token->is("NORELY") || token->is("EDITIONABLE") || token->is("NONEDITIONABLE"))
                token->contextualKeyword = true;
              break;
            }
          }
          for (const auto &item : statement.ddl->oracleView->keys) {
            // The state is a suffix. Never treat the same spelling in an
            // earlier alias, constraint or referenced object as a keyword.
            auto end = tokenAt(item.origin.end);
            const auto start = tokenAt(item.origin.begin);
            int stateWords = 1 + int(item.rely.has_value()) + int(item.explicitNovalidate);
            while (end != start && stateWords) {
              const auto token = --end;
              if (token->is("RELY") || token->is("NORELY") || token->is("DISABLE") || token->is("NOVALIDATE")) {
                token->contextualKeyword = true;
                --stateWords;
              }
            }
          }
        }
        if (statement.ddl && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::InvisibleColumns)) {
          const auto markVisibility = [&](const std::optional<ColumnVisibility> &visibility) {
            if (!visibility) return;
            const auto token = tokenAt(visibility->origin.begin);
            if (token != tokens.end() && token->range.begin == visibility->origin.begin)
              token->contextualKeyword = true;
          };
          if (statement.ddl->oracleView)
            for (const auto &entry : statement.ddl->oracleView->visibility) markVisibility(entry.second);
          for (const auto &column : statement.ddl->definitions) markVisibility(column.visibility);
          for (const auto &action : statement.ddl->actions) {
            markVisibility(action.columnVisibility);
            if (action.column) markVisibility(action.column->visibility);
          }
        }
        if (statement.ddl && statement.ddl->duckDbMacro && !statement.ddl->name.empty()) {
          const auto &macro = *statement.ddl->duckDbMacro;
          if (!macro.functionKeyword)
            for (auto token = tokenAt(statement.range.begin);
                 token != tokens.end() && token->range.begin < statement.ddl->name.front().range.begin; ++token)
              if (token->is("MACRO")) token->contextualKeyword = true;
          for (const auto &parameter : macro.parameters)
            if (parameter.type && resolveDuckDbNumericType(lowerTypeSpec(*ast, *parameter.type))) {
              const auto token = tokenAt(parameter.type->origin.begin);
              if (token != tokens.end() && token->kind == TokenKind::Word) {
                token->identifier = false;
                token->contextualKeyword = true;
              }
            }
        }
        if (statement.mySqlDelayed) {
          const auto token = tokenAt(statement.mySqlDelayed->begin);
          if (token != tokens.end() && token->is("DELAYED")) token->contextualKeyword = true;
        }
        if (statement.oracleStorage || statement.oracleDatabaseLink || statement.oracleCloseLink || statement.postgresForeignData ||
            statement.postgresEventTrigger ||
            (statement.ddl && statement.ddl->postgresForeignTable) || statement.mySqlAccount ||
            (statement.mySqlReplication && statement.arguments.empty()))
          for (auto token = tokenAt(statement.range.begin);
               token != tokens.end() && token->range.begin < statement.range.end; ++token)
            token->contextualKeyword |= token->kind == TokenKind::Word && !token->identifier;
        const auto markHints = [&](SourceRange origin) {
          for (auto token = tokenAt(origin.begin);
               token != tokens.end() && token->range.begin < origin.end; ++token) {
              token->tableHint = true;
              token->contextualKeyword |= token->kind == TokenKind::Word && !token->identifier;
          }
        };
        if (statement.ddl && statement.ddl->cockroachIndex)
          for (const auto &target : statement.ddl->cockroachIndex->targets) markHints(target.origin);
        for (const auto &hint : statement.sqlServerQueryHints) markHints(hint.origin);
        const auto markSelection = [&](const TableSource &table) {
          if (table.cockroachHints) markHints(table.cockroachHints->origin);
          for (const auto &hint : table.indexHints) markHints(hint.origin);
          if (!table.sqlServerHints.empty()) {
            auto start = tokenAt(table.sqlServerHints.front().origin.begin);
            auto previous = [&](auto token) {
              while (token != tokens.begin() && (--token)->kind == TokenKind::Comment) {}
              return token;
            };
            const auto open = previous(start);
            if (open->symbol("(")) {
              const auto with = previous(open);
              start = with->is("WITH") ? with : open;
            }
            markHints({start->range.begin, table.sqlServerHints.back().origin.end});
          }
          if (table.partitionSelection.empty()) return;
          const auto token = tokenAt(table.partitionSelectionRange.begin);
          if (token != tokens.end() && token->range.begin == table.partitionSelectionRange.begin)
            token->contextualKeyword = true;
        };
        if (statement.target) markSelection(*statement.target);
        for (const auto &table : statement.tables) markSelection(table);
        const auto markTraversal = [&](SourceRange origin) {
          for (auto token = tokenAt(origin.begin);
               token != tokens.end() && token->range.begin < origin.end; ++token)
            token->contextualKeyword |= token->kind == TokenKind::Word && !token->identifier;
        };
        if (const auto &log = statement.oracleErrorLogging) {
          for (auto token = tokenAt(log->origin.begin);
               token != tokens.end() && token->range.begin < log->origin.end; ++token)
            if (!token->identifier && (token->is("LOG") || token->is("ERRORS") || token->is("REJECT") ||
                token->is("LIMIT") || token->is("UNLIMITED"))) token->contextualKeyword = true;
        }
        if (statement.tiDbRecovery) markTraversal(statement.tiDbRecovery->origin);
        if (statement.db2SetPath) markTraversal(statement.range);
        if (statement.db2SetLockTimeout || statement.firebirdSession) markTraversal(statement.range);
        if (statement.postgresRuntimeSetting && statement.postgresRuntimeSetting->system)
          markTraversal(statement.postgresRuntimeSetting->system->origin);
        if (dialect == Dialect::Db2 && statement.kind == StatementKind::Merge)
          for (const auto &branch : statement.mergeClauses)
            if (branch.db2Signal) markTraversal({branch.origin.begin, branch.db2Signal->stateOrigin.end});
        if (statement.db2Explain && statement.source) {
          markTraversal(statement.db2Explain->origin);
          auto child = tokenAt(ast->ast.query(statement.source).range.begin);
          if (child != tokens.end()) child->wrappedStatementStart = true;
        }
        if (const auto &setting = statement.damengIdentityInsert; setting && !setting->table.empty()) {
          markTraversal({setting->origin.begin, setting->table.front().range.begin});
          markTraversal({setting->table.back().range.end, setting->origin.end});
        }
        if (statement.postgresRole && statement.postgresRole->action != PgRoleAction::Configure)
          markTraversal(statement.postgresRole->origin);
        if (statement.oracleSynonym) markTraversal(statement.range);
        const auto markTemporalKey = [&](const auto &constraint) {
          if (!constraint.postgres) return;
          for (const auto &range : {constraint.postgres->withoutOverlaps, constraint.postgres->period,
                                    constraint.postgres->referencedPeriod, constraint.postgres->noInherit})
            if (range) markTraversal(*range);
        };
        if (statement.ddl) {
          for (const auto &col : statement.ddl->definitions)
            for (const auto &constraint : col.constraints) markTemporalKey(constraint);
          for (const auto &constraint : statement.ddl->constraints) markTemporalKey(constraint);
          for (const auto &action : statement.ddl->actions)
            if (action.constraint) markTemporalKey(*action.constraint);
        }
        if (statement.ddl && statement.ddl->tiDbTtl) markTraversal(statement.ddl->tiDbTtl->origin);
        if (statement.setOperation) markTraversal(statement.setOperation->origin);
        if (statement.ddl && statement.ddl->object == ObjectKind::Sequence &&
            !statement.ddl->name.empty() && !statement.ddl->sequenceOptions.empty())
          markTraversal({statement.ddl->name.back().range.end, statement.range.end});
        if (statement.copy) {
          if (statement.copy->format) markTraversal(statement.copy->formatOrigin);
          if (statement.copy->forceArray) markTraversal(statement.copy->forceArrayOrigin);
        }
        for (const auto &cte : statement.ctes) {
          if (cte.search) markTraversal(cte.search->origin);
          if (cte.cycle) markTraversal(cte.cycle->origin);
        }
        if (const auto &output = statement.sqlServerOutput) {
          auto token = tokenAt(output->origin.begin);
          for (; token != tokens.end() && token->range.begin < output->origin.end; ++token)
            token->contextualKeyword = token->kind == TokenKind::Word;
        }
        if (const auto &output = statement.postgresReturning)
          for (const auto &alias : output->aliases) {
            const auto token = tokenAt(alias.origin.begin);
            if (token != tokens.end() && token->range.begin == alias.origin.begin)
              token->contextualKeyword = true;
          }
        if (statement.ddl && statement.ddl->postgresRecursiveView) {
          const auto &range = *statement.ddl->postgresRecursiveView;
          const auto token = tokenAt(range.begin);
          if (token != tokens.end() && token->range.begin == range.begin && token->is("RECURSIVE"))
            token->contextualKeyword = true;
        }
        if (statement.ddl && statement.ddl->postgresViewOptions) {
          const auto range = statement.ddl->postgresViewOptions->origin;
          for (auto token = tokenAt(range.begin); token != tokens.end() && token->range.begin < range.end; ++token)
            if (token->kind == TokenKind::Word && (token->is("SECURITY_BARRIER") ||
                token->is("SECURITY_INVOKER") || token->is("CHECK_OPTION")))
              token->contextualKeyword = true;
        }
        if (statement.ddl && !statement.ddl->sqlServerViewAttributes.empty()) {
          for (auto token = tokenAt(statement.range.begin);
               token != tokens.end() && token->range.begin < statement.range.end && !token->is("AS"); ++token) {
            for (const auto attribute : statement.ddl->sqlServerViewAttributes)
              if (token->kind == TokenKind::Word && !token->identifier &&
                  token->is(sqlServerViewAttributeName(attribute))) token->contextualKeyword = true;
          }
        }
        if (statement.ddl && statement.ddl->sqlServerAlterIndex)
          markTraversal(statement.ddl->sqlServerAlterIndex->origin);
        if (statement.ddl)
          for (const auto &directive : statement.ddl->mysqlAlterDirectives) markTraversal(directive.origin);
        if (statement.ddl)
          for (const auto &action : statement.ddl->actions) {
            if (action.kind != AlterKind::SetGenerationExpression && action.kind != AlterKind::DropGenerationExpression)
              continue;
            for (auto token = tokenAt(action.origin.begin);
                 token != tokens.end() && token->range.begin < action.origin.end; ++token)
              if (token->is("EXPRESSION") && !token->identifier) token->contextualKeyword = true;
          }
        if (statement.ddl && statement.ddl->partition) {
          const auto range = statement.ddl->partition->origin;
          static const std::unordered_set<std::string> words = {
              "COLUMNS", "LIST", "RANGE", "HASH", "KEY", "LESS", "THAN", "MAXVALUE", "STORAGE"};
          for (auto token = tokenAt(range.begin); token != tokens.end() && token->range.begin < range.end; ++token)
            token->contextualKeyword |= token->kind == TokenKind::Word && words.count(token->up);
        }
        if (statement.ddl && statement.ddl->partitionOperation) {
          const auto range = statement.ddl->partitionOperation->origin;
          for (auto token = tokenAt(range.begin); token != tokens.end() && token->range.begin < range.end; ++token)
            token->contextualKeyword |= token->kind == TokenKind::Word;
        }
      };
      for (const auto &statement : ast->statements) markContext(statement);
      for (QueryId id = 1; id <= ast->ast.queryCount(); ++id) markContext(ast->ast.query(id));
    }
    if (depth && dialect == Dialect::PostgreSQL) {
      for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (!tokens[i].is("GET")) continue;
        auto previous = i;
        while (previous && tokens[previous - 1].kind == TokenKind::Comment) --previous;
        if (previous) {
          const auto &token = tokens[previous - 1];
          if (!token.symbol(";") && !token.is("BEGIN") && !token.is("THEN") &&
              !token.is("ELSE") && !token.is("LOOP")) continue;
        }
        auto area = i + 1;
        while (area < tokens.size() && tokens[area].kind == TokenKind::Comment) ++area;
        auto header = area;
        if (area < tokens.size() && (tokens[area].is("CURRENT") || tokens[area].is("STACKED"))) {
          do { ++header; } while (header < tokens.size() && tokens[header].kind == TokenKind::Comment);
        }
        if (header == tokens.size() || !tokens[header].is("DIAGNOSTICS")) continue;
        tokens[i].contextualKeyword = tokens[header].contextualKeyword = true;
        if (area != header) tokens[area].contextualKeyword = true;
        bool field = false;
        for (i = header + 1; i < tokens.size() && !tokens[i].symbol(";"); ++i) {
          auto &token = tokens[i];
          if (token.kind == TokenKind::Comment) continue;
          if (field) token.contextualKeyword = std::any_of(std::begin(pgDiagnosticFields), std::end(pgDiagnosticFields),
              [&](const auto &value) { return token.is(value.spelling); });
          field = token.symbol("=") || token.symbol(":=");
        }
      }
    }
    result.sql = formatLayoutTokens(dialect, source, style, options, depth, tokens,
                                    result.syntaxSupported);
    stop(options);
    auto after = tokenize(dialect, result.sql, options);
    if (moduleArguments) {
      auto checked = compile(dialect, result.sql, language);
      for (const auto &error : checked->diagnostics)
        if (error.code == DiagnosticCode::ResourceLimit || error.code == DiagnosticCode::Stopped)
          throw Failure{error.code, error.message, error.range};
      preserveModuleArguments(after, *checked);
    }
    if (tokens.size() != after.size())
      throw Failure{
          DiagnosticCode::InvalidQueryShape,
          "formatting would change SQL token boundaries; text left unchanged",
          {}};
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      const auto &a = tokens[i];
      const auto &b = after[i];
      bool equal = a.kind == b.kind && a.opaque == b.opaque &&
                   (a.raw == b.raw ||
                    (a.kind == TokenKind::Word && !a.identifier &&
                     upper(a.raw) == upper(b.raw)) ||
                    a.changedBody);
      if (!equal)
        throw Failure{DiagnosticCode::InvalidQueryShape,
                      "formatting would change a literal, comment or token; "
                      "text left unchanged",
                      a.range};
      result.mapping.push_back({a.range, b.range});
    }
  } catch (const Failure &error) {
    result.sql.clear();
    result.mapping.clear();
    result.diagnostics.push_back({error.code, error.range, error.message});
  } catch (const std::exception &error) {
    result.sql.clear();
    result.mapping.clear();
    result.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, error.what()});
  }
  return result;
}

} // namespace quesail::sql::compiler::cst_fmt_detail

namespace quesail::sql::compiler {
FormatResult formatSql(Dialect dialect, std::string source,
                       const FormatStyle &style, FormatOptions options) {
  return cst_fmt_detail::runFormat(dialect, std::move(source), style, std::move(options), 0, false);
}

FormatResult formatSqlRange(Dialect dialect, std::string source, SourceRange range,
                            const FormatStyle &style, FormatOptions options) {
  const std::size_t n = source.size();
  const std::size_t selBegin = std::min(range.begin, n);
  const std::size_t selEnd = std::max(selBegin, std::min(range.end, n));
  if (selBegin >= selEnd) {
    FormatResult unchanged;
    unchanged.sql = std::move(source);
    unchanged.syntaxSupported = true;
    return unchanged;
  }

  const auto cst = cst::parseSqlCst(dialect, source, options.language);
  const auto root = cst.redRoot();
  std::optional<std::size_t> targetBegin;
  std::optional<std::size_t> targetEnd;
  if (root) {
    for (const auto &child : root->children()) {
      if (child->kind() != cst::SyntaxKind::Statement) continue;
      const SourceRange full = child->fullRange();
      const SourceRange text = child->textRange();
      if (full.end <= selBegin || full.begin >= selEnd) continue;
      if (text.end <= text.begin) continue;
      targetBegin = targetBegin ? std::min(*targetBegin, text.begin) : text.begin;
      targetEnd = targetEnd ? std::max(*targetEnd, text.end) : text.end;
    }
  }

  if (!targetBegin || !targetEnd || *targetBegin >= *targetEnd) {
    FormatResult unchanged;
    unchanged.sql = std::move(source);
    unchanged.syntaxSupported = true;
    return unchanged;
  }

  const std::size_t b = *targetBegin;
  const std::size_t e = *targetEnd;
  FormatResult sub = formatSql(dialect, source.substr(b, e - b), style, std::move(options));
  if (!sub.ok()) {
    for (auto &d : sub.diagnostics) {
      d.range.begin += b;
      d.range.end += b;
    }
    return sub;
  }

  FormatResult out;
  out.sql.reserve(b + sub.sql.size() + (n - e));
  out.sql.append(source, 0, b);
  out.sql.append(sub.sql);
  out.sql.append(source, e, n - e);
  out.syntaxSupported = sub.syntaxSupported;
  out.mapping.reserve(sub.mapping.size());
  for (const auto &m : sub.mapping) {
    out.mapping.push_back(
        {{m.before.begin + b, m.before.end + b}, {m.after.begin + b, m.after.end + b}});
  }
  return out;
}

} // namespace quesail::sql::compiler
