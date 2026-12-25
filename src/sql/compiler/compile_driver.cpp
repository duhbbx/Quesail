#include "parser.hpp"
#include "cst_graduated_policy.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/compiler/pratt_precedence.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

static std::unique_ptr<Compilation> compileSource(
    Dialect d, std::string sql, LanguageOptions options,
    const CatalogSnapshot *catalog, NameResolutionContext names,
    std::string file, NameCompletionProbe *probe,
    cst::ParserCstEventRecorder *cstRecorder = nullptr) {
  if (sql.size() > options.limits.sourceBytes) {
    auto out = std::make_unique<Compilation>(d, "", options, std::move(file));
    out->report(DiagnosticCode::ResourceLimit, {}, "source byte limit exceeded");
    return out;
  }
  if (syntaxDialectTraits(d).isSqlServer || syntaxDialectTraits(d).isH2 || lexerDialectTraits(d).isDrill)
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
      script->applyLanguageOptions(options);
  auto out = std::make_unique<Compilation>(d, std::move(sql), options, std::move(file));
  names.dialect = d;
  names.configureSqlServerQueryNames(d, options);
  setFabricWarehouseNamePolicy(names, options, catalog);
  if (options.extension == SqlExtension::EdbAdvancedServer && !names.edbCompatibility)
    names.edbCompatibility.emplace();
  if (options.extension == SqlExtension::Redshift && !names.redshiftSuperSettings)
    names.redshiftSuperSettings.emplace();
  out->names = names;
  try {
    checkStop(*out);
    const decltype(options.limits) defaultLimits{};
    const bool tryCstLowering =
        !options.forceLegacyParser &&
        (options.cstDirectModelLowering || isStrictCstGraduated(d, options)) &&
        !probe && !cstRecorder && !currentExprEventSink() &&
        !options.describeSelectArity && !options.describeQueryOutput &&
        options.unreferencedOutputLimit == 0 &&
        options.sqlServerResultAnalysis == SqlServerResultAnalysis::None &&
        !options.expectedTokensCursor &&
        (options.cstDirectModelLowering ||
         (names.locals.empty() && !names.localScope &&
          names.environment == SemanticEnvironment::Sql &&
          !names.postgresPreparedParameters &&
          options.limits.queries == defaultLimits.queries &&
          options.limits.columnsPerQuery == defaultLimits.columnsPerQuery &&
          options.limits.inferredColumns == defaultLimits.inferredColumns &&
          options.limits.nodes == defaultLimits.nodes &&
          options.limits.tokens == defaultLimits.tokens &&
          options.limits.nesting == defaultLimits.nesting &&
          options.limits.statements == LanguageOptions{}.limits.statements &&
          options.limits.diagnostics == defaultLimits.diagnostics));
    cst::ParserCstEventRecorder localRecorder;
    cst::ParserCstEventRecorder *activeRecorder =
        cstRecorder ? cstRecorder : (tryCstLowering ? &localRecorder : nullptr);
    lex(*out);
    std::unique_ptr<Parser> parser;
    if (out->diagnostics.empty()) {
      parser = createParser(*out);
      parser->setNameCompletionProbe(probe);
      parser->setCstEventRecorder(activeRecorder, /*cstOnlyMode=*/(cstRecorder != nullptr));
      parser->parse();
    }
    out->syntaxValid = out->diagnostics.empty();
    if (out->syntaxValid && parser && !parser->analysisDiagnostics().empty()) {
      releaseParseArena(*out);
      out->diagnostics = parser->analysisDiagnostics();
      return out;
    }
    bool hasDialectAstStmt = false;
    if (out->syntaxValid && tryCstLowering && out->parseArena_) {
      const auto &arena = requireParseArena(*out);
      for (const auto &st : arena.statements) {
        switch (st.kind) {
        case StatementKind::DialectAdminDdl:
        case StatementKind::DialectGrant:
        case StatementKind::DialectMaintenance:
        case StatementKind::DialectSession:
        case StatementKind::DialectDataTransfer:
        case StatementKind::DialectDml:
        case StatementKind::DialectDynamicExec:
        case StatementKind::DialectExplain:
        case StatementKind::RoutineBlock:
          hasDialectAstStmt = true;
          break;
        default:
          break;
        }
        if (hasDialectAstStmt) break;
      }
    }
    if (out->syntaxValid && tryCstLowering && !hasDialectAstStmt) {
      auto cstBuilt = cst::buildGreenCstFromParserEvents(
          d, out->source.text(), *out, localRecorder, /*cache=*/nullptr);
      const std::string_view gradCanon = dialectSpecFor(d).canonicalName;
      const bool needsEligibilityCheck =
          !(gradCanon == "sqlite" && options.extension == SqlExtension::None);
      if (cstBuilt.green && cstBuilt.diagnostics.empty() &&
          (options.cstDirectModelLowering || !needsEligibilityCheck ||
           (!dynamic_cast<const ScriptContext *>(catalog) &&
            isGraduatedDialectEligible(d, *cstBuilt.green, catalog, options)))) {
        auto lowered = lowerCstToModel(*cstBuilt.green, out->source.text(), d, catalog, names, options);
        if (lowered.supported) {
          releaseParseArena(*out);
          out->model = std::move(lowered.program);
          out->usedStrictCstFastPath = true;
          if (!lowered.diagnostics.empty()) {
            for (const auto &diag : lowered.diagnostics) {
              if (diag.code == DiagnosticCode::ExpectedToken ||
                  diag.code == DiagnosticCode::LexicalError ||
                  diag.code == DiagnosticCode::UnsupportedSyntax ||
                  diag.code == DiagnosticCode::UnsupportedVersion) {
                out->syntaxValid = false;
                break;
              }
            }
            out->diagnostics = std::move(lowered.diagnostics);
            return out;
          }
          inferSqlTypes(*out, lowered.bindingOrder, 0, 0);
          validateModelSemantics(*out, lowered.bindingOrder);
          validateTypedDialectSemantics(*out);
          return out;
        }
      }
    }
    if (out->syntaxValid) {
      lowerAndAnalyze(*out, catalog, names);
      releaseParseArena(*out);
      validateTypedDialectSemantics(*out);
      const auto exactSignedDomain = [](const SqlType &type, int dimensions) {
        return type.family == TypeFamily::Integer && type.unsignedInteger == false &&
               (type.bits == 16 || type.bits == 32 || type.bits == 64) &&
               type.arrayDimensions == dimensions && type.opaqueName.empty() &&
               type.flavor.empty();
      };
      if (out->diagnostics.empty() && syntaxDialectTraits(d).isPostgres) {
        for (const auto &query : out->model) {
          checkStop(*out);
          for (const auto &table : query.tables) {
            if (table.postgresFunction != PostgresRowFunction::Unnest)
              continue;
            const auto &source = out->model.at(table.query - 1);
            const auto &call = source.expressions.at(source.projections.front().expression);
            const auto &argument = source.expressions.at(call.operands.front());
            const auto &type = out->model.types.get(argument.sqlType);
            const bool otherScalar =
                type.arrayDimensions == 1 && !type.structured &&
                ((type.family == TypeFamily::Boolean && type.flavor.empty()) ||
                 (type.family == TypeFamily::VarBinary && type.flavor == "BYTEA") ||
                 (type.family == TypeFamily::VarCharacter && type.flavor == "TEXT") ||
                 (out->options.extension == SqlExtension::TimescaleDb &&
                  (type.family == TypeFamily::Timestamp || type.family == TypeFamily::Date ||
                   type.family == TypeFamily::Interval || type.family == TypeFamily::Decimal)));
            if ((type.family != TypeFamily::Unknown && !exactSignedDomain(type, 1) && !otherScalar) ||
                !type.opaqueName.empty() ||
                (call.routineResolved && (call.extraOrEmpty().routineSchema != "pg_catalog" ||
                                          call.routineKind != RoutineKind::TableFunction)))
              out->report(DiagnosticCode::UnsupportedSyntax, argument.origin,
                          "native UNNEST relation supports one signed integer, Boolean, BYTEA or TEXT array");
          }
          if (!out->options.calciteExtensions)
            continue;
          for (const auto &call : query.expressions) {
            if (call.kind != ExprKind::Call || call.value != "withinDistinct")
              continue;
            const auto &row = query.expressions.at(call.operands.front());
            for (const auto key : row.operands) {
              const auto &expression = query.expressions.at(key);
              const auto &type = out->model.types.get(expression.sqlType);
              if (!exactSignedDomain(type, 0))
                out->report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                            "WITHIN DISTINCT requires verified signed integer keys");
            }
          }
        }
      }
    }
  } catch (const CompilationAborted &) {
    releaseParseArena(*out);
    out->syntaxValid = false;
    out->model.queries.clear();
    out->model.roots.clear();
  }
  releaseParseArena(*out);
  return out;
}

