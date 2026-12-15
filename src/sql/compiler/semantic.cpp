#include "quesail/sql/compiler/mysql_numeric.hpp"
#include "mysql_array_index.hpp"
#include "mysql_json_functions.hpp"
#include "mysql_generated.hpp"
#include "calendar_fields.hpp"
#include "doris_policy.hpp"
#include "doris_columns.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "aggregate_functions.hpp"
#include "db2_order.hpp"
#include <unordered_map>
#include "db2i.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "tidb_index.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_set>
#include <utility>
namespace quesail::sql::compiler {
bool possibleMySqlFullTextColumn(ValueType category, const SqlType *type) {
  if (!type || (type->family == TypeFamily::Unknown && type->opaqueName.empty()))
    return category == ValueType::Unknown || category == ValueType::String;
  return !type->arrayDimensions && (type->family == TypeFamily::String ||
      type->family == TypeFamily::Character || type->family == TypeFamily::VarCharacter);
}
ValueType typeCategory(const std::vector<std::string> &name, Dialect dialect) {
  if (name.size() != 1)
    return ValueType::Unknown;
  const auto spelling = asciiUpper(name[0]);
  const auto n = isMySqlDialect(dialect) ? mysqlNumericBase(spelling) : std::string_view(spelling);
  if (isMySqlDialect(dialect) && n == "DEC") return ValueType::Decimal;
  for (auto word :
       {"INT", "INTEGER", "SMALLINT", "BIGINT", "TINYINT", "MEDIUMINT",
        "PLS_INTEGER", "BINARY_INTEGER", "INT2", "INT4", "INT8"})
    if (n == word)
      return ValueType::Integer;
  for (auto word : {"DECIMAL", "NUMERIC", "NUMBER", "FLOAT", "DOUBLE", "REAL",
                    "DOUBLE PRECISION", "BINARY_FLOAT", "BINARY_DOUBLE",
                    "MONEY", "SMALLMONEY"})
    if (n == word)
      return ValueType::Decimal;
  for (auto word :
       {"CHAR", "VARCHAR", "VARCHAR2", "NVARCHAR", "NVARCHAR2", "NCHAR", "TEXT",
        "NTEXT", "CLOB", "NCLOB", "CHARACTER", "CHARACTER VARYING"})
    if (n == word)
      return ValueType::String;
  if (n == "BIT" && dialect == Dialect::SQLServer)
    return ValueType::Integer;
  if (n == "BOOL" || n == "BOOLEAN")
    return ValueType::Boolean;
  for (auto word :
       {"BINARY", "VARBINARY", "BLOB", "BYTEA", "RAW", "IMAGE", "BIT"})
    if (n == word)
      return ValueType::Binary;
  return ValueType::Unknown;
}
void inferModelTypes(ModelSelect &query, DialectProfile profile) {
  const auto dialect = profile.dialect;
  auto common = [](ValueType a, ValueType b) {
    if (a == ValueType::Null)
      return b;
    if (b == ValueType::Null)
      return a;
    if (a == b)
      return a;
    if ((a == ValueType::Integer && b == ValueType::Decimal) ||
        (b == ValueType::Integer && a == ValueType::Decimal))
      return ValueType::Decimal;
    return ValueType::Unknown;
  };
  for (std::size_t id = 1; id < query.expressions.size(); ++id) {
    auto &e = query.expressions[id];
    auto child = [&](std::size_t index) {
      return index < e.operands.size() &&
                     e.operands[index] < query.expressions.size()
                 ? query.expressions[e.operands[index]].type
                 : ValueType::Unknown;
    };
    if (e.outputColumn && *e.outputColumn < query.projections.size()) {
      const auto ref = query.projections[*e.outputColumn].expression;
      if (!e.expandedOutputField && ref < query.expressions.size())
        e.type = query.expressions[ref].type;
      continue;
    }
    if (e.kind == ExprKind::Window || e.kind == ExprKind::AggregateFilter ||
        e.kind == ExprKind::OracleReturningColumn) {
      e.type = child(0);
      continue;
    }
    if (e.kind == ExprKind::SqlTrim) {
      e.type = child(0) == ValueType::Binary ? ValueType::Binary : ValueType::String;
      continue;
    }
    if (e.kind == ExprKind::TypedLiteral) {
      e.type=e.castType?valueCategory(resolveDeclaredType(*e.castType,profile,TypeUse::Literal).type):ValueType::Unknown;
      continue;
    }
    if (e.kind == ExprKind::Cast || e.kind == ExprKind::TypeAnnotation || e.kind == ExprKind::Convert ||
        (e.sqlServerJsonClause && e.sqlServerJsonClause->kind == SqlServerJsonClause::Kind::Returning)) {
      e.type = e.castType ? valueCategory(resolveDeclaredType(*e.castType, profile, TypeUse::Cast).type) : typeCategory(e.name, dialect);
      continue;
    }
    if (e.kind == ExprKind::Unary) {
      e.type =
          e.value == "NOT" || e.value == "IS NULL" || e.value == "IS NOT NULL"
              ? ValueType::Boolean
              : child(0);
      continue;
    }
    if (e.kind == ExprKind::LikeEscape || e.kind == ExprKind::IsNull || e.kind == ExprKind::TruthTest ||
        e.kind == ExprKind::CouchbasePresenceTest ||
        e.kind == ExprKind::PostgresJsonPredicate || e.kind == ExprKind::In ||
        e.kind == ExprKind::Between || e.kind == ExprKind::Quantified ||
        e.kind == ExprKind::HsqlDbPeriodPredicate || e.kind == ExprKind::HsqlDbRowOverlaps ||
        e.kind == ExprKind::Exists) {
      e.type = ValueType::Boolean;
      continue;
    }
    if (e.kind == ExprKind::Binary) {
      if (postgresDistanceOperator(profile, e.value) != PostgresDistance::None) {
        e.type = ValueType::Unknown; // The overload is resolved during type inference.
      } else if (e.value == "DIV") {
        e.type = ValueType::Integer;
      } else if (profile.extension == SqlExtension::DuckDb && (e.value == "/" || e.value == "//")) {
        e.type = ValueType::Unknown;
      } else if (profile.extension == SqlExtension::EdbAdvancedServer && (e.value == "**" || e.value == "^")) {
        e.type = ValueType::Decimal;
      } else if (e.value == "+" || e.value == "-" || e.value == "*" ||
          e.value == "/" || e.value == "%") {
        const auto a = child(0), b = child(1);
        const bool numeric =
            (a == ValueType::Integer || a == ValueType::Decimal) &&
            (b == ValueType::Integer || b == ValueType::Decimal);
        if (numeric)
          e.type = e.value == "/" && (dialect == Dialect::Oracle ||
                                      isMySqlDialect(dialect))
                       ? ValueType::Decimal
                       : common(a, b);
      } else if (e.value == "->" || e.value == "->>")
        e.type = e.value == "->>" ? ValueType::String : ValueType::Unknown;
      else if (e.value == "CONCAT")
        e.type = ValueType::String;
      else
        e.type = ValueType::Boolean;
      continue;
    }
    if (e.kind == ExprKind::Case && !e.operands.empty()) {
      auto type = child(e.operands.size() - 1);
      for (std::size_t i = e.value == "simple" ? 2 : 1;
           i + 1 < e.operands.size(); i += 2)
        type = common(type, child(i));
      e.type = type;
      continue;
    }
    if (e.kind != ExprKind::Call || e.name.empty() || e.oracleCollectionSubscript)
      continue;
    if(e.routineResolved) continue;
    auto op=builtinOperator(dialect,e.name,e.nameQuoted,e.argumentCount());
    if(!op)continue;
    if(op->fixedResult!=ValueType::Unknown)e.type=op->fixedResult;
    else if (dialect == Dialect::SQLServer && op->name == "ISNULL" && e.argumentCount() == 2 &&
             query.expressions.at(e.operands.front()).kind == ExprKind::Null) {
      e.type = child(1) == ValueType::Null ? ValueType::Integer : child(1);
    }
    else if(op->resultFromFirst)e.type=child(0);
    else if (dialect == Dialect::Oracle && op->name == "NVL2" && e.argumentCount() == 3)
      e.type = common(child(1), child(2));
    else if(op->commonResult) {
      auto type=ValueType::Null;
      // MySQL IF chooses between arguments 2 and 3. Its predicate never
      // contributes a value, even when both result arguments are NULL.
      const std::size_t first = isMySqlDialect(dialect) && op->name == "IF" ? 1 : 0;
      for (std::size_t i = first; i < e.argumentCount(); ++i) type = common(type, child(i));
      e.type=type;
    }
  }
}
namespace {
bool builtinCandidate(const ModelExpression &e,Dialect dialect) {
  return !e.routineResolved && e.kind==ExprKind::Call && !e.oracleCollectionSubscript &&
         bool(builtinOperator(dialect,e.name,e.nameQuoted,e.argumentCount()));
}
bool aggregate(const ModelExpression &e,Dialect dialect) {
  return callKind(e,dialect)==RoutineKind::Aggregate;
}
bool windowOnly(const ModelExpression &e,Dialect dialect) {
  return callKind(e,dialect)==RoutineKind::Window;
}
class Semantics {
  Compilation &c;
  std::size_t visits = 0;
  std::set<std::tuple<std::size_t, std::size_t, std::string>> reported;
  void report(const ModelExpression &e, const std::string &message,
              DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
    if (reported.insert({e.origin.begin, e.origin.end, message}).second)
      c.report(code, e.origin, message);
  }
  const ModelExpression &expr(const ModelSelect &q, ExprId id) {
    if (!id || id >= q.expressions.size()) {
      c.report(DiagnosticCode::InvalidQueryShape, q.origin,
               "invalid expression reference in semantic analysis");
      throw CompilationAborted{};
    }
    return q.expressions[id];
  }
  // Reused CTEs can have many consumers. Inspect their ORDER BY once, and
  // never inline their expressions into the consuming query's ID space.
  std::unordered_map<QueryId, bool> db2ConstantOrdering;
  bool db2ConstantSort(const ModelSelect &source) {
    if (source.setOperation || source.valuesQuery) return false;
    if (const auto hit = db2ConstantOrdering.find(source.id); hit != db2ConstantOrdering.end())
      return hit->second;
    std::vector<ExprId> pending;
    for (const auto &order : source.orderBy) {
      checkExpressionBudget();
      const auto &key = expr(source, order.expression);
      if (key.outputColumn) {
        if (*key.outputColumn >= source.projections.size()) return false;
        pending.push_back(source.projections[*key.outputColumn].expression);
      } else if (key.kind == ExprKind::Number) {
        // An ordinal may refer to an output expanded from a wildcard.
        return false;
      } else pending.push_back(order.expression);
    }
    bool constant = true;
    while (constant && !pending.empty()) {
      checkExpressionBudget();
      const auto &value = expr(source, pending.back());
      pending.pop_back();
      switch (value.kind) {
      case ExprKind::Number: case ExprKind::String: case ExprKind::BinaryLiteral:
      case ExprKind::Boolean: case ExprKind::TypedLiteral: case ExprKind::Null:
      case ExprKind::Parameter:
        break;
      case ExprKind::Cast: case ExprKind::Unary: case ExprKind::Binary:
        pending.insert(pending.end(), value.operands.begin(), value.operands.end());
        break;
      default:
        // An unknown expression is not proof of a constant sort.
        constant = false;
        break;
      }
    }
    db2ConstantOrdering.emplace(source.id, constant);
    return constant;
  }
  void db2InheritedSort(const ModelSelect &q, const ModelExpression &key,
                        bool inWindow, bool rangeOffset = false) {
    if (!key.rowBinding) return; // The binder reports missing or ambiguous sources.
    const auto &table = q.tables.at(key.rowBinding->table);
    switch (db2OrderSource(c.model, table, c.options.extension, inWindow)) {
    case Db2OrderSource::Ineligible:
      report(key, "Db2 ORDER OF requires an eligible nested table expression or CTE");
      return;
    case Db2OrderSource::MissingOrder:
      report(key, "Db2 ORDER OF references a source without its own ORDER BY");
      return;
    case Db2OrderSource::Unknown: case Db2OrderSource::Unspecified:
      return;
    case Db2OrderSource::Ordered:
      break;
    }
    const auto *source = &c.model.at(table.query - 1);
    if ((c.options.extension == SqlExtension::None || (isDb2ForI(c.options.extension) && inWindow)) &&
        db2ConstantSort(*source))
      report(key, "Db2 ORDER OF requires an ordering that depends on source data");
    // A single written key can inherit several sort expressions, including
    // through another ORDER OF. RANGE offsets still require a single key.
    for (std::size_t depth = 0; rangeOffset && depth < c.options.limits.nesting; ++depth) {
      checkExpressionBudget();
      if (source->orderBy.size() > 1) {
        report(key, "Db2 RANGE with an offset cannot inherit multiple sort keys");
        return;
      }
      if (source->orderBy.empty()) return;
      const auto &inner = expr(*source, source->orderBy.front().expression);
      if (inner.kind != ExprKind::Db2OrderOf || !inner.rowBinding) return;
      const auto next = source->tables.at(inner.rowBinding->table).query;
      if (!next) return;
      source = &c.model.at(next - 1);
    }
  }
  void db2WindowKeys(const ModelSelect &q, const ModelExpression &e) {
    // Only the partition and sort expressions have these restrictions.
    // The OLAP function arguments and frame offsets have different rules.
    const auto count = e.window->partitions + e.window->ordering.size();
    if (!count) return;
    std::vector<ExprId> pending;
    for (std::size_t i = 1; i <= count && i < e.operands.size(); ++i)
      pending.push_back(e.operands[i]);
    std::unordered_set<ExprId> seen;
    while (!pending.empty()) {
      checkExpressionBudget();
      const auto id = pending.back();
      pending.pop_back();
      if (!id || !seen.insert(id).second) continue;
      const auto &part = expr(q, id);
      if (part.kind == ExprKind::Db2OrderOf) {
        db2InheritedSort(q, part, true, e.window->frameUnit == "RANGE" && e.operands.size() > count + 1);
        continue;
      }
      if (part.query) {
        report(part, "Db2 window partition and ordering expressions cannot contain a subquery");
        continue;
      }
      if (part.kind == ExprKind::Window) continue; // Diagnosed by the nesting walk.
      if (part.kind == ExprKind::Call) {
        if (callVolatility(part, c.dialect) == FunctionVolatility::Volatile)
          report(part, "Db2 requires deterministic partition and order keys in OVER");
        if (part.name.size() == 1 && (part.nameQuoted.empty() || !part.nameQuoted.front()) &&
            (part.name.front() == "XMLQUERY" || part.name.front() == "XMLEXISTS"))
          report(part, "Db2 does not allow XMLQUERY or XMLEXISTS in window keys");
      }
      pending.insert(pending.end(), part.operands.begin(), part.operands.end());
    }
  }
  void db2Window(const ModelSelect &q, const ModelExpression &e,
                 const ModelExpression &call, const std::string &name) {
    if (db2WindowRequiresOrder(name) && e.window->ordering.empty())
      report(e, "Db2 " + name + " requires ORDER BY inside OVER");
    if (db2WindowForbidsFrame(name) && !e.window->frameUnit.empty())
      report(e, "Db2 " + name + " cannot specify an explicit window frame");

    for (const auto id : call.operands) {
      checkExpressionBudget();
      const auto &input = expr(q, id);
      // A single star is already diagnosed by the Db2 COUNT(*) arity rule.
      if (input.kind == ExprKind::Row || input.kind == ExprKind::NamedArgument ||
          (input.kind == ExprKind::Star && call.operands.size() != 1))
        report(input, "Db2 " + name + " requires scalar positional arguments");
    }

    const bool offset = name == "LAG" || name == "LEAD";
    if (!offset && name != "NTILE" && name != "NTH_VALUE") return;
    const auto index = name == "NTILE" ? 0u : 1u;
    if (call.operands.size() <= index) return; // Optional offset or an arity error.
    const auto &argument = expr(q, call.operands[index]);
    const auto *value = &argument;
    // NTILE and NTH_VALUE permit variables and casts, but not a per-row
    // column. Do not guess whether an unresolved name denotes a variable.
    if (!offset && argument.kind == ExprKind::Cast && argument.operands.size() == 1)
      value = &expr(q, argument.operands.front());
    const bool sign = value->kind == ExprKind::Unary && value->operands.size() == 1 &&
                      (value->value == "+" || value->value == "-");
    const bool negative = sign && value->value == "-";
    if (sign) value = &expr(q, value->operands.front());
    if (value->kind == ExprKind::Name && value->binding && !value->localSymbol) {
      report(argument, "Db2 " + name + " position cannot depend on a row column");
      return;
    }
    if (offset && (value->kind == ExprKind::Null || value->kind == ExprKind::String ||
                   value->kind == ExprKind::Boolean || value->kind == ExprKind::Parameter ||
                   value->kind == ExprKind::Binary || value->kind == ExprKind::Call || value->localSymbol)) {
      report(argument, "Db2 " + name + " requires an integer constant offset");
      return;
    }
    if (!offset && (value->kind == ExprKind::Binary || value->kind == ExprKind::Call ||
                    value->kind == ExprKind::Window || value->query)) {
      report(argument, "Db2 " + name + " requires a constant, variable or cast of one");
      return;
    }
    if (value->kind != ExprKind::Number || value->value.empty()) return;
    const bool integral = value->value.find_first_not_of("0123456789") == std::string::npos;
    const bool zero = integral && value->value.find_first_not_of('0') == std::string::npos;
    if (integral && !negative) {
      std::int64_t number = 0;
      const auto end = value->value.data() + value->value.size();
      if (std::from_chars(value->value.data(), end, number).ec == std::errc::result_out_of_range)
        report(argument, "Db2 " + name + " position is outside the BIGINT range");
    }
    if (offset && (!integral || (negative && !zero) || (zero && isDb2ForI(c.options.extension))))
      report(argument, "invalid Db2 " + name + " offset for this platform");
    if (!offset && (negative || zero))
      report(argument, "Db2 " + name + " requires a positive position or bucket count");
  }
  void frame(const ModelSelect &q, const ModelExpression &e) {
    if (!e.window || e.operands.empty())
      return;
    const auto &spec = *e.window;
    const ModelExpression declarationOnly;
    const auto &base = e.operands[0] ? expr(q, e.operands[0]) : declarationOnly;
    const auto &call =
        base.kind == ExprKind::AggregateFilter && !base.operands.empty()
            ? expr(q, base.operands[0])
            : base;
    const auto kind = callKind(call, c.dialect);
    if (kind == RoutineKind::Scalar || kind == RoutineKind::TableFunction ||
        kind == RoutineKind::Procedure)
      report(call, "OVER requires an aggregate or window function");
    const auto name = call.name.empty() ? "" : asciiUpper(call.name.back());
    if (e.windowNullTreatment && (kind != RoutineKind::Window ||
        !windowSupportsNullTreatment(c.dialect, name) ||
        (c.dialect == Dialect::PostgreSQL && call.routineResolved && call.routineSchema != "pg_catalog")))
      c.report(DiagnosticCode::InvalidQueryShape, e.windowNullTreatment->origin,
               "NULL treatment requires a native navigation window function");
    if (e.windowValuePosition && (kind != RoutineKind::Window || name != "NTH_VALUE"))
      c.report(DiagnosticCode::InvalidQueryShape, e.windowValuePosition->origin,
               "FROM FIRST/LAST is specific to NTH_VALUE");
    if (e.kind == ExprKind::Window && c.dialect == Dialect::Db2) {
      db2WindowKeys(q, e);
      if (kind == RoutineKind::Window && builtinCandidate(call, c.dialect))
        db2Window(q, e, call, name);
    }
    if (e.kind == ExprKind::Window && c.dialect == Dialect::SQLServer && spec.ordering.empty() &&
        (e.windowNullTreatment || !spec.frameUnit.empty()))
      report(e, "SQL Server window frames and explicit NULL treatment require ORDER BY");
    if (e.windowNullTreatment && c.dialect == Dialect::Oracle && (name == "LAG" || name == "LEAD") &&
        call.operands.size() >= 2) {
      const auto &offset = expr(q, call.operands[1]);
      const bool signedNumber = offset.kind == ExprKind::Unary && offset.operands.size() == 1 &&
          (offset.value == "+" || offset.value == "-");
      const auto &magnitude = signedNumber ? expr(q, offset.operands.front()) : offset;
      if (magnitude.kind == ExprKind::Number && !magnitude.value.empty() &&
          magnitude.value.find_first_not_of("0123456789") == std::string::npos) {
        const bool zero = magnitude.value.find_first_not_of('0') == std::string::npos;
        if ((!zero && signedNumber && offset.value == "-") ||
            (zero && e.windowNullTreatment->mode == WindowNullTreatment::Ignore))
          report(offset, "Oracle LAG/LEAD with IGNORE NULLS requires a positive offset; RESPECT NULLS permits zero");
      }
    }
    const bool strictOrder =
        c.dialect == Dialect::SQLServer || c.dialect == Dialect::Oracle;
    if (strictOrder && spec.ordering.empty() &&
        (name == "ROW_NUMBER" || name == "RANK" || name == "DENSE_RANK" ||
         name == "NTILE" || name == "LAG" || name == "LEAD"))
      report(e,
             "this window function requires ORDER BY in the current dialect");
    if (call.distinct) {
      if (c.dialect == Dialect::Oracle) {
        if (!spec.ordering.empty() || !spec.frameUnit.empty())
          report(e, "Oracle DISTINCT analytic aggregates cannot specify ORDER "
                    "BY or a frame");
      } else
        report(e,
               "DISTINCT window aggregates are not supported by this dialect "
               "baseline",
               DiagnosticCode::UnsupportedSyntax);
    }
    const bool offset = spec.start == WindowBound::Preceding ||
                        spec.start == WindowBound::Following ||
                        spec.end == WindowBound::Preceding ||
                        spec.end == WindowBound::Following;
    if (offset && spec.frameUnit == "RANGE" && spec.ordering.size() != 1)
      report(e,
             "RANGE with an offset requires exactly one ORDER BY expression");
    if (offset && spec.frameUnit == "RANGE" && c.dialect == Dialect::SQLServer)
      report(e, "SQL Server RANGE does not accept numeric PRECEDING/FOLLOWING "
                "offsets");
    if (strictOrder && !spec.frameUnit.empty() && windowOnly(call, c.dialect) &&
        name != "FIRST_VALUE" && name != "LAST_VALUE" && name != "NTH_VALUE")
      report(
          e,
          "this window function cannot specify a frame in the current dialect");
    if (spec.frameUnit == "GROUPS" && spec.ordering.empty() &&
        c.dialect == Dialect::PostgreSQL)
      report(e, "GROUPS frame requires ORDER BY in PostgreSQL");
    const auto first = 1 + spec.partitions + spec.ordering.size();
    for (std::size_t i = first; i < e.operands.size(); ++i) {
      std::vector<ExprId> dependencies{e.operands[i]};
      std::set<ExprId> seen;
      while (!dependencies.empty()) {
        const auto id = dependencies.back();
        dependencies.pop_back();
        if (!seen.insert(id).second)
          continue;
        const auto &dependency = expr(q, id);
        if (dependency.kind == ExprKind::Name && !dependency.localSymbol)
          report(e, "window frame offset cannot refer to a row column");
        if(dependency.kind==ExprKind::Window || dependency.kind==ExprKind::AggregateFilter ||
           (dependency.kind==ExprKind::Call && aggregate(dependency,c.dialect)))
          report(e,"window frame offset cannot contain an aggregate or window function");
        if (dependency.query)
          report(e,
                 "subquery in window frame offset requires dialect-specific "
                 "validation",
                 DiagnosticCode::UnsupportedSyntax);
        dependencies.insert(dependencies.end(), dependency.operands.begin(),
                            dependency.operands.end());
        if (seen.size() > c.options.limits.nodes) {
          c.report(DiagnosticCode::ResourceLimit, e.origin,
                   "window offset dependency limit exceeded");
          throw CompilationAborted{};
        }
      }
      auto value = expr(q, e.operands[i]);
      bool negative = false;
      if (value.kind == ExprKind::Unary &&
          (value.value == "-" || value.value == "+") &&
          value.operands.size() == 1) {
        negative = value.value == "-";
        value = expr(q, value.operands[0]);
      }
      if (value.kind == ExprKind::Number) {
        const bool integer =
            value.value.find_first_not_of("0123456789") == std::string::npos;
        const bool integralFrame =
            spec.frameUnit == "ROWS" || spec.frameUnit == "GROUPS";
        std::optional<long double> numeric;
        try {
          const auto v = std::stold(value.value);
          if (std::isfinite(v))
            numeric = v;
        } catch (...) {
        }
        // PostgreSQL coerces ROWS/GROUPS expressions to int8 (including
        // numeric literals); rejecting every decimal would be a false error.
        const bool pgIntegerCoercion =
            c.dialect == Dialect::PostgreSQL && integralFrame;
        if (negative &&
            ((numeric && *numeric >= (pgIntegerCoercion ? .5L : 0.L) &&
              *numeric != 0) ||
             (!numeric && integer &&
              value.value.find_first_not_of('0') != std::string::npos)))
          report(
              e,
              "window frame offset must be nonnegative after dialect coercion");
        if (integralFrame && !pgIntegerCoercion && !integer) {
          const bool sqliteInteger = c.dialect == Dialect::SQLite && numeric &&
                                     std::floor(*numeric) == *numeric;
          if (!sqliteInteger)
            report(e, "ROWS/GROUPS frame offset must be an integer");
        }
      }
    }
  }
  void checkExpressionBudget() {
    if (++visits > c.options.limits.nodes * 32) {
      c.report(DiagnosticCode::ResourceLimit, {}, "semantic expression visit limit exceeded");
      throw CompilationAborted{};
    }
    if ((visits & 127u) == 0) checkStop(c);
  }
  void arity(const ModelStatement &q, const ModelExpression &e) {
    if (e.oracleListAgg || e.mysqlGroupConcat) return;
    if (e.aggregateInputOrder) {
      const auto kind = callKind(e, c.dialect);
      if (kind != RoutineKind::Aggregate && kind != RoutineKind::Unknown)
        report(e, "aggregate ordering requires a native aggregate call");
    }
    if (e.routineResolved && e.routineSchema!="pg_catalog")
      return;
    auto op=builtinOperator(c.model.sourceProfile(),e.name,e.nameQuoted,e.argumentCount());
    if (op && c.model.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL} &&
        postgresCalendarFunction(op->name) && !postgresCalendarCall(q, e)) return;
    if (!op || (op->nativeProfile != SqlExtension::None && e.name.size() == 1 &&
                !postgresCatalogOperatorsFirst(q.context))) return;
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None && op->name == "LNNVL") {
      if (e.operands.size() == 1) {
        const auto input = e.operands.front();
        condition(q, input);
        // Follow the condition spine only. Predicates inside a scalar CASE
        // or the WHERE clause of an EXISTS query have their own scope.
        auto id = input;
        while (id) {
          checkExpressionBudget();
          const auto &term = expr(q, id);
          if (term.kind == ExprKind::Between ||
              (term.kind == ExprKind::Binary && (term.value == "AND" || term.value == "OR")))
            report(term, "LNNVL does not accept AND, OR or BETWEEN conditions");
          if (term.kind != ExprKind::Unary || term.value != "NOT" || term.operands.size() != 1) break;
          id = term.operands.front();
        }
      }
    }
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
        op->name == "NULLIF" && e.operands.size() == 2 && expr(q, e.operands.front()).kind == ExprKind::Null)
      report(expr(q, e.operands.front()), "Oracle NULLIF requires a typed first argument, not a NULL literal");
    if (oracleNullFunctionName(c.model.sourceProfile(q), op->name) ||
        (isMySqlDialect(c.dialect) && (op->name == "IF" || op->name == "IFNULL" ||
         op->name == "COALESCE" || op->name == "NULLIF" || extremumName(op->name))) ||
        (c.dialect == Dialect::Oracle && (op->name == "NVL" || op->name == "NVL2" ||
          ((c.options.extension == SqlExtension::None || c.options.extension == SqlExtension::Dameng) &&
           (op->name == "DECODE" || extremumName(c.model.sourceProfile(), op->name))) ||
          (c.options.extension == SqlExtension::Dameng && (op->name == "IFNULL" || op->name == "ISNULL"))))) {
      if (e.distinct) report(e, op->name + " does not accept DISTINCT");
      for (auto id : e.operands) {
        const auto &arg = expr(q, id);
        if (arg.kind == ExprKind::Row || arg.kind == ExprKind::Star)
          report(arg, op->name + " requires scalar arguments");
      }
    }
    if (c.dialect == Dialect::SQLServer && op->name == "STRING_AGG" && e.argumentCount() == 2) {
      std::vector<ExprId> work{e.operands[1]};
      while (!work.empty()) {
        checkExpressionBudget();
        const auto id = work.back();
        work.pop_back();
        const auto &part = expr(q, id);
        if ((part.kind == ExprKind::Name && !part.localSymbol) || part.query ||
            part.kind == ExprKind::Window || aggregate(part, c.dialect)) {
          report(part, "STRING_AGG separator cannot depend on a row, query or aggregate");
          break;
        }
        work.insert(work.end(), part.operands.begin(), part.operands.end());
      }
    }
    if (c.dialect == Dialect::Db2 && e.argumentCount() == 1 &&
        expr(q, e.operands.front()).kind == ExprKind::Star &&
        (e.distinct || (op->name != "COUNT" && op->name != "COUNT_BIG")))
      report(e, "Db2 only accepts an unqualified * argument in COUNT(*) or COUNT_BIG(*)");
    if ((c.dialect==Dialect::PostgreSQL || c.dialect==Dialect::Db2) && e.distinct && op->kind==RoutineKind::Scalar &&
        (!e.routineResolved || e.routineKind==RoutineKind::Scalar))
      report(e,"DISTINCT requires an aggregate rather than a scalar function");
    if (op->requiresWithinGroup && !e.withinGroup) {
      report(e,op->name+" requires WITHIN GROUP (ORDER BY …)");
      return;
    }
    if (e.routineResolved) return;
    const auto count=e.argumentCount();
    if (c.dialect == Dialect::PostgreSQL && op->name == "RANDOM" && count &&
        (count != 2 || !usesCoreSqlGrammar(c.options.extension))) {
      report(e, "invalid argument count for RANDOM", DiagnosticCode::RoutineArgumentCount);
      return;
    }
    if (isDorisGrammar(op->nativeProfile) && detail::dorisCollectionFunction(op->name)) {
      if (op->name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(c.options))
        report(e, "Doris 4.1.3 起请改用 ELEMENT_AT 或下标访问 STRUCT", DiagnosticCode::UnsupportedVersion);
      if ((op->name == "MAP" || op->name == "NAMED_STRUCT") && count % 2 && count >= op->minArguments)
        report(e, op->name + " 的参数必须成对出现", DiagnosticCode::RoutineArgumentCount);
      if (e.distinct) report(e, op->name + " 不支持 DISTINCT");
      for (const auto id : e.operands) {
        const auto &arg = expr(q, id);
        if (arg.kind == ExprKind::Star || arg.kind == ExprKind::Row)
          report(arg, op->name + " 需要标量或集合参数");
      }
    }
    if (isMySqlDialect(c.dialect) && op->name == "JSON_OBJECT" && count % 2)
      report(e, "JSON_OBJECT requires key/value argument pairs", DiagnosticCode::RoutineArgumentCount);
    const bool multi=(isMySqlDialect(c.dialect)) && op->name=="COUNT" && e.distinct && count>1;
    const bool sqliteCount=c.dialect==Dialect::SQLite && op->name=="COUNT" && count==0;
    if(!multi && !sqliteCount && (count<op->minArguments || count>op->maxArguments))
      report(e,"invalid argument count for "+op->name,DiagnosticCode::RoutineArgumentCount);
  }

  void groupConcatArguments(const ModelSelect &q, const ModelExpression &e) {
    const auto &aggregate = *e.mysqlGroupConcat;
    if (aggregate.jsonArray && aggregate.arguments != 1)
      report(e, "MariaDB JSON_ARRAYAGG requires exactly one value expression",
             DiagnosticCode::RoutineArgumentCount);
    const bool signedOrdinals = c.dialect == Dialect::TiDB || c.dialect == Dialect::OceanBase;
    const auto maxSigned = std::uint64_t(std::numeric_limits<std::int64_t>::max());
    for (std::size_t i = 0; i < aggregate.ordering.size(); ++i) {
      if (aggregate.ordering[i].parenthesizedLiteral) continue;
      const auto &key = expr(q, e.operands.at(aggregate.arguments + i));
      const auto *number = &key;
      const bool negative = c.dialect == Dialect::MariaDB && key.kind == ExprKind::Unary && key.value == "-";
      if (negative || (!signedOrdinals && key.kind == ExprKind::Unary && key.value == "+"))
        number = &expr(q, key.operands.front());
      if (number->kind != ExprKind::Number ||
          number->value.find_first_not_of("0123456789") != std::string::npos)
        continue;
      std::uint64_t position = 0;
      const auto parsed = std::from_chars(number->value.data(), number->value.data() + number->value.size(), position);
      if (parsed.ec != std::errc{} || (signedOrdinals && position > maxSigned) ||
          (negative && position > maxSigned + 1))
        continue; // A decimal constant outside the native ordinal range.
      if (negative || position == 0 || position > aggregate.arguments)
        report(key, aggregate.jsonArray ? "JSON_ARRAYAGG ORDER BY position is outside the argument list"
                                        : "GROUP_CONCAT ORDER BY position is outside the argument list");
    }
  }

  void listAggArguments(const ModelSelect &q, const ModelExpression &e) {
    const auto &list = *e.oracleListAgg;
    const auto check = [&](ExprId id, bool literal, const char *detail) {
      std::vector<ExprId> work{id};
      for (std::size_t examined = 0; !work.empty() && examined < 1024; ++examined) {
        if ((examined & 63u) == 0) checkStop(c);
        const auto &arg = expr(q, work.back());
        work.pop_back();
        if (arg.query || (literal && (arg.kind == ExprKind::Parameter || arg.kind == ExprKind::Variable || arg.localSymbol)) ||
            (arg.kind == ExprKind::Name && (arg.binding ||
             (!arg.localSymbol && arg.name.size() <= 2 && q.context.environment == SemanticEnvironment::Sql)))) {
          report(arg, detail);
          return;
        }
        work.insert(work.end(), arg.operands.begin(), arg.operands.end());
      }
    };
    if (list.arguments == 2) check(e.operands[1], false, "LISTAGG delimiter must be constant within the query");
    if (list.indicator)
      check(e.operands[list.arguments], true, "LISTAGG truncation indicator must be a literal or a constant expression");
  }

  void condition(const ModelSelect &q, ExprId id) {
    if (!id ||
        (c.dialect != Dialect::PostgreSQL && c.dialect != Dialect::Oracle &&
         c.dialect != Dialect::SQLServer))
      return;
    const auto &e = expr(q, id);
    const bool predicateOnly =
        c.dialect == Dialect::SQLServer ||
        (c.dialect == Dialect::Oracle &&
         q.context.environment == SemanticEnvironment::Sql);
    if (predicateOnly) {
      if (e.kind == ExprKind::Boolean) {
        report(e,
               "SQL boolean literals are unavailable in this dialect baseline");
        return;
      }
      bool predicateCall = false;
      if (e.kind == ExprKind::Call && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted[0])) {
        const auto name = asciiUpper(e.name.back());
        predicateCall = c.dialect == Dialect::SQLServer
                            ? (name == "CONTAINS" || name == "FREETEXT")
                            : (name == "REGEXP_LIKE" || (name == "LNNVL" && !e.routineResolved) ||
                               name == "JSON_EXISTS" || name == "XMLEXISTS");
      }
      const bool predicate =
          e.kind == ExprKind::LikeEscape || e.kind == ExprKind::IsNull || e.kind == ExprKind::In ||
          e.kind == ExprKind::Between || e.kind == ExprKind::Exists ||
          e.kind == ExprKind::Quantified ||
          (e.kind == ExprKind::Unary && e.value == "NOT") ||
          (e.kind == ExprKind::Binary && e.type == ValueType::Boolean) ||
          predicateCall;
      if (!predicate)
        report(e, "condition requires a predicate; scalar values and NULL "
                  "cannot be used as conditions in this dialect baseline");
      return;
    }
    if (e.type == ValueType::Unknown || e.type == ValueType::Null ||
        e.type == ValueType::Boolean)
      return;
    // Untyped PG string literals can acquire boolean type from context.
    if (c.dialect == Dialect::PostgreSQL && e.kind == ExprKind::String)
      return;
    report(e,
           "condition requires a boolean/predicate expression in this dialect");
  }
  void sqlServerFullTextColumns(const ModelSelect &q, const ModelExpression &e) {
    const auto &target = expr(q, e.operands.front());
    if (target.kind == ExprKind::Star) return; // Index membership and wildcard expansion belong to the server.
    std::optional<std::pair<QueryId, std::size_t>> source;
    const auto field = [&](const ModelExpression &column) {
      if (!column.binding) return;
      const auto identity = std::pair{column.binding->scope, column.binding->table};
      if (source && *source != identity)
        report(column, "SQL Server full-text column lists must refer to the same table source");
      if (!source) source = identity;
    };
    if (target.kind == ExprKind::Row)
      for (const auto id : target.operands) field(expr(q, id));
    else
      field(target);
  }
  void mySqlFullTextSearch(const ModelSelect &q, const ModelExpression &search) {
    std::optional<std::pair<QueryId, std::size_t>> source;
    for (std::size_t i = 0; i + 1 < search.operands.size(); ++i) {
      checkStop(c);
      const auto &column = expr(q, search.operands[i]);
      if (!possibleMySqlFullTextColumn(column.type, &c.model.types.get(column.sqlType)))
        report(column, "MATCH requires a CHAR, VARCHAR or TEXT column");
      if (!column.binding) continue;
      const auto identity = std::pair{column.binding->scope, column.binding->table};
      if (source && *source != identity)
        report(column, "MATCH columns must refer to the same table source");
      if (!source) source = identity;
    }
    std::vector<ExprId> work{search.operands.back()};
    while (!work.empty()) {
      checkStop(c);
      const auto &part = expr(q, work.back());
      work.pop_back();
      if (part.binding || part.rowBinding || !part.coalescedBindings.empty()) {
        report(part, "AGAINST must use a search term that is independent of the current row");
        return;
      }
      work.insert(work.end(), part.operands.begin(), part.operands.end());
    }
  }
  void sqlServerPredicateOperands(const ModelSelect &q, const ModelExpression &parent) {
    if ((parent.kind == ExprKind::Unary && parent.value == "NOT") ||
        (parent.kind == ExprKind::Binary && (parent.value == "AND" || parent.value == "OR"))) return;
    for (std::size_t i = 0; i < parent.operands.size(); ++i) {
      const auto id = parent.operands[i];
      if (!id) continue;
      const auto &operand = expr(q, id);
      const bool updateTest = operand.sqlServerTriggerTest && operand.sqlServerTriggerTest->column;
      if (!operand.sqlServerFullText && !updateTest) continue;
      if (parent.kind == ExprKind::Case && parent.value == "searched" &&
          i % 2 == 0 && i + 1 < parent.operands.size())
        continue;
      report(operand, updateTest ? "UPDATE(column) requires a SQL Server search condition" :
                                  "SQL Server full-text search is a predicate and requires a condition");
    }
  }
  void sqlBooleanValues(const ModelSelect &q) {
    if (c.dialect != Dialect::SQLServer &&
        !(c.dialect == Dialect::Oracle &&
          q.context.environment == SemanticEnvironment::Sql))
      return;
    const bool tsql = c.dialect == Dialect::SQLServer && c.options.extension == SqlExtension::None;
    const auto scalarCall = [&](const ModelExpression &e) -> std::string {
      if (!tsql || e.kind != ExprKind::Call || e.name.size() != 1 || e.routineResolved ||
          (!e.nameQuoted.empty() && e.nameQuoted.front())) return {};
      const auto name = asciiUpper(e.name.front());
      return (name == "ISNULL" || name == "COALESCE" || name == "NULLIF" || name == "CHOOSE" ||
              sqlServerDateFunction(name) || sqlServerConstructor(name) || sqlServerJsonScalar(name) || extremumName(name))
          ? name : std::string{};
    };
    auto value = [&](ExprId id) {
      if (id && expr(q, id).type == ValueType::Boolean) {
        // These wrappers are checked at the originating argument below.
        if (tsql && (expr(q, id).kind == ExprKind::Case || !scalarCall(expr(q, id)).empty())) return;
        if (expr(q, id).kind == ExprKind::Boolean) {
          report(
              expr(q, id),
              "SQL boolean literals are unavailable in this dialect baseline");
          return;
        }
        report(expr(q, id),
               "this dialect baseline cannot return/store a predicate as a "
               "scalar value; use an explicit CASE expression");
      }
    };
    if (tsql) {
      for (const auto &e : q.expressions) {
        if (const auto name = scalarCall(e); !name.empty() && !e.operands.empty()) {
          bool untyped = true;
          for (std::size_t i = 0; i < e.operands.size(); ++i) {
            const auto id = e.operands[i];
            value(id);
            const auto &arg = expr(q, id);
            if (arg.kind == ExprKind::Row) report(arg, name + " requires scalar arguments");
            if (name == "CHOOSE" && i == 0) continue;
            if (arg.kind != ExprKind::Null) untyped = false;
          }
          if ((name == "COALESCE" || (name == "CHOOSE" && e.operands.size() >= 3)) && untyped)
            report(e, "SQL Server " + name + " requires at least one typed result");
          if (name == "NULLIF" && expr(q, e.operands.front()).kind == ExprKind::Null)
            report(expr(q, e.operands.front()), "SQL Server NULLIF requires a typed first argument");
        }
        if (e.kind != ExprKind::Case || e.operands.empty()) continue;
        bool allNull = true;
        auto result = [&](ExprId id) {
          value(id);
          if (expr(q, id).kind == ExprKind::Row) report(expr(q, id), "SQL Server CASE requires scalar results");
          if (expr(q, id).kind != ExprKind::Null) allNull = false;
        };
        for (std::size_t i = e.value == "simple" ? 2 : 1; i + 1 < e.operands.size(); i += 2)
          result(e.operands[i]);
        result(e.operands.back());
        if (allNull) report(e, "SQL Server CASE or IIF requires at least one result other than a NULL constant");
      }
    }
    if (q.context.environment != SemanticEnvironment::ProceduralCondition)
      for (const auto &p : q.projections)
        value(p.expression);
    for (const auto &p : q.returning)
      value(p.expression);
    if (q.outputInto)
      for (const auto &p:q.outputInto->projections) value(p.expression);
    for (const auto &row : q.rows)
      for (auto id : row)
        value(id);
    for (const auto &a : q.assignments)
      value(a.value);
    for (const auto &arm : q.conflicts)
      for (const auto &a : arm.assignments) value(a.value);
    for (const auto &branch : q.mergeClauses) {
      for (auto id : branch.values)
        value(id);
      for (const auto &a : branch.assignments)
        value(a.value);
    }
    for (auto id : q.groupBy)
      value(id);
    for (const auto &o : q.orderBy)
      value(o.expression);
    if (q.ddl) {
      auto column = [&](const auto &col) {
        value(col.defaultValue);
        value(col.generated);
      };
      for (const auto &col : q.ddl->definitions)
        column(col);
      for (const auto &a : q.ddl->actions) {
        value(a.value);
        if (a.column)
          column(*a.column);
      }
    }
    for (const auto &e : q.expressions)
      if (e.kind == ExprKind::Boolean)
        report(e,
               "SQL boolean literals are unavailable in this dialect baseline");
  }
  void validateDorisBuildListing(const ModelSelect &q) {
    // Only conjunctions of simple comparisons are accepted by the job
    // manager. Use a worklist so a long AND chain does not recurse here.
    std::vector<ExprId> work;
    if (q.where) work.push_back(q.where);
    while (!work.empty()) {
      checkStop(c);
      const auto &term = expr(q, work.back());
      work.pop_back();
      if (term.kind != ExprKind::Binary || term.operands.size() != 2) {
        report(term, "SHOW BUILD INDEX 的 WHERE 只接受字段与字符串的比较");
        continue;
      }
      if (term.value == "AND") {
        work.push_back(term.operands[1]);
        work.push_back(term.operands[0]);
        continue;
      }
      const auto &field = expr(q, term.operands[0]);
      const auto &value = expr(q, term.operands[1]);
      const auto label = field.kind == ExprKind::Name && field.name.size() == 1
          ? asciiUpper(field.name.front()) : std::string{};
      if (!dorisBuildFilterColumn(label)) {
        report(field, "索引构建任务只能按 TableName、PartitionName、State、CreateTime 或 FinishTime 筛选");
        continue;
      }
      const bool time = label == "CREATETIME" || label == "FINISHTIME";
      if (term.value != "=" && !(time && (term.value == ">" || term.value == ">=" ||
          term.value == "<" || term.value == "<=" || term.value == "!=" || term.value == "<>"))) {
        report(term, "此索引构建任务字段不支持该比较运算符");
        continue;
      }
      if (value.kind != ExprKind::String && value.kind != ExprKind::Parameter)
        report(value, "索引构建任务筛选值需要字符串");
    }
    for (const auto &key : q.orderBy) {
      const auto &column = expr(q, key.expression);
      if (column.kind != ExprKind::Name || column.name.size() != 1)
        report(column, "SHOW BUILD INDEX 排序需要结果字段名");
    }
    for (auto id : {q.limit, q.offset}) if (id) {
      const auto &n = expr(q, id);
      if (n.kind != ExprKind::Parameter &&
          (n.kind != ExprKind::Number || n.value.empty() || n.value.find_first_not_of("0123456789") != std::string::npos))
        report(n, "SHOW BUILD INDEX 的 LIMIT 与 OFFSET 需要非负整数");
    }
  }

  void conditions(const ModelSelect &q) {
    if (q.context.environment == SemanticEnvironment::ProceduralCondition)
      for (const auto &p : q.projections)
        condition(q, p.expression);
    condition(q, q.mergeOn);
    for (const auto &clause : q.mergeClauses) {
      condition(q, clause.condition);
      condition(q, clause.deleteWhere);
    }
    condition(q, q.where);
    if (q.dorisIndexPolicy)
      detail::validateDorisPolicy(c, *q.dorisIndexPolicy, q.kind == StatementKind::DorisDropIndexPolicy);
    if (q.inspection && q.inspection->kind == InspectionKind::DorisIndexBuildJobs)
      validateDorisBuildListing(q);
    if (q.rowPolicy) condition(q, q.rowPolicy->check);
    if (q.oracleMultiInsert)
      for (const auto &branch : q.oracleMultiInsert->branches)
        condition(q, branch.condition);
    if (q.hierarchy) {
      if (c.dialect == Dialect::Exasol) {
        for (const auto id : {q.hierarchy->startWith, q.hierarchy->connectBy}) {
          if (!id) continue;
          const auto &value = expr(q, id);
          if (value.type != ValueType::Boolean && value.type != ValueType::Null && value.type != ValueType::Unknown)
            report(value, "Exasol START WITH and CONNECT BY require boolean conditions");
        }
      } else {
        condition(q, q.hierarchy->startWith);
        condition(q, q.hierarchy->connectBy);
      }
    }
    condition(q, q.prewhere);
    condition(q, q.qualify);
    condition(q, q.having);
    for (const auto &arm : q.conflicts) {
      condition(q, arm.where);
      condition(q, arm.targetWhere);
      if (arm.action == ConflictClause::Action::DuplicateKey &&
          c.options.extension == SqlExtension::OpenGauss && c.options.openGaussMode &&
          c.options.openGaussMode != OpenGaussMode::MySql && q.target && q.target->definition) {
        const auto &table = *q.target->definition;
        std::set<std::string_view> keyColumns;
        if (table.primaryKeyKnown) keyColumns.insert(table.primaryKey.begin(), table.primaryKey.end());
        for (const auto &key : table.strictUniqueKeys) keyColumns.insert(key.begin(), key.end());
        for (const auto &assignment : arm.assignments) {
          for (const auto target : assignment.targets) {
            const auto &column = expr(q, target);
            if (!column.name.empty() && keyColumns.count(column.name.back()))
              report(column, "openGauss forbids assigning this key column in ON DUPLICATE KEY UPDATE in the current mode");
          }
        }
      }
      if (arm.action == ConflictClause::Action::Select) {
        if (arm.targets.empty() && arm.constraint.empty())
          c.report(DiagnosticCode::InvalidQueryShape, arm.actionRange,
                   "PostgreSQL ON CONFLICT DO SELECT needs a conflict target or ON CONSTRAINT");
        if (q.returning.empty())
          c.report(DiagnosticCode::InvalidQueryShape, arm.actionRange,
                   "PostgreSQL ON CONFLICT DO SELECT needs a RETURNING clause");
      }
    }
    for (const auto &r : q.relations)
      condition(q, r.condition);
    for (const auto &e : q.expressions) {
      if ((e.kind == ExprKind::Binary &&
           (e.value == "AND" || e.value == "OR")) ||
          (e.kind == ExprKind::Unary && e.value == "NOT") ||
          (e.kind == ExprKind::TruthTest && c.dialect == Dialect::PostgreSQL))
        for (auto child : e.operands)
          condition(q, child);
      if (e.kind == ExprKind::Case && isMySqlDialect(c.dialect)) {
        // A row comparison is a scalar condition. A bare row cannot be
        // used as a CASE argument, including the final ELSE value.
        for (const auto id : e.operands)
          if (id && expr(q, id).kind == ExprKind::Row)
            report(expr(q, id), "MySQL CASE requires scalar arguments");
      }
      if (e.kind == ExprKind::Case && e.value == "searched")
        for (std::size_t i = 0; i + 1 < e.operands.size(); i += 2)
          condition(q, e.operands[i]);
    }
    if (q.ddl) {
      const auto &d = *q.ddl;
      condition(q, d.predicate);
      if (isDorisGrammar(c.options.extension)) {
        validateDorisColumns(d);
        validateDorisIndexes(q, d);
      }
      if (c.options.extension == SqlExtension::StarRocks) validateStarRocksIndexes(q, d);
      if (d.olap) validateOlapLayout(d);
      auto constraint = [&](const auto &k) { condition(q, k.check); };
      auto column = [&](const auto &col) {
        for (const auto &k : col.constraints)
          constraint(k);
      };
      for (const auto &col : d.definitions)
        column(col);
      for (const auto &k : d.constraints)
        constraint(k);
      for (const auto &a : d.actions) {
        if (a.column)
          column(*a.column);
        if (a.constraint)
          constraint(*a.constraint);
      }
    }
  }
  void validateDorisColumns(const ModelDdl &d) {
    const auto checkType = [&](const auto &column) {
      if (!column.dorisRole || column.type.name.size() != 1) return;
      const auto role = column.dorisRole->role;
      const auto type = asciiUpper(column.type.name.front());
      if (const auto *error = dorisColumnRoleError(role, type, column.type.structured || column.type.arrayDimensions))
        c.report(DiagnosticCode::InvalidQueryShape, column.dorisRole->origin, error);
    };
    for (const auto &action : d.actions)
      if (action.column) checkType(*action.column);
    // A CREATE key is an ordered prefix. ALTER on an existing table need
    // not repeat the table model, so don't infer it from an isolated action.
    const bool aggregate = d.olap && d.olap->key == OlapKeyKind::Aggregate;
    const bool explicitKeys = d.olap && d.olap->key != OlapKeyKind::Unspecified;
    bool pastInlineKeys = false;
    for (std::size_t i = 0; i < d.definitions.size(); ++i) {
      checkStop(c);
      const auto &column = d.definitions[i];
      checkType(column);
      if (column.dorisRole && column.dorisRole->role == DorisColumnRole::Key) {
        if (explicitKeys ? i >= d.olap->keyColumns.size() : pastInlineKeys)
          c.report(DiagnosticCode::InvalidQueryShape, column.dorisRole->origin,
                   "Doris KEY columns must be in the leading key prefix");
        continue;
      }
      pastInlineKeys = true;
      if (column.dorisRole) {
        if (!aggregate || i < d.olap->keyColumns.size())
          c.report(DiagnosticCode::InvalidQueryShape, column.dorisRole->origin,
                   "Doris aggregation methods belong only to value columns of an AGGREGATE KEY table");
      } else if (aggregate && i >= d.olap->keyColumns.size() &&
                 (column.type.name.empty() || asciiUpper(column.type.name.back()) != "AGG_STATE")) {
        c.report(DiagnosticCode::InvalidQueryShape, column.origin, "missing aggregation method on Doris value column");
      }
    }
  }
  // Do not use the machine's locale or time zone when checking a wall
  // clock schedule. Canonical date-only values start at midnight.
  static bool starRocksStartTime(std::string_view text) {
    if (text.size() == 8 || text.size() == 14) {
      if (text.find_first_not_of("0123456789") != std::string_view::npos) return false;
      auto normalized = std::string(text.substr(0, 4)) + "-" + std::string(text.substr(4, 2)) +
                        "-" + std::string(text.substr(6, 2));
      if (text.size() == 14)
        normalized += " " + std::string(text.substr(8, 2)) + ":" + std::string(text.substr(10, 2)) +
                      ":" + std::string(text.substr(12, 2));
      return starRocksStartTime(normalized);
    }
    if ((text.size() != 10 && text.size() != 19) || !gregorianDateFields(text.substr(0, 10))) return false;
    if (text.size() == 10) return true;
    const auto pair = [&](std::size_t offset, int limit) {
      const char a = text[offset], b = text[offset + 1];
      return a >= '0' && a <= '9' && b >= '0' && b <= '9' && 10 * (a - '0') + (b - '0') < limit;
    };
    return text[10] == ' ' && text[13] == ':' && text[16] == ':' &&
           pair(11, 24) && pair(14, 60) && pair(17, 60);
  }

  void validateDorisIndexProperties(const DorisIndexOptions &index) {
    using Kind = DorisIndexType;
    if (index.type == Kind::Inverted || index.type == Kind::Implicit) {
      bool selected = false;
      for (std::size_t i = 0; i < index.properties.size(); ++i) {
        const auto key = asciiUpper(index.properties[i].first);
        if (key != "ANALYZER" && key != "NORMALIZER") continue;
        const auto kind = key == "ANALYZER" ? InspectionKind::DorisAnalyzers : InspectionKind::DorisNormalizers;
        const auto range = i < index.propertyRanges.size() ? index.propertyRanges[i] : index.propertiesRange;
        if (!detail::dorisPolicyAvailable(c.options, kind))
          c.report(DiagnosticCode::UnsupportedVersion, range, "此版本不支持该倒排索引组件");
        if (detail::dorisPolicyTrim(index.properties[i].second).empty())
          c.report(DiagnosticCode::InvalidQueryShape, range, "倒排索引组件名称不能为空");
        if (selected)
          c.report(DiagnosticCode::InvalidQueryShape, range, "同一倒排索引不能同时指定 analyzer 和 normalizer");
        selected = true;
      }
      return;
    }
    if (index.type != Kind::NgramBf && index.type != Kind::Ann) return;
    const auto listRange = index.properties.empty() ? index.typeRange : index.propertiesRange;
    bool method = false, metric = false, dimension = false;
    for (std::size_t i = 0; i < index.properties.size(); ++i) {
      checkStop(c);
      const auto &property = index.properties[i].first;
      const auto &value = index.properties[i].second;
      const auto invalid = [&](std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape,
                 i < index.propertyRanges.size() ? index.propertyRanges[i] : listRange, std::move(message));
      };
      const auto key = asciiUpper(property);
      const auto integer = [&](int low, int high) {
        const auto end = value.data() + value.size();
        const auto begin = value.data() + (!value.empty() && value.front() == '+' ? 1 : 0);
        int number = 0;
        const auto result = std::from_chars(begin, end, number);
        return result.ec == std::errc{} && result.ptr == end && number >= low && number <= high;
      };
      if (index.type == Kind::NgramBf) {
        // Missing values use the engine defaults. Never inject defaults into
        // the model, as they can change with the target server version.
        if (key == "GRAM_SIZE") {
          if (!integer(1, 255)) invalid("NGRAM_BF 的 gram_size 需要 1 到 255 之间的整数");
        } else if (key == "BF_SIZE") {
          if (!integer(64, 65535)) invalid("NGRAM_BF 的 bf_size 需要 64 到 65535 之间的整数");
        } else invalid("NGRAM_BF 只接受 gram_size 和 bf_size 属性");
      } else if (key == "INDEX_TYPE") method = !value.empty();
      else if (key == "METRIC_TYPE") metric = !value.empty();
      else if (key == "DIM") {
        dimension = true;
        if (!integer(1, std::numeric_limits<int>::max())) invalid("ANN 的 dim 需要正整数");
      }
    }
    if (index.type == Kind::Ann && (!method || !metric || !dimension))
      c.report(DiagnosticCode::InvalidQueryShape, listRange, "ANN 需要 index_type、metric_type 和 dim 属性");
  }

  void validateDorisIndexes(const ModelSelect &q, const ModelDdl &d) {
    using Kind = DorisIndexType;
    // For existing tables, restrict checks to concrete descriptors. A
    // missing catalog entry or an opaque vendor type is not a scalar.
    const auto existing = [&](const DorisIndexOptions &options, const auto &keys) {
      validateDorisIndexProperties(options);
      if (keys.size() != 1) return;
      const auto &part = expr(q, keys.front().expression);
      if (!part.binding) return;
      const auto &type = c.model.types.get(part.sqlType);
      const auto family = type.family;
      const bool known = family != TypeFamily::Unknown && family != TypeFamily::Null;
      if (options.type == Kind::Ann) {
        if (type.structured || type.arrayDimensions > 1 ||
            (known && (type.arrayDimensions != 1 || family != TypeFamily::Floating ||
                       (type.bits && *type.bits != 32))))
          report(part, "ANN 索引需要 ARRAY<FLOAT> 字段");
        else if (type.nullability == Nullability::Nullable)
          report(part, "ANN 索引需要 NOT NULL 字段");
      } else if (options.type == Kind::NgramBf &&
                 (type.structured || type.arrayDimensions ||
                  (known && family != TypeFamily::String && family != TypeFamily::Character &&
                   family != TypeFamily::VarCharacter))) {
        report(part, "NGRAM_BF 索引需要字符串字段");
      }
    };
    if (d.dorisIndex) existing(*d.dorisIndex, d.keys);
    for (const auto &action : d.actions)
      if (action.index && action.index->doris && !action.indexCreationSkipped)
        existing(*action.index->doris, action.index->keys);
    if (d.tableIndexes.empty()) return;

    std::unordered_map<std::string, std::size_t> definitions;
    for (std::size_t i = 0; i < d.definitions.size(); ++i) {
      checkStop(c);
      definitions.emplace(asciiUpper(d.definitions[i].name), i);
    }
    std::unordered_set<std::string> keys;
    const auto layout = d.olap ? d.olap->key : OlapKeyKind::Unspecified;
    if (layout == OlapKeyKind::Aggregate)
      for (const auto &key : d.olap->keyColumns) keys.insert(asciiUpper(key));
    for (const auto &index : d.tableIndexes) {
      checkStop(c);
      if (!index.doris || index.keys.size() != 1) continue;
      validateDorisIndexProperties(*index.doris);
      const auto &part = expr(q, index.keys.front().expression);
      if (part.kind != ExprKind::Name || part.name.size() != 1) continue;
      const auto name = asciiUpper(part.name.front());
      const auto found = definitions.find(name);
      if (found == definitions.end()) continue; // The binder reports missing columns.
      const auto &column = d.definitions[found->second];
      const auto method = index.doris->type;
      if (method == Kind::Ann) {
        if (layout != OlapKeyKind::Unspecified && layout != OlapKeyKind::Duplicate)
          report(part, "ANN 索引需要 DUPLICATE KEY 表");
        if (column.nullable.value_or(true)) report(part, "ANN 索引需要 NOT NULL 字段");
      } else if (!keys.empty() && !keys.count(name)) {
        report(part, "AGGREGATE KEY 表的索引只能引用键列");
      }
      const auto &type = column.type;
      if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front())) continue;
      const auto base = asciiUpper(type.name.front());
      if (method == Kind::Ann && (type.structured || type.arrayDimensions != 1 || base != "FLOAT"))
        report(part, "ANN 索引需要 ARRAY<FLOAT> 字段");
      else if (method == Kind::NgramBf && (type.structured || type.arrayDimensions ||
               (base != "STRING" && base != "CHAR" && base != "VARCHAR")))
        report(part, "NGRAM_BF 索引需要字符串字段");
      else if ((method == Kind::Implicit || method == Kind::Inverted) &&
               (type.structured || type.arrayDimensions > 1 || base == "JSON" || base == "JSONB" ||
                base == "BITMAP" || base == "HLL" || base == "AGG_STATE"))
        report(part, "该字段类型不支持 INVERTED 索引");
    }
  }

  void validateStarRocksIndexProperties(const StarRocksIndexOptions &index) {
    using Kind = StarRocksIndexType;
    const auto invalid = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, index.typeRange, std::move(message));
    };
    bool vectorMethod = false;
    for (const auto &[property, value] : index.properties) {
      checkStop(c);
      const auto key = asciiUpper(property);
      if (index.type == Kind::Vector && key == "INDEX_TYPE" && !value.empty())
        vectorMethod = true;
      if (index.type == Kind::NgramBf && key == "CASE_SENSITIVE" &&
          asciiUpper(value) != "TRUE" && asciiUpper(value) != "FALSE")
        invalid("NGRAMBF case_sensitive must be true or false");
      if (index.type == Kind::NgramBf && key == "GRAM_NUM") {
        std::int32_t grams = 0;
        const auto end = value.data() + value.size();
        const auto begin = value.data() + (!value.empty() && value.front() == '+' ? 1 : 0);
        const auto parsed = std::from_chars(begin, end, grams);
        if (parsed.ec != std::errc{} || parsed.ptr != end || grams <= 0)
          invalid("NGRAMBF gram_num must be a positive integer");
      }
    }
    if (index.type == Kind::Vector && !vectorMethod)
      invalid("VECTOR requires a nonempty index_type property");
  }

  void validateStarRocksIndexes(const ModelSelect &q, const ModelDdl &d) {
    if (d.starRocksIndex) validateStarRocksIndexProperties(*d.starRocksIndex);
    if (d.olap && d.olap->view)
      for (const auto &index : d.olap->view->indexes)
        validateStarRocksIndexProperties(index);
    for (const auto &action : d.actions)
      if (action.index && action.index->starRocks && !action.indexCreationSkipped)
        validateStarRocksIndexProperties(*action.index->starRocks);
    if (d.tableIndexes.empty()) return;

    // Only a CREATE with explicit columns gives us a closed set of native
    // declarations. Do not guess keys or nullability for a catalog miss.
    std::unordered_map<std::string, std::size_t> definitions;
    for (std::size_t i = 0; i < d.definitions.size(); ++i) {
      checkStop(c);
      definitions.emplace(asciiUpper(d.definitions[i].name), i);
    }
    std::unordered_set<std::string> indexed, keys;
    const bool restricted = d.olap && (d.olap->key == OlapKeyKind::Aggregate ||
                                       d.olap->key == OlapKeyKind::Unique);
    if (restricted)
      for (const auto &key : d.olap->keyColumns) keys.insert(asciiUpper(key));
    for (const auto &index : d.tableIndexes) {
      checkStop(c);
      if (!index.starRocks || index.keys.size() != 1) continue;
      const auto &options = *index.starRocks;
      validateStarRocksIndexProperties(options);
      const auto &part = expr(q, index.keys.front().expression);
      if (part.kind != ExprKind::Name || part.name.size() != 1) continue;
      const auto name = asciiUpper(part.name.front());
      if (!indexed.insert(name).second)
        report(part, "multiple StarRocks indexes on column: " + part.name.front());
      const auto found = definitions.find(name);
      if (found == definitions.end()) continue; // resolved by the expression binder
      const auto &column = d.definitions[found->second];
      using Kind = StarRocksIndexType;
      const auto method = options.type;
      if (restricted && (method == Kind::Gin || method == Kind::Vector)) {
        c.report(DiagnosticCode::InvalidQueryShape, options.typeRange,
                 "GIN and VECTOR require a DUPLICATE KEY or PRIMARY KEY table");
      } else if (restricted && !keys.count(name)) {
        report(part, "this index requires a key column on an AGGREGATE KEY or UNIQUE KEY table");
      }
      const auto &type = column.type;
      if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front())) continue;
      const auto base = asciiUpper(type.name.front());
      const bool scalar = !type.structured && !type.arrayDimensions;
      if (method == Kind::Vector) {
        if (type.arrayDimensions != 1 || type.structured || base != "FLOAT")
          report(part, "VECTOR requires an ARRAY<FLOAT> column");
        else if (column.nullable.value_or(true))
          report(part, "VECTOR requires a NOT NULL column");
      } else if (method == Kind::Gin || method == Kind::NgramBf) {
        if (!scalar || (base != "CHAR" && base != "VARCHAR" && base != "STRING"))
          report(part, "GIN and NGRAMBF require a CHAR, VARCHAR or STRING column");
      } else if (!scalar || base == "FLOAT" || base == "DOUBLE" || base == "JSON" ||
                 base == "BITMAP" || base == "HLL" || base == "DECIMAL256") {
        report(part, "unsupported StarRocks BITMAP index column type");
      }
    }
  }

  void validateOlapLayout(const ModelDdl &d) {
    const auto &layout = *d.olap;
    const auto error = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    if (layout.view && c.options.extension == SqlExtension::StarRocks) {
      const auto &view = *layout.view;
      if (view.schedule) {
        const auto &schedule = *view.schedule;
        if (schedule.startRange.end && !starRocksStartTime(schedule.startTime))
          error(schedule.startRange, "expected a valid StarRocks schedule date or date and time");
        if (!schedule.interval || schedule.interval > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
          error(schedule.intervalRange, "refresh interval must be a positive signed integer");
      }
      if (view.request && view.request->lowerRange.end) {
        const auto &request = *view.request;
        // A partition key may be a string or number. Only compare bounds
        // whose chronological interpretation is unambiguous.
        if (request.lower == request.upper ||
            (request.lower.size() == request.upper.size() &&
             starRocksStartTime(request.lower) && starRocksStartTime(request.upper) &&
             request.lower > request.upper))
          error(request.upperRange, "materialized view partition END must be greater than START");
      }
    }
    if (layout.distribution == OlapDistribution::Random &&
        layout.key != OlapKeyKind::Unspecified && layout.key != OlapKeyKind::Duplicate)
      error(layout.distributionOrigin, "random distribution requires a DUPLICATE KEY table");
    const bool doris = isDorisGrammar(c.options.extension);
    if (doris && !layout.sortColumns.empty() && layout.key != OlapKeyKind::Unique)
      error(layout.sortOrigin, "Doris table ORDER BY requires UNIQUE KEY");
    if (d.definitions.empty()) return;
    std::unordered_set<std::string> declared, collections;
    for (const auto &column : d.definitions) {
      const auto name = asciiUpper(column.name);
      declared.insert(name);
      if (doris && (column.type.structured || column.type.arrayDimensions)) collections.insert(name);
    }
    const auto checkColumns = [&](const std::vector<std::string> &columns, SourceRange origin) {
      std::unordered_set<std::string> seen;
      for (const auto &name : columns) {
        const auto key = asciiUpper(name);
        if (!declared.count(key))
          error(origin, "unknown column in OLAP layout: " + name);
        else if (!seen.insert(key).second)
          error(origin, "duplicate column in OLAP layout: " + name);
        else if (collections.count(key))
          error(origin, "Doris 集合字段不能作为键、排序列或分桶列：" + name);
      }
    };
    checkColumns(layout.keyColumns, layout.keyOrigin);
    checkColumns(layout.distributionColumns, layout.distributionOrigin);
    if (doris && (layout.key == OlapKeyKind::Aggregate || layout.key == OlapKeyKind::Unique)) {
      std::unordered_set<std::string> keyColumns;
      for (const auto &key : layout.keyColumns) keyColumns.insert(asciiUpper(key));
      for (const auto &field : layout.distributionColumns) {
        checkStop(c);
        const auto name = asciiUpper(field);
        if (declared.count(name) && !keyColumns.count(name))
          error(layout.distributionOrigin, "Doris HASH distribution must use key columns: " + field);
      }
    }
    checkColumns(layout.sortColumns, layout.sortOrigin);
    if (doris && layout.keyColumns.size() <= d.definitions.size() &&
        !std::equal(layout.keyColumns.begin(), layout.keyColumns.end(), d.definitions.begin(),
                    [](const auto &key, const auto &column) {
                      return asciiUpper(key) == asciiUpper(column.name);
                    }))
      error(layout.keyOrigin, "Doris key columns must lead the table definition in the same order");
  }
  void oracleReturning(const ModelSelect &q) {
    const bool mergeUpdatesOnly = q.kind == StatementKind::Merge && !q.mergeClauses.empty() &&
        std::all_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &clause) {
          return clause.action == MergeAction::Update;
        });
    const bool allowAggregate = q.kind == StatementKind::Update || q.kind == StatementKind::Delete || mergeUpdatesOnly;
    bool hasAggregate = false;
    const ModelExpression *ungroupedColumn = nullptr;
    for (const auto &projection : q.returning) {
      walk(q, projection.expression, false, allowAggregate);
      if (!allowAggregate) continue;
      std::vector<ExprId> pending{projection.expression};
      std::unordered_set<ExprId> visited;
      while (!pending.empty()) {
        checkExpressionBudget();
        const auto id = pending.back();
        pending.pop_back();
        if (!visited.insert(id).second) continue;
        const auto &value = expr(q, id);
        if (aggregate(value, c.dialect)) {
          hasAggregate = true;
          if (value.distinct)
            report(value, "Oracle RETURNING aggregate functions cannot use DISTINCT");
          continue;
        }
        if (value.kind == ExprKind::Name && value.binding && value.binding->scope == q.id)
          ungroupedColumn = &value;
        pending.insert(pending.end(), value.operands.begin(), value.operands.end());
      }
    }
    if (hasAggregate && ungroupedColumn)
      report(*ungroupedColumn, "Oracle RETURNING cannot mix aggregate functions with ungrouped columns");
  }
  using ExpressionVisits = std::set<std::tuple<ExprId, bool, bool, bool>>;
  void walk(const ModelSelect &q, ExprId root, bool allowWindow, bool allowAggregate,
            std::string_view schemaClause = {}, bool rowLimit = false, ExpressionVisits *sharedVisits = nullptr) {
    struct Work {
      ExprId id;
      bool window, aggregate, covered;
    };
    std::vector<Work> work;
    if (root)
      work.push_back({root, false, false, false});
    ExpressionVisits localVisits;
    auto &seen = sharedVisits ? *sharedVisits : localVisits;
    while (!work.empty()) {
      auto w = work.back();
      work.pop_back();
      if (!seen.insert({w.id, w.window, w.aggregate, w.covered}).second)
        continue;
      checkExpressionBudget();
      const auto &e = expr(q, w.id);
      if (rowLimit && e.kind==ExprKind::Name && !e.localSymbol &&
          ((e.binding && e.binding->scope == q.id) || (e.rowBinding && e.rowBinding->scope == q.id) ||
           std::any_of(e.coalescedBindings.begin(), e.coalescedBindings.end(),
                       [&](const auto &ref) { return ref.scope == q.id; }) ||
           (!e.binding && !e.rowBinding && e.coalescedBindings.empty() && !q.scope.parent)))
        report(e,"PostgreSQL pagination cannot reference a column of the current query");
      if (e.query && !schemaClause.empty())
        report(e, "subqueries are not allowed in " + std::string(schemaClause));
      if (e.oracleMacroExpansion &&
          (schemaClause == "generated column expressions" || schemaClause == "index expressions"))
        report(e, "Oracle SQL macros are not allowed in " + std::string(schemaClause));
      if (schemaClause == "functional index keys") {
        if (e.kind == ExprKind::Variable || e.kind == ExprKind::Parameter || e.localSymbol)
          report(e, "functional index keys cannot depend on parameters or variables");
        if (e.kind == ExprKind::Row || e.kind == ExprKind::Default)
          report(e, "functional index keys require a scalar expression");
        if (e.kind == ExprKind::Call) {
          const auto volatility = callVolatility(e, c.dialect);
          if (e.routineResolved || e.name.size() > 1 || volatility == FunctionVolatility::Stable ||
              volatility == FunctionVolatility::Volatile ||
              (c.dialect == Dialect::MySQL && c.options.extension == SqlExtension::None &&
               mysql_generated::nonDeterministicBuiltin(e)))
            report(e, "functional index keys require deterministic native expressions");
        }
      }
      if (c.dialect==Dialect::PostgreSQL && e.kind==ExprKind::Call &&
          (schemaClause=="index expressions" || schemaClause=="index predicates")) {
        const auto volatility=callVolatility(e,c.dialect);
        if (volatility==FunctionVolatility::Stable || volatility==FunctionVolatility::Volatile)
          report(e,"PostgreSQL index expressions and predicates require IMMUTABLE functions");
      }
      if (e.outputColumn && *e.outputColumn < q.projections.size())
        work.push_back({q.projections[*e.outputColumn].expression, w.window,
                        w.aggregate, false});
      const bool win = e.kind == ExprKind::Window,
                 filtered = e.kind == ExprKind::AggregateFilter,
                 agg = (aggregate(e, c.dialect) || filtered) && !w.covered;
      if (filtered) {
        if (e.operands.size() != 2 ||
            expr(q, e.operands[0]).kind != ExprKind::Call) {
          report(e, "FILTER requires an aggregate call");
          continue;
        }
        const auto &call = expr(q, e.operands[0]);
        if (windowOnly(call, c.dialect) ||
            callKind(call,c.dialect)==RoutineKind::Scalar)
          report(e, "FILTER is only allowed with aggregate functions");
        condition(q, e.operands[1]);
        // SQLite accepts grouped aggregates in a window's FILTER.
        // PostgreSQL accepts them in window arguments but forbids them here.
        walk(q, e.operands[1], false,
             c.dialect == Dialect::SQLite && allowAggregate && w.covered && w.window && !w.aggregate,
             schemaClause);
      }
      if (win) {
        if (!allowWindow || w.window || w.aggregate)
          report(e,
                 w.window && c.dialect == Dialect::Db2
                     ? "Db2 OLAP functions cannot be nested in one query block; compute the inner window in a CTE or derived table"
                 : w.window ? "window functions cannot be nested"
                 : w.aggregate
                     ? "window functions cannot be arguments of an aggregate"
                     : "window functions are not allowed in this SQL clause");
        frame(q, e);
        if (!e.operands.empty() && c.dialect == Dialect::PostgreSQL) {
          const auto &body = expr(q, e.operands.front());
          const auto &call = body.kind == ExprKind::AggregateFilter && !body.operands.empty()
                              ? expr(q, body.operands.front()) : body;
          if (call.aggregateInputOrder)
            report(call, "PostgreSQL does not allow aggregate ORDER BY in a window function");
        }
        if (e.window && !e.operands.empty() && expr(q, e.operands.front()).oracleListAgg &&
            (!e.window->ordering.empty() || !e.window->frameUnit.empty()))
          report(e, "Oracle LISTAGG OVER supports only a PARTITION BY clause");
        if (c.dialect != Dialect::OceanBase && !e.operands.empty() &&
            expr(q, e.operands.front()).mysqlGroupConcat)
          report(e, expr(q, e.operands.front()).mysqlGroupConcat->jsonArray
                    ? "MariaDB JSON_ARRAYAGG cannot be used as a window function"
                    : "GROUP_CONCAT cannot be used as a window function in this dialect");
      }
      if (agg) {
        if (!allowAggregate)
          report(e, "aggregate functions are not allowed in this SQL clause");
        if (w.aggregate)
          report(
              e,
              "aggregate functions cannot be nested at the same query level");
      }
      if (windowOnly(e, c.dialect) && !w.covered)
        report(e,
               "window function " + asciiUpper(e.name.back()) + " requires OVER");
      if(builtinCandidate(e,c.dialect) && asciiUpper(e.name.back())=="GROUPING") {
        if(!allowAggregate || w.aggregate)report(e,"GROUPING is only allowed in grouped output, HAVING or ORDER BY");
        if(q.groupBy.empty() && q.groupingSets.empty() && !q.groupByAll)report(e,"GROUPING requires a grouped query");
      }
      if (e.oracleListAgg) listAggArguments(q, e);
      else if (e.mysqlGroupConcat) groupConcatArguments(q, e);
      else if (e.kind == ExprKind::Call)
        arity(q, e);
      for (std::size_t i = 0; i < e.operands.size(); ++i) {
        if (filtered && i == 1)
          continue;
        work.push_back({e.operands[i], w.window || win, w.aggregate || agg,
                        (win || filtered) && i == 0});
      }
    }
  }

