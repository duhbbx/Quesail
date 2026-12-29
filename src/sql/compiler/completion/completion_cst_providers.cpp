#include "completion_internal.hpp"
#include "completion_cst_context.hpp"
#include "completion_scoring.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"

namespace quesail::sql::compiler::completion_detail {
namespace {

std::optional<std::size_t> prevNonCommentIndex(const std::vector<Token> &list, std::size_t end) {
  while (end > 0) {
    --end;
    if (list[end].kind != TokenKind::Comment)
      return end;
  }
  return std::nullopt;
}

bool isComparisonOp(const Token &tok) {
  return tok.kind == TokenKind::Symbol &&
         (tok.value == "=" || tok.value == "<>" || tok.value == "!=" ||
          tok.value == "<" || tok.value == "<=" || tok.value == ">" || tok.value == ">=");
}

const std::shared_ptr<const cst::GreenNode> &pickCachedCst(const CompletionOptions &opts) noexcept {
  return opts.cachedCstRoot ? opts.cachedCstRoot : opts.cachedCst;
}

void shiftRanges(CompletionResult &res, std::size_t delta) {
  if (delta == 0) return;
  auto shift = [delta](SourceRange &r) {
    r.begin += delta;
    r.end += delta;
  };
  shift(res.replacement);
  for (auto &item : res.items) shift(item.replacement);
  for (auto &diag : res.diagnostics) shift(diag.range);
  for (auto &site : res.projectionAliasSites) shift(site);
}

bool looksLikeJoinOnClause(std::string_view sql, std::size_t cursor) {
  const std::size_t end = std::min(cursor, sql.size());
  const std::size_t start = end > 512 ? end - 512 : 0;
  std::string up;
  up.reserve(end - start);
  for (std::size_t i = start; i < end; ++i) {
    const unsigned char c = static_cast<unsigned char>(sql[i]);
    up.push_back(static_cast<char>(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c));
  }
  const auto onPos = up.rfind("ON");
  if (onPos == std::string::npos) return false;
  const auto isWord = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
  };
  if (onPos > 0 && isWord(up[onPos - 1])) return false;
  if (onPos + 2 < up.size() && isWord(up[onPos + 2])) return false;
  const auto joinPos = up.rfind("JOIN", onPos);
  if (joinPos == std::string::npos) return false;
  if (joinPos > 0 && isWord(up[joinPos - 1])) return false;
  if (joinPos + 4 < up.size() && isWord(up[joinPos + 4])) return false;
  return true;
}

std::string_view currentTypedPrefix(std::string_view sql, std::size_t cursor) noexcept {
  const std::size_t end = std::min(cursor, sql.size());
  std::size_t start = end;
  while (start > 0 && wordByte(static_cast<unsigned char>(sql[start - 1]))) --start;
  return sql.substr(start, end - start);
}

void hydrateRelationBindings(const std::vector<CstRelationBinding> &bindings,
                             const CatalogSnapshot *catalog,
                             const NameResolutionContext &names,
                             std::vector<CompletionVisibleRelation> &out) {
  out.clear();
  out.reserve(bindings.size());
  for (const auto &b : bindings) {
    CompletionVisibleRelation rel;
    rel.alias = b.alias;
    rel.tableName = b.tableName;
    rel.depth = 0;
    if (catalog && !b.tableName.empty() && !b.isCte) {
      if (auto found = catalog->findTable(names, b.tableName)) {
        rel.definition = std::make_shared<TableDefinition>(std::move(*found));
      }
    }
    out.push_back(std::move(rel));
  }
}

void mergeCstContextIntoScope(const CstCursorContext &cstMeta,
                              CompletionCstContext &out) {
  if (!cstMeta.valid) return;
  if (out.clause == CstClauseKind::Unknown) {
    const auto mapped = toScopeClauseKind(
        cstMeta.enclosingClause != CompletionCstSyntaxContext::Unknown
            ? cstMeta.enclosingClause
            : cstMeta.kind);
    if (mapped != CstClauseKind::Unknown) out.clause = mapped;
  }
  if (out.qualifier.empty() && !cstMeta.qualifier.empty()) {
    out.qualifier = cstMeta.qualifier;
  }
  if (out.comparisonColumn.empty() && !cstMeta.comparisonColumn.empty()) {
    out.comparisonColumn = cstMeta.comparisonColumn;
    out.comparisonQualifier = cstMeta.comparisonQualifier;
  }
  if (out.callName.empty() && !cstMeta.callName.empty()) {
    out.callName = cstMeta.callName;
    out.callArgIndex = cstMeta.callArgIndex;
  }
}

} // namespace

