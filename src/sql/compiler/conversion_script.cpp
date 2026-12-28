#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "procedural_portable_converter.hpp"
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
  if (dialectScriptTraits(profile).usesGoBatchSeparator && nextBatch && tokens[next].range.begin == *nextBatch)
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
  const bool cqlBatch = dialectScriptTraits(dialect).isCassandra && word(start, "BEGIN") &&
      (word(start + 1, "BATCH") ||
       ((word(start + 1, "UNLOGGED") || word(start + 1, "COUNTER")) && word(start + 2, "BATCH")));
  const bool oracleCompatPackage =
      dialectConversionTraits(dialect).supportsOracleCompatPackageDdl ||
      profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::HighGo ||
      profile.extension == SqlExtension::OpenGauss ||
      profile.extension == SqlExtension::MariaDbOracle ||
      (dialectScriptTraits(dialect).supportsPostgresPackageScript && postgresPackages);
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
    if (!package && dialectScriptTraits(dialect).supportsOracleTriggerScript && word(next, "TRIGGER")) {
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
    if (cqlBatch) {
      if (i >= start + 2 && word(i - 2, "APPLY") && word(i - 1, "BATCH")) return i;
      continue;
    }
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
    if (!spec->syntaxValid || spec->model.roots.size() != 1) return {};
    return source.size();
  }
  const auto parsed = parseRoutineForCompletion(referenceEngineDialect(CoreReferenceEngine::Oracle), std::string(source), options);
  const auto hints = inspectRoutineScriptScanHints(parsed);
  const auto end = hints.originEnd;
  if (!parsed.diagnostics.empty() || (!hints.isAnonymousBlock && !hints.hasName) ||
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
    const auto hints = inspectRoutineScriptScanHints(parsed);
    if (hints.hasOraclePackageBody && hints.originEnd) return hints.originEnd;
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
  if (dialectScriptTraits(dialect).usesFirebirdSetTerm)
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
    auto end = dialectScriptTraits(dialect).usesClientLineEnd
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
    const auto batchLine = dialectScriptTraits(dialect).usesGoBatchSeparator && !protectedAt(begin)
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
    if (dialectScriptTraits(dialect).usesGoBatchSeparator)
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
    const auto useEnd = dialectScriptTraits(dialect).usesGoBatchSeparator && begin >= scannedBatch
        ? sqlServerUsePrefixEnd(tokens, i, options) : 0;
    if (!useEnd && dialectScriptTraits(dialect).usesGoBatchSeparator && begin >= scannedBatch) {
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
          dialectScriptTraits(dialect).usesGoBatchSeparator ? scannedBatch - begin : std::string::npos),
                                          options, activeCatalog, context.namesAtStatement(names), controlBatch);
      for (const auto range : routine.sqlServerIdentifiers)
        result.sqlServerRoutineIdentifiers.push_back({begin + range.begin, begin + range.end});
      const auto scanHints = inspectRoutineScriptScanHints(routine);
      for (const auto range : scanHints.gaussProcedureBoundaries)
        result.gaussProcedureBoundaries.push_back({begin + range.begin, begin + range.end});
      for (const auto range : scanHints.oracleSqlMacroAttributes)
        result.oracleSqlMacroAttributes.push_back({begin + range.begin, begin + range.end});
      if (dialectScriptTraits(dialect).usesOracleSlashSeparator) {
        for (const auto range : scanHints.oracleForallHeaders)
          result.oracleForallHeaders.push_back({range.begin + begin, range.end + begin});
        if (options.extension == SqlExtension::None)
          for (const auto &node : routine.model.nodes) recordReturningModifiers(node.code);
      }
      errors = routine.diagnostics;
      highGoPackage = (options.extension == SqlExtension::HighGo ||
                       options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                      scanHints.hasOraclePackageBody;
      shift(routine.runtimeDiagnostics, begin);
      for (auto &warning : routine.runtimeDiagnostics)
        if (result.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
          result.runtimeDiagnostics.push_back(std::move(warning));
      if (routine.ok() && !controlBatch)
        if (auto error = context.observe(routine))
          errors.push_back(*error);
      end = controlBatch ? scannedBatch
                         : (dialectScriptTraits(dialect).usesGoBatchSeparator
                                ? std::min(scannedBatch, begin + scanHints.originEnd)
                                : begin + scanHints.scriptEnd);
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
      if (dialectScriptTraits(DialectProfile{dialect, options.extension}).recordsOracleReturningModifiers) recordReturningModifiers(c->model);
      for (const auto rootId : c->model.roots)
        if (rootId && rootId <= c->model.queries.size())
          if (const auto &package = c->model.queries[rootId - 1].package) {
            highGoPackage |= (options.extension == SqlExtension::HighGo ||
                              options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                             !package->drop;
            for (const auto &member : package->declarations)
              recordMacro(member.oracleSqlMacro);
          }
      errors = c->diagnostics;
      const std::size_t emittedCount = c->model.roots.size();
      if (dialectScriptTraits(dialect).usesGoBatchSeparator && emittedCount > 1) {
        result.statements += emittedCount - 1;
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
        else if ((dialectScriptTraits(dialect).usesGoBatchSeparator && word == "DECLARE") ||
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


namespace {
// Conversion can describe objects which have not been deployed. A supplied
// source catalog enriches known shapes/types, but absence is not an error.
// ScriptContext still checks declarations made explicitly in this script.
class ConversionCatalog final : public CatalogSnapshot {
  const CatalogSnapshot *base;
public:
  explicit ConversionCatalog(const CatalogSnapshot *snapshot) : base(snapshot) {}
  bool current() const override { return base && base->current(); }
  bool relationNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->relationNameEquals(a,b) : a==b;
  }
  bool columnNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->columnNameEquals(a,b) : a==b;
  }
  std::optional<TableDefinition> findTable(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findTable(names,name) : std::optional<TableDefinition>{};
  }
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findOracleSynonym(names, name) : std::optional<CatalogObjectDefinition>{};
  }
  bool tableLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &) const override { return false; }
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &names,
      const std::vector<std::string> &name, bool procedure) const override {
    return current() ? base->findRoutines(names,name,procedure) : std::vector<RoutineDefinition>{};
  }
  bool routineLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &,bool) const override { return false; }
};

} // namespace