public:
  explicit Semantics(Compilation &context) : c(context) {}
  void validateMySqlSpecialIndexes() {
    for (const auto &q : c.model.queries) {
      checkStop(c);
      if (!q.ddl) continue;
      const auto &ddl = *q.ddl;
      if (ddl.mysqlSpecialIndex) validateMySqlSpecialIndex(q, *ddl.mysqlSpecialIndex, ddl.keys);
      for (const auto &index : ddl.tableIndexes)
        if (index.mysqlSpecialIndex) validateMySqlSpecialIndex(q, *index.mysqlSpecialIndex, index.keys);
      for (const auto &action : ddl.actions)
        if (action.index && !action.indexCreationSkipped && action.index->mysqlSpecialIndex)
          validateMySqlSpecialIndex(q, *action.index->mysqlSpecialIndex, action.index->keys);
    }
  }
  void validateMySqlFullTextSearches() {
    for (const auto &q : c.model.queries) {
      checkStop(c);
      for (std::size_t i = 1; i < q.expressions.size(); ++i) {
        if ((i & 255u) == 0) checkStop(c);
        if (q.expressions[i].mySqlFullText)
          mySqlFullTextSearch(q, q.expressions[i]);
      }
    }
  }
  void mysqlTemporalOperands(const ModelSelect &q) {
    if (!isMySqlDialect(c.dialect) || c.options.extension == SqlExtension::ClickHouse) return;
    std::vector<bool> accepted(q.expressions.size());
    const auto rangeOffset=[&](ExprId id) {
      accepted.at(id)=true;
      if (c.dialect==Dialect::MariaDB && expr(q,id).kind==ExprKind::Interval)
        report(expr(q,id),"MariaDB RANGE frames require numeric offsets and do not accept INTERVAL");
    };
    for(std::size_t id=1;id<q.expressions.size();++id) {
      if((id&255u)==0)checkStop(c);
      const auto &parent=q.expressions[id];
      if(parent.kind==ExprKind::Binary && parent.operands.size()==2 && (parent.value=="+" || parent.value=="-")) {
        if(expr(q,parent.operands[0]).kind!=ExprKind::Interval)accepted.at(parent.operands[1])=true;
        if(parent.value=="+" && expr(q,parent.operands[1]).kind!=ExprKind::Interval)accepted.at(parent.operands[0])=true;
      }
      if(parent.kind==ExprKind::Window && parent.window && parent.window->frameUnit=="RANGE") {
        const auto first=1+parent.window->partitions+parent.window->ordering.size();
        for(std::size_t i=first;i<parent.operands.size();++i)rangeOffset(parent.operands[i]);
      }
      if(parent.kind==ExprKind::Call && parent.name.size()==1 && builtinCandidate(parent,c.dialect) && parent.operands.size()==2) {
        const auto name=asciiUpper(parent.name[0]);
        if(name=="DATE_ADD" || name=="DATE_SUB" || name=="ADDDATE" || name=="SUBDATE") {
          accepted.at(parent.operands[1])=true;
          if((name=="DATE_ADD" || name=="DATE_SUB") && expr(q,parent.operands[1]).kind!=ExprKind::Interval)
            report(parent,"DATE_ADD / DATE_SUB require INTERVAL expression unit as their second argument");
        }
      }
    }
    for(const auto &window:q.namedWindows)if(window.specification.frameUnit=="RANGE") {
      const auto first=window.specification.partitions+window.specification.ordering.size();
      for(std::size_t i=first;i<window.keys.size();++i)rangeOffset(window.keys[i]);
    }
    for(std::size_t id=1;id<q.expressions.size();++id)if(q.expressions[id].kind==ExprKind::Interval && !accepted[id])
      report(q.expressions[id],"MySQL interval must be used by date arithmetic, a supported date-add/subtract operand or RANGE frame");
  }
  void schemaExpressions(const ModelSelect &q) {
    if (!q.ddl)
      return;
    const auto &ddl = *q.ddl;
    auto scalar = [&](ExprId id, std::string_view clause = {}) {
      walk(q, id, false, false, clause);
    };
    auto constraint = [&](const auto &key) { scalar(key.check, "CHECK constraints"); };
    bool damengIdentitySeen = false;
    auto column = [&](const auto &col) {
      if (c.options.extension == SqlExtension::Dameng && col.identity != IdentityKind::None) {
        const bool autoIncrement = col.identity == IdentityKind::AutoIncrement;
        if (damengIdentitySeen)
          c.report(DiagnosticCode::InvalidQueryShape, col.origin,
                   "Dameng permits one automatic key column per table");
        damengIdentitySeen = true;
        if (ddl.temporary || ddl.globalTemporary)
          c.report(DiagnosticCode::InvalidQueryShape, col.origin,
                   "Dameng temporary tables cannot contain identity columns");
        const auto type = col.type.name.size() == 1 &&
                          (col.type.nameQuoted.empty() || !col.type.nameQuoted.front())
            ? asciiUpper(col.type.name.front()) : std::string{};
        const auto &arguments = col.type.arguments;
        const bool integerType = (type == "INT" || type == "INTEGER" || type == "BIGINT") && arguments.empty();
        const bool fixedType = (type == "DEC" || type == "DECIMAL" || type == "NUMERIC" || type == "NUMBER") &&
            (arguments.size() <= 1 || (arguments.size() == 2 &&
             arguments.back().value.find_first_not_of('0') == std::string::npos));
        const bool smallInteger = (type == "SMALLINT" || type == "TINYINT") && arguments.empty();
        if ((!integerType && !(autoIncrement ? smallInteger : fixedType)) || col.type.arrayDimensions)
          c.report(DiagnosticCode::InvalidQueryShape, col.origin,
                   autoIncrement ? "Dameng AUTO_INCREMENT requires an integer column" :
                       "Dameng IDENTITY requires INT, BIGINT or a fixed-point number with zero scale");
        if (col.defaultValue || col.nullable == true)
          c.report(DiagnosticCode::InvalidQueryShape, col.origin,
                   "Dameng identity columns cannot declare DEFAULT or NULL");
        if (autoIncrement && q.kind == StatementKind::Create) {
          const auto containsKey = [&](const auto &key) {
            return (key.kind == ConstraintKind::PrimaryKey || key.kind == ConstraintKind::Unique) &&
                std::find(key.columns.begin(), key.columns.end(), col.name) != key.columns.end();
          };
          if (!std::any_of(col.constraints.begin(), col.constraints.end(), containsKey) &&
              !std::any_of(ddl.constraints.begin(), ddl.constraints.end(), containsKey))
            c.report(DiagnosticCode::InvalidQueryShape, col.origin,
                     "Dameng AUTO_INCREMENT must be part of a primary key or unique constraint");
        }
        unsigned precision = 0;
        if (fixedType && !arguments.empty()) {
          const auto &option = arguments.front().value;
          const auto end = option.data() + option.size();
          const auto parsed = std::from_chars(option.data(), end, precision);
          if (parsed.ec != std::errc{} || parsed.ptr != end) precision = 0;
        }
        const auto validateOption = [&](ExprId id, bool increment) {
          if (!id) return;
          const auto &original = expr(q, id);
          const bool signedNumber = original.kind == ExprKind::Unary && original.operands.size() == 1 &&
              (original.value == "+" || original.value == "-");
          const auto &number = signedNumber ? expr(q, original.operands.front()) : original;
          if (number.kind != ExprKind::Number || number.value.empty() ||
              number.value.find_first_not_of("0123456789") != std::string::npos)
            c.report(DiagnosticCode::InvalidQueryShape, original.origin,
                     "Dameng identity options require signed integer literals");
          else {
            const bool negative = signedNumber && original.value == "-";
            const auto first = number.value.find_first_not_of('0');
            const auto magnitude = first == std::string::npos ? std::string_view{} :
                std::string_view(number.value).substr(first);
            if (increment && magnitude.empty())
              c.report(DiagnosticCode::InvalidQueryShape, original.origin,
                       "Dameng identity increment cannot be zero");
            // DM8 parses the unsigned token before applying its sign.
            const std::string_view maximum = type != "BIGINT" && integerType
                ? (negative ? "2147483648" : "2147483647") : "9223372036854775807";
            if ((precision && magnitude.size() > precision) || magnitude.size() > maximum.size() ||
                (magnitude.size() == maximum.size() && magnitude > maximum))
              c.report(DiagnosticCode::InvalidQueryShape, original.origin,
                       "Dameng identity option exceeds the supported range for this column");
          }
        };
        validateOption(col.identityStart, false);
        validateOption(col.identityIncrement, true);
      }
      if (c.dialect==Dialect::TiDB && col.generated && col.identity==IdentityKind::AutoIncrement)
        c.report(DiagnosticCode::InvalidQueryShape,col.origin,"TiDB generated columns cannot also be AUTO_INCREMENT");
      if (c.dialect==Dialect::TiDB && col.type.name.size()==1 &&
          (asciiUpper(col.type.name.front())=="YEAR" || asciiUpper(col.type.name.front())=="SQL_TSI_YEAR") &&
          col.type.arguments.size()==1) {
        const auto &digits=col.type.arguments.front().value;
        const auto nonzero=digits.find_first_not_of('0');
        if (nonzero==std::string::npos || digits.substr(nonzero)!="4")
          c.report(DiagnosticCode::InvalidQueryShape,col.origin,"TiDB supports only YEAR or YEAR(4) columns");
      }
      scalar(col.defaultValue, "column defaults");
      scalar(col.generated, "generated column expressions");
      scalar(col.identityStart);
      scalar(col.identityIncrement);
      for (const auto &key : col.constraints)
        constraint(key);
    };
    for (const auto &col : ddl.definitions)
      column(col);
    for (const auto &key : ddl.constraints)
      constraint(key);
    for (const auto &action : ddl.actions) {
      if (action.indexVisibility && !action.indexVisibility->visible && action.name &&
          asciiUpper(*action.name) == "PRIMARY")
        c.report(DiagnosticCode::InvalidQueryShape, action.indexVisibility->origin,
                 "the primary index cannot be excluded from optimization");
      scalar(action.value, action.kind == AlterKind::SetDefault ? "column defaults" :
                           action.kind == AlterKind::SetGenerationExpression ? "generated column expressions" : "");
      if (action.column)
        column(*action.column);
      if (action.constraint)
        constraint(*action.constraint);
    }
    const bool mysqlIndexes = c.dialect == Dialect::MySQL && c.options.extension == SqlExtension::None;
    const bool incompatibleEngine = mysqlIndexes && !ddl.engine.empty() && asciiUpper(ddl.engine) != "INNODB";
    const auto checkIndexShape = [&](const auto &keys) {
      if (!mysqlIndexes) return;
      if (const auto error = mysql_array_index::shapeError(keys))
        c.report(error->code, error->range, error->message);
      if (incompatibleEngine)
        for (const auto &key : keys)
          if (key.mysqlArray)
            c.report(DiagnosticCode::InvalidQueryShape, key.mysqlArray->keyword, "MySQL 多值索引需要 InnoDB 引擎");
    };
    checkIndexShape(ddl.keys);
    const auto indexKey = [&](const auto &key) {
      if (key.mysqlExpressionKey) {
        const auto &part = expr(q, key.expression);
        if (part.kind == ExprKind::Name)
          report(part, "use an ordinary index column for a bare column reference");
      }
      if (key.mysqlFunctionalInputs) {
        for (const auto id : key.mysqlFunctionalInputs->columns) {
          checkStop(c);
          const auto &input = expr(q, id);
          const auto *column = mysql_generated::boundField(q, input);
          if (column && column->mysqlAutoIncrement)
            report(input, "函数索引表达式不能引用 AUTO_INCREMENT 列");
        }
        // Only the final key result must be indexable. A path or JSON
        // extraction inside a typed CAST / scalar function is legitimate.
        const auto &part = expr(q, key.expression);
        const auto &type = c.model.types.get(part.sqlType);
        const auto native = type.opaqueName.empty() ? std::string{} : asciiUpper(type.opaqueName.back());
        const bool path = part.kind == ExprKind::Binary && (part.value == "->" || part.value == "->>");
        const auto function = part.kind == ExprKind::Call && part.name.size() == 1 &&
            !part.routineResolved && (part.nameQuoted.empty() || !part.nameQuoted.front())
            ? asciiUpper(part.name.front()) : std::string{};
        // The native result can be known even without a catalog. Do not
        // generalize by prefix: JSON_LENGTH and JSON_DEPTH return integers.
        const auto *json = mySqlJsonFunction(c.model.sourceProfile(q), function);
        const bool document = (json && json->result == MySqlJsonResult::Document) ||
            function == "JSON_MERGE_PATCH" || function == "JSON_MERGE_PRESERVE";
        if (path || document || function == "JSON_UNQUOTE" ||
            native == "JSON" || native == "LONGTEXT" || native == "LONGBLOB")
          report(part, "函数索引结果不能直接使用 JSON 或大对象，请转换为明确长度的可索引类型");
      }
      scalar(key.expression, key.mysqlExpressionKey ? "functional index keys" : "index expressions");
      scalar(key.prefixLength);
    };
    for (const auto &key : ddl.keys) indexKey(key);
    if (ddl.oracleDomainIndex) validateOracleDomainIndex(q, ddl);
    if (ddl.damengIndexKind == DamengIndexKind::Spatial) {
      if (ddl.keys.size() != 1) {
        c.report(DiagnosticCode::InvalidQueryShape, q.origin, "Dameng SPATIAL indexes require one column");
      } else {
        const auto &shape = expr(q, ddl.keys.front().expression);
        if (shape.kind != ExprKind::Name || shape.name.size() != 1)
          report(shape, "Dameng SPATIAL indexes require a geometry column");
      }
    }
    for (const auto &point : ddl.yugabyteSplitPoints)
      for (const auto &bound : point.bounds) scalar(bound.expression, "tablet split bounds");
    std::set<std::string> indexNames;
    const auto tableIndex = [&](const auto &index) {
      checkIndexShape(index.keys);
      if (index.ydb) return; // The YDB frontend validates native, case-sensitive keys and names.
      if (index.name) {
        const auto indexName=asciiUpper(*index.name);
        if ((!index.starRocks && !index.doris && indexName=="PRIMARY") || !indexNames.insert(indexName).second)
          c.report(DiagnosticCode::DuplicateAlias,index.origin,"invalid or repeated index name: "+*index.name);
      }
      std::set<std::string> columns;
      for (const auto &key:index.keys) {
        const auto &part=expr(q,key.expression);
        if (!key.mysqlExpressionKey && !part.name.empty() && !columns.insert(asciiUpper(part.name.front())).second)
          c.report(DiagnosticCode::DuplicateAlias,part.origin,"duplicate table index column: "+part.name.front());
        indexKey(key);
      }
    };
    for (const auto &index : ddl.tableIndexes) tableIndex(index);
    for (const auto &action : ddl.actions)
      if (action.index && !action.indexCreationSkipped) tableIndex(*action.index);
    scalar(ddl.predicate, "index predicates");
    for (const auto &option : ddl.sequenceOptions)
      scalar(option.second);
    if (c.options.extension == SqlExtension::OceanBaseOracle && ddl.object == ObjectKind::Sequence)
      validateOceanBaseSequence(q, ddl);
  }
  void validateOceanBaseSequence(const ModelSelect &q, const ModelDdl &ddl) {
    struct Integer {
      std::string_view magnitude;
      bool negative;
      SourceRange origin;

      bool operator<(const Integer &other) const {
        if (negative != other.negative) return negative;
        if (magnitude.size() != other.magnitude.size())
          return negative ? magnitude.size() > other.magnitude.size() : magnitude.size() < other.magnitude.size();
        return negative ? magnitude > other.magnitude : magnitude < other.magnitude;
      }
    };
    using Option = SequenceOptionKind;
    std::optional<Integer> minimum, maximum, start;
    for (const auto &[kind, id] : ddl.sequenceOptions) {
      if (!id) continue;
      const auto &argument = expr(q, id);
      const bool signedNumber = argument.kind == ExprKind::Unary;
      const auto &number = signedNumber ? expr(q, argument.operands.front()) : argument;
      auto magnitude = std::string_view(number.value);
      const auto first = magnitude.find_first_not_of('0');
      magnitude = first == std::string_view::npos ? std::string_view{} : magnitude.substr(first);
      const Integer value{magnitude, !magnitude.empty() && signedNumber && argument.value == "-", argument.origin};
      if (kind == Option::Minimum) minimum = value;
      if (kind == Option::Maximum) maximum = value;
      if (kind == Option::Start) start = value;
      if (kind == Option::Increment && magnitude.empty())
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "sequence increment cannot be zero");
      if (kind == Option::Cache && (magnitude.empty() || value.negative))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "sequence cache size must be positive");
    }
    if (minimum && maximum && !(*minimum < *maximum))
      c.report(DiagnosticCode::InvalidQueryShape, maximum->origin, "sequence MAXVALUE must be greater than MINVALUE");
    else if (start && ((minimum && *start < *minimum) || (maximum && *maximum < *start)))
      c.report(DiagnosticCode::InvalidQueryShape, start->origin, "sequence start must be within its explicit bounds");
  }
  void validateOracleDomainIndex(const ModelSelect &q, const ModelDdl &ddl) {
    const auto &index = *ddl.oracleDomainIndex;
    const auto issue = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, index.origin, std::move(message));
    };
    if (ddl.unique) issue("Oracle domain indexes cannot be UNIQUE");
    if (ddl.keys.size() != 1) {
      issue("Oracle domain indexes require one base column");
    } else {
      const auto &column = expr(q, ddl.keys.front().expression);
      if (column.kind != ExprKind::Name)
        report(column, "Oracle domain indexes require a column or object attribute");
    }
    std::set<std::string> partitions;
    for (const auto &partition : index.partitions)
      if (!partitions.insert(partition.name).second)
        c.report(DiagnosticCode::DuplicateAlias, partition.origin, "duplicate domain index partition: " + partition.name);
  }
  template<class Key>
  void validateMySqlSpecialIndex(const ModelSelect &q, const BasicMySqlSpecialIndex<std::string> &index,
                                 const std::vector<Key> &keys) {
    const bool spatial = index.kind == MySqlIndexKind::Spatial;
    if (keys.empty() || (spatial && keys.size() != 1))
      c.report(DiagnosticCode::InvalidQueryShape, index.origin,
               spatial ? "SPATIAL indexes require exactly one geometry column" : "FULLTEXT indexes require text columns");
    for (const auto &key : keys) {
      const auto &column = expr(q, key.expression);
      if (column.kind != ExprKind::Name || column.name.size() != 1) {
        report(column, "FULLTEXT and SPATIAL indexes require ordinary column names");
        continue;
      }
      if (spatial && key.prefixLength)
        report(expr(q, key.prefixLength), "SPATIAL index columns cannot use a prefix length");
      const auto &type = c.model.types.get(column.sqlType);
      const bool known = type.family != TypeFamily::Unknown || !type.opaqueName.empty();
      if (!known) continue;
      const auto native = type.opaqueName.empty() ? std::string{} : asciiUpper(type.opaqueName.back());
      static const std::set<std::string> geometry = {
          "GEOMETRY", "POINT", "LINESTRING", "POLYGON", "MULTIPOINT", "MULTILINESTRING",
          "MULTIPOLYGON", "GEOMETRYCOLLECTION", "GEOMCOLLECTION"};
      if (!spatial && !possibleMySqlFullTextColumn(column.type, &type))
        report(column, "FULLTEXT indexes require a CHAR, VARCHAR or TEXT column");
      if (spatial && !geometry.count(native))
        report(column, "SPATIAL indexes require a geometry column");
      else if (spatial && type.nullability == Nullability::Nullable)
        report(column, "columns in a SPATIAL index must be NOT NULL");
    }
  }
  void mysqlAutoIncrement(const ModelSelect &q) {
    if ((c.dialect!=Dialect::MySQL && c.dialect!=Dialect::MariaDB) ||
        q.kind!=StatementKind::Create || !q.ddl || q.ddl->object!=ObjectKind::Table)
      return;
    const auto &ddl=*q.ddl;
    const auto autoColumn=std::find_if(ddl.definitions.begin(),ddl.definitions.end(),[](const auto &column) {
      return column.identity==IdentityKind::AutoIncrement;
    });
    if (autoColumn==ddl.definitions.end()) return;
    for (auto other=std::next(autoColumn);other!=ddl.definitions.end();++other)
      if (other->identity==IdentityKind::AutoIncrement)
        c.report(DiagnosticCode::InvalidQueryShape,other->origin,"only one AUTO_INCREMENT column is allowed");
    if (autoColumn->defaultValue)
      report(expr(q,autoColumn->defaultValue),"AUTO_INCREMENT columns cannot have a DEFAULT value");
    if (q.source) return;

    const auto name=asciiUpper(autoColumn->name);
    const auto matchingConstraint=[&](const auto &constraint) {
      if (constraint.kind==ConstraintKind::Check) return false;
      return std::any_of(constraint.columns.begin(),constraint.columns.end(),[&](const auto &field) {
        return asciiUpper(field)==name;
      });
    };
    // Some engines can create a supporting index for a foreign key. Engine
    // restrictions on the order within a composite key are server-specific.
    if (std::any_of(autoColumn->constraints.begin(),autoColumn->constraints.end(),matchingConstraint) ||
        std::any_of(ddl.constraints.begin(),ddl.constraints.end(),matchingConstraint)) return;
    for (const auto &index:ddl.tableIndexes)
      for (const auto &key:index.keys) {
        const auto &field=expr(q,key.expression);
        if (field.kind==ExprKind::Name && field.name.size()==1 && asciiUpper(field.name.front())==name)
          return;
      }
    c.report(DiagnosticCode::InvalidQueryShape,autoColumn->origin,"AUTO_INCREMENT requires an index on this column");
  }
  void viewDefinition(const ModelSelect &view) {
    if (!view.ddl || !view.source) return;
    const bool sqlServer = c.dialect == Dialect::SQLServer;
    const bool oracleMacroProhibited = c.dialect == Dialect::Oracle &&
        (view.ddl->object == ObjectKind::MaterializedView ||
         (view.ddl->object == ObjectKind::View && view.ddl->oracleView && view.ddl->oracleView->editioning));
    const bool starRocksView = view.ddl->object == ObjectKind::MaterializedView &&
                               c.options.extension == SqlExtension::StarRocks && view.ddl->olap &&
                               view.ddl->olap->view;
    const bool validateColumnNames = (view.ddl->object == ObjectKind::View || starRocksView) &&
        (sqlServer || c.dialect == Dialect::MySQL || c.dialect == Dialect::MariaDB || c.dialect == Dialect::OceanBase);
    if (!oracleMacroProhibited && !validateColumnNames) return;
    const auto &attributes = view.ddl->sqlServerViewAttributes;
    const bool schemaBound = std::find(attributes.begin(), attributes.end(),
        SqlServerViewAttribute::SchemaBinding) != attributes.end();
    const auto &source = c.model.queries.at(view.source - 1);
    const auto &declared = view.ddl->columns;
    std::set<std::string> names;
    const auto duplicate = [&](const std::string &name, SourceRange origin) {
      if (!name.empty() && !names.insert(asciiUpper(name)).second)
        c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate view column: " + name);
    };
    if (validateColumnNames && !declared.empty()) {
      for (const auto &name : declared) duplicate(name, view.origin);
      if (!source.setOperation && !source.projections.empty() &&
          std::none_of(source.projections.begin(), source.projections.end(), [&](const auto &projection) {
            return expr(source, projection.expression).kind == ExprKind::Star;
          }) && declared.size() != source.projections.size())
        c.report(DiagnosticCode::InvalidQueryShape, view.origin,
                 "view column list does not match the SELECT output count");
    } else if (starRocksView && view.derivedTableDefinition) {
      for (const auto &column : view.derivedTableDefinition->columns) {
        checkStop(c);
        duplicate(column.name, source.origin);
      }
    } else if (validateColumnNames) {
      for (const auto &projection : source.projections) {
        const auto &value = expr(source, projection.expression);
        if (!projection.alias.empty()) duplicate(projection.alias, value.origin);
        else if (value.kind == ExprKind::Name && !value.name.empty()) duplicate(value.name.back(), value.origin);
        else if (sqlServer && value.kind != ExprKind::Star)
          report(value, "SQL Server view expression requires an output column name");
      }
    }
    if (starRocksView) {
      const auto &layout = *view.ddl->olap;
      // A wildcard or an unnamed expression may introduce additional output names.
      const bool complete = !declared.empty() ||
          (view.derivedTableDefinition && view.derivedTableDefinition->complete &&
           view.derivedTableDefinition->arityKnown) ||
          (!source.setOperation && !source.projections.empty() &&
          std::all_of(source.projections.begin(), source.projections.end(), [&](const auto &projection) {
            return !projection.alias.empty() || expr(source, projection.expression).kind == ExprKind::Name;
          }));
      const auto checkOutput = [&](const std::string &column, SourceRange origin) {
        if (complete && !names.count(asciiUpper(column)))
          c.report(DiagnosticCode::InvalidQueryShape, origin, "unknown materialized view output column: " + column);
      };
      std::unordered_set<std::string> indexNames, indexedColumns;
      for (const auto &index : layout.view->indexes) {
        checkStop(c);
        if (!indexNames.insert(asciiUpper(index.name)).second)
          c.report(DiagnosticCode::InvalidQueryShape, index.nameRange,
                   "duplicate materialized view index: " + index.name);
        if (!indexedColumns.insert(asciiUpper(index.column)).second)
          c.report(DiagnosticCode::InvalidQueryShape, index.columnRange,
                   "multiple materialized view indexes on column: " + index.column);
        else checkOutput(index.column, index.columnRange);
      }
      if (layout.view->partitionColumn) {
        std::unordered_set<std::string> partitions;
        const auto &columns = layout.view->additionalPartitionColumns;
        const auto &ranges = layout.view->partitionColumnRanges;
        for (std::size_t i = 0; i <= columns.size(); ++i) {
          checkStop(c);
          const auto &column = i ? columns[i - 1] : *layout.view->partitionColumn;
          const auto origin = i < ranges.size() ? ranges[i] : layout.view->partitionOrigin;
          if (!partitions.insert(asciiUpper(column)).second)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "duplicate materialized view partition column: " + column);
          else checkOutput(column, origin);
        }
      }
      const auto checkKeys = [&](const std::vector<std::string> &columns, SourceRange origin) {
        std::unordered_set<std::string> seenKeys;
        for (const auto &column : columns) {
          if (!seenKeys.insert(asciiUpper(column)).second)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "duplicate materialized view key: " + column);
          else checkOutput(column, origin);
        }
      };
      checkKeys(layout.distributionColumns, layout.distributionOrigin);
      checkKeys(layout.sortColumns, layout.sortOrigin);
    }
    if (schemaBound) {
      for (const auto &projection : source.projections) {
        const auto &value = expr(source, projection.expression);
        if (value.kind == ExprKind::Star)
          report(value, "schema-bound view output must list its columns explicitly");
      }
    }

    std::vector<QueryId> pending{view.source};
    std::set<QueryId> seen;
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      if (!id || !seen.insert(id).second) continue;
      const auto &query = c.model.queries.at(id - 1);
      for (const auto &value : query.expressions) {
        if ((++visits & 63u) == 0) checkStop(c);
        if (oracleMacroProhibited && value.oracleMacroExpansion)
          report(value, "Oracle SQL macros are not allowed in materialized views or editioning views");
        if (validateColumnNames && (value.kind == ExprKind::Variable || value.kind == ExprKind::Parameter || value.localSymbol))
          report(value, "view definitions cannot reference variables or parameters");
        if (value.query) pending.push_back(value.query);
      }
      for (const auto &relation : query.tables) {
        if (schemaBound && !relation.query && !relation.pseudo && !relation.sqlServerFunction &&
            !relation.sqlServerTableVariable && !relation.name.empty() && relation.name.size() != 2) {
          const auto origin = relation.sourceNameOrigin.end ? relation.sourceNameOrigin : query.origin;
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "schema-bound view relation requires a two-part schema and object name");
        }
        const bool sqlServerTemporary = sqlServer && !relation.name.empty() &&
            relation.name.back().find('#') == 0;
        if (validateColumnNames && (sqlServerTemporary || (relation.definition && relation.definition->sessionTemporary)) &&
            !relation.name.empty()) {
          const auto origin=relation.sourceNameOrigin.end?relation.sourceNameOrigin:query.origin;
          c.report(DiagnosticCode::InvalidQueryShape,origin,
                   "view definitions cannot reference temporary tables: "+relation.name.back());
        }
        if (relation.query) pending.push_back(relation.query);
      }
      for (const auto &cte : query.ctes) pending.push_back(cte.query);
      if (query.setOperation) {
        pending.push_back(query.setOperation->left);
        pending.push_back(query.setOperation->right);
      }
    }
  }
  void clickHouseSamples(const ModelSelect &q) {
    const auto zero = [](const std::string &number) {
      const auto mantissa = std::string_view(number).substr(0, number.find_first_of("eE"));
      return !mantissa.empty() && mantissa.find_first_of("123456789") == std::string_view::npos;
    };
    const auto decimal = [](std::string_view number)
        -> std::optional<std::pair<std::string, int>> {
      int exponent = 0;
      const auto exponentAt = number.find_first_of("eE");
      if (exponentAt != std::string_view::npos) {
        auto suffix = number.substr(exponentAt + 1);
        if (!suffix.empty() && suffix.front() == '+') suffix.remove_prefix(1);
        const auto end = suffix.data() + suffix.size();
        const auto parsed = std::from_chars(suffix.data(), end, exponent);
        if (parsed.ec != std::errc{} || parsed.ptr != end || exponent < -10000 || exponent > 10000)
          return {};
        number = number.substr(0, exponentAt);
      }
      std::string digits(number);
      const auto point = digits.find('.');
      if (point != std::string::npos) {
        exponent -= static_cast<int>(digits.size() - point - 1);
        digits.erase(point, 1);
      }
      const auto first = digits.find_first_not_of('0');
      if (first == std::string::npos) return std::pair{std::string("0"), 0};
      const auto last = digits.find_last_not_of('0');
      exponent += static_cast<int>(digits.size() - last - 1);
      return std::pair{digits.substr(first, last - first + 1), exponent};
    };
    for (const auto &table : q.tables) {
      if (!table.clickHouseSampling) continue;
      const auto &sample = *table.clickHouseSampling;
      if (table.query)
        c.report(DiagnosticCode::InvalidQueryShape, sample.size.origin,
                 "ClickHouse SAMPLE cannot apply to a CTE reference");
      const auto validate = [&](const ClickHouseSampleRatio &ratio) {
        if (zero(ratio.denominator))
          c.report(DiagnosticCode::InvalidQueryShape, ratio.origin, "SAMPLE ratio denominator cannot be zero");
      };
      validate(sample.size);
      if (sample.offset) {
        validate(*sample.offset);
        if (zero(sample.offset->numerator)) continue;
        const auto size = decimal(sample.size.numerator);
        const auto whole = decimal(sample.size.denominator.empty() ? "1" : sample.size.denominator);
        if (zero(sample.size.numerator) || (size && size == whole))
          c.report(DiagnosticCode::InvalidQueryShape, sample.offset->origin,
                   "nonzero SAMPLE OFFSET requires a partial sample");
      }
    }
  }
  void validateHierarchy(const ModelSelect &q) {
    const auto *tree = q.hierarchy ? &*q.hierarchy : nullptr;
    const bool hierarchical = tree && tree->connectBy;
    const bool siblings = tree && tree->orderSiblingsRange.end;
    const bool exasol = c.dialect == Dialect::Exasol;
    const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
    const bool legacyEdb = edb && featureStatus(c.dialect, c.options, SqlFeature::EdbGeneralizedHierarchy) ==
        FeatureStatus::RequiresNewerVersion;
    if (tree && tree->startWith && !hierarchical)
      c.report(DiagnosticCode::InvalidQueryShape, tree->startWithRange, "START WITH requires CONNECT BY in the same query block");
    if (siblings && (!hierarchical || (!edb && (!q.groupBy.empty() || !q.groupingSets.empty()))))
      c.report(DiagnosticCode::InvalidQueryShape, tree->orderSiblingsRange,
               edb ? "ORDER SIBLINGS BY requires CONNECT BY in the same query block" :
                     "ORDER SIBLINGS BY requires CONNECT BY and does not accept GROUP BY");
    if (hierarchical) {
      walk(q, tree->startWith, false, false, "START WITH");
      walk(q, tree->connectBy, false, false, "CONNECT BY");
      if (edb && q.tables.empty())
        c.report(DiagnosticCode::InvalidQueryShape, tree->connectByRange, "EDB CONNECT BY requires a FROM row source");
      if (legacyEdb) {
        const auto &link = expr(q, tree->connectBy);
        const auto isPrior = [&](ExprId id) {
          const auto &operand = expr(q, id);
          return operand.kind == ExprKind::Unary && operand.value == "PRIOR";
        };
        if (link.kind != ExprKind::Binary || link.value != "=" || link.operands.size() != 2 ||
            isPrior(link.operands[0]) == isPrior(link.operands[1]))
          c.report(DiagnosticCode::UnsupportedVersion, tree->connectByRange,
                   "before EPAS 14.1, CONNECT BY requires one equality with PRIOR on exactly one side");
      }
    }
    const auto within = [](SourceRange outer, SourceRange inner) {
      return outer.end && inner.begin >= outer.begin && inner.end <= outer.end;
    };
    const auto markOperands = [&](std::vector<ExprId> roots) {
      std::vector<bool> marked(q.expressions.size());
      while (!roots.empty()) {
        const auto id = roots.back();
        roots.pop_back();
        if (!id) continue;
        const auto &node = expr(q, id);
        if (marked[id]) continue;
        marked[id] = true;
        if ((++visits & 127u) == 0) checkStop(c);
        roots.insert(roots.end(), node.operands.begin(), node.operands.end());
      }
      return marked;
    };
    std::vector<bool> pathAllowed, joinConditions, targetList;
    for (ExprId id = 1; id < q.expressions.size(); ++id) {
      const auto &e = q.expressions[id];
      if ((++visits & 127u) == 0) checkStop(c);
      const bool pseudo = e.kind == ExprKind::HierarchyValue;
      const bool unary = e.kind == ExprKind::Unary && (e.value == "PRIOR" || e.value == "CONNECT_BY_ROOT");
      const bool path = e.kind == ExprKind::Call && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "SYS_CONNECT_BY_PATH";
      if (!pseudo && !unary && !path) continue;
      const std::string_view spelling = path ? "SYS_CONNECT_BY_PATH" : std::string_view(e.value);
      if (!hierarchical) {
        report(e, std::string(spelling) + " requires CONNECT BY in the same query block");
        continue;
      }
      if (e.value == "CONNECT_BY_ISCYCLE" && !tree->noCycle) {
        report(e, "CONNECT_BY_ISCYCLE requires CONNECT BY NOCYCLE");
        continue;
      }
      const bool start = within(tree->startWithRange, e.origin);
      const bool connect = within(tree->connectByRange, e.origin);
      if ((unary && start) || (e.value == "CONNECT_BY_ROOT" && connect) ||
          (pseudo && e.value != "LEVEL" && (start || connect))) {
        report(e, std::string(spelling) + (start ? " is not allowed in START WITH" : " is not allowed in CONNECT BY"));
        continue;
      }
      if (edb && unary && e.value == "PRIOR" && !connect) {
        if (targetList.empty()) {
          std::vector<ExprId> roots;
          for (const auto &item : q.projections) roots.push_back(item.expression);
          targetList = markOperands(std::move(roots));
        }
        if (!targetList[id]) report(e, "EDB PRIOR requires CONNECT BY or the hierarchical SELECT list");
        else if (legacyEdb)
          c.report(DiagnosticCode::UnsupportedVersion, e.origin, "PRIOR in the SELECT list requires EPAS 14.1 or later");
      }
      if ((unary || pseudo) && joinConditions.empty()) {
        std::vector<ExprId> roots;
        for (const auto &relation : q.relations)
          if (relation.condition) roots.push_back(relation.condition);
        joinConditions = markOperands(std::move(roots));
      }
      if ((unary || pseudo) && joinConditions[id])
        report(e, std::string(spelling) + " is not allowed in an ANSI JOIN condition");
      if (path && pathAllowed.empty()) {
        std::vector<ExprId> roots;
        for (const auto &projection : q.projections) roots.push_back(projection.expression);
        if (!siblings) for (const auto &order : q.orderBy) roots.push_back(order.expression);
        if (exasol) roots.push_back(q.where);
        pathAllowed = markOperands(std::move(roots));
      }
      if (path && !pathAllowed[id])
        report(e, exasol ? "Exasol SYS_CONNECT_BY_PATH requires SELECT, WHERE or ORDER BY" :
                          "SYS_CONNECT_BY_PATH requires the SELECT list or ordinary ORDER BY");
    }
  }
  void sqlServerCursorColumns(const ModelSelect &command) {
    if (!command.sqlServerCursor || !command.source ||
        command.sqlServerCursor->updateColumns.empty()) return;
    const auto &source = c.model.at(command.source - 1);
    if (source.tables.empty() || !source.catalogChecked ||
        std::any_of(source.tables.begin(), source.tables.end(), [](const auto &table) {
          return table.query || !table.definition || !table.definition->complete;
        })) return;
    const auto &cursor = *command.sqlServerCursor;
    for (std::size_t i = 0; i < cursor.updateColumns.size(); ++i) {
      const auto &name = cursor.updateColumns[i];
      const auto matches = [&](const auto &table) {
        checkStop(c);
        if (name.size() > 1) {
          if (!table.alias.empty()) {
            if (name.size() != 2 || asciiUpper(table.alias) != asciiUpper(name.front())) return false;
          } else {
            const auto parts = name.size() - 1;
            if (parts > table.name.size() ||
                !std::equal(name.begin(), std::prev(name.end()), table.name.end() - parts,
                            [](const auto &a, const auto &b) { return asciiUpper(a) == asciiUpper(b); }))
              return false;
          }
        }
        return std::any_of(table.definition->columns.begin(), table.definition->columns.end(),
                           [&](const auto &column) { return asciiUpper(column.name) == asciiUpper(name.back()); });
      };
      if (std::none_of(source.tables.begin(), source.tables.end(), matches))
        c.report(DiagnosticCode::UnknownColumn, cursor.updateOrigins[i],
                 "FOR UPDATE OF column not found in the cursor sources: " + name.back());
    }
  }

  void h2RowFunctions(const ModelStatement &q) {
    for (const auto &table : q.tables) {
      if (!table.h2RowFunction) continue;
      const auto &function = *table.h2RowFunction;
      for (const auto id : function.arguments) {
        walk(q, id, false, false);
        const auto &argument = expr(q, id);
        if (!h2TypedTable(function.kind) && function.kind != H2RowFunctionKind::Unnest && argument.kind == ExprKind::Null)
          report(argument, "H2 range bounds and step cannot be NULL");
      }
      if (h2TypedTable(function.kind) || function.kind == H2RowFunctionKind::Unnest || function.arguments.size() != 3) continue;
      const auto &step = expr(q, function.arguments.back());
      const auto &operand = step.kind == ExprKind::Unary && step.operands.size() == 1 &&
          (step.value == "+" || step.value == "-") ? expr(q, step.operands.front()) : step;
      if (operand.kind == ExprKind::Number) {
        const auto exp = operand.value.find_first_of("eE");
        const std::string_view mantissa(operand.value.data(), exp == std::string::npos ? operand.value.size() : exp);
        const auto point = mantissa.find('.');
        const bool roundsToZero = exp == std::string::npos && point != std::string::npos &&
            point + 1 < mantissa.size() && mantissa.substr(0, point).find_first_not_of('0') == std::string::npos &&
            mantissa[point + 1] < '5';
        if (roundsToZero || mantissa.find_first_not_of("0.") == std::string::npos)
          report(step, "H2 range step must not be zero");
      }
    }
  }

  void snowflakeFlatten(const ModelStatement &q) {
    for (const auto &table : q.tables) {
      if (!table.snowflakeFlatten) continue;
      const auto &flatten = table.snowflakeFlatten->syntax;
      if (!flatten.path) continue;
      std::vector<ExprId> pending{flatten.path};
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        const auto &part = expr(q, id);
        if (part.binding || part.kind == ExprKind::Name || part.kind == ExprKind::Parameter || part.query) {
          report(part, "Snowflake FLATTEN PATH cannot depend on a row, parameter or query");
          break;
        }
        for (const auto operand : part.operands)
          if (operand) pending.push_back(operand);
      }
    }
  }

  void run() {
    for (const auto &q : c.model.queries) {
      sqlServerCursorColumns(q);
      mysqlTemporalOperands(q);
      checkStop(c);
      conditions(q);
      if (c.dialect == Dialect::Oracle || c.dialect == Dialect::Exasol ||
          c.options.extension == SqlExtension::EdbAdvancedServer)
        validateHierarchy(q);
      if (c.dialect == Dialect::H2) h2RowFunctions(q);
      if (c.dialect == Dialect::Snowflake) snowflakeFlatten(q);
      clickHouseSamples(q);
      validateClickHouseFill(c, q);
      sqlBooleanValues(q);
      ExpressionVisits projectionVisits;
      // LOCAL alias references can revisit earlier SELECT expressions. Every
      // projection starts with the same clause rules and can share its visits.
      auto *sharedProjectionVisits = c.dialect == Dialect::Exasol ? &projectionVisits : nullptr;
      for (const auto &p : q.projections) {
        walk(q, p.expression, q.kind == StatementKind::Select, true, {}, false, sharedProjectionVisits);
        if (!p.replacements.empty()) {
          const bool duckDb = c.options.extension == SqlExtension::DuckDb;
          if (!duckDb && (q.having || !q.groupBy.empty() || !q.groupingSets.empty() || q.groupByAll))
            report(expr(q, p.expression), "Doris wildcard REPLACE is unavailable in a grouped query");
          for (const auto &replacement : p.replacements)
            walk(q, replacement.expression, duckDb, true, "wildcard replacements");
        }
      }
      for (const auto &o : q.orderBy) {
        if (c.dialect == Dialect::Db2 && expr(q, o.expression).kind == ExprKind::Db2OrderOf)
          db2InheritedSort(q, expr(q, o.expression), false);
        walk(q, o.expression, q.kind == StatementKind::Select, true);
        if (const auto &fill = o.clickHouseFill)
          for (const auto id : {fill->from, fill->to, fill->step, fill->staleness})
            walk(q, id, false, false);
      }
      if (q.clickHouseInterpolation)
        for (const auto &item : q.clickHouseInterpolation->items)
          walk(q, item.expression, false, false);
      if (q.oracleErrorLogging && q.oracleErrorLogging->tag) {
        const auto tag = q.oracleErrorLogging->tag;
        walk(q, tag, false, false);
        if (expr(q, tag).kind == ExprKind::Row)
          report(expr(q, tag), "LOG ERRORS requires a scalar statement tag");
      }
      walk(q, q.mergeOn, false, false, c.dialect == Dialect::Db2 ? "Db2 MERGE ON" : "");
      for (const auto &clause : q.mergeClauses) {
        walk(q, clause.condition, false, false);
        walk(q, clause.deleteWhere, false, false);
        if (clause.db2Signal) walk(q, clause.db2Signal->message, false, false);
        for (auto id : clause.values)
          walk(q, id, false, false);
        for (const auto &a : clause.assignments)
          walk(q, a.value, false, false);
      }
      walk(q, q.where, false, false);
      if (q.rowPolicy) walk(q, q.rowPolicy->check, false, false);
      walk(q, q.prewhere, false, false);
      if (q.exasolSkyline) {
        for (const auto &term : q.exasolSkyline->terms) {
          if (!term.expression) continue;
          const auto &value = expr(q, term.expression);
          const bool boolean = value.type == ValueType::Boolean;
          const bool numeric = value.type == ValueType::Integer || value.type == ValueType::Decimal;
          if (value.kind == ExprKind::Row)
            report(value, "Exasol PREFERRING requires a scalar expression");
          else if (value.type != ValueType::Unknown && value.type != ValueType::Null &&
                   !boolean && (term.kind == ExasolPreferenceKind::Predicate || !numeric))
            report(value, term.kind == ExasolPreferenceKind::Predicate
                ? "Exasol preference predicates require a Boolean expression"
                : "Exasol HIGH and LOW require a numeric or Boolean expression");
          walk(q, term.expression, true, true);
        }
        for (const auto key : q.exasolSkyline->partitionBy) {
          if (expr(q, key).kind == ExprKind::Row)
            report(expr(q, key), "Exasol preference partitions require scalar expressions");
          walk(q, key, true, true);
        }
      }
      walk(q, q.qualify, true, true);
      if (q.sqliteMaintenance && q.sqliteMaintenance->filename) {
        const auto id = q.sqliteMaintenance->filename;
        const auto &filename = expr(q, id);
        const auto nonTextCast = [&] {
          if (filename.kind != ExprKind::Cast || !filename.castType) return false;
          if (!filename.operands.empty() && expr(q, filename.operands.front()).kind == ExprKind::Null) return true;
          std::string name;
          for (const auto &part : filename.castType->name) name += " " + asciiUpper(part);
          // CAST enforces SQLite affinity even when coercion is lossy. INT
          // takes precedence over the text patterns in a compound type name.
          return name.find("INT") != std::string::npos || (name.find("CHAR") == std::string::npos &&
              name.find("CLOB") == std::string::npos && name.find("TEXT") == std::string::npos);
        };
        if (filename.kind == ExprKind::Number || filename.kind == ExprKind::Null || filename.kind == ExprKind::Boolean ||
            (filename.kind == ExprKind::Unary && (filename.value == "-" || filename.value == "~" || filename.value == "NOT")) ||
            nonTextCast())
          report(filename, "SQLite VACUUM INTO requires a text filename expression");
        walk(q, id, false, false);
      }
      walk(q, q.systemTime, false, false);
      if (q.limitBy) {
        for (auto id : q.limitBy->keys) walk(q, id, false, false);
        for (const auto &item : q.limitBy->order) walk(q, item.expression, false, false);
      }
      if (q.ddl && q.ddl->couchbaseNamespace)
        walk(q, q.ddl->couchbaseNamespace->options, false, false);
      if (q.ddl && q.ddl->mppLayout) walk(q, q.ddl->mppLayout->segmentation, false, false);
      if (q.ddl && q.ddl->risingWaveWatermark)
        walk(q, q.ddl->risingWaveWatermark->expression, false, false, "RisingWave watermark");
      if (q.ddl && q.ddl->flinkLayout && q.ddl->flinkLayout->watermark)
        walk(q, q.ddl->flinkLayout->watermark->expression, false, false, "Flink watermark");
      if (q.trigger && q.trigger->when) {
        walk(q, q.trigger->when, false, false);
        if (q.trigger->postgres || q.trigger->derby) {
          const auto &predicate = expr(q, q.trigger->when);
          if (predicate.type != ValueType::Unknown && predicate.type != ValueType::Null &&
              predicate.type != ValueType::Boolean)
            report(predicate, q.trigger->derby ? "Derby trigger WHEN requires a boolean expression"
                                               : "PostgreSQL trigger WHEN requires a boolean expression");
          if (q.trigger->postgres)
            for (const auto &value : q.expressions)
              if (value.query)
                report(value, "subqueries are not allowed in PostgreSQL trigger WHEN");
        }
      }
      walk(q, q.having, false, true);
      for (const auto &binding : q.couchbaseBindings) {
        if (binding.kind == CouchbaseBindingKind::Let)
          walk(q, binding.value, false, false);
        else if (binding.kind == CouchbaseBindingKind::Letting)
          walk(q, binding.value, false, true);
      }
      for (auto id : q.groupBy)
        walk(q, id, false, false);
      for (const auto &r : q.relations)
        walk(q, r.condition, false, false);
      if (q.target && q.target->couchbaseSource)
        walk(q, q.target->couchbaseSource->keys, false, false);
      for (const auto &term : q.couchbaseUpdates) {
        walk(q, term.target, false, false);
        walk(q, term.value, false, false);
        walk(q, term.when, false, false);
        for (const auto &iterator : term.iterators)
          walk(q, iterator.input, false, false);
      }
      if (q.couchbaseInsert) {
        const auto &insert = *q.couchbaseInsert;
        for (const auto value : {insert.key, insert.value, insert.options})
          walk(q, value, false, false);
      }
      for (const auto &row : q.rows)
        for (auto id : row)
          walk(q, id, false, false);
      for (const auto &a : q.assignments)
        walk(q, a.value, false, false);
      for (auto id : q.arguments)
        walk(q, id, false, false);
      for (const auto &arm : q.conflicts) {
        const bool pgTarget = c.dialect == Dialect::PostgreSQL;
        for (const auto &target : arm.targets)
          walk(q, target.expression, false, false, pgTarget ? "index expressions" : "");
        walk(q, arm.targetWhere, false, false, pgTarget ? "index predicates" : "");
        walk(q, arm.where, false, false);
        for (const auto &a : arm.assignments) walk(q, a.value, false, false);
      }
      walk(q, q.limit, false, false,{},c.dialect==Dialect::PostgreSQL);
      walk(q, q.offset, false, false,{},c.dialect==Dialect::PostgreSQL);
      if (c.dialect==Dialect::PostgreSQL) {
        for (const auto id:{q.limit,q.offset}) if (id) {
          const auto &bound=expr(q,id);
          if (id == q.limit && q.limitWithTies && bound.kind == ExprKind::Null &&
              hasFeatureGrammar({c.dialect, c.options.extension}, SqlFeature::PostgresFetchWithTies))
            report(bound, "PostgreSQL FETCH WITH TIES does not accept a NULL row count");
          const auto *literal=&bound;
          bool negative=false;
          while (literal->kind==ExprKind::Unary && literal->operands.size()==1 &&
                 (literal->value=="-" || literal->value=="+")) {
            if (literal->value=="-") negative=!negative;
            literal=&expr(q,literal->operands.front());
          }
          if (negative && literal->kind==ExprKind::Number &&
              literal->value.find_first_not_of("0123456789")==std::string::npos &&
              literal->value.find_first_not_of('0')!=std::string::npos)
            report(bound,"PostgreSQL pagination integer bound must be nonnegative");
        }
      }
      if (c.dialect==Dialect::SQLServer) {
        for (const auto id:{q.limit,q.offset}) if (id) {
          const auto &bound=expr(q,id);
          if (c.options.extension == SqlExtension::Babelfish && id == q.limit &&
              q.limitSyntax == LimitSyntax::Top && q.limitUnit == RowLimitUnit::Percent) {
            if (bound.kind == ExprKind::Null)
              report(bound, "Babelfish TOP PERCENT requires a non-NULL value");
            // Direct literals are range-checked by the server before evaluation.
            if (bound.kind == ExprKind::Number && std::strtod(bound.value.c_str(), nullptr) > 100)
              report(bound, "Babelfish TOP PERCENT literal cannot exceed 100");
            continue;
          }
          const auto *literal=&bound;
          bool negative=false;
          while (literal->kind==ExprKind::Unary && literal->operands.size()==1 &&
                 (literal->value=="-" || literal->value=="+")) {
            if (literal->value=="-") negative=!negative;
            literal=&expr(q,literal->operands.front());
          }
          // Check known literals only; arithmetic/parameter evaluation belongs to the server.
          const bool native = c.options.extension == SqlExtension::None;
          if (native && id == q.limit && q.limitUnit == RowLimitUnit::Percent) {
            if (literal->kind == ExprKind::Number) {
              const auto magnitude = std::strtod(literal->value.c_str(), nullptr);
              if ((negative && magnitude != 0.0) || magnitude > 100.0)
                report(bound, "SQL Server TOP PERCENT requires a percentage between 0 and 100");
            }
            continue;
          }
          if (literal->kind==ExprKind::Number) {
            if (native && literal->value.find_first_not_of("0123456789") != std::string::npos)
              continue; // The type validator reports non-integer row counts.

            const auto mantissa=literal->value.substr(0,literal->value.find_first_of("eE"));
            const bool zero=mantissa.find_first_not_of("0.")==std::string::npos;
            if (negative && !zero)
              report(bound,"SQL Server pagination literal must be nonnegative");
            else if (zero && id==q.limit && q.limitSyntax==LimitSyntax::Fetch)
              report(bound,"SQL Server FETCH row count must be greater than zero");
          }
        }
      }
      if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None)
        oracleReturning(q);
      else
        for (const auto &p : q.returning)
          walk(q,p.expression,false,false,c.dialect==Dialect::SQLServer?"SQL Server OUTPUT":"");
      if (q.outputInto)
        for (const auto &p:q.outputInto->projections)
          walk(q,p.expression,false,false,"SQL Server OUTPUT");
      schemaExpressions(q);
      if (c.options.extension == SqlExtension::YugabyteDb) validateYugabyteTableLayout(c, q);
      if (q.sqlServerCreateStatistics && q.sqlServerCreateStatistics->filter) {
        const auto filter = q.sqlServerCreateStatistics->filter;
        walk(q, filter, false, false, "statistics filter");
        std::vector<ExprId> predicates{filter};
        while (!predicates.empty()) {
          checkStop(c);
          const auto &term = expr(q, predicates.back());
          predicates.pop_back();
          if (term.kind != ExprKind::Binary || term.operands.size() != 2) continue;
          if (term.value == "AND")
            predicates.insert(predicates.end(), term.operands.begin(), term.operands.end());
          else if (term.value != "IS DISTINCT FROM" && term.value != "IS NOT DISTINCT FROM" &&
                   expr(q, term.operands[1]).kind == ExprKind::Null)
            report(expr(q, term.operands[1]), "statistics filters use IS NULL or IS NOT NULL to compare to NULL");
        }
      }
      if (q.postgresStatistics)
        for (const auto &element : q.postgresStatistics->elements)
          walk(q, element.expression, false, false, "statistics expressions");
      mysqlAutoIncrement(q);
      viewDefinition(q);
      for (const auto &window : q.namedWindows) {
        ModelExpression declaration;declaration.window=window.specification;declaration.origin=window.origin;
        declaration.operands.push_back(0);declaration.operands.insert(declaration.operands.end(),window.keys.begin(),window.keys.end());
        frame(q,declaration);
        for (auto id : window.keys)walk(q,id,false,true);
      }
      for (const auto &e : q.expressions) {
        if (c.dialect == Dialect::SQLServer) {
          if (e.sqlServerFullText) sqlServerFullTextColumns(q, e);
          sqlServerPredicateOperands(q, e);
        }
        if (e.kind == ExprKind::Call && callKind(e, c.dialect) == RoutineKind::TriggerFunction)
          report(e, "PostgreSQL trigger functions must be attached with CREATE TRIGGER");
        if (e.kind == ExprKind::Call && callKind(e, c.dialect) == RoutineKind::EventTriggerFunction)
          report(e, "PostgreSQL event trigger functions must be attached with CREATE EVENT TRIGGER");
        if (e.kind == ExprKind::Call && e.distinct && e.operands.size() == 1 &&
            expr(q, e.operands[0]).kind == ExprKind::Star)
          report(e, "DISTINCT cannot be applied to the * wildcard");
      }
    }
  }
};
void validateMySqlReadNesting(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  if (c.dialect != Dialect::MySQL || c.options.extension != SqlExtension::None) return;
  constexpr std::size_t maxNesting = 63;
  struct Depth {
    std::size_t levels = 0;
    SourceRange origin;
  };
  std::vector<Depth> depths(c.model.queries.size() + 1);
  for (const auto id : bindingOrder) {
    checkStop(c);
    const auto &query = c.model.at(id - 1);
    if (query.kind != StatementKind::Select) continue;
    auto &depth = depths[id];
    const auto include = [&](QueryId child, std::size_t additional, SourceRange origin) {
      if (!child || child >= depths.size()) return;
      const auto levels = std::min(maxNesting + 1, depths[child].levels + additional);
      if (levels > depth.levels) depth = {levels, origin};
    };
    // The server expands only CTEs referenced by a query. UNION arms belong
    // to the same query level, and a recursive working table is already bound.
    if (query.setOperation) {
      include(query.setOperation->left, 0, query.setOperation->origin);
      include(query.setOperation->right, 0, query.setOperation->origin);
    }
    for (const auto &table : query.tables)
      if (!table.pseudo && !table.workingTableOf)
        include(table.query, 1, table.sourceNameOrigin);
    for (const auto &expression : query.expressions)
      include(expression.query, 1, expression.origin);
  }
  for (const auto id : c.model.roots) {
    const auto &depth = depths.at(id);
    if (depth.levels > maxNesting)
      c.report(DiagnosticCode::InvalidQueryShape, depth.origin.end > depth.origin.begin ?
                   depth.origin : c.model.at(id - 1).origin,
               "this query exceeds MySQL's maximum of 63 nested SELECT levels");
  }
}
void validateTimescaleContinuousAggregates(Compilation &c) {
  for (const auto &statement : c.model.queries) {
    checkStop(c);
    if (!statement.ddl || !statement.ddl->timescaleContinuousAggregate || !statement.source) continue;
    const auto &query = c.model.at(statement.source - 1);
    const auto isBucket = [&](ExprId id) {
      const auto &value = query.expressions.at(id);
      if (value.kind != ExprKind::Call || value.name.empty()) return false;
      const auto name = asciiUpper(value.name.back());
      return name == "TIME_BUCKET" || name == "TIME_BUCKET_NG";
    };
    std::set<std::string_view> bucketAliases;
    for (const auto &projection : query.projections)
      if (!projection.alias.empty() && isBucket(projection.expression))
        bucketAliases.insert(projection.alias);
    const bool bucket = std::any_of(query.groupBy.begin(), query.groupBy.end(), [&](const auto id) {
      const auto &group = query.expressions.at(id);
      if (group.outputColumn && *group.outputColumn < query.projections.size())
        return isBucket(query.projections[*group.outputColumn].expression);
      if (!group.binding && group.kind == ExprKind::Name && group.name.size() == 1)
        return bucketAliases.count(group.name.front()) != 0;
      return isBucket(id);
    });
    if (!bucket)
      c.report(DiagnosticCode::InvalidQueryShape, statement.ddl->timescaleContinuousAggregate->origin,
               "a TimescaleDB continuous aggregate needs a time bucket in GROUP BY");
  }
}
void validateDoltHistoricalWrites(Compilation &c) {
  for (const auto &statement : c.model.queries) {
    checkStop(c);
    if (!statement.targetTable || *statement.targetTable >= statement.tables.size()) continue;
    const auto &target = statement.tables[*statement.targetTable];
    if (target.doltRevision && !target.doltRevision->ignoredOnCte)
      c.report(DiagnosticCode::InvalidQueryShape, target.doltRevision->origin,
               "Dolt history is read-only");
  }
}
void validateWarehouseQualify(Compilation &c) {
  for (const auto &query : c.model.queries) {
    if (!query.qualify) continue;
    if (c.options.extension == SqlExtension::BigQuery && query.tables.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "BigQuery QUALIFY requires a FROM clause");
      continue;
    }
    std::vector<ExprId> pending{query.qualify};
    for (const auto &projection : query.projections) pending.push_back(projection.expression);
    std::vector<bool> seen(query.expressions.size());
    bool window = false;
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      if (!id || seen.at(id)) continue;
      seen[id] = true;
      const auto &expression = query.expressions[id];
      if (expression.window) {
        window = true;
        break;
      }
      pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
    }
    if (!window)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "QUALIFY requires a window function in the SELECT list or predicate");
  }
}
void validateFabricWarehouseQualify(Compilation &c) {
  for (const auto &query : c.model.queries) {
    if (!query.qualify) continue;
    struct Reference { ExprId expression; bool inAlias; };
    std::vector<Reference> pending{{query.qualify, false}};
    std::vector<unsigned char> seen(query.expressions.size());
    bool window = false;
    while (!pending.empty()) {
      checkStop(c);
      const auto [id, inAlias] = pending.back();
      pending.pop_back();
      const auto bit = inAlias ? 2 : 1;
      if (!id || (seen.at(id) & bit)) continue;
      seen[id] |= bit;
      const auto &expression = query.expressions[id];
      if (expression.window) {
        window = true;
        continue;
      }
      if (!inAlias && builtinAggregate(expression, c.dialect))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Fabric Warehouse QUALIFY requires OVER for an aggregate in its predicate");
      if (expression.outputColumn && *expression.outputColumn < query.projections.size())
        pending.push_back({query.projections[*expression.outputColumn].expression, true});
      for (const auto child : expression.operands) pending.push_back({child, inAlias});
    }
    if (!window)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "Fabric Warehouse QUALIFY must reference a window function or its projection alias");
  }
}
void validateRedshift(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.qualify && query.tables.size() == 1 && query.tables.front().alias.empty() &&
        !query.where && query.groupBy.empty() && !query.having)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "Redshift requires a relation alias when QUALIFY follows FROM directly");
    if (!query.ddl || !query.ddl->redshiftLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.redshiftLayout;
    if (layout.distribution && (*layout.distribution == RedshiftDistribution::Key) !=
        layout.distributionKey.has_value())
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin,
               "DISTSTYLE KEY and DISTKEY must be used together when DISTSTYLE is explicit");
    std::unordered_set<std::string> declared, sortKeys;
    for (const auto &column : ddl.definitions) declared.insert(column.name);
    const auto checkColumn = [&](const std::string &key) {
      if (!declared.empty() && !declared.count(key))
        c.report(DiagnosticCode::UnknownColumn, layout.origin, "unknown Redshift table layout column: " + key);
    };
    if (layout.distributionKey) checkColumn(*layout.distributionKey);
    for (const auto &key : layout.sortKeys) {
      checkColumn(key);
      if (!sortKeys.insert(key).second)
        c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate Redshift sort key: " + key);
    }
  }
}
void validateSpannerPostgres(Compilation &c) {
  using Action = ConflictClause::Action;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind == StatementKind::Create && query.ddl && query.ddl->object == ObjectKind::Table) {
      const auto primary = [](const auto &constraints) {
        return std::any_of(constraints.begin(), constraints.end(),
                           [](const auto &constraint) { return constraint.kind == ConstraintKind::PrimaryKey; });
      };
      const auto &ddl = *query.ddl;
      if (!primary(ddl.constraints) && std::none_of(ddl.definitions.begin(), ddl.definitions.end(),
              [&](const auto &column) { return primary(column.constraints); }))
        c.report(DiagnosticCode::InvalidQueryShape, query.origin, "Spanner CREATE TABLE requires a primary key");
    }
    const auto *table = query.targetTable ? query.tables[*query.targetTable].definition.get() : nullptr;
    if (query.kind == StatementKind::Update && table && table->primaryKeyKnown)
      for (const auto &assignment : query.assignments)
        for (const auto id : assignment.targets) {
          const auto &column = query.expressions.at(id);
          if (!column.name.empty() &&
              std::find(table->primaryKey.begin(), table->primaryKey.end(), column.name.back()) != table->primaryKey.end())
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Spanner cannot update primary-key columns");
        }
    if (query.conflicts.empty()) continue;
    const auto &conflict = query.conflicts.front();
    if (table && table->primaryKeyKnown && !table->primaryKey.empty() && !conflict.targets.empty()) {
      const std::set<std::string> key(table->primaryKey.begin(), table->primaryKey.end());
      std::set<std::string> selected;
      for (const auto &target : conflict.targets) {
        const auto &name = query.expressions.at(target.expression).name;
        if (!name.empty()) selected.insert(name.back());
      }
      if (selected != key || selected.size() != conflict.targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, conflict.origin,
                 "Spanner ON CONFLICT must target all primary-key columns");
    }
    if (conflict.action != Action::Update) continue;
    std::set<std::string> assigned;
    for (const auto &assignment : conflict.assignments) {
      if (assignment.targets.empty()) continue;
      const auto &input = query.expressions.at(assignment.value);
      const auto &target = query.expressions.at(assignment.targets.front());
      const bool sameExcluded = assignment.targets.size() == 1 && !target.name.empty() &&
          input.kind == ExprKind::Name && input.name.size() == 2 &&
          input.name.front() == "excluded" && input.name.back() == target.name.back();
      if (!sameExcluded)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Spanner ON CONFLICT assignments must use the same column of EXCLUDED");
      if (!target.name.empty()) assigned.insert(target.name.back());
    }
    if (!query.columns.empty() && assigned != std::set<std::string>(query.columns.begin(), query.columns.end()))
      c.report(DiagnosticCode::InvalidQueryShape, conflict.origin,
               "Spanner ON CONFLICT DO UPDATE must assign every inserted column");
  }
}
void validateYashanTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || !query.ddl->yashanTable) continue;
    const auto &ddl = *query.ddl;
    const auto &table = *ddl.yashanTable;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    if (table.organization == YashanTableOrganization::Lsc && ddl.temporary)
      report(table.organizationOrigin, "YashanDB temporary tables cannot use LSC storage");
    if (table.organization && *table.organization != YashanTableOrganization::Lsc) {
      if (!table.sortColumns.empty()) report(table.sortOrigin, "YashanDB table sorting requires LSC storage");
      if (!table.maintenance.empty()) report(table.maintenance.front().origin, "YashanDB maintenance options require LSC storage");
    }
    std::set<std::string_view> columns, seen;
    for (const auto &column : ddl.definitions) columns.insert(column.name);
    for (std::size_t i = 0; i < table.sortColumns.size(); ++i) {
      checkStop(c);
      const auto &column = table.sortColumns[i];
      const auto origin = table.sortColumnOrigins[i];
      if (!seen.insert(column).second)
        report(origin, "duplicate YashanDB sort column: " + column);
      else if (!columns.empty() && !columns.count(column))
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown YashanDB sort column: " + column);
    }
  }
}

void validateKwDbTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || !query.ddl->kwDbTimeSeriesTable) continue;
    const auto &ddl = *query.ddl;
    const auto &table = *ddl.kwDbTimeSeriesTable;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    if (ddl.definitions.size() < 2)
      report(table.origin, "KWDB time-series tables require a timestamp and another data column");
    if (!ddl.definitions.empty()) {
      const auto &time = ddl.definitions.front();
      const auto type = resolveDeclaredType(time.type, c.model.sourceProfile()).type;
      if (type.family != TypeFamily::Timestamp || type.arrayDimensions || time.nullable != false)
        report(time.origin, "the first KWDB data column must be a non-null timestamp");
    }
    if (table.tags.size() > 128) report(table.origin, "KWDB permits at most 128 tags per table");
    if (table.primaryTags.size() > 4) report(table.origin, "KWDB permits at most four primary tags per table");
    std::set<std::string_view> columns, seen;
    for (const auto &column : ddl.definitions) columns.insert(column.name);
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::map<std::string_view, const Column *> tags;
    for (const auto &tag : table.tags) {
      checkStop(c);
      if (columns.count(tag.name) || !tags.emplace(tag.name, &tag).second)
        report(tag.origin, "duplicate KWDB data or tag column: " + tag.name);
      const auto type = resolveDeclaredType(tag.type, c.model.sourceProfile()).type;
      const auto name = asciiUpper(tag.type.name.back());
      if (type.family == TypeFamily::Timestamp || type.arrayDimensions || name == "NVARCHAR" || name == "GEOMETRY")
        report(tag.origin, "this data type is unavailable for KWDB tags: " + name);
    }
    for (std::size_t i = 0; i < table.primaryTags.size(); ++i) {
      checkStop(c);
      const auto &name = table.primaryTags[i];
      const auto origin = table.primaryTagOrigins[i];
      const auto tag = tags.find(name);
      if (!seen.insert(name).second) {
        report(origin, "duplicate KWDB primary tag: " + name);
      } else if (tag == tags.end()) {
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown KWDB primary tag: " + name);
      } else {
        const auto type = resolveDeclaredType(tag->second->type, c.model.sourceProfile()).type;
        if (tag->second->nullable != false)
          report(origin, "KWDB primary tags must be declared NOT NULL");
        if (type.family == TypeFamily::Floating || type.family == TypeFamily::VarBinary)
          report(origin, "floating-point and variable binary types are unavailable for KWDB primary tags");
        if (type.family == TypeFamily::VarCharacter && type.length && *type.length > 128)
          report(origin, "KWDB variable character primary tags permit at most 128 bytes");
      }
    }
  }
}

