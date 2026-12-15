#pragma once

#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <map>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler::mysql_generated {

inline bool computed(const ColumnDefinition &column) {
  return column.mysqlGenerated != MySqlGeneratedStorage::Ordinary;
}

// MySQL transition records do not expose generated fields. Trim only the
// local image: normal SELECTs and the catalog keep their original ordinals.
inline void restrictTriggerImage(TableDefinition &image, DialectProfile profile) {
  if (profile.dialect != Dialect::MySQL || !hasFeatureGrammar(profile, SqlFeature::MySqlGeneratedColumns)) return;
  image.columns.erase(std::remove_if(image.columns.begin(), image.columns.end(), computed), image.columns.end());
}

// Use the assignment's actual binding. UPDATE t JOIN u can write either
// table, and ON DUPLICATE KEY exposes a second, incoming row for reads.
inline const ColumnDefinition *boundField(const ModelStatement &q, const ModelExpression &field) {
  if (!field.binding || field.binding->scope != q.id || field.binding->table >= q.tables.size()) return nullptr;
  const auto &table = q.tables[field.binding->table];
  if (!table.definition || field.binding->column >= table.definition->columns.size()) return nullptr;
  return &table.definition->columns[field.binding->column];
}

// Keep dependencies distinct from ordinary key columns: indexing an IF
// over (active, email) does not create an ordered index on those columns.
// Store expression IDs rather than a copy of the SQL or the table shape.
inline void collectIndexInputs(Compilation &c, ModelStatement &q) {
  if (!q.ddl || c.dialect != Dialect::MySQL || c.options.extension != SqlExtension::None) return;
  const auto collect = [&](IndexElement &key) {
    if (!key.mysqlExpressionKey || !key.expression) return;
    auto inputs = std::make_shared<MySqlFunctionalInputs>();
    std::vector<ExprId> pending{key.expression};
    std::unordered_set<ExprId> seen;
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      if (!id || !seen.insert(id).second) continue;
      const auto &item = q.expressions.at(id);
      if (item.query || item.localSymbol || item.kind == ExprKind::Variable ||
          item.kind == ExprKind::Parameter) {
        inputs->resolved = false;
        continue;
      }
      if (item.kind == ExprKind::Name) {
        inputs->columns.push_back(id);
        if (!boundField(q, item)) inputs->resolved = false;
      }
      pending.insert(pending.end(), item.operands.rbegin(), item.operands.rend());
    }
    key.mysqlFunctionalInputs = std::move(inputs);
  };
  for (auto &key : q.ddl->keys) collect(key);
  for (auto &index : q.ddl->tableIndexes)
    for (auto &key : index.keys) collect(key);
  for (auto &action : q.ddl->actions)
    if (action.index && !action.indexCreationSkipped)
      for (auto &key : action.index->keys) collect(key);
}

inline void validateWrites(Compilation &c, const ModelStatement &q, std::optional<std::size_t> sourceWidth) {
  if (q.kind != StatementKind::Insert && q.kind != StatementKind::Update) return;
  const bool maria = c.dialect == Dialect::MariaDB;
  // The compiler's diagnostics block execution. Never turn a mode-dependent
  // warning into an error when the server's SQL_MODE is unavailable.
  if (maria && (!c.options.mariaDbStrictMode.value_or(false) ||
                std::find(q.modifiers.begin(), q.modifiers.end(), "IGNORE") != q.modifiers.end())) return;
  const auto reject = [&](const ColumnDefinition &column, SourceRange origin) {
    c.report(DiagnosticCode::InvalidQueryShape, origin,
             std::string(maria ? "生成列仅允许写入 DEFAULT 或 NULL：" : "生成列仅允许写入 DEFAULT：") + column.name);
  };
  const auto check = [&](const ColumnDefinition &column, const ModelExpression &value) {
    if (value.kind == ExprKind::Default || (maria && value.kind == ExprKind::Null)) return;
    reject(column, value.origin);
  };
  const auto assignments = [&](const std::vector<Assignment> &entries) {
    for (const auto &entry : entries) {
      checkStop(c);
      const auto &value = q.expressions.at(entry.value);
      for (std::size_t i = 0; i < entry.targets.size(); ++i) {
        const auto *column = boundField(q, q.expressions.at(entry.targets[i]));
        if (!column || !computed(*column)) continue;
        check(*column, value.kind == ExprKind::Row && value.operands.size() == entry.targets.size()
                           ? q.expressions.at(value.operands[i]) : value);
      }
    }
  };
  assignments(q.assignments);
  for (const auto &conflict : q.conflicts) assignments(conflict.assignments);
  if (q.kind != StatementKind::Insert || !q.target || !q.target->definition ||
      (q.insertSource != InsertSource::Values && q.insertSource != InsertSource::Query)) return;
  const auto &table = *q.target->definition;
  // Named writes are checkable even with a partial snapshot. Positional
  // writes require a proven order; INVISIBLE fields consume no slot.
  std::vector<std::pair<std::size_t, const ColumnDefinition *>> slots;
  if (q.columns.empty()) {
    if (!table.complete || !table.arityKnown) return;
    std::size_t ordinal = 0;
    for (const auto &column : table.columns) {
      checkStop(c);
      if (column.hidden) continue;
      if (computed(column)) slots.emplace_back(ordinal, &column);
      ++ordinal;
    }
  } else {
    std::map<std::string, const ColumnDefinition *> generated;
    for (const auto &column : table.columns) {
      checkStop(c);
      if (computed(column)) generated.emplace(asciiUpper(column.name), &column);
    }
    if (generated.empty()) return;
    for (std::size_t i = 0; i < q.columns.size(); ++i) {
      checkStop(c);
      const auto found = generated.find(asciiUpper(q.columns[i]));
      if (found != generated.end()) slots.emplace_back(i, found->second);
    }
  }
  if (slots.empty()) return;
  for (const auto &row : q.rows) {
    for (const auto &[ordinal, column] : slots) {
      checkStop(c);
      if (ordinal >= row.size()) break;
      check(*column, q.expressions.at(row[ordinal]));
    }
  }
  if (q.insertSource == InsertSource::Query && q.source && !maria) {
    const auto &source = c.model.queries.at(q.source - 1);
    const auto width = sourceWidth.value_or(q.columns.size());
    for (const auto &[ordinal, column] : slots) {
      checkStop(c);
      if (ordinal >= width) break;
      reject(*column, source.origin);
    }
  }
}

