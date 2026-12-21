#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
namespace quesail::sql::compiler {
using namespace conversion_detail;

namespace conversion_detail {
bool statementSeparator(const Token &token) {
  return token.kind == TokenKind::Symbol && token.value == ";";
}

std::size_t scriptStatementEnd(DialectProfile profile, const std::vector<Token> &tokens, std::size_t first,
                               std::size_t sourceSize, std::optional<std::size_t> nextBatch,
                               bool postgresPackages) {
  const auto next = statementEndIndex(profile, tokens, first, postgresPackages);
  if (next >= tokens.size()) return sourceSize;
  // A normalized GO separates client batches without terminating a native statement.
  if (isDialectFamily(profile, DialectFamily::SqlServer) && nextBatch && tokens[next].range.begin == *nextBatch)
    return *nextBatch;
  return tokens[next].range.end;
}

void shift(std::vector<Diagnostic> &diagnostics, std::size_t offset) {
  for (auto &d : diagnostics) {
    d.range.begin += offset;
    d.range.end += offset;
  }
}

std::string mysqlClientDefinition(std::string sql) {
  while(!sql.empty() && (sql.back()=='\n' || sql.back()==' '))sql.pop_back();
  if(!sql.empty() && sql.back()==';')sql.pop_back();
  std::string delimiter="$$";
  while(sql.find(delimiter)!=std::string::npos)delimiter+='$';
  return "DELIMITER "+delimiter+"\n"+sql+delimiter+"\nDELIMITER ;";
}

std::string firebirdClientDefinition(std::string sql) {
  while (!sql.empty() && std::isspace(static_cast<unsigned char>(sql.back()))) sql.pop_back();
  std::string delimiter = "^";
  for (std::size_t serial = 0; sql.find(delimiter) != std::string::npos; ++serial)
    delimiter = "^nvd" + std::to_string(serial) + "^";
  return "SET TERM " + delimiter + ";\n" + sql + delimiter + "\nSET TERM ;" + delimiter;
}

std::string normalizeFirebirdScript(Compilation &c, const std::string &source,
                                    std::vector<Diagnostic> &errors,
                                    std::vector<std::size_t> *separators,
                                    std::vector<FirebirdClientToken> *clientTokens) {
  std::string result = source;
  std::string_view delimiter = ";";
  bool boundary = true;
  std::size_t token = 0, nextPoll = 0;
  const auto mask = [&](std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i)
      if (result[i] != '\n' && result[i] != '\r') result[i] = ' ';
  };
  const auto keyword = [&](std::size_t i, std::string_view word) {
    return c.tokens[i].kind == TokenKind::Word && asciiUpper(c.tokens[i].value) == word;
  };
  for (std::size_t i = 0; i < source.size();) {
    if (i >= nextPoll) {
      try {
        checkStop(c);
      } catch (const CompilationAborted &) {
        errors = c.diagnostics;
        return {};
      }
      nextPoll = i + 1024;
    }
    while (c.tokens[token].range.end <= i) ++token;
    const auto &current = c.tokens[token];
    if (current.range.begin == i) {
      if (current.kind == TokenKind::Comment || current.kind == TokenKind::Identifier ||
          current.kind == TokenKind::String) {
        if (current.kind != TokenKind::Comment) boundary = false;
        i = current.range.end;
        continue;
      }
      if (boundary && keyword(token, "SET") && keyword(token + 1, "TERM")) {
        const auto directive = ::quesail::sql::detail::readFirebirdTerminator(source, c.tokens[token + 1].range.end, delimiter);
        if (directive.error != ::quesail::sql::detail::FirebirdTerminatorError::None) {
          issue(errors, {i, directive.end ? directive.end : c.tokens[token + 1].range.end},
                directive.end ? "invalid Firebird SET TERM delimiter" : "Firebird SET TERM requires the current delimiter");
          return {};
        }
        mask(i, directive.end);
        if (clientTokens) clientTokens->push_back({{i, directive.end}, true});
        i = directive.end;
        delimiter = directive.next;
        continue;
      }
    }
    if (source.compare(i, delimiter.size(), delimiter) == 0) {
      if (delimiter != ";") {
        mask(i, i + delimiter.size());
        result[i] = ';';
        if (separators) separators->push_back(i);
        if (clientTokens) clientTokens->push_back({{i, i + delimiter.size()}, false});
      }
      i += delimiter.size();
      boundary = true;
    } else {
      if (!std::isspace(static_cast<unsigned char>(source[i]))) boundary = false;
      ++i;
    }
  }
  return result;
}
} // namespace conversion_detail

