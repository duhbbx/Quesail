#include "completion_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "completion_table_alias.hpp"
#include "quesail/sql/compiler/ide_routine_bridge.hpp"
#include "mysql_variables.hpp"
#include <cstdint>

namespace quesail::sql::compiler::completion_detail {

namespace {
bool isSystemScopeName(std::string_view name) {
  if (name.empty()) return false;
  const auto upper = fold(std::string(name));
  return upper == "SYS" || upper == "INFORMATION_SCHEMA" || upper == "PG_CATALOG" ||
         upper == "SYSCAT" || upper == "SYSIBM" || upper == "SYSIBMADM" ||
         upper == "CRDB_INTERNAL" || upper == "PERFORMANCE_SCHEMA" || upper == "MYSQL";
}
bool sameScope(std::string_view a, std::string_view b) {
  return !a.empty() && !b.empty() && fold(std::string(a)) == fold(std::string(b));
}
} // namespace

void Completer::relationAliases(const VisibleRelation *preferred, bool fullTextColumn) {
    for (const auto &relation : visible) {
      if (relation.alias.empty() || (preferred && preferred != &relation)) continue;
      if (expect == Expect::JoinedUpdateColumn) {
        if (!relation.depth && !relation.table.query && !relation.table.pseudo) {
          const auto owner = relationPrefix(relation);
          add(owner + relation.alias, owner + spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
              "update target", CompletionKind::Alias, 115);
        }
        continue;
      }
      if (!relation.owner.empty())
        add((relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") + relation.owner + "." + relation.alias,
            relationPrefix(relation, quotedPrefix) + spelling(relation.alias),
            "qualified table", CompletionKind::Alias, 115);
      else if (fullTextColumn)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "full-text source alias", CompletionKind::Alias, 105);
      else if (sqlServerOutput)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(), "OUTPUT row", CompletionKind::Alias, 145);
      else if (relation.table.rowVersion)
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            *relation.table.rowVersion == DmlRowVersion::Old ? "previous row" : "current row", CompletionKind::Alias, 145);
      else if (relation.table.pseudo && relation.alias == "excluded" &&
               (dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::PostgreSql)))
        add(relation.alias, spelling(relation.alias, quotedPrefix) + qualifierSuffix(),
            "proposed UPSERT row", CompletionKind::Alias, 145);
      else if (!relation.table.pseudo || relation.incomingRow)
        add(relation.alias, spelling(relation.alias, quotedPrefix),
            "query alias", CompletionKind::Alias, 115);
    }
  }

auto Completer::callQualifier() const -> std::optional<CallQualifier> {
    if (!followingDot || parameterPrefix || !catalog || oracleCollectionIndexSite) return {};
    const bool tsql = dialectMatches(dialect, DialectCompletionTag::SqlServer);
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) || tsql) {
      if (qualifier.size() > 1) return {};
    } else if (!qualifier.empty() || (!dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !mysqlDatabaseQualifier())) return {};
    const bool procedure = expect == Expect::Procedure ||
                           (expect == Expect::Statement && routineSite.oracleProcedureName);
    const bool module = tsql && expect == Expect::ExecuteModule;
    if (!procedure && !module && expect != Expect::Expression) return {};
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return {};
    advanceCompletionToken(next);
    if (next == tokens.end()) return {};
    std::string member;
    if (ident(*next)) {
      member = canonical(*next);
      advanceCompletionToken(next);
    } else if (!module || !isSymbol(*next, ".")) return {};
    std::optional<std::string> middle;
    if (next != tokens.end() && isSymbol(*next, ".")) {
      if ((!tsql && !dialectMatches(dialect, DialectCompletionTag::Oracle)) || !qualifier.empty()) return {};
      middle = std::move(member);
      advanceCompletionToken(next);
      if (next == tokens.end() || !ident(*next)) return {};
      member = canonical(*next);
      advanceCompletionToken(next);
    }
    if (!module && (next == tokens.end() || !(isSymbol(*next, "(") || (procedure && isSymbol(*next, ";")))))
      return {};
    return CallQualifier{procedure, std::move(middle), std::move(member)};
  }

void Completer::callQualifiers(const CallQualifier &site) {
    // Use the known database list without walking every sibling catalog.
    if (mysqlDatabaseQualifier() || (dialectMatches(dialect, DialectCompletionTag::SqlServer) && site.middle)) {
      relationQualifiers();
      return;
    }
    auto lookup = names;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !qualifier.empty()) lookup.database = qualifier.front();
    // EXEC accepts both procedures and scalar functions.
    if (expect == Expect::ExecuteModule) routineOwners(lookup, site, true);
    if (site.procedure && options.language.extension == SqlExtension::Dameng) routineOwners(lookup, site, false);
    routineOwners(lookup, site, site.procedure);
  }

void Completer::routineOwners(const NameResolutionContext &lookup, const CallQualifier &site, bool procedure) {
    const auto package = site.middle.value_or("");
    const auto &member = site.member;
    const auto wanted = fold(prefix);
    std::set<std::pair<std::string, std::string>> seen;
    const auto matches = [&](const auto &database, const auto &schema, const auto &pkg, const auto &name) {
      stop();
      const bool exact = dialectMatches(dialect, DialectCompletionTag::SqlServer) && options.language.sqlServerCaseSensitiveIdentifiers.value_or(false);
      if (database != lookup.database || (exact ? name != member : key(name) != key(member)) ||
          (!dialectMatches(dialect, DialectCompletionTag::Oracle) && !pkg.empty())) return false;
      if (!package.empty() || pkg.empty())
        return (dialectMatches(dialect, DialectCompletionTag::SqlServer) || qualifier.empty()) && !schema.empty() && key(pkg) == key(package) &&
               nameMatch(schema, wanted, true) && seen.emplace(schema, pkg).second;
      return (qualifier.empty() || key(schema) == key(qualifier.front())) &&
             nameMatch(pkg, wanted, true) && seen.emplace(schema, pkg).second;
    };
    const auto routines = catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1, matches);
    result.truncated |= routines.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(routines.size(), options.maxCatalogEntries); ++i) {
      const auto &r = routines[i];
      if (options.language.extension == SqlExtension::Dameng && site.procedure && !procedure &&
          !damengModuleFunction(r)) continue;
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !procedure &&
          (r.kind == RoutineKind::TableFunction ||
           (expect == Expect::ExecuteModule && r.kind != RoutineKind::Scalar && r.kind != RoutineKind::Unknown)))
        continue;
      if (!package.empty() || r.packageName.empty()) {
        add(r.schema, spelling(r.schema, quotedPrefix), "routine owner", CompletionKind::Schema, 125);
      } else {
        const bool remote = qualifier.empty() && !r.schema.empty() && key(r.schema) != key(names.schema);
        auto label = remote ? r.schema + "." + r.packageName : r.packageName;
        auto text = (remote ? spelling(r.schema) + "." : "") + spelling(r.packageName, quotedPrefix);
        add(label, text, "Oracle package", CompletionKind::Package, remote ? 115 : 125,
            std::string::npos, 0, result.replacement, r.packageName);
      }
    }
  }

auto Completer::completeExpressionQualifier() -> bool {
    if (!followingDot || !qualifier.empty() || parameterPrefix || expect != Expect::Expression ||
        visible.empty() || oracleCollectionIndexSite || trinoRowCompletion ||
        nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        nameSite.mySqlFullText != MySqlFullTextCompletion::None)
      return false;
    // Do not preempt a package call or a multi-part owner path.
    auto next = nextCompletionToken();
    if (next == tokens.end() || !isSymbol(*next, ".")) return false;
    advanceCompletionToken(next);
    if (next != tokens.end() && ident(*next)) {
      advanceCompletionToken(next);
      if (next != tokens.end() && (isSymbol(*next, ".") || isSymbol(*next, "("))) return false;
    }
    const auto count = dedup.size();
    relationAliases(nullptr, false);
    return dedup.size() > count;
  }

void Completer::oracleLocalTypeNames() {
    std::set<std::string> shadowed;
    for (auto scope = visibleRoutineScope(); scope; scope = ideRoutineScopeParent(routine, scope)) {
      const auto scopeLabel = ideRoutineScopeLabel(routine, scope);
      if (!qualifier.empty() && (qualifier.size() != 1 || key(scopeLabel) != key(qualifier.front())))
        continue;
      const auto localTypes = inspectIdeOracleScopeLocalTypes(routine, scope, cursor, result.replacement.begin);
      for (const auto &entry : localTypes.types) {
        stop();
        if (!shadowed.insert(key(entry.name)).second) continue;
        if (entry.kind == IdeOracleLocalTypeEntry::Kind::RefCursor) {
          if (!routineSite.oracleRefCursorReturn)
            add(entry.name, spelling(entry.name, quotedPrefix),
                entry.isStrongRefCursor ? "PL/SQL strong REF CURSOR type" : "PL/SQL weak REF CURSOR type",
                CompletionKind::Type, 151);
        } else if (entry.kind == IdeOracleLocalTypeEntry::Kind::Record) {
          add(entry.name, spelling(entry.name, quotedPrefix), "PL/SQL record type", CompletionKind::Type, 151);
        } else {
          if (!routineSite.oracleRefCursorReturn)
            add(entry.name, spelling(entry.name, quotedPrefix), "PL/SQL collection type", CompletionKind::Type, 151);
        }
      }
      for (const auto &sh : localTypes.shadowNames) {
        stop();
        shadowed.insert(key(sh));
      }
      if (!qualifier.empty()) break;
    }
  }

