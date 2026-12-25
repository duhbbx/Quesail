// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <set>

namespace quesail::sql::compiler::cst_model_detail {

namespace {

bool tableMatchesQualifier(const ModelTable &t,
                           const std::vector<std::string> &nameParts,
                           bool isSqlite) {
  if (nameParts.size() < 2) return true;
  const std::string &qual = nameParts[nameParts.size() - 2];
  const std::string &schemaQual = nameParts.size() >= 3 ? nameParts[nameParts.size() - 3] : std::string{};
  const std::string_view eff = !t.alias.empty()
                                   ? std::string_view(t.alias)
                                   : (!t.name.empty() ? std::string_view(t.name.back()) : std::string_view{});
  if (eff.empty()) return false;
  const bool tableHit = isSqlite ? eqUpper(eff, upperCopy(qual))
                                 : (eff == qual || eqUpper(eff, upperCopy(qual)));
  if (!tableHit) return false;
  if (!schemaQual.empty()) {
    if (!t.alias.empty()) return false;
    if (t.name.size() >= 2) {
      const std::string &tblSchema = t.name[t.name.size() - 2];
      return eqUpper(tblSchema, upperCopy(schemaQual));
    }
    if (t.definition && !t.definition->schema.empty()) {
      return eqUpper(t.definition->schema, upperCopy(schemaQual));
    }
    return false;
  }
  return true;
}

std::set<std::string> coalescedUsingColumns(const ModelStatement &q) {
  std::set<std::string> cols;
  for (const auto &rel : q.relations) {
    for (const auto &u : rel.usingColumns) {
      cols.insert(upperCopy(u));
    }
  }
  return cols;
}

bool isNiladicBuiltinValue(std::string_view name) noexcept {
  return eqUpper(name, "CURRENT_TIMESTAMP") || eqUpper(name, "CURRENT_DATE") ||
         eqUpper(name, "CURRENT_TIME") || eqUpper(name, "LOCALTIME") ||
         eqUpper(name, "LOCALTIMESTAMP") || eqUpper(name, "CURRENT_USER") ||
         eqUpper(name, "SESSION_USER") || eqUpper(name, "USER") ||
         eqUpper(name, "CURRENT_ROLE") || eqUpper(name, "CURRENT_CATALOG") ||
         eqUpper(name, "CURRENT_SCHEMA") || eqUpper(name, "SYSDATE");
}

} // namespace

void ModelLoweringCtx::bindColumnName(ModelStatement &q,
                                      ModelExpression &e,
                                      const std::vector<ScopeFrame> &outerFrames) const {
  if (e.name.empty()) return;
  const auto &spec = dialectSpecFor(dialect);
  const bool isSqlite = spec.isFamily(DialectFamily::Sqlite);
  const bool isPostgres = spec.canonicalName == "postgresql";
  const bool isMySql = spec.canonicalName == "mysql" || spec.canonicalName == "mariadb" ||
                       spec.canonicalName == "tidb" || spec.canonicalName == "oceanbase";
  const bool isSqlServer = spec.canonicalName == "sqlserver";
  const bool isOracle = spec.canonicalName == "oracle";
  const bool isSnowflake = spec.canonicalName == "snowflake";
  const bool isH2 = spec.canonicalName == "h2";
  const bool isDb2 = spec.canonicalName == "db2";
  const bool isFirebird = spec.canonicalName == "firebird";
  const bool foldsUpper = dialectParserTraits(dialect).unquotedIdentFoldsUpper;
  const bool strictScope = isSqlite || isPostgres || isMySql || isSqlServer ||
                           isOracle || isSnowflake || isH2 || isDb2 || isFirebird;

  if (isPostgres) {
    for (std::size_t i = 0; i < e.name.size(); ++i) {
      const bool quotedPart = i < e.nameQuoted.size() && e.nameQuoted[i];
      if (!quotedPart) {
        for (char &ch : e.name[i]) {
          if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        }
      }
    }
    if (e.kind == ModelExprKind::Name) e.value = e.name.back();
  }
  if (foldsUpper) {
    for (std::size_t i = 0; i < e.name.size(); ++i) {
      const bool quotedPart = i < e.nameQuoted.size() && e.nameQuoted[i];
      if (!quotedPart) e.name[i] = upperCopy(e.name[i]);
    }
    if (e.kind == ModelExprKind::Name) e.value = e.name.back();
  }

  if (e.kind == ModelExprKind::Star) {
    if (!strictScope || e.name.empty()) return;
    std::vector<std::string> qualParts = e.name;
    qualParts.emplace_back("*");
    std::size_t matches = 0;
    for (const auto &t : q.tables) {
      if (tableMatchesQualifier(t, qualParts, isSqlite)) ++matches;
    }
    if (matches == 0) {
      for (auto it = outerFrames.rbegin(); it != outerFrames.rend(); ++it) {
        for (const auto &t : it->tables) {
          if (tableMatchesQualifier(t, qualParts, isSqlite)) ++matches;
        }
      }
    }
    if (matches == 0) {
      diagnostics.push_back({DiagnosticCode::UnknownColumn,
                             e.origin,
                             "unknown qualifier: " + e.name.back(),
                             {},
                             {}});
    } else if (matches > 1 && isPostgres) {
      diagnostics.push_back({DiagnosticCode::AmbiguousColumn,
                             e.origin,
                             "ambiguous qualifier: " + e.name.back(),
                             {},
                             {}});
    }
    return;
  }

  const std::string &colName = e.name.back();
  const bool qualified = e.name.size() >= 2;

  auto colMatches = [&](std::string_view a, std::string_view b) -> bool {
    if (a == b) return true;
    if (catalog && catalog->columnNameEquals(a, b)) return true;
    return eqUpper(a, upperCopy(b));
  };

  auto usingCols = strictScope ? coalescedUsingColumns(q) : std::set<std::string>{};

  enum class FrameOutcome { NoMatch, Bound, Ambiguous };
  auto tryFrame = [&](QueryId scopeId,
                      const std::vector<ModelTable> &tables,
                      bool isCurrentFrame,
                      bool &outSawQualifier) -> FrameOutcome {
    std::optional<ColumnBinding> found;
    std::optional<ColumnBinding> exactFound;
    std::size_t qualMatches = 0;
    std::size_t colMatchCount = 0;
    std::size_t exactMatchCount = 0;
    std::size_t firstUsingMatchTable = std::size_t(-1);
    const std::string upperCol = upperCopy(colName);
    const bool isUsingCol = isCurrentFrame && usingCols.count(upperCol) > 0;

    for (std::size_t ti = 0; ti < tables.size(); ++ti) {
      const auto &t = tables[ti];
      if (!qualified && t.pseudo) continue;
      if (qualified) {
        if (!tableMatchesQualifier(t, e.name, isSqlite)) continue;
        ++qualMatches;
        outSawQualifier = true;
      }
      if (!t.definition) continue;
      bool matchedInTable = false;
      for (std::size_t ci = 0; ci < t.definition->columns.size(); ++ci) {
        if (colMatches(t.definition->columns[ci].name, colName)) {
          if (isUsingCol) {
            // Check duplicate within the same input table before coalescing.
            if (matchedInTable) {
              return FrameOutcome::Ambiguous;
            }
            if (firstUsingMatchTable == std::size_t(-1)) {
              firstUsingMatchTable = ti;
              found = ColumnBinding{ti, ci, scopeId};
              colMatchCount = 1;
            }
          } else {
            if (t.definition->columns[ci].name == colName) {
              ++exactMatchCount;
              if (!exactFound) exactFound = ColumnBinding{ti, ci, scopeId};
            }
            ++colMatchCount;
            if (!found) found = ColumnBinding{ti, ci, scopeId};
          }
          matchedInTable = true;
        }
      }
    }
    if (qualified && qualMatches > 1 && (colMatchCount >= 2 || (isPostgres && e.name.size() == 2)) && !isUsingCol) {
      return FrameOutcome::Ambiguous;
    }
    if ((isPostgres || foldsUpper) && colMatchCount > 1 && exactMatchCount == 1 && exactFound) {
      e.binding = *exactFound;
      return FrameOutcome::Bound;
    }
    if (colMatchCount > 1) {
      return FrameOutcome::Ambiguous;
    }
    if (found) {
      e.binding = *found;
      return FrameOutcome::Bound;
    }
    return FrameOutcome::NoMatch;
  };

  bool sawQual = false;
  const FrameOutcome curRes = tryFrame(q.id, q.tables, true, sawQual);
  if (curRes == FrameOutcome::Bound) return;
  if (curRes == FrameOutcome::Ambiguous) {
    if (strictScope) {
      diagnostics.push_back({DiagnosticCode::AmbiguousColumn,
                             e.origin,
                             "ambiguous column reference: " + colName,
                             {},
                             {}});
    }
    return;
  }

  // If current frame matched a qualifier whose table definition is complete and lacks the column,
  // check outer frames only if no table matched the qualifier in the current frame.
  bool curMatchedQualComplete = false;
  if (qualified && sawQual && !isSqlite) {
    for (const auto &t : q.tables) {
      if (tableMatchesQualifier(t, e.name, isSqlite) && t.definition && t.definition->complete) {
        curMatchedQualComplete = true;
        break;
      }
    }
  }

  if (!curMatchedQualComplete) {
    for (auto it = outerFrames.rbegin(); it != outerFrames.rend(); ++it) {
      bool outerQual = false;
      const FrameOutcome outRes = tryFrame(it->queryId, it->tables, false, outerQual);
      if (outRes == FrameOutcome::Bound) return;
      if (outRes == FrameOutcome::Ambiguous) {
        if (strictScope) {
          diagnostics.push_back({DiagnosticCode::AmbiguousColumn,
                                 e.origin,
                                 "ambiguous column reference: " + colName,
                                 {},
                                 {}});
        }
        return;
      }
      if (outerQual) {
        sawQual = true;
        for (const auto &t : it->tables) {
          if (tableMatchesQualifier(t, e.name, isSqlite) && t.definition && t.definition->complete) {
            curMatchedQualComplete = true;
            break;
          }
        }
        if (curMatchedQualComplete) break;
      }
    }
  }

  if (!strictScope) return;
  if (!qualified && isNiladicBuiltinValue(colName)) return;
  if (!qualified && q.setOperation.has_value() && q.tables.empty()) return;
  if (!qualified) {
    for (const auto &proj : q.projections) {
      if (!proj.alias.empty() && colMatches(proj.alias, colName)) return;
    }
    if (isPostgres) {
      std::size_t tblNameMatches = 0;
      for (const auto &t : q.tables) {
        const std::string_view eff = !t.alias.empty()
                                         ? std::string_view(t.alias)
                                         : (!t.name.empty() ? std::string_view(t.name.back()) : std::string_view{});
        if (!eff.empty() && eqUpper(eff, upperCopy(colName))) ++tblNameMatches;
      }
      if (tblNameMatches > 1) {
        diagnostics.push_back({DiagnosticCode::AmbiguousColumn,
                               e.origin,
                               "ambiguous column reference: " + colName,
                               {},
                               {}});
        return;
      }
      if (tblNameMatches == 1) return;
    }
  }
  if (q.kind != StatementKind::Select && q.kind != StatementKind::Insert &&
      q.kind != StatementKind::Update && q.kind != StatementKind::Delete) {
    return;
  }
  if (qualified) {
    // Unknown qualifier or missing column on a known complete table.
    if (curMatchedQualComplete || !sawQual) {
      bool anyMissingDef = false;
      for (const auto &t : q.tables) {
        if (!t.definition || !t.definition->complete) { anyMissingDef = true; break; }
      }
      if (curMatchedQualComplete ||
          (!sawQual && (q.catalogChecked || !anyMissingDef || q.tables.empty() || strictScope))) {
        diagnostics.push_back({DiagnosticCode::UnknownColumn,
                               e.origin,
                               "unknown column or qualifier: " + colName,
                               {},
                               {}});
      }
    } else if (isSqlite) {
      // Qualifier matched a table with a complete definition on SQLite, yet column was absent everywhere.
      bool matchedDefComplete = false;
      for (const auto &t : q.tables) {
        if (tableMatchesQualifier(t, e.name, isSqlite) && t.definition && t.definition->complete) {
          matchedDefComplete = true;
          break;
        }
      }
      if (matchedDefComplete) {
        diagnostics.push_back({DiagnosticCode::UnknownColumn,
                               e.origin,
                               "unknown column or qualifier: " + colName,
                               {},
                               {}});
      }
    }
  } else {
    // Unqualified column missing from all complete visible tables.
    if (q.tables.empty() && outerFrames.empty()) {
      diagnostics.push_back({DiagnosticCode::UnknownColumn,
                             e.origin,
                             "unknown column: " + colName,
                             {},
                             {}});
      return;
    }
    bool allComplete = !q.tables.empty() || !outerFrames.empty();
    for (const auto &t : q.tables) {
      if (!t.definition || !t.definition->complete) { allComplete = false; break; }
    }
    for (const auto &f : outerFrames) {
      for (const auto &t : f.tables) {
        if (!t.definition || !t.definition->complete) { allComplete = false; break; }
      }
    }
    if (allComplete) {
      diagnostics.push_back({DiagnosticCode::UnknownColumn,
                             e.origin,
                             "unknown column: " + colName,
                             {},
                             {}});
    }
  }
}

} // namespace quesail::sql::compiler::cst_model_detail