std::size_t statementEndIndex(DialectProfile profile, const std::vector<Token> &tokens, std::size_t start,
                              bool postgresPackages) {
  const auto dialect = profile.dialect;
  const auto word = [&](std::size_t index, std::string_view value) {
    return index < tokens.size() && tokens[index].kind == TokenKind::Word &&
           asciiUpper(tokens[index].value) == value;
  };
  bool trigger = dialectConversionTraits(dialect).supportsSqliteMaintenance && word(start, "CREATE") &&
      (word(start+1, "TRIGGER") || ((word(start+1, "TEMP") || word(start+1, "TEMPORARY")) && word(start+2, "TRIGGER")));
  bool package=false;
  const bool oracleCompatPackage =
      dialectConversionTraits(dialect).supportsOracleCompatPackageDdl ||
      profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::HighGo ||
      profile.extension == SqlExtension::OpenGauss ||
      profile.extension == SqlExtension::MariaDbOracle ||
      (isDialectFamily(dialect, DialectFamily::Postgres) && postgresPackages);
  if (oracleCompatPackage && word(start, "CREATE")) {
    auto next=start+1;
    if(word(next,"OR") && word(next+1,"REPLACE"))next+=2;
    if (profile.extension != SqlExtension::EdbAdvancedServer &&
        (word(next,"EDITIONABLE") || word(next,"NONEDITIONABLE"))) ++next;
    if (profile.extension == SqlExtension::MariaDbOracle && word(next, "DEFINER")) {
      while (next < start + 10 && next < tokens.size() && !word(next, "PACKAGE") &&
             !statementSeparator(tokens[next])) ++next;
    }
    package=word(next,"PACKAGE") && !word(next+1,"BODY");
    if (!package && isDialectFamily(dialect, DialectFamily::Oracle) && word(next, "TRIGGER")) {
      for (auto i = next + 1; i < tokens.size() && tokens[i].kind != TokenKind::End &&
           !statementSeparator(tokens[i]); ++i) {
        if (word(i, "BEGIN") || word(i, "DECLARE")) {
          trigger = true;
          break;
        }
      }
    }
  }
  if(mysqlFamily(dialect) && word(start,"CREATE")) {
    auto header=start+1;
    if(word(header,"DEFINER")) {
      while(header<start+10 && header<tokens.size() && !word(header,"TRIGGER") &&
            !statementSeparator(tokens[header]))++header;
    }
    if(word(header,"TRIGGER")) {
      for(auto i=header+1;i<tokens.size() && tokens[i].kind!=TokenKind::End &&
          !statementSeparator(tokens[i]);++i) {
        if(!word(i,"FOR") || !word(i+1,"EACH") || !word(i+2,"ROW"))continue;
        auto step=i+3;
        if(word(step,"FOLLOWS") || word(step,"PRECEDES"))step+=2;
        trigger=word(step,"BEGIN");
        break;
      }
    }
  }
  for (auto i = start; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::End) return i;
    if(!statementSeparator(tokens[i]))continue;
    if(package) {
      auto end=i-1;
      if(!word(end,"END") && end>start &&
         (tokens[end].kind==TokenKind::Identifier || tokens[end].kind==TokenKind::Word))--end;
      if(end>start && word(end,"END") &&
         (statementSeparator(tokens[end-1]) || word(end-1,"AS") || word(end-1,"IS")))return i;
      continue;
    }
    // A supported trigger body ends with a step's semicolon followed by END.
    // END in a CASE expression is not preceded by a statement separator.
    if (!trigger || (i >= start+2 && word(i-1,"END") &&
        statementSeparator(tokens[i-2]))) return i;
  }
  return tokens.size();
}