CompletionResult runCompleteSqlWithCstFastPath(Dialect d,
                                               std::string source,
                                               std::size_t cursor,
                                               const CatalogSnapshot *catalog,
                                               NameResolutionContext names,
                                               CompletionOptions options) {
  const auto &cachedRoot = pickCachedCst(options);
  std::size_t sliceOffset = 0;
  std::shared_ptr<const cst::GreenNode> activeRoot = cachedRoot;
  std::string activeSource;
  if (cachedRoot) {
    const std::string_view cachedSrcView =
        options.cachedCstRoot ? std::string_view{} : std::string_view(options.cachedCstSource);
    const auto slice = trySliceReadOnlyScriptFromCst(cachedRoot, cursor, source, cachedSrcView);
    if (slice.valid && slice.statementGreen) {
      sliceOffset = slice.range.begin;
      activeSource = source.substr(slice.range.begin, slice.range.end - slice.range.begin);
      activeRoot = slice.statementGreen;
      auto sliceOpts = options;
      sliceOpts.cachedCst = slice.statementGreen;
      sliceOpts.cachedCstSource = activeSource;
      sliceOpts.cachedCstRoot = slice.statementGreen;
      CompletionResult res = Completer(d, activeSource, cursor - sliceOffset,
                                       catalog, names, std::move(sliceOpts)).run();
      shiftRanges(res, sliceOffset);
      // Apply smart contextual scoring directly from the cached statement CST.
      if (!res.items.empty() && activeRoot) {
        const auto cstMeta = classifyCompletionCstContext(activeRoot, cursor - sliceOffset, activeSource);
        std::vector<CompletionVisibleRelation> rels;
        hydrateRelationBindings(cstMeta.relations, catalog, names, rels);
        CompletionScoringContext sc;
        sc.syntaxContext = cstMeta.kind;
        sc.enclosingClause = cstMeta.enclosingClause;
        sc.prefix = currentTypedPrefix(activeSource, cursor - sliceOffset);
        sc.qualifier = cstMeta.qualifier;
        sc.comparisonColumn = cstMeta.comparisonColumn;
        sc.comparisonQualifier = cstMeta.comparisonQualifier;
        sc.visibleRelations = rels.empty() ? nullptr : &rels;
        sc.recentUsage = options.recentUsage.empty() ? nullptr : &options.recentUsage;
        sc.isJoinCondition = (cstMeta.enclosingClause == CompletionCstSyntaxContext::JoinOn ||
                              cstMeta.kind == CompletionCstSyntaxContext::JoinOn);
        sc.typeRankingAlreadyApplied = true;
        applySmartCompletionScoring(sc, res.items);
        std::stable_sort(res.items.begin(), res.items.end(), betterCandidate);
      }
      return res;
    }
    if (options.cachedCstRoot && options.cachedCstSource.empty() &&
        cachedCstCoversCursor(cachedRoot, cursor, source)) {
      options.cachedCst = cachedRoot;
      options.cachedCstSource = source;
    }
  }

  CompletionResult res = Completer(d, source, cursor, catalog, names, options).run();
  if (!res.items.empty()) {
    CstCursorContext cstMeta;
    const bool haveCached = activeRoot && cachedCstCoversCursor(
        activeRoot, cursor, source, options.cachedCstRoot ? std::string_view{} : std::string_view(options.cachedCstSource));
    if (haveCached) {
      cstMeta = classifyCompletionCstContext(activeRoot, cursor, source);
    } else if (looksLikeJoinOnClause(source, cursor) && source.size() <= 32768) {
      const auto parsedCst = cst::parseSqlCst(d, source, options.language);
      if (parsedCst.green) cstMeta = classifyCompletionCstContext(parsedCst.green, cursor, source);
    }
    if (cstMeta.valid &&
        (cstMeta.kind == CompletionCstSyntaxContext::JoinOn ||
         cstMeta.enclosingClause == CompletionCstSyntaxContext::JoinOn ||
         cstMeta.kind == CompletionCstSyntaxContext::QualifiedMember ||
         !cstMeta.comparisonColumn.empty())) {
      std::vector<CompletionVisibleRelation> rels;
      hydrateRelationBindings(cstMeta.relations, catalog, names, rels);
      CompletionScoringContext sc;
      sc.syntaxContext = cstMeta.kind;
      sc.enclosingClause = cstMeta.enclosingClause;
      sc.prefix = currentTypedPrefix(source, cursor);
      sc.qualifier = cstMeta.qualifier;
      sc.comparisonColumn = cstMeta.comparisonColumn;
      sc.comparisonQualifier = cstMeta.comparisonQualifier;
      sc.visibleRelations = rels.empty() ? nullptr : &rels;
      sc.recentUsage = options.recentUsage.empty() ? nullptr : &options.recentUsage;
      sc.isJoinCondition = (cstMeta.enclosingClause == CompletionCstSyntaxContext::JoinOn ||
                            cstMeta.kind == CompletionCstSyntaxContext::JoinOn);
      sc.typeRankingAlreadyApplied = true;
      applySmartCompletionScoring(sc, res.items);
      std::stable_sort(res.items.begin(), res.items.end(), betterCandidate);
    }
  }
  return res;
}