void Completer::cursorNames(bool includeOracleVariables, bool includeImplicitFirebird,
                   bool requireStrongOracle, bool includeNamed) {
    const bool qualified = dialectMatches(dialect, DialectCompletionTag::Oracle) && !qualifier.empty();
    std::set<std::string> shadowed;
    const bool scanOracleVars = includeOracleVariables && dialectMatches(dialect, DialectCompletionTag::Oracle);
    for (auto scope = visibleRoutineScope(); scope; scope = ideRoutineScopeParent(routine, scope)) {
      const auto scopeCursors = inspectIdeRoutineScopeCursors(routine, scope, cursor, scanOracleVars);
      if (qualified && (qualifier.size() != 1 || key(scopeCursors.scopeLabel) != key(qualifier.front())))
        continue;
      for (const auto &entry : scopeCursors.entries) {
        stop();
        if (!entry.isOracleRefCursorVar) {
          if ((entry.firebirdImplicit && !includeImplicitFirebird) ||
              entry.origin.end > result.replacement.begin ||
              !shadowed.insert(key(entry.name)).second)
            continue;
          if (!includeNamed) continue;
          const auto reserved = [&](const std::string &name) {
            static constexpr std::array<std::string_view, 11> directions{{"ABSOLUTE","ALL","BACKWARD","FIRST","FORWARD","FROM","IN","LAST","NEXT","PRIOR","RELATIVE"}};
            static_assert(quesail::sql::compiler::isSortedWords(directions));
            return dialectMatches(dialect, DialectCompletionTag::PostgreSql) && quesail::sql::compiler::containsSortedWord(directions, fold(name));
          };
          add(entry.name, spelling(entry.name, quotedPrefix || reserved(entry.name) || fold(entry.name) == "NEXT"),
              "routine cursor", CompletionKind::Cursor, 140);
        } else {
          if (!shadowed.insert(key(entry.name)).second) continue;
          if ((!routineSite.oracleRefCursorReturn && !requireStrongOracle) || entry.isStrongOracleRefCursor)
            add(entry.name, spelling(entry.name, quotedPrefix), "Oracle cursor variable",
                CompletionKind::Cursor, 144);
        }
      }
      if (qualified) break;
    }
  }

void Completer::routineRecordFields(ProceduralScopeId scope) {
    if (const auto row = mySqlTransitionQualifier()) {
      if (!*row) return;
      const auto *symbol = ideRoutineSymbolAt(routine, *row);
      if (!symbol) return;
      const auto facts = inspectIdeRoutineSymbolFacts(routine, *row, cursor, {dialect, options.language.extension});
      const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
      if (write && !facts.isWritable) return;
      if (const auto record = proceduralRecordType(routine, scope, *row)) {
        result.truncated |= record->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(record->columns.size(), options.maxCatalogEntries); ++i) {
          stop();
          const auto &field = record->columns[i];
          add(field.name, spelling(field.name, quotedPrefix), "trigger row · " + fold(symbol->name),
              CompletionKind::Column, 160);
        }
      }
      return;
    }
    const bool postgresTarget = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::PostgresUserTypes) &&
        (routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement);
    if ((routine.records.empty() && routine.queryLoopRecords.empty()) ||
        qualifier.empty() || (!dialectMatches(dialect, DialectCompletionTag::Oracle) && !postgresTarget && qualifier.size() > 2))
      return;
    if (!oracleCollectionIndexSite && qualifier.size() == 1 && expect == Expect::Expression &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.alias == qualifier.front();
        }))
      return;
    const DialectProfile profile{dialect, options.language.extension};
    for (auto id = scope; id; id = ideRoutineScopeParent(routine, id)) {
      const auto *syms = ideRoutineScopeSymbols(routine, id);
      if (!syms) continue;
      for (auto symbolId : *syms) {
        stop();
        const auto *symbol = ideRoutineSymbolAt(routine, symbolId);
        if (!symbol) continue;
        const auto facts = inspectIdeRoutineSymbolFacts(routine, symbolId, cursor, profile);
        if (!facts.visibleAtCursor) continue;
        const bool labeled = qualifier.size() >= 2 && symbol->name == qualifier[1] &&
            facts.scopeLabel == qualifier.front();
        const bool damengRow = facts.isDamengTriggerRow;
        const bool sameName = dialectMatches(dialect, DialectCompletionTag::MariaDb) ? fold(symbol->name) == fold(qualifier.front()) :
            symbol->name == qualifier.front() || (damengRow && routineSite.damengTriggerCondition &&
                (symbol->name == ":OLD" || symbol->name == ":NEW") &&
                std::string_view(symbol->name).substr(1) == qualifier.front());
        const std::size_t base = labeled ? 2 : sameName ? 1 : 0;
        if (!base || (base < qualifier.size() && !dialectMatches(dialect, DialectCompletionTag::Oracle) && !postgresTarget)) continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) && !facts.isWritable) return;
        auto record = proceduralRecordType(routine, scope, symbolId);
        if (record && base < qualifier.size())
          record = findProceduralRecordField(std::move(record), qualifier.begin() + base, qualifier.end()).nested;
        if (!record) return;
        const auto detail = (damengRow || facts.isPostgresTriggerRow ? "trigger row · " : "record · ") +
            symbol->name;
        std::size_t count = 0;
        for (const auto &field : record->columns) {
          stop();
          if (++count > options.maxCatalogEntries) { result.truncated = true; break; }
          if (routineSite.oracleBulkDestination && field.type != ValueType::Unknown)
            continue;
          add(field.name, spelling(field.name, quotedPrefix), detail, CompletionKind::Column, 150);
        }
        return;
      }
    }
  }

auto Completer::mySqlSessionVariableSite() const -> bool {
    if (options.language.extension == SqlExtension::ClickHouse ||
        nameSite.kind == NameCompletionKind::MySqlAccount) return false;
    if (prefix.empty()) return nameSite.mySqlSelectIntoTarget;
    if (prefix.front() != '@' || quotedPrefix || source.compare(result.replacement.begin, 2, "@@") == 0)
      return false;
    // A bare @ after an account is still a symbol while its host is
    // missing. Do not turn the account separator into a variable.
    if (prefix == "@" && !before.empty()) {
      const auto last = before.size() - 1;
      if (before.back().kind == TokenKind::String || before.back().kind == TokenKind::Identifier ||
          (last && (wordAt(before, last - 1, "USER") || wordAt(before, last - 1, "ROLE"))) ||
          wordAt(before, 0, "GRANT") || wordAt(before, 0, "REVOKE") ||
          (wordAt(before, 0, "SET") && (wordAt(before, 1, "PASSWORD") ||
              wordAt(before, 1, "ROLE") || (wordAt(before, 1, "DEFAULT") && wordAt(before, 2, "ROLE")))))
        return false;
    }
    return true;
  }

const std::vector<MySqlSetTarget> *Completer::mySqlSetAtCursor() {
    if (!parsed || !parsed->syntaxValid || routineHeader || result.replacement.begin < base)
      return nullptr;
    const auto at = result.replacement.begin - base;
    for (const auto rootId : parsed->model.roots) {
      stop();
      const auto &statement = parsed->model.at(rootId - 1);
      if (statement.ext().mysqlSetTargets && statement.origin.begin <= at && at < statement.origin.end)
        return statement.ext().mysqlSetTargets.get();
    }
    return nullptr;
  }

void Completer::mySqlSessionVariables() {
    // The next target's start proves the preceding assignment has
    // finished. Never publish a target from its own initializer, a later
    // assignment, or a comma inside a function call. Keep this overlay
    // local to the probe; it is not a session-state update.
    std::map<std::string, std::string> assigned;
    if (const auto *targets = mySqlSetAtCursor()) {
      const auto at = result.replacement.begin - base;
      for (std::size_t i = 1; i < targets->size() && (*targets)[i].origin.begin <= at; ++i) {
        stop();
        const auto &previous = (*targets)[i - 1];
        if (previous.kind != MySqlSetTargetKind::UserVariable || previous.name.size() != 1) continue;
        const auto &spelling = previous.name.front();
        if (spelling.size() > mySqlTrackedVariableBytes) continue;
        const auto name = mySqlUserVariableName(spelling);
        if (name.empty()) continue;
        const auto key = fold(name);
        if (assigned.size() >= mySqlTrackedUserVariables && !assigned.count(key)) {
          result.truncated = true;
          continue;
        }
        assigned[key] = spelling;
      }
    }
    if (!declarations && assigned.empty()) return;
    const auto variables = rankedNames(CompletionKind::Variable, [&](std::size_t count, const auto &matches) {
      std::vector<std::string> hits;
      for (const auto &entry : assigned) {
        if (hits.size() == count) break;
        if (matches("@" + mySqlUserVariableName(entry.second))) hits.push_back(entry.second);
      }
      if (declarations && hits.size() < count) {
        const auto earlier = declarations->mysqlUserVariables(count - hits.size(), [&](const std::string &spelling) {
          stop();
          const auto name = mySqlUserVariableName(spelling);
          return (assigned.empty() || !assigned.count(fold(name))) && matches("@" + name);
        });
        hits.insert(hits.end(), earlier.begin(), earlier.end());
      }
      return hits;
    });
    for (const auto &spelling : variables) {
      const auto name = "@" + mySqlUserVariableName(spelling);
      add(spelling, spelling, "MySQL session variable declared in this script", CompletionKind::Variable, 150,
          std::string::npos, 0, result.replacement, name);
    }
  }

