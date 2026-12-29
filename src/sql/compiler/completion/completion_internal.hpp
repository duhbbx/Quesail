// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "completion_dialect_state.hpp"

namespace quesail::sql::compiler::completion_detail {

class Completer : protected CompleterDialectState {
  std::string quote(const std::string &name, bool preserveOpener = false) const;
  std::string spelling(const std::string &n, bool force = false) const;
  void add(std::string label, std::string insert, std::string detail,
           CompletionKind kind, int priority,
           std::size_t caret = std::string::npos, std::size_t selection = 0,
           SourceRange replacement = {std::size_t(-1), std::size_t(-1)},
           std::string_view filterText = {}, std::string_view comment = {});

  bool opaqueAtCursor(const Token &t) const {
    if (t.kind != TokenKind::String && t.kind != TokenKind::BinaryLiteral && t.kind != TokenKind::Comment)
      return false;
    if (t.range.begin < cursor && cursor < t.range.end)
      return true;
    return t.kind == TokenKind::Comment && t.range.begin < cursor &&
           cursor == t.range.end && source.compare(t.range.begin, 2, "/*") != 0;
  }

  std::optional<std::size_t> triggerKeyword(const std::vector<Token> &list, std::size_t start) const;
  std::size_t triggerTerminator(const std::vector<Token> &list, std::size_t at);
  bool plainPreludeRead(const std::vector<Token> &list, std::size_t begin, std::size_t end,
                        const Compilation *analyzed = nullptr);
  std::size_t sqlServerImplicitPrelude(const std::string &normalized, const std::vector<Token> &tokens,
                                       std::size_t first, LanguageOptions language);
  bool replacementWordByte(std::size_t pos) const;

  bool quotedUserVariableAt(std::size_t at) const {
    return mysql(dialect) && options.language.extension != SqlExtension::ClickHouse &&
           at + 1 < source.size() && source[at] == '@' &&
           (source[at + 1] == '`' || source[at + 1] == '\'' || source[at + 1] == '"');
  }

  std::optional<SourceRange> unfinishedUserVariable(const Diagnostic &error, std::size_t base = 0) const {
    const auto at = base + error.range.begin, end = base + error.range.end;
    if (!quotedUserVariableAt(at) || cursor < at + 2 || cursor > end || cursor - at > maxVariablePrefix)
      return {};
    if (error.message == "invalid quoted MySQL user variable name" && end == at + 3)
      return SourceRange{at, end};
    if (error.message == "unterminated quoted token" &&
        std::string_view(source).substr(at, cursor - at).find_first_of(";\r\n") == std::string_view::npos)
      return SourceRange{at, cursor};
    return {};
  }

  bool recoverableIdentifier(std::size_t start, std::size_t end) const {
    return start < cursor && cursor <= end && cursor - start <= 64 * 1024 &&
           std::string_view(source).substr(start, cursor - start).find_first_of(";\r\n") == std::string_view::npos;
  }
  void scriptPrelude();
  void rememberTiDbHistory(const ModelStatement &statement);
  void tiDbHistoricalNames(TiDbRecoveryAction action);

  bool mysqlPreparedLiterals() const {
    return allowEmbeddedSql && mysql(dialect);
  }

  bool preparedSourcePrefix(const std::vector<Token> &list, std::size_t at) const {
    return at >= 3 && wordAt(list, at - 3, "PREPARE") && ident(list[at - 2]) &&
           wordAt(list, at - 1, "FROM");
  }

  bool tiDbAdvisorSource(const std::vector<Token> &list, std::size_t offset) const {
    if (!allowEmbeddedSql || routineHeader ||
        featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) != FeatureStatus::Available)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    return index >= 4 && (index == 4 || isSymbol(list[index - 5], ";")) &&
           wordAt(list, index - 4, "RECOMMEND") && wordAt(list, index - 3, "INDEX") &&
           wordAt(list, index - 2, "RUN") && wordAt(list, index - 1, "FOR");
  }