const CompletionCstContext &Completer::ensureCstContext() {
  if (!cstContext_) {
    const std::size_t relCursor = cursor >= base ? cursor - base : cursor;
    // Single-parse reuse: when the main completer already compiled a usable
    // ModelProgram for the same document slice, pass it (plus any host-cached
    // lossless Green CST matching the exact text) to ScopeResolver.
    const auto &cachedRoot = pickCachedCst(options);
    const std::string_view cachedSrc =
        options.cachedCstRoot ? std::string_view{} : std::string_view(options.cachedCstSource);
    const bool hasCachedCst =
        cachedRoot && cachedCstCoversCursor(cachedRoot, cursor, source, cachedSrc);
    if (base == 0 && parsed && parsed->syntaxValid && !parsed->model.empty() && source.size() <= 32768) {
      CompletionPreparsedHint hint{parsed.get(), base, relCursor,
                                   hasCachedCst ? cachedRoot : nullptr,
                                   hasCachedCst ? std::string_view(source) : std::string_view{}};
      cstContext_ = analyzeCompletionContext(
          dialect, source, cursor, catalog, names, options.language, &hint);
    } else if (source.size() <= 32768) {
      CompletionPreparsedHint hint{nullptr, 0, cursor,
                                   hasCachedCst ? cachedRoot : nullptr,
                                   hasCachedCst ? std::string_view(source) : std::string_view{}};
      cstContext_ = analyzeCompletionContext(
          dialect, source, cursor, catalog, names, options.language, hasCachedCst ? &hint : nullptr);
    } else if (code.size() <= 32768) {
      CompletionPreparsedHint hint{parsed.get(), base, relCursor, {}, {}};
      const CompletionPreparsedHint *hintPtr =
          (parsed && parsed->syntaxValid && !parsed->model.empty()) ? &hint : nullptr;
      cstContext_ = analyzeCompletionContext(
          dialect, code, relCursor, catalog, names, options.language, hintPtr);
    } else {
      cstContext_.emplace();
    }
    if (hasCachedCst) {
      const auto cstMeta = classifyCompletionCstContext(cachedRoot, cursor, source);
      mergeCstContextIntoScope(cstMeta, *cstContext_);
      cstContext_->reusedCachedCst = true;
    }
    if (options.enableTrace && cstContext_->reusedCachedCst) {
      result.providerTrace.push_back({"cst_cache", "scope", true});
    }
  }
  return *cstContext_;
}