auto Completer::sqlServerVariableSpelling(SourceRange origin, const std::string &canonicalName) const -> std::string {
    // Routine symbols use a folded key for lookup. Recover the declaration
    // token for display, without picking up references from its initializer.
    auto it = std::lower_bound(tokens.begin(), tokens.end(), origin.begin,
        [](const Token &t, std::size_t offset) { return t.range.begin < offset; });
    if (it != tokens.end() && wordAt(tokens, std::size_t(it - tokens.begin()), "DECLARE")) ++it;
    while (it != tokens.end() && it->kind == TokenKind::Comment) ++it;
    if (it != tokens.end() && it->kind == TokenKind::Parameter && it->range.end <= origin.end &&
        it->range.end <= source.size()) {
      auto raw = source.substr(it->range.begin, it->range.end - it->range.begin);
      if (fold(raw) == fold(canonicalName)) return raw;
    }
    return canonicalName;
  }

void Completer::variables(bool cursorOnly) {
    if (nameSite.oracleReturningColumn) return;
    if (!cursorOnly && qualifier.empty() && expect == Expect::Expression)
      for (const auto &parameter : nameSite.duckDbMacroParameters) {
        stop();
        add(parameter, spelling(parameter, quotedPrefix), "DuckDB macro parameter",
            CompletionKind::RoutineParameter, 155);
      }
    if (!cursorOnly && dialectMatches(dialect, DialectCompletionTag::SqlServer) && !routineHeader && qualifier.empty() &&
        !quotedPrefix) {
      const auto &locals = cursorQuery ? cursorQuery->context.sqlServerScalars : names.sqlServerScalars;
      if (locals)
        for (const auto &entry : *locals) {
          stop();
          const auto &name = entry.variable.name;
          add(name, name, "scalar variable declared in this batch", CompletionKind::Variable, 150);
        }
    }
    if (!cursorOnly && mysql(dialect) && qualifier.empty() && mySqlSessionVariableSite())
      mySqlSessionVariables();
    if (!cursorOnly && qualifier.empty())
      for (const auto &parameter : embeddedSqlParameters) {
        stop();
        if (parameter.readOnly) continue;
        add(parameter.name, parameter.name, "dynamic SQL parameter · " + parameter.typeName,
            CompletionKind::Variable, 150, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
            std::string_view(parameter.name).substr(1));
      }
    const auto scope = visibleRoutineScope();
    if (!cursorOnly) routineRecordFields(scope);
    std::set<std::string> shadowed;
    std::set<std::string> relationColumns, relationAliases;
    std::size_t inspected = 0;
    if (!oracleCollectionIndexSite && !dialectMatches(dialect, DialectCompletionTag::Firebird) && routineQueryContext &&
        routineQueryContext->localPolicy != LocalNamePolicy::PreferLocals &&
        qualifier.empty() && expect == Expect::Expression)
      for (const auto &relation : visible) {
        stop();
        relationAliases.insert(key(relation.alias));
        if (auto table = definition(relation))
          for (const auto &column : table->columns) {
            if ((inspected++ & 127u) == 0) stop();
            relationColumns.insert(key(column.name));
          }
      }
    const bool positional = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !prefix.empty() && prefix.front() == '$';
    const auto headerMeta = inspectIdeRoutineHeader(routine);
    const DialectProfile profile{dialect, options.language.extension};
    std::vector<std::size_t> ordinals;
    if (positional) {
      ordinals.resize(ideRoutineSymbolCount(routine));
      forEachIdePostgresParameterOrdinal(routine, [&](std::size_t ordinal, IdeRoutineSymbolId id) {
        if (id < ordinals.size()) ordinals[id] = ordinal;
      });
    }
    for (auto id = scope; id; id = ideRoutineScopeParent(routine, id)) {
      const auto *syms = ideRoutineScopeSymbols(routine, id);
      if (!syms) continue;
      for (auto symbolId : *syms) {
        if ((inspected++ & 127u) == 0) stop();
        const auto *symbol = ideRoutineSymbolAt(routine, symbolId);
        if (!symbol) continue;
        const auto facts = inspectIdeRoutineSymbolFacts(routine, symbolId, cursor, profile);
        if (facts.isMySqlTriggerRow) {
          const bool write = routineSite.variableTarget || expect == Expect::VariableTarget || expect == Expect::Statement;
          if (!cursorOnly && qualifier.empty() && !parameterPrefix && !quotedPrefix &&
              (!write || facts.isWritable)) {
            const auto row = fold(symbol->name);
            add(row, row + qualifierSuffix(), "trigger row", CompletionKind::Alias, 150);
          }
          continue;
        }
        if (!qualifier.empty() && (qualifier.size() != 1 || key(facts.scopeLabel) != key(qualifier.back())))
          continue;
        if (!facts.visibleInSql || !facts.visibleAtCursor)
          continue;
        auto label = symbol->name;
        if (label.empty() && !positional) continue;
        if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !label.empty())
          label = sqlServerVariableSpelling(symbol->origin, "@" + label).substr(1);
        const bool damengRow = facts.isDamengTriggerRow;
        if (damengRow && !qualifier.empty()) continue;
        if (damengRow && routineSite.damengTriggerCondition && !parameterPrefix) label.erase(0, 1);
        if (headerMeta.isDamengTrigger && parameterPrefix && !damengRow) continue;
        if (positional) {
          const auto ordinal = ordinals[symbolId];
          if (!ordinal || !qualifier.empty()) continue;
          label = "$" + std::to_string(ordinal);
        }
        if (!shadowed.insert(key(label)).second)
          continue;
        if (nameSite.oracleIteratorCursors && facts.isOracleRefCursor)
          continue;
        if (symbol->id == routineSite.unreadableIterationIndex)
          continue;
        if ((routineSite.oracleForallCollection || routineSite.oracleBulkDestination) &&
            !symbol->oracleCollectionType && !symbol->record &&
            typeCategory(symbol->type.name, dialect) != ValueType::Unknown)
          continue;
        if (routineSite.oracleRefCursorReturn && !symbol->record)
          continue;
        if (cursorOnly && (dialectMatches(dialect, DialectCompletionTag::PostgreSql) ? !facts.isPostgresRefCursor
            : symbol->type.name.size() != 1 || fold(symbol->type.name.front()) != "CURSOR"))
          continue;
        if ((expect == Expect::VariableTarget || expect == Expect::Statement) && !facts.isWritable)
          continue;
        const bool bareRow = damengRow && routineSite.damengTriggerCondition && !parameterPrefix &&
            (symbol->name == ":OLD" || symbol->name == ":NEW");
        auto text = damengRow ? (bareRow ? label : symbol->name) + qualifierSuffix() : dialectMatches(dialect, DialectCompletionTag::SqlServer)
                              ? "@" + label
                              : positional ? label : spelling(label, quotedPrefix);
        if (headerMeta.isFirebirdModule && routineQueryContext && expect == Expect::Expression &&
            routineQueryContext->environment == SemanticEnvironment::Sql &&
            (before.empty() || !isSymbol(before.back(), ":"))) text.insert(text.begin(), ':');
        if (!positional && relationColumns.count(key(label))) {
          const auto &scopeLabel = facts.scopeLabel;
          if (scopeLabel.empty() || relationAliases.count(key(scopeLabel))) continue;
          text = spelling(scopeLabel) + "." + text;
        }
        std::string detail = symbol->kind == SymbolKind::Parameter
                ? positional && !symbol->name.empty() ? "routine parameter · " + symbol->name : "routine parameter"
                : symbol->kind == SymbolKind::OutputParameter ? "result column variable"
                : dialectMatches(dialect, DialectCompletionTag::Firebird) && symbol->typeCursor ? "Firebird cursor row"
                : damengRow || facts.isPostgresTriggerRow ? "trigger row"
                : symbol->kind == SymbolKind::Implicit ? "PL/pgSQL implicit variable"
                : symbol->kind == SymbolKind::LoopRecord ? "cursor loop record"
                : symbol->kind == SymbolKind::LoopIndex
                    ? symbol->oracleIterandMutable.value_or(false) ? "mutable FOR iterand" : "FOR iterand"
                : symbol->kind == SymbolKind::ExceptionStatus ? "PL/pgSQL exception status"
                : "local variable";
        if (symbol->type.anchor != TypeAnchor::None) {
          const bool row = symbol->type.anchor == TypeAnchor::RowType;
          detail += dialectMatches(dialect, DialectCompletionTag::MariaDb) ? (row ? " · ROW TYPE OF" : " · TYPE OF") :
                                                 (row ? " · %ROWTYPE" : " · %TYPE");
        }
        else if (const auto type = generateTypeSql(symbol->type, dialect); type.ok() && !type.sql.empty())
          detail += " · " + type.sql;
        if (expect == Expect::Statement && mysql(dialect)) {
          text = "SET " + text + " = ";
          detail += " · SET";
        }
        // Parameter matching removes one @. Pass the full spelling so a
        // second @ in a user declaration remains part of the filter.
        add(std::move(label), text, std::move(detail), CompletionKind::Variable, 140,
            std::string::npos, 0, result.replacement,
            dialectMatches(dialect, DialectCompletionTag::SqlServer) && parameterPrefix ? std::string_view(text) : std::string_view{});
      }
    }
    if (!scope && !cursorOnly)
      runProviderStage(CompletionStage::ScopeSymbols, &shadowed);
    if (scope && !cursorOnly && headerMeta.mySqlTriggerEventMask != 0 && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
      const auto events = headerMeta.mySqlTriggerEventMask;
      for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
        const std::string word(mariaDbTriggerPredicateName(event));
        if ((events & triggerEventBit(event)) && !shadowed.count(key(word)))
          add(word, word, "trigger event predicate", CompletionKind::Keyword, 153);
      }
    }
  }

