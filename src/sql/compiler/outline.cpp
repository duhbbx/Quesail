#include "doris_signature.hpp"
#include "olap_explain.hpp"
#include "outline_internal.hpp"
#include "sqlserver_alter_index.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/ide_outline_bridge.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "conversion_internal.hpp"
#include "parser.hpp"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
using namespace outline_detail;

const char *constraintLabel(ConstraintKind kind) {
  switch (kind) {
  case ConstraintKind::PrimaryKey: return "PRIMARY KEY";
  case ConstraintKind::Unique: return "UNIQUE";
  case ConstraintKind::ForeignKey: return "FOREIGN KEY";
  case ConstraintKind::Check: return "CHECK";
  case ConstraintKind::Exclude: return "EXCLUDE";
  }
  return "CONSTRAINT";
}

const ModelStatement *modelQueryAt(const Compilation &parsed, QueryId id) {
  return (id && id <= parsed.model.queries.size()) ? &parsed.model.at(id - 1) : nullptr;
}

SourceRange modelExprRange(const ModelStatement &sql, ExprId id) {
  return (id && id < sql.expressions.size()) ? sql.expressions[id].origin : SourceRange{};
}

bool tokenMatchesIdent(const Token &tok, std::string_view name) {
  if (tok.kind != TokenKind::Word && tok.kind != TokenKind::Identifier) return false;
  std::string_view val = tok.value;
  if (val.size() >= 2 &&
      ((val.front() == '"' && val.back() == '"') ||
       (val.front() == '`' && val.back() == '`') ||
       (val.front() == '[' && val.back() == ']'))) {
    val = val.substr(1, val.size() - 2);
  }
  return val.size() == name.size() && asciiUpper(val) == asciiUpper(name);
}

SourceRange findQualifiedRange(const std::vector<Token> &tokens,
                               const std::vector<std::string> &parts,
                               std::size_t fromOffset,
                               std::size_t searchEnd,
                               SourceRange fallback) {
  if (parts.empty()) return fallback;
  const std::size_t n = tokens.size();
  for (std::size_t i = 0; i < n; ++i) {
    if (tokens[i].range.begin < fromOffset) continue;
    if (searchEnd > fromOffset && tokens[i].range.begin >= searchEnd) break;
    if (!tokenMatchesIdent(tokens[i], parts.front())) continue;
    std::size_t cur = i;
    bool ok = true;
    for (std::size_t p = 1; p < parts.size(); ++p) {
      if (cur + 2 >= n || tokens[cur + 1].kind != TokenKind::Symbol || tokens[cur + 1].value != "." ||
          !tokenMatchesIdent(tokens[cur + 2], parts[p])) {
        ok = false;
        break;
      }
      cur += 2;
    }
    if (ok) {
      const SourceRange found{tokens[i].range.begin, tokens[cur].range.end};
      if (searchEnd <= fromOffset || found.end <= searchEnd) return found;
    }
  }
  return fallback;
}

std::string stripIdentQuotes(std::string_view val) {
  if (val.size() >= 2 &&
      ((val.front() == '"' && val.back() == '"') ||
       (val.front() == '`' && val.back() == '`') ||
       (val.front() == '[' && val.back() == ']'))) {
    return std::string(val.substr(1, val.size() - 2));
  }
  return std::string(val);
}

std::string sourceIdentifierAt(const Compilation &parsed,
                               const std::string &name,
                               SourceRange range) {
  if (name.empty()) return name;
  for (const auto &tok : parsed.tokens) {
    if (range.end > range.begin) {
      if (tok.range.begin < range.begin) continue;
      if (tok.range.begin >= range.end) break;
    }
    if (tokenMatchesIdent(tok, name)) return stripIdentQuotes(tok.value);
  }
  return name;
}

std::string sourceQualifiedAt(const Compilation &parsed,
                              const std::vector<std::string> &parts,
                              SourceRange range) {
  if (parts.empty()) return {};
  auto tryMatch = [&](std::size_t startPart) -> std::optional<std::string> {
    const std::size_t n = parsed.tokens.size();
    for (std::size_t i = 0; i < n; ++i) {
      if (range.end > range.begin) {
        if (parsed.tokens[i].range.begin < range.begin) continue;
        if (parsed.tokens[i].range.begin >= range.end) break;
      }
      if (!tokenMatchesIdent(parsed.tokens[i], parts[startPart])) continue;
      std::size_t cur = i;
      std::string out = stripIdentQuotes(parsed.tokens[i].value);
      bool ok = true;
      for (std::size_t p = startPart + 1; p < parts.size(); ++p) {
        if (cur + 2 >= n || parsed.tokens[cur + 1].kind != TokenKind::Symbol ||
            parsed.tokens[cur + 1].value != "." ||
            !tokenMatchesIdent(parsed.tokens[cur + 2], parts[p])) {
          ok = false;
          break;
        }
        out += '.';
        out += stripIdentQuotes(parsed.tokens[cur + 2].value);
        cur += 2;
      }
      if (ok) return out;
    }
    return std::nullopt;
  };
  if (auto matched = tryMatch(0)) return *matched;
  if (parts.size() >= 2) {
    if (auto suffix = tryMatch(1)) return *suffix;
  }
  return joinedName(parts);
}

SourceRange modelCteRange(const Compilation &parsed,
                          const ModelStatement::CTE &cte,
                          const ModelStatement *cteQuery) {
  if (!cteQuery) return {};
  SourceRange r = cteQuery->origin;
  const std::size_t limit = cte.columnOrigins.empty() ? cteQuery->origin.begin : cte.columnOrigins.front().begin;
  for (std::size_t i = parsed.tokens.size(); i > 0; --i) {
    const auto &tok = parsed.tokens[i - 1];
    if (tok.range.end > limit) continue;
    if (tokenMatchesIdent(tok, cte.name)) {
      r.begin = tok.range.begin;
      break;
    }
  }
  if (cte.search && cte.search->origin.end > r.end) r.end = cte.search->origin.end;
  if (cte.cycle && cte.cycle->origin.end > r.end) r.end = cte.cycle->origin.end;
  return r;
}

} // namespace

