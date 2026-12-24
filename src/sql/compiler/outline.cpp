#include "doris_signature.hpp"
#include "olap_explain.hpp"
#include "outline_internal.hpp"
#include "sqlserver_alter_index.hpp"
#include "quesail/sql/compiler/outline.hpp"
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

} // namespace

void outline_detail::OutlineBuilder::syntax(Node &root, const Compilation &parsed, const Statement &sql,
                                            std::size_t shift, std::size_t depth, std::size_t outerLocks) {
  if (!room(depth)) return;
  auto child = [&](std::string label, SourceRange range) {
    return add(root.children, std::move(label), shifted(range, shift), depth);
  };
  auto query = [&](Node &parent, QueryId id, std::size_t skippedLocks = 0) {
    if (const auto *nested = outlineAstQueryAt(parsed, id))
      syntax(parent, parsed, *nested, shift, depth + 1, skippedLocks);
  };
  if (sql.mysqlExplain && sql.mysqlExplain->olap) {
    const auto &plan = *sql.mysqlExplain->olap;
    if (const auto *option = detail::olapExplainOption(plan.mode)) {
      std::string label = "EXPLAIN ";
      label += option->word;
      if (option->requiresPlan(parsed.options.extension)) label += " PLAN";
      if (plan.process) label += " PROCESS";
      child(std::move(label), plan.prefix);
    }
  }
  if (sql.dorisIndexPolicy) {
    const auto &policy = *sql.dorisIndexPolicy;
    child(withName(detail::dorisPolicyKeyword(policy.listing), outlineAstIdentifier(parsed, policy.name.identifier)),
          {policy.kindRange.begin, policy.nameRange.end});
    for (std::size_t i = 0; i < policy.properties.size() && i < policy.propertyRanges.size(); ++i) {
      if (!room(depth)) break;
      child(policy.properties[i].first, policy.propertyRanges[i]);
    }
  }
  if (sql.dorisIndexBuild) {
    const auto &build = *sql.dorisIndexBuild;
    if (build.index) child(withName("INDEX", outlineAstIdentifier(parsed, build.index->identifier)), build.indexRange);
    child(withName("ON", outlineAstQualifiedName(parsed, build.table)), build.tableRange);
    for (const auto &partition : build.partitions) {
      if (!room(depth)) break;
      child(withName(build.temporary ? "TEMPORARY PARTITION" : "PARTITION", partition.value), partition.origin);
    }
    for (const auto &job : build.jobs) {
      if (!room(depth)) break;
      child(withName("JOB", std::to_string(job.id)), job.origin);
    }
  }
  if (sql.olapRefresh) {
    const auto &refresh = *sql.olapRefresh;
    if (!refresh.target.empty())
      child(withName(olapRefreshObjectName(refresh.kind), outlineAstQualifiedName(parsed, refresh.target)),
            {refresh.target.front().range.begin, refresh.target.back().range.end});
    if (refresh.invalidCache)
      child(*refresh.invalidCache ? "invalid_cache = true" : "invalid_cache = false", refresh.policyRange);
    for (const auto &partition : refresh.partitions) {
      if (!room(depth)) break;
      child(withName("PARTITION", partition.value), partition.origin);
    }
  }
  if (sql.olapNamespace) {
    if (sql.olapNamespace->catalog)
      child(withName("CATALOG", *sql.olapNamespace->catalog), sql.olapNamespace->catalogRange);
    if (sql.useSchema)
      child(withName("DATABASE", outlineAstIdentifier(parsed, sql.useSchema->identifier)), sql.useSchema->range);
  }
  if (sql.inspection && isOlapExtension(parsed.options.extension)) {
    const auto &show = *sql.inspection;
    if (!show.target.empty())
      child(withName(inspectionKindName(show.kind), outlineAstQualifiedName(parsed, show.target)),
            {show.target.front().range.begin, show.target.back().range.end});
    if (show.dorisFunction) {
      const auto &signature = *show.dorisFunction;
      for (const auto &argument : signature.arguments) {
        if (!room(depth)) break;
        child(withName("TYPE", outlineAstQualifiedName(parsed, argument.name)), argument.origin);
      }
      if (!signature.owner.empty())
        child(withName("FROM", outlineAstQualifiedName(parsed, signature.owner)),
              {signature.owner.front().range.begin, signature.owner.back().range.end});
    }
    if (!show.dorisBaseTable.empty())
      child(withName("ON", outlineAstQualifiedName(parsed, show.dorisBaseTable)),
            {show.dorisBaseTable.front().range.begin, show.dorisBaseTable.back().range.end});
    if (show.catalog) child(withName("CATALOG", outlineAstIdentifier(parsed, show.catalog->identifier)), show.catalog->range);
    if (show.database) child(withName("DATABASE", outlineAstIdentifier(parsed, show.database->identifier)), show.database->range);
  }
  if (sql.sqlServerPartitionDdl) {
    const auto &partition = *sql.sqlServerPartitionDdl;
    child(withName("PARTITION", outlineAstIdentifier(parsed, partition.name.identifier)), partition.origin);
  }
  if (sql.ddl) {
    const auto &ddl = *sql.ddl;
    if (ddl.oracleView) {
      const auto &view = *ddl.oracleView;
      const auto label = [&](const auto &key) {
        return withName(constraintLabel(key.kind), key.name ? outlineAstIdentifier(parsed, key.name->identifier) : std::string{});
      };
      if (view.action == OracleViewAction::Definition) {
        std::size_t property = 0, next = 0;
        for (std::size_t i = 0; i < ddl.columns.size() && room(depth); ++i) {
          const auto &column = ddl.columns[i];
          auto span = column.range;
          if (property < view.visibility.size() && view.visibility[property].first == i)
            span.end = view.visibility[property++].second.origin.end;
          const auto first = next;
          while (next < view.keys.size() && view.keys[next].aliasesBefore == i + 1 && view.keys[next].inlineColumn)
            span.end = view.keys[next++].origin.end;
          if (auto *entry = child(withName("COLUMN", outlineAstIdentifier(parsed, column.identifier)), span))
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
        const auto *element = outlineAstQueryAt(parsed, id);
        if (!element) continue;
        if (auto *entry = child(excerpt(shifted(element->range, shift)), element->range)) query(*entry, id);
      }
    std::size_t propertyColumn = 0;
    for (std::size_t i = 0; i < ddl.definitions.size(); ++i) {
      const auto &field = ddl.definitions[i];
      auto *column = child(withName("COLUMN", outlineAstIdentifier(parsed, field.name.identifier)), field.origin);
      if (column)
        for (const auto &key : field.constraints)
          add(column->children, constraintLabel(key.kind), shifted(key.origin, shift), depth + 1);
      if (ddl.trino && propertyColumn < ddl.trino->columnProperties.size() &&
          ddl.trino->columnProperties[propertyColumn].first == i) {
        const auto &properties = ddl.trino->columnProperties[propertyColumn++].second;
        if (column)
          for (const auto &entry : properties)
            add(column->children, withName("PROPERTY", outlineAstIdentifier(parsed, entry.name.identifier)),
                shifted(entry.origin, shift), depth + 1);
      }
    }
    if (ddl.trino) {
      for (const auto &like : ddl.trino->likes)
        child(withName("LIKE", outlineAstQualifiedName(parsed, like.table)), like.origin);
      for (const auto &entry : ddl.trino->properties)
        child(withName("PROPERTY", outlineAstIdentifier(parsed, entry.name.identifier)), entry.origin);
    }
    for (const auto &key : ddl.constraints)
      child(withName(constraintLabel(key.kind), key.name ? outlineAstIdentifier(parsed, key.name->identifier) : ""),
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
        SourceRange rawInput{}, castTypeOrigin{};
        if (!outlineAstMysqlArrayCastRanges(parsed, part.expression, rawInput, castTypeOrigin)) continue;
        const auto input = shifted(rawInput, shift);
        add(entry->children, withName("JSON", excerpt(input)), input, level + 1);
        const auto element = shifted({castTypeOrigin.begin, part.mysqlArray->keyword.end}, shift);
        if (room(level + 1)) add(entry->children, withName("AS", excerpt(element)), element, level + 1);
      }
    };
    functionalParts(&root, ddl.keys);
    for (const auto &index : ddl.tableIndexes) {
      auto *entry = child(withName("INDEX", index.name ? outlineAstIdentifier(parsed, index.name->identifier) : ""), index.origin);
      functionalParts(entry, index.keys);
    }
    if (ddl.sqlServerTableSwitch)
      child(withName("SWITCH TO", outlineAstQualifiedName(parsed, ddl.sqlServerTableSwitch->target)), ddl.sqlServerTableSwitch->origin);
    if (ddl.sqlServerAlterIndex) {
      const auto &action = *ddl.sqlServerAlterIndex;
      if (!ddl.indexedTable.empty())
        child(withName("ON", outlineAstQualifiedName(parsed, ddl.indexedTable)),
              {ddl.indexedTable.front().range.begin, ddl.indexedTable.back().range.end});
      if (auto *entry = child(std::string(sqlServerIndexActionName(action.action)), action.origin))
        for (const auto &option : action.options)
          add(entry->children, std::string(sqlServerIndexOptionName(option.kind)),
              shifted(option.origin, shift), depth + 1);
    }
    if (ddl.postgresInheritance)
      for (const auto &parent : ddl.postgresInheritance->parents)
        child(withName("INHERITS", outlineAstQualifiedName(parsed, parent.name)), parent.origin);
    for (const auto &action : ddl.actions) {
      auto *entry = child(excerpt(shifted(action.origin, shift)), action.origin);
      if (action.index) functionalParts(entry, action.index->keys);
    }
    for (const auto &directive : ddl.mysqlAlterDirectives) {
      if (!room(depth)) break;
      child(excerpt(shifted(directive.origin, shift)), directive.origin);
    }
    if (ddl.tiDbTtl) child(excerpt(shifted(ddl.tiDbTtl->origin, shift)), ddl.tiDbTtl->origin);
    if (ddl.names.size() > 1)
      for (const auto &name : ddl.names)
        if (!name.empty()) child(outlineAstQualifiedName(parsed, name), {name.front().range.begin, name.back().range.end});
  }
  if (sql.package) {
    const auto &pkg = *sql.package;
    if (!pkg.drop && !pkg.name.empty()) {
      if (!pkg.declarations.empty())
        child("HEADER", {sql.range.begin, pkg.declarations.front().origin.begin});
      // The package AST stores each declaration including its terminator.
      for (const auto &decl : pkg.declarations) {
        const std::string label =
            decl.kind == PackageDeclarationKind::Procedure
                ? withName("PROCEDURE", outlineAstIdentifier(parsed, decl.name.identifier))
                : decl.kind == PackageDeclarationKind::Function
                      ? withName("FUNCTION", outlineAstIdentifier(parsed, decl.name.identifier))
                      : excerpt(shifted(decl.origin, shift));
        if (auto *entry = child(label, decl.origin)) {
          for (const auto &parameter : decl.parameters)
            add(entry->children, withName("PARAM", outlineAstIdentifier(parsed, parameter.name.identifier)),
                shifted(parameter.origin, shift), depth + 1);
          for (const auto &field : decl.recordFields)
            add(entry->children, outlineAstIdentifier(parsed, field.name.identifier),
                shifted(field.origin, shift), depth + 1);
        }
      }
    }
  }
  if (sql.trigger && !sql.trigger->drop) {
    const auto &trigger = *sql.trigger;
    const auto *firstStep = trigger.body.empty() ? nullptr : outlineAstQueryAt(parsed, trigger.body.front());
    auto bodyBegin = firstStep ? firstStep->range.begin : sql.range.end;
    if (trigger.compound)
      for (const auto &token : parsed.tokens) {
        if (token.range.begin >= bodyBegin) break;
        if (token.kind == TokenKind::Word && asciiUpper(token.value) == "BEGIN") {
          bodyBegin = token.range.begin;
          break;
        }
      }
    if (auto *header = child("HEADER", {sql.range.begin, bodyBegin})) {
      if (!trigger.target.empty())
        add(header->children, withName("ON", outlineAstQualifiedName(parsed, trigger.target)),
            shifted(trigger.targetOrigin, shift), depth + 1);
      if (trigger.when)
        add(header->children, "WHEN", shifted(outlineAstExpressionRange(parsed, trigger.when), shift), depth + 1);
      if (trigger.postgres && !trigger.postgres->referencedTable.empty())
        add(header->children, withName("FROM", outlineAstQualifiedName(parsed, trigger.postgres->referencedTable)),
            shifted(trigger.postgres->referencedTableOrigin, shift), depth + 1);
      if (trigger.postgres && !trigger.postgres->function.empty())
        add(header->children, withName("EXECUTE FUNCTION", outlineAstQualifiedName(parsed, trigger.postgres->function)),
            shifted(trigger.postgres->functionOrigin, shift), depth + 1);
    }
    if (auto *body = child("BODY", {bodyBegin, sql.range.end}))
      for (auto id : trigger.body) {
        const auto *step = outlineAstQueryAt(parsed, id);
        if (!step) continue;
        const auto range = shifted(step->range, shift);
        if (auto *entry = add(body->children, excerpt(range), throughSemicolon(range), depth + 1))
          query(*entry, id);
      }
  }
  std::unordered_set<QueryId> included;
  if (sql.sqliteMaintenance) {
    const auto &operation = *sql.sqliteMaintenance;
    if (!operation.target.empty()) child(outlineAstQualifiedName(parsed, operation.target), operation.targetRange);
    if (operation.filename) child("INTO", outlineAstExpressionRange(parsed, operation.filename));
  }
  for (const auto &cte : sql.ctes) {
    included.insert(cte.query);
    if (auto *entry = child(withName("CTE", outlineAstIdentifier(parsed, cte.name.identifier)), cte.range)) {
      query(*entry, cte.query);
      if (cte.search)
        add(entry->children, cte.search->order == CteSearchOrder::DepthFirst ? "SEARCH DEPTH FIRST" : "SEARCH BREADTH FIRST",
            shifted(cte.search->origin, shift), depth + 1);
      if (cte.cycle)
        add(entry->children, "CYCLE", shifted(cte.cycle->origin, shift), depth + 1);
    }
  }
  const auto addLock = [&](const RowLockSyntax &lock) {
    child(lock.legacyShare ? "LOCK IN SHARE MODE" : "FOR " + std::string(rowLockStrengthName(lock.strength)),
          lock.origin);
  };
  const auto tailLocks = mySqlRowLockSuffixCount(sql);
  if (tailLocks) {
    const auto *last = &sql;
    while (const auto input = mySqlRowLockInput(*last)) {
      const auto *next = outlineAstQueryAt(parsed, input);
      if (!next) break;
      last = next;
    }
    if (outerLocks <= last->rowLocks.size() && tailLocks <= last->rowLocks.size() - outerLocks) {
      const auto end = last->rowLocks.size() - outerLocks;
      for (auto i = end - tailLocks; i < end; ++i) addLock(last->rowLocks[i]);
    }
  } else if (!sql.setOperation && !sql.mySqlQueryGroup) {
    for (std::size_t i = 0; i + outerLocks < sql.rowLocks.size(); ++i)
      addLock(sql.rowLocks[i]);
  }
  if (sql.mysqlSelectInto) child("INTO", sql.mysqlSelectInto->origin);
  if (sql.mysqlFileOutput)
    child(sql.mysqlFileOutput->dumpFile ? "INTO DUMPFILE" : "INTO OUTFILE", sql.mysqlFileOutput->origin);
  if (!sql.distinctOn.empty())
    child("DISTINCT ON", {outlineAstExpressionRange(parsed, sql.distinctOn.front()).begin,
                         outlineAstExpressionRange(parsed, sql.distinctOn.back()).end});
  if (sql.sqlServerOutput)
    child("FOR " + std::string(sqlServerOutputName(sql.sqlServerOutput->mode)), sql.sqlServerOutput->origin);
  if (sql.hierarchy) {
    const auto &tree = *sql.hierarchy;
    if (tree.startWith) child("START WITH", tree.startWithRange);
    if (tree.connectBy) child(tree.noCycle ? "CONNECT BY NOCYCLE" : "CONNECT BY", tree.connectByRange);
    if (tree.orderSiblingsRange.end) child("ORDER SIBLINGS BY", tree.orderSiblingsRange);
  }
  for (const auto &arm : sql.conflicts) {
    if (isDuplicateKeyAction(arm.action))
      child(arm.action == ConflictClause::Action::DuplicateKeyNothing ?
            "ON DUPLICATE KEY UPDATE NOTHING" : "ON DUPLICATE KEY UPDATE", arm.origin);
    else if (arm.action == ConflictClause::Action::Select) child("ON CONFLICT DO SELECT", arm.origin);
    else if (arm.action != ConflictClause::Action::None)
      child(arm.action == ConflictClause::Action::Nothing ? "ON CONFLICT DO NOTHING" : "ON CONFLICT DO UPDATE", arm.origin);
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
  if (sql.oracleErrorLogging) child("LOG ERRORS", sql.oracleErrorLogging->origin);
  if (sql.db2MergeElseIgnore) child("ELSE IGNORE", *sql.db2MergeElseIgnore);
  if (sql.postgresReturning) child("RETURNING", sql.postgresReturning->origin);
  if (sql.cockroachReturningNothing) child("RETURNING NOTHING", *sql.cockroachReturningNothing);
  const auto addPartitions = [&](Node &parent, const auto &definitions) {
    for (const auto &part : definitions) {
      auto *entry = add(parent.children, withName("PARTITION", outlineAstIdentifier(parsed, part.name.identifier)),
                        shifted(part.origin, shift), depth + 1);
      if (!entry) break;
      for (const auto &sub : part.subpartitions)
        if (!add(entry->children, withName("SUBPARTITION", outlineAstIdentifier(parsed, sub.name.identifier)),
                 shifted(sub.origin, shift), depth + 2)) break;
    }
  };
  if (sql.ddl && sql.ddl->partitionOperation) {
    const auto &operation = *sql.ddl->partitionOperation;
    if (auto *entry = child(partitionOperationName(operation.kind), operation.origin))
      addPartitions(*entry, operation.definitions);
  }
  if (sql.target && !sql.targetInTables && !sql.target->partitionSelection.empty())
    child("PARTITION", sql.target->partitionSelectionRange);
  if (sql.ddl && sql.ddl->partition) {
    const auto &partition = *sql.ddl->partition;
    if (auto *entry = child("PARTITION BY", partition.origin)) {
      if (partition.subpartition)
        add(entry->children, "SUBPARTITION BY", shifted(partition.subpartition->origin, shift), depth + 1);
      addPartitions(*entry, partition.definitions);
    }
  }
  for (const auto &table : sql.tables) {
    if (sql.mySqlQueryGroup) {
      if (auto *entry = child("Parenthesized query", table.range)) {
        included.insert(table.query);
        query(*entry, table.query, outerLocks + tailLocks);
      }
      continue;
    }
    auto label = table.join == JoinKind::First ? "FROM" : "JOIN";
    if (table.sqlServerFunction && table.lateralLeft)
      label = table.join == JoinKind::Left ? "OUTER APPLY" : "CROSS APPLY";
    if (auto *entry = child(withName(label, table.query
            ? table.alias ? outlineAstIdentifier(parsed, table.alias->identifier) : "(SELECT)"
            : outlineAstQualifiedName(parsed, table.name)), table.range)) {
      if (!table.partitionSelection.empty())
        add(entry->children, "PARTITION", shifted(table.partitionSelectionRange, shift), depth + 1);
      if (table.tiDbSnapshot)
        add(entry->children, "AS OF TIMESTAMP", shifted(table.tiDbSnapshot->origin, shift), depth + 1);
      if (table.snowflakeTimeTravel)
        add(entry->children, table.snowflakeTimeTravel->before ? "BEFORE" : "AT",
            shifted(table.snowflakeTimeTravel->origin, shift), depth + 1);
      included.insert(table.query);
      query(*entry, table.query);
    }
  }
  auto addQuery = [&](QueryId id, std::string label, std::size_t skippedLocks = 0) {
    if (!id || !included.insert(id).second) return;
    const auto *sub = outlineAstQueryAt(parsed, id);
    if (!sub) return;
    if (auto *entry = child(std::move(label), sub->range)) query(*entry, id, skippedLocks);
  };
  if (sql.oracleSession)
    for (const auto &setting : *sql.oracleSession)
      child(setting.parameter, setting.origin);
  if (sql.db2Schema)
    child(sql.db2Schema->value, sql.db2Schema->origin);
  if (sql.db2SetPath)
    for (const auto &term : sql.db2SetPath->terms)
      child(excerpt(shifted(term.origin, shift)), term.origin);
  if (sql.postgresRuntimeSetting && sql.postgresRuntimeSetting->system) {
    const auto &setting = *sql.postgresRuntimeSetting;
    const auto &system = *setting.system;
    if (system.cluster) child("FOR CLUSTER", *system.cluster);
    if (system.reload) child("RELOAD", *system.reload);
    if (system.force) child("FORCE", *system.force);
    child(setting.form == PgSettingForm::All ? "ALL" : joinedName(setting.parameter), setting.parameterOrigin);
  }
  if (sql.db2SetIsolation)
    child(sql.db2SetIsolation->level ? std::string(db2IsolationName(*sql.db2SetIsolation->level)) : "RESET",
          sql.db2SetIsolation->origin);
  if (sql.db2SetLockTimeout)
    child(excerpt(shifted(sql.db2SetLockTimeout->origin, shift)), sql.db2SetLockTimeout->origin);
  if (sql.firebirdSession)
    child(excerpt(shifted(sql.firebirdSession->origin, shift)), sql.firebirdSession->origin);
  if (sql.exasolSkyline) child("PREFERRING", sql.exasolSkyline->origin);
  if (sql.db2BusinessPortion) child("FOR PORTION OF BUSINESS_TIME", sql.db2BusinessPortion->origin);
  if (sql.db2WriteIsolation && sql.db2WriteIsolation->level)
    child("WITH " + std::string(db2IsolationName(*sql.db2WriteIsolation->level)), sql.db2WriteIsolation->origin);
  if (sql.transaction && sql.transaction->action == TransactionAction::OracleSet)
    child("SET TRANSACTION options", sql.transaction->oracleOptionsRange);
  if (sql.transaction && sql.transaction->cockroachTimestamp)
    child("AS OF SYSTEM TIME", sql.transaction->cockroachSnapshotOrigin);
  if (sql.systemTime)
    child("AS OF SYSTEM TIME", outlineAstExpressionRange(parsed, sql.systemTime));
  if (sql.transaction && sql.transaction->tiDbSnapshot)
    child("AS OF TIMESTAMP", sql.transaction->tiDbSnapshot->origin);
  if (sql.currentOf) {
    const auto &cursor = *sql.currentOf;
    const auto name = outlineAstIdentifier(parsed, cursor.name.identifier);
    child(withName(cursor.kind == CursorReferenceKind::Global ? "CURRENT OF GLOBAL" : "CURRENT OF", name),
          cursor.origin);
  }
  if (sql.ddl && sql.ddl->snowflakeClone)
    child(withName("CLONE", outlineAstQualifiedName(parsed, sql.ddl->snowflakeClone->source)), sql.ddl->snowflakeClone->origin);
  if (sql.source && (sql.h2Explain || sql.db2Explain || sql.postgresExplain || sql.mysqlExplain || sql.tiDbExplain ||
                     sql.cockroachExplain || sql.postgresCursor || sql.sqlServerCursor ||
                     (sql.prepared && sql.prepared->action == PreparedAction::Prepare))) {
    const auto *nested = outlineAstQueryAt(parsed, sql.source);
    if (nested) {
      std::string label = statementKindName(nested->kind);
      if (nested->target) label = withName(label, outlineAstQualifiedName(parsed, nested->target->name));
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
  if (sql.exasolSkyline) {
    for (const auto &term : sql.exasolSkyline->terms) expressions.push_back(term.expression);
    expressions.insert(expressions.end(), sql.exasolSkyline->partitionBy.begin(), sql.exasolSkyline->partitionBy.end());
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
  if (sql.oracleErrorLogging) expressions.push_back(sql.oracleErrorLogging->tag);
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
    if (!id || !seen.insert(id).second) continue;
    QueryId exprQuery = 0;
    std::vector<ExprId> operands;
    if (!outlineAstExpressionInspect(parsed, id, exprQuery, operands)) continue;
    addQuery(exprQuery, "SUBQUERY");
    expressions.insert(expressions.end(), operands.begin(), operands.end());
  }
  std::stable_sort(root.children.begin(), root.children.end(),
                   [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
}

namespace {

std::unique_ptr<Compilation> syntaxOnly(Dialect dialect, std::string input,
                                        const LanguageOptions &options) {
  auto parsed = std::make_unique<Compilation>(dialect, std::move(input), options, "<outline>");
  lex(*parsed);
  if (parsed->diagnostics.empty()) createParser(*parsed)->parse();
  return parsed;
}

std::string statementName(const Compilation &parsed, const Statement &stmt,
                          const std::string &verb) {
  if (stmt.informixDatabaseSession) {
    const auto &session = *stmt.informixDatabaseSession;
    if (session.close) return "CLOSE DATABASE";
    return withName("DATABASE", session.database + (session.server.empty() ? "" : "@" + session.server));
  }
  if (stmt.postgresEventTrigger)
    return withName(verb + " EVENT TRIGGER", outlineAstIdentifier(parsed, stmt.postgresEventTrigger->name.identifier));
  if (stmt.postgresForeignData) {
    using Object = PgForeignDataObject;
    const auto &command = *stmt.postgresForeignData;
    const auto type = command.object == Object::Schema ? "FOREIGN SCHEMA" :
        command.object == Object::Server ? "SERVER" :
        command.object == Object::UserMapping ? "USER MAPPING" : "FOREIGN DATA WRAPPER";
    const auto &object = command.name ? command.name : command.server;
    return withName(verb + " " + type, object ? outlineAstIdentifier(parsed, object->identifier) : std::string{});
  }
  if (stmt.ddl)
    return withName(verb + (stmt.ddl->postgresForeignTable ? " FOREIGN " : " ") + asciiUpper(objectKindName(stmt.ddl->object)),
                    outlineAstQualifiedName(parsed, stmt.ddl->name));
  if (stmt.oracleCloseLink) return withName("ALTER SESSION CLOSE DATABASE LINK", stmt.oracleCloseLink->name);
  if (stmt.oracleDatabaseLink) return withName(verb + " DATABASE LINK", stmt.oracleDatabaseLink->name);
  if (stmt.trigger) return withName(verb + " TRIGGER", outlineAstQualifiedName(parsed, stmt.trigger->name));
  if (stmt.package) return withName(verb + " PACKAGE", outlineAstQualifiedName(parsed, stmt.package->name));
  if (stmt.spannerChangeStream)
    return withName(verb + " CHANGE STREAM", outlineAstQualifiedName(parsed, stmt.spannerChangeStream->name));
  if (stmt.sqliteMaintenance)
    return withName(sqliteMaintenanceName(stmt.sqliteMaintenance->action), outlineAstQualifiedName(parsed, stmt.sqliteMaintenance->target));
  if (stmt.postgresRuntimeSetting && stmt.postgresRuntimeSetting->system)
    return stmt.postgresRuntimeSetting->action == PgSettingAction::Reset ? "ALTER SYSTEM RESET" : "ALTER SYSTEM SET";
  if (stmt.sqlServerCursor)
    return withName(verb, outlineAstIdentifier(parsed, stmt.sqlServerCursor->name.identifier));
  if (stmt.postgresCursor) {
    const auto &cursor = *stmt.postgresCursor;
    if (cursor.action == PgCursorAction::Close && cursor.all) return "CLOSE ALL";
    return withName(verb, outlineAstIdentifier(parsed, cursor.name.identifier));
  }
  if (stmt.prepared && !stmt.prepared->all) {
    if (stmt.prepared->action == PreparedAction::ExecuteImmediate) return "EXECUTE IMMEDIATE";
    const auto label = stmt.prepared->action == PreparedAction::DescribeInput ? "DESCRIBE INPUT" :
        stmt.prepared->action == PreparedAction::DescribeOutput ? "DESCRIBE OUTPUT" : verb;
    return withName(label, outlineAstIdentifier(parsed, stmt.prepared->name.identifier));
  }
  if (stmt.target)
    return withName(stmt.cockroachUpsert ? "UPSERT" : statementKindName(stmt.kind), outlineAstQualifiedName(parsed, stmt.target->name));
  if (!stmt.routine.empty()) {
    auto routine = outlineAstQualifiedName(parsed, stmt.routine);
    if (stmt.oracleRoutineLink) routine += "@" + stmt.oracleRoutineLink->name;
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
      const bool firstInSqlServerBatch = dialect == Dialect::SQLServer && i >= sqlServerBatch;
      if (firstInSqlServerBatch) sqlServerBatch = batchEnd(tokens, i, source);
      const auto batch = dialect == Dialect::SQLServer ? sqlServerBatch : tokens.size();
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
        const bool wholeBatch = dialect != Dialect::SQLServer ||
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

      if ((routineDefinition || package) && dialect == Dialect::PostgreSQL &&
          addPgQuotedBody(builder, tokens, start, type, last + 1, nodeRange)) {
        i = last + 1;
        continue;
      }

      if (!packageBody && !routine && !anonymous) {
        const auto stmtSlice = normalized.substr(begin, range.end - begin);
        const auto parsed = syntaxOnly(dialect, stmtSlice, options);
        if (parsed->diagnostics.empty() && parsed->statements.size() == 1) {
          const auto &stmt = parsed->statements.front();
          if (auto *root = builder.add(builder.result.roots, statementName(*parsed, stmt, verb), nodeRange))
            builder.syntax(*root, *parsed, stmt, begin, 1);
          i = last + 1;
          continue;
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
        const bool oracleLink = dialect == Dialect::Oracle && keyword(tokens, linkType, "DATABASE") &&
            keyword(tokens, linkType + 1, "LINK");
        const bool foreignData = dialect == Dialect::PostgreSQL &&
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