auto Completer::catalogQualifierMatches(const std::string &database,const std::string &schema) const -> bool {
    if (qualifier.empty()) return true;
    if (nameSite.sqlServerSchemaBoundModule && qualifier.size() > 1) return false;
    if (sqlServerSchemaGap()) {
      if ((expect != Expect::Relation && expect != Expect::ExecuteModule && expect != Expect::Expression) ||
          key(qualifier.front()) != key(database) || schema.empty()) return false;
      return key(database) != key(names.database) || names.schema.empty() || key(schema) == key(names.schema);
    }
    if (names.olapCatalogs && qualifier.size() == 2)
      return relationKey(qualifier.front()) == relationKey(database) &&
             relationKey(qualifier.back()) == relationKey(schema);
    if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino)) && qualifier.size() == 2)
      return key(qualifier.front()) == key(database) && key(qualifier.back()) == key(schema);
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && nameSite.kind == NameCompletionKind::Schema)
      return qualifier.size() == 1 && key(qualifier.front()) == key(database);
    return qualifier.size() == 1 && relationKey(qualifier.front()) == relationKey(mysqlDatabaseQualifier() ? database : schema);
  }

auto Completer::qualifiedCatalogContext() const -> NameResolutionContext {
    auto lookup = names;
    if (names.olapCatalogs && qualifier.size() == 2) {
      lookup.database = qualifier.front();
      lookup.schema = qualifier.back();
      lookup.separateMySqlSchema = true;
      return lookup;
    }
    if (nameSite.informixDatabase) lookup.database = *nameSite.informixDatabase;
    if ((mysqlDatabaseQualifier() && qualifier.size() == 1) ||
        ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino)) && qualifier.size() == 2) ||
        (dialectMatches(dialect, DialectCompletionTag::Trino) && nameSite.kind == NameCompletionKind::Schema && qualifier.size() == 1))
      lookup.database = qualifier.front();
    return lookup;
  }

auto Completer::matchingRelations(std::optional<ObjectKind> required,
                                                std::set<std::string> &schemas) -> std::vector<TableDefinition> {
    const auto wanted = fold(prefix);
    auto lookup = qualifiedCatalogContext();
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !qualifier.empty() &&
        (key(qualifier.back()) == "DBO" ||
         (qualifier.size() == 2 && qualifier.back().empty() && lookup.schema.empty() &&
          key(qualifier.front()) == "TEMPDB")))
      lookup.schema = "dbo";
    const bool localOracle = automaticOracleSource();
    const auto accepts = [&](const std::string &database, const std::string &schema, ObjectKind kind) {
      // Filter before both the fuzzy and direct match quotas. An HR. prefix
      // remains discoverable without enumerating HR's tables in FROM <space>.
      if (localOracle && !schema.empty() && schema != names.schema) return false;
      if (nameSite.sqlServerSchemaBoundModule && schema.empty()) return false;
      if (privilegeRelation && kind != ObjectKind::Table && kind != ObjectKind::View &&
          ((!dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !dialectMatches(dialect, DialectCompletionTag::Oracle)) || kind != ObjectKind::MaterializedView))
        return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialectMatches(dialect, DialectCompletionTag::PostgreSql) && kind == ObjectKind::MaterializedView) return false;
      if (nameSite.kind == NameCompletionKind::LockRelation &&
          dialectMatches(dialect, DialectCompletionTag::Db2) && (kind != ObjectKind::Table || schema == "SYSIBM")) return false;
      if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexRelation &&
          kind != ObjectKind::Table && kind != ObjectKind::View) return false;
      return (!required || kind == *required) && catalogQualifierMatches(database, schema);
    };
    // A qualified source (FROM db.<prefix>) already has its owner in the
    // buffer. Match its raw name directly without copying every candidate.
    const auto scoreName = [&](const std::string &schema, const std::string &table, bool fuzzy) {
      if (nameSite.sqlServerSchemaBoundModule || !qualifiesCatalogName(schema))
        return nameMatch(table, wanted, fuzzy);
      return nameMatch(schema + "." + table, wanted, fuzzy);
    };
    const auto match = [&](const std::string &database, const std::string &schema,
                           const std::string &table, ObjectKind kind) {
      stop();
      if (localOracle && !wanted.empty() && schema != names.schema && !schema.empty() &&
          schemas.size() < options.maxCatalogEntries && fold(schema).rfind(wanted, 0) == 0)
        schemas.insert(schema);
      if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
      if (qualifier.empty() && !schema.empty() && fold(schema).rfind(wanted,0)==0) schemas.insert(schema);
      return scoreName(schema, table, true).has_value();
    };
    const bool tempDatabase = dialectMatches(dialect, DialectCompletionTag::SqlServer) && key(lookup.database) == "TEMPDB";
    const auto enumerate = [&](std::size_t limit, const RelationNameFilter &filter) {
      if (mysql(dialect) && declarations && catalog == declarations.get())
        return declarations->completionRelations(lookup, limit, filter);
      return filter ? catalog->matchingRelations(lookup, limit, filter) : catalog->listRelations(lookup, limit);
    };
    const bool unfiltered = !localOracle && !tempDatabase && !nameSite.sqlServerSchemaBoundModule && prefix.empty() &&
        qualifier.empty() && !required && !privilegeRelation && nameSite.kind != NameCompletionKind::LockRelation &&
        nameSite.kind != NameCompletionKind::SqlServerAlterIndexRelation;
    auto listing = enumerate(options.maxCatalogEntries + 1, unfiltered ? RelationNameFilter{} : RelationNameFilter{match});
    if (listing.size() > options.maxCatalogEntries) {
      listing.resize(options.maxCatalogEntries);
      result.truncated = true;
      if (!wanted.empty()) {
        DirectMatchBudget budget{options.maxItems, options.maxItems};
        // Keep one exact and one prefix match in the binding's case
        // even when case-only siblings have already filled both quotas.
        const auto &preferred = caseSensitiveRelations ? prefix : bindingPrefix;
        DirectMatchBudget spelling{1, 1};
        // Reserve a separate, bounded slice for word-prefix matches beyond
        // the first fuzzy page. Never consume exact or raw-prefix slots.
        auto compact = wanted;
        compact.erase(std::remove(compact.begin(), compact.end(), '_'), compact.end());
        std::size_t wordsLeft = compact.size() >= 4 ? options.maxItems : 0;
        auto direct = enumerate(2 * options.maxItems + wordsLeft + (preferred.empty() ? 0 : 2),
            [&](const std::string &database, const std::string &schema, const std::string &table, ObjectKind kind) {
              stop();
              if (!accepts(database, schema, kind) || physicalTempName(database, table, kind)) return false;
              const auto score = scoreName(schema, table, false);
              if (budget.accept(score)) return true;
              if (!score && wordsLeft && matchIdentifierWordPrefixes(table, compact)) {
                --wordsLeft;
                return true;
              }
              return !preferred.empty() && table.rfind(preferred, 0) == 0 && spelling.accept(score);
            });
        listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                      std::make_move_iterator(direct.end()));
      }
    }
    return listing;
  }