void Completer::cstScopeFallback() {
  stop();
  const auto &cstCtx = ensureCstContext();
  partialOrderOrGroupClause = cstCtx.partialOrderOrGroupClause;
  if (cstCtx.setFinalOrderBy) return;
  partialSelectExpression = cstCtx.partialSelectExpression;

  for (const auto &cteName : cstCtx.visibleCtes) {
    if (!cteName.empty() && std::find(ctes.begin(), ctes.end(), cteName) == ctes.end())
      ctes.push_back(cteName);
  }
  for (const auto &rel : cstCtx.visibleRelations) {
    stop();
    ModelTable table;
    table.name = rel.tableName;
    table.definition = rel.definition;
    if (!rel.oracleDatabaseLink.empty()) {
      table.oracleDatabaseLink =
          OracleDatabaseLinkReference{rel.oracleDatabaseLink, rel.oracleDatabaseLinkRange};
    }
    if (!rel.alias.empty() &&
        (table.name.empty() || relationKey(rel.alias) != relationKey(table.name.back()))) {
      table.alias = rel.alias;
    }
    std::string alias = !rel.alias.empty()
        ? rel.alias
        : (!table.name.empty() ? table.name.back() : std::string{});
    if (alias.empty() || alias == marker) continue;
    const auto previous = std::find_if(visible.begin(), visible.end(), [&](const auto &relation) {
      return relationKey(relation.alias) == relationKey(alias);
    });
    VisibleRelation next{std::move(alias), std::move(table), false, rel.depth};
    if (previous == visible.end() || distinguishSources(*previous, next))
      visible.push_back(std::move(next));
  }
  if (cstCtx.resolvedFromAstOrCst && (!visible.empty() || !ctes.empty()))
    result.parsedScope = true;
}

void Completer::supplementCstScope() {
  if (source.size() > 32768) return;
  stop();
  const auto &cstCtx = ensureCstContext();
  if (!cstCtx.resolvedFromAstOrCst && !cstCtx.insideRoutine) return;
  // Non-destructively fill CTEs missed by partial recovery.
  for (const auto &cteName : cstCtx.visibleCtes) {
    if (!cteName.empty() && std::find(ctes.begin(), ctes.end(), cteName) == ctes.end())
      ctes.push_back(cteName);
  }
  // Inside procedural bodies, supplement missing inner query tables resolved
  // by ScopeResolver's multi-line DML body extractor.
  if (!cstCtx.insideRoutine) return;
  for (const auto &rel : cstCtx.visibleRelations) {
    stop();
    if (rel.depth != 0) continue;
    std::string alias = rel.alias;
    if (alias.empty() && !rel.tableName.empty()) alias = rel.tableName.back();
    if (alias.empty()) continue;
    const auto shortName = relationKey(alias);
    const bool exists = std::any_of(visible.begin(), visible.end(), [&](const VisibleRelation &entry) {
      return entry.depth == 0 && relationKey(entry.alias) == shortName;
    });
    if (exists) continue;
    ModelTable table;
    table.name = rel.tableName;
    table.definition = rel.definition;
    if (!rel.oracleDatabaseLink.empty())
      table.oracleDatabaseLink =
          OracleDatabaseLinkReference{rel.oracleDatabaseLink, rel.oracleDatabaseLinkRange};
    if (!rel.alias.empty() &&
        (table.name.empty() || relationKey(rel.alias) != relationKey(table.name.back())))
      table.alias = rel.alias;
    visible.push_back({std::move(alias), std::move(table), false, 0});
  }
}