void validateEmbeddedJavaTables(Compilation &c) {
  const bool derby = c.dialect == Dialect::Derby;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (derby && query.ddl &&
        ((query.kind == StatementKind::Alter && query.ddl->object == ObjectKind::Table) ||
         (query.kind == StatementKind::Create && query.ddl->object == ObjectKind::Index))) {
      if (std::any_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
            return table.definition && table.definition->sessionTemporary;
          }))
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "Derby declared temporary tables cannot be altered or indexed");
    }
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    if (ddl.derbyTemporaryTable) {
      if (ddl.name.size() != 2 || ddl.name.front() != "SESSION")
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "Derby declared temporary tables must use the SESSION schema");
      for (const auto &constraint : ddl.constraints)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "Derby declared temporary tables cannot have table constraints");
      for (const auto &column : ddl.definitions) {
        checkStop(c);
        if (column.identity != IdentityKind::None || !column.constraints.empty())
          c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                   "Derby declared temporary tables cannot have identity columns or column constraints");
        if (column.type.name.size() == 1) {
          const auto name = asciiUpper(column.type.name.front());
          if (name == "BLOB" || name == "CLOB" || name == "LONG")
            c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
                     "Derby declared temporary tables cannot contain long or LOB columns");
        }
      }
      continue;
    }
    bool hasIdentity = false;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (column.identity == IdentityKind::None) continue;
      const auto report = [&](SourceRange range, std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
      };
      if (std::exchange(hasIdentity, true)) report(column.origin, "only one identity column is permitted per table");
      const auto type = resolveDeclaredType(column.type, c.dialect);
      const bool integer = type.type.family == TypeFamily::Integer && !type.type.arrayDimensions;
      const bool decimal = !derby && type.type.family == TypeFamily::Decimal &&
          type.type.scale.value_or(0) == 0 && !type.type.arrayDimensions;
      if (!integer && !decimal && type.type.family != TypeFamily::Unknown)
        report(column.origin, derby ? "Derby identity columns require SMALLINT, INTEGER or BIGINT" :
              "HyperSQL identity columns require an integer or a decimal with zero scale");
      const auto parse = [&](ExprId id) -> std::optional<std::int64_t> {
        const auto &value = query.expressions.at(id);
        const auto &magnitude = value.kind == ExprKind::Unary ? query.expressions.at(value.operands.front()) : value;
        const auto number = value.kind == ExprKind::Unary && value.value == "-" ? "-" + magnitude.value : magnitude.value;
        std::int64_t parsed = 0;
        const auto end = number.data() + number.size();
        const auto result = std::from_chars(number.data(), end, parsed);
        if (result.ec == std::errc{} && result.ptr == end) return parsed;
        report(value.origin, "identity sequence option is outside the signed 64-bit range");
        return {};
      };
      if (column.identityStart) {
        if (const auto start = parse(column.identityStart); start && integer && type.type.bits && *type.type.bits < 64) {
          const auto limit = std::int64_t{1} << (*type.type.bits - 1);
          if (*start < -limit || *start >= limit)
            report(query.expressions.at(column.identityStart).origin, "identity start is outside the column type range");
        }
      }
      if (column.identityIncrement) {
        if (const auto step = parse(column.identityIncrement); derby && step == 0)
          report(query.expressions.at(column.identityIncrement).origin, "Derby identity increment cannot be zero");
      }
    }
  }
}