  bool trinoImmediateSource(const std::vector<Token> &list, const Token &literal) const {
    if (!allowEmbeddedSql || literal.kind != TokenKind::String || !dialectMatches(dialect, DialectCompletionTag::Trino) ||
        featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) != FeatureStatus::Available)
      return false;
    const auto position = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto index = std::size_t(position - list.begin());
    return index >= 2 && wordAt(list, index - 2, "EXECUTE") && wordAt(list, index - 1, "IMMEDIATE");
  }
  bool preparedSource(const std::vector<Token> &list, const Token &literal);
  bool routineDynamicPrefix(const std::vector<Token> &list, std::size_t at) const;
  TsqlLiteralContext sqlServerDynamicPrefix(const std::vector<Token> &list, std::size_t at) const;
  void completeSqlServerDynamicSource(const std::vector<Token> &list, const Token &literal);

  bool quoteCollision(SourceRange contents, SourceRange replacement,
                      std::string_view insertion, std::string_view delimiter) const {
    if (delimiter.empty() || replacement.begin < contents.begin || replacement.end > contents.end)
      return false;
    const auto overlap = delimiter.size() - 1;
    const auto left = replacement.begin - std::min(overlap, replacement.begin - contents.begin);
    const auto right = replacement.end + std::min(overlap, contents.end - replacement.end);
    std::string edited = source.substr(left, replacement.begin - left);
    edited += insertion;
    edited.append(source, replacement.end, right - replacement.end);
    return edited.find(delimiter) != std::string::npos;
  }

  void completeRoutineDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String || !routineDynamicPrefix(list, literal.range.begin)) return;
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source + missingBodyDelimiter, options.language, &site);
    if (!site.dynamicSqlLiteral) return;
    completeSqlLiteral(literal);
  }
  void completeSqlLiteral(const Token &literal, NameCompletionProbe *embeddedScope = nullptr);
  bool duckDbNameListAt(const std::vector<Token> &significant, std::size_t offset) const;

  bool projectionStart(std::size_t end) const {
    while (end >= 2 && isSymbol(before[end - 1], ".") && ident(before[end - 2])) end -= 2;
    if (!end) return false;
    if (isSymbol(before[end - 1], ",")) return true;
    if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || options.language.extension == SqlExtension::Dameng) &&
        (before[end - 1].kind == TokenKind::Number || isSymbol(before[end - 1], ")") ||
         wordAt(before, end - 1, "PERCENT") || wordAt(before, end - 1, "TIES"))) return true;
    if (wordAt(before, end - 1, "DISTINCT") || wordAt(before, end - 1, "ALL") ||
        (dialectMatches(dialect, DialectCompletionTag::Oracle) && wordAt(before, end - 1, "UNIQUE"))) --end;
    return end && wordAt(before, end - 1, "SELECT");
  }

  bool projectionEnd(const Token &token) const {
    return isSymbol(token, ",") || (token.kind == TokenKind::Word && fold(token.value) == "FROM");
  }
  bool projectionMarker();
  void recoverProjectionStar();
  void recoverIdentifierLookahead();
  bool scan();

  std::size_t qualifierStart() const {
    const auto count = sqlServerSchemaGap() ? 3u : 2 * qualifier.size();
    return count <= before.size() ? before.size() - count : 0;
  }

  std::optional<std::size_t> openColumnList(bool allowQualified = false) const {
    if (parameterPrefix || (!allowQualified && !qualifier.empty()) || before.empty()) return {};
    auto i = qualifierStart();
    while (i >= 2 && before[i - 1].kind == TokenKind::Symbol &&
           before[i - 1].value == "," && ident(before[i - 2]))
      i -= 2;
    if (i && before[i - 1].kind == TokenKind::Symbol && before[i - 1].value == "(")
      return i - 1;
    return {};
  }

  bool joinColumnSlot() const {
    const auto open = openColumnList();
    return open && *open && before[*open - 1].kind == TokenKind::Word &&
           fold(before[*open - 1].value) == "USING";
  }

  bool unpivotNullOptions() const {
    return dialectMatches(dialect, DialectCompletionTag::Oracle) || (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.calciteExtensions);
  }

  bool unpivotOpenAt(std::size_t open) const {
    return open && isSymbol(before[open], "(") &&
        (wordAt(before, open - 1, "UNPIVOT") || (unpivotNullOptions() && open >= 3 &&
         wordAt(before, open - 3, "UNPIVOT") &&
         (wordAt(before, open - 2, "INCLUDE") || wordAt(before, open - 2, "EXCLUDE")) &&
         wordAt(before, open - 1, "NULLS")));
  }

  std::optional<std::size_t> unpivotNameList(std::size_t end) const {
    if (!end) return {};
    auto i = end - 1;
    if (ident(before[i])) return i;
    if (!unpivotNullOptions() || !isSymbol(before[i], ")")) return {};
    while (i > 1 && ident(before[i - 1])) {
      i -= 2;
      if (isSymbol(before[i], "(")) return i;
      if (!isSymbol(before[i], ",")) break;
    }
    return {};
  }

  bool unpivotHasFor(std::size_t forToken) const {
    const auto measures = unpivotNameList(forToken);
    return measures && *measures && unpivotOpenAt(*measures - 1);
  }

  bool unpivotHasIn(std::size_t inToken) const {
    const auto labels = unpivotNameList(inToken);
    return labels && *labels && wordAt(before, *labels - 1, "FOR") && unpivotHasFor(*labels - 1);
  }

  std::size_t unpivotInputDepth() {
    if ((!unpivotNullOptions() && !isDialectFamily(dialect, DialectFamily::SqlServer)) || before.size() < 6 ||
        parameterPrefix || !qualifier.empty() ||
        (!isSymbol(before.back(), "(") && !isSymbol(before.back(), ","))) return 0;
    const auto open = openColumnList();
    if (!open || !*open) return 0;
    if (wordAt(before, *open - 1, "IN") && unpivotHasIn(*open - 1)) return 2;
    if (!unpivotNullOptions() || wordAt(before, *open - 1, "AS")) return 0;
    const auto outer = openingParenthesis(*open);
    return outer && *outer && wordAt(before, *outer - 1, "IN") && unpivotHasIn(*outer - 1) ? 3 : 0;
  }
  PivotSite pivotCompletionSite();
  std::string pivotCompletionSuffix();
  bool namedWindowDefinition(std::size_t opening);

  std::optional<std::size_t> activeWindowOpening() {
    auto opening = openColumnList();
    while (opening && *opening) {
      if (wordAt(before, *opening - 1, "OVER") || namedWindowDefinition(*opening)) return opening;
      opening = openingParenthesis(*opening);
    }
    return {};
  }

  std::optional<std::size_t> windowCallEnd(std::size_t over) const {
    if (!over || !wordAt(before, over, "OVER")) return {};
    auto end = over - 1;
    if (end >= 2 && wordAt(before, end, "NULLS") &&
        (wordAt(before, end - 1, "IGNORE") || wordAt(before, end - 1, "RESPECT")))
      end -= 2;
    if (end >= 2 && (wordAt(before, end, "FIRST") || wordAt(before, end, "LAST")) &&
        wordAt(before, end - 1, "FROM"))
      end -= 2;
    if (!isSymbol(before[end], ")")) return {};
    return end;
  }

  WindowReference windowReferenceAtCursor() {
    if (parameterPrefix || !qualifier.empty() || before.size() < 2) return WindowReference::None;
    const auto end = before.size();
    if (windowCallEnd(end - 1)) return WindowReference::Direct;
    if (windowOpening && *windowOpening + 1 == end && *windowOpening &&
        (wordAt(before, *windowOpening - 1, "OVER") ||
         (sqlServerNamedWindowCompletion() && namedWindowDefinition(*windowOpening))))
      return WindowReference::Copy;
    return WindowReference::None;
  }
  std::string expressionSuffix();
  void findCaseFrames();

  std::vector<Token>::const_iterator nextCompletionToken() const {
    const auto start = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.end,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    return std::find_if(start, tokens.end(), [](const Token &token) { return token.kind != TokenKind::Comment; });
  }

  void advanceCompletionToken(std::vector<Token>::const_iterator &it) const {
    if (it != tokens.end()) ++it;
    while (it != tokens.end() && it->kind == TokenKind::Comment) ++it;
  }

  bool completionSymbolFollows(char symbol) const {
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End)
      return next->kind == TokenKind::Symbol && next->value.size() == 1 && next->value.front() == symbol;
    const auto at = skipHorizontal(result.replacement.end);
    return at < source.size() && source[at] == symbol;
  }

  bool openingParenthesisFollows() const { return completionSymbolFollows('('); }
  const char *qualifierSuffix() const { return followingDot ? "" : "."; }

  std::optional<std::size_t> distinctOnOpening() const {
    if ((!dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !dialectMatches(dialect, DialectCompletionTag::H2)) ||
        options.language.extension != SqlExtension::None) return {};
    const auto opening = openColumnList(true);
    return opening && *opening >= 3 && wordAt(before, *opening - 1, "ON") &&
        wordAt(before, *opening - 2, "DISTINCT") && wordAt(before, *opening - 3, "SELECT")
        ? opening : std::optional<std::size_t>{};
  }

  std::string distinctOnRecoverySuffix() const {
    if (!distinctOnOpening()) return {};
    const auto next = nextCompletionToken();
    if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
      return ") *";
    if (wordAt(tokens, std::size_t(next - tokens.begin()), "FROM"))
      return ") *";
    return {};
  }
  std::string caseRecoverySuffix() const;
  bool postgresOpenSubscriptTarget();
  std::string_view sqlServerOutputSuffix();

  bool distinguishSources(VisibleRelation &previous, VisibleRelation &next) const;
  bool locateDorisStruct(std::size_t probe);
  void scopes();
  std::size_t rowFunctionArgumentClosings();

  const ModelExpression &oracleMacroActual(const ModelStatement &query, ExprId id) const {
    return unwrapIdeNamedArgument(query, id);
  }
  void findOracleMacroOperand(const ModelStatement &query, std::size_t at);
  bool oracleMacroOperandGrammar();
  void cstScopeFallback(); void supplementCstScope(); bool classifyClauseFromCst();
  bool windowReferenceGrammar(); bool windowGrammar(); bool fetchGrammar();
  bool selectIntoGrammar();
  bool pgDiagnosticsGrammar();
  bool temporalGrammar();
  std::optional<std::size_t> openingParenthesis(std::size_t beforeEnd);
  std::optional<std::size_t> openColumnList() { return openingParenthesis(before.size()); }
  void excludeEarlierListColumns(std::size_t opening);
  bool conflictColumnGrammar();
  bool conflictAssignmentGrammar();
  bool openGaussDuplicateGrammar();
  bool conflictActionGrammar();
  bool postgresReturningGrammar();
  bool postgresIdentityOverrideGrammar();
  bool postgresCteTraversalGrammar();

  std::optional<std::size_t> hintListOpening(std::size_t end) {
    std::size_t depth = 0;
    while (end > 0) {
      if ((end & 63u) == 0) stop();
      --end;
      if (hintSymbol(end, ")")) ++depth;
      else if (hintSymbol(end, "(") && depth && --depth == 0) return end;
    }
    return {};
  }

  std::optional<std::size_t> mysqlIndexHintHeader(std::size_t end) const {
    if (end >= 2 && mysqlIndexHintWord(end - 1) && mysqlIndexHintMethod(end - 2)) return end - 2;
    if (end >= 4 && hintWord(end - 1, "JOIN") && hintWord(end - 2, "FOR") &&
        mysqlIndexHintWord(end - 3) && mysqlIndexHintMethod(end - 4)) return end - 4;
    if (end >= 5 && hintWord(end - 1, "BY") && mysqlIndexHintScoped(end - 2) && hintWord(end - 3, "FOR") &&
        mysqlIndexHintWord(end - 4) && mysqlIndexHintMethod(end - 5)) return end - 5;
    return {};
  }
  std::vector<std::string> hintedTableName(std::size_t end, StatementKind *site = nullptr);
  bool addTableIndexCompletions(const std::vector<std::string> &table,
                                const std::optional<std::size_t> &list,
                                const std::vector<std::string> &excluded = {});

  bool finishHintKeywords(std::vector<std::string> words) {
    if (quotedPrefix) return false;
    keywordChoices = std::move(words);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool sqlServerTableHintGrammar();
  bool tableIndexHintGrammar();
  bool sqliteMaintenanceGrammar();
  bool mysqlPartitionGrammar();
  bool indexColumnGrammar();
  bool constraintColumnGrammar();
  bool generatedValueSlot(const std::vector<std::string> &target, const std::string &name,
                          std::optional<std::size_t> ordinal = {});
  bool mysqlValuesSlot(const std::vector<std::string> &target, std::size_t at);
  bool writeColumnGrammar();
  bool outputIntoGrammar();
  bool referenceColumnGrammar();
  std::shared_ptr<const TableDefinition> sqlServerWriteTable() const;

  std::set<std::string> completionPrimaryKey(const TableDefinition &table) {
    std::set<std::string> fields;
    if (table.primaryKeyKnown) {
      for (const auto &field : table.primaryKey) {
        stop();
        fields.insert(columnKey(field));
      }
    }
    return fields;
  }

  struct ColumnBudget {
    Completer &owner;
    const std::string wanted;
    std::size_t inspected = 0, matched = 0;
    DirectMatchBudget direct;
    DirectMatchBudget spelling{1, 1};
    bool truncated = false;

    explicit ColumnBudget(Completer &c) : owner(c), wanted(c.parameterPrefix ? "" : fold(c.prefix)),
        direct{c.options.maxItems, c.options.maxItems} {}

    bool visit() {
      if ((inspected++ & 127u) == 0) owner.stop();
      const auto &options = owner.options;
      if (inspected <= options.maxCatalogEntries ||
          (!wanted.empty() && inspected <= options.language.limits.inferredColumns)) return true;
      owner.result.truncated = truncated = true;
      return false;
    }

    bool accept(const std::string &name, bool includeAliases = false) {
      if (wanted.empty()) return true;
      if (includeAliases && matched < owner.options.maxCatalogEntries) {
        ++matched;
        return true;
      }
      const auto score = nameMatch(name, wanted, true, false);
      if (!score) return false;
      if (++matched <= owner.options.maxCatalogEntries) return true;
      owner.result.truncated = truncated = true;
      if (direct.accept(score)) return true;
      return !owner.bindingPrefix.empty() && name.rfind(owner.bindingPrefix, 0) == 0 && spelling.accept(score);
    }
  };

  void targetColumns();
  bool alterTableGrammar();
  bool triggerRowGrammar();
  void dorisPolicyCandidates(InspectionKind kind, bool literal);
  bool dorisIndexPropertyGrammar();
  bool olapOutputKey();
  bool vendorTableGrammar();
  bool distributionGrammar();
  bool inspectionGrammar();
  bool loadableFunctionGrammar();
  bool mysqlViewHeaderGrammar();
  bool privilegeGrammar();
  bool objectGrammar();
  bool rowFunctionEndsAt(std::size_t end);
  bool rowOrdinalityGrammar();
  bool groupConcatGrammar();
  bool oracleListAggGrammar();

  bool sqlServerExactOrderedSetAt(std::size_t close) {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || close >= before.size() || !isSymbol(before[close], ")"))
      return false;
    const auto ordering = openingParenthesis(close);
    if (!ordering || *ordering < 3 || !wordAt(before, *ordering - 1, "GROUP") ||
        !wordAt(before, *ordering - 2, "WITHIN") || !isSymbol(before[*ordering - 3], ")"))
      return false;
    const auto arguments = openingParenthesis(*ordering - 3);
    return arguments && *arguments && before[*arguments - 1].kind == TokenKind::Word &&
        sqlServerExactPercentile(fold(before[*arguments - 1].value)) &&
        (*arguments < 2 || !isSymbol(before[*arguments - 2], "."));
  }
  bool orderedSetGrammar();
  bool unpivotHeaderGrammar();
  bool unpivotInputGrammar();
  bool pivotGrammar();

  std::optional<std::size_t> wildcardModifierStar(std::size_t modifier,
                                                  std::string_view other = {}) {
    if (modifier && isSymbol(before[modifier - 1], "*")) return modifier - 1;
    if (!modifier || other.empty() || !isSymbol(before[modifier - 1], ")")) return {};
    const auto opening = openingParenthesis(modifier - 1);
    if (opening && *opening >= 2 && wordAt(before, *opening - 1, other) &&
        isSymbol(before[*opening - 2], "*")) return *opening - 2;
    return {};
  }

  void locateDorisReplacement() {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || !qualifier.empty() ||
        before.empty() || !wordAt(before, before.size() - 1, "AS")) return;
    const auto open = openingParenthesis(before.size());
    if (!open || !*open || !wordAt(before, *open - 1, "REPLACE")) return;
    const auto star = wildcardModifierStar(*open - 1, "EXCEPT");
    if (!star) return;
    dorisReplacementOpening = open;
    dorisReplacementStar = star;
  }
  void locateWildcardExclusion();
  void dorisWildcardColumns(const std::vector<std::string> &starRelation);
  void locateDuckDbWildcard();
  std::string duckDbWildcardRecovery() const;
  bool duckDbColumnSelectorGrammar();
  bool duckDbWildcardGrammar();
  bool wildcardExclusionGrammar();
  void detectJsonOperatorSite();
  void jsonOperatorChoices();
  void resolveGenericRowCompletion();
  void dorisStructChoices();
  void clickHouseTupleChoices();
  bool clickHouseSettingsGrammar();
  bool predicateOperatorGrammar();
  bool selectContinuationGrammar(bool historicalAlias = false);
  bool dorisWildcardContinuation();
  AliasClause aliasClauseAtCursor();
  bool starRocksQualifyGrammar();
  bool caseGrammar();
  bool namedCallArgumentGrammar();
  bool executeModuleGrammar();
  bool anchoredDeclarationGrammar();
  bool mysqlHandlerGrammar();
  bool postgresJsonPredicateGrammar();
  bool postgresJsonGrammar();
  bool sqlServerMethodGrammar();
  bool sqlServerTriggerGrammar();
  bool sqlServerFullTextGrammar();
  bool tiDbAdvisorGrammar();
  bool tiDbExplainGrammar();
  bool tiDbSnapshotGrammar();
  bool oracleFlashbackGrammar();
  bool oraclePaginationGrammar();
  bool mySqlJsonMembershipGrammar();
  bool mySqlFullTextGrammar();
  bool mySqlJsonValueGrammar();
  bool mySqlFileOutputGrammar();
  bool mySqlLoadGrammar();
  bool postgresNotificationGrammar();
  bool sqlServerSetGrammar();

  void postgresParameters(bool set, bool system = false) {
    for (const std::string parameter : {"search_path", "application_name", "client_encoding", "datestyle", "enable_seqscan",
         "idle_in_transaction_session_timeout", "jit", "lock_timeout", "standard_conforming_strings", "statement_timeout", "work_mem"})
      add(parameter, parameter + (set ? " TO " : ""), "PostgreSQL run-time parameter", CompletionKind::Keyword, 142);
    if (featureStatus(dialect, options.language, SqlFeature::PolarDbSkipPartitionConstraintValidation) == FeatureStatus::Available) {
      const std::string parameter(polarSkipPartitionValidationParameter);
      add(parameter, parameter + (set ? " TO " : ""), "PolarDB partition constraint validation", CompletionKind::Keyword, 142);
    }
    if (!system)
      add("TIME ZONE", set ? "TIME ZONE " : "TIME ZONE", "PostgreSQL session time zone", CompletionKind::Keyword, 142);
  }
  bool postgresRoleGrammar();
  void oracleDatabaseLinkChoices();
  bool db2OrderGrammar();
  void dorisTypeSuggestions(std::size_t depth);
  bool dorisShowFunctionGrammar();
  void dorisIndexCandidates();
  bool dorisPolicyGrammar();
  bool dorisIndexMaintenanceGrammar();
  bool olapRefreshGrammar(bool star);
  bool olapNamespaceGrammar();
  bool olapNamespaceCandidates(bool catalogOnly, bool qualified, bool allowCatalog = true);
  void grammar();
  void endRoutineBlockCompletion(RoutineEnd end, bool afterEnd);
  void ifStatementCompletion();

  std::shared_ptr<const TableDefinition> definition(const VisibleRelation &relation) {
    if (relation.table.definition) return relation.table.definition;
    if (sqlServerTriggerBody() && !relation.table.pseudo && !relation.table.query &&
        sqlServerTriggerRowsetName(relation.table.name))
      return ideRoutineSqlServerTriggerSubject(routine);
    auto fallback = lookupDefinition(relation);
    return fallback ? std::make_shared<const TableDefinition>(std::move(*fallback)) : nullptr;
  }
  std::optional<TableDefinition> lookupDefinition(const VisibleRelation &relation);
  std::optional<JoinFields> joinFields(const ModelStatement &query, RelationId id,
                                       std::size_t &inspected, std::size_t depth = 0);
  void mergedJoinColumns(const std::set<std::string> &locals);
  void joinColumns();
  void clickHouseInterpolationColumns();

  template<class Enumerate>
  auto rankedNames(CompletionKind completion, Enumerate enumerate) {
    auto wanted = fold(prefix);
    if (parameterPrefix && !wanted.empty() && wanted.front() == '@') wanted.erase(0, 1);
    const bool fuzzy = fuzzyIdentifier(completion) && !parameterPrefix;
    const auto collect = [&](std::size_t count, DirectMatchBudget *direct) {
      return enumerate(count, [&](std::string_view candidate) {
        stop();
        if (wanted.empty()) return true;
        if (parameterPrefix && dialectMatches(dialect, DialectCompletionTag::SqlServer) && !candidate.empty() && candidate.front() == '@')
          candidate.remove_prefix(1);
        const auto score = nameMatch(candidate, wanted, fuzzy && !direct);
        return direct ? direct->accept(score) : score.has_value();
      });
    };
    auto hits = collect(options.maxCatalogEntries + 1, nullptr);
    if (hits.size() <= options.maxCatalogEntries) return hits;
    result.truncated = true;
    hits.resize(options.maxCatalogEntries);
    if (wanted.empty()) return hits;
    DirectMatchBudget budget{options.maxItems, options.maxItems};
    auto direct = collect(2 * options.maxItems, &budget);
    hits.insert(hits.end(), std::make_move_iterator(direct.begin()), std::make_move_iterator(direct.end()));
    return hits;
  }
  std::vector<std::string> rankedTableObjects(const std::vector<std::string> &table,
      CatalogObjectKind kind, const TableObjectNameFilter &eligible = {});
  void sqlServerStatisticsNames(const std::vector<std::string> &table) {
    for (const auto &statistic : rankedTableObjects(table, CatalogObjectKind::Statistic)) {
      stop();
      add(statistic, spelling(statistic, quotedPrefix), table.back() + " · statistics",
          CompletionKind::Statistic, 149);
    }
  }
  bool groupingAlias(ExprId root, bool groupKey,
                     const std::set<std::string> &partialSources);
  void exasolLocalAliases();
  void outputAliases();

  std::optional<ProceduralSymbolId> mySqlTransitionQualifier() const {
    if (qualifier.size() != 1) return {};
    const auto row = fold(qualifier.front());
    if (row == "NEW" || row == "OLD") return ideRoutineMySqlTriggerRow(routine, row == "NEW");
    return {};
  }
  bool matchesTablePath(const ModelTable &table, const std::string &alias,
                        const std::vector<std::string> &parts, std::size_t count) const;
  void columns();

  std::string relationPrefix(const VisibleRelation &relation, bool quoted = false) const {
    if (relation.owner.empty()) return {};
    if (relation.catalogOwner.empty()) return spelling(relation.owner, quoted) + ".";
    return spelling(relation.catalogOwner, quoted) + "." + spelling(relation.owner) + ".";
  }
  void relationAliases(const VisibleRelation *preferred, bool fullTextColumn);
  std::optional<CallQualifier> callQualifier() const;
  void callQualifiers(const CallQualifier &site);
  void routineOwners(const NameResolutionContext &lookup, const CallQualifier &site, bool procedure);
  bool completeExpressionQualifier();
  ProceduralScopeId visibleRoutineScope() const {
    return ideRoutineVisibleScopeAt(routine, cursor);
  }
  void oracleLocalTypeNames();
  void cursorNames(bool includeOracleVariables = false, bool includeImplicitFirebird = false,
                   bool requireStrongOracle = false, bool includeNamed = true);
  void routineRecordFields(ProceduralScopeId scope);
  bool mySqlSessionVariableSite() const;
  const std::vector<MySqlSetTarget> *mySqlSetAtCursor();
  void mySqlSessionVariables();
  std::string sqlServerVariableSpelling(SourceRange origin, const std::string &canonicalName) const;
  void variables(bool cursorOnly = false);

  bool includeSchemaGap(SourceRange &replacement) const {
    if (before.empty() || !isSymbol(before.back(), ".") || before.back().range.end != replacement.begin)
      return false;
    replacement.begin = before.back().range.begin;
    return true;
  }
  bool skipOracleMemberScan() const {
    return options.automatic && dialectMatches(dialect, DialectCompletionTag::Oracle) && expect == Expect::Expression &&
           qualifier.size() == 1 && catalog && !catalog->mayListOracleMembers(qualifier.front());
  }
  bool automaticOracleSource() const {
    if (!dialectMatches(dialect, DialectCompletionTag::Oracle) || options.language.extension != SqlExtension::None ||
        !options.automatic || expect != Expect::Relation || !qualifier.empty() ||
        names.schema.empty() || privilegeRelation) return false;
    if (nameSite.kind == NameCompletionKind::RowSource) return true;
    if (nameSite.kind != NameCompletionKind::None || before.empty()) return false;
    const auto last = before.size() - 1;
    return wordAt(before, last, "FROM") || wordAt(before, last, "JOIN") || isSymbol(before.back(), ",");
  }
  bool catalogQualifierMatches(const std::string &database, const std::string &schema) const;
  NameResolutionContext qualifiedCatalogContext() const;

  bool qualifiesCatalogName(const std::string &schema) const {
    return qualifier.empty() && !schema.empty() && !mysqlDatabaseQualifier() &&
        (key(schema) != key(names.schema) || nameSite.sqlServerSchemaBoundModule ||
         (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !quotedPrefix && prefix.find('.') != std::string::npos));
  }
  std::string catalogLabel(const std::string &schema, const std::string &name) const {
    return qualifiesCatalogName(schema) ? schema + "." + name : name;
  }
  std::vector<TableDefinition> matchingRelations(std::optional<ObjectKind> required,
                                                 std::set<std::string> &schemas);
  std::vector<std::string> namespaceNames(const NameResolutionContext &lookup, CatalogObjectKind kind,
                                          std::string_view alreadyOffered = {});

  bool relationQualifierSite() const {
    if (!followingDot || parameterPrefix || nameSite.informixRemoteRelation) return false;
    if (expect != Expect::Relation && !(dialectMatches(dialect, DialectCompletionTag::SqlServer) && expect == Expect::ExecuteModule) &&
        !(expect == Expect::CatalogObject && (objectKind == CatalogObjectKind::Table ||
          objectKind == CatalogObjectKind::View || objectKind == CatalogObjectKind::MaterializedView)))
      return false;
    return qualifier.empty() || (qualifier.size() == 1 &&
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino)));
  }
  void relationQualifiers();
  void projectionAliasSites();
  void relations();
  void catalogPrefixes();
  void sqlServerFunctionPrefixes();

  void trinoCatalogPrefixes() {
    if (!catalog) return;
    auto lookup = names;
    lookup.database.clear();
    for (const auto &name : namespaceNames(lookup, CatalogObjectKind::Database))
      add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Trino catalog", CompletionKind::Database, 65);
  }
  using ObjectLabel = std::function<std::optional<std::string>(
      const std::string &database, const std::string &schema, const std::string &name, const std::string &parent)>;
  std::vector<CatalogObjectDefinition> rankedObjects(const NameResolutionContext &, CatalogObjectKind,
                                                     CompletionKind, const ObjectLabel & = {});
  void objects(CatalogObjectKind kind, std::optional<bool> tableValued = {},
               const std::set<std::string> *oracleSourceNames = nullptr);
  void oracleSequenceValues();
  bool oracleCollectionMembers(Invocation site);
  bool db2OlapSite();
  void functions(Invocation site = Invocation::Expression);
  CompletionSiteKind currentSiteKind() const noexcept;
  bool runProviderStage(CompletionStage stage, std::set<std::string> *shadowed = nullptr);
  std::optional<ExpectedComparisonType> resolvePrecedingColumnType(std::size_t endIdx);
  std::optional<ExpectedComparisonType> expectedComparisonType();
  const CompletionCstContext &ensureCstContext();
  void grammarKeyword(const std::string &word, const char *detail, int priority);
  void keywords();
  void projectionSnippet();
  void groupingSnippet();
  void postgresDistanceSnippet();
  void snippets();
  void suggestStatementTerminator();

public:
  Completer(Dialect d, std::string text, std::size_t at,
            const CatalogSnapshot *c, NameResolutionContext context,
            CompletionOptions o, bool allowEmbedded = true, bool recover = true)
      : CompleterDialectState(d, std::move(text), at, c, std::move(context),
                              std::move(o), allowEmbedded, recover) {}
  CompletionResult run();
};

} // namespace quesail::sql::compiler::completion_detail