auto Completer::expectedComparisonType() -> std::optional<ExpectedComparisonType> {
  if (expect != Expect::Expression || before.empty()) return std::nullopt;
  const auto &cstCtx = ensureCstContext();
  if (cstCtx.expectedType != ValueType::Unknown || cstCtx.expectedTypeFamily != TypeFamily::Unknown)
    return ExpectedComparisonType{cstCtx.expectedType, cstCtx.expectedTypeFamily, false};
  const auto opIdxOpt = prevNonCommentIndex(before, before.size());
  if (!opIdxOpt) return std::nullopt;
  std::size_t opIdx = *opIdxOpt;
  std::size_t lhsEnd = opIdx;
  bool matchedOp = isComparisonOp(before[opIdx]);
  if (!matchedOp && isSymbol(before[opIdx], "(")) {
    if (const auto inIdx = prevNonCommentIndex(before, opIdx)) {
      if (wordAt(before, *inIdx, "IN")) {
        matchedOp = true;
        lhsEnd = *inIdx;
      }
    }
  }
  if (!matchedOp) return std::nullopt;
  return resolvePrecedingColumnType(lhsEnd);
}

CompletionSiteKind Completer::currentSiteKind() const noexcept {
  switch (expect) {
  case Expect::Expression: return CompletionSiteKind::Expression;
  case Expect::Statement: return CompletionSiteKind::Statement;
  case Expect::QueryStart: return CompletionSiteKind::QueryStart;
  case Expect::Relation: return CompletionSiteKind::Relation;
  case Expect::CreateObject: return CompletionSiteKind::CreateObject;
  case Expect::Type: return CompletionSiteKind::Type;
  case Expect::ColumnList:
  case Expect::OutputColumn:
  case Expect::CursorUpdateColumn:
  case Expect::JoinedUpdateColumn: return CompletionSiteKind::Column;
  case Expect::JoinColumn: return CompletionSiteKind::JoinColumn;
  case Expect::WriteColumn:
  case Expect::ReferenceColumn: return CompletionSiteKind::WriteColumn;
  case Expect::Procedure:
  case Expect::ExecuteModule:
  case Expect::TriggerFunction:
  case Expect::RoutineObject: return CompletionSiteKind::Procedure;
  case Expect::CatalogObject: return CompletionSiteKind::CatalogObject;
  case Expect::FixedKeywords:
  case Expect::SelectContinuation: return CompletionSiteKind::FixedKeywords;
  case Expect::PredicateOperator: return CompletionSiteKind::PredicateOperator;
  case Expect::VariableTarget: return CompletionSiteKind::VariableTarget;
  case Expect::ScalarVariable: return CompletionSiteKind::ScalarVariable;
  case Expect::InspectionKeyword: return CompletionSiteKind::InspectionKeyword;
  default: return CompletionSiteKind::Unknown;
  }
}