ConversionResult convertSql(Dialect source, Dialect target, std::string text,
                            ConversionOptions options) {
  ConversionResult result;
  std::vector<FidelityEntry> fidelityEntries;
  result.source = source;
  result.target = target;
  const bool bestEffort = options.mode == ConversionMode::BestEffortAnnotated;
    const auto makeFallbackComment = [&](std::string_view rawText, const std::vector<Diagnostic> &diags) {
      std::string sanitized(rawText);
      while (!sanitized.empty() && (sanitized.back() == ' ' || sanitized.back() == '\t' || sanitized.back() == '\r' || sanitized.back() == '\n' || sanitized.back() == ';')) sanitized.pop_back();
      for (std::size_t pos = 0; (pos = sanitized.find("*/", pos)) != std::string::npos;) { sanitized.replace(pos, 2, "* /"); pos += 3; }
      std::string header = "-- [Quesail Migration: Manual review required]";
      if (!diags.empty() && !diags.front().message.empty()) { header += " "; header += diags.front().message; }
      return header + "\n/* ORIGINAL SQL (" + dialectName(source) + " -> " + dialectName(target) + "):\n" + sanitized + "\n*/";
    };
  const auto finishResult = [&]() -> ConversionResult { detail::finalizeConversionFidelity(result, std::move(fidelityEntries)); return result; };
  const auto finishBestEffortTopLevelError = [&]() -> ConversionResult {
    result.sql = makeFallbackComment(text, result.diagnostics);
    result.manualStatements = 1;
    result.statementOutcomes.push_back({1, {0, text.size()}, ConversionDisposition::ManualRequired,
                                      result.sql, result.diagnostics});
    result.targetValidated = false;
    detail::finalizeConversionFidelity(result, std::move(fidelityEntries));
    return result;
  };
  auto targetLanguage = conversionTargetLanguage(options);
  if (auto mapped = detail::tryConvertDorisCrossDialect(source, target, text, options, targetLanguage)) return *mapped;
  const DialectProfile targetProfile{target, targetLanguage.extension};
  const bool damengSource = options.language.extension == SqlExtension::Dameng;
  const bool damengTarget = targetProfile.extension == SqlExtension::Dameng;
  const bool damengReadOnlyQuery = damengTarget && !damengSource && options.allowDamengReadOnlyQuery;
  const bool portableConversion = options.mode == ConversionMode::Portable;
  if (damengTarget && !damengSource && !damengReadOnlyQuery && !portableConversion) {
    issue(result.diagnostics, {}, "target Dameng conversion requires verified source type and session mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  const bool openGaussSource = options.language.extension == SqlExtension::OpenGauss;
  const bool openGaussTarget = targetProfile.extension == SqlExtension::OpenGauss;
  if ((openGaussSource || openGaussTarget) &&
      (openGaussSource != openGaussTarget || options.language.openGaussMode != targetLanguage.openGaussMode)) {
    issue(result.diagnostics, {}, "openGauss conversion across database products or compatibility modes requires explicit semantic mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (!usesCoreSqlGrammar(targetProfile.extension) &&
      !openGaussTarget && !damengTarget &&
      !(targetProfile.extension == SqlExtension::PrestoSql && dialectConversionTraits(source).supportsTrinoCrossEngineCheck) &&
      !(targetProfile.extension == SqlExtension::CockroachDb && options.language.extension == targetProfile.extension) &&
      !(hasFeatureGrammar(targetProfile, SqlFeature::YugabyteExplain) &&
        options.language.extension == targetProfile.extension) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::OceanBaseTableGroup) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::DuckDbMacros)) {
    issue(result.diagnostics, {}, "the conversion target has no SQL emitter for this dialect extension");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (options.targetLanguage && options.language.shouldStop) {
    const auto stopSource = options.language.shouldStop;
    const auto stopTarget = targetLanguage.shouldStop;
    targetLanguage.shouldStop = [stopSource, stopTarget] {
      return stopSource() || (stopTarget && stopTarget());
    };
  }
  try {
    std::vector<std::size_t> separators;
    auto normalized = normalizeConversionScript(source, text, options.language,
                                                result.diagnostics, &separators);
    if (!result.diagnostics.empty())
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    Compilation tokens(source, normalized, options.language, "<conversion>");
    lex(tokens, true, true);
    if (!tokens.diagnostics.empty()) {
      result.diagnostics = tokens.diagnostics;
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    }
    std::vector<Token> stream;
    for (const auto &t : tokens.tokens) {
      if (t.kind != TokenKind::Comment)
        stream.push_back(t);
      else if (polarDbHintAt(tokens, t.range.begin)) {
        // Statement splitting would discard a leading hint before lowering.
        issue(result.diagnostics, t.range, "conversion cannot preserve PolarDB optimizer hints");
        return bestEffort ? finishBestEffortTopLevelError() : finishResult();
      }
    }
    ConversionCatalog catalog(options.catalog);
    ScriptContext context(source, &catalog, options.names);
    ScriptLexicalHazards lexicalHazards;
    std::size_t cursor = 0, count = 0, prevEmitEnd = 0;
    BoundedOutputBuffer reportBuffer(options.maxModelBytes, options.language.shouldStop);
    std::ostream report(&reportBuffer);
    report.exceptions(std::ios::badbit | std::ios::failbit);
    const auto reportModel = [&](const auto &write) {
      if (!options.maxModelBytes || result.modelReportTruncated) return;
      try {
        write();
      } catch (const std::length_error &) {
        result.modelReportTruncated = true;
        reportBuffer.value.clear();
      }
    };
    reportModel([&] {
      report << "{\"source\":\"" << dialectName(source) << "\",\"target\":\""
             << dialectName(target) << "\",\"statements\":[";
    });
    bool comma = false;
    const auto reportStatement = [&](std::size_t begin, std::size_t end, const auto &dump) {
      reportModel([&] {
        if (comma) report << ',';
        report << "{\"sourceRange\":{\"begin\":" << begin << ",\"end\":" << end
               << "},\"model\":" << dump(reportBuffer.remaining()) << "}";
        comma = true;
      });
    };
    std::string generated;
    bool sqlServerBatchClosed=false,insertedSqlServerBatch=false;
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    const std::size_t diagLimit = std::max<std::size_t>(1, options.language.limits.diagnostics);
    const auto recordOutcome = [&](std::size_t stmtNo, SourceRange origin, ConversionDisposition disp,
                                   std::string stmtSql, std::vector<Diagnostic> stmtDiags,
                                   bool sourceBatch, bool needsBatch, bool closesBatch) -> bool {
      if (disp == ConversionDisposition::Equivalent) ++result.equivalentStatements;
      else if (disp == ConversionDisposition::Degraded) ++result.degradedStatements;
      else ++result.manualStatements;
      result.statementOutcomes.push_back({stmtNo, origin, disp, stmtSql, stmtDiags});
      for (auto &d : stmtDiags) {
        if (result.diagnostics.size() < diagLimit)
          result.diagnostics.push_back(std::move(d));
      }
      const bool newTargetBatch = needsBatch || (sourceBatch && dialectSpecFor(target).isFamily(DialectFamily::SqlServer));
      const std::string separator = generated.empty() ? ""
          : (newTargetBatch && !sqlServerBatchClosed ? "\nGO\n\n" : "\n\n");
      if (separator == "\nGO\n\n") insertedSqlServerBatch = true;
      if (generated.size() > options.generation.maxBytes ||
          separator.size() > options.generation.maxBytes - generated.size() ||
          stmtSql.size() > options.generation.maxBytes - generated.size() - separator.size()) {
        issue(result.diagnostics, origin, "conversion output byte limit exceeded");
        return false;
      }
      generated += separator;
      generated += stmtSql;
      sqlServerBatchClosed = closesBatch;
      return true;
    };
    const auto emitManualFallback = [&](std::size_t stmtNo, std::size_t begin, std::size_t end,
                                        std::vector<Diagnostic> stmtDiags, bool sourceBatch) -> bool {
      if (end <= begin) {
        end = scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (end <= begin && cursor < stream.size()) end = std::max(stream[cursor].range.end, begin + 1);
      }
      std::string raw = end > begin && end <= normalized.size() ? normalized.substr(begin, end - begin) : std::string{};
      while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
      return recordOutcome(stmtNo, {begin, end}, ConversionDisposition::ManualRequired,
                           makeFallbackComment(raw, stmtDiags), std::move(stmtDiags), sourceBatch, false, false);
    };
    const auto tryPortableProc = [&](std::size_t begin, std::size_t &endPos, std::string &sqlOut, bool isRoutine) -> bool {
      if (options.mode == ConversionMode::Strict || (source == target && options.language.extension == targetProfile.extension)) return false;
      if (!isRoutine && !isProceduralDdlStart(stream, cursor)) return false;
      const auto nextBatch = batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch};
      if (endPos <= begin) endPos = findProceduralPortableEnd({source, options.language.extension}, normalized, stream, cursor, nextBatch);
      if (endPos <= begin || endPos > normalized.size()) return false;
      ConversionResult pRes;
      if (!tryConvertProceduralPortable({source, options.language.extension}, targetProfile, normalized.substr(begin, endPos - begin), options, pRes)) return false;
      sqlOut = std::move(pRes.sql);
      for (auto &fe : pRes.fidelity.entries) { fe.statement = count; fe.range = {begin, endPos}; fidelityEntries.push_back(std::move(fe)); }
      result.notes.insert(result.notes.end(), pRes.notes.begin(), pRes.notes.end());
      return true;
    };
    while (cursor < stream.size() && stream[cursor].kind != TokenKind::End) {
      if (statementSeparator(stream[cursor])) {
        ++cursor;
        continue;
      }
      if (++count > options.language.limits.statements) {
        issue(result.diagnostics, stream[cursor].range,
              "conversion statement limit exceeded");
        break;
      }
      auto begin = stream[cursor].range.begin;
      bool sourceBatch = false;
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer))
        while (batch != separators.end() && *batch < begin) {
          context.sqlServerBatchBoundary();
          sourceBatch = true;
          ++batch;
        }
      std::size_t end = begin;
      std::string sql;
      bool needsSqlServerBatch=false,closesSqlServerBatch=false;
      std::vector<Diagnostic> stmtDiags;
      auto &activeDiags = bestEffort ? stmtDiags : result.diagnostics;
      const auto checkLexicalMode = [&](bool routine) {
        if (const auto range = lexicalHazards.firstSensitiveToken(stream, cursor, end, normalized, routine)) {
          issue(activeDiags, *range, dialectSpecFor(source).isFamily(DialectFamily::Postgres) ?
              "earlier settings may change how PostgreSQL reads this string literal" :
              "earlier SQL_MODE changes may change how MySQL reads this token; use the matching session mode for this statement");
          return false;
        }
        return true;
      };
      const bool routineStart = isRoutineStart(source, stream, cursor, options.language);
      bool controlBatch = false;
      const auto useEnd = dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && begin >= scannedBatch
          ? sqlServerUsePrefixEnd(stream, cursor, options.language) : 0;
      if (!useEnd && dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        controlBatch = !routineStart && sqlServerControlSyntax(stream, cursor, scannedBatch, options.language);
      }
      bool stmtDegraded = false;
      if (routineStart || controlBatch) {
        if (damengReadOnlyQuery) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion accepts a SELECT body only");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool sameProduct = source == target && options.language.extension == targetProfile.extension;
        if (!usesCoreSqlGrammar(targetProfile.extension) &&
            !(damengTarget && portableConversion) &&
            (!sameProduct || !hasFeatureGrammar(targetProfile, SqlFeature::NativeRoutineEmission))) {
          issue(activeDiags, stream[cursor].range,
                "the target compatibility profile has no verified routine emitter");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto sourceNames = context.namesAtStatement(options.names);
        auto routine = compileRoutinePrefix(source, normalized.substr(begin,
          dialectSpecFor(source).isFamily(DialectFamily::SqlServer) ? scannedBatch - begin : std::string::npos),
                                            options.language, &context, sourceNames, controlBatch);
        if (!routine.ok()) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = routine.diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto routineHints = inspectRoutineConversionHints(routine);
        end = controlBatch ? scannedBatch : (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) ? std::min(scannedBatch, begin + routineHints.originEnd) : begin + routineHints.scriptEnd);
        if (!checkLexicalMode(true)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (!controlBatch) if (auto error = context.observe(routine)) {
          activeDiags.push_back(*error); shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto emitted = emitRoutine(routine.model, target, options);
        if (!emitted.ok() || (options.mode != ConversionMode::Strict && emitted.sql.find("\"AUTONOMOUS_TRANSACTION\"") != std::string::npos)) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = emitted.diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        sql = emitted.sql;
        const auto samePostgresTypes = sameProduct &&
            hasFeatureGrammar({source, options.language.extension}, SqlFeature::PostgresUserTypes);
        const bool sameSqlServerTableTypes = sameProduct && dialectSpecFor(source).isFamily(DialectFamily::SqlServer) &&
            routineHints.hasSqlServerTableVariable;
        const auto *targetCatalog = (routineHints.isSqlBody || routineHints.hasOraclePackageBody || samePostgresTypes ||
            sameSqlServerTableTypes || (sameProduct && routineHints.hasSqlServerTrigger)) &&
            source == target && options.qualifiers.empty() ? &context : nullptr;
        auto targetNames = options.names;
        if (sameProduct && dialectSpecFor(source).isFamily(DialectFamily::Postgres))
          targetNames.postgresRoutineNamePolicy = sourceNames.postgresRoutineNamePolicy;
        auto validated = controlBatch
            ? compileRoutinePrefix(target, sql, targetLanguage, targetCatalog, std::move(targetNames), true)
            : compileRoutine(target, sql, targetLanguage, targetCatalog, std::move(targetNames));
        if (!validated.ok()) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = validated.diagnostics;
          for (auto &d : activeDiags) { d.range = {begin, end}; d.message = "target routine validation failed: " + d.message; }
          if (bestEffort) {
            stmtDegraded = true;
            sql = "-- [Quesail Migration: Degraded] " + (stmtDiags.empty() ? std::string("target routine validation note") : stmtDiags.front().message) + "\n" + sql;
          } else {
            break;
          }
        }
        if(source!=target && validated.ok()) {
          const ConversionChanges change{&result,count,begin,end};
          const auto diff = inspectRoutineConversionDiff(routine, validated);
          change(ConversionChangeKind::RoutineBody, diff.fromOrigin, dialectName(source),dialectName(target));
          change(ConversionChangeKind::Qualifier, diff.fromOrigin,joinNames(diff.fromName),joinNames(diff.toName));
          if(diff.bothFunctions) change(ConversionChangeKind::Type,diff.fromResultOrigin,diff.fromResultType,diff.toResultType);
          for(const auto &pd : diff.paramTypes) change(ConversionChangeKind::Type,pd.origin,pd.fromType,pd.toType);
          fidelityEntries.push_back({routineHints.hasOutOrInOutParam || routineHints.hasCursors ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
            count, "routine", std::string(dialectName(source)) + " routine", std::string(dialectName(target)) + " routine",
            "Translated procedural routine body, local variables, and control flow", {begin, end}});
          if (routineHints.isCreateOrReplace && (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || dialectSemanticTraits(target).isMySqlFamily))
            fidelityEntries.push_back({FidelityLevel::Approximate, count, "routine", "CREATE OR REPLACE",
              dialectSpecFor(target).isFamily(DialectFamily::SqlServer) ? "CREATE OR ALTER" : "CREATE", "Adapted CREATE OR REPLACE routine clause to target dialect header", routineHints.origin});
          if (routineHints.damengEncryption || routineHints.damengCalculate)
            fidelityEntries.push_back({FidelityLevel::ManualReviewRequired, count, "routine",
              routineHints.damengEncryption ? "WITH ENCRYPTION" : "FOR CALCULATE", "(omitted)", "Dameng-specific routine attribute omitted during cross-dialect conversion", routineHints.origin});
        }
        if (mysqlFamily(target)) {
          sql = mysqlClientDefinition(std::move(sql));
        } else if (dialectSpecFor(target).isFamily(DialectFamily::Firebird)) {
          sql = firebirdClientDefinition(std::move(sql));
        } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && !controlBatch) {
          sql += "\nGO";
          needsSqlServerBatch=true;
          closesSqlServerBatch=true;
        } else if (dialectSpecFor(target).isFamily(DialectFamily::Oracle))
          sql += "\n/";
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) {
            return dumpRoutineModel(routine, remaining, options.language.shouldStop);
          });
      } else {
        end = useEnd ? useEnd : scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (!checkLexicalMode(false)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto sourceNames = context.namesAtStatement(options.names);
        sourceNames.sqlServerTablesComplete = false;
        auto targetNames = dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source == target
            ? sourceNames : NameResolutionContext{};
        auto c = compile(source, normalized.substr(begin, end - begin),
                         options.language, &context, std::move(sourceNames));
        if (!c->ok()) {
          if (tryPortableProc(begin, end, sql, false)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = c->diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (damengReadOnlyQuery && (count != 1 || c->model.roots.size() != 1 ||
            std::any_of(c->model.queries.begin(), c->model.queries.end(), [](const auto &query) {
              return query.kind != StatementKind::Select || query.ddl || query.hierarchy ||
                     !query.rowLocks.empty() || query.sqlServerAssignsFromSelect() ||
                     query.selectInto || query.ext().mysqlSelectInto || query.ext().mysqlFileOutput ||
                     !query.ext().oracleBulkSelectInto.empty();
            }))) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion needs one read-only SELECT");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto statementNumber = count;
        if (const std::size_t emittedCount = c->model.roots.size();
            dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && emittedCount > 1) { count += emittedCount - 1;
          if (count > options.language.limits.statements) {
            issue(activeDiags, {begin, end}, "conversion statement limit exceeded");
            if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
            break;
          }
        }
        for (auto root : c->model.roots) {
          lexicalHazards.observe(c->model.queries.at(root - 1), options.language);
          if (auto error = context.observe(c->model, root))
            activeDiags.push_back(*error);
        }
        if (!activeDiags.empty()) {
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto program = c->model;
        const ConversionChanges change{&result,statementNumber,begin,end,&c->model};
        const std::size_t prevFidelityCount = fidelityEntries.size();
        if (!lowerTarget(program, target, options, activeDiags, change, &fidelityEntries)) {
          fidelityEntries.resize(prevFidelityCount);
          if (tryPortableProc(begin, end, sql, false)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        for (std::size_t fi = prevFidelityCount; fi < fidelityEntries.size(); ++fi) {
          fidelityEntries[fi].range.begin = std::min(begin + fidelityEntries[fi].range.begin, end);
          fidelityEntries[fi].range.end = std::min(begin + fidelityEntries[fi].range.end, end);
        }
        auto emitted = generateSql(program, targetProfile, options.generation);
        if (!emitted.ok()) {
          activeDiags = emitted.diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool verifyOracleMacros = dialectSpecFor(source).isFamily(DialectFamily::Oracle) && source == target &&
            options.language.extension == SqlExtension::None && targetLanguage.extension == SqlExtension::None &&
            options.qualifiers.empty() && std::any_of(program.queries.begin(), program.queries.end(), [](const auto &query) {
              return std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
                return expression.oracleOrEmpty().macroExpansion.has_value();
              });
            });
        if (verifyOracleMacros) targetNames = context.namesAtStatement(options.names);
        auto verified = compile(target, emitted.sql, targetLanguage, verifyOracleMacros ? &context : nullptr,
                                std::move(targetNames));
        if (!verified->ok()) {
          activeDiags = verified->diagnostics;
          for (auto &d : activeDiags) {
            d.range = {begin, end};
            d.message = "target grammar validation failed: " + d.message;
          }
          if (bestEffort) {
            stmtDegraded = true;
            std::string note = "-- [Quesail Migration: Degraded] " +
                (stmtDiags.empty() ? std::string("target grammar validation note") : stmtDiags.front().message) + "\n";
            sql = note + emitted.sql;
          } else {
            break;
          }
        } else {
          sql = emitted.sql;
        }
        if (options.preserveCommentsAndLayout && !stmtDegraded) {
          std::size_t rawBegin = begin;
          while (rawBegin > 0) {
            const std::size_t prevLineEnd = normalized.find_last_of("\n", rawBegin - 1);
            const std::size_t lineStart = prevLineEnd == std::string::npos ? 0 : prevLineEnd + 1;
            const std::size_t firstNonWs = normalized.find_first_not_of(" \t\r", lineStart);
            if (firstNonWs != std::string::npos &&
                ((normalized.compare(firstNonWs, 2, "--") == 0) ||
                 (normalized.compare(firstNonWs, 2, "/*") == 0))) {
              if (prevLineEnd == std::string::npos || lineStart <= prevEmitEnd) break;
              rawBegin = lineStart;
              continue;
            }
            break;
          }
          if (rawBegin < prevEmitEnd) rawBegin = prevEmitEnd;
          if (count == 1) {
            const std::size_t leadWs = normalized.find_first_not_of(" \t\r\n");
            if (leadWs != std::string::npos && leadWs < begin &&
                (normalized.compare(leadWs, 2, "--") == 0 || normalized.compare(leadWs, 2, "/*") == 0)) {
              rawBegin = leadWs;
            }
          }
          std::size_t rawEnd = end;
          const std::size_t eol = normalized.find("\n", rawEnd);
          const std::size_t lineTail = eol == std::string::npos ? normalized.size() : eol;
          const std::size_t tailNonWs = normalized.find_first_not_of(" \t\r", rawEnd);
          if (tailNonWs != std::string::npos && tailNonWs < lineTail &&
              (normalized.compare(tailNonWs, 2, "--") == 0 || normalized.compare(tailNonWs, 2, "/*") == 0)) {
            rawEnd = lineTail;
          }
          const std::string_view rawSlice(normalized.data() + rawBegin, rawEnd - rawBegin);
          auto patched = applyCstLosslessPatch(
              source, target, options.language, targetLanguage,
              rawSlice, sql, program,
              verifyOracleMacros ? &context : nullptr,
              verifyOracleMacros ? context.namesAtStatement(options.names) : NameResolutionContext{});
          if (patched.losslessPatched) result.losslessPatched = true;
          sql = std::move(patched.sql);
          prevEmitEnd = std::max(prevEmitEnd, rawEnd);
        } else {
          prevEmitEnd = std::max(prevEmitEnd, end);
        }
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && program.roots.size()==1) {
          const auto &root=program.queries.at(program.roots.front()-1);
          needsSqlServerBatch=root.ddl && sqlServerDefinitionRequiresBatch(root.kind,root.ddl->object);
        }
        if(mysqlFamily(target) && program.roots.size()==1) {
          const auto &trigger=program.queries.at(program.roots.front()-1).trigger;
          if(trigger && trigger->compound)sql=mysqlClientDefinition(std::move(sql));
        }
        if(dialectConversionTraits(target).appendsSlashAfterPackageSpec && program.roots.size()==1) {
          const auto &package=program.queries.at(program.roots.front()-1).package;
          if(package && !package->drop)sql+="\n/";
        }
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) { return dumpModel(*c, remaining); });
      }
      if (end <= begin) {
        issue(result.diagnostics, {begin, begin},
              "conversion made no progress");
        break;
      }
      while (cursor < stream.size() && stream[cursor].range.begin < end)
        ++cursor;
      if (needsSqlServerBatch && !closesSqlServerBatch) {
        auto next=cursor;
        while (next<stream.size() && statementSeparator(stream[next])) ++next;
        if (next<stream.size() && stream[next].kind!=TokenKind::End) {
          sql+="\nGO";
          closesSqlServerBatch=true;
          insertedSqlServerBatch=true;
        }
      }
      if (!recordOutcome(count, {begin, end},
                         stmtDegraded ? ConversionDisposition::Degraded : ConversionDisposition::Equivalent,
                         std::move(sql), std::move(stmtDiags), sourceBatch, needsSqlServerBatch, closesSqlServerBatch))
        break;
    }
    reportModel([&] { report << "]}"; });
    if (!count && result.diagnostics.empty())
      issue(result.diagnostics, {}, "no SQL statements to convert");
    if (result.diagnostics.empty() || (bestEffort && !generated.empty())) {
      std::stable_sort(result.changes.begin(), result.changes.end(),
        [](const auto& left,const auto& right){return left.origin.begin<right.origin.begin;});
      result.changes.erase(std::unique(result.changes.begin(),result.changes.end(),
          [](const auto& left,const auto& right){
            return left.statement==right.statement && left.kind==right.kind &&
                   left.origin.begin==right.origin.begin && left.origin.end==right.origin.end &&
                   left.before==right.before && left.after==right.after;
          }),result.changes.end());
      result.sql = std::move(generated);
      result.modelJson = std::move(reportBuffer.value);
      result.targetValidated = result.diagnostics.empty() && result.manualStatements == 0 && result.degradedStatements == 0;
      if (insertedSqlServerBatch)
        result.notes.push_back("SQL Server definition batches use GO client separators; execute with a batch-aware client.");
      if (options.allowDdlTransactionChange)
        result.notes.push_back(
            "DDL transaction behavior differences were explicitly allowed; "
            "review implicit commits before execution.");
      result.notes.push_back(
          "Object existence is not required for conversion. Source metadata "
          "is optional enrichment; unresolved shapes/types can still prevent "
          "rewrites that require proof. No objects have been created.");
      result.notes.push_back(
          "Target grammar validated offline. Server versions, catalog "
          "identities, collation, privileges and runtime data still require "
          "target-side review. SQL has not been executed.");
    }
  } catch (const CompilationAborted &) {
    result.diagnostics.push_back(
        {DiagnosticCode::Stopped,
         {},
         "conversion stopped by cancellation or resource limits"});
  } catch (const std::exception &e) {
    result.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  if (!bestEffort && !result.diagnostics.empty()) {
    result.sql.clear();
    result.modelJson.clear();
    result.changes.clear();
    result.changesTruncated=false;
    result.modelReportTruncated = false;
    result.targetValidated = false;
  }
  return finishResult();
}

} // namespace quesail::sql::compiler