std::unique_ptr<Compilation> compile(Dialect dialect, std::string sql,
                                     LanguageOptions options, const CatalogSnapshot *catalog,
                                     NameResolutionContext names, std::string file) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       std::move(file), nullptr);
}

std::unique_ptr<Compilation> compileWithCstEvents(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, cst::ParserCstEventRecorder *cstRecorder) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       "<cst-events>", nullptr, cstRecorder);
}

std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, NameCompletionProbe &probe) {
  auto compiled = compileSource(dialect, std::move(sql), std::move(options), catalog,
                                std::move(names), "<completion>", &probe);
  const auto range = probe.oracleIteratorQuerySource;
  if (range.end > range.begin && range.end <= compiled->source.text().size()) {
    auto context = compiled->names;
    context.environment = SemanticEnvironment::Sql;
    context.localPolicy = LocalNamePolicy::PreferColumns;
    auto rowOptions = compiled->options;
    rowOptions.describeQueryOutput = true;
    auto row = compile(dialect, std::string(compiled->source.slice(range)), rowOptions, catalog,
                       std::move(context));
    const auto &path = probe.oracleIteratorRecordPath;
    if (row->queryOutput)
      probe.oracleIteratorRecord =
          path.empty() ? row->queryOutput
                       : findProceduralRecordField(row->queryOutput, path.begin(), path.end()).nested;
  }
  return compiled;
}

