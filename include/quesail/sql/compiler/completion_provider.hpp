// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class CompletionStage : std::uint8_t {
  PreDispatch,
  EarlySite,
  ClauseGrammar,
  PredicateOperator,
  TailContinuation,
  CstClause,
  ScopeSymbols,
  ScopeSymbol = ScopeSymbols,
  JoinHints,
  DialectKeyword,
  DialectPack,
  Snippets,
  Fallback
};

enum class CompletionGrammarHook : std::uint8_t {
  EarlySite,
  DialectColumnWildcard,
  ObjectDdl,
  RowOrdinality,
  PredicateOperator,
  SelectContinuation,
  AdditiveTailProbe,
  CstClauseRouter,
  DialectKeyword
};

enum class CompletionSiteKind : std::uint8_t {
  Unknown,
  Expression,
  Statement,
  QueryStart,
  Relation,
  CreateObject,
  Type,
  Column,
  JoinColumn,
  WriteColumn,
  Procedure,
  CatalogObject,
  FixedKeywords,
  PredicateOperator,
  VariableTarget,
  ScalarVariable,
  InspectionKeyword
};

struct CompletionVisibleRelation {
  std::string alias;
  std::vector<std::string> tableName;
  std::string owner;
  std::string prefix;
  std::size_t depth = 0;
  std::shared_ptr<const TableDefinition> definition;
};

struct CompletionContext {
  Dialect dialect{};
  DialectProfile profile{};
  const DialectSpec *spec = nullptr;
  std::string_view source;
  std::size_t cursor = 0;
  SourceRange replacement{};
  std::string_view prefix;
  bool quotedPrefix = false;
  bool parameterPrefix = false;
  bool insideRoutine = false;
  bool insideCaseExpression = false;
  bool castTypeSlot = false;
  bool aliasKeywordsOnly = false;
  bool automatic = false;
  bool snippetsEnabled = true;
  KeywordCase keywordCase = KeywordCase::Upper;
  CompletionSiteKind siteKind = CompletionSiteKind::Unknown;
  CstClauseKind clause = CstClauseKind::Unknown;
  const std::vector<std::string> *qualifier = nullptr;
  const std::vector<Token> *tokens = nullptr;
  const std::vector<Token> *beforeTokens = nullptr;
  const CompletionCstContext *cstContext = nullptr;
  const std::vector<std::string> *visibleCtes = nullptr;
  const std::vector<CompletionVisibleRelation> *visibleRelations = nullptr;
  const CatalogSnapshot *catalog = nullptr;
  const NameResolutionContext *names = nullptr;
  const CompletionOptions *options = nullptr;
};

class CompletionSink {
public:
  virtual ~CompletionSink() = default;

  void emit(std::string label,
            std::string insertText,
            std::string detail,
            CompletionKind kind,
            int priority,
            std::size_t cursorOffset = std::string::npos,
            std::size_t selectionLength = 0,
            std::optional<SourceRange> replacement = std::nullopt,
            std::string_view filterText = {},
            std::string_view comment = {}) {
    ++emitted_;
    doEmit(std::move(label), std::move(insertText), std::move(detail), kind,
           priority, cursorOffset, selectionLength, replacement, filterText,
           comment);
  }

  void emitKeyword(const std::string &word, const char *detail, int priority) {
    ++emitted_;
    doEmitKeyword(word, detail, priority);
  }

  virtual std::string formatIdentifier(const std::string &name,
                                       bool forceQuote = false) const = 0;
  virtual std::string foldIdentifier(std::string_view name) const = 0;
  virtual bool markShadowed(const std::string &name) {
    (void)name;
    return true;
  }
  virtual bool invokeGrammarHook(CompletionGrammarHook hook) {
    (void)hook;
    return false;
  }
  virtual void checkBudget() const {}

  void claim() noexcept { claimed_ = true; }
  bool isClaimed() const noexcept { return claimed_; }
  std::size_t emittedCount() const noexcept { return emitted_; }
  void resetEmittedCount() noexcept { emitted_ = 0; }

protected:
  virtual void doEmit(std::string label,
                      std::string insertText,
                      std::string detail,
                      CompletionKind kind,
                      int priority,
                      std::size_t cursorOffset,
                      std::size_t selectionLength,
                      std::optional<SourceRange> replacement,
                      std::string_view filterText,
                      std::string_view comment) = 0;
  virtual void doEmitKeyword(const std::string &word,
                             const char *detail,
                             int priority) = 0;

private:
  std::size_t emitted_ = 0;
  bool claimed_ = false;
};

class ICompletionProvider {
public:
  virtual ~ICompletionProvider() = default;
  virtual std::string_view id() const = 0;
  virtual CompletionStage stage() const = 0;
  virtual int priority() const { return 0; }
  virtual void provide(const CompletionContext &ctx,
                       CompletionSink &sink) const = 0;
};

class CompletionProviderRegistry {
public:
  static CompletionProviderRegistry &instance();

  bool registerProvider(std::shared_ptr<const ICompletionProvider> provider);
  bool unregisterProvider(std::string_view id);
  std::vector<std::string> registeredProviderIds() const;

  bool runStage(CompletionStage stage,
                const CompletionContext &ctx,
                CompletionSink &sink,
                std::vector<CompletionProviderTrace> *trace = nullptr) const;

  static std::string_view stageName(CompletionStage stage) noexcept;

  struct ExpectedTypeHint {
    ValueType valueType = ValueType::Unknown;
    TypeFamily typeFamily = TypeFamily::Unknown;
    std::string reason;
    bool strictNumeric = false;
    bool booleanContext = false;
    bool stringContext = false;
    bool temporalContext = false;
    int argIndex = -1;

    bool hasHint() const noexcept {
      return valueType != ValueType::Unknown ||
             typeFamily != TypeFamily::Unknown ||
             strictNumeric || booleanContext || stringContext || temporalContext;
    }
  };

  ExpectedTypeHint inferExpectedType(const CompletionContext &ctx) const;
  void rankCandidates(const ExpectedTypeHint &hint,
                      std::vector<CompletionItem> &items,
                      std::string_view prefix = {}) const;

private:
  CompletionProviderRegistry() = default;

  struct Entry {
    std::string id;
    CompletionStage stage;
    int priority;
    std::shared_ptr<const ICompletionProvider> provider;
  };

  mutable std::mutex mutex_;
  std::vector<Entry> providers_;
};

using ExpectedTypeHint = CompletionProviderRegistry::ExpectedTypeHint;

struct ProceduralLocalSymbol {
  std::string name;
  std::string sqlTypeName;
  ValueType valueType = ValueType::Unknown;
  TypeFamily typeFamily = TypeFamily::Unknown;
  CompletionKind kind = CompletionKind::Variable;
  bool isParameter = false;
  bool isOutput = false;
  bool isCursor = false;
  bool isIterator = false;
};

ExpectedTypeHint inferExpectedCompletionType(const CompletionContext &ctx);
void applyExpectedTypeRanking(const ExpectedTypeHint &hint,
                              std::vector<CompletionItem> &items,
                              std::string_view prefix = {});
std::vector<ProceduralLocalSymbol> extractProceduralLocalSymbols(
    const CompletionContext &ctx);
void registerProceduralLocalSymbolProvider(CompletionProviderRegistry &registry);

} // namespace quesail::sql::compiler