void validateIgniteZone(Compilation &c, const ModelStatement &query) {
  const auto &zone = *query.ddl->igniteZone;
  const bool creating = query.kind == StatementKind::Create;
  const bool altering = query.kind == StatementKind::Alter;
  if (creating && (zone.storageProfiles.empty() ||
      std::all_of(zone.storageProfiles.begin(), zone.storageProfiles.end(),
                  [](const auto &profile) { return profile.name.empty(); })))
    c.report(DiagnosticCode::InvalidQueryShape, zone.origin, "Ignite CREATE ZONE requires storage profiles");
  if (altering && !zone.storageProfiles.empty())
    c.report(DiagnosticCode::InvalidQueryShape, zone.storageProfiles.front().origin,
             "Ignite ALTER ZONE cannot change storage profiles");
  using Parameter = IgniteZoneParameter;
  std::set<Parameter> seen;
  std::optional<std::int64_t> replicas = creating ? std::optional<std::int64_t>{1} : std::nullopt;
  const IgniteZoneOption *quorum = nullptr;
  for (const auto &option : zone.options) {
    checkStop(c);
    const auto parameter = igniteZoneParameterName(option.kind);
    const auto report = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, option.origin, std::move(message));
    };
    if (!seen.insert(option.kind).second) {
      report(std::string("duplicate Ignite zone parameter: ") + parameter);
      continue;
    }
    if (altering && (option.kind == Parameter::Partitions || option.kind == Parameter::Consistency)) {
      report(std::string("Ignite ALTER ZONE cannot change ") + parameter);
      continue;
    }
    if (option.kind == Parameter::Consistency) {
      const auto &mode = std::get<std::string>(option.value);
      if (mode != "STRONG_CONSISTENCY" && mode != "HIGH_AVAILABILITY")
        report("Ignite consistency mode must be STRONG_CONSISTENCY or HIGH_AVAILABILITY");
    }
    if (option.kind == Parameter::Replicas) {
      if (const auto *value = std::get_if<std::int64_t>(&option.value)) replicas = *value;
      else replicas = std::numeric_limits<std::int32_t>::max();
    }
    if (option.kind == Parameter::Quorum) quorum = &option;
    if (const auto *value = std::get_if<std::int64_t>(&option.value)) {
      const auto min = option.kind == Parameter::ScaleUp || option.kind == Parameter::ScaleDown ? 0 : 1;
      const auto max = option.kind == Parameter::Partitions ? 65000 : std::numeric_limits<std::int32_t>::max();
      if (*value < min || *value > max)
        report(std::string(parameter) + " must be between " + std::to_string(min) + " and " + std::to_string(max));
    }
  }
  if (quorum && replicas && *replicas >= 1 && *replicas <= std::numeric_limits<std::int32_t>::max()) {
    const auto value = std::get<std::int64_t>(quorum->value);
    const auto min = std::min<std::int64_t>(2, *replicas);
    const auto max = std::max(min, (*replicas + 1) / 2);
    if (value >= 1 && (value < min || value > max))
      c.report(DiagnosticCode::InvalidQueryShape, quorum->origin,
               "Ignite quorum size must be between " + std::to_string(min) +
               " and " + std::to_string(max) + " for the supplied replica count");
  }
}

