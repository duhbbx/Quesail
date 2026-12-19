#include "completion_internal.hpp"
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

bool typeFamiliesCompatible(ValueType a, ValueType b) {
  if (a == ValueType::Unknown || b == ValueType::Unknown) return true;
  if (a == b) return true;
  const bool numA = a == ValueType::Integer || a == ValueType::Decimal;
  const bool numB = b == ValueType::Integer || b == ValueType::Decimal;
  return numA && numB;
}

std::string singularizeTableBase(std::string name) {
  if (name.size() > 3 && fold(name.substr(name.size() - 3)) == "IES")
    return name.substr(0, name.size() - 3) + "y";
  if (name.size() > 2 && (name.back() == 's' || name.back() == 'S') &&
      name[name.size() - 2] != 's' && name[name.size() - 2] != 'S')
    name.pop_back();
  return name;
}

} // namespace

const CompletionCstContext &Completer::ensureCstContext() {
  if (!cstContext_) {
    const std::size_t relCursor = cursor >= base ? cursor - base : cursor;
    // Single-parse reuse: when the main completer already compiled a usable
    // ModelProgram for the same document slice, pass it (plus any host-cached
    // lossless Green CST matching the exact text) to ScopeResolver.
    const bool hasCachedCst =
        options.cachedCst && options.cachedCstSource == source;
    if (base == 0 && parsed && parsed->syntaxValid && !parsed->model.empty() && source.size() <= 32768) {
      CompletionPreparsedHint hint{parsed.get(), base, relCursor,
                                   hasCachedCst ? options.cachedCst : nullptr,
                                   hasCachedCst ? std::string_view(options.cachedCstSource) : std::string_view{}};
      cstContext_ = analyzeCompletionContext(
          dialect, source, cursor, catalog, names, options.language, &hint);
    } else if (source.size() <= 32768) {
      CompletionPreparsedHint hint{nullptr, 0, cursor,
                                   hasCachedCst ? options.cachedCst : nullptr,
                                   hasCachedCst ? std::string_view(options.cachedCstSource) : std::string_view{}};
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

void Completer::suggestJoinOnConditions() {
  if (expect != Expect::Expression || !qualifier.empty() || parameterPrefix || quotedPrefix) return;
  const auto lastOpt = prevNonCommentIndex(before, before.size());
  if (!lastOpt) return;
  const bool atOn = wordAt(before, *lastOpt, "ON");
  const bool atConjunction = wordAt(before, *lastOpt, "AND") || wordAt(before, *lastOpt, "OR");
  if (!atOn && !atConjunction) return;

  const auto &cstCtx = ensureCstContext();
  if (cstCtx.clause != CstClauseKind::JoinCondition) return;

  std::set<std::string> emittedExprs;
  const auto emitJoinExpr = [&](const std::string &expr, const std::string &detail, int prio) {
    if (!emittedExprs.insert(fold(expr)).second) return;
    add(expr, expr, detail, CompletionKind::Snippet, prio);
  };

  for (const auto &hint : cstCtx.joinHints) {
    const std::string expr = spelling(hint.leftAlias, false) + "." + spelling(hint.leftColumn, false) +
                             " = " + spelling(hint.rightAlias, false) + "." + spelling(hint.rightColumn, false);
    const std::string detail = hint.constraintName.empty() ? "suggested join condition"
                                                           : ("FK: " + hint.constraintName);
    emitJoinExpr(expr, detail, hint.inferred ? 168 : 205);
  }

  struct RelEntry {
    const VisibleRelation *rel;
    std::shared_ptr<const TableDefinition> def;
  };
  std::vector<RelEntry> depth0;
  std::set<std::string> seenRels;
  for (const auto &rel : visible) {
    if (rel.depth != 0) continue;
    const std::string tag = relationPrefix(rel) +
                            relationKey(rel.alias.empty() ? (!rel.table.name.empty() ? rel.table.name.back() : "") : rel.alias);
    if (tag.empty() || !seenRels.insert(tag).second) continue;
    depth0.push_back(RelEntry{&rel, definition(rel)});
  }
  if (depth0.size() < 2) return;

  auto colRef = [&](const VisibleRelation &rel, const std::string &col) -> std::string {
    if (rel.alias.empty()) return spelling(col, false);
    return relationPrefix(rel) + spelling(rel.alias, false) + "." + spelling(col, false);
  };
  auto tableNameOf = [](const VisibleRelation &rel, const std::shared_ptr<const TableDefinition> &def) -> std::string {
    if (def && !def->name.empty()) return def->name;
    if (!rel.table.name.empty()) return rel.table.name.back();
    return rel.alias;
  };
  auto tableSchemaOf = [](const VisibleRelation &rel, const std::shared_ptr<const TableDefinition> &def) -> std::string {
    if (def && !def->schema.empty()) return def->schema;
    if (rel.table.name.size() >= 2) return rel.table.name[rel.table.name.size() - 2];
    return rel.owner;
  };
  auto hasColumn = [&](const TableDefinition *def, const std::string &name) -> const ColumnDefinition * {
    if (!def) return nullptr;
    const auto k = columnKey(name);
    for (const auto &c : def->columns)
      if (columnKey(c.name) == k) return &c;
    return nullptr;
  };
  auto preferRightFirst = [&](const VisibleRelation &lhs, const VisibleRelation &rhs) -> bool {
    if (prefix.empty()) return false;
    const auto wanted = fold(prefix);
    return fold(rhs.alias).rfind(wanted, 0) == 0 && fold(lhs.alias).rfind(wanted, 0) != 0;
  };
  auto formatFk = [&](const VisibleRelation &ownerRel, const std::vector<std::string> &ownerCols,
                      const VisibleRelation &targetRel, const std::vector<std::string> &targetCols,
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
    const auto &relA = *depth0[idxA].rel;
    const auto &defA = depth0[idxA].def;
    const auto &relB = *depth0[idxB].rel;
    const auto &defB = depth0[idxB].def;
    if (!defA || defA->foreignKeys.empty()) return;
    const std::string nameB = tableNameOf(relB, defB);
    const std::string schemaB = tableSchemaOf(relB, defB);
    for (const auto &fk : defA->foreignKeys) {
      if (fk.columns.empty() || fk.columns.size() != fk.refColumns.size()) continue;
      if (relationKey(fk.refTable) != relationKey(nameB)) continue;
      if (!fk.refSchema.empty() && !schemaB.empty() && relationKey(fk.refSchema) != relationKey(schemaB))
        continue;
      bool allExist = true;
      for (std::size_t c = 0; c < fk.columns.size(); ++c) {
        if (!hasColumn(defA.get(), fk.columns[c]) || (defB && !hasColumn(defB.get(), fk.refColumns[c]))) {
          allExist = false;
          break;
        }
      }
      if (!allExist) continue;
      const bool aFirst = !preferRightFirst(relA, relB);
      const std::string expr = formatFk(relA, fk.columns, relB, fk.refColumns, aFirst);
      const std::string detail = fk.name.empty() ? std::string("FK join condition") : ("FK: " + fk.name);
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
    for (std::size_t i = 0; i < rhsIdx; ++i)
      for (std::size_t j = i + 1; j < rhsIdx; ++j) {
        tryFkDirection(i, j);
        tryFkDirection(j, i);
      }
  }

  auto primaryColumn = [&](const TableDefinition *def) -> std::string {
    if (!def) return {};
    if (def->primaryKeyKnown && def->primaryKey.size() == 1) return def->primaryKey.front();
    if (const auto *idCol = hasColumn(def, "id")) return idCol->name;
    return {};
  };

  const auto &relRhs = *depth0[rhsIdx].rel;
  const auto &defRhs = depth0[rhsIdx].def;
  for (std::size_t i = rhsIdx; i > 0;) {
    --i;
    if (fkMatchedPairs.count({i, rhsIdx})) continue;
    const auto &relLhs = *depth0[i].rel;
    const auto &defLhs = depth0[i].def;
    if (!defLhs || !defRhs) continue;

    auto tryPkToFkName = [&](const VisibleRelation &pkRel, const TableDefinition &pkDef,
                             const VisibleRelation &fkRel, const TableDefinition &fkDef) {
      const std::string pk = primaryColumn(&pkDef);
      if (pk.empty()) return false;
      const std::string baseName = tableNameOf(pkRel, {});
      const std::string sing = singularizeTableBase(baseName);
      const auto *pkCol = hasColumn(&pkDef, pk);
      std::vector<std::string> candidates{baseName + "_id"};
      if (sing != baseName) candidates.push_back(sing + "_id");
      if (columnKey(pk) != "id") {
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
        const auto fkName = fold(colA.name);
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

void Completer::emitCstRoutineAndProjectionSymbols(std::set<std::string> &shadowed) {
  if (parameterPrefix || quotedPrefix || !qualifier.empty() ||
      expect != Expect::Expression || source.size() > 32768)
    return;
  const auto &cstCtx = ensureCstContext();
  for (const auto &sym : cstCtx.visibleSymbols) {
    if (sym.kind != ScopeSymbolKind::Parameter && sym.kind != ScopeSymbolKind::LocalVariable &&
        sym.kind != ScopeSymbolKind::Cursor)
      continue;
    if (sym.name.empty() || !shadowed.insert(key(sym.name)).second) continue;
    std::string detail =
        sym.kind == ScopeSymbolKind::Parameter ? "routine parameter"
        : sym.kind == ScopeSymbolKind::Cursor ? "cursor"
                                              : "local variable";
    if (!sym.sqlTypeName.empty()) detail += " · " + sym.sqlTypeName;
    const auto ckind =
        sym.kind == ScopeSymbolKind::Parameter ? CompletionKind::RoutineParameter
        : sym.kind == ScopeSymbolKind::Cursor ? CompletionKind::Cursor
                                              : CompletionKind::Variable;
    int prio = 140 + scoreExpectedTypeCompatibility(
                         cstCtx.expectedType, cstCtx.expectedTypeFamily,
                         sym.valueType, sym.typeFamily, prefix.empty());
    add(sym.name, spelling(sym.name, quotedPrefix), std::move(detail), ckind, prio);
  }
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