bool Completer::runProviderStage(CompletionStage stage, std::set<std::string> *shadowed) {
  class CompleterSink final : public CompletionSink {
  public:
    CompleterSink(Completer &owner, std::set<std::string> *shadowedSet)
        : owner_(owner), shadowed_(shadowedSet) {}
    std::string formatIdentifier(const std::string &name, bool forceQuote) const override {
      return owner_.spelling(name, forceQuote);
    }
    std::string foldIdentifier(std::string_view name) const override {
      return fold(std::string(name));
    }
    bool markShadowed(const std::string &name) override {
      return shadowed_ ? shadowed_->insert(owner_.key(name)).second : true;
    }
    bool invokeGrammarHook(CompletionGrammarHook hook) override {
      switch (hook) {
      case CompletionGrammarHook::EarlySite:
        return false;
      case CompletionGrammarHook::DialectColumnWildcard:
        return owner_.duckDbColumnSelectorGrammar() || owner_.duckDbWildcardGrammar() ||
               owner_.wildcardExclusionGrammar() || owner_.dorisWildcardContinuation() ||
               owner_.starRocksQualifyGrammar();
      case CompletionGrammarHook::ObjectDdl:
        return owner_.objectGrammar();
      case CompletionGrammarHook::RowOrdinality:
        return owner_.rowOrdinalityGrammar();
      case CompletionGrammarHook::PredicateOperator:
        return owner_.predicateOperatorGrammar();
      case CompletionGrammarHook::SelectContinuation:
        if (!owner_.selectContinuationGrammar()) return false;
        if (!owner_.nameSite.additiveTailKeywords.empty() && !owner_.quotedPrefix &&
            !owner_.parameterPrefix && owner_.qualifier.empty()) {
          const auto typed = fold(owner_.prefix);
          for (const auto &kw : owner_.nameSite.additiveTailKeywords) {
            if (!typed.empty() && kw.rfind(typed, 0) != 0) continue;
            if (std::find(owner_.keywordChoices.begin(), owner_.keywordChoices.end(), kw) ==
                owner_.keywordChoices.end()) {
              owner_.keywordChoices.push_back(kw);
            }
          }
        }
        return true;
      case CompletionGrammarHook::AdditiveTailProbe: {
        if (owner_.nameSite.additiveTailKeywords.empty() || owner_.quotedPrefix ||
            owner_.parameterPrefix || !owner_.qualifier.empty()) {
          return false;
        }
        const auto typed = fold(owner_.prefix);
        std::vector<std::string> matched;
        for (const auto &kw : owner_.nameSite.additiveTailKeywords) {
          if (typed.empty() || kw.rfind(typed, 0) == 0) matched.push_back(kw);
        }
        if (matched.empty()) return false;
        owner_.keywordChoices = std::move(matched);
        owner_.punctuationCompletion = owner_.nameSite.keywordPunctuation;
        owner_.expect = Expect::FixedKeywords;
        return true;
      }
      case CompletionGrammarHook::CstClauseRouter:
        return owner_.classifyClauseFromCst();
      case CompletionGrammarHook::DialectKeyword:
        return false;
      }
      return false;
    }
    void checkBudget() const override { owner_.stop(); }
  protected:
    void doEmit(std::string label, std::string insertText, std::string detail,
                CompletionKind kind, int priority, std::size_t cursorOffset,
                std::size_t selectionLength, std::optional<SourceRange> replacement,
                std::string_view filterText, std::string_view comment) override {
      owner_.add(std::move(label), std::move(insertText), std::move(detail), kind,
                 priority, cursorOffset, selectionLength,
                 replacement ? *replacement : owner_.result.replacement,
                 filterText, comment);
    }
    void doEmitKeyword(const std::string &word, const char *detail, int priority) override {
      owner_.grammarKeyword(word, detail, priority);
    }
  private:
    Completer &owner_;
    std::set<std::string> *shadowed_;
  };

  const DialectProfile profile{dialect, options.language.extension};
  const CompletionCstContext *cstPtr = nullptr;
  if (stage == CompletionStage::ScopeSymbols || stage == CompletionStage::JoinHints ||
      stage == CompletionStage::PreDispatch || stage == CompletionStage::EarlySite ||
      stage == CompletionStage::CstClause || stage == CompletionStage::Fallback) {
    if (source.size() <= 32768) cstPtr = &ensureCstContext();
  }
  std::vector<CompletionVisibleRelation> relSnapshot;
  if (stage == CompletionStage::JoinHints || stage == CompletionStage::PreDispatch ||
      stage == CompletionStage::Fallback) {
    relSnapshot.reserve(visible.size());
    for (const auto &rel : visible) {
      relSnapshot.push_back(CompletionVisibleRelation{
          rel.alias, rel.table.name, rel.owner, relationPrefix(rel),
          rel.depth, definition(rel)});
    }
  }
  CompletionContext ctx;
  ctx.dialect = dialect;
  ctx.profile = profile;
  ctx.spec = &dialectSpecFor(profile);
  ctx.source = source;
  ctx.cursor = cursor;
  ctx.replacement = result.replacement;
  ctx.prefix = prefix;
  ctx.quotedPrefix = quotedPrefix;
  ctx.parameterPrefix = parameterPrefix;
  ctx.insideRoutine = routineHeader;
  ctx.insideCaseExpression = !caseFrames.empty();
  ctx.castTypeSlot = castTypeSlot;
  ctx.automatic = options.automatic;
  ctx.snippetsEnabled = options.snippets;
  ctx.keywordCase = options.keywordCase;
  ctx.siteKind = currentSiteKind();
  ctx.clause = cstPtr ? cstPtr->clause : CstClauseKind::Unknown;
  ctx.qualifier = &qualifier;
  ctx.tokens = &tokens;
  ctx.beforeTokens = &before;
  ctx.cstContext = cstPtr;
  ctx.visibleCtes = &ctes;
  ctx.visibleRelations = relSnapshot.empty() ? nullptr : &relSnapshot;
  ctx.catalog = catalog;
  ctx.names = &names;
  ctx.options = &options;

  CompleterSink sink(*this, shadowed);
  CompletionProviderRegistry::instance().runStage(
      stage, ctx, sink, options.enableTrace ? &result.providerTrace : nullptr);
  return sink.isClaimed();
}