void validateIgniteIndex(Compilation &c, const ModelStatement &query) {
  std::set<std::string_view> columns;
  for (const auto &key : query.ddl->keys) {
    checkStop(c);
    const auto &expression = query.expressions.at(key.expression);
    if (!columns.insert(expression.name.front()).second)
      c.report(DiagnosticCode::DuplicateAlias, expression.origin,
               "duplicate Ignite index column: " + expression.name.front());
  }
}

void validateIgniteTables(Compilation &c) {
  const bool legacy = c.dialect == Dialect::Ignite2;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl && query.ddl->igniteZone) validateIgniteZone(c, query);
    if (query.ddl && query.ddl->igniteIndex) validateIgniteIndex(c, query);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    using Constraint = BasicConstraint<std::string, std::vector<std::string>>;
    const Constraint *primary = nullptr;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    const auto constraint = [&](const Constraint &item) {
      if (item.kind != ConstraintKind::PrimaryKey) {
        report(item.origin, "Ignite CREATE TABLE supports PRIMARY KEY as its table constraint");
      } else if (primary) {
        report(item.origin, "Ignite CREATE TABLE accepts a single primary key");
      } else {
        primary = &item;
      }
    };
    for (const auto &item : ddl.constraints) constraint(item);
    std::set<std::string_view> columns;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (!columns.insert(column.name).second)
        report(column.origin, "duplicate Ignite column: " + column.name);
      if (legacy && (column.name == "_KEY" || column.name == "_VAL"))
        report(column.origin, "Ignite 2 reserves the _KEY and _VAL columns");
      for (const auto &item : column.constraints) constraint(item);
    }
    if (!primary) {
      report(query.origin, "Ignite CREATE TABLE requires a primary key");
      continue;
    }
    std::set<std::string_view> key;
    for (const auto &column : primary->columns) {
      if (!columns.count(column))
        c.report(DiagnosticCode::UnknownColumn, primary->origin, "unknown Ignite primary-key column: " + column);
      else if (!key.insert(column).second)
        report(primary->origin, "duplicate Ignite primary-key column: " + column);
    }
    if (legacy && key.size() == columns.size())
      report(primary->origin, "Ignite 2 CREATE TABLE requires at least one non-key column");
    if (!ddl.igniteTable) continue;
    const auto &layout = *ddl.igniteTable;
    for (const auto &option : layout.cacheOptions) {
      if (option.name != "AFFINITY_KEY") continue;
      auto name = option.value;
      const bool quoted = name.size() > 1 && name.front() == '\'' && name.back() == '\'';
      if (quoted) name = name.substr(1, name.size() - 2);
      if (!quoted && !columns.count(name)) name = asciiUpper(name);
      if (!columns.count(name))
        c.report(DiagnosticCode::UnknownColumn, option.origin, "unknown Ignite 2 affinity column: " + name);
      else if (!key.count(name))
        report(option.origin, "Ignite 2 affinity column must be part of the primary key: " + name);
    }
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < layout.colocation.size(); ++i) {
      const auto &name = layout.colocation[i];
      const auto range = layout.colocationOrigins[i];
      if (!columns.count(name))
        c.report(DiagnosticCode::UnknownColumn, range, "unknown Ignite 3 colocation column: " + name);
      else if (!key.count(name))
        report(range, "Ignite 3 colocation column must be part of the primary key: " + name);
      else if (!seen.insert(name).second)
        report(range, "duplicate Ignite 3 colocation column: " + name);
    }
  }
}

void validateIoTDbTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    std::unordered_set<std::string> seen;
    bool hasTime = false;
    for (const auto &column : query.ddl->definitions) {
      checkStop(c);
      if (!seen.insert(column.name).second)
        c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                 "IoTDB column names must be distinct: " + column.name);
      const auto type = column.type.name.empty() ? std::string{} : asciiUpper(column.type.name.back());
      if (column.iotDbRole == IoTDbColumnRole::Time) {
        if (hasTime)
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB tables have a single time column");
        if (type != "TIMESTAMP")
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB TIME columns require TIMESTAMP");
        if (column.name != "time" && c.options.nativeProductVersion && !c.options.nativeProductVersion->couldMeet(2, 0, 8))
          c.report(DiagnosticCode::UnsupportedVersion, column.origin, "IoTDB custom time column names require 2.0.8 or later");
        hasTime = true;
      } else if ((column.iotDbRole == IoTDbColumnRole::Tag || column.iotDbRole == IoTDbColumnRole::Attribute) &&
                 type != "STRING") {
        c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB TAG and ATTRIBUTE columns require STRING");
      }
    }
  }
}

std::optional<long double> tdengineNanosecondFactor(char unit) {
  switch (unit) {
  case 'b': return 1;
  case 'u': return 1000;
  case 'a': return 1000000;
  case 's': return 1000000000;
  case 'm': return 60000000000.0L;
  case 'h': return 3600000000000.0L;
  case 'd': return 86400000000000.0L;
  case 'w': return 604800000000000.0L;
  default: return {};
  }
}