auto Completer::namespaceNames(const NameResolutionContext &lookup, CatalogObjectKind kind,
                                          std::string_view alreadyOffered) -> std::vector<std::string> {
    if (!catalog) return {};
    const auto wanted = fold(prefix);
    auto list = catalog->matchingNamespaces(lookup, kind, options.maxCatalogEntries + 1,
        [&](const auto &name) {
          stop();
          return name != alreadyOffered && nameMatch(name, wanted, true).has_value();
        });
    if (list.size() <= options.maxCatalogEntries) return list;
    result.truncated = true;
    list.resize(options.maxCatalogEntries);
    if (wanted.empty()) return list;
    // Early fuzzy hits must not hide a late exact spelling. Keep a separate
    // budget for exact-case names, e.g. two server databases differing by case.
    DirectMatchBudget direct{options.maxItems, options.maxItems}, spellingBudget{1, 1};
    auto more = catalog->matchingNamespaces(lookup, kind, 2 * options.maxItems + 2,
        [&](const auto &name) {
          stop();
          if (name == alreadyOffered) return false;
          const auto score = nameMatch(name, wanted, false);
          return direct.accept(score) || (name.rfind(prefix, 0) == 0 && spellingBudget.accept(score));
        });
    list.insert(list.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    return list;
  }

void Completer::relationQualifiers() {
    if (!catalog || (nameSite.sqlServerSchemaBoundModule && !qualifier.empty())) return;
    auto lookup = names;
    if (!qualifier.empty()) {
      lookup.database = qualifier.front();
      if (lookup.database != names.database) lookup.schema.clear();
    }
    const auto offer = [&](const std::string &name, bool database) {
      if (name.empty()) return;
      const int base = database ? 120 : 118;
      int priority = base;
      if (qualifier.empty()) {
        const auto &active = database ? lookup.database : lookup.schema;
        if (sameScope(name, active)) priority = base + 2;
        else if (isSystemScopeName(name)) priority = base - 4;
      }
      add(name, spelling(name, quotedPrefix), database ? "database" : "schema",
          database ? CompletionKind::Database : CompletionKind::Schema, priority);
    };
    const auto list = [&](CatalogObjectKind kind) {
      const auto &current = kind == CatalogObjectKind::Database ? lookup.database : lookup.schema;
      for (const auto &name : namespaceNames(lookup, kind, current))
        offer(name, kind == CatalogObjectKind::Database);
    };
    if (mysqlDatabaseQualifier() || (qualifier.empty() && !nameSite.sqlServerSchemaBoundModule &&
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino)))) {
      offer(lookup.database, true);
      if (dialectMatches(dialect, DialectCompletionTag::Trino)) trinoCatalogPrefixes();
      else list(CatalogObjectKind::Database);
      if (mysqlDatabaseQualifier()) return;
      // db..table and db.schema.table cannot start with a local schema.
      auto it = nextCompletionToken();
      if (it != tokens.end() && isSymbol(*it, ".")) {
        advanceCompletionToken(it);
        if (it != tokens.end() && ident(*it)) advanceCompletionToken(it);
        if (it != tokens.end() && isSymbol(*it, ".")) return;
      }
    }
    offer(lookup.schema, false);
    list(CatalogObjectKind::Schema);
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) return;
    // Offline snapshots can contain tables without separate schema objects.
    // Materialize at most one matching relation per namespace.
    std::set<std::string> seen;
    const auto wanted = fold(prefix);
    const auto sources = catalog->matchingRelations(lookup, options.maxCatalogEntries + 1,
        [&](const std::string &, const std::string &schema, const std::string &, ObjectKind) {
          stop();
          return !schema.empty() && nameMatch(schema, wanted, true) && seen.insert(schema).second;
        });
    result.truncated |= sources.size() > options.maxCatalogEntries;
    for (std::size_t i = 0; i < std::min(sources.size(), options.maxCatalogEntries); ++i)
      offer(sources[i].schema, false);
  }

void Completer::projectionAliasSites() {
    // Recognize the Oracle template SELECT t.*, t.ROWID FROM [owner.]name.
    // Require an explicit star and one consistent, unquoted placeholder.
    // A second source, nested query, hint or existing alias can change its
    // binding, so decline the additional edit when the shape is uncertain.
    if (!dialectMatches(dialect, DialectCompletionTag::Oracle) || options.language.extension != SqlExtension::None ||
        !options.snippets || options.columnListOnly || !result.metadataFresh || routineHeader ||
        base || quotedPrefix || parameterPrefix || followingClause || followingDot ||
        prefix.empty() || cursor != result.replacement.end || qualifier.size() > 1 ||
        before.size() < 5 || before.size() > 68 || !wordAt(before, 0, "SELECT") ||
        cursor - before.front().range.begin > 1024) return;
    const auto next = nextCompletionToken();
    if (next == tokens.end() || (next->kind != TokenKind::End && !isSymbol(*next, ";"))) return;
    const auto first = std::lower_bound(tokens.begin(), tokens.end(), before.front().range.begin,
        [](const auto &token, std::size_t offset) { return token.range.begin < offset; });
    for (auto it = first; it != tokens.end() && it->range.begin < cursor; ++it)
      if (it->kind == TokenKind::Comment) return;
    std::size_t i = 1;
    if (wordAt(before, i, "DISTINCT") || wordAt(before, i, "ALL")) ++i;
    const auto placeholder = fold(before[i].value);
    std::vector<SourceRange> sites;
    for (;;) {
      if (i + 2 >= before.size() || !wordAt(before, i, placeholder) || !isSymbol(before[i + 1], ".") ||
          (sites.empty() ? !isSymbol(before[i + 2], "*") : !ident(before[i + 2]))) return;
      sites.push_back(before[i].range);
      i += 3;
      if (wordAt(before, i, "FROM")) break;
      if (i >= before.size() || !isSymbol(before[i], ",")) return;
      ++i;
    }
    ++i;
    if (i + 2 == before.size() && ident(before[i]) && isSymbol(before[i + 1], ".")) i += 2;
    if (i == before.size()) result.projectionAliasSites = std::move(sites);
  }