ExpectedTokenSet expectedTokensAtCursor(Dialect dialect, std::string sql,
                                        std::size_t byteOffset, LanguageOptions options) {
  options.expectedTokensCursor = byteOffset;
  auto comp = compile(dialect, std::move(sql), std::move(options), nullptr, {});
  return comp ? comp->expectedTokens : ExpectedTokenSet{byteOffset, {}, {}};
}

std::optional<char> convertFullwidthSqlPunctuation(Dialect dialect,
                                                   std::string_view prefixSql,
                                                   std::string_view fullwidthUtf8,
                                                   LanguageOptions options) {
  auto mapFullwidth = [](std::string_view u8) -> std::optional<char> {
    if (u8 == "\xEF\xBC\x9B") return ';';
    if (u8 == "\xEF\xBC\x8C") return ',';
    if (u8 == "\xEF\xBC\x88") return '(';
    if (u8 == "\xEF\xBC\x89") return ')';
    if (u8 == "\xEF\xBC\x9D") return '=';
    if (u8 == "\xEF\xBC\x9C") return '<';
    if (u8 == "\xEF\xBC\x9E") return '>';
    if (u8 == "\xEF\xBC\x9A") return ':';
    if (u8 == "\xE2\x80\x98" || u8 == "\xE2\x80\x99") return '\'';
    if (u8 == "\xE2\x80\x9C" || u8 == "\xE2\x80\x9D") return '"';
    return std::nullopt;
  };
  const auto asciiOpt = mapFullwidth(fullwidthUtf8);
  if (!asciiOpt || prefixSql.empty() || prefixSql.size() > 512 * 1024)
    return std::nullopt;
  const char ascii = *asciiOpt;

  if (ascii == '\'' || ascii == '"') {
    auto asciiUpperWord = [](std::string_view v) {
      std::string out(v);
      for (char &ch : out)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      return out;
    };
    auto isAsciiWord = [](const Token &t) {
      if (t.kind != TokenKind::Word || t.value.empty())
        return false;
      const unsigned char head = static_cast<unsigned char>(t.value.front());
      if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
        return false;
      return std::all_of(t.value.begin(), t.value.end(),
                         [](unsigned char ch) { return ch < 128; });
    };
    auto isStarterWord = [&](const Token &t) {
      if (t.kind == TokenKind::Symbol && t.value == "(") return true;
      if (!isAsciiWord(t)) return false;
      const std::string up = asciiUpperWord(t.value);
      static const std::array<std::string_view, 18> starters{
          "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
          "DROP", "SHOW", "EXPLAIN", "SET", "CALL", "EXEC", "EXECUTE", "VALUES",
          "WHERE", "CASE"};
      return std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end();
    };
    std::string openProbe;
    openProbe.reserve(prefixSql.size() + 1);
    openProbe.append(prefixSql);
    openProbe.push_back(';');
    LanguageOptions lexOpts = options;
    lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, openProbe.size() + 64);
    Compilation openComp(dialect, openProbe, lexOpts, "<input>");
    if (!lex(openComp, true).has_value() && !openComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = openComp.tokens.size(); i > 0; --i) {
        if (openComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && openComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          openComp.tokens[*endIdx].value == ";" &&
          openComp.tokens[*endIdx].range.begin == prefixSql.size()) {
        std::size_t stmtStart = 0;
        for (std::size_t i = *endIdx; i > 0; --i) {
          if (openComp.tokens[i - 1].kind == TokenKind::Symbol && openComp.tokens[i - 1].value == ";") {
            stmtStart = i;
            break;
          }
        }
        for (std::size_t i = stmtStart; i < *endIdx; ++i) {
          if (openComp.tokens[i].kind == TokenKind::Comment) continue;
          if (isStarterWord(openComp.tokens[i])) return ascii;
          break;
        }
        return std::nullopt;
      }
    }
    std::string closeProbe;
    closeProbe.reserve(prefixSql.size() + 2);
    closeProbe.append(prefixSql);
    closeProbe.push_back(ascii);
    closeProbe.push_back(';');
    LanguageOptions closeOpts = options;
    closeOpts.limits.sourceBytes = std::max<std::size_t>(closeOpts.limits.sourceBytes, closeProbe.size() + 64);
    Compilation closeComp(dialect, closeProbe, closeOpts, "<input>");
    if (!lex(closeComp, true).has_value() && !closeComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = closeComp.tokens.size(); i > 0; --i) {
        if (closeComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && closeComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          closeComp.tokens[*endIdx].value == ";" &&
          closeComp.tokens[*endIdx].range.begin == prefixSql.size() + 1 &&
          closeComp.tokens[*endIdx].range.end == prefixSql.size() + 2) {
        return ascii;
      }
    }
    return std::nullopt;
  }

  std::string probe;
  probe.reserve(prefixSql.size() + 1);
  probe.append(prefixSql);
  probe.push_back(ascii);

  LanguageOptions lexOpts = options;
  lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, probe.size() + 64);
  Compilation probeComp(dialect, probe, lexOpts, "<input>");
  if (lex(probeComp, true).has_value() || probeComp.tokens.empty())
    return std::nullopt;

  std::optional<std::size_t> lastIdx;
  for (std::size_t idx = probeComp.tokens.size(); idx > 0; --idx) {
    if (probeComp.tokens[idx - 1].kind != TokenKind::End) {
      lastIdx = idx - 1;
      break;
    }
  }
  if (!lastIdx)
    return std::nullopt;
  const auto &lastTok = probeComp.tokens[*lastIdx];
  if (lastTok.kind != TokenKind::Symbol ||
      lastTok.range.end != prefixSql.size() + 1 ||
      lastTok.value.empty() ||
      lastTok.value.back() != ascii)
    return std::nullopt;
  if (ascii == ';' && lastTok.range.begin != prefixSql.size())
    return std::nullopt;

  std::size_t stmtStartIdx = 0;
  for (std::size_t idx = *lastIdx; idx > 0; --idx) {
    const auto &tok = probeComp.tokens[idx - 1];
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      stmtStartIdx = idx;
      break;
    }
  }

  std::optional<std::size_t> firstNonCommentIdx;
  std::optional<std::size_t> prevNonCommentIdx;
  std::size_t parenDepth = 0;
  std::size_t bracketDepth = 0;
  for (std::size_t idx = stmtStartIdx; idx < *lastIdx; ++idx) {
    const auto &tok = probeComp.tokens[idx];
    if (tok.kind == TokenKind::Comment)
      continue;
    if (!firstNonCommentIdx)
      firstNonCommentIdx = idx;
    prevNonCommentIdx = idx;
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      ++parenDepth;
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      if (parenDepth > 0) --parenDepth;
      if (bracketDepth > 0) --bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "[") {
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "]" && bracketDepth > 0) {
      --bracketDepth;
    }
  }
  if (!firstNonCommentIdx)
    return std::nullopt;

  auto asciiUpperWord = [](std::string_view v) {
    std::string out(v);
    for (char &ch : out)
      ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
  };
  auto isAsciiWord = [](const Token &t) {
    if (t.kind != TokenKind::Word || t.value.empty())
      return false;
    const unsigned char head = static_cast<unsigned char>(t.value.front());
    if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
      return false;
    return std::all_of(t.value.begin(), t.value.end(),
                       [](unsigned char ch) { return ch < 128; });
  };
  auto isRecognizedSqlStarter = [&](const Token &t) {
    if (t.kind == TokenKind::Symbol && t.value == "(")
      return true;
    if (!isAsciiWord(t))
      return false;
    const std::string up = asciiUpperWord(t.value);
    static const std::array<std::string_view, 48> starters{
        "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
        "DROP", "TRUNCATE", "REPLACE", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "USE",
        "SET", "CALL", "EXEC", "EXECUTE", "BEGIN", "DECLARE", "GRANT", "REVOKE",
        "PRAGMA", "VACUUM", "ANALYZE", "OPTIMIZE", "FLUSH", "VALUES", "TABLE", "COPY",
        "LOAD", "IMPORT", "EXPORT", "LOCK", "UNLOCK", "COMMIT", "ROLLBACK", "SAVEPOINT",
        "PREPARE", "DEALLOCATE", "DO", "RETURN", "IF", "WHILE", "LOOP", "FOR"};
    if (std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end())
      return true;
    return up == "CASE" || up == "UPSERT" || up == "COMMENT" || up == "RENAME" ||
           up == "REFRESH" || up == "ATTACH" || up == "DETACH";
  };

  const Token &firstTok = probeComp.tokens[*firstNonCommentIdx];
  if (ascii == ';') {
    if (bracketDepth > 0)
      return std::nullopt;
    const auto firstTokenByte = firstTok.range.begin;
    if (firstTokenByte >= prefixSql.size())
      return std::nullopt;
    std::string stmtText;
    stmtText.reserve(prefixSql.size() - firstTokenByte + 1);
    stmtText.append(prefixSql.substr(firstTokenByte));
    stmtText.push_back(';');
    if (stmtText.size() > 64 * 1024)
      return std::nullopt;

    LanguageOptions parseOpts = options;
    parseOpts.limits.sourceBytes = 64 * 1024;
    parseOpts.limits.tokens = 8192;
    parseOpts.limits.nodes = 8192;
    parseOpts.limits.statements = 8;
    parseOpts.limits.diagnostics = 16;

    auto comp = compile(dialect, stmtText, std::move(parseOpts), nullptr, {});
    if (!comp)
      return std::nullopt;
    if (comp->syntaxValid)
      return ';';
    if (!isAsciiWord(firstTok) || comp->diagnostics.empty())
      return std::nullopt;
    const bool ok = std::all_of(comp->diagnostics.begin(), comp->diagnostics.end(), [&](const Diagnostic &d) {
      return d.code == DiagnosticCode::UnsupportedSyntax ||
             d.code == DiagnosticCode::UnsupportedVersion ||
             d.range.begin >= stmtText.size();
    });
    return ok ? std::optional<char>(';') : std::nullopt;
  }

  if (!isRecognizedSqlStarter(firstTok))
    return std::nullopt;
  if (ascii == ')')
    return parenDepth > 0 ? std::optional<char>(')') : std::nullopt;
  if (ascii == ':') {
    if (lastTok.value == "::")
      return ':';
    if (prevNonCommentIdx) {
      const Token &prev = probeComp.tokens[*prevNonCommentIdx];
      if ((prev.kind == TokenKind::Word || prev.kind == TokenKind::Identifier ||
           (prev.kind == TokenKind::Symbol && prev.value == ")")) &&
          prev.range.end == prefixSql.size())
        return ':';
      if (prev.kind == TokenKind::Symbol) {
        const std::string_view sv = prev.value;
        if (sv == "=" || sv == "(" || sv == "," || sv == "+" || sv == "-" ||
            sv == "*" || sv == "/" || sv == "<" || sv == ">" || sv == "<=" ||
            sv == ">=" || sv == "<>" || sv == "!=" || sv == ":=")
          return ':';
      } else if (prev.kind == TokenKind::Word) {
        const std::string up = asciiUpperWord(prev.value);
        if (up == "WHERE" || up == "AND" || up == "OR" || up == "VALUES" ||
            up == "SET" || up == "IN" || up == "LIKE" || up == "ILIKE" ||
            up == "LIMIT" || up == "OFFSET" || up == "HAVING" || up == "ON" ||
            up == "WHEN" || up == "THEN" || up == "ELSE" || up == "RETURN")
          return ':';
      }
    }
    return std::nullopt;
  }
  return ascii;
}