void validateTdengine(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl && query.ddl->tdengineSuperTable) {
      const auto &ddl = *query.ddl;
      if (ddl.definitions.size() < 2 || ddl.tdengineTags.empty())
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "TDengine supertables require a timestamp, a data column and a tag");
      if (!ddl.definitions.empty()) {
        const auto &timestamp = ddl.definitions.front();
        if (timestamp.type.name.size() != 1 || asciiUpper(timestamp.type.name.front()) != "TIMESTAMP")
          c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
                   "the first TDengine supertable column must be TIMESTAMP");
      }
      std::unordered_set<std::string> names;
      for (const auto &column : ddl.definitions) names.insert(asciiUpper(column.name));
      for (const auto &tag : ddl.tdengineTags) {
        checkStop(c);
        if (!names.insert(asciiUpper(tag.name)).second)
          c.report(DiagnosticCode::InvalidQueryShape, tag.origin,
                   "TDengine tags and data columns must have distinct names");
      }
    }

    const bool window = query.tdengineWindow && query.tdengineWindow->interval.has_value();
    bool aggregate = false;
    for (const auto &expression : query.expressions) {
      checkStop(c);
      if (expression.kind != ExprKind::Call || expression.name.empty()) continue;
      if (expression.value == "KEYWORD" &&
          (expression.name.front() == "_WSTART" || expression.name.front() == "_WEND" ||
           expression.name.front() == "_WDURATION")) {
        if (!window)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "TDengine window columns require an interval window");
      } else if (const auto builtin = builtinOperator(c.dialect, expression.name, expression.nameQuoted,
                                                     expression.argumentCount())) {
        aggregate |= builtin->kind == RoutineKind::Aggregate;
      } else {
        aggregate = true; // An unresolved UDF may be an aggregate.
      }
    }
    if (!window) continue;
    const auto &options = *query.tdengineWindow;
    const auto interval = *options.interval;
    if (!aggregate)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin,
               "TDengine INTERVAL requires an aggregate expression");
    const auto intervalFactor = tdengineNanosecondFactor(interval.unit);
    if (options.sliding) {
      const auto sliding = *options.sliding;
      const auto factor = tdengineNanosecondFactor(sliding.unit);
      if (!factor || (intervalFactor && sliding.amount * *factor > interval.amount * *intervalFactor))
        c.report(DiagnosticCode::InvalidQueryShape, sliding.origin,
                 "TDengine SLIDING requires a fixed duration no larger than the interval");
    }
    if (options.offset) {
      const auto offset = *options.offset;
      const auto factor = tdengineNanosecondFactor(offset.unit);
      if ((offset.unit == interval.unit && offset.amount >= interval.amount) ||
          (intervalFactor && factor && offset.amount * *factor >= interval.amount * *intervalFactor))
        c.report(DiagnosticCode::InvalidQueryShape, offset.origin,
                 "TDengine interval offset must be smaller than the interval");
    }
    if (!options.fillMode.empty() && options.fillMode != "NONE" && !query.where &&
        query.tables.size() == 1 && !query.tables.front().query)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin,
               "TDengine FILL requires a bounded timestamp range");
  }
}

void validateQuestDbQueries(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.questDbLatest) continue;
    const TableDefinition *table = nullptr;
    if (query.tables.size() == 1 && !query.tables.front().query)
      table = query.tables.front().definition.get();
    const auto &latest = *query.questDbLatest;
    const auto &timestamp = query.expressions.at(latest.timestamp);
    const auto &timestampType = c.model.types.get(timestamp.sqlType);
    if ((timestampType.family != TypeFamily::Unknown && timestampType.family != TypeFamily::Timestamp) ||
        timestampType.arrayDimensions) {
      c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
               "QuestDB LATEST ON requires TIMESTAMP or TIMESTAMP_NS");
    } else if (table && table->questDbTimestamp &&
               (table->questDbTimestamp->empty() || asciiUpper(*table->questDbTimestamp) != asciiUpper(timestamp.name.back()))) {
      c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
               "QuestDB LATEST ON must use the table's designated timestamp");
    }
    for (const auto key : latest.keys) {
      const auto &expression = query.expressions.at(key);
      const auto &type = c.model.types.get(expression.sqlType);
      if (type.arrayDimensions || type.family == TypeFamily::Decimal || type.family == TypeFamily::Binary ||
          type.family == TypeFamily::VarBinary || type.family == TypeFamily::Bytes)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "QuestDB LATEST ON keys cannot use array, decimal or binary types");
    }
  }
}

void validateInfluxGapFill(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.where || query.tables.size() != 1 || query.tables.front().query) continue;
    for (const auto &expression : query.expressions) {
      if (expression.kind == ExprKind::Call && expression.name.size() == 1 &&
          asciiUpper(expression.name.front()) == "DATE_BIN_GAPFILL")
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "InfluxDB date_bin_gapfill requires lower and upper time bounds");
    }
  }
}

void validatePhoenixUpsert(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.nativeUpsert || query.insertSource != InsertSource::Values) continue;
    for (const auto &row : query.rows) {
      auto pending = row;
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        const auto &value = query.expressions.at(id);
        if (value.kind == ExprKind::Name || value.kind == ExprKind::Default ||
            value.kind == ExprKind::Star || value.query || value.window) {
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "Phoenix UPSERT VALUES requires constant expressions or bind parameters");
          continue;
        }
        pending.insert(pending.end(), value.operands.begin(), value.operands.end());
      }
    }
    if (!query.target || !query.target->definition || !query.target->definition->primaryKeyKnown) continue;
    const auto &definition = *query.target->definition;
    for (const auto &arm : query.conflicts)
      for (const auto &assignment : arm.assignments)
        for (const auto target : assignment.targets) {
          checkStop(c);
          const auto &column = query.expressions.at(target);
          if (!column.name.empty() &&
              std::find(definition.primaryKey.begin(), definition.primaryKey.end(), column.name.back()) !=
                  definition.primaryKey.end())
            c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                     "Phoenix ON DUPLICATE KEY UPDATE cannot assign a primary key column");
        }
  }
}
void validateDatabendClustering(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->lakehouseLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.lakehouseLayout;
    if (layout.clustering.empty()) continue;
    if (!ddl.engine.empty() && ddl.engine != "FUSE")
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Databend clustering requires the FUSE table engine");
    if (layout.clusteringMethod == LakehouseClustering::Hilbert &&
        (layout.clustering.size() < 2 || layout.clustering.size() > 5))
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Databend HILBERT clustering requires two to five dimensions");
    for (const auto key : layout.clustering) {
      std::vector<ExprId> pending{key};
      std::unordered_set<ExprId> seen;
      bool hasColumn = false, invalid = false;
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        if (!id || !seen.insert(id).second) continue;
        const auto &expression = query.expressions.at(id);
        hasColumn |= expression.kind == ExprKind::Name;
        invalid |= expression.kind == ExprKind::Subquery || expression.kind == ExprKind::Exists ||
                   expression.kind == ExprKind::Parameter || bool(expression.window);
        pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
      }
      if (!hasColumn || invalid)
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(key).origin,
                 "Databend clustering keys must use table columns without parameters, windows or subqueries");
    }
  }
}
} // namespace
void validateModelSemantics(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  Semantics(c).run();
  if (isDb2ForI(c.options.extension)) validateDb2iRecordNumbers(c);
  validateGroupingSemantics(c);
  validateMySqlReadNesting(c, bindingOrder);
  if (c.options.extension == SqlExtension::TimescaleDb) validateTimescaleContinuousAggregates(c);
  if (c.options.extension == SqlExtension::Dolt || c.options.extension == SqlExtension::Doltgres)
    validateDoltHistoricalWrites(c);
  if (isWarehouseSql(c.dialect) || c.dialect == Dialect::Snowflake ||
      c.dialect == Dialect::Dremio || c.dialect == Dialect::Teradata) validateWarehouseQualify(c);
  if (c.options.extension == SqlExtension::FabricWarehouse) validateFabricWarehouseQualify(c);
  if (c.options.extension == SqlExtension::Redshift) validateRedshift(c);
  if (c.options.extension == SqlExtension::SpannerPostgres) validateSpannerPostgres(c);
  if (c.dialect == Dialect::Databend) validateDatabendClustering(c);
  if (c.dialect == Dialect::Phoenix) validatePhoenixUpsert(c);
  if (c.dialect == Dialect::InfluxDb3) validateInfluxGapFill(c);
  if (c.dialect == Dialect::IoTDbTable) validateIoTDbTables(c);
  if (c.dialect == Dialect::Tdengine) validateTdengine(c);
  if (isIgniteSql(c.dialect)) validateIgniteTables(c);
  if (c.options.extension == SqlExtension::SingleStore) validateSingleStoreLayouts(c);
  if (isEmbeddedJavaSql(c.dialect)) validateEmbeddedJavaTables(c);
  if (c.options.extension == SqlExtension::YashanDb) validateYashanTables(c);
  if (c.options.extension == SqlExtension::KwDb) validateKwDbTables(c);
  if (c.options.extension == SqlExtension::GBase8s) validateGBase8sLayouts(c);
  if (c.options.extension == SqlExtension::XuguDb) validateXuguPartitions(c);
  if (c.options.extension == SqlExtension::GoldenDb) validateGoldenDistribution(c);
  if (c.options.extension == SqlExtension::SunDb) validateSunDbLayouts(c);
  if (c.options.extension == SqlExtension::Vastbase) validateVastbaseLayouts(c);
  if (c.options.extension == SqlExtension::Oscar) validateOscarIndexNames(c);
  if (c.options.extension == SqlExtension::ManticoreSearch) validateManticore(c);
  if (c.options.extension == SqlExtension::Inceptor || c.options.extension == SqlExtension::ArgoDb)
    validateTranswarpLayouts(c);
  if (c.options.extension == SqlExtension::TdSql || c.options.extension == SqlExtension::OpenTenBase ||
      c.options.extension == SqlExtension::PolarDbX) validateShardLayouts(c);
}
void validateTypedDialectSemantics(Compilation &c) {
  if (c.options.extension == SqlExtension::Spanner || c.options.extension == SqlExtension::SpannerPostgres)
    validateSpannerChangeReads(c);
  if (c.dialect == Dialect::CouchbaseSql) validateCouchbaseSqlPagination(c);
  if (c.options.extension == SqlExtension::Vitess) validateVitessBinds(c);
  if (c.options.extension == SqlExtension::AuroraDsql) validateAuroraDsqlStorage(c);
  if (c.dialect == Dialect::Flink) validateFlinkLayouts(c);
  if (c.dialect == Dialect::Vertica) validateVerticaProjectionSemantics(c);
  if (c.dialect == Dialect::Ydb) validateYdbNumericLiterals(c);
  if (c.dialect == Dialect::Cassandra) validateCqlSemantics(c);
  if (c.options.extension == SqlExtension::GBase8s)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (!query.ddl || !query.ddl->gbase8sLayout || !query.ddl->gbase8sLayout->fragmentation) continue;
      for (const auto &entry : query.ddl->gbase8sLayout->fragmentation->entries) {
        if (!entry.predicate) continue;
        const auto &value = query.expressions.at(entry.predicate);
        const auto &type = c.model.types.get(value.sqlType);
        if (type.family != TypeFamily::Unknown && (type.family != TypeFamily::Boolean || type.arrayDimensions))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GBase 8s fragment expression must be a predicate");
      }
    }
  if (c.options.extension == SqlExtension::RisingWave)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (!query.ddl || !query.ddl->risingWaveWatermark) continue;
      const auto &value = query.expressions.at(query.ddl->risingWaveWatermark->expression);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
          (type.family != TypeFamily::Timestamp || type.arrayDimensions))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "RisingWave watermark expression must return a timestamp");
    }
  validateCockroachHistoricalReads(c);
  if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::MySqlSpecialIndex))
    Semantics(c).validateMySqlSpecialIndexes();
  if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::MySqlFullTextSearch))
    Semantics(c).validateMySqlFullTextSearches();
  if (c.dialect == Dialect::H2) validateH2TypedTables(c);
  if (c.dialect == Dialect::HsqlDb) validateHsqlDbHistoricalBounds(c);
  if (c.dialect == Dialect::Teradata) validateTeradataSamples(c);
  if (c.dialect == Dialect::QuestDb) validateQuestDbQueries(c);
  if (c.options.extension == SqlExtension::DuckDb) validateDuckDbLambdas(c);
  if (c.dialect == Dialect::SQLite) validateSqliteJsonWalks(c);
  if (c.dialect == Dialect::PostgreSQL) {
    validatePostgresJsonSemantics(c);
    if (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)
      validatePostgresGeneratedColumns(c);
  }
  if (c.dialect == Dialect::Oracle)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (query.ddl && query.ddl->oracleDomainIndex && query.ddl->keys.size() == 1) {
        const auto &type = query.ddl->oracleDomainIndex->type;
        if (type.size() == 2 && type[0] == "CTXSYS" && type[1] == "CONTEXT") {
          const auto &column = query.expressions.at(query.ddl->keys.front().expression);
          const auto family = c.model.types.get(column.sqlType).family;
          if (family == TypeFamily::Integer || family == TypeFamily::Numeric ||
              family == TypeFamily::Decimal || family == TypeFamily::Floating)
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Oracle Text CONTEXT requires a document column");
        }
      }
      if (!query.transaction || !query.transaction->oracleTransactionName) continue;
      const auto &name = *query.transaction->oracleTransactionName;
      // The server character set determines the byte length of non-ASCII names.
      if (name.size() > 255 && std::all_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 128; }))
        c.report(DiagnosticCode::InvalidQueryShape, query.transaction->oracleTransactionNameRange,
                 "Oracle transaction names may use up to 255 bytes");
    }
  if (c.dialect == Dialect::SQLServer) {
    const auto validateLanguage = [&](const ModelExpression &language) {
      if (language.kind == ExprKind::BinaryLiteral && language.value.size() > 8)
        c.report(DiagnosticCode::InvalidQueryShape, language.origin,
                 "SQL Server full-text hexadecimal language LCID accepts up to eight digits");
    };
    for (const auto &query : c.model.queries) {
      for (const auto &table : query.tables)
        if (table.sqlServerFunction && table.sqlServerFunction->fullText &&
            table.sqlServerFunction->fullText->language)
          validateLanguage(query.expressions.at(table.sqlServerFunction->arguments.at(1)));
      for (const auto &e : query.expressions) {
        if (!e.sqlServerFullText) continue;
        checkStop(c);
        if (e.operands.size() == 3) validateLanguage(query.expressions.at(e.operands[2]));
        const auto &target = query.expressions.at(e.operands.front());
        const auto check = [&](const ModelExpression &column) {
          if (column.binding && !possibleSqlServerFullTextColumn(column.type, &c.model.types.get(column.sqlType)))
            c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                     "column type is ineligible for a SQL Server full-text index");
        };
        if (target.kind == ExprKind::Row)
          for (const auto id : target.operands) check(query.expressions.at(id));
        else if (target.kind == ExprKind::Name)
          check(target);
      }
    }
  }
  if (c.dialect == Dialect::TiDB) {
    validateTiDbSnapshots(c);
    validateTiDbIndexPredicates(c);
  }
  if (c.dialect != Dialect::Oracle) return;
  validateOracleFlashback(c);
  for (const auto &q : c.model.queries)
    for (const auto &table : q.tables) {
      if (!table.oracleRowSource) continue;
      checkStop(c);
      const auto &input = q.expressions.at(table.oracleRowSource->syntax.value);
      const auto &type = c.model.types.get(input.sqlType);
      const auto category = valueCategory(type);
      // Oracle 19c does not publish the macro marker with routine metadata.
      const bool possibleMacro = input.routineResolved && category == ValueType::String;
      if (!input.oracleMacroExpansion && !type.arrayDimensions &&
          !possibleMacro && category != ValueType::Unknown && category != ValueType::Null)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Oracle FROM requires a collection or a table function with rows");
    }
  for (const auto &q : c.model.queries)
    for (const auto id : {q.limit, q.offset}) {
      if (!id) continue;
      checkStop(c);
      const auto &bound = q.expressions.at(id);
      const auto &type = c.model.types.get(bound.sqlType);
      const auto numeric = [&] {
        if (type.arrayDimensions) return false;
        switch (type.family) {
        case TypeFamily::Unknown: case TypeFamily::Null:
        case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
        case TypeFamily::String: case TypeFamily::Character: case TypeFamily::VarCharacter:
          return true;
        case TypeFamily::Boolean:
          return c.options.oracleAtLeast(23);
        default:
          return false;
        }
      };
      if (!numeric())
        c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                 "Oracle row limiting requires a numeric or numerically convertible scalar expression");
    }
}
} // namespace quesail::sql::compiler