void Completer::relations() {
    if (nameSite.informixRemoteRelation) return;
    const auto kind = nameSite.kind;
    const bool onlyFunctions = kind == NameCompletionKind::RowFunction;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && qualifier.empty() && !quotedPrefix && !onlyFunctions &&
        kind != NameCompletionKind::SqlServerAlterIndexRelation && !privilegeRelation) {
      const auto &tables = routineHeader ? routine.sqlServerLocalTables : names.sqlServerTables;
      if (tables)
        for (const auto &entry : *tables) {
          stop();
          const auto name = routineHeader && !entry.variable.empty()
              ? sqlServerVariableSpelling(entry.origin, entry.name()) : entry.name();
          add(name, name, entry.readOnly ? "read-only table parameter" : "table variable declared earlier in this batch",
              CompletionKind::Table, 150);
        }
      if (parameterPrefix || nameSite.sqlServerTableVariable) return;
    }
    const bool physicalRelation = nameSite.informixDatabase.has_value() ||
                                  privilegeRelation || kind == NameCompletionKind::LockRelation ||
                                  kind == NameCompletionKind::SqlServerAlterIndexRelation;
    const bool triggerSources = sqlServerTriggerBody() && qualifier.empty() && !physicalRelation &&
                                !parameterPrefix && !nameSite.sqlServerTableVariable;
    if (triggerSources) {
      const auto n = before.size();
      const bool recoveredSource = kind == NameCompletionKind::None && n &&
          (wordAt(before, n - 1, "JOIN") || wordAt(before, n - 1, "APPLY") ||
           (wordAt(before, n - 1, "FROM") && !(n > 1 && wordAt(before, n - 2, "DELETE"))));
      if (kind == NameCompletionKind::RowSource || recoveredSource) {
        add("inserted", spelling("inserted", quotedPrefix), "trigger INSERTED rowset", CompletionKind::Table, 150);
        add("deleted", spelling("deleted", quotedPrefix), "trigger DELETED rowset", CompletionKind::Table, 150);
      }
    }
    const bool localOracle = automaticOracleSource();
    const auto nextTokIt = nextCompletionToken();
    const Token *nextTokPtr = (nextTokIt != tokens.end()) ? &(*nextTokIt) : nullptr;
    TableAliasSiteContext aliasCtx;
    aliasCtx.dialect = dialect;
    aliasCtx.nameSiteKind = kind;
    aliasCtx.privilegeRelation = privilegeRelation;
    aliasCtx.routineHeader = routineHeader;
    aliasCtx.parameterPrefix = parameterPrefix;
    aliasCtx.followingDot = followingDot;
    aliasCtx.before = &before;
    aliasCtx.visible = &visible;
    aliasCtx.nextToken = nextTokPtr;
    aliasCtx.options = &options;
    const TableAliasSite aliasSite = classifyTableAliasSite(aliasCtx);
    const bool emitTableAlias = autoTableAliasActive(aliasSite, options.autoTableAlias);
    const std::unordered_set<std::string> usedAliasesLower =
        emitTableAlias ? collectUsedTableAliasesLower(visible) : std::unordered_set<std::string>{};
    auto addWithAlias = [&](std::string lbl, std::string ins, std::string detail,
                            CompletionKind ck, int prio, std::string_view aliasBase,
                            SourceRange rep = {std::size_t(-1), std::size_t(-1)},
                            std::string_view filterText = {}, std::string_view comment = {}) {
      std::size_t caretPos = std::string::npos;
      std::size_t selLen = 0;
      if (emitTableAlias) {
        appendAutoTableAlias(dialect, aliasBase, usedAliasesLower, options, ins, caretPos, selLen);
      }
      add(std::move(lbl), std::move(ins), std::move(detail), ck, prio, caretPos, selLen, rep, filterText, comment);
    };
    std::set<std::string> visibleCtes;
    if (qualifier.empty() && !onlyFunctions && kind != NameCompletionKind::Relation && !physicalRelation) {
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || localOracle) {
        for (const auto &cte : ctes) visibleCtes.insert(relationKey(cte));
        for (const auto &cte : nameSite.ctes) visibleCtes.insert(relationKey(cte));
      }
      const bool nativeMySqlWith = dialectMatches(dialect, DialectCompletionTag::MySql) && options.language.extension == SqlExtension::None &&
          kind != NameCompletionKind::None;
      if (!nativeMySqlWith)
        for (const auto &cte : ctes)
          addWithAlias(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130, cte);
      for (const auto &cte : nameSite.ctes)
        addWithAlias(cte, spelling(cte, quotedPrefix), "CTE", CompletionKind::Table, 130, cte);
    }
    if ((dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird)) &&
        (kind == NameCompletionKind::RowSource || onlyFunctions))
      functions(Invocation::RowSource);
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && kind != NameCompletionKind::Relation && !physicalRelation &&
        kind != NameCompletionKind::TableQuery && (qualifier.empty() ||
        (qualifier.size()==1 && qualifier.front()=="pg_catalog"))) {
      const bool opened = openingParenthesisFollows();
      for (const auto *function:{"generate_series","unnest"}) {
        const auto name=spelling(function,quotedPrefix);
        add(function,name+(opened?"":"()"),"PostgreSQL set-returning function",CompletionKind::Function,105,
            name.size()+(opened?0:1));
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::Sqlite) && (kind == NameCompletionKind::RowSource || onlyFunctions) &&
        qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto walk : {SqliteJsonWalkKind::Each, SqliteJsonWalkKind::Tree,
                              SqliteJsonWalkKind::BinaryEach, SqliteJsonWalkKind::BinaryTree}) {
        if (!sqliteJsonWalkAvailable(options.language, walk)) continue;
        const std::string function(sqliteJsonWalkName(walk));
        const auto name = spelling(function, quotedPrefix);
        add(function, name + (opened ? "" : "()"), "SQLite JSON row source", CompletionKind::Function,
            115, name.size() + (opened ? 0 : 1));
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::H2) && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.size() <= 1) {
      const bool opened = openingParenthesisFollows();
      for (const auto *entry : {"SYSTEM_RANGE", "GENERATE_SERIES", "UNNEST", "TABLE", "TABLE_DISTINCT"}) {
        const std::string_view function(entry);
        if (!qualifier.empty() && function != "SYSTEM_RANGE" && function != "GENERATE_SERIES") continue;
        const std::string name = entry;
        add(name, name + (opened ? "" : "()"), "H2 row function", CompletionKind::Function, 115,
            name.size() + (opened ? 0 : 1));
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::Snowflake) && !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      if (kind == NameCompletionKind::RowFunction)
        add("FLATTEN", opened ? "FLATTEN" : "FLATTEN(INPUT => )", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 7 : 17);
      else if (kind == NameCompletionKind::RowSource)
        add("TABLE", opened ? "TABLE" : "TABLE(FLATTEN(INPUT => ))", "Snowflake semi-structured row source",
            CompletionKind::Function, 115, opened ? 5 : 23);
    }
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && qualifier.empty() && !onlyFunctions) trinoCatalogPrefixes();
    if (options.language.extension == SqlExtension::ClickHouse &&
        (kind == NameCompletionKind::RowSource || onlyFunctions) && qualifier.empty() && !quotedPrefix &&
        (cursorQuery ? cursorQuery->kind == StatementKind::Select : wordAt(before, 0, "SELECT"))) {
      const bool opened = openingParenthesisFollows();
      add("merge", opened ? "merge" : "merge('')", "ClickHouse table name pattern",
          CompletionKind::Function, 115, opened ? 5 : 7);
    }
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && kind == NameCompletionKind::RowSource &&
        !quotedPrefix && qualifier.empty()) {
      const bool opened = openingParenthesisFollows();
      add("UNNEST", opened ? "UNNEST" : "UNNEST()", "Trino ARRAY / MAP row source",
          CompletionKind::Function, 115, opened ? 6 : 7);
    }
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
      const auto lead = before.empty() ? std::string{} : fold(before.back().value);
      const bool querySource = lead == "FROM" || lead == "JOIN" || lead == "APPLY" ||
                               lead == "." || lead == ",";
      if (kind == NameCompletionKind::RowSource || onlyFunctions ||
          (!physicalRelation && kind == NameCompletionKind::None && querySource))
        functions(Invocation::RowSource);
    }
    if (!catalog) return;
    if (onlyFunctions) {
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) catalogPrefixes();
      return;
    }
    const bool synonyms = !physicalRelation &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym);
    if (synonyms && !localOracle) objects(CatalogObjectKind::Synonym);
    std::set<std::string> schemas;
    // Retain qualified alternatives outside the written path. Rank visible
    // relations below CTEs, without manufacturing a binding for $user.
    std::set<std::string> pathOwners;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && qualifier.empty() && names.postgresSearchPath &&
        !names.postgresSearchPathUnknown && names.postgresSearchPath->size() <= 64) {
      for (const auto &entry : *names.postgresSearchPath) {
        if (entry.name == "$user") break;
        if (!entry.name.empty()) pathOwners.insert(entry.name);
      }
    }
    const auto listing = matchingRelations({}, schemas);
    if (!listing.empty()) projectionAliasSites();
    const bool cachedListing = !listing.empty() && !catalog->current();
    for (const auto &table : listing) {
      stop();
      if (!table.schema.empty())
        schemas.insert(table.schema);
      const auto &ns = mysqlDatabaseQualifier() ? table.database : table.schema;
      if (!catalogQualifierMatches(table.database, table.schema)) continue;
      // Keep a physical dbo.inserted reachable without inserting a name that
      // would resolve to a read-only rowset instead, even in a write slot.
      const bool shadowed = (triggerSources && sqlServerTriggerRowsetName(table.name)) ||
          (!visibleCtes.empty() && visibleCtes.count(relationKey(table.name)));
      if (shadowed && table.schema.empty()) continue;
      const bool qualify = shadowed || qualifiesCatalogName(table.schema);
      auto label = qualify ? table.schema + "." + table.name : table.name;
      auto insert = spelling(table.name, quotedPrefix);
      auto replacement = result.replacement;
      std::string_view filterText;
      const bool temporary = table.sessionTemporary ||
          (tempDbTable(table.database, table.name, table.kind) && key(table.schema) == "DBO");
      if (sqlServerSchemaGap() && !temporary && (key(table.database) != key(names.database) || names.schema.empty())) {
        // The remote default is unknown. Offer an explicit schema, replacing
        // only the second dot and the name, never an intervening comment.
        if (!includeSchemaGap(replacement)) continue;
        label = table.schema + "." + table.name;
        filterText = table.name;
        insert = spelling(table.schema, true) + "." + insert;
      } else if (qualify) {
        insert = spelling(table.schema) + "." + insert;
        if (shadowed || nameSite.sqlServerSchemaBoundModule) filterText = table.name;
      }
      int priority = 125;
      if (qualifier.empty()) {
        const bool activeDbOnly = mysqlDatabaseQualifier();
        const bool inActiveScope = activeDbOnly
            ? (!names.database.empty() && (table.database.empty() || sameScope(table.database, names.database)))
            : (!names.schema.empty() && !table.schema.empty() && sameScope(table.schema, names.schema) &&
               (names.database.empty() || table.database.empty() || sameScope(table.database, names.database)));
        const bool inSystemScope = !inActiveScope &&
            isSystemScopeName(activeDbOnly ? table.database : table.schema);
        if (inActiveScope) priority = 129;
        else if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !inSystemScope &&
                 pathOwners.count(table.schema)) priority = 127;
        else if (inSystemScope) priority = 116;
      }
      addWithAlias(label, insert, ns + (cachedListing ? " · cached" : ""),
                   table.kind == ObjectKind::Table ? CompletionKind::Table
                     :table.kind==ObjectKind::MaterializedView?CompletionKind::MaterializedView:CompletionKind::View,
                   priority, table.name, replacement, filterText, table.comment);
    }
    if (synonyms && localOracle) {
      // CTEs and current-owner relations bind before public synonyms.
      auto occupied = std::move(visibleCtes);
      for (const auto &table : listing) occupied.insert(relationKey(table.name));
      objects(CatalogObjectKind::Synonym, {}, &occupied);
    }
    if (qualifier.empty())
      for (const auto &schema : schemas) {
        const int prio = sameScope(schema, names.schema) ? 120
                       : isSystemScopeName(schema) ? 114 : 118;
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, prio);
      }
    catalogPrefixes();
  }

void Completer::catalogPrefixes() {
    if (!catalog || parameterPrefix ||
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) && expect == Expect::Relation && openingParenthesisFollows())) return;
    // In a scalar expression, resolving a column or a callable is stronger
    // evidence than the first component of a possible function path.
    const int schemaPriority = expect == Expect::Expression ? 82 : 118;
    const int databasePriority = expect == Expect::Expression ? 80 : 120;
    if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || (names.olapCatalogs && names.separateMySqlSchema)) && qualifier.empty()) {
      if (!names.schema.empty())
        add(names.schema, spelling(names.schema, quotedPrefix) + qualifierSuffix(), "schema",
            CompletionKind::Schema, schemaPriority + 2);
      for (const auto &schema : namespaceNames(names, CatalogObjectKind::Schema, names.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema", CompletionKind::Schema,
            isSystemScopeName(schema) ? schemaPriority - 4 : schemaPriority);
    }
    if (nameSite.sqlServerSchemaBoundModule) return;
    if (qualifier.empty() && (mysqlDatabaseQualifier() || names.olapCatalogs || dialectMatches(dialect, DialectCompletionTag::SqlServer))) {
      if (!prefix.empty() && !names.database.empty())
        add(names.database, spelling(names.database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, databasePriority + 2);
      // A suppressed current name must not consume the peer listing cap.
      for (const auto &database : namespaceNames(names, CatalogObjectKind::Database, names.database))
        add(database, spelling(database, quotedPrefix) + qualifierSuffix(), "database",
            CompletionKind::Database, isSystemScopeName(database) ? databasePriority - 4 : databasePriority);
    } else if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino) || names.olapCatalogs) &&
               qualifier.size() == 1) {
      auto target = names;
      if (names.olapCatalogs) target.separateMySqlSchema = true;
      target.database = qualifier.front();
      if (target.database != names.database) target.schema.clear();
      if (!target.schema.empty())
        add(target.schema, spelling(target.schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
      for (const auto &schema : namespaceNames(target, CatalogObjectKind::Schema, target.schema))
        add(schema, spelling(schema, quotedPrefix) + qualifierSuffix(), "schema of " + target.database,
            CompletionKind::Schema, 90);
    }
  }

void Completer::sqlServerFunctionPrefixes() {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || !catalog || expect != Expect::Expression ||
        (!expressionSlot && !nameSite.expression) || parameterPrefix || sqlServerInstanceMethod ||
        nameSite.sqlServerStaticMethod || nameSite.sqlServerFullText != SqlServerFullTextCompletion::None ||
        qualifier.size() > 1 || (qualifier.empty() && prefix.empty()) || openingParenthesisFollows())
      return;
    // A visible alias followed by a dot is a row, even if the server also
    // has a database with the same spelling. Keep column completion local.
    if (!qualifier.empty()) {
      const auto owner = relationKey(qualifier.front());
      for (const auto &sourceTable : visible) {
        stop();
        if (relationKey(sourceTable.alias) == owner) return;
      }
    }
    catalogPrefixes();
  }