bool shouldConvertFullwidthSemicolon(Dialect dialect,
                                     std::string_view prefixSql,
                                     LanguageOptions options) {
  return convertFullwidthSqlPunctuation(dialect, prefixSql, "\xEF\xBC\x9B", std::move(options)) == ';';
}

std::vector<SourceRange> computeAstSelectionChain(Dialect dialect,
                                                  const std::string &sql,
                                                  SourceRange selection,
                                                  LanguageOptions options) {
  if (sql.empty()) return {};
  selection.begin = std::min(selection.begin, sql.size());
  selection.end = std::min(selection.end, sql.size());
  if (selection.end < selection.begin) std::swap(selection.begin, selection.end);

  options.limits.sourceBytes = std::max<std::size_t>(options.limits.sourceBytes, sql.size() + 64);
  options.limits.tokens = std::max<std::size_t>(options.limits.tokens, 32768);
  options.limits.statements = std::max<std::size_t>(options.limits.statements, 64);
  auto comp = compile(dialect, sql, std::move(options), nullptr, {});
  if (!comp) return {{0, sql.size()}};

  std::vector<SourceRange> candidates;
  auto pushRange = [&](SourceRange r) {
    if (r.begin < r.end && r.end <= sql.size() &&
        r.begin <= selection.begin && selection.end <= r.end) {
      candidates.push_back(r);
    }
  };

  for (const auto &tok : comp->tokens) {
    if (tok.kind != TokenKind::End)
      pushRange(tok.range);
  }

  std::vector<std::size_t> parenStack;
  for (const auto &tok : comp->tokens) {
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      parenStack.push_back(tok.range.begin);
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")" && !parenStack.empty()) {
      const std::size_t openPos = parenStack.back();
      parenStack.pop_back();
      pushRange({openPos, tok.range.end});
      if (openPos + 1 < tok.range.begin)
        pushRange({openPos + 1, tok.range.begin});
    }
  }

  {
    std::size_t stmtBegin = 0;
    std::size_t stmtEnd = sql.size();
    bool sawBegin = false;
    for (const auto &tok : comp->tokens) {
      if (tok.kind == TokenKind::End) break;
      if (tok.kind == TokenKind::Symbol && tok.value == ";") {
        if (tok.range.end <= selection.begin) {
          stmtBegin = tok.range.end;
          sawBegin = true;
        } else if (tok.range.begin >= selection.end) {
          stmtEnd = tok.range.end;
          break;
        }
      }
    }
    (void)sawBegin;
    while (stmtBegin < stmtEnd && std::isspace(static_cast<unsigned char>(sql[stmtBegin])))
      ++stmtBegin;
    while (stmtEnd > stmtBegin && std::isspace(static_cast<unsigned char>(sql[stmtEnd - 1])))
      --stmtEnd;
    pushRange({stmtBegin, stmtEnd});
  }

  for (const auto &q : comp->model.queries) {
    pushRange(q.origin);
    for (const auto &e : q.expressions)
      pushRange(e.origin);
    for (const auto &t : q.tables)
      pushRange(t.sourceNameOrigin);
    for (const auto &w : q.namedWindows)
      pushRange(w.origin);
  }
  pushRange({0, sql.size()});

  std::sort(candidates.begin(), candidates.end(), [](const SourceRange &a, const SourceRange &b) {
    const auto la = a.end - a.begin;
    const auto lb = b.end - b.begin;
    if (la != lb) return la < lb;
    return a.begin < b.begin;
  });
  candidates.erase(std::unique(candidates.begin(), candidates.end(),
                               [](const SourceRange &a, const SourceRange &b) {
                                 return a.begin == b.begin && a.end == b.end;
                               }),
                   candidates.end());

  const std::size_t selLen = selection.end - selection.begin;
  std::vector<SourceRange> chain;
  for (const auto &r : candidates) {
    if ((r.end - r.begin) > selLen)
      chain.push_back(r);
  }
  return chain;
}

} // namespace quesail::sql::compiler

namespace quesail::sql::cst {

MainParserCstOutput parseSqlCstWithMainParser(compiler::Dialect dialect,
                                              std::string_view source,
                                              compiler::LanguageOptions options,
                                              const compiler::CatalogSnapshot *catalog,
                                              compiler::NameResolutionContext names,
                                              GreenNodeCache *cache) {
  ParserCstEventRecorder recorder;
  MainParserCstOutput out;
  out.compilation = compiler::compileWithCstEvents(
      dialect, std::string(source), std::move(options), catalog, std::move(names), &recorder);
  out.parserEventCount = recorder.recordedCount();
  if (out.compilation) {
    out.cst = buildGreenCstFromParserEvents(dialect, source, *out.compilation, recorder, cache);
  } else {
    out.cst = buildGreenCstFromParserEvents(dialect, source, recorder, options, cache);
  }
  return out;
}

} // namespace quesail::sql::cst
