#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <set>

namespace quesail::sql::compiler {
namespace {

std::optional<std::size_t> prevNonCommentIndex(const std::vector<Token> &list, std::size_t end) {
  while (end > 0) {
    --end;
    if (list[end].kind != TokenKind::Comment) return end;
  }
  return std::nullopt;
}

bool tokenWordEq(const std::vector<Token> &list,
                 std::size_t index,
                 std::string_view expectedUpper,
                 const CompletionSink &sink) {
  if (index >= list.size() || list[index].kind != TokenKind::Word) return false;
  return sink.foldIdentifier(list[index].value) == expectedUpper;
}

bool typeFamiliesCompatible(ValueType a, ValueType b) {
  if (a == ValueType::Unknown || b == ValueType::Unknown) return true;
  if (a == b) return true;
  const bool numA = a == ValueType::Integer || a == ValueType::Decimal;
  const bool numB = b == ValueType::Integer || b == ValueType::Decimal;
  return numA && numB;
}

std::string singularizeTableBase(std::string name, const CompletionSink &sink) {
  if (name.size() > 3 && sink.foldIdentifier(name.substr(name.size() - 3)) == "IES")
    return name.substr(0, name.size() - 3) + "y";
  if (name.size() > 2 && (name.back() == 's' || name.back() == 'S') &&
      name[name.size() - 2] != 's' && name[name.size() - 2] != 'S')
    name.pop_back();
  return name;
}

DialectCompletionSite toDialectSite(CompletionSiteKind kind) noexcept {
  switch (kind) {
  case CompletionSiteKind::Statement:
    return DialectCompletionSite::Statement;
  case CompletionSiteKind::Expression:
    return DialectCompletionSite::Expression;
  case CompletionSiteKind::Type:
    return DialectCompletionSite::Type;
  case CompletionSiteKind::CreateObject:
    return DialectCompletionSite::CreateObject;
  case CompletionSiteKind::QueryStart:
    return DialectCompletionSite::QueryStart;
  default:
    return DialectCompletionSite::None;
  }
}

CompletionKind toCompletionKind(DialectCompletionKind kind) noexcept {
  switch (kind) {
  case DialectCompletionKind::Keyword:
    return CompletionKind::Keyword;
  case DialectCompletionKind::Function:
    return CompletionKind::Function;
  case DialectCompletionKind::Type:
    return CompletionKind::Type;
  case DialectCompletionKind::Snippet:
    return CompletionKind::Snippet;
  }
  return CompletionKind::Keyword;
}

class DialectPluginCompletionProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "dialect_plugin_pack"; }
  CompletionStage stage() const override { return CompletionStage::DialectPack; }
  int priority() const override { return 100; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (ctx.quotedPrefix || ctx.parameterPrefix || (ctx.qualifier && !ctx.qualifier->empty()))
      return;
    const auto site = toDialectSite(ctx.siteKind);
    const auto emitEntries = [&](const std::vector<DialectCompletionEntry> &entries) {
      for (const auto &entry : entries) {
        if (entry.label.empty()) continue;
        if (entry.kind == DialectCompletionKind::Snippet && !ctx.snippetsEnabled) continue;
        if (entry.sites != DialectCompletionSite::Any) {
          if (site == DialectCompletionSite::None || !hasCompletionSite(entry.sites, site))
            continue;
        }
        const std::string insert = entry.insertText.empty() ? entry.label : entry.insertText;
        const char *detail = entry.detail.empty() ? "dialect plugin" : entry.detail.c_str();
        if (entry.kind == DialectCompletionKind::Keyword &&
            insert == entry.label &&
            entry.cursorOffset == std::string::npos &&
            entry.filterText.empty()) {
          sink.emitKeyword(entry.label, detail, entry.priority);
        } else {
          sink.emit(entry.label, insert, detail, toCompletionKind(entry.kind),
                    entry.priority, entry.cursorOffset, entry.selectionLength,
                    std::nullopt, entry.filterText);
        }
      }
    };

    // Built-in declarative keyword/type/createObject lists are consumed by
    // Completer::keywords() for exact expected-token priority bumping.
    // Emit structured built-in entries plus any registered DialectPlugin pack.
    emitEntries(builtinDialectCompletionPack(ctx.profile).entries);

    const auto pluginPack = DialectRegistry::instance().findCompletionPack(ctx.profile);
    if (!pluginPack) return;

    if (ctx.siteKind == CompletionSiteKind::Statement) {
      for (const auto &kw : pluginPack->statementKeywords) {
        const int prio = (kw == "SELECT" ? 180 : (kw == "CREATE" || kw == "RETURN" ? 140 : 120));
        sink.emitKeyword(kw, "dialect plugin keyword", prio);
      }
    } else if (ctx.siteKind == CompletionSiteKind::CreateObject) {
      for (const auto &kw : pluginPack->createObjectKeywords) {
        sink.emitKeyword(kw, "dialect plugin object", 120);
      }
    } else if (ctx.siteKind == CompletionSiteKind::Type) {
      const bool specializedCast =
          ctx.castTypeSlot && completionDialectTraits(ctx.profile).supportsSpecializedCastTypes;
      if (!specializedCast) {
        for (const auto &typeName : pluginPack->dataTypes) {
          sink.emit(typeName, typeName, "dialect plugin data type", CompletionKind::Type, 130);
        }
      }
    } else if (!ctx.insideCaseExpression &&
               (ctx.siteKind == CompletionSiteKind::Expression ||
                ctx.siteKind == CompletionSiteKind::QueryStart)) {
      for (const auto &kw : pluginPack->generalKeywords) {
        sink.emitKeyword(kw, "dialect plugin keyword", 120);
      }
    }

    emitEntries(pluginPack->entries);
  }
};

class CstScopeSymbolProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "cst_scope_symbols"; }
  CompletionStage stage() const override { return CompletionStage::ScopeSymbols; }
  int priority() const override { return 100; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (ctx.parameterPrefix || ctx.quotedPrefix || (ctx.qualifier && !ctx.qualifier->empty()) ||
        ctx.siteKind != CompletionSiteKind::Expression || ctx.source.size() > 32768 ||
        !ctx.cstContext) {
      return;
    }
    const auto &cstCtx = *ctx.cstContext;
    for (const auto &sym : cstCtx.visibleSymbols) {
      if (sym.kind != ScopeSymbolKind::Parameter &&
          sym.kind != ScopeSymbolKind::LocalVariable &&
          sym.kind != ScopeSymbolKind::Cursor) {
        continue;
      }
      if (sym.name.empty() || !sink.markShadowed(sym.name)) continue;
      std::string detail =
          sym.kind == ScopeSymbolKind::Parameter ? "routine parameter"
          : sym.kind == ScopeSymbolKind::Cursor ? "cursor"
                                                : "local variable";
      if (!sym.sqlTypeName.empty()) detail += " · " + sym.sqlTypeName;
      const auto ckind =
          sym.kind == ScopeSymbolKind::Parameter ? CompletionKind::RoutineParameter
          : sym.kind == ScopeSymbolKind::Cursor ? CompletionKind::Cursor
                                                : CompletionKind::Variable;
      const int prio = 140 + scoreExpectedTypeCompatibility(
                                 cstCtx.expectedType, cstCtx.expectedTypeFamily,
                                 sym.valueType, sym.typeFamily, ctx.prefix.empty());
      sink.emit(sym.name, sink.formatIdentifier(sym.name, false), std::move(detail), ckind, prio);
    }
  }
};

class JoinConditionCompletionProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "join_condition_hints"; }
  CompletionStage stage() const override { return CompletionStage::JoinHints; }
  int priority() const override { return 100; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (ctx.siteKind != CompletionSiteKind::Expression ||
        (ctx.qualifier && !ctx.qualifier->empty()) ||
        ctx.parameterPrefix || ctx.quotedPrefix ||
        !ctx.beforeTokens || !ctx.cstContext) {
      return;
    }
    const auto &before = *ctx.beforeTokens;
    const auto lastOpt = prevNonCommentIndex(before, before.size());
    if (!lastOpt) return;
    const bool atOn = tokenWordEq(before, *lastOpt, "ON", sink);
    const bool atConjunction = tokenWordEq(before, *lastOpt, "AND", sink) ||
                               tokenWordEq(before, *lastOpt, "OR", sink);
    if (!atOn && !atConjunction) return;

    const auto &cstCtx = *ctx.cstContext;
    if (cstCtx.clause != CstClauseKind::JoinCondition) return;

    std::set<std::string> emittedExprs;
    const auto emitJoinExpr = [&](const std::string &expr, const std::string &detail, int prio) {
      if (!emittedExprs.insert(sink.foldIdentifier(expr)).second) return;
      sink.emit(expr, expr, detail, CompletionKind::Snippet, prio);
    };

    for (const auto &hint : cstCtx.joinHints) {
      const std::string expr = sink.formatIdentifier(hint.leftAlias, false) + "." +
                               sink.formatIdentifier(hint.leftColumn, false) + " = " +
                               sink.formatIdentifier(hint.rightAlias, false) + "." +
                               sink.formatIdentifier(hint.rightColumn, false);
      const std::string detail = hint.constraintName.empty() ? "suggested join condition"
                                                             : ("FK: " + hint.constraintName);
      emitJoinExpr(expr, detail, hint.inferred ? 168 : 205);
    }

    if (!ctx.visibleRelations || ctx.visibleRelations->size() < 2) return;

    std::vector<const CompletionVisibleRelation *> depth0;
    std::set<std::string> seenRels;
    for (const auto &rel : *ctx.visibleRelations) {
      if (rel.depth != 0) continue;
      const std::string base = rel.alias.empty()
                                   ? (!rel.tableName.empty() ? rel.tableName.back() : std::string{})
                                   : rel.alias;
      const std::string tag = rel.prefix + sink.foldIdentifier(base);
      if (tag.empty() || !seenRels.insert(tag).second) continue;
      depth0.push_back(&rel);
    }
    if (depth0.size() < 2) return;

    auto colRef = [&](const CompletionVisibleRelation &rel, const std::string &col) -> std::string {
      if (rel.alias.empty()) return sink.formatIdentifier(col, false);
      return rel.prefix + sink.formatIdentifier(rel.alias, false) + "." +
             sink.formatIdentifier(col, false);
    };
    auto tableNameOf = [](const CompletionVisibleRelation &rel,
                          const std::shared_ptr<const TableDefinition> &def) -> std::string {
      if (def && !def->name.empty()) return def->name;
      if (!rel.tableName.empty()) return rel.tableName.back();
      return rel.alias;
    };
    auto tableSchemaOf = [](const CompletionVisibleRelation &rel,
                            const std::shared_ptr<const TableDefinition> &def) -> std::string {
      if (def && !def->schema.empty()) return def->schema;
      if (rel.tableName.size() >= 2) return rel.tableName[rel.tableName.size() - 2];
      return rel.owner;
    };
    auto hasColumn = [&](const TableDefinition *def, const std::string &name) -> const ColumnDefinition * {
      if (!def) return nullptr;
      const auto k = sink.foldIdentifier(name);
      for (const auto &c : def->columns) {
        if (sink.foldIdentifier(c.name) == k) return &c;
      }
      return nullptr;
    };
    auto preferRightFirst = [&](const CompletionVisibleRelation &lhs,
                                const CompletionVisibleRelation &rhs) -> bool {
      if (ctx.prefix.empty()) return false;
      const auto wanted = sink.foldIdentifier(ctx.prefix);
      return sink.foldIdentifier(rhs.alias).rfind(wanted, 0) == 0 &&
             sink.foldIdentifier(lhs.alias).rfind(wanted, 0) != 0;
    };
    auto formatFk = [&](const CompletionVisibleRelation &ownerRel,
                        const std::vector<std::string> &ownerCols,
                        const CompletionVisibleRelation &targetRel,
                        const std::vector<std::string> &targetCols,
                        bool ownerFirst) -> std::string {
      std::string expr;
      for (std::size_t i = 0; i < ownerCols.size(); ++i) {
        if (i > 0) expr += " AND ";
        const std::string a = colRef(ownerRel, ownerCols[i]);
        const std::string b = colRef(targetRel, targetCols[i]);
        expr += ownerFirst ? (a + " = " + b) : (b + " = " + a);
      }
      return expr;
    };

    const std::size_t rhsIdx = depth0.size() - 1;
    std::set<std::pair<std::size_t, std::size_t>> fkMatchedPairs;
    auto tryFkDirection = [&](std::size_t idxA, std::size_t idxB) {
      const auto &relA = *depth0[idxA];
      const auto &defA = relA.definition;
      const auto &relB = *depth0[idxB];
      const auto &defB = relB.definition;
      if (!defA || defA->foreignKeys.empty()) return;
      const std::string nameB = tableNameOf(relB, defB);
      const std::string schemaB = tableSchemaOf(relB, defB);
      for (const auto &fk : defA->foreignKeys) {
        if (fk.columns.empty() || fk.columns.size() != fk.refColumns.size()) continue;
        if (sink.foldIdentifier(fk.refTable) != sink.foldIdentifier(nameB)) continue;
        if (!fk.refSchema.empty() && !schemaB.empty() &&
            sink.foldIdentifier(fk.refSchema) != sink.foldIdentifier(schemaB)) {
          continue;
        }
        bool allExist = true;
        for (std::size_t c = 0; c < fk.columns.size(); ++c) {
          if (!hasColumn(defA.get(), fk.columns[c]) ||
              (defB && !hasColumn(defB.get(), fk.refColumns[c]))) {
            allExist = false;
            break;
          }
        }
        if (!allExist) continue;
        const bool aFirst = !preferRightFirst(relA, relB);
        const std::string expr = formatFk(relA, fk.columns, relB, fk.refColumns, aFirst);
        const std::string detail = fk.name.empty() ? std::string("FK join condition")
                                                   : ("FK: " + fk.name);
        emitJoinExpr(expr, detail, 210);
        fkMatchedPairs.insert({std::min(idxA, idxB), std::max(idxA, idxB)});
      }
    };

    for (std::size_t i = rhsIdx; i > 0;) {
      --i;
      tryFkDirection(rhsIdx, i);
      tryFkDirection(i, rhsIdx);
    }
    if (atConjunction) {
      for (std::size_t i = 0; i < rhsIdx; ++i) {
        for (std::size_t j = i + 1; j < rhsIdx; ++j) {
          tryFkDirection(i, j);
          tryFkDirection(j, i);
        }
      }
    }

    auto primaryColumn = [&](const TableDefinition *def) -> std::string {
      if (!def) return {};
      if (def->primaryKeyKnown && def->primaryKey.size() == 1) return def->primaryKey.front();
      if (const auto *idCol = hasColumn(def, "id")) return idCol->name;
      return {};
    };

    const auto &relRhs = *depth0[rhsIdx];
    const auto &defRhs = relRhs.definition;
    for (std::size_t i = rhsIdx; i > 0;) {
      --i;
      if (fkMatchedPairs.count({i, rhsIdx})) continue;
      const auto &relLhs = *depth0[i];
      const auto &defLhs = relLhs.definition;
      if (!defLhs || !defRhs) continue;

      auto tryPkToFkName = [&](const CompletionVisibleRelation &pkRel,
                               const TableDefinition &pkDef,
                               const CompletionVisibleRelation &fkRel,
                               const TableDefinition &fkDef) {
        const std::string pk = primaryColumn(&pkDef);
        if (pk.empty()) return false;
        const std::string baseName = tableNameOf(pkRel, {});
        const std::string sing = singularizeTableBase(baseName, sink);
        const auto *pkCol = hasColumn(&pkDef, pk);
        std::vector<std::string> candidates{baseName + "_id"};
        if (sing != baseName) candidates.push_back(sing + "_id");
        if (sink.foldIdentifier(pk) != "ID") {
          candidates.push_back(baseName + "_" + pk);
          if (sing != baseName) candidates.push_back(sing + "_" + pk);
        }
        for (const auto &cand : candidates) {
          if (const auto *fkCol = hasColumn(&fkDef, cand)) {
            if (pkCol && !typeFamiliesCompatible(pkCol->type, fkCol->type)) continue;
            const bool pkFirst = !preferRightFirst(pkRel, fkRel);
            const std::string expr = pkFirst
                ? colRef(pkRel, pkCol ? pkCol->name : pk) + " = " + colRef(fkRel, fkCol->name)
                : colRef(fkRel, fkCol->name) + " = " + colRef(pkRel, pkCol ? pkCol->name : pk);
            emitJoinExpr(expr, "suggested join condition", 175);
            return true;
          }
        }
        return false;
      };

      bool matched = tryPkToFkName(relLhs, *defLhs, relRhs, *defRhs);
      matched = tryPkToFkName(relRhs, *defRhs, relLhs, *defLhs) || matched;
      if (!matched) {
        for (const auto &colA : defLhs->columns) {
          const auto fkName = sink.foldIdentifier(colA.name);
          if (fkName.size() <= 3 || fkName.compare(fkName.size() - 3, 3, "_ID") != 0) continue;
          if (const auto *colB = hasColumn(defRhs.get(), colA.name)) {
            if (!typeFamiliesCompatible(colA.type, colB->type)) continue;
            emitJoinExpr(colRef(relLhs, colA.name) + " = " + colRef(relRhs, colB->name),
                         "suggested join condition", 170);
          }
        }
      }
    }
  }
};

class LikeWildcardSnippetProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "like_wildcard_snippet"; }
  CompletionStage stage() const override { return CompletionStage::Snippets; }
  int priority() const override { return 100; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (!ctx.snippetsEnabled || ctx.quotedPrefix || ctx.parameterPrefix ||
        (ctx.qualifier && !ctx.qualifier->empty()) ||
        ctx.siteKind != CompletionSiteKind::Expression ||
        !ctx.beforeTokens || !ctx.tokens) {
      return;
    }
    const auto &before = *ctx.beforeTokens;
    const auto &tokens = *ctx.tokens;
    for (std::size_t idx = before.size(); idx > 0; --idx) {
      if (before[idx - 1].kind == TokenKind::Comment) continue;
      if (before[idx - 1].kind == TokenKind::Word) {
        const auto kw = sink.foldIdentifier(before[idx - 1].value);
        if (kw == "LIKE" || kw == "ILIKE") {
          const auto next = std::find_if(tokens.begin(), tokens.end(), [&](const Token &t) {
            return t.range.begin >= ctx.replacement.end &&
                   t.kind != TokenKind::Comment && t.kind != TokenKind::End;
          });
          const bool literalFollows = next != tokens.end() &&
              (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
          if (!literalFollows) {
            const char q = ctx.spec ? ctx.spec->preferredStringLiteralQuote : '\'';
            const std::string tpl = std::string(1, q) + "%%" + q;
            sink.emit(tpl, tpl, "LIKE pattern wildcard", CompletionKind::Snippet, 168, 2);
          }
        }
      }
      break;
    }
  }
};