void outline_detail::OutlineBuilder::syntax(Node &root, const Compilation &parsed, const ModelStatement &sql,
                                            std::size_t shift, std::size_t depth, std::size_t outerLocks) {
  if (!room(depth)) return;
  auto child = [&](std::string label, SourceRange range) {
    return add(root.children, std::move(label), shifted(range, shift), depth);
  };
  auto query = [&](Node &parent, QueryId id, std::size_t skippedLocks = 0) {
    if (const auto *nested = modelQueryAt(parsed, id))
      syntax(parent, parsed, *nested, shift, depth + 1, skippedLocks);
  };
  if (sql.ext().mysqlExplain && sql.ext().mysqlExplain->olap) {
    const auto &plan = *sql.ext().mysqlExplain->olap;
    if (const auto *option = detail::olapExplainOption(plan.mode)) {
      std::string label = "EXPLAIN ";
      label += option->word;
      if (option->requiresPlan(parsed.options.extension)) label += " PLAN";
      if (plan.process) label += " PROCESS";
      child(std::move(label), plan.prefix);
    }
  }
  if (sql.ext().dorisIndexPolicy) {
    const auto &policy = *sql.ext().dorisIndexPolicy;
    child(withName(detail::dorisPolicyKeyword(policy.listing), policy.name),
          {policy.kindRange.begin, policy.nameRange.end});
    for (std::size_t i = 0; i < policy.properties.size() && i < policy.propertyRanges.size(); ++i) {
      if (!room(depth)) break;
      child(policy.properties[i].first, policy.propertyRanges[i]);
    }
  }
  if (sql.ext().dorisIndexBuild) {
    const auto &build = *sql.ext().dorisIndexBuild;
    if (build.index) child(withName("INDEX", *build.index), build.indexRange);
    child(withName("ON", joinedName(build.table)), build.tableRange);
    for (const auto &partition : build.partitions) {
      if (!room(depth)) break;
      child(withName(build.temporary ? "TEMPORARY PARTITION" : "PARTITION", partition.value), partition.origin);
    }
    for (const auto &job : build.jobs) {
      if (!room(depth)) break;
      child(withName("JOB", std::to_string(job.id)), job.origin);
    }
  }
  if (sql.ext().olapRefresh) {
    const auto &refresh = *sql.ext().olapRefresh;
    if (!refresh.target.empty())
      child(withName(olapRefreshObjectName(refresh.kind), joinedName(refresh.target)),
            findQualifiedRange(parsed.tokens, refresh.target, refresh.origin.begin, refresh.origin.end, refresh.origin));
    if (refresh.invalidCache)
      child(*refresh.invalidCache ? "invalid_cache = true" : "invalid_cache = false", refresh.policyRange);
    for (const auto &partition : refresh.partitions) {
      if (!room(depth)) break;
      child(withName("PARTITION", partition.value), partition.origin);
    }
  }
  if (sql.ext().olapNamespace) {
    if (sql.ext().olapNamespace->catalog)
      child(withName("CATALOG", *sql.ext().olapNamespace->catalog), sql.ext().olapNamespace->catalogRange);
    if (sql.useSchema)
      child(withName("DATABASE", *sql.useSchema),
            findQualifiedRange(parsed.tokens, {*sql.useSchema}, sql.origin.begin, sql.origin.end, sql.origin));
  }
  if (sql.inspection && isOlapExtension(parsed.options.extension)) {
    const auto &show = *sql.inspection;
    if (!show.target.empty())
      child(withName(inspectionKindName(show.kind), joinedName(show.target)),
            findQualifiedRange(parsed.tokens, show.target, sql.origin.begin, sql.origin.end, sql.origin));
    if (show.dorisFunction) {
      const auto &signature = *show.dorisFunction;
      for (const auto &argument : signature.arguments) {
        if (!room(depth)) break;
        child(withName("TYPE", joinedName(argument.name)), argument.origin);
      }
      if (!signature.owner.empty())
        child(withName("FROM", joinedName(signature.owner)),
              findQualifiedRange(parsed.tokens, signature.owner, signature.origin.begin, sql.origin.end,
                                 signature.origin.end > signature.origin.begin ? signature.origin : sql.origin));
    }
    if (!show.dorisBaseTable.empty())
      child(withName("ON", joinedName(show.dorisBaseTable)),
            findQualifiedRange(parsed.tokens, show.dorisBaseTable, sql.origin.begin, sql.origin.end, sql.origin));
    if (show.catalog)
      child(withName("CATALOG", *show.catalog),
            findQualifiedRange(parsed.tokens, {*show.catalog}, sql.origin.begin, sql.origin.end, sql.origin));
    if (show.database)
      child(withName("DATABASE", *show.database),
            findQualifiedRange(parsed.tokens, {*show.database}, sql.origin.begin, sql.origin.end, sql.origin));
  }
  if (sql.ext().sqlServerPartitionDdl) {
    const auto &partition = *sql.ext().sqlServerPartitionDdl;
    child(withName("PARTITION", partition.name), partition.origin);
  }
  if (sql.ddl) {
    const auto &ddl = *sql.ddl;
    if (ddl.oracleView) {
      const auto &view = *ddl.oracleView;
      const auto label = [&](const auto &key) {
        return withName(constraintLabel(key.kind), key.name ? *key.name : std::string{});
      };
      if (view.action == OracleViewAction::Definition) {
        const SourceRange searchBound = (view.origin.end > view.origin.begin) ? view.origin : sql.origin;
        std::size_t colCursor = ddl.nameOrigin.end > searchBound.begin ? ddl.nameOrigin.end : searchBound.begin;
        std::size_t property = 0, next = 0;
        for (std::size_t i = 0; i < ddl.columns.size() && room(depth); ++i) {
          const auto &column = ddl.columns[i];
          auto span = findQualifiedRange(parsed.tokens, {column}, colCursor, searchBound.end, searchBound);
          if (span.end > colCursor && span.end <= searchBound.end) colCursor = span.end;
          if (property < view.visibility.size() && view.visibility[property].first == i) {
            const auto visEnd = view.visibility[property++].second.origin.end;
            if (visEnd > span.begin) span.end = visEnd;
          }
          const auto first = next;
          while (next < view.keys.size() && view.keys[next].aliasesBefore == i + 1 && view.keys[next].inlineColumn) {
            const auto keyEnd = view.keys[next++].origin.end;
            if (keyEnd > span.begin) span.end = keyEnd;
          }
          if (auto *entry = child(withName("COLUMN", column), span))
            for (auto k = first; k < next && room(depth + 1); ++k)
              add(entry->children, label(view.keys[k]), shifted(view.keys[k].origin, shift), depth + 1);
          while (next < view.keys.size() && view.keys[next].aliasesBefore == i + 1 && room(depth)) {
            const auto &key = view.keys[next++];
            child(label(key), key.origin);
          }
        }
      } else if (view.action == OracleViewAction::AddKey && !view.keys.empty()) {
        child("ADD " + label(view.keys.front()), view.origin);
      } else {
        child(excerpt(shifted(view.origin, shift)), view.origin);
      }
    }
    if (ddl.postgresNamespace)
      for (const auto id : ddl.postgresNamespace->elements) {
        const auto *element = modelQueryAt(parsed, id);
        if (!element) continue;
        if (auto *entry = child(excerpt(shifted(element->origin, shift)), element->origin)) query(*entry, id);
      }
    std::size_t propertyColumn = 0;
    for (std::size_t i = 0; i < ddl.definitions.size(); ++i) {
      const auto &field = ddl.definitions[i];
      auto *column = child(withName("COLUMN", field.name), field.origin);
      if (column)
        for (const auto &key : field.constraints)
          add(column->children, constraintLabel(key.kind), shifted(key.origin, shift), depth + 1);
      if (ddl.trino && propertyColumn < ddl.trino->columnProperties.size() &&
          ddl.trino->columnProperties[propertyColumn].first == i) {
        const auto &properties = ddl.trino->columnProperties[propertyColumn++].second;
        if (column)
          for (const auto &entry : properties)
            add(column->children, withName("PROPERTY", entry.name),
                shifted(entry.origin, shift), depth + 1);
      }
    }
    if (ddl.trino) {
      for (const auto &like : ddl.trino->likes)
        child(withName("LIKE", joinedName(like.table)), like.origin);
      for (const auto &entry : ddl.trino->properties)
        child(withName("PROPERTY", entry.name), entry.origin);
    }
    for (const auto &key : ddl.constraints)
      child(withName(constraintLabel(key.kind), key.name ? *key.name : ""),
            key.origin);
    const auto functionalParts = [&](Node *parent, const auto &keys) {
      if (!parent || !std::any_of(keys.begin(), keys.end(), [](const auto &part) {
            return part.mysqlExpressionKey && part.mysqlKeyRange.end > part.mysqlKeyRange.begin;
          })) return;
      // The key-part range includes the expression wrapper and direction.
      // A mixed index keeps its original key order in the outline.
      const auto level = parent == &root ? depth : depth + 1;
      for (const auto &part : keys) {
        if (!room(level)) break;
        const auto range = shifted(part.mysqlKeyRange, shift);
        if (range.end <= range.begin) continue;
        auto *entry = add(parent->children, excerpt(range), range, level);
        if (!entry || !part.mysqlArray || !part.expression || !room(level + 1)) continue;
        if (part.expression >= sql.expressions.size()) continue;
        const auto &cast = sql.expressions[part.expression];
        if (cast.operands.size() != 1 || !cast.castType) continue;
        const auto input = shifted(modelExprRange(sql, cast.operands.front()), shift);
        add(entry->children, withName("JSON", excerpt(input)), input, level + 1);
        const auto element = shifted({cast.castType->origin.begin, part.mysqlArray->keyword.end}, shift);
        if (room(level + 1)) add(entry->children, withName("AS", excerpt(element)), element, level + 1);
      }
    };
    functionalParts(&root, ddl.keys);
    for (const auto &index : ddl.tableIndexes) {
      auto *entry = child(withName("INDEX", index.name ? *index.name : ""), index.origin);
      functionalParts(entry, index.keys);
    }
    if (ddl.sqlServerTableSwitch)
      child(withName("SWITCH TO", joinedName(ddl.sqlServerTableSwitch->target)), ddl.sqlServerTableSwitch->origin);
    if (ddl.sqlServerAlterIndex) {
      const auto &action = *ddl.sqlServerAlterIndex;
      if (!ddl.indexedTable.empty())
        child(withName("ON", joinedName(ddl.indexedTable)),
              findQualifiedRange(parsed.tokens, ddl.indexedTable, sql.origin.begin, sql.origin.end, sql.origin));
      if (auto *entry = child(std::string(sqlServerIndexActionName(action.action)), action.origin))
        for (const auto &option : action.options)
          add(entry->children, std::string(sqlServerIndexOptionName(option.kind)),
              shifted(option.origin, shift), depth + 1);
    }
    if (ddl.postgresInheritance)
      for (const auto &parent : ddl.postgresInheritance->parents)
        child(withName("INHERITS", joinedName(parent.name)), parent.origin);
    for (const auto &action : ddl.actions) {
      auto *entry = child(excerpt(shifted(action.origin, shift)), action.origin);
      if (action.index) functionalParts(entry, action.index->keys);
    }
    for (const auto &directive : ddl.mysqlAlterDirectives) {
      if (!room(depth)) break;
      child(excerpt(shifted(directive.origin, shift)), directive.origin);
    }
    if (ddl.tiDbTtl) child(excerpt(shifted(ddl.tiDbTtl->origin, shift)), ddl.tiDbTtl->origin);
    if (ddl.names.size() > 1) {
      std::size_t nameCursor = sql.origin.begin;
      for (const auto &name : ddl.names) {
        if (name.empty()) continue;
        const auto span = findQualifiedRange(parsed.tokens, name, nameCursor, sql.origin.end, sql.origin);
        if (span.end > nameCursor && span.end <= sql.origin.end) nameCursor = span.end;
        child(joinedName(name), span);
      }
    }
  }
  if (sql.package) {
    const auto &pkg = *sql.package;
    if (!pkg.drop && !pkg.name.empty()) {
      if (!pkg.declarations.empty())
        child("HEADER", {sql.origin.begin, pkg.declarations.front().origin.begin});
      // The package AST stores each declaration including its terminator.
      for (const auto &decl : pkg.declarations) {
        const std::string label =
            decl.kind == PackageDeclarationKind::Procedure
                ? withName("PROCEDURE", sourceIdentifierAt(parsed, decl.name, decl.origin))
                : decl.kind == PackageDeclarationKind::Function
                      ? withName("FUNCTION", sourceIdentifierAt(parsed, decl.name, decl.origin))
                      : excerpt(shifted(decl.origin, shift));
        if (auto *entry = child(label, decl.origin)) {
          for (const auto &parameter : decl.parameters)
            add(entry->children, withName("PARAM", sourceIdentifierAt(parsed, parameter.name, parameter.origin)),
                shifted(parameter.origin, shift), depth + 1);
          for (const auto &field : decl.recordFields)
            add(entry->children, sourceIdentifierAt(parsed, field.name, field.origin),
                shifted(field.origin, shift), depth + 1);
        }
      }
    }
  }
  if (sql.trigger && !sql.trigger->drop) {
    const auto &trigger = *sql.trigger;
    const auto *firstStep = trigger.body.empty() ? nullptr : modelQueryAt(parsed, trigger.body.front());
    auto bodyBegin = firstStep ? firstStep->origin.begin : sql.origin.end;
    if (trigger.compound)
      for (const auto &token : parsed.tokens) {
        if (token.range.begin >= bodyBegin) break;
        if (token.kind == TokenKind::Word && asciiUpper(token.value) == "BEGIN") {
          bodyBegin = token.range.begin;
          break;
        }
      }
    if (auto *header = child("HEADER", {sql.origin.begin, bodyBegin})) {
      if (!trigger.target.empty())
        add(header->children, withName("ON", joinedName(trigger.target)),
            shifted(trigger.targetOrigin, shift), depth + 1);
      if (trigger.when)
        add(header->children, "WHEN", shifted(modelExprRange(sql, trigger.when), shift), depth + 1);
      if (trigger.postgres && !trigger.postgres->referencedTable.empty())
        add(header->children, withName("FROM", joinedName(trigger.postgres->referencedTable)),
            shifted(trigger.postgres->referencedTableOrigin, shift), depth + 1);
      if (trigger.postgres && !trigger.postgres->function.empty())
        add(header->children, withName("EXECUTE FUNCTION", joinedName(trigger.postgres->function)),
            shifted(trigger.postgres->functionOrigin, shift), depth + 1);
    }
    if (auto *body = child("BODY", {bodyBegin, sql.origin.end}))
      for (auto id : trigger.body) {
        const auto *step = modelQueryAt(parsed, id);
        if (!step) continue;
        const auto range = shifted(step->origin, shift);
        if (auto *entry = add(body->children, excerpt(range), throughSemicolon(range), depth + 1))
          query(*entry, id);
      }
  }
  std::unordered_set<QueryId> included;
  if (sql.ext().sqliteMaintenance) {
    const auto &operation = *sql.ext().sqliteMaintenance;
    if (!operation.target.empty()) child(joinedName(operation.target), operation.targetRange);
    if (operation.filename) child("INTO", modelExprRange(sql, operation.filename));
  }
  for (const auto &cte : sql.ctes) {
    included.insert(cte.query);
    const auto *cteQuery = modelQueryAt(parsed, cte.query);
    if (auto *entry = child(withName("CTE", cte.name), modelCteRange(parsed, cte, cteQuery))) {
      query(*entry, cte.query);
      if (cte.search)
        add(entry->children, cte.search->order == CteSearchOrder::DepthFirst ? "SEARCH DEPTH FIRST" : "SEARCH BREADTH FIRST",
            shifted(cte.search->origin, shift), depth + 1);
      if (cte.cycle)
        add(entry->children, "CYCLE", shifted(cte.cycle->origin, shift), depth + 1);
    }
  }
  const auto addLock = [&](const ModelRowLock &lock) {
    child(lock.legacyShare ? "LOCK IN SHARE MODE" : "FOR " + std::string(rowLockStrengthName(lock.strength)),
          lock.origin);
  };
  const auto tailLocks = mySqlRowLockSuffixCount(sql);
  if (tailLocks) {
    const auto *last = &sql;
    while (const auto input = mySqlRowLockInput(*last)) {
      const auto *next = modelQueryAt(parsed, input);
      if (!next) break;
      last = next;
    }
    if (outerLocks <= last->rowLocks.size() && tailLocks <= last->rowLocks.size() - outerLocks) {
      const auto end = last->rowLocks.size() - outerLocks;
      for (auto i = end - tailLocks; i < end; ++i) addLock(last->rowLocks[i]);
    }
  } else if (!sql.setOperation && !sql.ext().mySqlQueryGroup) {
    for (std::size_t i = 0; i + outerLocks < sql.rowLocks.size(); ++i)
      addLock(sql.rowLocks[i]);
  }
  if (sql.ext().mysqlSelectInto) child("INTO", sql.ext().mysqlSelectInto->origin);
  if (sql.ext().mysqlFileOutput)
    child(sql.ext().mysqlFileOutput->dumpFile ? "INTO DUMPFILE" : "INTO OUTFILE", sql.ext().mysqlFileOutput->origin);
  if (!sql.distinctOn.empty())
    child("DISTINCT ON", {modelExprRange(sql, sql.distinctOn.front()).begin,
                          modelExprRange(sql, sql.distinctOn.back()).end});
  if (sql.ext().sqlServerOutput)
    child("FOR " + std::string(sqlServerOutputName(sql.ext().sqlServerOutput->mode)), sql.ext().sqlServerOutput->origin);
  if (sql.hierarchy) {
    const auto &tree = *sql.hierarchy;
    if (tree.startWith) child("START WITH", tree.startWithRange);
    if (tree.connectBy) child(tree.noCycle ? "CONNECT BY NOCYCLE" : "CONNECT BY", tree.connectByRange);
    if (tree.orderSiblingsRange.end) child("ORDER SIBLINGS BY", tree.orderSiblingsRange);
  }
  for (const auto &arm : sql.conflicts) {
    if (isDuplicateKeyAction(arm.action))
      child(arm.action == ConflictAction::DuplicateKeyNothing ?
            "ON DUPLICATE KEY UPDATE NOTHING" : "ON DUPLICATE KEY UPDATE", arm.origin);
    else if (arm.action == ConflictAction::Select) child("ON CONFLICT DO SELECT", arm.origin);
    else if (arm.action != ConflictAction::None)
      child(arm.action == ConflictAction::Nothing ? "ON CONFLICT DO NOTHING" : "ON CONFLICT DO UPDATE", arm.origin);
  }
  for (const auto &branch : sql.mergeClauses) {
    std::string label = branch.match == MergeMatch::Matched ? "WHEN MATCHED" :
        branch.match == MergeMatch::NotMatchedTarget ? "WHEN NOT MATCHED" : "WHEN NOT MATCHED BY SOURCE";
    switch (branch.action) {
    case MergeAction::Update: label += " → UPDATE"; break;
    case MergeAction::Delete: label += " → DELETE"; break;
    case MergeAction::Insert: label += " → INSERT"; break;
    case MergeAction::Nothing: label += " → DO NOTHING"; break;
    case MergeAction::Signal: label += " → SIGNAL"; break;
    }
    child(std::move(label), branch.origin);
  }
  if (sql.ext().oracleErrorLogging) child("LOG ERRORS", sql.ext().oracleErrorLogging->origin);
  if (sql.ext().db2MergeElseIgnore) child("ELSE IGNORE", *sql.ext().db2MergeElseIgnore);
  if (sql.ext().postgresReturning) child("RETURNING", sql.ext().postgresReturning->origin);
  if (sql.ext().cockroachReturningNothing) child("RETURNING NOTHING", *sql.ext().cockroachReturningNothing);
  const auto addPartitions = [&](Node &parent, const auto &definitions) {
    for (const auto &part : definitions) {
      auto *entry = add(parent.children, withName("PARTITION", part.name),
                        shifted(part.origin, shift), depth + 1);
      if (!entry) break;
      for (const auto &sub : part.subpartitions)
        if (!add(entry->children, withName("SUBPARTITION", sub.name),
                 shifted(sub.origin, shift), depth + 2)) break;
    }
  };
  if (sql.ddl && sql.ddl->partitionOperation) {
    const auto &operation = *sql.ddl->partitionOperation;
    if (auto *entry = child(partitionOperationName(operation.kind), operation.origin))
      addPartitions(*entry, operation.definitions);
  }
  if (sql.target && !sql.target->partitionSelection.empty()) {
    const auto partRange = sql.target->partitionSelectionRange;
    const bool inTables = std::any_of(sql.tables.begin(), sql.tables.end(),
        [partRange](const ModelTable &t) {
          return t.partitionSelectionRange.begin == partRange.begin &&
                 t.partitionSelectionRange.end == partRange.end;
        });
    if (!inTables) child("PARTITION", partRange);
  }
  if (sql.ddl && sql.ddl->partition) {
    const auto &partition = *sql.ddl->partition;
    if (auto *entry = child("PARTITION BY", partition.origin)) {
      if (partition.subpartition)
        add(entry->children, "SUBPARTITION BY", shifted(partition.subpartition->origin, shift), depth + 1);
      addPartitions(*entry, partition.definitions);
    }
  }
  for (const auto &table : sql.tables) {
    if (sql.ext().mySqlQueryGroup) {
      if (auto *entry = child("Parenthesized query", table.sourceRange)) {
        included.insert(table.query);
        query(*entry, table.query, outerLocks + tailLocks);
      }
      continue;
    }
    auto label = table.join == JoinKind::First ? "FROM" : "JOIN";
    if (table.sqlServerFunction && !table.sqlServerFunction->argumentTables.empty())
      label = table.join == JoinKind::Left ? "OUTER APPLY" : "CROSS APPLY";
    const bool derivedSubquery = table.query && table.name.empty();
    if (auto *entry = child(withName(label, derivedSubquery
            ? (!table.alias.empty() ? table.alias : "(SELECT)")
            : sourceQualifiedAt(parsed, table.name, table.sourceRange)), table.sourceRange)) {
      if (!table.partitionSelection.empty())
        add(entry->children, "PARTITION", shifted(table.partitionSelectionRange, shift), depth + 1);
      if (table.tiDbSnapshot)
        add(entry->children, "AS OF TIMESTAMP", shifted(table.tiDbSnapshot->origin, shift), depth + 1);
      if (table.snowflakeTimeTravel)
        add(entry->children, table.snowflakeTimeTravel->before ? "BEFORE" : "AT",
            shifted(table.snowflakeTimeTravel->origin, shift), depth + 1);
      if (derivedSubquery) {
        included.insert(table.query);
        query(*entry, table.query);
      }
    }
  }
  auto addQuery = [&](QueryId id, std::string label, std::size_t skippedLocks = 0) {
    if (!id || !included.insert(id).second) return;
    const auto *sub = modelQueryAt(parsed, id);
    if (!sub) return;
    if (auto *entry = child(std::move(label), sub->origin)) query(*entry, id, skippedLocks);
  };
  if (sql.ext().oracleSession)
    for (const auto &setting : *sql.ext().oracleSession)
      child(setting.parameter, setting.origin);
  if (sql.ext().db2Schema)
    child(sql.ext().db2Schema->value, sql.ext().db2Schema->origin);
  if (sql.ext().db2SetPath)
    for (const auto &term : sql.ext().db2SetPath->terms)
      child(excerpt(shifted(term.origin, shift)), term.origin);
  if (sql.ext().postgresRuntimeSetting && sql.ext().postgresRuntimeSetting->system) {
    const auto &setting = *sql.ext().postgresRuntimeSetting;
    const auto &system = *setting.system;
    if (system.cluster) child("FOR CLUSTER", *system.cluster);
    if (system.reload) child("RELOAD", *system.reload);
    if (system.force) child("FORCE", *system.force);
    child(setting.form == PgSettingForm::All ? "ALL" : joinedName(setting.parameter), setting.parameterOrigin);
  }
  if (sql.ext().db2SetIsolation)
    child(sql.ext().db2SetIsolation->level ? std::string(db2IsolationName(*sql.ext().db2SetIsolation->level)) : "RESET",
          sql.ext().db2SetIsolation->origin);
  if (sql.ext().db2SetLockTimeout)
    child(excerpt(shifted(sql.ext().db2SetLockTimeout->origin, shift)), sql.ext().db2SetLockTimeout->origin);
  if (sql.ext().firebirdSession)
    child(excerpt(shifted(sql.ext().firebirdSession->origin, shift)), sql.ext().firebirdSession->origin);
  if (sql.ext().exasolSkyline) child("PREFERRING", sql.ext().exasolSkyline->origin);
  if (sql.ext().db2BusinessPortion) child("FOR PORTION OF BUSINESS_TIME", sql.ext().db2BusinessPortion->origin);
  if (sql.ext().db2WriteIsolation && sql.ext().db2WriteIsolation->level)
    child("WITH " + std::string(db2IsolationName(*sql.ext().db2WriteIsolation->level)), sql.ext().db2WriteIsolation->origin);
  if (sql.transaction && sql.transaction->action == TransactionAction::OracleSet)
    child("SET TRANSACTION options", sql.transaction->oracleOptionsRange);
  if (sql.transaction && sql.transaction->cockroachTimestamp)
    child("AS OF SYSTEM TIME", sql.transaction->cockroachSnapshotOrigin);
  if (sql.systemTime)
    child("AS OF SYSTEM TIME", modelExprRange(sql, sql.systemTime));
  if (sql.transaction && sql.transaction->tiDbSnapshot)
    child("AS OF TIMESTAMP", sql.transaction->tiDbSnapshot->origin);
  if (sql.ext().currentOf) {
    const auto &cursor = *sql.ext().currentOf;
    child(withName(cursor.kind == CursorReferenceKind::Global ? "CURRENT OF GLOBAL" : "CURRENT OF", cursor.name),
          cursor.origin);
  }
  if (sql.ddl && sql.ddl->snowflakeClone)
    child(withName("CLONE", joinedName(sql.ddl->snowflakeClone->source)), sql.ddl->snowflakeClone->origin);
  if (sql.source && (sql.ext().h2Explain || sql.ext().db2Explain || sql.ext().postgresExplain || sql.ext().mysqlExplain || sql.ext().tiDbExplain ||
                     sql.ext().cockroachExplain || sql.ext().postgresCursor || sql.ext().sqlServerCursor ||
                     (sql.prepared && sql.prepared->action == PreparedAction::Prepare))) {
    const auto *nested = modelQueryAt(parsed, sql.source);
    if (nested) {
      std::string label = statementKindName(nested->kind);
      if (nested->target) label = withName(label, joinedName(nested->target->name));
      addQuery(sql.source, std::move(label));
    }
  } else {
    addQuery(sql.source, "SELECT");
  }
  if (sql.setOperation) {
    addQuery(sql.setOperation->left, "SELECT");
    addQuery(sql.setOperation->right, "SELECT", outerLocks + tailLocks);
  }

  // Follow expression references without publishing a node for every literal.
  std::vector<ExprId> expressions{sql.where, sql.having, sql.mergeOn};
  if (sql.ext().exasolSkyline) {
    for (const auto &term : sql.ext().exasolSkyline->terms) expressions.push_back(term.expression);
    expressions.insert(expressions.end(), sql.ext().exasolSkyline->partitionBy.begin(), sql.ext().exasolSkyline->partitionBy.end());
  }
  if (sql.hierarchy) {
    expressions.push_back(sql.hierarchy->startWith);
    expressions.push_back(sql.hierarchy->connectBy);
  }
  expressions.insert(expressions.end(), sql.distinctOn.begin(), sql.distinctOn.end());
  for (const auto &item : sql.projections) expressions.push_back(item.expression);
  for (const auto &item : sql.returning) expressions.push_back(item.expression);
  for (const auto &table : sql.tables) {
    expressions.push_back(table.condition);
    if (table.spannerChangeRead)
      child(withName("READ CHANGE STREAM", table.spannerChangeRead->stream), table.spannerChangeRead->origin);
    if (table.postgresTableFunction)
      for (const auto &member : table.postgresTableFunction->members)
        expressions.push_back(member.call);
    if (table.sqlServerFunction)
      expressions.insert(expressions.end(), table.sqlServerFunction->arguments.begin(),
                         table.sqlServerFunction->arguments.end());
  }
  for (const auto &item : sql.assignments) expressions.push_back(item.value);
  for (const auto &arm : sql.conflicts) {
    expressions.push_back(arm.targetWhere);
    expressions.push_back(arm.where);
    for (const auto &assignment : arm.assignments) expressions.push_back(assignment.value);
  }
  if (sql.ext().oracleErrorLogging) expressions.push_back(sql.ext().oracleErrorLogging->tag);
  for (const auto &branch : sql.mergeClauses) {
    expressions.push_back(branch.condition);
    expressions.push_back(branch.deleteWhere);
    if (branch.db2Signal) expressions.push_back(branch.db2Signal->message);
    if (branch.db2BusinessPortion)
      child("FOR PORTION OF BUSINESS_TIME", branch.db2BusinessPortion->origin);
    expressions.insert(expressions.end(), branch.values.begin(), branch.values.end());
    for (const auto &assignment : branch.assignments) expressions.push_back(assignment.value);
  }
  std::unordered_set<ExprId> seen;
  while (!expressions.empty() && room(depth)) {
    const auto id = expressions.back();
    expressions.pop_back();
    if (!id || id >= sql.expressions.size() || !seen.insert(id).second) continue;
    const auto &expr = sql.expressions[id];
    addQuery(expr.query, "SUBQUERY");
    expressions.insert(expressions.end(), expr.operands.begin(), expr.operands.end());
  }
  std::stable_sort(root.children.begin(), root.children.end(),
                   [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
}

namespace {

std::string statementName(const Compilation &parsed,
                          const ModelStatement &stmt,
                          const std::string &verb) {
  if (stmt.ext().informixDatabaseSession) {
    const auto &session = *stmt.ext().informixDatabaseSession;
    if (session.close) return "CLOSE DATABASE";
    return withName("DATABASE", session.database + (session.server.empty() ? "" : "@" + session.server));
  }
  if (stmt.ext().postgresEventTrigger)
    return withName(verb + " EVENT TRIGGER", sourceIdentifierAt(parsed, stmt.ext().postgresEventTrigger->name, stmt.origin));
  if (stmt.ext().postgresForeignData) {
    using Object = PgForeignDataObject;
    const auto &command = *stmt.ext().postgresForeignData;
    const auto type = command.object == Object::Schema ? "FOREIGN SCHEMA" :
        command.object == Object::Server ? "SERVER" :
        command.object == Object::UserMapping ? "USER MAPPING" : "FOREIGN DATA WRAPPER";
    const auto &object = command.name ? command.name : command.server;
    return withName(verb + " " + type, object ? sourceIdentifierAt(parsed, *object, stmt.origin) : std::string{});
  }
  if (stmt.ddl)
    return withName(verb + (stmt.ddl->postgresForeignTable ? " FOREIGN " : " ") + asciiUpper(objectKindName(stmt.ddl->object)),
                    sourceQualifiedAt(parsed, stmt.ddl->name, stmt.origin));
  if (stmt.ext().oracleCloseLink) return withName("ALTER SESSION CLOSE DATABASE LINK", stmt.ext().oracleCloseLink->name);
  if (stmt.ext().oracleDatabaseLink) return withName(verb + " DATABASE LINK", stmt.ext().oracleDatabaseLink->name);
  if (stmt.trigger) return withName(verb + " TRIGGER", sourceQualifiedAt(parsed, stmt.trigger->name, stmt.origin));
  if (stmt.package) return withName(verb + " PACKAGE", sourceQualifiedAt(parsed, stmt.package->name, stmt.origin));
  if (stmt.ext().spannerChangeStream)
    return withName(verb + " CHANGE STREAM", sourceQualifiedAt(parsed, stmt.ext().spannerChangeStream->name, stmt.origin));
  if (stmt.ext().sqliteMaintenance)
    return withName(sqliteMaintenanceName(stmt.ext().sqliteMaintenance->action),
                    sourceQualifiedAt(parsed, stmt.ext().sqliteMaintenance->target, stmt.origin));
  if (stmt.ext().postgresRuntimeSetting && stmt.ext().postgresRuntimeSetting->system)
    return stmt.ext().postgresRuntimeSetting->action == PgSettingAction::Reset ? "ALTER SYSTEM RESET" : "ALTER SYSTEM SET";
  if (stmt.ext().sqlServerCursor)
    return withName(verb, sourceIdentifierAt(parsed, stmt.ext().sqlServerCursor->name, stmt.origin));
  if (stmt.ext().postgresCursor) {
    const auto &cursor = *stmt.ext().postgresCursor;
    if (cursor.action == PgCursorAction::Close && cursor.all) return "CLOSE ALL";
    return withName(verb, sourceIdentifierAt(parsed, cursor.name, stmt.origin));
  }
  if (stmt.prepared && !stmt.prepared->all) {
    if (stmt.prepared->action == PreparedAction::ExecuteImmediate) return "EXECUTE IMMEDIATE";
    const auto label = stmt.prepared->action == PreparedAction::DescribeInput ? "DESCRIBE INPUT" :
        stmt.prepared->action == PreparedAction::DescribeOutput ? "DESCRIBE OUTPUT" : verb;
    return withName(label, sourceIdentifierAt(parsed, stmt.prepared->name, stmt.origin));
  }
  if (stmt.target)
    return withName(stmt.ext().cockroachUpsert ? "UPSERT" : statementKindName(stmt.kind),
                    sourceQualifiedAt(parsed, stmt.target->name, stmt.origin));
  if (!stmt.routine.empty()) {
    auto routine = sourceQualifiedAt(parsed, stmt.routine, stmt.origin);
    if (stmt.ext().oracleRoutineLink) routine += "@" + stmt.ext().oracleRoutineLink->name;
    return withName(verb, routine);
  }
  return stmt.kind == StatementKind::Select ? verb : statementKindName(stmt.kind);
}

void replayOutlineNode(OutlineBuilder &out, std::vector<Node> &dest,
                       const RoutineOutlineNode &src, std::size_t depth) {
  auto *node = out.add(dest, src.label, src.range, depth);
  if (!node) return;
  for (const auto &child : src.children) replayOutlineNode(out, node->children, child, depth + 1);
}

bool addRoutine(OutlineBuilder &out, const RoutineCompilation &rc, std::size_t offset,
                const std::string &normalized, const std::vector<Token> &tokens,
                std::size_t tokenIndex) {
  RoutineOutlineCallbacks cb;
  cb.source = out.source;
  cb.hasRoom = [&out](std::size_t depth) { return out.room(depth); };
  cb.excerpt = [&out](SourceRange r) { return out.excerpt(r); };
  cb.throughSemicolon = [&out](SourceRange r) { return out.throughSemicolon(r); };
  cb.joinName = [](const std::vector<std::string> &parts) { return joinedName(parts); };
  RoutineOutlineNode root;
  if (!buildRoutineOutlineNode(rc, offset, normalized, tokens, tokenIndex, cb, root))
    return false;
  replayOutlineNode(out, out.result.roots, root, 0);
  return true;
}

bool keyword(const std::vector<Token> &tokens, std::size_t i, std::string_view name) {
  return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
         asciiUpper(tokens[i].value) == name;
}

bool separator(const Token &t) { return t.kind == TokenKind::Symbol && t.value == ";"; }

std::size_t definitionType(const std::vector<Token> &tokens, std::size_t start) {
  if (!keyword(tokens, start, "CREATE") && !keyword(tokens, start, "ALTER") &&
      !keyword(tokens, start, "DROP")) return tokens.size();
  auto i = start + 1;
  if (keyword(tokens, i, "OR") &&
      (keyword(tokens, i + 1, "REPLACE") || keyword(tokens, i + 1, "ALTER"))) i += 2;
  if (keyword(tokens, i, "EDITIONABLE") || keyword(tokens, i, "NONEDITIONABLE") ||
      keyword(tokens, i, "TEMPORARY") || keyword(tokens, i, "TEMP")) ++i;
  if (keyword(tokens,i,"FORCE"))++i;
  if (keyword(tokens, i, "DEFINER")) {
    // DEFINER accounts can be quoted and can include a host component.
    for (auto end = std::min(tokens.size(), i + 8); i < end; ++i)
      if (keyword(tokens, i, "TRIGGER") || keyword(tokens, i, "FUNCTION") ||
          keyword(tokens, i, "PROCEDURE") || keyword(tokens, i, "VIEW") || keyword(tokens,i,"PACKAGE") ||
          separator(tokens[i])) break;
  }
  return i;
}

std::size_t batchEnd(const std::vector<Token> &tokens, std::size_t start,
                     const std::string &source) {
  for (auto i = start; i < tokens.size(); ++i)
    if (separator(tokens[i]) && source[tokens[i].range.begin] != ';') return i;
  return tokens.size();
}

std::vector<Token> significant(Compilation &c, std::size_t offset = 0) {
  lex(c, true, true);
  std::vector<Token> result;
  for (auto &t : c.tokens)
    if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) {
      t.range = shifted(t.range, offset);
      result.push_back(t);
    }
  return result;
}

bool addPgQuotedBody(OutlineBuilder &out, const std::vector<Token> &tokens,
                     std::size_t begin, std::size_t type, std::size_t end,
                     SourceRange range) {
  if (type + 1 >= end) return false;
  for (auto i = type + 2; i < end; ++i) {
    if (!keyword(tokens, i - 1, "AS") || tokens[i].kind != TokenKind::String) continue;
    const auto quoted = tokens[i].range;
    if (out.source[quoted.begin] != '$') continue;
    const auto delimiterEnd = out.source.find('$', quoted.begin + 1);
    if (delimiterEnd == std::string::npos || delimiterEnd >= quoted.end) continue;
    const auto delimiterLength = delimiterEnd + 1 - quoted.begin;
    if (quoted.end < delimiterEnd + 1 + delimiterLength) continue;
    const auto body = SourceRange{delimiterEnd + 1, quoted.end - delimiterLength};
    const bool packageBody=keyword(tokens,type,"PACKAGE") && keyword(tokens,type+1,"BODY");
    const auto nameStart=type+(packageBody?2:1);
    if(nameStart>=i)continue;
    std::string name = tokens[nameStart].value;
    for (auto j = nameStart + 1; j + 1 < i && tokens[j].value == "."; j += 2)
      name += "." + tokens[j + 1].value;
    auto *root = out.add(out.result.roots, withName("CREATE " + asciiUpper(tokens[type].value)+(packageBody?" BODY":""), name),
                         range, 0, true);
    if (!root) return true;
    out.add(root->children, "HEADER", {tokens[begin].range.begin, quoted.begin}, 1);
    if (auto *content = out.add(root->children, "BODY", body, 1, true)) {
      Compilation inner(out.dialect, out.source.substr(body.begin, body.end - body.begin),
                        out.options, "<outline body>");
      auto innerTokens = significant(inner, body.begin);
      outlineProceduralQuotedBody(out, innerTokens, content->children, 2);
    }
    return true;
  }
  return false;
}

bool eqUpperAscii(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

bool isSimpleIdentTok(cst::SyntaxRef ref) noexcept {
  if (!ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && (gt->tokenKind == TokenKind::Word || gt->tokenKind == TokenKind::Identifier);
}

bool isSkippableOutlineRef(cst::SyntaxRef ref) noexcept {
  if (!ref) return true;
  if (ref.kind() == cst::SyntaxKind::Semicolon || ref.kind() == cst::SyntaxKind::EndOfFile) {
    return true;
  }
  if (ref.isToken()) {
    const auto *gt = ref.greenToken();
    return !gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End;
  }
  return false;
}

std::string outlineCstName(cst::SyntaxRef ref) {
  if (auto qn = ref.as<cst::QualifiedNameRef>()) {
    std::string out;
    for (const auto ch : qn->children()) {
      if (isSkippableOutlineRef(ch) || !ch.isToken()) continue;
      if (ch.text() == ".") {
        out.push_back('.');
      } else {
        out += ch.text();
      }
    }
    return out;
  }
  if (isSimpleIdentTok(ref)) return std::string(ref.text());
  return {};
}

bool isDisallowedOutlineToken(std::string_view verb,
                              std::string_view w,
                              std::string_view nextW) noexcept {
  if (eqUpperAscii(w, "FOR") || eqUpperAscii(w, "LOCK") || eqUpperAscii(w, "START") ||
      eqUpperAscii(w, "CONNECT") || eqUpperAscii(w, "CONFLICT") || eqUpperAscii(w, "DUPLICATE") ||
      eqUpperAscii(w, "PARTITION") || eqUpperAscii(w, "SUBPARTITION") || eqUpperAscii(w, "BEFORE") ||
      eqUpperAscii(w, "PREFERRING") || eqUpperAscii(w, "CURRENT") || eqUpperAscii(w, "APPLY") ||
      eqUpperAscii(w, "LATERAL") || eqUpperAscii(w, "OUTPUT") || eqUpperAscii(w, "SYSTEM_TIME") ||
      eqUpperAscii(w, "UPSERT") || eqUpperAscii(w, "CLONE") || eqUpperAscii(w, "UNION") ||
      eqUpperAscii(w, "INTERSECT") || eqUpperAscii(w, "EXCEPT") || eqUpperAscii(w, "MINUS")) {
    return true;
  }
  if (eqUpperAscii(w, "DISTINCT") && eqUpperAscii(nextW, "ON")) return true;
  if (eqUpperAscii(w, "AS") && eqUpperAscii(nextW, "OF")) return true;
  if (eqUpperAscii(w, "RETURNING") && eqUpperAscii(nextW, "NOTHING")) return true;
  if ((verb == "SELECT" || verb == "WITH") && eqUpperAscii(w, "INTO")) return true;
  if (verb == "DELETE" && eqUpperAscii(w, "USING")) return true;
  if (verb == "UPDATE" && eqUpperAscii(w, "FROM")) return true;
  if (verb == "INSERT" && eqUpperAscii(w, "SELECT")) return true;
  return false;
}

bool cstTreeEligibleForFastOutline(cst::SyntaxRef node,
                                   const std::string &verb,
                                   bool insideCteBody,
                                   std::size_t depth) {
  if (!node || depth > 64) return false;
  if (node.isMissing() || node.kind() == cst::SyntaxKind::ErrorNode) return false;
  if (node.kind() == cst::SyntaxKind::SetOperationClause ||
      node.kind() == cst::SyntaxKind::MergeClause ||
      node.kind() == cst::SyntaxKind::WindowClause) {
    return false;
  }
  if (node.kind() == cst::SyntaxKind::SubqueryExpression && !insideCteBody) {
    return false;
  }
  std::vector<std::string_view> words;
  for (const auto ch : node.children()) {
    if (isSkippableOutlineRef(ch)) continue;
    if (ch.isToken()) {
      const auto *gt = ch.greenToken();
      if (gt && gt->tokenKind == TokenKind::Word) words.push_back(ch.text());
      continue;
    }
    const bool allowSubq = (node.kind() == cst::SyntaxKind::CteDefinition &&
                            ch.kind() == cst::SyntaxKind::SubqueryExpression);
    if (!cstTreeEligibleForFastOutline(ch, verb, allowSubq, depth + 1)) return false;
  }
  for (std::size_t i = 0; i < words.size(); ++i) {
    const std::string_view nextW = (i + 1 < words.size()) ? words[i + 1] : std::string_view{};
    if (isDisallowedOutlineToken(verb, words[i], nextW)) return false;
  }
  return true;
}

bool outlineSimpleQueryClausesFromCst(OutlineBuilder &out,
                                      Node &parent,
                                      cst::SyntaxRef container,
                                      std::size_t shift,
                                      std::size_t depth) {
  if (!out.room(depth)) return true;
  for (const auto ch : container.children()) {
    if (isSkippableOutlineRef(ch) || !ch.isNode()) continue;
    if (ch.kind() == cst::SyntaxKind::WithClause) {
      for (const auto cte : cst::WithClauseRef(ch).ctes()) {
        std::vector<cst::SyntaxRef> cKids;
        for (const auto ck : cte.children()) {
          if (!isSkippableOutlineRef(ck)) cKids.push_back(ck);
        }
        if (cKids.empty() || !isSimpleIdentTok(cKids[0])) return false;
        const std::string cteName(cKids[0].text());
        const auto cteRange = shifted(cte.fullRange(), shift);
        auto *cteNode = out.add(parent.children, withName("CTE", cteName), cteRange, depth);
        if (!cteNode) continue;
        for (const auto ck : cKids) {
          if (auto sub = ck.as<cst::SubqueryExprRef>()) {
            const auto inner = sub->innerStatement();
            const cst::SyntaxRef target = inner ? cst::SyntaxRef(*inner) : cst::SyntaxRef(*sub);
            if (!outlineSimpleQueryClausesFromCst(out, *cteNode, target, shift, depth + 1)) {
              return false;
            }
          }
        }
        std::stable_sort(cteNode->children.begin(), cteNode->children.end(),
                         [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
      }
    } else if (ch.kind() == cst::SyntaxKind::FromClause ||
               ch.kind() == cst::SyntaxKind::JoinClause) {
      auto emitJoin = [&](cst::SyntaxRef joinRef) -> bool {
        std::vector<cst::SyntaxRef> jKids;
        for (const auto jk : joinRef.children()) {
          if (!isSkippableOutlineRef(jk)) jKids.push_back(jk);
        }
        std::size_t idx = 0;
        while (idx < jKids.size() && jKids[idx].isToken() && !eqUpperAscii(jKids[idx].text(), "JOIN")) {
          ++idx;
        }
        if (idx < jKids.size() && jKids[idx].isToken() && eqUpperAscii(jKids[idx].text(), "JOIN")) {
          ++idx;
        }
        if (idx >= jKids.size()) return false;
        const auto tblRef = jKids[idx];
        const std::string tblName = outlineCstName(tblRef);
        if (tblName.empty()) return false;
        auto tblRange = tblRef.fullRange();
        if (idx + 1 < jKids.size() && jKids[idx + 1].isToken() && eqUpperAscii(jKids[idx + 1].text(), "AS") &&
            idx + 2 < jKids.size()) {
          tblRange.end = jKids[idx + 2].fullRange().end;
        } else if (idx + 1 < jKids.size() && isSimpleIdentTok(jKids[idx + 1]) &&
                   !eqUpperAscii(jKids[idx + 1].text(), "ON") &&
                   !eqUpperAscii(jKids[idx + 1].text(), "USING")) {
          tblRange.end = jKids[idx + 1].fullRange().end;
        }
        out.add(parent.children, withName("JOIN", tblName), shifted(tblRange, shift), depth);
        return true;
      };
      if (ch.kind() == cst::SyntaxKind::JoinClause) {
        if (!emitJoin(ch)) return false;
      } else {
        std::vector<cst::SyntaxRef> tableKids;
        std::vector<cst::SyntaxRef> joinKids;
        for (const auto fk : ch.children()) {
          if (isSkippableOutlineRef(fk)) continue;
          if (fk.kind() == cst::SyntaxKind::JoinClause) {
            joinKids.push_back(fk);
          } else if (joinKids.empty()) {
            tableKids.push_back(fk);
          }
        }
        if (tableKids.size() < 2) return false;
        for (const auto fk : tableKids) {
          if (fk.isToken() && fk.text() == ",") return false; // Comma join falls back.
        }
        const auto tblRef = tableKids[1];
        const std::string tblName = outlineCstName(tblRef);
        if (tblName.empty()) return false;
        auto tblRange = tblRef.fullRange();
        if (tableKids.size() >= 3) tblRange.end = tableKids.back().fullRange().end;
        out.add(parent.children, withName("FROM", tblName), shifted(tblRange, shift), depth);
        for (const auto jk : joinKids) {
          if (!emitJoin(jk)) return false;
        }
      }
    } else if (ch.kind() == cst::SyntaxKind::ReturningClause) {
      out.add(parent.children, "RETURNING", shifted(ch.fullRange(), shift), depth);
    }
  }
  return true;
}

bool tryOutlineSimpleQueryOrDmlFromCst(OutlineBuilder &builder,
                                       Dialect dialect,
                                       const LanguageOptions &options,
                                       const std::string &stmtSlice,
                                       const std::string &verb,
                                       std::size_t begin,
                                       SourceRange nodeRange) {
  if (options.extension != SqlExtension::None) return false;
  if (verb != "SELECT" && verb != "WITH" && verb != "INSERT" &&
      verb != "UPDATE" && verb != "DELETE") {
    return false;
  }
  const auto cstRes = cst::parseSqlCst(dialect, stmtSlice, options);
  if (!cstRes.green || !cstRes.diagnostics.empty()) return false;
  const auto rootRef = cst::ScriptRef::root(cstRes.green.get(), stmtSlice);
  std::vector<cst::StatementRef> stmts;
  for (const auto st : rootRef.statements()) {
    if (st.firstToken()) stmts.push_back(st);
  }
  if (stmts.size() != 1) return false;
  const auto stmt = stmts.front();
  if (!cstTreeEligibleForFastOutline(stmt, verb, false, 0)) return false;

  std::string rootLabel = verb;
  cst::SyntaxRef bodyContainer = stmt;
  if (verb == "INSERT") {
    auto ins = stmt.insertClause();
    if (!ins) return false;
    std::vector<cst::SyntaxRef> kids;
    for (const auto k : ins->children()) {
      if (!isSkippableOutlineRef(k)) kids.push_back(k);
    }
    std::size_t idx = 0;
    if (idx < kids.size() && kids[idx].isToken() && eqUpperAscii(kids[idx].text(), "INSERT")) ++idx;
    if (idx < kids.size() && kids[idx].isToken() && eqUpperAscii(kids[idx].text(), "INTO")) ++idx;
    if (idx >= kids.size()) return false;
    const std::string target = outlineCstName(kids[idx]);
    if (target.empty()) return false;
    rootLabel = withName("INSERT", target);
    bodyContainer = *ins;
  } else if (verb == "UPDATE") {
    auto upd = stmt.updateClause();
    if (!upd) return false;
    std::vector<cst::SyntaxRef> kids;
    for (const auto k : upd->children()) {
      if (!isSkippableOutlineRef(k)) kids.push_back(k);
    }
    std::size_t idx = 0;
    if (idx < kids.size() && kids[idx].isToken() && eqUpperAscii(kids[idx].text(), "UPDATE")) ++idx;
    if (idx >= kids.size()) return false;
    const std::string target = outlineCstName(kids[idx]);
    if (target.empty()) return false;
    rootLabel = withName("UPDATE", target);
    bodyContainer = *upd;
  } else if (verb == "DELETE") {
    auto del = stmt.deleteClause();
    if (!del) return false;
    auto fc = del->firstChildOfKind(cst::SyntaxKind::FromClause);
    if (!fc) return false;
    std::vector<cst::SyntaxRef> fKids;
    for (const auto k : fc.children()) {
      if (!isSkippableOutlineRef(k)) fKids.push_back(k);
    }
    std::size_t idx = 0;
    if (idx < fKids.size() && fKids[idx].isToken() && eqUpperAscii(fKids[idx].text(), "FROM")) ++idx;
    if (idx >= fKids.size()) return false;
    const std::string target = outlineCstName(fKids[idx]);
    if (target.empty()) return false;
    rootLabel = withName("DELETE", target);
    // Do not emit a duplicate FROM child for DELETE target table.
    const std::size_t savedCount = builder.result.roots.size();
    auto *root = builder.add(builder.result.roots, std::move(rootLabel), nodeRange);
    if (!root) return true;
    for (const auto ch : del->children()) {
      if (ch.kind() == cst::SyntaxKind::ReturningClause) {
        builder.add(root->children, "RETURNING", shifted(ch.fullRange(), begin), 1);
      }
    }
    std::stable_sort(root->children.begin(), root->children.end(),
                     [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
    return builder.result.roots.size() > savedCount;
  }

  const std::size_t savedCount = builder.result.roots.size();
  auto *root = builder.add(builder.result.roots, std::move(rootLabel), nodeRange);
  if (!root) return true;
  if (!outlineSimpleQueryClausesFromCst(builder, *root, bodyContainer, begin, 1)) {
    builder.result.roots.resize(savedCount);
    return false;
  }
  std::stable_sort(root->children.begin(), root->children.end(),
                   [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
  return true;
}

} // namespace

SqlOutline outlineSql(Dialect dialect, std::string source, LanguageOptions options) {
  OutlineBuilder builder{dialect, source, options, {}};
  if (source.size() > options.limits.sourceBytes) {
    builder.result.truncated = true;
    return std::move(builder.result);
  }
  try {
    std::vector<Diagnostic> normalizationErrors;
    auto normalized = normalizeConversionScript(dialect, source, options, normalizationErrors);
    if (!normalizationErrors.empty()) {
      builder.result.partial = true;
      normalized = source;
    }
    Compilation script(dialect, normalized, options, "<outline script>");
    const auto tokens = significant(script);
    builder.result.partial |= !script.diagnostics.empty();
    std::size_t count = 0, sqlServerBatch = 0;
    for (std::size_t i = 0; i < tokens.size() && builder.room();) {
      if (separator(tokens[i])) {
        ++i;
        continue;
      }
      if (++count > options.limits.statements) {
        builder.result.truncated = true;
        break;
      }
      const auto start = i;
      const auto begin = tokens[i].range.begin;
      const auto type = definitionType(tokens, i);
      const auto verb = asciiUpper(tokens[i].value);
      const bool routine = isRoutineStart(dialect, tokens, i, options);
      const bool routineDefinition = verb != "DROP" &&
          !hasFeatureGrammar({dialect, options.extension}, SqlFeature::DuckDbMacros) &&
          (routine || keyword(tokens, type, "FUNCTION") ||
           keyword(tokens, type, "PROCEDURE") || keyword(tokens, type, "PROC"));
      const bool package = keyword(tokens, type, "PACKAGE");
      const bool packageBody = package && keyword(tokens, type + 1, "BODY");
      const bool trigger = keyword(tokens, type, "TRIGGER");
      const bool firstInSqlServerBatch = syntaxDialectTraits(dialect).isSqlServer && i >= sqlServerBatch;
      if (firstInSqlServerBatch) sqlServerBatch = batchEnd(tokens, i, source);
      const auto batch = syntaxDialectTraits(dialect).isSqlServer ? sqlServerBatch : tokens.size();
      const bool anonymous = isAnonymousProceduralBlock(dialect, tokens, i, batch);
      const auto end = batch < tokens.size() ? tokens[batch].range.begin : normalized.size();
      const bool controlBatch = firstInSqlServerBatch && !routine &&
          sqlServerControlSyntax(tokens, i, end, options);
      auto advance = [&](std::size_t end) { while (i < tokens.size() && tokens[i].range.begin < end) ++i; };

      // Parsing one definition at a time avoids consuming the next root. A
      // MySQL client delimiter or an Oracle/SQL Server batch marker is already
      // normalized without shifting source byte offsets.
      if ((routine || controlBatch) && !builder.stopped()) {
        const auto parsed = parseRoutineForCompletion(dialect, normalized.substr(begin, end - begin), options,
                                                      nullptr, controlBatch);
        const auto remaining = std::lower_bound(tokens.begin() + i, tokens.begin() + batch,
            begin + outlineRoutineOriginEnd(parsed), [](const Token &token, std::size_t offset) {
              return token.range.begin < offset;
            });
        const bool wholeBatch = !syntaxDialectTraits(dialect).isSqlServer ||
            std::all_of(remaining, tokens.begin() + batch, separator);
        if (wholeBatch && parsed.diagnostics.empty() &&
            addRoutine(builder, parsed, begin, normalized, tokens, i)) {
          advance(begin + outlineRoutineScriptEnd(parsed));
          continue;
        }
      }

      const auto next = statementEndIndex({dialect, options.extension}, tokens, i);
      const auto last = std::min(next, tokens.size() - 1);
      auto range = SourceRange{begin, tokens[last].range.end};
      // Client delimiters are not part of the SQL node copied to the clipboard.
      auto nodeRange = range;
      if (separator(tokens[last]) && source[tokens[last].range.begin] != ';')
        nodeRange.end = last > start ? tokens[last - 1].range.end : begin;

      if ((routineDefinition || package) && syntaxDialectTraits(dialect).isPostgres &&
          addPgQuotedBody(builder, tokens, start, type, last + 1, nodeRange)) {
        i = last + 1;
        continue;
      }

      if (!packageBody && !routine && !anonymous) {
        const auto stmtSlice = normalized.substr(begin, range.end - begin);
        if (tryOutlineSimpleQueryOrDmlFromCst(builder, dialect, options, stmtSlice, verb, begin, nodeRange)) {
          i = last + 1;
          continue;
        }
        const auto parsed = compile(dialect, stmtSlice, options);
        if (parsed && parsed->syntaxValid && parsed->model.roots.size() == 1) {
          const auto rootId = parsed->model.roots.front();
          if (rootId && rootId <= parsed->model.queries.size()) {
            const auto &stmt = parsed->model.at(rootId - 1);
            if (auto *root = builder.add(builder.result.roots, statementName(*parsed, stmt, verb), nodeRange))
              builder.syntax(*root, *parsed, stmt, begin, 1);
            i = last + 1;
            continue;
          }
        }
        // Zero-copy SyntaxRef fallback outline for partial/malformed queries.
        if (verb == "SELECT" || verb == "WITH") {
          const auto cstRes = cst::parseSqlCstResilient(dialect, stmtSlice, options);
          if (cstRes.green) {
            const auto rootRef = cst::SyntaxRef::root(cstRes.green.get(), stmtSlice);
            if (auto *root = builder.add(builder.result.roots, verb, nodeRange, 0, true)) {
              for (const auto stmtRef : rootRef.childrenAs<cst::StatementRef>()) {
                for (const auto ch : stmtRef.children()) {
                  if (!ch.isNode() || ch.isMissing()) continue;
                  const auto r = ch.fullRange();
                  builder.add(root->children, cst::syntaxKindName(ch.kind()),
                              shifted(r, begin), 1, ch.hasErrors());
                }
              }
              if (!root->children.empty()) {
                i = last + 1;
                continue;
              }
            }
          }
        }
      }

      if (anonymous) {
        i = outlineProceduralAnonymousBlock(builder, tokens, i, batch);
      } else if (type < tokens.size() && (routineDefinition || package || trigger)) {
        const auto kind = asciiUpper(tokens[type].value);
        i = outlineProceduralDefinition(builder, tokens, type, batch, start, verb, kind);
      }
      if (i <= start && isStandaloneProceduralControl(dialect, verb, tokens, start, batch)) {
        i = outlineProceduralStatement(builder, tokens, start, batch, builder.result.roots, 0);
      }
      if (i <= start) {
        auto linkType = type;
        if (keyword(tokens, linkType, "SHARED")) ++linkType;
        if (keyword(tokens, linkType, "PUBLIC")) ++linkType;
        const bool oracleLink = syntaxDialectTraits(dialect).isOracle && keyword(tokens, linkType, "DATABASE") &&
            keyword(tokens, linkType + 1, "LINK");
        const bool foreignData = syntaxDialectTraits(dialect).isPostgres &&
            ((keyword(tokens, type, "USER") && keyword(tokens, type + 1, "MAPPING")) ||
             keyword(tokens, type, "SERVER") || keyword(tokens, type, "FOREIGN") ||
             (verb == "IMPORT" && keyword(tokens, start + 1, "FOREIGN")));
        auto label = oracleLink ? verb + " DATABASE LINK" :
            foreignData ? verb + " FOREIGN DATA" : builder.excerpt(nodeRange);
        builder.add(builder.result.roots, std::move(label), nodeRange, 0, true);
        i = last + 1;
      }
    }
  } catch (const CompilationAborted &) {
    builder.result.truncated = true;
  }
  return std::move(builder.result);
}

} // namespace quesail::sql::compiler