std::vector<CatalogObjectDefinition> Completer::rankedObjects(
    const NameResolutionContext &lookup, CatalogObjectKind kind, CompletionKind completion,
    const ObjectLabel &labelFor) {
  if (!catalog) return {};
  return rankedNames(completion,
      [&](std::size_t count, const auto &matches) {
        return catalog->matchingObjects(lookup, kind, count,
            [&](const auto &database, const auto &schema, const auto &name, const auto &parent) {
              stop();
              if (!labelFor) return matches(name);
              const auto label = labelFor(database, schema, name, parent);
              return label && matches(*label);
            });
      });
}

std::vector<std::string> Completer::rankedTableObjects(const std::vector<std::string> &table,
    CatalogObjectKind kind, const TableObjectNameFilter &eligible) {
  if (!catalog || table.empty()) return {};
  const auto completion = kind == CatalogObjectKind::Statistic ? CompletionKind::Statistic : CompletionKind::Index;
  return rankedNames(completion,
      [&](std::size_t count, const auto &matches) {
        return catalog->matchingTableObjects(names, table, kind, count, [&](const auto &name) {
          stop();
          return (!eligible || eligible(name)) && matches(name);
        });
      });
}

void Completer::objects(CatalogObjectKind kind, std::optional<bool> tableValued,
                        const std::set<std::string> *oracleSourceNames) {
    if(!catalog)return;
    if (qualifier.empty() && ((kind == CatalogObjectKind::Database &&
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) || mysqlDatabaseQualifier())) ||
        (kind == CatalogObjectKind::Schema && dialectMatches(dialect, DialectCompletionTag::SqlServer)))) {
      const bool databases = kind == CatalogObjectKind::Database;
      for (const auto &name : namespaceNames(names, kind))
        add(name, spelling(name, quotedPrefix), databases ? "database" : "schema",
            databases ? CompletionKind::Database : CompletionKind::Schema, 125);
      return;
    }
    const auto publicSynonym = kind == CatalogObjectKind::Synonym &&
        nameSite.kind == NameCompletionKind::OracleSynonym ? nameSite.oraclePublicSynonym : std::optional<bool>{};
    const bool tenantObject = kind == CatalogObjectKind::TableGroup;
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && qualifier.empty() && kind != CatalogObjectKind::Database)
      trinoCatalogPrefixes();
    if (tenantObject && !qualifier.empty()) return;
    // SHOW CREATE and REFRESH resolve typed objects rather than generic
    // relation slots, but their catalog and database prefixes are identical.
    const bool olapPath = names.olapCatalogs &&
        (kind == CatalogObjectKind::Table || kind == CatalogObjectKind::View ||
         kind == CatalogObjectKind::MaterializedView || kind == CatalogObjectKind::Procedure);
    if (olapPath) catalogPrefixes();
    else if (qualifier.empty() && (!oracleSourceNames || !prefix.empty()) &&
       kind!=CatalogObjectKind::Schema && kind!=CatalogObjectKind::Database && !tenantObject && !publicSynonym.value_or(false)) {
      const auto owner = mysqlDatabaseQualifier() ? CatalogObjectKind::Database : CatalogObjectKind::Schema;
      for (const auto &space : namespaceNames(names, owner))
        add(space, spelling(space, quotedPrefix) + qualifierSuffix(), "namespace", CompletionKind::Schema, 105);
    }
    const auto labelFor = [&](const std::string &database, const std::string &schema,
                              const std::string &name, const std::string &) -> std::optional<std::string> {
      if (kind == CatalogObjectKind::Synonym && dialectMatches(dialect, DialectCompletionTag::Oracle)) {
        const bool isPublic = schema == "PUBLIC";
        if (oracleSourceNames && ((!isPublic && !schema.empty() && schema != names.schema) ||
            oracleSourceNames->count(relationKey(name)))) return {};
        if (publicSynonym && *publicSynonym != isPublic) return {};
        if (isPublic) {
          if (!qualifier.empty()) return {};
          return name;
        }
      }
      if (!catalogQualifierMatches(database, schema)) return {};
      if (qualifier.empty() && kind != CatalogObjectKind::Schema && kind != CatalogObjectKind::Database &&
          !tenantObject && !schema.empty() && key(schema) != key(names.schema) && !mysqlDatabaseQualifier())
        return schema + "." + name;
      return name;
    };
    // A TVP needs READONLY only in a formal parameter. Reuse the
    // catalog's typed shape, never the detail string or the type's name.
    const bool parameterType = dialectMatches(dialect, DialectCompletionTag::SqlServer) && kind == CatalogObjectKind::Type &&
                               routineSite.sqlServerParameterType;
    bool appendReadOnly = false, scalarOnly = false;
    if (parameterType) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End) {
        appendReadOnly = skipHorizontal(result.replacement.end) == source.size();
      } else {
        // Leave existing modifiers, partially typed suffixes and comments
        // in the buffer. The replacement covers only the chosen type name.
        const auto modifier = next->kind == TokenKind::Word ? fold(next->value) : std::string{};
        appendReadOnly = isSymbol(*next, ",") || isSymbol(*next, ")") ||
                         modifier == "AS" || modifier == "WITH";
        scalarOnly = isSymbol(*next, "=") || modifier == "OUT" || modifier == "OUTPUT";
      }
    }
    auto emit=[&](const CatalogObjectDefinition &o, CompletionKind completion){
      stop();
      const auto visible = labelFor(o.database, o.schema, o.name, o.parent);
      if (!visible) return;
      const auto &label = *visible;
      auto insert = (label == o.name ? std::string{} : spelling(o.schema) + ".") + spelling(o.name, quotedPrefix);
      auto detail = o.parent.empty() ? o.detail : o.parent + " · " + o.detail;
      if (parameterType && o.sqlServerTableType) {
        if (scalarOnly || !options.language.sqlServerAtLeast(10)) return;
        if (appendReadOnly) {
          const bool lower = options.keywordCase == KeywordCase::Lower ||
              (options.keywordCase == KeywordCase::Preserve && prefix != fold(prefix));
          insert += lower ? " readonly" : " READONLY";
        }
      }
      if (completion == CompletionKind::Synonym && o.oracleSynonym) {
        const auto &target = *o.oracleSynonym;
        detail = o.schema == "PUBLIC" ? "public synonym" : "synonym";
        if (target.remote) detail += " · remote";
        if (!target.target.empty()) {
          detail += " → ";
          for (std::size_t i = 0; i < target.target.size(); ++i) {
            if (target.target[i].empty()) continue;
            if (i && !target.target[i - 1].empty()) detail += ".";
            detail += spelling(target.target[i]);
          }
        }
      }
      if (!catalog->current()) detail += " · cached";
      int objPriority = 125;
      if (qualifier.empty()) {
        if (kind == CatalogObjectKind::Database || kind == CatalogObjectKind::Schema) {
          const auto &active = kind == CatalogObjectKind::Database ? names.database : names.schema;
          if (sameScope(o.name, active)) objPriority = 127;
          else if (isSystemScopeName(o.name)) objPriority = 116;
        } else {
          const bool activeDbOnly = mysqlDatabaseQualifier();
          const bool inActiveScope = activeDbOnly
              ? (!names.database.empty() && (o.database.empty() || sameScope(o.database, names.database)))
              : (!names.schema.empty() && !o.schema.empty() && sameScope(o.schema, names.schema) &&
                 (names.database.empty() || o.database.empty() || sameScope(o.database, names.database)));
          if (inActiveScope) objPriority = 129;
          else if (isSystemScopeName(activeDbOnly ? o.database : o.schema)) objPriority = 116;
        }
      }
      add(label,insert,std::move(detail),completion,objPriority,
          std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, o.comment);
    };
    if(kind==CatalogObjectKind::Table || kind==CatalogObjectKind::View || kind==CatalogObjectKind::MaterializedView) {
      const auto type = kind == CatalogObjectKind::Table ? ObjectKind::Table
          : kind == CatalogObjectKind::View ? ObjectKind::View : ObjectKind::MaterializedView;
      const auto completion = type == ObjectKind::Table ? CompletionKind::Table
          : type == ObjectKind::View ? CompletionKind::View : CompletionKind::MaterializedView;
      std::set<std::string> schemas;
      for (const auto &table : matchingRelations(type, schemas)) {
        CatalogObjectDefinition object{kind, table.database, table.schema, table.name, {}, {}};
        object.comment = table.comment;
        emit(object, completion);
      }
      return;
    }
    if(kind==CatalogObjectKind::Function || kind==CatalogObjectKind::Procedure) {
      const auto needle = fold(prefix);
      auto list = catalog->matchingRoutines(qualifiedCatalogContext(), kind == CatalogObjectKind::Procedure,
                                            options.maxCatalogEntries + 1,
          [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
            stop();
            return package.empty() && catalogQualifierMatches(database, schema) &&
                   nameMatch(catalogLabel(schema, name), needle, true).has_value();
          });
      result.truncated|=list.size()>options.maxCatalogEntries;
      for(std::size_t i=0;i<std::min(list.size(),options.maxCatalogEntries);++i) {
        const auto &r = list[i];
        if (tableValued && (r.kind == RoutineKind::TableFunction) != *tableValued) continue;
        CatalogObjectDefinition object{kind, r.database, r.schema, r.name, {},
            std::to_string(r.minArguments) + "…" + std::to_string(r.maxArguments) + " arguments"};
        object.comment = r.comment;
        emit(object, kind == CatalogObjectKind::Function ? CompletionKind::Function : CompletionKind::Procedure);
      }
      return;
    }
    static const std::map<CatalogObjectKind,CompletionKind> kinds={
      {CatalogObjectKind::Database,CompletionKind::Database},{CatalogObjectKind::Schema,CompletionKind::Schema},
      {CatalogObjectKind::Index,CompletionKind::Index},{CatalogObjectKind::Sequence,CompletionKind::Sequence},
      {CatalogObjectKind::Trigger,CompletionKind::Trigger},{CatalogObjectKind::Type,CompletionKind::Type},
      {CatalogObjectKind::Synonym,CompletionKind::Synonym},{CatalogObjectKind::Package,CompletionKind::Package},
      {CatalogObjectKind::Event,CompletionKind::Event},{CatalogObjectKind::Role,CompletionKind::Keyword},
      {CatalogObjectKind::TableGroup,CompletionKind::TableGroup},
      {CatalogObjectKind::Tablespace,CompletionKind::Schema},
      {CatalogObjectKind::Publication,CompletionKind::Keyword},{CatalogObjectKind::Subscription,CompletionKind::Keyword},
      {CatalogObjectKind::ChangeStream,CompletionKind::Keyword},
      {CatalogObjectKind::Projection,CompletionKind::Table}};
    auto found=kinds.find(kind);if(found==kinds.end())return;
    auto lookup = qualifiedCatalogContext();
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && kind == CatalogObjectKind::Database) lookup.database.clear();
    const auto listing = rankedObjects(lookup, kind, found->second, labelFor);
    // Offer private synonyms first regardless of catalog order. Identical
    // insertion spellings are deduplicated by add(), retaining the local target.
    if (oracleSourceNames)
      for (const auto &object : listing)
        if (object.schema != "PUBLIC") emit(object, found->second);
    for (const auto &object : listing)
      if (!oracleSourceNames || object.schema == "PUBLIC") emit(object, found->second);
  }