class GrammarHookProvider final : public ICompletionProvider {
public:
  GrammarHookProvider(std::string_view id,
                      CompletionStage stage,
                      int priority,
                      CompletionGrammarHook hook)
      : id_(id), stage_(stage), priority_(priority), hook_(hook) {}

  std::string_view id() const override { return id_; }
  CompletionStage stage() const override { return stage_; }
  int priority() const override { return priority_; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    (void)ctx;
    if (sink.invokeGrammarHook(hook_)) {
      sink.claim();
    }
  }

private:
  std::string_view id_;
  CompletionStage stage_;
  int priority_;
  CompletionGrammarHook hook_;
};

} // namespace

void registerBuiltInCompletionProviders(CompletionProviderRegistry &registry) {
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "early_site_router", CompletionStage::EarlySite, 100, CompletionGrammarHook::EarlySite));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "dialect_column_wildcard", CompletionStage::ClauseGrammar, 300,
      CompletionGrammarHook::DialectColumnWildcard));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "object_ddl", CompletionStage::ClauseGrammar, 200, CompletionGrammarHook::ObjectDdl));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "row_ordinality", CompletionStage::ClauseGrammar, 100, CompletionGrammarHook::RowOrdinality));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "predicate_operator", CompletionStage::PredicateOperator, 100,
      CompletionGrammarHook::PredicateOperator));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "select_continuation", CompletionStage::TailContinuation, 200,
      CompletionGrammarHook::SelectContinuation));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "additive_tail_probe", CompletionStage::TailContinuation, 100,
      CompletionGrammarHook::AdditiveTailProbe));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "cst_clause_router", CompletionStage::CstClause, 100,
      CompletionGrammarHook::CstClauseRouter));
  registry.registerProvider(std::make_shared<GrammarHookProvider>(
      "dialect_keyword_hints", CompletionStage::DialectKeyword, 100,
      CompletionGrammarHook::DialectKeyword));
  registry.registerProvider(std::make_shared<DialectPluginCompletionProvider>());
  registry.registerProvider(std::make_shared<CstScopeSymbolProvider>());
  registerProceduralLocalSymbolProvider(registry);
  registry.registerProvider(std::make_shared<JoinConditionCompletionProvider>());
  registry.registerProvider(std::make_shared<LikeWildcardSnippetProvider>());
}

} // namespace quesail::sql::compiler