std::optional<std::size_t> oraclePlSqlBlockEnd(std::string_view source, bool packageSpec) {
  LanguageOptions options;
  if (source.size() > options.limits.sourceBytes) return {};
  if (packageSpec) {
    // A package specification is DDL, not a routine body. Only split after
    // a complete, syntactically valid declaration, never at a member's ';'.
    const auto spec = compile(referenceEngineDialect(CoreReferenceEngine::Oracle), std::string(source), options);
    if (!spec->syntaxValid || spec->statements.size() != 1) return {};
    return source.size();
  }
  const auto parsed = parseRoutineForCompletion(referenceEngineDialect(CoreReferenceEngine::Oracle), std::string(source), options);
  const auto end = parsed.ast.origin.end;
  if (!parsed.diagnostics.empty() || (!parsed.ast.anonymousBlock && parsed.ast.name.empty()) ||
      !end || end > source.size() || source[end - 1] != ';') return {};
  return end;
}

std::optional<std::size_t> highGoPackageDefinitionEnd(std::string_view source) {
  LanguageOptions options;
  options.extension = SqlExtension::HighGo;
  if (source.size() > options.limits.sourceBytes) return {};
  Compilation lexer(referenceEngineDialect(CoreReferenceEngine::Postgres), std::string(source), options, "<package>");
  lex(lexer, false, true);
  if (!lexer.diagnostics.empty()) return {};
  std::vector<Token> tokens;
  for (const auto &token : lexer.tokens)
    if (token.kind != TokenKind::Comment) tokens.push_back(token);
  const auto word = [&](std::size_t i, std::string_view value) {
    return i < tokens.size() && tokens[i].kind == TokenKind::Word && asciiUpper(tokens[i].value) == value;
  };
  if (!word(0, "CREATE")) return {};
  std::size_t object = word(1, "OR") && word(2, "REPLACE") ? 3 : 1;
  if (word(object, "EDITIONABLE") || word(object, "NONEDITIONABLE")) ++object;
  if (!word(object, "PACKAGE")) return {};
  if (isRoutineStart(referenceEngineDialect(CoreReferenceEngine::Postgres), tokens, 0, options)) {
    const auto parsed = parseRoutineForCompletion(referenceEngineDialect(CoreReferenceEngine::Postgres), std::string(source), options,
                                                  nullptr, false, nullptr, nullptr);
    if (parsed.ast.oraclePackageBody && parsed.ast.origin.end) return parsed.ast.origin.end;
    return {};
  }
  const auto index = statementEndIndex(referenceEngineProfile(CoreReferenceEngine::Postgres, options.extension), tokens, 0, options.postgresPackages);
  if (index < tokens.size() && statementSeparator(tokens[index])) return tokens[index].range.end;
  return {};
}

// Keep a leading USE outside a following procedural batch. The ordinary
// statement parser validates the name. This analysis boundary must not
// reset variables, split client execution or introduce a GO.
std::size_t sqlServerUsePrefixEnd(const std::vector<Token> &tokens, std::size_t start,
                                  const LanguageOptions &options) {
  if (options.extension != SqlExtension::None || start + 2 >= tokens.size() ||
      tokens[start].kind != TokenKind::Word || asciiUpper(tokens[start].value) != "USE")
    return 0;
  const auto &name = tokens[start + 1];
  if (name.kind != TokenKind::Word && name.kind != TokenKind::Identifier) return 0;
  const auto &next = tokens[start + 2];
  if (statementSeparator(next)) return next.range.end;
  if (next.kind == TokenKind::Word &&
      (sqlServerImplicitStatementStart(next) ||
       ::quesail::sql::detail::sqlServerControlKeyword(asciiUpper(next.value), {}, {})))
    return next.range.begin;
  return 0;
}

bool sqlServerControlSyntax(const std::vector<Token> &tokens, std::size_t start, std::size_t end,
                            const LanguageOptions &options) {
  const auto word = [&](std::size_t i) -> std::string {
    return i < tokens.size() && tokens[i].range.begin < end && tokens[i].kind == TokenKind::Word
        ? asciiUpper(tokens[i].value) : std::string{};
  };
  for (auto i = start; i < tokens.size() && tokens[i].range.begin < end; ++i) {
    if ((i & 255u) == 0 && options.shouldStop && options.shouldStop()) throw CompilationAborted{};
    const auto keyword = word(i);
    if ((keyword == "CREATE" || keyword == "ALTER") &&
        isRoutineStart(referenceEngineProfile(CoreReferenceEngine::SqlServer, options.extension), tokens, i)) return false;
    if (::quesail::sql::detail::sqlServerControlKeyword(keyword, keyword == "IF" && i > start ? word(i - 1) : "",
        keyword == "IF" || keyword == "BEGIN" ? word(i + 1) : "")) return true;
  }
  return false;
}