void Completer::oracleSequenceValues() {
    if (!catalog || !detail::oracleSequenceProfile({dialect, options.language.extension}) ||
        parameterPrefix || qualifier.size() > 2 || (!expressionSlot && !routineSite.scalarVariable)) return;
    if (!options.suggestSequenceNames && qualifier.empty()) return;
    if (skipOracleMemberScan()) return;
    if (cursorQuery && !routineSite.scalarVariable) {
      if (!oracleSequenceCursor) return;
      const auto allowed = detail::oracleSequenceSlots(*cursorQuery, oracleSequenceProjection, options.language,
                                                       [&] { stop(); });
      if (oracleSequenceCursor >= allowed.size() || !allowed[oracleSequenceCursor]) return;
    }
    const auto memberOf = [&](const std::string &schema, const std::string &name) {
      return (qualifier.size() == 1 && qualifier.front() == name && (schema.empty() || schema == names.schema)) ||
             (qualifier.size() == 2 && qualifier.front() == schema && qualifier.back() == name);
    };
    // In seq.ne| the prefix belongs to NEXTVAL, not to the sequence.
    // Resolve the owner independently, even if sequence-name hints are off.
    std::vector<CatalogObjectDefinition> sequenceNames;
    if (!qualifier.empty())
      sequenceNames = catalog->matchingObjects(names, CatalogObjectKind::Sequence, 1,
          [&](const auto &, const auto &schema, const auto &name, const auto &) {
            stop();
            return memberOf(schema, name);
          });
    if (options.suggestSequenceNames && qualifier.size() < 2) {
      auto candidates = rankedObjects(names, CatalogObjectKind::Sequence, CompletionKind::Sequence,
          [&](const auto &, const auto &schema, const auto &name, const auto &) -> std::optional<std::string> {
            if (memberOf(schema, name) || (!qualifier.empty() && qualifier.front() != schema)) return {};
            return qualifier.empty() && !schema.empty() && schema != names.schema ? schema + "." + name : name;
          });
      sequenceNames.insert(sequenceNames.end(), std::make_move_iterator(candidates.begin()),
                           std::make_move_iterator(candidates.end()));
    }
    for (const auto &sequence : sequenceNames) {
      stop();
      const std::string detail = sequence.schema.empty() ? "sequence" : "sequence · " + sequence.schema;
      const bool inCurrentSchema = sequence.schema.empty() || sequence.schema == names.schema;
      if (memberOf(sequence.schema, sequence.name)) {
        for (const std::string member : {"NEXTVAL", "CURRVAL"}) {
          const auto shadowed = [&](const auto &relation) {
            const bool matching = qualifier.size() == 1 ? qualifier.front() == relation.alias :
                relation.table.alias.empty() && qualifier == relation.table.name;
            if (!matching) return false;
            const auto table = definition(relation);
            return !table || !table->complete || std::any_of(table->columns.begin(), table->columns.end(),
                [&](const auto &column) { return column.name == member; });
          };
          if (!std::any_of(visible.begin(), visible.end(), shadowed))
            add(member, spelling(member, quotedPrefix), detail, CompletionKind::Sequence, 133,
                std::string::npos, 0, result.replacement, {}, sequence.comment);
        }
      } else if (options.suggestSequenceNames &&
                 (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == sequence.schema))) {
        const bool qualify = qualifier.empty() && !inCurrentSchema;
        const auto label = qualify ? sequence.schema + "." + sequence.name : sequence.name;
        const auto insert = qualify ? spelling(sequence.schema) + "." + spelling(sequence.name, quotedPrefix)
                                    : spelling(sequence.name, quotedPrefix);
        const int seqPriority = sameScope(sequence.schema, names.schema) || sequence.schema.empty() ? 123
                              : isSystemScopeName(sequence.schema) ? 116 : 121;
        add(label, insert + qualifierSuffix(), detail, CompletionKind::Sequence, seqPriority,
            std::string::npos, 0, result.replacement, {}, sequence.comment);
      }
    }
  }

auto Completer::oracleCollectionMembers(Invocation site) -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::Oracle) || options.language.extension != SqlExtension::None ||
        !routineHeader || parameterPrefix || qualifier.empty() || qualifier.size() > 2 ||
        (site != Invocation::Expression && site != Invocation::Procedure) ||
        (routineQueryContext && routineQueryContext->environment == SemanticEnvironment::Sql)) return false;
    const bool procedure = site == Invocation::Procedure;
    const DialectProfile profile{dialect, options.language.extension};
    for (auto scope = visibleRoutineScope(); scope; scope = ideRoutineScopeParent(routine, scope)) {
      const auto *syms = ideRoutineScopeSymbols(routine, scope);
      if (!syms) continue;
      for (const auto id : *syms) {
        stop();
        const auto *symbol = ideRoutineSymbolAt(routine, id);
        if (!symbol) continue;
        const auto facts = inspectIdeRoutineSymbolFacts(routine, id, cursor, profile);
        if (key(symbol->name) != key(qualifier.back()) || !facts.visibleAtCursor ||
            !facts.visibleInSql ||
            (qualifier.size() == 2 && key(facts.scopeLabel) != key(qualifier.front())))
          continue;
        const auto kindOpt = resolveIdeOracleCollectionKind(
            routine, id, [](const std::vector<std::string> &tname) { return oracleSystemVarray(tname); });
        if (!kindOpt) return false;
        const auto kind = *kindOpt;
        if (procedure && !facts.isWritable) return true;
        const bool opened = openingParenthesisFollows();
        for (const auto &method : oracleCollectionMethods) {
          if (method.procedure() != procedure || !method.maxArguments(kind)) continue;
          const std::string name(method.name);
          // Collection methods such as EXISTS and DELETE are syntax here.
          const auto insert = quotedPrefix ? quote(name) : name;
          const bool arguments = method.minimum && !opened;
          add(name, arguments ? insert + "()" : insert, "PL/SQL collection method",
              procedure ? CompletionKind::Procedure : CompletionKind::Function, 154,
              arguments ? insert.size() + 1 : insert.size());
        }
        return true;
      }
    }
    return false;
  }

} // namespace quesail::sql::compiler::completion_detail