bool Completer::classifyClauseFromCst() {
  if (before.empty() || source.size() > 32768) return false;
  const auto last = fold(before.back().value);
  const std::string previous =
      before.size() > 1 ? fold(before[before.size() - 2].value) : "";
  // Leave explicit DDL/routine/statement boundaries to specialized handlers.
  if (last == "CREATE" || (last == "REPLACE" && previous == "OR") ||
      last == "CALL" || last == "EXEC" || last == "EXECUTE" ||
      last == "INTO" || last == "REFERENCES" || last == "TABLE" ||
      last == "VIEW" || last == "UPDATE" || last == "FROM" ||
      last == "JOIN" || last == "APPLY" || last == "(" || last == ";" ||
      last == "DECLARE" || (last == "SET" && routineHeader)) {
    return false;
  }
  const auto &cstCtx = ensureCstContext();
  if (!cstCtx.resolvedFromAstOrCst && !cstCtx.insideRoutine)
    return false;
  // Query DialectSpec from quesail_sql_ir layer to respect dialect-specific clause rules.
  const auto &spec = dialectSpecFor({dialect, options.language.extension});
  (void)spec;
  if (last == ".") {
    if (cstCtx.clause == CstClauseKind::FromClause) {
      expect = Expect::Relation;
      return true;
    }
    return false;
  }
  if (last == ",") {
    if (cstCtx.clause == CstClauseKind::FromClause) {
      expect = Expect::Relation;
      return true;
    }
    if (cstCtx.clause == CstClauseKind::SelectList ||
        cstCtx.clause == CstClauseKind::GroupByClause ||
        cstCtx.clause == CstClauseKind::OrderByClause ||
        cstCtx.clause == CstClauseKind::UpdateSet ||
        cstCtx.clause == CstClauseKind::CallArgument) {
      expect = Expect::Expression;
      return true;
    }
  }
  if (cstCtx.clause == CstClauseKind::JoinCondition &&
      (last == "ON" || last == "AND" || last == "OR")) {
    expect = Expect::Expression;
    return true;
  }
  return false;
}

} // namespace quesail::sql::compiler::completion_detail