std::string normalizeConversionScript(Dialect dialect,
                                      const std::string &source,
                                      LanguageOptions options,
                                      std::vector<Diagnostic> &errors,
                                      std::vector<std::size_t> *clientSeparators,
                                      std::vector<FirebirdClientToken> *firebirdTokens,
                                      std::optional<std::size_t> *unfinishedIdentifier) {
  if (unfinishedIdentifier) unfinishedIdentifier->reset();
  if (source.size() > options.limits.sourceBytes) {
    issue(errors, {}, "source byte limit exceeded");
    return {};
  }
  Compilation c(dialect, source, options, "<script>");
  try {
    // Report the lexical boundary to the editor without relaxing the
    // normalizer's failure contract for any consumer.
    const auto open = lex(c, true, true);
    if (unfinishedIdentifier) *unfinishedIdentifier = open;
  } catch (const CompilationAborted &) {
    errors = c.diagnostics;
    return {};
  }
  if (!c.diagnostics.empty()) {
    errors = c.diagnostics;
    return {};
  }
  // ClickHouse shares the MySQL compiler family but not mysql client commands.
  if (options.extension == SqlExtension::ClickHouse) return source;
  if (isDialectFamily(dialect, DialectFamily::Firebird))
    return normalizeFirebirdScript(c, source, errors, clientSeparators, firebirdTokens);
  std::vector<SourceRange> opaque;
  for (const auto &t : c.tokens)
    if (protectsClientDelimiter(dialect, t))
      opaque.push_back(t.range);
  auto protectedAt = [&](std::size_t i) {
    auto it = std::upper_bound(
        opaque.begin(), opaque.end(), i,
        [](auto at, const auto &range) { return at < range.begin; });
    return it != opaque.begin() && i < (--it)->end;
  };
  std::string result = source, delimiter = ";";
  for (auto line = ::quesail::sql::detail::sqlTextStart(source); line < source.size();) {
    auto end = isDialectFamily(dialect, DialectFamily::SqlServer) || isDialectFamily(dialect, DialectFamily::Oracle) || isDialectFamily(dialect, DialectFamily::MySql)
                   ? ::quesail::sql::detail::clientLineEnd(source, line) : source.find('\n', line);
    if (end == std::string::npos)
      end = source.size();
    auto begin = line;
    while (begin < end && (source[begin] == ' ' || source[begin] == '\t' ||
                           source[begin] == '\r'))
      ++begin;
    auto last = end;
    while (last > begin &&
           (source[last - 1] == ' ' || source[last - 1] == '\t' ||
            source[last - 1] == '\r'))
      --last;
    const auto text = source.substr(begin, last - begin), up = asciiUpper(text);
    bool directive = false;
    if (!protectedAt(begin) && mysqlFamily(dialect) && up.size() > 9 &&
        up.compare(0, 9, "DELIMITER") == 0 &&
        (up[9] == ' ' || up[9] == '\t' || ::quesail::sql::detail::compactMySqlReset(text, delimiter))) {
      delimiter = text.substr(9);
      auto start = delimiter.find_first_not_of(" \t");
      delimiter = start == std::string::npos ? "" : delimiter.substr(start);
      if (!::quesail::sql::detail::supportedMySqlDelimiter(delimiter)) {
        issue(errors, {begin, last}, "unsupported client delimiter");
        return {};
      }
      directive = true;
    }
    using ::quesail::sql::detail::GoLine;
    const auto batchLine = isDialectFamily(dialect, DialectFamily::SqlServer) && !protectedAt(begin)
        ? ::quesail::sql::detail::classifyGoLine(text) : GoLine::Other;
    const bool go = batchLine == GoLine::Separator;
    if (go) directive = true;
    if (batchLine == GoLine::Unsupported) {
      issue(errors, {begin, last},
            "unsupported GO arguments; split the batch "
            "explicitly");
      return {};
    }
    const bool slash = dialectConversionTraits(dialect).supportsSlashBlockTerminator && !text.empty() && text.front() == '/' &&
        !protectedAt(begin) && [&] {
          auto token = std::lower_bound(c.tokens.begin(), c.tokens.end(), begin,
              [](const Token &t, auto at) { return t.range.begin < at; });
          while (token != c.tokens.begin() && (token - 1)->kind == TokenKind::Comment) --token;
          return ::quesail::sql::detail::oracleSlashLine(text,
              token != c.tokens.begin() && statementSeparator(*(token - 1)));
        }();
    if (slash) directive = true;
    if (directive) {
      if (clientSeparators && go)
        clientSeparators->push_back(begin);
      for (auto i = begin; i < end; ++i)
        result[i] = ' ';
      if (go || slash)
        result[begin] = ';';
    } else if (mysqlFamily(dialect) && delimiter == ";") {
      for (auto pos = begin; pos < end; ++pos) {
        if (source[pos] != '\\') continue;
        const auto width = ::quesail::sql::detail::mySqlGoWidth(source, pos);
        if (!width || protectedAt(pos)) continue;
        if (clientSeparators) clientSeparators->push_back(pos);
        result[pos] = ';';
        std::fill_n(result.begin() + pos + 1, width - 1, ' ');
        break;
      }
    } else if (mysqlFamily(dialect) && delimiter != ";") {
      for (auto i = begin; i < end;) {
        if (!protectedAt(i) &&
            source.compare(i, delimiter.size(), delimiter) == 0) {
          if (clientSeparators)
            clientSeparators->push_back(i);
          result[i] = ';';
          for (std::size_t j = 1; j < delimiter.size(); ++j)
            result[i + j] = ' ';
          i += delimiter.size();
        } else
          ++i;
      }
    }
    line = end < source.size() ? end + 1 : end;
  }
  return result;
}
ScriptCheckResult checkSqlScript(Dialect dialect, std::string source,
                                 LanguageOptions options,
                                 const CatalogSnapshot *catalog,
                                 NameResolutionContext names, const ScriptModelVisitor &visitModel) {
  ScriptCheckResult result;
  std::vector<std::size_t> separators;
  auto normalized =
      normalizeConversionScript(dialect, source, options, result.diagnostics, &separators);
  if (!result.diagnostics.empty()) {
    result.complete = false;
    return result;
  }
  Compilation lexed(dialect, normalized, options, "<script>");
  try {
    lex(lexed, true);
  } catch (const CompilationAborted &) {
    result.diagnostics = lexed.diagnostics;
    result.complete = false;
    return result;
  }
  if (!lexed.diagnostics.empty()) {
    result.diagnostics = lexed.diagnostics;
    result.complete = false;
    return result;
  }
  std::vector<Token> tokens;
  for (const auto &t : lexed.tokens)
    if (t.kind != TokenKind::Comment)
      tokens.push_back(t);
  if (dialectConversionTraits(dialect).usesYdbAnsiLexerToggle) options.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
  names.configureSqlServerQueryNames(dialect, options);
  setFabricWarehouseNamePolicy(names, options, catalog);
  if (options.extension == SqlExtension::EdbAdvancedServer && !names.edbCompatibility)
    names.edbCompatibility.emplace();
  ScriptContext context(dialect, catalog, names);
  const auto *activeCatalog = &context;
  auto batch = separators.begin();
  std::size_t scannedBatch = 0;
  for (std::size_t i = 0;
       i < tokens.size() && tokens[i].kind != TokenKind::End;) {
    if (statementSeparator(tokens[i])) {
      ++i;
      continue;
    }
    if (options.shouldStop && options.shouldStop()) {
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped, tokens[i].range, "script check stopped"});
      result.complete = false;
      break;
    }
    if (++result.statements > options.limits.statements) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    tokens[i].range,
                                    "script statement limit exceeded"});
      result.complete = false;
      break;
    }
    const auto begin = tokens[i].range.begin;
    if (isDialectFamily(dialect, DialectFamily::SqlServer))
      while (batch != separators.end() && *batch < begin) {
        context.sqlServerBatchBoundary();
        ++batch;
      }
    std::size_t end = begin;
    std::vector<Diagnostic> errors;
    const auto recordMacro = [&](const std::optional<OracleSqlMacro> &macro) {
      if (macro) result.oracleSqlMacroAttributes.push_back({macro->origin.begin + begin, macro->origin.end + begin});
    };
    const auto recordReturningModifiers = [&](const ModelProgram &model) {
      for (const auto &query : model.queries)
        for (const auto &expression : query.expressions)
          if (expression.kind == ExprKind::OracleReturningColumn)
            result.oracleReturningModifiers.push_back({begin + expression.origin.begin,
                                                        begin + expression.origin.begin + expression.value.size()});
    };
    const bool routineStart = isRoutineStart(dialect, tokens, i, options);
    bool highGoPackage = false;
    bool controlBatch = false;
    const auto useEnd = isDialectFamily(dialect, DialectFamily::SqlServer) && begin >= scannedBatch
        ? sqlServerUsePrefixEnd(tokens, i, options) : 0;
    if (!useEnd && isDialectFamily(dialect, DialectFamily::SqlServer) && begin >= scannedBatch) {
      scannedBatch = batch == separators.end() ? normalized.size() : *batch;
      if (!routineStart) {
        try {
          controlBatch = sqlServerControlSyntax(tokens, i, scannedBatch, options);
        } catch (const CompilationAborted &) {
          result.diagnostics.push_back({DiagnosticCode::Stopped, tokens[i].range, "script check stopped"});
          result.complete = false;
          break;
        }
      }
    }
    if (routineStart || controlBatch) {
      if (controlBatch) ++result.sqlServerControlBatches;
      else ++result.routines;
      auto routine = compileRoutinePrefix(dialect, normalized.substr(begin,
          isDialectFamily(dialect, DialectFamily::SqlServer) ? scannedBatch - begin : std::string::npos),
                                          options, activeCatalog, context.namesAtStatement(names), controlBatch);
      for (const auto range : routine.sqlServerIdentifiers)
        result.sqlServerRoutineIdentifiers.push_back({begin + range.begin, begin + range.end});
      if (const auto &gauss = routine.ast.gaussProcedure; gauss && routine.ast.origin.end) {
        result.gaussProcedureBoundaries.push_back({begin + gauss->introducer.begin, begin + gauss->introducer.end});
        if (gauss->separator)
          result.gaussProcedureBoundaries.push_back({begin + gauss->separator->begin, begin + gauss->separator->end});
      }
      recordMacro(routine.ast.oracleSqlMacro);
      if (const auto &package = routine.ast.oraclePackageBody)
        for (const auto &declaration : package->declarations)
          if (const auto *member = std::get_if<OraclePackageMember>(&declaration))
            recordMacro(member->oracleSqlMacro);
      if (isDialectFamily(dialect, DialectFamily::Oracle)) {
        for (const auto &node : routine.ast.nodes)
          if (node.oracleForall && !node.children.empty()) {
            const auto &body = routine.ast.nodes.at(node.children.front());
            result.oracleForallHeaders.push_back({node.origin.begin + begin, body.origin.begin + begin});
          }
        if (options.extension == SqlExtension::None)
          for (const auto &node : routine.model.nodes) recordReturningModifiers(node.code);
      }
      errors = routine.diagnostics;
      highGoPackage = (options.extension == SqlExtension::HighGo ||
                       options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                      routine.ast.oraclePackageBody.has_value();
      shift(routine.runtimeDiagnostics, begin);
      for (auto &warning : routine.runtimeDiagnostics)
        if (result.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
          result.runtimeDiagnostics.push_back(std::move(warning));
      if (routine.ok() && !controlBatch)
        if (auto error = context.observe(routine))
          errors.push_back(*error);
      end = controlBatch ? scannedBatch
                         : (isDialectFamily(dialect, DialectFamily::SqlServer)
                                ? std::min(scannedBatch, begin + routine.ast.origin.end)
                                : begin + routine.ast.scriptEnd());
      if (!routine.ok() && end <= begin) {
        shift(errors, begin);
        result.diagnostics.insert(result.diagnostics.end(), errors.begin(),
                                  errors.end());
        result.complete = false;
        break;
      }
    } else {
      end = useEnd ? useEnd : scriptStatementEnd({dialect, options.extension}, tokens, i, normalized.size(),
                               batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch},
                               options.postgresPackages);
      auto c = compile(dialect, normalized.substr(begin, end - begin), options,
                       activeCatalog, context.namesAtStatement(names));
      if (isDialectFamily(dialect, DialectFamily::Oracle) && options.extension == SqlExtension::None) recordReturningModifiers(c->model);
      for (const auto &statement : c->statements)
        if (const auto &package = statement.package) {
          highGoPackage |= (options.extension == SqlExtension::HighGo ||
                            options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                           !package->drop;
          for (const auto &member : package->declarations)
            recordMacro(member.oracleSqlMacro);
        }
      errors = c->diagnostics;
      if (isDialectFamily(dialect, DialectFamily::SqlServer) && c->statements.size() > 1) {
        result.statements += c->statements.size() - 1;
        if (result.statements > options.limits.statements) {
          errors.push_back({DiagnosticCode::ResourceLimit, {}, "script statement limit exceeded"});
          result.complete = false;
        }
      }
      if (c->ok()) {
        std::vector<Diagnostic> warnings;
        checkStatementSqlLiterals(*c, warnings, activeCatalog);
        shift(warnings, begin);
        for (auto &warning : warnings)
          if (result.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
            result.runtimeDiagnostics.push_back(std::move(warning));
        for (auto root : c->model.roots)
          if (auto error = context.observe(c->model, root))
            errors.push_back(*error);
        if (visitModel && errors.empty()) visitModel(c->model, begin);
      } else {
        if (c->syntaxValid) {
          for (auto root : c->model.roots) {
            if (!root || root > c->model.queries.size()) continue;
            const auto &q = c->model.queries[root - 1];
            if (q.kind == StatementKind::Create && q.ddl &&
                (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View ||
                 q.ddl->object == ObjectKind::MaterializedView))
              (void)context.observe(c->model, root);
          }
        } else {
          auto k = i;
          const auto kw = [&](std::size_t idx, std::string_view w) {
            return idx < tokens.size() && tokens[idx].range.begin < end &&
                   tokens[idx].kind == TokenKind::Word && asciiUpper(tokens[idx].value) == w;
          };
          if (kw(k, "CREATE")) {
            ++k;
            if (kw(k, "OR") && kw(k + 1, "REPLACE")) k += 2;
            if (kw(k, "TEMPORARY") || kw(k, "TEMP")) ++k;
            if (kw(k, "MATERIALIZED")) ++k;
            if (kw(k, "TABLE") || kw(k, "VIEW")) {
              ++k;
              if (kw(k, "IF") && kw(k + 1, "NOT") && kw(k + 2, "EXISTS")) k += 3;
              std::vector<std::string> relName;
              while (k < tokens.size() && tokens[k].range.begin < end && relName.size() < 3 &&
                     (tokens[k].kind == TokenKind::Word || tokens[k].kind == TokenKind::Identifier)) {
                relName.push_back(tokens[k].value);
                ++k;
                if (k < tokens.size() && tokens[k].range.begin < end &&
                    tokens[k].kind == TokenKind::Symbol && tokens[k].value == ".")
                  ++k;
                else
                  break;
              }
              if (!relName.empty())
                context.markUnparsedRelation(context.namesAtStatement(names), relName);
            }
          }
        }
        const auto word = asciiUpper(tokens[i].value);
        if (dialectConversionTraits(dialect).endsPinotRequestBatch) context.endPinotRequest();
        else if ((isDialectFamily(dialect, DialectFamily::SqlServer) && word == "DECLARE") ||
            word == "SET" || word == "USE" || word == "DO" || word == "BEGIN" ||
            word == "START" || word == "COMMIT" || word == "ROLLBACK" ||
            word == "SAVEPOINT" || word == "RELEASE" || word == "DISCARD")
          context.invalidate();
      }
    }
    shift(errors, begin);
    result.diagnostics.insert(result.diagnostics.end(), errors.begin(),
                              errors.end());
    result.metadataUsed |= catalog && catalog->current();
    while (i < tokens.size() && tokens[i].range.begin < end)
      ++i;
    if (highGoPackage && i < tokens.size() && tokens[i].kind == TokenKind::Symbol && tokens[i].value == "/") {
      const auto slash = tokens[i].range.begin;
      const auto line = normalized.find_last_of("\r\n", slash - 1);
      const auto lineStart = line == std::string::npos ? 0 : line + 1;
      const auto tail = ::quesail::sql::detail::clientLineEnd(normalized, slash);
      if (normalized.find_first_not_of(" \t", lineStart) == slash &&
          ::quesail::sql::detail::oracleSlashLine(std::string_view(normalized).substr(slash, tail - slash), true))
        ++i;
    }
    if (end <= begin) {
      result.complete = false;
      break;
    }
    if (!result.complete) break;
    if (result.diagnostics.size() >= options.limits.diagnostics) {
      result.diagnostics.resize(
          std::max<std::size_t>(1, options.limits.diagnostics));
      result.complete = false;
      break;
    }
  }
  return result;
}

} // namespace quesail::sql::compiler