inline bool nonDeterministicBuiltin(const ModelExpression &e) {
  if (e.name.size() != 1 || (!e.nameQuoted.empty() && e.nameQuoted.front())) return false;
  const auto name = asciiUpper(e.name.front());
  return name == "RAND" || name == "UUID" || name == "UUID_SHORT" || name == "NOW" ||
         name == "SYSDATE" || name == "CURRENT_TIMESTAMP" || name == "CURRENT_DATE" ||
         name == "CURDATE" || name == "CURRENT_TIME" || name == "CURTIME" || name == "CURRENT_USER" ||
         name == "CONNECTION_ID" || name == "SLEEP" || name == "GET_LOCK" || name == "RELEASE_LOCK";
}

inline bool nonDeterministic(const ModelExpression &e, Dialect dialect) {
  const auto volatility = callVolatility(e, dialect);
  return volatility == FunctionVolatility::Volatile || volatility == FunctionVolatility::Stable ||
         nonDeterministicBuiltin(e);
}

using Ordinals = std::map<std::string, std::size_t>;

inline void validateExpression(Compilation &c, const ModelStatement &q,
                               const BasicColumnSpec<std::string, std::vector<std::string>> &column,
                               const Ordinals &ordinals) {
  if (!column.generated) return;
  const bool mysql = c.dialect == Dialect::MySQL;
  const bool maria = c.dialect == Dialect::MariaDB;
  const auto target = asciiUpper(column.name);
  const auto position = ordinals.find(target);
  std::vector<ExprId> work{column.generated};
  while (!work.empty()) {
    checkStop(c);
    const auto &e = q.expressions.at(work.back());
    work.pop_back();
    const auto error = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::move(message));
    };
    if (e.query || e.kind == ExprKind::Subquery || e.kind == ExprKind::Exists) {
      error("生成列表达式不能使用子查询");
      continue;
    }
    if (e.kind == ExprKind::Window || e.kind == ExprKind::AggregateFilter) {
      error("生成列表达式不能使用窗口函数或聚合函数");
      continue;
    }
    if (e.kind == ExprKind::Parameter || e.kind == ExprKind::Variable || e.localSymbol) {
      error("生成列表达式不能使用参数或变量");
    } else if (e.kind == ExprKind::Call) {
      const auto kind = callKind(e, c.dialect);
      if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window)
        error("生成列表达式不能使用窗口函数或聚合函数");
      else if (mysql && (!e.routineSchema.empty() || e.name.size() > 1))
        error("生成列表达式不能调用存储函数");
      else if ((mysql || c.dialect == Dialect::TiDB || (maria && column.stored)) &&
               nonDeterministic(e, c.dialect))
        error("生成列表达式不能使用非确定性函数");
    } else if (e.kind == ExprKind::Name && !e.name.empty()) {
      const auto *source = boundField(q, e);
      if (asciiUpper(e.name.back()) == target)
        error("生成列不能引用自身");
      else if (source && mysql && source->mysqlAutoIncrement)
        error("生成列表达式不能引用 AUTO_INCREMENT 列");
      else if (source && computed(*source) && (mysql || maria || c.dialect == Dialect::TiDB)) {
        if (position != ordinals.end() && e.binding->column > position->second)
          error("生成列只能引用定义在它之前的其他生成列");
      }
    }
    work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
}

inline void validateDefinitions(Compilation &c, const ModelStatement &q, const TableDefinition *shape) {
  const auto &ddl = *q.ddl;
  if (ddl.object != ObjectKind::Table) return;
  Ordinals ordinals;
  if (shape && shape->complete && shape->arityKnown) {
    for (std::size_t i = 0; i < shape->columns.size(); ++i) {
      checkStop(c);
      if (computed(shape->columns[i])) ordinals.emplace(asciiUpper(shape->columns[i].name), i);
    }
  }
  for (const auto &column : ddl.definitions) validateExpression(c, q, column, ordinals);
  for (const auto &action : ddl.actions)
    if (action.column) validateExpression(c, q, *action.column, ordinals);
}

} // namespace quesail::sql::compiler::mysql_generated
