#include "doris_policy.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/qualified_interval.hpp"
#include "bounded_output.hpp"
#include "polardb_postgres.hpp"
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/null_comparison.hpp"
#include "conversion_internal.hpp"
#include "conversion_canonical.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include <unordered_set>
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include "../oracle_script.hpp"
#include "../source_prefix.hpp"
#include "firebird_temporal.hpp"
#include "firebird_numeric.hpp"
#include "mysql_json_functions.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/firebird_terminator.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_replication.hpp"
#include "oracle_grouping.hpp"
#include "oracle_partition.hpp"
#include "postgres_namespace.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "parser.hpp"
#include "sql_literal.hpp"
#include "sqlserver_syntax.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <set>
#include <ostream>
#include <type_traits>

namespace quesail::sql::compiler {
namespace {
// Conversion can describe objects which have not been deployed. A supplied
// source catalog enriches known shapes/types, but absence is not an error.
// ScriptContext still checks declarations made explicitly in this script.
class ConversionCatalog final : public CatalogSnapshot {
  const CatalogSnapshot *base;
public:
  explicit ConversionCatalog(const CatalogSnapshot *snapshot) : base(snapshot) {}
  bool current() const override { return base && base->current(); }
  bool relationNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->relationNameEquals(a,b) : a==b;
  }
  bool columnNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->columnNameEquals(a,b) : a==b;
  }
  std::optional<TableDefinition> findTable(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findTable(names,name) : std::optional<TableDefinition>{};
  }
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findOracleSynonym(names, name) : std::optional<CatalogObjectDefinition>{};
  }
  bool tableLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &) const override { return false; }
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &names,
      const std::vector<std::string> &name, bool procedure) const override {
    return current() ? base->findRoutines(names,name,procedure) : std::vector<RoutineDefinition>{};
  }
  bool routineLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &,bool) const override { return false; }
};
bool mysqlFamily(Dialect d) {
  return isMySqlDialect(d);
}
bool sameFamily(Dialect a, Dialect b) {
  return a == b || (mysqlFamily(a) && mysqlFamily(b));
}
void issue(std::vector<Diagnostic> &out, SourceRange where,
           const std::string &message) {
  out.push_back({DiagnosticCode::UnsupportedSyntax, where, message});
}
std::string joinNames(const std::vector<std::string> &parts, std::string_view separator = ".") {
  std::string text;
  for (const auto &part : parts) {
    if (!text.empty()) text.append(separator);
    text += part;
  }
  return text;
}
std::string typeSpelling(const BasicTypeSpec<std::vector<std::string>> &type) {
  auto spelling=joinNames(type.name);
  if (!type.arguments.empty()) {
    spelling += '(';
    for (std::size_t i=0;i<type.arguments.size();++i) {
      if (i) spelling += ", ";
      spelling += type.arguments[i].value;
    }
    spelling += ')';
  }
  return spelling;
}
struct ConversionChanges {
  ConversionResult *result=nullptr;
  std::size_t statement=0, start=0, end=0;
  const std::vector<Statement> *roots = nullptr;
  void operator()(ConversionChangeKind kind, SourceRange origin,
                  std::string before, std::string after) const {
    if (!result || before == after ||
        (kind == ConversionChangeKind::Type && asciiUpper(before) == asciiUpper(after))) return;
    if (result->changes.size() >= 2048) {
      result->changesTruncated = true;
      return;
    }
    auto number = statement;
    if (roots && roots->size() > 1) {
      const auto owner = std::upper_bound(roots->begin() + 1, roots->end(), origin.begin,
          [](std::size_t at, const Statement &root) { return at < root.range.begin; });
      number += static_cast<std::size_t>(owner - (roots->begin() + 1));
    }
    origin.begin = std::min(start+origin.begin, end);
    origin.end = std::min(start+origin.end, end);
    result->changes.push_back({kind, number, origin, std::move(before), std::move(after)});
  }
};
bool rewriteJoinedDelete(ModelStatement &query, Dialect source, Dialect target,
                         const LanguageOptions &targetLanguage, const ConversionChanges &change) {
  if ((source != Dialect::PostgreSQL && source != Dialect::Oracle) ||
      (target != Dialect::PostgreSQL && target != Dialect::Oracle &&
       target != Dialect::MySQL && target != Dialect::SQLServer) ||
      (target == Dialect::Oracle &&
       featureStatus(target, targetLanguage, SqlFeature::OracleDirectDelete) != FeatureStatus::Available) ||
      !query.targetTable || !query.targetReference || !query.from ||
      !query.ctes.empty() || query.currentOf || !query.returning.empty() || !query.returningInto.empty() ||
      std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
        return expression.query != 0;
      }))
    return false;
  std::set<std::string> exposedNames;
  for (const auto &table : query.tables) {
    if (table.rowVersion) continue;
    if (table.name.empty() || table.query || table.pseudo || table.inheritance != TableInheritance::Default ||
        table.oracleFlashback || table.sampling || (table.definition && table.definition->kind != ObjectKind::Table))
      return false;
    if (!exposedNames.insert(asciiUpper(table.alias.empty() ? table.name.back() : table.alias)).second)
      return false;
  }
  auto before = source == Dialect::Oracle ? "DELETE … FROM source" : "DELETE … USING source";
  if (target == Dialect::Oracle || target == Dialect::PostgreSQL) {
    change(ConversionChangeKind::DeleteTarget, query.origin, before,
           target == Dialect::Oracle ? "DELETE … FROM source" : "DELETE … USING source");
    return true;
  }
  const auto &table = query.tables.at(*query.targetTable);
  const auto &targetName = table.alias.empty() ? table.name.back() : table.alias;
  if (target == Dialect::MySQL) {
    query.deleteTargets = {table.alias.empty() ? table.name : std::vector<std::string>{targetName}};
  } else {
    ModelTable alias;
    alias.name = table.alias.empty() ? table.name : std::vector<std::string>{targetName};
    query.targetReference = std::move(alias);
  }
  // Lowering already builds the target joined to the read-only source list.
  query.sourceFrom = query.from;
  change(ConversionChangeKind::DeleteTarget, query.origin, before,
         "DELETE target FROM target JOIN source");
  return true;
}
std::optional<std::string> convertSequence(ModelProgram &model, ModelStatement &query, ModelDdl &ddl,
    Dialect source, Dialect target, const LanguageOptions &targetLanguage, const ConversionChanges &change) {
  const auto supported = [](Dialect dialect) {
    return dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer;
  };
  if (!supported(source) || !supported(target) || model.sourceExtension != SqlExtension::None ||
      targetLanguage.extension != SqlExtension::None || query.kind != StatementKind::Create ||
      ddl.temporary || ddl.orReplace || (ddl.ifNotExists && target == Dialect::SQLServer))
    return "sequence conversion requires a standalone native CREATE SEQUENCE and a compatible guard";
  using Kind = SequenceOptionKind;
  std::optional<std::int64_t> first, step, minimum, maximum;
  std::optional<std::size_t> cache;
  std::set<Kind> defined;
  for (std::size_t i = 0; i < ddl.sequenceOptions.size(); ++i) {
    const auto [kind, expression] = ddl.sequenceOptions[i];
    const auto group = kind == Kind::NoCache ? Kind::Cache : kind == Kind::NoCycle ? Kind::Cycle : kind;
    if (!defined.insert(group).second)
      return "sequence options must define a single cache and cycle policy";
    switch (kind) {
    case Kind::Start: first = exactSignedIntegerLiteral(query, expression); break;
    case Kind::Increment: step = exactSignedIntegerLiteral(query, expression); break;
    case Kind::Minimum: minimum = exactSignedIntegerLiteral(query, expression); break;
    case Kind::Maximum: maximum = exactSignedIntegerLiteral(query, expression); break;
    case Kind::NoMinimum:
    case Kind::NoMaximum:
      return "native sequence bounds differ; specify explicit MINVALUE and MAXVALUE";
    case Kind::Restart:
      return "sequence RESTART depends on existing native sequence state";
    case Kind::Order:
    case Kind::NoOrder:
      return "sequence ordering requires an explicit target allocation policy";
    case Kind::Cache:
      if (source != Dialect::PostgreSQL || exactSignedIntegerLiteral(query, expression) != 1)
        return "sequence preallocation differs between engines; use CACHE 1 on PostgreSQL or NO CACHE/NOCACHE";
      cache = i;
      break;
    case Kind::NoCache:
      if (source == Dialect::PostgreSQL) return "PostgreSQL sequences use CACHE 1 for single-value allocation";
      cache = i;
      break;
    case Kind::Cycle:
    case Kind::NoCycle:
      break;
    }
  }
  if (!first || !step || !minimum || !maximum)
    return "sequence conversion requires explicit signed 64-bit START WITH, INCREMENT BY, MINVALUE and MAXVALUE";
  if (!*step || *maximum <= *minimum || *first < *minimum || *first > *maximum)
    return "sequence increment, starting point and bounds do not describe a valid sequence";
  const auto span = static_cast<std::uint64_t>(*maximum) - static_cast<std::uint64_t>(*minimum);
  const auto increment = static_cast<std::uint64_t>(*step);
  const auto magnitude = *step < 0 ? std::uint64_t{0} - increment : increment;
  if (magnitude >= span)
    return "sequence increment must be smaller than the explicit range for portable allocation";
  if (!cache && source != Dialect::PostgreSQL)
    return "the source default sequence cache is engine-specific; specify NO CACHE or NOCACHE";
  const auto settingName = [](Dialect dialect) {
    return dialect == Dialect::PostgreSQL ? "CACHE 1" : dialect == Dialect::Oracle ? "NOCACHE" : "NO CACHE";
  };
  const std::string oldCache = cache ? settingName(source) : "default CACHE 1";
  std::pair<Kind, ExprId> single{Kind::NoCache, 0};
  if (target == Dialect::PostgreSQL) {
    if (query.expressions.size() >= targetLanguage.limits.nodes)
      return "the target expression budget does not allow an explicit CACHE 1";
    ModelExpression one;
    one.kind = ExprKind::Number;
    one.value = "1";
    one.type = ValueType::Integer;
    one.origin = query.origin;
    single = {Kind::Cache, static_cast<ExprId>(query.expressions.size())};
    query.expressions.push_back(std::move(one));
  }
  if (cache) ddl.sequenceOptions[*cache] = single;
  else ddl.sequenceOptions.push_back(single);
  change(ConversionChangeKind::SequenceCache, query.origin, oldCache, settingName(target));
  return {};
}

bool exactSetArm(const ModelProgram &program, QueryId id, std::vector<std::optional<bool>> &memo) {
  auto &known = memo.at(id - 1);
  if (known) return *known;
  known = false;
  const auto &arm = program.at(id - 1);
  if (arm.setOperation) {
    const auto &set = *arm.setOperation;
    known = !set.recursive && exactSetArm(program, set.left, memo) && exactSetArm(program, set.right, memo);
  } else {
    known = !arm.projections.empty() && std::all_of(arm.projections.begin(), arm.projections.end(),
        [&](const auto &entry) {
          const auto &expression = arm.expressions.at(entry.expression);
          if (expression.kind == ExprKind::Null || exactSignedIntegerLiteral(arm, entry.expression)) return true;
          const auto &type = program.types.get(expression.sqlType);
          return type.opaqueName.empty() && !type.arrayDimensions && !type.sqliteAffinity &&
              ((type.family == TypeFamily::Integer && type.unsignedInteger == false &&
                type.bits && *type.bits <= 64) ||
               (type.family == TypeFamily::Decimal && type.scale == 0 && type.precision && *type.precision <= 18));
        });
  }
  return *known;
}

void mapName(std::vector<std::string> &name, const ConversionOptions &options) {
  if (name.size() < 2)
    return;
  for (const auto &mapping : options.qualifiers)
    if (name.size() > mapping.source.size() &&
        std::equal(mapping.source.begin(), mapping.source.end(),
                   name.begin())) {
      std::vector<std::string> mapped = mapping.target;
      mapped.insert(mapped.end(), name.begin() + mapping.source.size(),
                    name.end());
      name = std::move(mapped);
      return;
    }
}
void mapType(BasicTypeSpec<std::vector<std::string>> &type, Dialect source,
             Dialect target, std::vector<Diagnostic> &errors) {
  if (sameFamily(source, target))
    return;
  if(source==Dialect::PostgreSQL && type.name.size()==2) {
    const auto known=resolveDeclaredType(type,source).type;
    if(known.family==TypeFamily::Integer && known.bits && known.opaqueName.empty()) {
      type.name={*known.bits==16?"SMALLINT":*known.bits==32?"INTEGER":"BIGINT"};type.nameQuoted={false};
    }
  }
  if (type.name.size() != 1 ||
      (!type.nameQuoted.empty() && type.nameQuoted[0])) {
    issue(errors, type.origin,
          "user-defined/qualified types require an explicit type mapping");
    return;
  }
  auto n = asciiUpper(type.name[0]);
  if (!type.modifiers.empty() || type.arrayDimensions || type.lengthSemantics) {
    issue(errors, type.origin,
          "type modifiers/arrays/length semantics need an explicit semantic "
          "mapping");
    return;
  }
  if(source==Dialect::Oracle && (n=="INT" || n=="INTEGER" || n=="SMALLINT")) {
    issue(errors,type.origin,"Oracle integer synonyms have NUMBER(38,0) domain; mapping them to a native narrow integer requires explicit range constraints");return;
  }
  if (n == "INT" || n == "INTEGER") {
    type.name = {target == Dialect::Oracle ? "NUMBER" : "INTEGER"};
    if (target == Dialect::Oracle) {
      issue(errors, type.origin,
            "Oracle NUMBER has no exact built-in 32-bit INTEGER domain; add "
            "explicit range constraints");
      return;
    }
    type.arguments.clear();
  } else if (n == "SMALLINT" || n == "BIGINT") {
    if (target == Dialect::Oracle)
      issue(errors, type.origin,
            "integer range enforcement requires explicit Oracle constraints");
    type.name = {n};
  } else if (n == "DECIMAL" || n == "NUMERIC" || n == "NUMBER") {
    if (source == Dialect::Firebird || target == Dialect::Firebird) {
      issue(errors, type.origin, "Firebird fixed-point types use physical integer ranges; an explicit target domain is required");
      return;
    }
    if (type.arguments.size() != 2) {
      issue(errors, type.origin,
            "decimal precision and scale must both be explicit for exact "
            "conversion");
      return;
    }
    if (target == Dialect::SQLite) {
      issue(errors, type.origin,
            "SQLite numeric affinity cannot preserve fixed decimal precision");
      return;
    }
    type.name = {target == Dialect::Oracle ? "NUMBER" : "DECIMAL"};
  } else if (n == "VARCHAR" || n == "VARCHAR2") {
    if (source == Dialect::Oracle || target == Dialect::Oracle) {
      issue(errors, type.origin,
            "Oracle empty strings/length semantics differ; an explicit string "
            "policy is required");
      return;
    }
    type.name = {"VARCHAR"};
  } else if (n == "TEXT" && source == Dialect::PostgreSQL &&
             target == Dialect::SQLite)
    type.name = {"TEXT"};
  else if (n == "BOOLEAN" &&
           (source == Dialect::PostgreSQL || source == Dialect::SQLite) &&
           (target == Dialect::PostgreSQL || target == Dialect::SQLite))
    type.name = {"BOOLEAN"};
  else if(n=="DATE")
    issue(errors,type.origin,"native DATE domains / SQL modes differ, and SQLite DATE is numeric affinity; only proved portable date constants have an automatic mapping");
  else
    issue(errors, type.origin,
          "no proven equivalent mapping for type " + n +
              "; precision/time-zone/collation/domain semantics may differ");
}
} // namespace
namespace {
bool exactIntegerCast(const ModelProgram &program,const ModelStatement &q,const ModelExpression &e,
                      const SqlType &from,const SqlType &to) {
  if(from.family!=TypeFamily::Integer || to.family!=TypeFamily::Integer || !from.bits || from.bits!=to.bits ||
     !from.unsignedInteger || from.unsignedInteger!=to.unsignedInteger || from.arrayDimensions || to.arrayDimensions || from.sqliteAffinity || to.sqliteAffinity || e.operands.size()!=1)return false;
  const auto &input=q.expressions.at(e.operands[0]);if(input.kind==ExprKind::Null)return true;
  const auto bits=*to.bits;if(bits<1 || bits>64)return false;
  if(auto value=exactSignedIntegerLiteral(q,e.operands[0],true)) {
    if(*to.unsignedInteger)return *value>=0 && (bits>=63 || std::uint64_t(*value)<(std::uint64_t{1}<<bits));
    if(bits==64)return true;
    const auto range=std::int64_t{1}<<(bits-1);return *value>=-range && *value<range;
  }
  const auto &type=program.types.get(input.sqlType);
  if(type.family!=TypeFamily::Integer || !type.bits || !type.unsignedInteger || type.arrayDimensions || type.sqliteAffinity)return false;
  if(*to.unsignedInteger)return *type.unsignedInteger && *type.bits<=bits;
  return *type.unsignedInteger?*type.bits<bits:*type.bits<=bits;
}
void convertCast(ModelProgram &program,ModelStatement &q,ModelExpression &e,Dialect source,Dialect target,
                 std::vector<Diagnostic> &errors) {
  auto syntax=e.castType?*e.castType:BasicTypeSpec<std::vector<std::string>>{};
  if(!e.castType){syntax.name=e.name;syntax.nameQuoted=e.nameQuoted;syntax.origin=e.origin;}
  if(!e.value.empty() || !syntax.arguments.empty()) {issue(errors,e.origin,"parameterized casts require typed precision and rounding mapping");return;}
  if(source==Dialect::SQLite || target==Dialect::SQLite || source==Dialect::MariaDB || target==Dialect::MariaDB || source==Dialect::OceanBase || target==Dialect::OceanBase || source==Dialect::TiDB || target==Dialect::TiDB) {
    issue(errors,e.origin,"this engine's CAST affinity / result domain has no proved cross-product mapping");return;
  }
  const auto original=resolveDeclaredType(syntax,source,TypeUse::Cast);
  if(source==Dialect::PostgreSQL && syntax.name.size()==2 && original.type.family==TypeFamily::Integer &&
     original.type.bits && original.type.opaqueName.empty()) {
    syntax.name={*original.type.bits==16?"SMALLINT":*original.type.bits==32?"INTEGER":"BIGINT"};syntax.nameQuoted={false};
  }
  const auto name=syntax.name.empty()?std::string{}:asciiUpper(syntax.name[0]);
  if (((source == Dialect::H2 && target == Dialect::PostgreSQL) ||
       (source == Dialect::PostgreSQL && target == Dialect::H2)) &&
      name == "BOOLEAN" && syntax.name.size() == 1 && syntax.modifiers.empty() &&
      !syntax.arrayDimensions && original.error.empty() && original.type.family == TypeFamily::Boolean &&
      original.type.opaqueName.empty() && e.operands.size() == 1) {
    const auto &input = q.expressions.at(e.operands.front());
    if (input.kind == ExprKind::Null || (input.kind == ExprKind::Boolean && !input.extraOrEmpty().unresolvedBooleanName)) {
      syntax.name = {"BOOLEAN"};
      syntax.nameQuoted = {false};
      e.name = syntax.name;
      e.nameQuoted = syntax.nameQuoted;
      e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
      return;
    }
  }
  if(source==Dialect::MySQL && name=="SIGNED" && (target==Dialect::PostgreSQL || target==Dialect::SQLServer)) {
    syntax.name={"BIGINT"};syntax.nameQuoted={false};
  } else if(target==Dialect::MySQL && original.type.family==TypeFamily::Integer && original.type.bits==64 && original.type.unsignedInteger==false) {
    syntax.name={"SIGNED"};syntax.nameQuoted={false};
  } else {
    if(source==Dialect::PostgreSQL && name=="INT2")syntax.name={"SMALLINT"};
    if(source==Dialect::PostgreSQL && name=="INT4")syntax.name={"INTEGER"};
    if(source==Dialect::PostgreSQL && name=="INT8")syntax.name={"BIGINT"};
    const auto before=errors.size();mapType(syntax,source,target,errors);if(errors.size()!=before)return;
  }
  const auto lowered=resolveDeclaredType(syntax,target,TypeUse::Cast);
  if(!original.error.empty() || !lowered.error.empty()) {issue(errors,e.origin,"target CAST form is unavailable or changes the native result domain: "+lowered.error);return;}
  if(!exactIntegerCast(program,q,e,original.type,lowered.type)) {
    issue(errors,e.origin,"CAST input/result types do not prove identical rounding, overflow and input-conversion behavior; provide exact types or an explicit mapping policy");return;
  }
  e.name=syntax.name;e.nameQuoted=syntax.nameQuoted;e.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
}
const char *postgresScalarArrayElement(const SqlType &type) {
  if (type.arrayDimensions != 1 || type.structured || !type.opaqueName.empty() || type.sqliteAffinity)
    return nullptr;
  if (type.family == TypeFamily::Boolean) return "BOOLEAN";
  if (type.family == TypeFamily::VarBinary && type.flavor.empty()) return "BYTEA";
  if (type.family != TypeFamily::Integer || type.unsignedInteger != false) return nullptr;
  if (type.bits == 16) return "SMALLINT";
  if (type.bits == 32) return "INTEGER";
  if (type.bits == 64) return "BIGINT";
  return nullptr;
}
struct TrinoUnnestExpressions {
  std::vector<ModelExpression> &appended;
  std::size_t nodeLimit;
  std::set<ExprId> arrayCasts;
  std::set<ExprId> binaryLiterals;
};
bool expandTrinoUnnestRowArray(const ModelStatement &query, const ModelExpression &array,
                              const StructuredSqlType &row, ModelTrinoUnnest &lowered,
                              TrinoUnnestExpressions &expressions, std::vector<Diagnostic> &errors) {
  if (array.kind != ExprKind::ArrayConstructor || array.query || array.operands.empty() ||
      std::any_of(array.operands.begin(), array.operands.end(), [&](auto id) {
        const auto &value = query.expressions.at(id);
        return value.kind != ExprKind::Null &&
               (value.kind != ExprKind::Row || value.operands.size() != row.fields.size());
      })) {
    issue(errors, array.origin, "UNNEST conversion needs a constructed array of explicit ROW or NULL values");
    return false;
  }
  if (query.expressions.size() + expressions.appended.size() + row.fields.size() > expressions.nodeLimit) {
    errors.push_back({DiagnosticCode::ResourceLimit, array.origin, "ROW array conversion exceeds the target expression limit"});
    return false;
  }
  for (std::size_t column = 0; column < row.fields.size(); ++column) {
    auto arrayType = row.fields[column];
    ++arrayType.arrayDimensions;
    const auto *element = postgresScalarArrayElement(arrayType);
    if (!element) {
      issue(errors, array.origin, "ROW array conversion requires Boolean, signed 16/32/64-bit integer or VARBINARY fields");
      return false;
    }
    ModelExpression fieldArray;
    fieldArray.kind = ExprKind::ArrayConstructor;
    fieldArray.origin = array.origin;
    fieldArray.value = "ARRAY";
    fieldArray.operands.reserve(array.operands.size());
    for (const auto id : array.operands) {
      const auto &rowValue = query.expressions.at(id);
      const auto field = rowValue.kind == ExprKind::Null ? id : rowValue.operands[column];
      const auto &value = query.expressions.at(field);
      const auto family = arrayType.family;
      if (value.kind != ExprKind::Null &&
          !((family == TypeFamily::Boolean && value.kind == ExprKind::Boolean) ||
            (family == TypeFamily::VarBinary && value.kind == ExprKind::BinaryLiteral) ||
            (family == TypeFamily::Integer && exactSignedIntegerLiteral(query, field, false)))) {
        issue(errors, value.origin, "ROW array conversion requires exact literal fields");
        return false;
      }
      if (value.kind == ExprKind::BinaryLiteral)
        expressions.binaryLiterals.insert(field);
      fieldArray.operands.push_back(field);
    }
    lowered.syntax.arguments.push_back(static_cast<ExprId>(query.expressions.size() + expressions.appended.size()));
    lowered.postgresElementTypes.emplace_back(element);
    expressions.appended.push_back(std::move(fieldArray));
  }
  return true;
}
enum class TrinoUnnestLowering { Declined, ScalarArrays, RowArrays };
TrinoUnnestLowering lowerTrinoUnnestToPostgres(const ModelProgram &program, const ModelStatement &query,
                                             ModelTable &table, TrinoUnnestExpressions &expressions,
                                             std::vector<Diagnostic> &errors) {
  const auto &syntax = table.trinoUnnest->syntax;
  if (table.alias.empty() || table.columnAliases.empty()) {
    issue(errors, syntax.origin, "UNNEST needs explicit names for every target column, including ordinality");
    return TrinoUnnestLowering::Declined;
  }
  auto lowered = std::make_shared<ModelTrinoUnnest>(*table.trinoUnnest);
  lowered->syntax.arguments.clear();
  lowered->postgresElementTypes.clear();
  auto result = TrinoUnnestLowering::ScalarArrays;
  for (const auto id : syntax.arguments) {
    const auto &argument = query.expressions.at(id);
    const auto &type = program.types.get(argument.sqlType);
    if (type.arrayDimensions == 1 && type.structured && type.structured->kind == StructuredTypeKind::Row) {
      if (!expandTrinoUnnestRowArray(query, argument, *type.structured, *lowered, expressions, errors))
        return TrinoUnnestLowering::Declined;
      result = TrinoUnnestLowering::RowArrays;
      continue;
    }
    const auto *element = postgresScalarArrayElement(type);
    if (!element) {
      issue(errors, argument.origin,
            "UNNEST conversion requires one-dimensional Boolean, signed 16/32/64-bit integer or VARBINARY arrays");
      return TrinoUnnestLowering::Declined;
    }
    const bool binary = std::string_view(element) == "BYTEA";
    const auto arrayConstructor = [&](const ModelExpression &array) {
      if (array.kind != ExprKind::ArrayConstructor || array.query) return false;
      if (!binary) return true;
      if (!std::all_of(array.operands.begin(), array.operands.end(), [&](auto child) {
            const auto kind = query.expressions.at(child).kind;
            return kind == ExprKind::BinaryLiteral || kind == ExprKind::Null;
          }))
        return false;
      for (const auto child : array.operands)
        if (query.expressions.at(child).kind == ExprKind::BinaryLiteral)
          expressions.binaryLiterals.insert(child);
      return true;
    };
    lowered->syntax.arguments.push_back(id);
    lowered->postgresElementTypes.emplace_back(element);
    if (arrayConstructor(argument)) continue;
    if (argument.kind == ExprKind::Cast && argument.value.empty() && argument.castType &&
        (!binary || (argument.castType->name.size() == 1 && asciiUpper(argument.castType->name.front()) == "VARBINARY" &&
                     (argument.castType->nameQuoted.empty() || !argument.castType->nameQuoted.front()))) &&
        argument.operands.size() == 1) {
      const auto &operand = query.expressions.at(argument.operands.front());
      if (operand.kind == ExprKind::Null ||
          ((binary || operand.operands.empty()) && arrayConstructor(operand))) {
        expressions.arrayCasts.insert(id);
        continue;
      }
    }
    // PostgreSQL array columns can store several dimensions even with a
    // declaration of INTEGER[]. Require an expression that constructs a vector.
    issue(errors, argument.origin, binary ?
        "VARBINARY UNNEST conversion needs byte literals, NULL elements or a typed empty/NULL array" :
        "UNNEST conversion needs a constructed array or typed NULL with proven dimensions");
    return TrinoUnnestLowering::Declined;
  }
  if (table.columnAliases.size() != lowered->syntax.arguments.size() + std::size_t(syntax.withOrdinality)) {
    issue(errors, syntax.origin, "UNNEST needs explicit names for every target column, including ordinality");
    return TrinoUnnestLowering::Declined;
  }
  table.trinoUnnest = std::move(lowered);
  return result;
}
bool statementSeparator(const Token &token) {
  return token.kind == TokenKind::Symbol && token.value == ";";
}
} // namespace
std::size_t statementEndIndex(DialectProfile profile, const std::vector<Token> &tokens, std::size_t start,
                              bool postgresPackages) {
  const auto dialect = profile.dialect;
  const auto word = [&](std::size_t index, std::string_view value) {
    return index < tokens.size() && tokens[index].kind == TokenKind::Word &&
           asciiUpper(tokens[index].value) == value;
  };
  bool trigger = dialect == Dialect::SQLite && word(start, "CREATE") &&
      (word(start+1, "TRIGGER") || ((word(start+1, "TEMP") || word(start+1, "TEMPORARY")) && word(start+2, "TRIGGER")));
  bool package=false;
  const bool oracleCompatPackage =
      dialect == Dialect::Oracle ||
      profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::HighGo ||
      profile.extension == SqlExtension::OpenGauss ||
      profile.extension == SqlExtension::MariaDbOracle ||
      (dialect == Dialect::PostgreSQL && postgresPackages);
  if (oracleCompatPackage && word(start, "CREATE")) {
    auto next=start+1;
    if(word(next,"OR") && word(next+1,"REPLACE"))next+=2;
    if (profile.extension != SqlExtension::EdbAdvancedServer &&
        (word(next,"EDITIONABLE") || word(next,"NONEDITIONABLE"))) ++next;
    if (profile.extension == SqlExtension::MariaDbOracle && word(next, "DEFINER")) {
      while (next < start + 10 && next < tokens.size() && !word(next, "PACKAGE") &&
             !statementSeparator(tokens[next])) ++next;
    }
    package=word(next,"PACKAGE") && !word(next+1,"BODY");
  }
  if(mysqlFamily(dialect) && word(start,"CREATE")) {
    auto header=start+1;
    if(word(header,"DEFINER")) {
      while(header<start+10 && header<tokens.size() && !word(header,"TRIGGER") &&
            !statementSeparator(tokens[header]))++header;
    }
    if(word(header,"TRIGGER")) {
      for(auto i=header+1;i<tokens.size() && tokens[i].kind!=TokenKind::End &&
          !statementSeparator(tokens[i]);++i) {
        if(!word(i,"FOR") || !word(i+1,"EACH") || !word(i+2,"ROW"))continue;
        auto step=i+3;
        if(word(step,"FOLLOWS") || word(step,"PRECEDES"))step+=2;
        trigger=word(step,"BEGIN");
        break;
      }
    }
  }
  for (auto i = start; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::End) return i;
    if(!statementSeparator(tokens[i]))continue;
    if(package) {
      auto end=i-1;
      if(!word(end,"END") && end>start &&
         (tokens[end].kind==TokenKind::Identifier || tokens[end].kind==TokenKind::Word))--end;
      if(end>start && word(end,"END") &&
         (statementSeparator(tokens[end-1]) || word(end-1,"AS") || word(end-1,"IS")))return i;
      continue;
    }
    // A supported trigger body ends with a step's semicolon followed by END.
    // END in a CASE expression is not preceded by a statement separator.
    if (!trigger || (i >= start+2 && word(i-1,"END") &&
        statementSeparator(tokens[i-2]))) return i;
  }
  return tokens.size();
}
namespace {
std::size_t scriptStatementEnd(DialectProfile profile, const std::vector<Token> &tokens, std::size_t first,
                               std::size_t sourceSize, std::optional<std::size_t> nextBatch,
                               bool postgresPackages = false) {
  const auto next = statementEndIndex(profile, tokens, first, postgresPackages);
  if (next >= tokens.size()) return sourceSize;
  // A normalized GO separates client batches without terminating a native statement.
  if (profile.dialect == Dialect::SQLServer && nextBatch && tokens[next].range.begin == *nextBatch)
    return *nextBatch;
  return tokens[next].range.end;
}
} // namespace

std::optional<std::size_t> oraclePlSqlBlockEnd(std::string_view source, bool packageSpec) {
  LanguageOptions options;
  if (source.size() > options.limits.sourceBytes) return {};
  if (packageSpec) {
    // A package specification is DDL, not a routine body. Only split after
    // a complete, syntactically valid declaration, never at a member's ';'.
    const auto spec = compile(Dialect::Oracle, std::string(source), options);
    if (!spec->syntaxValid || spec->statements.size() != 1) return {};
    return source.size();
  }
  const auto parsed = parseRoutineForCompletion(Dialect::Oracle, std::string(source), options);
  const auto end = parsed.ast.origin.end;
  if (!parsed.diagnostics.empty() || (!parsed.ast.anonymousBlock && parsed.ast.name.empty()) ||
      !end || end > source.size() || source[end - 1] != ';') return {};
  return end;
}

std::optional<std::size_t> highGoPackageDefinitionEnd(std::string_view source) {
  LanguageOptions options;
  options.extension = SqlExtension::HighGo;
  if (source.size() > options.limits.sourceBytes) return {};
  Compilation lexer(Dialect::PostgreSQL, std::string(source), options, "<package>");
  lex(lexer, false, true);
  if (!lexer.diagnostics.empty()) return {};
  std::vector<Token> tokens;
  for (const auto &token : lexer.tokens)
    if (token.kind != TokenKind::Comment) tokens.push_back(token);
  const auto word = [&](std::size_t i, std::string_view value) {
    return i < tokens.size() && tokens[i].kind == TokenKind::Word && asciiUpper(tokens[i].value) == value;
  };
  if (!word(0, "CREATE")) return {};
  std::size_t object = word(1, "OR") && word(2, "REPLACE") ? 3 : 1;
  if (word(object, "EDITIONABLE") || word(object, "NONEDITIONABLE")) ++object;
  if (!word(object, "PACKAGE")) return {};
  if (isRoutineStart(Dialect::PostgreSQL, tokens, 0, options)) {
    const auto parsed = parseRoutineForCompletion(Dialect::PostgreSQL, std::string(source), options,
                                                  nullptr, false, nullptr, nullptr);
    if (parsed.ast.oraclePackageBody && parsed.ast.origin.end) return parsed.ast.origin.end;
    return {};
  }
  const auto index = statementEndIndex({Dialect::PostgreSQL, options.extension}, tokens, 0, options.postgresPackages);
  if (index < tokens.size() && statementSeparator(tokens[index])) return tokens[index].range.end;
  return {};
}

// Keep a leading USE outside a following procedural batch. The ordinary
// statement parser validates the name. This analysis boundary must not
// reset variables, split client execution or introduce a GO.
std::size_t sqlServerUsePrefixEnd(const std::vector<Token> &tokens, std::size_t start,
                                  const LanguageOptions &options) {
  if (options.extension != SqlExtension::None || start + 2 >= tokens.size() ||
      tokens[start].kind != TokenKind::Word || asciiUpper(tokens[start].value) != "USE")
    return 0;
  const auto &name = tokens[start + 1];
  if (name.kind != TokenKind::Word && name.kind != TokenKind::Identifier) return 0;
  const auto &next = tokens[start + 2];
  if (statementSeparator(next)) return next.range.end;
  if (next.kind == TokenKind::Word &&
      (sqlServerImplicitStatementStart(next) ||
       ::quesail::sql::detail::sqlServerControlKeyword(asciiUpper(next.value), {}, {})))
    return next.range.begin;
  return 0;
}

bool sqlServerControlSyntax(const std::vector<Token> &tokens, std::size_t start, std::size_t end,
                            const LanguageOptions &options) {
  const auto word = [&](std::size_t i) -> std::string {
    return i < tokens.size() && tokens[i].range.begin < end && tokens[i].kind == TokenKind::Word
        ? asciiUpper(tokens[i].value) : std::string{};
  };
  for (auto i = start; i < tokens.size() && tokens[i].range.begin < end; ++i) {
    if ((i & 255u) == 0 && options.shouldStop && options.shouldStop()) throw CompilationAborted{};
    const auto keyword = word(i);
    if ((keyword == "CREATE" || keyword == "ALTER") &&
        isRoutineStart({Dialect::SQLServer, options.extension}, tokens, i)) return false;
    if (::quesail::sql::detail::sqlServerControlKeyword(keyword, keyword == "IF" && i > start ? word(i - 1) : "",
        keyword == "IF" || keyword == "BEGIN" ? word(i + 1) : "")) return true;
  }
  return false;
}
namespace {
void shift(std::vector<Diagnostic> &diagnostics, std::size_t offset) {
  for (auto &d : diagnostics) {
    d.range.begin += offset;
    d.range.end += offset;
  }
}
enum MySqlModeHazard : unsigned {
  MySqlQuotedIdentifier = 1u << 0,
  MySqlStringEscape = 1u << 1,
  MySqlConcatOperator = 1u << 2,
  MySqlFunctionSpace = 1u << 3,
  MySqlNotPrecedence = 1u << 4,
  MySqlLexicalHazards = (1u << 5) - 1
};
unsigned mySqlLexicalModes(const LanguageOptions &options) {
  return (options.mysqlAnsiQuotes ? MySqlQuotedIdentifier : 0u) |
      (options.mysqlNoBackslashEscapes ? MySqlStringEscape : 0u) |
      (options.mysqlPipesAsConcat ? MySqlConcatOperator : 0u) |
      (options.mysqlIgnoreSpace ? MySqlFunctionSpace : 0u);
}
unsigned mySqlLexicalModes(std::string_view text) {
  unsigned flags = 0;
  do {
    constexpr std::string_view spacing = " \t\r\n";
    const auto separator = text.find(',');
    const auto field = text.substr(0, separator);
    const auto start = field.find_first_not_of(spacing);
    const auto mode = start == std::string_view::npos ? std::string{} :
        asciiUpper(std::string(field.substr(start, field.find_last_not_of(spacing) - start + 1)));
    if (mode == "ANSI_QUOTES") flags |= MySqlQuotedIdentifier;
    else if (mode == "PIPES_AS_CONCAT") flags |= MySqlConcatOperator;
    else if (mode == "NO_BACKSLASH_ESCAPES") flags |= MySqlStringEscape;
    else if (mode == "IGNORE_SPACE") flags |= MySqlFunctionSpace;
    else if (mode == "HIGH_NOT_PRECEDENCE") flags |= MySqlNotPrecedence;
    else if (mode == "ANSI" || mode == "DB2" || mode == "MAXDB" || mode == "MSSQL" ||
             mode == "ORACLE" || mode == "POSTGRESQL")
      flags |= MySqlQuotedIdentifier | MySqlConcatOperator | MySqlFunctionSpace;
    if (separator == std::string_view::npos) break;
    text.remove_prefix(separator + 1);
  } while (!text.empty());
  return flags;
}
struct ScriptLexicalHazards {
  unsigned mySql = 0;
  bool postgresEscapes = false;

  void observe(const ModelStatement &statement, const LanguageOptions &options) {
    if (const auto &targets = statement.mysqlSetTargets) {
      for (std::size_t i = 0; i < targets->size(); ++i) {
        const auto &target = targets->at(i);
        if (target.kind == MySqlSetTargetKind::UserVariable || target.name.size() != 1 ||
            asciiUpper(target.name.front()) != "SQL_MODE" ||
            (target.scope != MySqlSetScope::Implicit && target.scope != MySqlSetScope::Session)) continue;
        const auto value = statement.arguments.at(i);
        const auto *expression = value ? &statement.expressions.at(value) : nullptr;
        mySql |= expression && expression->kind == ExprKind::String
            ? mySqlLexicalModes(expression->value) ^ mySqlLexicalModes(options) : MySqlLexicalHazards;
      }
    }
    if (const auto &setting = statement.postgresRuntimeSetting) {
      if (setting->action == PgSettingAction::Show || (options.postgresMajor && options.postgresAtLeast(19))) return;
      if (setting->system) {
        // A reload can activate pending configuration from outside this script.
        postgresEscapes |= setting->system->reload.has_value();
        return;
      }
      if (setting->form == PgSettingForm::All) {
        postgresEscapes = true;
        return;
      }
      if (setting->parameter.size() != 1 || setting->parameter.front() != "standard_conforming_strings") return;
      const auto enabled = setting->values.size() == 1 ? asciiUpper(setting->values.front().value) : std::string{};
      postgresEscapes |= enabled != "ON" && enabled != "TRUE" && enabled != "YES" && enabled != "1";
    }
  }

  std::optional<SourceRange> firstSensitiveToken(const std::vector<Token> &tokens, std::size_t start,
                                                std::size_t end, std::string_view sql, bool routine) const {
    if (!mySql && !postgresEscapes) return {};
    for (std::size_t i = start; i < tokens.size() && tokens[i].range.begin < end; ++i) {
      const auto &token = tokens[i];
      const auto raw = sql.substr(token.range.begin, token.range.end - token.range.begin);
      if (raw.empty()) continue;
      if (postgresEscapes && token.kind == TokenKind::String && (raw.front() == '\'' || routine) &&
          raw.find('\\') != std::string_view::npos) return token.range;
      if ((mySql & MySqlQuotedIdentifier) && (token.kind == TokenKind::Identifier || token.kind == TokenKind::String) &&
          raw.front() == '"') return token.range;
      if ((mySql & MySqlStringEscape) && token.kind == TokenKind::String && raw.find('\\') != std::string_view::npos)
        return token.range;
      if ((mySql & MySqlConcatOperator) && token.kind == TokenKind::Symbol && raw == "||") return token.range;
      if ((mySql & MySqlNotPrecedence) && token.kind == TokenKind::Word && asciiUpper(token.value) == "NOT") return token.range;
      if ((mySql & MySqlFunctionSpace) && token.kind == TokenKind::Word && i + 1 < tokens.size() &&
          tokens[i + 1].kind == TokenKind::Symbol && tokens[i + 1].value == "(" && token.range.end < tokens[i + 1].range.begin)
        return token.range;
    }
    return {};
  }
};
std::string mysqlClientDefinition(std::string sql) {
  while(!sql.empty() && (sql.back()=='\n' || sql.back()==' '))sql.pop_back();
  if(!sql.empty() && sql.back()==';')sql.pop_back();
  std::string delimiter="$$";
  while(sql.find(delimiter)!=std::string::npos)delimiter+='$';
  return "DELIMITER "+delimiter+"\n"+sql+delimiter+"\nDELIMITER ;";
}

std::string firebirdClientDefinition(std::string sql) {
  while (!sql.empty() && std::isspace(static_cast<unsigned char>(sql.back()))) sql.pop_back();
  std::string delimiter = "^";
  for (std::size_t serial = 0; sql.find(delimiter) != std::string::npos; ++serial)
    delimiter = "^nvd" + std::to_string(serial) + "^";
  return "SET TERM " + delimiter + ";\n" + sql + delimiter + "\nSET TERM ;" + delimiter;
}

std::string normalizeFirebirdScript(Compilation &c, const std::string &source,
                                    std::vector<Diagnostic> &errors,
                                    std::vector<std::size_t> *separators,
                                    std::vector<FirebirdClientToken> *clientTokens) {
  std::string result = source;
  std::string_view delimiter = ";";
  bool boundary = true;
  std::size_t token = 0, nextPoll = 0;
  const auto mask = [&](std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i)
      if (result[i] != '\n' && result[i] != '\r') result[i] = ' ';
  };
  const auto keyword = [&](std::size_t i, std::string_view word) {
    return c.tokens[i].kind == TokenKind::Word && asciiUpper(c.tokens[i].value) == word;
  };
  for (std::size_t i = 0; i < source.size();) {
    if (i >= nextPoll) {
      try {
        checkStop(c);
      } catch (const CompilationAborted &) {
        errors = c.diagnostics;
        return {};
      }
      nextPoll = i + 1024;
    }
    while (c.tokens[token].range.end <= i) ++token;
    const auto &current = c.tokens[token];
    if (current.range.begin == i) {
      if (current.kind == TokenKind::Comment || current.kind == TokenKind::Identifier ||
          current.kind == TokenKind::String) {
        if (current.kind != TokenKind::Comment) boundary = false;
        i = current.range.end;
        continue;
      }
      if (boundary && keyword(token, "SET") && keyword(token + 1, "TERM")) {
        const auto directive = ::quesail::sql::detail::readFirebirdTerminator(source, c.tokens[token + 1].range.end, delimiter);
        if (directive.error != ::quesail::sql::detail::FirebirdTerminatorError::None) {
          issue(errors, {i, directive.end ? directive.end : c.tokens[token + 1].range.end},
                directive.end ? "invalid Firebird SET TERM delimiter" : "Firebird SET TERM requires the current delimiter");
          return {};
        }
        mask(i, directive.end);
        if (clientTokens) clientTokens->push_back({{i, directive.end}, true});
        i = directive.end;
        delimiter = directive.next;
        continue;
      }
    }
    if (source.compare(i, delimiter.size(), delimiter) == 0) {
      if (delimiter != ";") {
        mask(i, i + delimiter.size());
        result[i] = ';';
        if (separators) separators->push_back(i);
        if (clientTokens) clientTokens->push_back({{i, i + delimiter.size()}, false});
      }
      i += delimiter.size();
      boundary = true;
    } else {
      if (!std::isspace(static_cast<unsigned char>(source[i]))) boundary = false;
      ++i;
    }
  }
  return result;
}
} // namespace
std::string normalizeConversionScript(Dialect dialect,
                                      const std::string &source,
                                      LanguageOptions options,
                                      std::vector<Diagnostic> &errors,
                                      std::vector<std::size_t> *clientSeparators,
                                      std::vector<FirebirdClientToken> *firebirdTokens,
                                      std::optional<std::size_t> *unfinishedIdentifier) {
  if (unfinishedIdentifier) unfinishedIdentifier->reset();
  if (source.size() > options.limits.sourceBytes) {
    issue(errors, {}, "source byte limit exceeded");
    return {};
  }
  Compilation c(dialect, source, options, "<script>");
  try {
    // Report the lexical boundary to the editor without relaxing the
    // normalizer's failure contract for any consumer.
    const auto open = lex(c, true, true);
    if (unfinishedIdentifier) *unfinishedIdentifier = open;
  } catch (const CompilationAborted &) {
    errors = c.diagnostics;
    return {};
  }
  if (!c.diagnostics.empty()) {
    errors = c.diagnostics;
    return {};
  }
  // ClickHouse shares the MySQL compiler family but not mysql client commands.
  if (options.extension == SqlExtension::ClickHouse) return source;
  if (dialect == Dialect::Firebird)
    return normalizeFirebirdScript(c, source, errors, clientSeparators, firebirdTokens);
  std::vector<SourceRange> opaque;
  for (const auto &t : c.tokens)
    if (protectsClientDelimiter(dialect, t))
      opaque.push_back(t.range);
  auto protectedAt = [&](std::size_t i) {
    auto it = std::upper_bound(
        opaque.begin(), opaque.end(), i,
        [](auto at, const auto &range) { return at < range.begin; });
    return it != opaque.begin() && i < (--it)->end;
  };
  std::string result = source, delimiter = ";";
  for (auto line = ::quesail::sql::detail::sqlTextStart(source); line < source.size();) {
    auto end = dialect == Dialect::SQLServer || dialect == Dialect::Oracle || mysqlFamily(dialect)
                   ? ::quesail::sql::detail::clientLineEnd(source, line) : source.find('\n', line);
    if (end == std::string::npos)
      end = source.size();
    auto begin = line;
    while (begin < end && (source[begin] == ' ' || source[begin] == '\t' ||
                           source[begin] == '\r'))
      ++begin;
    auto last = end;
    while (last > begin &&
           (source[last - 1] == ' ' || source[last - 1] == '\t' ||
            source[last - 1] == '\r'))
      --last;
    const auto text = source.substr(begin, last - begin), up = asciiUpper(text);
    bool directive = false;
    if (!protectedAt(begin) && mysqlFamily(dialect) && up.size() > 9 &&
        up.compare(0, 9, "DELIMITER") == 0 &&
        (up[9] == ' ' || up[9] == '\t' || ::quesail::sql::detail::compactMySqlReset(text, delimiter))) {
      delimiter = text.substr(9);
      auto start = delimiter.find_first_not_of(" \t");
      delimiter = start == std::string::npos ? "" : delimiter.substr(start);
      if (!::quesail::sql::detail::supportedMySqlDelimiter(delimiter)) {
        issue(errors, {begin, last}, "unsupported client delimiter");
        return {};
      }
      directive = true;
    }
    using ::quesail::sql::detail::GoLine;
    const auto batchLine = dialect == Dialect::SQLServer && !protectedAt(begin)
        ? ::quesail::sql::detail::classifyGoLine(text) : GoLine::Other;
    const bool go = batchLine == GoLine::Separator;
    if (go) directive = true;
    if (batchLine == GoLine::Unsupported) {
      issue(errors, {begin, last},
            "unsupported GO arguments; split the batch "
            "explicitly");
      return {};
    }
    const bool slash = dialect == Dialect::Oracle && !text.empty() && text.front() == '/' &&
        !protectedAt(begin) && [&] {
          auto token = std::lower_bound(c.tokens.begin(), c.tokens.end(), begin,
              [](const Token &t, auto at) { return t.range.begin < at; });
          while (token != c.tokens.begin() && (token - 1)->kind == TokenKind::Comment) --token;
          return ::quesail::sql::detail::oracleSlashLine(text,
              token != c.tokens.begin() && statementSeparator(*(token - 1)));
        }();
    if (slash) directive = true;
    if (directive) {
      if (clientSeparators && go)
        clientSeparators->push_back(begin);
      for (auto i = begin; i < end; ++i)
        result[i] = ' ';
      if (go || slash)
        result[begin] = ';';
    } else if (mysqlFamily(dialect) && delimiter == ";") {
      for (auto pos = begin; pos < end; ++pos) {
        if (source[pos] != '\\') continue;
        const auto width = ::quesail::sql::detail::mySqlGoWidth(source, pos);
        if (!width || protectedAt(pos)) continue;
        if (clientSeparators) clientSeparators->push_back(pos);
        result[pos] = ';';
        std::fill_n(result.begin() + pos + 1, width - 1, ' ');
        break;
      }
    } else if (mysqlFamily(dialect) && delimiter != ";") {
      for (auto i = begin; i < end;) {
        if (!protectedAt(i) &&
            source.compare(i, delimiter.size(), delimiter) == 0) {
          if (clientSeparators)
            clientSeparators->push_back(i);
          result[i] = ';';
          for (std::size_t j = 1; j < delimiter.size(); ++j)
            result[i + j] = ' ';
          i += delimiter.size();
        } else
          ++i;
      }
    }
    line = end < source.size() ? end + 1 : end;
  }
  return result;
}
ScriptCheckResult checkSqlScript(Dialect dialect, std::string source,
                                 LanguageOptions options,
                                 const CatalogSnapshot *catalog,
                                 NameResolutionContext names, const ScriptModelVisitor &visitModel) {
  ScriptCheckResult result;
  std::vector<std::size_t> separators;
  auto normalized =
      normalizeConversionScript(dialect, source, options, result.diagnostics, &separators);
  if (!result.diagnostics.empty()) {
    result.complete = false;
    return result;
  }
  Compilation lexed(dialect, normalized, options, "<script>");
  try {
    lex(lexed, true);
  } catch (const CompilationAborted &) {
    result.diagnostics = lexed.diagnostics;
    result.complete = false;
    return result;
  }
  if (!lexed.diagnostics.empty()) {
    result.diagnostics = lexed.diagnostics;
    result.complete = false;
    return result;
  }
  std::vector<Token> tokens;
  for (const auto &t : lexed.tokens)
    if (t.kind != TokenKind::Comment)
      tokens.push_back(t);
  if (dialect == Dialect::Ydb) options.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
  names.configureSqlServerQueryNames(dialect, options);
  setFabricWarehouseNamePolicy(names, options, catalog);
  if (options.extension == SqlExtension::EdbAdvancedServer && !names.edbCompatibility)
    names.edbCompatibility.emplace();
  ScriptContext context(dialect, catalog, names);
  const auto *activeCatalog = &context;
  auto batch = separators.begin();
  std::size_t scannedBatch = 0;
  for (std::size_t i = 0;
       i < tokens.size() && tokens[i].kind != TokenKind::End;) {
    if (statementSeparator(tokens[i])) {
      ++i;
      continue;
    }
    if (options.shouldStop && options.shouldStop()) {
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped, tokens[i].range, "script check stopped"});
      result.complete = false;
      break;
    }
    if (++result.statements > options.limits.statements) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    tokens[i].range,
                                    "script statement limit exceeded"});
      result.complete = false;
      break;
    }
    const auto begin = tokens[i].range.begin;
    if (dialect == Dialect::SQLServer)
      while (batch != separators.end() && *batch < begin) {
        context.sqlServerBatchBoundary();
        ++batch;
      }
    std::size_t end = begin;
    std::vector<Diagnostic> errors;
    const auto recordMacro = [&](const std::optional<OracleSqlMacro> &macro) {
      if (macro) result.oracleSqlMacroAttributes.push_back({macro->origin.begin + begin, macro->origin.end + begin});
    };
    const auto recordReturningModifiers = [&](const ModelProgram &model) {
      for (const auto &query : model.queries)
        for (const auto &expression : query.expressions)
          if (expression.kind == ExprKind::OracleReturningColumn)
            result.oracleReturningModifiers.push_back({begin + expression.origin.begin,
                                                        begin + expression.origin.begin + expression.value.size()});
    };
    const bool routineStart = isRoutineStart(dialect, tokens, i, options);
    bool highGoPackage = false;
    bool controlBatch = false;
    const auto useEnd = dialect == Dialect::SQLServer && begin >= scannedBatch
        ? sqlServerUsePrefixEnd(tokens, i, options) : 0;
    if (!useEnd && dialect == Dialect::SQLServer && begin >= scannedBatch) {
      scannedBatch = batch == separators.end() ? normalized.size() : *batch;
      if (!routineStart) {
        try {
          controlBatch = sqlServerControlSyntax(tokens, i, scannedBatch, options);
        } catch (const CompilationAborted &) {
          result.diagnostics.push_back({DiagnosticCode::Stopped, tokens[i].range, "script check stopped"});
          result.complete = false;
          break;
        }
      }
    }
    if (routineStart || controlBatch) {
      if (controlBatch) ++result.sqlServerControlBatches;
      else ++result.routines;
      auto routine = compileRoutinePrefix(dialect, normalized.substr(begin,
          dialect == Dialect::SQLServer ? scannedBatch - begin : std::string::npos),
                                          options, activeCatalog, context.namesAtStatement(names), controlBatch);
      for (const auto range : routine.sqlServerIdentifiers)
        result.sqlServerRoutineIdentifiers.push_back({begin + range.begin, begin + range.end});
      if (const auto &gauss = routine.ast.gaussProcedure; gauss && routine.ast.origin.end) {
        result.gaussProcedureBoundaries.push_back({begin + gauss->introducer.begin, begin + gauss->introducer.end});
        if (gauss->separator)
          result.gaussProcedureBoundaries.push_back({begin + gauss->separator->begin, begin + gauss->separator->end});
      }
      recordMacro(routine.ast.oracleSqlMacro);
      if (const auto &package = routine.ast.oraclePackageBody)
        for (const auto &declaration : package->declarations)
          if (const auto *member = std::get_if<OraclePackageMember>(&declaration))
            recordMacro(member->oracleSqlMacro);
      if (dialect == Dialect::Oracle) {
        for (const auto &node : routine.ast.nodes)
          if (node.oracleForall && !node.children.empty()) {
            const auto &body = routine.ast.nodes.at(node.children.front());
            result.oracleForallHeaders.push_back({node.origin.begin + begin, body.origin.begin + begin});
          }
        if (options.extension == SqlExtension::None)
          for (const auto &node : routine.model.nodes) recordReturningModifiers(node.code);
      }
      errors = routine.diagnostics;
      highGoPackage = (options.extension == SqlExtension::HighGo ||
                       options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                      routine.ast.oraclePackageBody.has_value();
      shift(routine.runtimeDiagnostics, begin);
      for (auto &warning : routine.runtimeDiagnostics)
        if (result.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
          result.runtimeDiagnostics.push_back(std::move(warning));
      if (routine.ok() && !controlBatch)
        if (auto error = context.observe(routine))
          errors.push_back(*error);
      end = controlBatch ? scannedBatch
                         : (dialect == Dialect::SQLServer
                                ? std::min(scannedBatch, begin + routine.ast.origin.end)
                                : begin + routine.ast.scriptEnd());
      if (!routine.ok() && end <= begin) {
        shift(errors, begin);
        result.diagnostics.insert(result.diagnostics.end(), errors.begin(),
                                  errors.end());
        result.complete = false;
        break;
      }
    } else {
      end = useEnd ? useEnd : scriptStatementEnd({dialect, options.extension}, tokens, i, normalized.size(),
                               batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch},
                               options.postgresPackages);
      auto c = compile(dialect, normalized.substr(begin, end - begin), options,
                       activeCatalog, context.namesAtStatement(names));
      if (dialect == Dialect::Oracle && options.extension == SqlExtension::None) recordReturningModifiers(c->model);
      for (const auto &statement : c->statements)
        if (const auto &package = statement.package) {
          highGoPackage |= (options.extension == SqlExtension::HighGo ||
                            options.extension == SqlExtension::OpenGauss || options.postgresPackages) &&
                           !package->drop;
          for (const auto &member : package->declarations)
            recordMacro(member.oracleSqlMacro);
        }
      errors = c->diagnostics;
      if (dialect == Dialect::SQLServer && c->statements.size() > 1) {
        result.statements += c->statements.size() - 1;
        if (result.statements > options.limits.statements) {
          errors.push_back({DiagnosticCode::ResourceLimit, {}, "script statement limit exceeded"});
          result.complete = false;
        }
      }
      if (c->ok()) {
        std::vector<Diagnostic> warnings;
        checkStatementSqlLiterals(*c, warnings, activeCatalog);
        shift(warnings, begin);
        for (auto &warning : warnings)
          if (result.runtimeDiagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
            result.runtimeDiagnostics.push_back(std::move(warning));
        for (auto root : c->model.roots)
          if (auto error = context.observe(c->model, root))
            errors.push_back(*error);
        if (visitModel && errors.empty()) visitModel(c->model, begin);
      } else {
        const auto word = asciiUpper(tokens[i].value);
        if (dialect == Dialect::Pinot) context.endPinotRequest();
        else if ((dialect == Dialect::SQLServer && word == "DECLARE") ||
            word == "SET" || word == "USE" || word == "DO" || word == "BEGIN" ||
            word == "START" || word == "COMMIT" || word == "ROLLBACK" ||
            word == "SAVEPOINT" || word == "RELEASE" || word == "DISCARD")
          context.invalidate();
      }
    }
    shift(errors, begin);
    result.diagnostics.insert(result.diagnostics.end(), errors.begin(),
                              errors.end());
    result.metadataUsed |= catalog && catalog->current();
    while (i < tokens.size() && tokens[i].range.begin < end)
      ++i;
    if (highGoPackage && i < tokens.size() && tokens[i].kind == TokenKind::Symbol && tokens[i].value == "/") {
      const auto slash = tokens[i].range.begin;
      const auto line = normalized.find_last_of("\r\n", slash - 1);
      const auto lineStart = line == std::string::npos ? 0 : line + 1;
      const auto tail = ::quesail::sql::detail::clientLineEnd(normalized, slash);
      if (normalized.find_first_not_of(" \t", lineStart) == slash &&
          ::quesail::sql::detail::oracleSlashLine(std::string_view(normalized).substr(slash, tail - slash), true))
        ++i;
    }
    if (end <= begin) {
      result.complete = false;
      break;
    }
    if (!result.complete) break;
    if (result.diagnostics.size() >= options.limits.diagnostics) {
      result.diagnostics.resize(
          std::max<std::size_t>(1, options.limits.diagnostics));
      result.complete = false;
      break;
    }
  }
  return result;
}

static bool portableIntegerValues(const ModelStatement &query) {
  if (query.rows.empty() || query.rows.front().empty() || query.limit || query.offset ||
      !query.orderBy.empty() || !query.ctes.empty()) return false;
  std::vector<bool> typed(query.rows.front().size());
  for (const auto &row : query.rows) {
    if (row.size() != typed.size()) return false;
    for (std::size_t i = 0; i < row.size(); ++i) {
      const auto *cell = &query.expressions.at(row[i]);
      if (cell->kind == ExprKind::Null) continue;
      if (cell->kind == ExprKind::Unary && cell->operands.size() == 1 &&
          (cell->value == "+" || cell->value == "-"))
        cell = &query.expressions.at(cell->operands.front());
      if (cell->kind != ExprKind::Number || cell->value.empty() || cell->value.size() > 9 ||
          cell->value.find_first_not_of("0123456789") != std::string::npos) return false;
      typed[i] = true;
    }
  }
  return std::all_of(typed.begin(), typed.end(), [](bool known) { return known; });
}
static bool seriesIntegerType(const SqlType &type) {
  return type.family == TypeFamily::Integer && (type.bits == 32 || type.bits == 64) &&
      type.unsignedInteger == false && !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty();
}
static bool seriesIntegerArgument(const ModelStatement &query, ExprId id, Dialect source, int bits,
                                  std::optional<std::int64_t> &value) {
  const auto &expression = query.expressions.at(id);
  if (expression.kind == ExprKind::Cast && expression.value.empty() && expression.castType && expression.operands.size() == 1) {
    const auto resolved = resolveDeclaredType(*expression.castType, source, TypeUse::Cast);
    if (!resolved.error.empty() || !seriesIntegerType(resolved.type)) return false;
    bits = std::min(bits, *resolved.type.bits);
    id = expression.operands.front();
  }
  if (query.expressions.at(id).kind == ExprKind::Null) {
    value.reset();
    return true;
  }
  value = exactSignedIntegerLiteral(query, id, false);
  return value && (bits == 64 || (*value >= std::numeric_limits<std::int32_t>::min() &&
                                 *value <= std::numeric_limits<std::int32_t>::max()));
}
static bool resolveIntegerSeries(ModelProgram &model, ModelStatement &query, ModelTable &table,
                                 const LanguageOptions &targetLanguage, std::set<QueryId> &functionBodies,
                                 std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  if (!table.definition || table.definition->columns.size() != 1 || table.sourceLateralKeyword ||
      table.ordinalityColumn || table.pivot || table.unpivot || table.sampling || !table.sqlServerHints.empty()) return false;
  const auto source = model.sourceDialect;
  const bool postgres = source == Dialect::PostgreSQL;
  const ModelStatement *arguments = &query;
  const std::vector<ExprId> *operands = nullptr;
  const SqlType *type = nullptr;
  auto origin = table.sourceNameOrigin;
  if (postgres) {
    if (table.postgresFunction != PostgresRowFunction::GenerateSeries || !table.query) return false;
    arguments = &model.at(table.query - 1);
    if (arguments->projections.size() != 1) return false;
    const auto &call = arguments->expressions.at(arguments->projections.front().expression);
    if (call.kind != ExprKind::Call || (call.routineResolved && call.extraOrEmpty().routineSchema != "pg_catalog")) return false;
    if (call.name.size() == 1) {
      if (query.context.postgresSearchPathUnknown) return false;
      if (const auto &path = query.context.postgresSearchPath) {
        const auto catalog = std::find_if(path->begin(), path->end(), [](const auto &entry) {
          return entry.name == "pg_catalog";
        });
        if (catalog != path->begin() && catalog != path->end()) return false;
      }
    } else if (call.name.size() != 2 || call.name.front() != "pg_catalog") return false;
    origin = call.origin;
    operands = &call.operands;
    type = &model.types.get(call.sqlType);
  } else {
    if (!table.sqlServerFunction || table.sqlServerFunction->kind != SqlServerRowFunction::GenerateSeries) return false;
    operands = &table.sqlServerFunction->arguments;
    type = table.definition->columns.front().sqlType.get();
  }
  if (!type || !seriesIntegerType(*type) || operands->size() < 2 || operands->size() > 3) return false;
  ModelIntegerSeries series;
  series.bits = *type->bits;
  if (!seriesIntegerArgument(*arguments, operands->at(0), source, series.bits, series.start) ||
      !seriesIntegerArgument(*arguments, operands->at(1), source, series.bits, series.stop)) return false;
  if (operands->size() == 3) {
    if (!seriesIntegerArgument(*arguments, operands->at(2), source, series.bits, series.step) || series.step == 0)
      return false;
  } else {
    series.step = !postgres && series.start && series.stop && *series.start > *series.stop ? -1 : 1;
  }
  if (postgres && featureStatus(Dialect::SQLServer, targetLanguage, SqlFeature::SqlServerGenerateSeries) != FeatureStatus::Available) {
    errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                      "target GENERATE_SERIES requires SQL Server 2022 and database compatibility level 160"});
    return false;
  }
  if (table.alias.empty()) table.alias = table.name.back();
  table.integerSeries = std::move(series);
  if (postgres) functionBodies.insert(table.query);
  const auto before = postgres ? "PostgreSQL generate_series" : "SQL Server GENERATE_SERIES";
  auto after = std::string(postgres ? "GENERATE_SERIES" : "pg_catalog.generate_series") +
               (operands->size() == 2 ? " with explicit step " + std::to_string(*table.integerSeries->step)
                                     : " with the source step") +
               " and " + (table.integerSeries->bits == 64 ? "BIGINT" : "INTEGER") + " arguments";
  change(ConversionChangeKind::IntegerSeries, origin, before, std::move(after));
  return true;
}
static bool portableCountOperand(const ModelStatement &query, const SqlType &type,
                                 const ModelExpression &value) {
  if (value.kind==ExprKind::Null) return true;
  if (value.kind!=ExprKind::Name || value.name.empty() || value.localSymbol ||
      value.outputColumn || !value.extraOrEmpty().coalescedBindings.empty() ||
      type.arrayDimensions || !type.opaqueName.empty())return false;
  // A bare range variable can denote the whole composite row in PostgreSQL.
  if(!value.binding && value.name.size()==1)
    for(const auto& table:query.tables)
      if(table.alias==value.name.front() || (table.alias.empty() && !table.name.empty() &&
         table.name.back()==value.name.front()))return false;
  return type.family==TypeFamily::Unknown || type.family==TypeFamily::Integer ||
         type.family==TypeFamily::String || type.family==TypeFamily::Decimal;
}
static bool portableCountPredicate(const ModelProgram &program,const ModelStatement &query,ExprId root) {
  std::vector<ExprId> pending{root};
  for (std::size_t count=0;!pending.empty();++count) {
    if(count>=32 || pending.size()>32)return false;
    const auto &e=query.expressions.at(pending.back());
    pending.pop_back();
    if(e.type!=ValueType::Boolean)return false;
    if(e.kind==ExprKind::IsNull && e.operands.size()==1) {
      const auto &value=query.expressions.at(e.operands.front());
      if(!portableCountOperand(query,program.types.get(value.sqlType),value) &&
         !exactSignedIntegerLiteral(query,e.operands.front(),false))return false;
      continue;
    }
    if(e.kind==ExprKind::Unary && e.value=="NOT" && e.operands.size()==1) {
      pending.push_back(e.operands.front());
      continue;
    }
    if(e.kind!=ExprKind::Binary || e.operands.size()!=2)return false;
    if(e.value=="AND" || e.value=="OR") {
      pending.insert(pending.end(), e.operands.begin(),e.operands.end());
      continue;
    }
    if(e.value!="=" && e.value!="<>" && e.value!=">" && e.value!="<" &&
       e.value!=">=" && e.value!="<=")return false;
    for(const auto id:e.operands) {
      if(exactSignedIntegerLiteral(query,id,false))continue;
      const auto &value=query.expressions.at(id);
      const auto &type=program.types.get(value.sqlType);
      if(value.kind!=ExprKind::Name || !value.binding || !type.bits ||
         type.family!=TypeFamily::Integer || type.unsignedInteger!=false ||
         !portableCountOperand(query,type,value))return false;
    }
  }
  return true;
}
static bool portableWindowNumber(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty()) return false;
  if (type.family == TypeFamily::Integer)
    return type.bits && *type.bits > 0 && *type.bits <= 64 && type.unsignedInteger == false;
  return (type.family == TypeFamily::Decimal || type.family == TypeFamily::Numeric) &&
         type.precision && *type.precision >= 1 && *type.precision <= 38 && type.scale &&
         *type.scale >= 0 && *type.scale <= *type.precision;
}

static bool portableWindowDefault(const ModelStatement &q, ExprId value, const SqlType &domain) {
  if (q.expressions.at(value).kind == ExprKind::Null) return true;
  const auto integer = exactSignedIntegerLiteral(q, value, false);
  if (!integer) return false;
  if (domain.family == TypeFamily::Integer && domain.bits) {
    if (*domain.bits == 64) return true;
    const auto bound = std::int64_t{1} << (*domain.bits - 1);
    return *integer >= -bound && *integer < bound;
  }
  const auto digits = *domain.precision - *domain.scale;
  auto text = std::to_string(*integer);
  return *integer == 0 || std::size_t(digits) >= text.size() - std::size_t(text.front() == '-');
}

static const char *windowTransferRefusal(const ModelProgram &program, const ModelStatement &q,
                                        const ModelExpression &window, Dialect target) {
  const auto &spec = *window.extraOrEmpty().window;
  const auto &call = q.expressions.at(window.operands.front());
  const auto builtin = builtinOperator(program.sourceDialect, call.name, call.nameQuoted, call.operands.size());
  const auto targetRoutine = builtin ? builtinOperator(target, {builtin->name}, {false}, call.operands.size())
                                    : std::nullopt;
  if (!builtin || !targetRoutine || call.kind != ExprKind::Call || call.distinct ||
      builtin->kind != RoutineKind::Window || targetRoutine->kind != RoutineKind::Window ||
      !windowSupportsNullTreatment(program.sourceDialect, builtin->name) ||
      !windowSupportsNullTreatment(target, targetRoutine->name) ||
      (call.routineResolved && (program.sourceDialect != Dialect::PostgreSQL ||
        call.routineKind != RoutineKind::Window || call.extraOrEmpty().routineSchema != "pg_catalog")))
    return "the source routine must resolve to a navigation function available in both engines";
  if (call.operands.size() < builtin->minArguments || call.operands.size() > builtin->maxArguments)
    return "window routine argument count differs between engines";
  const auto &valueType = program.types.get(q.expressions.at(call.operands.front()).sqlType);
  if (!portableWindowNumber(valueType))
    return "the window value needs a known signed integer or bounded exact numeric type";
  const auto keysEnd = 1 + spec.partitions + spec.ordering.size();
  if (spec.ordering.empty() || keysEnd > window.operands.size())
    return "the converted navigation window requires an explicit ORDER BY";
  for (std::size_t i = 1; i < keysEnd; ++i)
    if (!portableWindowNumber(program.types.get(q.expressions.at(window.operands[i]).sqlType)))
      return "window partition and order keys need verified numeric comparison semantics";
  const bool offset = builtin->name == "LAG" || builtin->name == "LEAD";
  if (offset && (!spec.frameUnit.empty() || keysEnd != window.operands.size()))
    return "LAG and LEAD need the default frame for Oracle/PostgreSQL conversion";
  if (!offset && spec.frameUnit != "ROWS")
    return "the navigation window needs a ROWS frame to preserve peer and frame behavior";
  if (spec.exclusion != WindowExclusion::None && spec.exclusion != WindowExclusion::NoOthers)
    return "window frame exclusions need a separate target mapping";
  for (std::size_t i = keysEnd; i < window.operands.size(); ++i) {
    const auto bound = exactSignedIntegerLiteral(q, window.operands[i], false);
    if (!bound || *bound < 0 || *bound > 2147483647)
      return "window frame bounds need verified nonnegative integer literals";
  }
  if (call.operands.size() > 1) {
    const auto distance = exactSignedIntegerLiteral(q, call.operands[1], false);
    const auto minimum = offset && (!window.extraOrEmpty().windowNullTreatment ||
        window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Respect) ? 0 : 1;
    if (!distance || *distance < minimum || *distance > 2147483647)
      return "the offset or frame position must be an integer literal accepted by both engines";
  }
  if (call.operands.size() == 3 && !portableWindowDefault(q, call.operands[2], valueType))
    return "the LAG/LEAD default must be NULL or an integer literal within the value domain";
  return nullptr;
}

static bool hasTotalWindowOrder(const ModelStatement &q, const ModelExpression &window) {
  if (q.kind != StatementKind::Select || q.tables.size() != 1 || !q.from ||
      !q.groupBy.empty() || !q.groupingSets.empty() || q.setOperation)
    return false;
  const auto &leaf = q.relations.at(q.from - 1);
  const auto &table = q.tables.front();
  if (leaf.left || leaf.right || leaf.table != 0 || table.pseudo || table.query ||
      !table.definition || table.definition->kind != ObjectKind::Table ||
      !table.definition->complete || !table.definition->primaryKeyKnown ||
      table.definition->primaryKey.empty())
    return false;
  const auto &definition = *table.definition;
  const auto &spec = *window.extraOrEmpty().window;
  std::set<std::string_view> orderedColumns;
  for (std::size_t i = 0; i < spec.ordering.size(); ++i) {
    const auto &key = q.expressions.at(window.operands.at(1 + spec.partitions + i));
    if (key.kind != ExprKind::Name || !key.binding || key.binding->scope != q.id ||
        key.binding->table != 0 || key.binding->column >= definition.columns.size())
      return false;
    orderedColumns.insert(definition.columns[key.binding->column].name);
  }
  return std::all_of(definition.primaryKey.begin(), definition.primaryKey.end(), [&](const auto &key) {
    return orderedColumns.count(key) != 0;
  });
}

static WindowBound reversedWindowBound(WindowBound bound) {
  switch (bound) {
  case WindowBound::UnboundedPreceding: return WindowBound::UnboundedFollowing;
  case WindowBound::Preceding: return WindowBound::Following;
  case WindowBound::None: case WindowBound::CurrentRow: return WindowBound::CurrentRow;
  case WindowBound::Following: return WindowBound::Preceding;
  case WindowBound::UnboundedFollowing: return WindowBound::UnboundedPreceding;
  }
  return bound;
}

static void reverseWindowFrame(ModelExpression &window) {
  auto &spec = *window.extraMut().window;
  for (auto &key : spec.ordering) {
    key.descending = !key.descending;
    key.explicitAscending = !key.descending;
    if (!key.nulls.empty()) key.nulls = key.nulls == "FIRST" ? "LAST" : "FIRST";
  }
  const auto start = reversedWindowBound(spec.between ? spec.end : WindowBound::CurrentRow);
  spec.end = reversedWindowBound(spec.start);
  spec.start = start;
  spec.between = true;
  // Offsets appear after the partition and order keys in start/end order.
  const auto offsetStart = window.operands.begin() + 1 + spec.partitions + spec.ordering.size();
  std::reverse(offsetStart, window.operands.end());
}

static bool nativeNullSafePredicate(Dialect dialect) {
  return mysqlFamily(dialect) || dialect == Dialect::PostgreSQL || dialect == Dialect::SQLite ||
         dialect == Dialect::SQLServer || dialect == Dialect::H2 || dialect == Dialect::Trino ||
         dialect == Dialect::Firebird;
}
static std::vector<bool> predicateSites(const ModelStatement &q) {
  std::vector<bool> sites(q.expressions.size());
  std::vector<ExprId> work{q.where, q.having};
  for (const auto &relation : q.relations) work.push_back(relation.condition);
  for (const auto &e : q.expressions)
    if (e.kind == ExprKind::Case && e.value == "searched")
      for (std::size_t i = 0; i + 2 < e.operands.size(); i += 2) work.push_back(e.operands[i]);
  while (!work.empty()) {
    const auto id = work.back();
    work.pop_back();
    if (!id || sites.at(id)) continue;
    sites[id] = true;
    const auto &e = q.expressions.at(id);
    if ((e.kind == ExprKind::Binary && (e.value == "AND" || e.value == "OR")) ||
        (e.kind == ExprKind::Unary && e.value == "NOT"))
      work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
  return sites;
}
static bool exactNullSafeOperand(const ModelProgram &model, const ModelStatement &q,
                                 ExprId id, Dialect target, bool repeatable = false) {
  const auto &e = q.expressions.at(id);
  if (e.kind == ExprKind::Null || exactSignedIntegerLiteral(q, id, false)) return true;
  if (model.sourceDialect == Dialect::SQLite || target == Dialect::SQLite) return false;
  const auto &type = model.types.get(e.sqlType);
  if (type.family != TypeFamily::Integer || type.unsignedInteger != false ||
      !type.bits || *type.bits <= 0 || *type.bits > 64 || type.arrayDimensions ||
      type.sqliteAffinity || !type.opaqueName.empty())
    return false;
  if (e.kind == ExprKind::Name)
    return e.binding && !e.localSymbol && !e.outputColumn && e.extraOrEmpty().coalescedBindings.empty();
  return e.kind == ExprKind::Cast && exactIntegerCast(model, q, e, type, type) &&
         (!repeatable || exactNullSafeOperand(model, q, e.operands.front(), target, true));
}
// The two databases agree on spelling, but not on the result domain.
// MySQL can evaluate the first NULLIF operand twice and uses its original
// type. PostgreSQL may promote it to satisfy the selected equality operator.
static bool mysqlNullIfPortable(const ModelProgram &model, const ModelStatement &q,
                                const ModelExpression &call) {
  if (call.operands.size() != 2) return false;
  const auto a = call.operands.front(), b = call.operands.back();
  if (q.expressions.at(a).kind == ExprKind::Null) return false;
  const auto firstDecimal = mySqlDecimalLiteral(q, a);
  if (!firstDecimal && !exactNullSafeOperand(model, q, a, Dialect::PostgreSQL, true)) return false;
  return exactNullSafeOperand(model, q, b, Dialect::PostgreSQL, true) ||
         (firstDecimal && mySqlDecimalLiteral(q, b));
}

// In the reverse direction MySQL can read the first expression twice.
// Do not expand a PostgreSQL expression with side effects or let the
// target silently select a different collation or numeric result type.
static bool postgresNullIfToMySql(const ModelProgram &model, const ModelStatement &q,
                                  const ModelExpression &call) {
  if (call.operands.size() != 2) return false;
  const auto left = call.operands.front(), right = call.operands.back();
  if (q.expressions.at(left).kind == ExprKind::Null) return false;
  if (const auto a = mySqlDecimalLiteral(q, left)) {
    const auto b = mySqlDecimalLiteral(q, right);
    return q.expressions.at(right).kind == ExprKind::Null || (b && a->scale == b->scale);
  }
  return exactNullSafeOperand(model, q, left, Dialect::MySQL, true) &&
         exactNullSafeOperand(model, q, right, Dialect::MySQL, true);
}

static bool mysqlResultScalePortable(const ModelProgram &model, const ModelStatement &q,
                                     const std::vector<ExprId> &results) {
  bool typed = false, decimal = false, unknownScale = false;
  std::optional<int> scale;
  for (const auto id : results) {
    const auto &arm = q.expressions.at(id);
    if (arm.kind == ExprKind::Null) continue;
    typed = true;
    const auto &type = model.types.get(arm.sqlType);
    decimal |= type.family == TypeFamily::Decimal;
    const auto current = type.family == TypeFamily::Integer ? std::optional<int>{0} : type.scale;
    if (!current) unknownScale = true;
    else if (scale && *scale != *current) unknownScale = true;
    else scale = current;
  }
  return typed && !(decimal && unknownScale);
}

template <typename ExactOperand>
static bool exactNumericPredicate(const ModelExpression &test, const ExactOperand &exact) {
  if (test.kind == ExprKind::IsNull && test.operands.size() == 1)
    return exact(test.operands.front());
  if (test.kind != ExprKind::Binary || test.operands.size() != 2) return false;
  const auto &op = test.value;
  return (op == "=" || op == "<>" || op == "!=" || op == "<" || op == ">" ||
          op == "<=" || op == ">=" || nullComparison(op) != NullComparison::None) &&
         exact(test.operands[0]) && exact(test.operands[1]);
}

static bool oracleExactNumericOperand(const ModelProgram &model, const ModelStatement &q, ExprId operand) {
  const auto &e = q.expressions.at(operand);
  if (e.kind == ExprKind::Name && e.binding && !e.localSymbol && !e.outputColumn &&
      e.extraOrEmpty().coalescedBindings.empty()) {
    // Bound NUMBER(p,s) is comparable as PostgreSQL NUMERIC without
    // rounding. Do not assume a target scale for unconstrained NUMBER.
    const auto &type = model.types.get(e.sqlType);
    if (type.family == TypeFamily::Decimal && type.precision && type.scale &&
        *type.precision >= 1 && *type.precision <= 38 && *type.scale >= 0 &&
        *type.scale <= *type.precision && type.opaqueName.empty() &&
        !type.arrayDimensions && !type.structured && type.flavor.empty()) return true;
  }
  if (exactNullSafeOperand(model, q, operand, Dialect::PostgreSQL, true)) return true;
  const auto &literal = e.kind == ExprKind::Unary && (e.value == "-" || e.value == "+") &&
      e.operands.size() == 1 ? q.expressions.at(e.operands.front()) : e;
  if (literal.kind != ExprKind::Number) return false;
  const auto &text = literal.value;
  if (text.empty() || text.size() > 39 || text.find_first_not_of("0123456789.") != std::string::npos)
    return false;
  const auto dot = text.find('.');
  return dot == std::string::npos ? text.size() <= 38 :
      text.size() > 1 && text.find('.', dot + 1) == std::string::npos;
}

// PostgreSQL can apply a leading minus to only the day component,
// depending on IntervalStyle. Spell each component with its own sign.
// Never convert calendar months to days or a civil day to 24 hours.
static bool lowerQualifiedInterval(DialectProfile profile, ModelExpression &expression, const ConversionChanges &change) {
  const auto value = exactQualifiedInterval(profile, expression);
  if (!value) return false;
  const auto &parts = value->components;
  const auto months = std::int64_t(parts[0]) * 12 + parts[1];
  if (months < -2147483647LL || months > 2147483647LL) return false;
  auto spec = *expression.interval;
  spec.leading = value->leading;
  spec.trailing = value->trailing;
  const auto last = spec.trailing == IntervalField::None ? spec.leading : spec.trailing;
  const int scale = spec.fractionalPrecision.value_or(6);
  // Even exact whole seconds must not silently lose a declared 7..9
  // digit type modifier. PostgreSQL accepts at most six fractional digits.
  if (scale > 6 || parts[6] % 1000) return false;
  std::string text;
  constexpr const char *units[] = {"years", "months", "days", "hours", "minutes", "seconds"};
  for (int i = static_cast<int>(spec.leading) - 1; i < static_cast<int>(last); ++i) {
    if (!text.empty()) text += ' ';
    if (parts[i] < 0 || (i == 5 && parts[6] < 0)) text += '-';
    text += std::to_string(std::abs(parts[i]));
    if (i == 5 && parts[6]) {
      text += '.';
      text += std::to_string(1000000000 + std::abs(parts[6])).substr(1, scale);
    }
    text += ' ';
    text += units[i];
  }
  spec.leadingPrecision.reset();
  if (last == IntervalField::Second) spec.fractionalPrecision = scale;
  const auto describe = [](const IntervalSpec &s, const std::string &literal) {
    auto out = "INTERVAL '" + literal + "' " + intervalFieldName(s.leading);
    if (s.leadingPrecision) {
      out += "(" + std::to_string(*s.leadingPrecision);
      if (s.leading == IntervalField::Second && s.fractionalPrecision)
        out += "," + std::to_string(*s.fractionalPrecision);
      out += ")";
    }
    if (s.trailing != IntervalField::None) out += std::string(" TO ") + intervalFieldName(s.trailing);
    if (s.fractionalPrecision && !(s.leading == IntervalField::Second && s.leadingPrecision))
      out += "(" + std::to_string(*s.fractionalPrecision) + ")";
    return out;
  };
  change(ConversionChangeKind::Type, expression.origin, describe(*expression.interval, expression.value),
         describe(spec, text));
  expression.value = std::move(text);
  expression.interval = std::make_shared<const IntervalSpec>(std::move(spec));
  return true;
}

// Mark eligible children before changing any expression. This keeps deeply
// nested COALESCE/NULLIF linear, and never trusts a cast added by a rewrite.
static std::vector<bool> oracleNullTransfers(const ModelProgram &model, const ModelStatement &q) {
  const auto profile = model.sourceProfile(q);
  const bool dm = profile.extension == SqlExtension::Dameng;
  std::vector<bool> safe;
  for (std::size_t i = 1; i < q.expressions.size(); ++i) {
    const auto &e = q.expressions[i];
    if (e.kind != ExprKind::Call || e.name.size() != 1 || e.routineResolved ||
        (!e.nameQuoted.empty() && e.nameQuoted.front()) || e.distinct || e.extraOrEmpty().window ||
        e.extraOrEmpty().aggregateInputOrder || e.oracleOrEmpty().macroExpansion || e.oracleOrEmpty().collectionSubscript) continue;
    const auto name = asciiUpper(e.name.front());
    if (!oracleNullFunctionName(profile, name) || e.operands.size() < 2) continue;
    if (name == "NULLIF" && (e.operands.size() != 2 ||
        q.expressions.at(e.operands.front()).kind == ExprKind::Null)) continue;
    bool typed = false;
    const bool proven = std::all_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
      // Oracle 23ai can bind a HAVING argument to a projection. Verify the
      // expression that the grouping-alias pass will substitute later.
      const auto &use = q.expressions.at(id);
      if (!dm && use.outputColumn && *use.outputColumn < q.projections.size())
        id = q.projections[*use.outputColumn].expression;
      const auto &arg = q.expressions.at(id);
      if (arg.kind == ExprKind::Null) return true;
      typed = true;
      if (arg.kind == ExprKind::Call) {
        if (!dm && arg.name.size() == 1 && asciiUpper(arg.name.front()) == "COUNT" &&
            !arg.routineResolved && (arg.nameQuoted.empty() || !arg.nameQuoted.front()) &&
            !arg.oracleOrEmpty().macroExpansion && !arg.oracleOrEmpty().collectionSubscript && !arg.extraOrEmpty().window &&
            !arg.distinct && arg.operands.size() == 1 &&
            q.expressions.at(arg.operands.front()).kind == ExprKind::Star) return true;
        return !safe.empty() && id < i && safe[id];
      }
      if (dm) return portableIntegerLiteral(q, id).has_value();
      return oracleExactNumericOperand(model, q, id);
    });
    if (typed && proven) {
      if (safe.empty()) safe.resize(q.expressions.size());
      safe[i] = true;
    }
  }
  return safe;
}

static bool oracleConditionPortable(const ModelProgram &model, const ModelStatement &q, ExprId id) {
  const auto numeric = [&](ExprId operand) { return oracleExactNumericOperand(model, q, operand); };
  // NOT preserves UNKNOWN. Keep it inside the truth test. Every operand
  // precedes its parent in the lowered model, even when NOT is repeated.
  while (id) {
    const auto &test = q.expressions.at(id);
    if (test.kind == ExprKind::Unary && test.value == "NOT" && test.operands.size() == 1 &&
        test.operands.front() < id) {
      id = test.operands.front();
      continue;
    }
    if (test.kind == ExprKind::In && !test.query && test.operands.size() > 1)
      return std::all_of(test.operands.begin(), test.operands.end(), numeric);
    return exactNumericPredicate(test, numeric);
  }
  return false;
}

// Lower before collecting predicate sites: a NULL-safe comparison inside IF
// is a search condition, even if the whole call is a projected value.
static void lowerMySqlConditionals(const ModelProgram &model, ModelStatement &q,
                                   std::size_t nodeLimit, std::vector<Diagnostic> &errors,
                                   const ConversionChanges &change) {
  const auto size = q.expressions.size();
  std::vector<bool> converted;
  const auto integer = [&](ExprId id) {
    return (!converted.empty() && id < size && converted[id]) ||
           exactNullSafeOperand(model, q, id, Dialect::PostgreSQL, true);
  };
  const auto predicate = [&](const ModelExpression &test) {
    return test.kind == ExprKind::Boolean || exactNumericPredicate(test, integer);
  };
  // Operands precede their parent in the lowered model. Only propagate
  // evidence for already verified nested calls, never for arbitrary routines.
  for (ExprId id = 1; id < size; ++id) {
    const auto &call = q.expressions[id];
    if (call.kind != ExprKind::Call || call.name.size() != 1 || call.routineResolved ||
        (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.distinct || call.extraOrEmpty().window) continue;
    const auto name = asciiUpper(call.name.front());
    if (model.sourceDialect == Dialect::MySQL && name == "NULLIF" && !mysqlNullIfPortable(model, q, call))
      issue(errors, call.origin, "NULLIF requires a repeatable operand and equivalent comparison, collation and result types");
    if (model.sourceDialect == Dialect::MySQL && name == "COALESCE" && !mysqlResultScalePortable(model, q, call.operands))
      issue(errors, call.origin, "COALESCE requires a typed result and matching decimal scales");
    const bool conditional = name == "IF";
    if ((!conditional && name != "IFNULL") || call.operands.size() != (conditional ? 3u : 2u)) continue;
    const auto left = call.operands[conditional ? 1 : 0], right = call.operands.back();
    const bool leftNull = q.expressions[left].kind == ExprKind::Null;
    const bool rightNull = q.expressions[right].kind == ExprKind::Null;
    if (leftNull && rightNull) continue;
    const bool integral = integer(left) && integer(right);
    if (!integral) {
      // PostgreSQL numeric preserves the scale of the selected literal.
      // MySQL aggregates scale across all branches, including skipped ones.
      if (model.sourceDialect != Dialect::MySQL) continue;
      const auto a = mySqlDecimalLiteral(q, left), b = mySqlDecimalLiteral(q, right);
      if ((!leftNull && !a) || (!rightNull && !b) || (a && b && a->scale != b->scale)) continue;
    }
    ModelExpression result;
    result.origin = call.origin;
    result.type = call.type;
    result.sqlType = call.sqlType;
    result.operands = call.operands;
    if (conditional) {
      result.kind = ExprKind::Case;
      result.value = "searched";
      const auto condition = result.operands.front();
      const auto &test = q.expressions[condition];
      if (!predicate(test)) {
        if (!integer(condition) &&
            !(model.sourceDialect == Dialect::MySQL && mySqlDecimalLiteral(q, condition))) continue;
        if (q.expressions.size() + 2 > nodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, result.origin, "IF predicate rewrite exceeds expression node limit"});
          return;
        }
        // A nullable number is true exactly when it is nonzero. Comparing
        // once preserves UNKNOWN, which selects the ELSE branch.
        ModelExpression zero, comparison;
        zero.kind = ExprKind::Number;
        zero.value = "0";
        zero.type = ValueType::Integer;
        zero.origin = test.origin;
        comparison.kind = ExprKind::Binary;
        comparison.value = "<>";
        comparison.type = ValueType::Boolean;
        comparison.origin = test.origin;
        comparison.operands = {condition, static_cast<ExprId>(q.expressions.size())};
        q.expressions.push_back(std::move(zero));
        result.operands.front() = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(comparison));
        change(ConversionChangeKind::ConditionalExpression, result.origin, name, "CASE WHEN ... <> 0 THEN ... ELSE ... END");
      } else {
        change(ConversionChangeKind::ConditionalExpression, result.origin, name, "CASE WHEN ... THEN ... ELSE ... END");
      }
    } else {
      result.kind = ExprKind::Call;
      result.name = {"COALESCE"};
      result.nameQuoted = {false};
      change(ConversionChangeKind::ConditionalExpression, result.origin, name, "COALESCE");
    }
    q.expressions[id] = std::move(result);
    if (integral) {
      if (converted.empty()) converted.resize(size);
      converted[id] = true;
    }
  }
}

// COALESCE widens its result while SQL Server ISNULL keeps the first
// argument's type. Prove that no narrowing, truncation or re-evaluation can
// occur before accepting a bound column or explicit integer cast.
static bool sqlServerIntegerFallback(const ModelProgram &model, const ModelStatement &q,
                                     const ModelExpression &call) {
  if (call.kind != ExprKind::Call || call.name.size() != 1 || asciiUpper(call.name.front()) != "ISNULL" ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.routineResolved || call.distinct ||
      call.extraOrEmpty().window || call.operands.size() != 2) return false;
  const auto width = [&](ExprId id) -> int {
    const auto &value = q.expressions.at(id);
    if (value.kind == ExprKind::Null) return 0;
    const auto &type = model.types.get(value.sqlType);
    if (!exactNullSafeOperand(model, q, id, Dialect::PostgreSQL, true) ||
        type.family != TypeFamily::Integer || type.unsignedInteger != false ||
        (type.bits != 16 && type.bits != 32 && type.bits != 64)) return -1;
    return *type.bits;
  };
  const auto first = width(call.operands.front()), second = width(call.operands.back());
  return first >= 0 && second >= 0 && (!first || first >= second);
}

// PostgreSQL and SQL Server ignore NULL; MySQL propagates it. Never
// discard an expression or rely on the target's implicit string ordering.
static void transferExtremum(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                             DialectProfile target, bool shadowed, std::vector<ModelExpression> &appended,
                             std::size_t limit, std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  const auto profile = model.sourceProfile(q);
  const auto from = extremumNulls(profile), to = extremumNulls(target);
  const auto name = asciiUpper(call.name.front());
  const auto facts = integerExtremum(profile, q, call, &model);
  const bool oracleNumber = profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::None;
  if (shadowed || !facts || !facts->hasValue || to != ExtremumNulls::Ignore ||
      (oracleNumber && (target.dialect != Dialect::PostgreSQL ||
                        q.expressions.at(call.operands.front()).kind == ExprKind::Null)) ||
      (target.dialect == Dialect::SQLServer && call.operands.size() > 254)) {
    issue(errors, call.origin, name + " requires proven integer comparisons, matching NULL rules and target arity");
    return;
  }
  call.name = {name == "GREAT" ? "GREATEST" : name};
  call.nameQuoted = {false};
  if (name == "GREAT")
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, call.name.front());
  if (from == to || from == ExtremumNulls::NonNullOnly) return;
  // Oracle returns NUMBER and MySQL returns a 64-bit integer for these
  // literals. Restore the result domain before any parent arithmetic.
  // All inputs have been proved nonthrowing, so a known NULL can replace
  // the whole expression without skipping side effects or errors.
  if (q.expressions.size() + appended.size() >= limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "extremum rewrite exceeds expression node limit"});
    return;
  }
  ModelExpression value;
  if (facts->resultIsNull) {
    value.kind = ExprKind::Null;
    value.type = ValueType::Null;
    value.origin = call.origin;
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, "NULL");
  } else value = call;
  ModelExpression cast;
  cast.kind = ExprKind::Cast;
  cast.origin = call.origin;
  cast.type = oracleNumber ? ValueType::Decimal : ValueType::Integer;
  cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
  BasicTypeSpec<std::vector<std::string>> type;
  type.name = {oracleNumber ? "NUMERIC" : "BIGINT"};
  type.origin = call.origin;
  cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  appended.push_back(std::move(value));
  change(ConversionChangeKind::Type, call.origin, name, oracleNumber ? "CAST(... AS NUMERIC)" : "CAST(... AS BIGINT)");
  call = std::move(cast);
}

// CHOOSE indexes from one. A simple CASE evaluates its selector once. Do
// not synthesize a PostgreSQL integer cast for a decimal index: it rounds,
// whereas SQL Server truncates. Only normalize a proven literal index.
static void lowerSqlServerChoice(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                                 std::vector<ModelExpression> &appended, std::size_t limit,
                                 std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  if (call.operands.size() < 3 || call.extraOrEmpty().window || call.distinct || call.extraOrEmpty().aggregateInputOrder) {
    issue(errors, call.origin, "CHOOSE requires a scalar index and candidate values");
    return;
  }
  const auto selector = call.operands.front();
  const auto &index = q.expressions.at(selector);
  const auto position = sqlServerChoicePosition(q, call);
  const auto &type = model.types.get(index.sqlType);
  const bool bound = index.kind == ExprKind::Name && (type.bits == 16 || type.bits == 32) &&
                     !type.structured && type.flavor.empty() &&
                     exactNullSafeOperand(model, q, selector, Dialect::PostgreSQL, true);
  if ((!position && !bound) || !sqlServerIntegerChoices(q, call, &model)) {
    issue(errors, call.origin, "CHOOSE needs a proven INT index and signed integer choices or NULL to preserve coercion and evaluation");
    return;
  }
  // A bare NULL selector would become text in PostgreSQL's simple CASE.
  // Ordinal zero matches no arm, just like a missing or NULL index.
  const bool normalize = position && !exactSignedIntegerLiteral(q, selector);
  const auto needed = call.operands.size() + std::size_t(normalize);
  if (q.expressions.size() + appended.size() + needed > limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "CHOOSE rewrite exceeds expression node limit"});
    return;
  }
  const auto append = [&](ModelExpression node) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    appended.push_back(std::move(node));
    return id;
  };
  const auto number = [&](std::size_t n, SourceRange origin) {
    ModelExpression literal;
    literal.kind = ExprKind::Number;
    literal.type = ValueType::Integer;
    literal.value = std::to_string(n);
    literal.origin = origin;
    return append(std::move(literal));
  };
  ModelExpression result;
  result.kind = ExprKind::Case;
  result.value = "simple";
  result.origin = call.origin;
  result.type = ValueType::Integer;
  result.sqlType = call.sqlType;
  result.operands.push_back(normalize ? number(*position, index.origin) : selector);
  for (std::size_t i = 1; i < call.operands.size(); ++i) {
    result.operands.push_back(number(i, q.expressions.at(call.operands[i]).origin));
    result.operands.push_back(call.operands[i]);
  }
  ModelExpression fallback;
  fallback.origin = call.origin;
  fallback.kind = ExprKind::Null;
  fallback.type = ValueType::Null;
  result.operands.push_back(append(std::move(fallback)));
  change(ConversionChangeKind::ConditionalExpression, call.origin, "CHOOSE", "CASE ... WHEN 1 THEN ... ELSE NULL END");
  if (normalize)
    change(ConversionChangeKind::Type, index.origin,
           index.kind == ExprKind::Null ? "CHOOSE NULL index" : "CHOOSE decimal index",
           *position ? "INT ordinal " + std::to_string(*position) : "no matching ordinal (0)");
  call = std::move(result);
}

static void lowerNullFunction(const ModelStatement &q, ModelExpression &call, bool oracleNumber,
                                     std::vector<ModelExpression> &appended, std::size_t limit,
                                     std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  const auto name = asciiUpper(call.name.front());
  const bool choose = name == "NVL2";
  if (name == "ISNULL" && q.expressions.at(call.operands.front()).kind == ExprKind::Null &&
      q.expressions.at(call.operands.back()).kind == ExprKind::Null) {
    // Only T-SQL admits a fully untyped pair through the mapping guard.
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {"INTEGER"};
    type.origin = call.origin;
    ModelExpression cast;
    cast.kind = ExprKind::Cast;
    cast.type = ValueType::Integer;
    cast.origin = call.origin;
    cast.operands = {call.operands.front()};
    cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, "CAST(NULL AS INTEGER)");
    call = std::move(cast);
    return;
  }
  const bool decode = name == "DECODE";
  const bool implicitNull = decode && call.operands.size() % 2 != 0;
  const auto tests = decode ? (call.operands.size() - 1) / 2 : std::size_t(choose);
  const auto needed = tests + std::size_t(implicitNull) + std::size_t(oracleNumber);
  if (q.expressions.size() + appended.size() + needed > limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "null function rewrite exceeds expression node limit"});
    return;
  }
  const auto put = [&](ModelExpression expression) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    appended.push_back(std::move(expression));
    return id;
  };
  ModelExpression result;
  result.origin = call.origin;
  result.type = ValueType::Integer;
  if (decode) {
    // DECODE matches the first equal search and treats two NULLs as
    // equal in Oracle. A simple CASE would lose that match. Only literal
    // selectors reach this point, so repeating the selector is harmless.
    result.kind = ExprKind::Case;
    result.value = "searched";
    const auto key = call.operands.front();
    for (std::size_t i = 1; i + 1 < call.operands.size(); i += 2) {
      const auto search = call.operands[i];
      ModelExpression predicate;
      predicate.origin = q.expressions.at(search).origin;
      predicate.type = ValueType::Boolean;
      if (q.expressions.at(search).kind == ExprKind::Null) {
        predicate.kind = ExprKind::IsNull;
        predicate.value = "IS NULL";
        predicate.operands = {key};
      } else {
        predicate.kind = ExprKind::Binary;
        predicate.value = "=";
        predicate.operands = {key, search};
      }
      result.operands.push_back(put(std::move(predicate)));
      result.operands.push_back(call.operands[i + 1]);
    }
    if (implicitNull) {
      ModelExpression fallback;
      fallback.kind = ExprKind::Null;
      fallback.type = ValueType::Null;
      fallback.origin = call.origin;
      result.operands.push_back(put(std::move(fallback)));
    } else result.operands.push_back(call.operands.back());
  } else if (choose) {
    result.operands = call.operands;
    ModelExpression test;
    test.kind = ExprKind::IsNull;
    test.type = ValueType::Boolean;
    test.value = "IS NOT NULL";
    test.origin = q.expressions.at(call.operands.front()).origin;
    test.operands = {call.operands.front()};
    result.operands.front() = put(std::move(test));
    result.kind = ExprKind::Case;
    result.value = "searched";
  } else {
    result.kind = ExprKind::Call;
    result.name = {name == "NULLIF" ? "NULLIF" : "COALESCE"};
    result.nameQuoted = {false};
    result.operands = call.operands;
  }
  if (oracleNumber) {
    // Oracle integer literals belong to NUMBER. Restore the numeric domain
    // before the parent expression can apply PostgreSQL integer arithmetic.
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {"NUMERIC"};
    type.origin = call.origin;
    ModelExpression cast;
    cast.kind = ExprKind::Cast;
    cast.type = ValueType::Decimal;
    cast.origin = call.origin;
    cast.operands = {put(std::move(result))};
    cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    result = std::move(cast);
    change(ConversionChangeKind::Type, call.origin, "NUMBER", "NUMERIC");
  }
  if (name != "COALESCE" && name != "NULLIF")
    change(ConversionChangeKind::ConditionalExpression, call.origin, name,
           decode ? "CASE WHEN ... THEN ... ELSE ... END" :
           choose ? "CASE WHEN ... IS NOT NULL THEN ... ELSE ... END" : "COALESCE");
  call = std::move(result);
}

static bool sqlServerNullSensitive(const ModelStatement &q, const ModelExpression &e, Dialect source) {
  const auto couldBeNull = [&](ExprId id) {
    const auto &value = q.expressions.at(id);
    switch (value.kind) {
    case ExprKind::Number:
    case ExprKind::Boolean:
    case ExprKind::BinaryLiteral: return false;
    case ExprKind::String: return source == Dialect::Oracle && value.value.empty();
    default: return true;
    }
  };
  if (e.kind == ExprKind::Case && e.value == "simple" && !e.operands.empty()) {
    if (!couldBeNull(e.operands.front())) return false;
    for (std::size_t i = 1; i + 1 < e.operands.size(); i += 2)
      if (couldBeNull(e.operands[i])) return true;
    return false;
  }
  if (e.kind == ExprKind::In || (e.kind == ExprKind::Quantified &&
      (e.value.rfind("= ", 0) == 0 || e.value.rfind("<> ", 0) == 0)))
    return e.query || std::any_of(e.operands.begin(), e.operands.end(), couldBeNull);
  if (e.kind != ExprKind::Binary || (e.value != "=" && e.value != "<>" && e.value != "!=")) return false;
  return std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
    const auto &value = q.expressions.at(id);
    return value.kind == ExprKind::Null || value.kind == ExprKind::Parameter || value.kind == ExprKind::Variable ||
        (source == Dialect::Oracle && value.kind == ExprKind::String && value.value.empty());
  });
}
static bool lowerSqlServerNullEquality(const ModelProgram &model, const ModelStatement &q,
                                      ModelExpression &expression, Dialect target) {
  if (expression.kind != ExprKind::Binary || expression.operands.size() != 2) return false;
  const auto left = expression.operands.front(), right = expression.operands.back();
  const bool leftNull = q.expressions.at(left).kind == ExprKind::Null;
  if (!leftNull && q.expressions.at(right).kind != ExprKind::Null) return false;
  const auto tested = leftNull ? right : left;
  if (!exactNullSafeOperand(model, q, tested, target)) return false;
  expression.kind = ExprKind::IsNull;
  expression.value = expression.value == "=" ? "IS NULL" : "IS NOT NULL";
  expression.operands = {tested};
  return true;
}

static bool lowerLegacySqlServerComparison(const ModelStatement &q, ModelExpression &expression,
                                          std::vector<ModelExpression> &appended, std::size_t nodeLimit) {
  const auto a = expression.operands[0], b = expression.operands[1];
  const bool different = expression.value == "IS DISTINCT FROM";
  const bool nullA = q.expressions.at(a).kind == ExprKind::Null;
  const bool nullB = q.expressions.at(b).kind == ExprKind::Null;
  if (nullA || nullB) {
    expression.kind = ExprKind::IsNull;
    expression.value = different ? "IS NOT NULL" : "IS NULL";
    expression.operands = {nullA ? b : a};
    return true;
  }
  const bool constantA = exactSignedIntegerLiteral(q, a, false).has_value();
  const bool constantB = exactSignedIntegerLiteral(q, b, false).has_value();
  const auto comparison = different ? "<>" : "=";
  if (constantA && constantB) {
    expression.value = comparison;
    return true;
  }

  const auto used = q.expressions.size() + appended.size();
  const std::size_t needed = constantA || constantB ? 2 : different ? 9 : 8;
  if (used > nodeLimit || needed > nodeLimit - used) return false;
  const auto append = [&](ExprKind kind, const char *op, std::vector<ExprId> operands) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    ModelExpression node;
    node.kind = kind;
    node.origin = expression.origin;
    node.value = op;
    node.operands = std::move(operands);
    node.type = ValueType::Boolean;
    appended.push_back(std::move(node));
    return id;
  };
  if (constantA || constantB) {
    const auto compare = append(ExprKind::Binary, comparison, {a, b});
    const auto test = append(ExprKind::IsNull, different ? "IS NULL" : "IS NOT NULL", {constantA ? b : a});
    expression.value = different ? "OR" : "AND";
    expression.operands = {compare, test};
    return true;
  }
  // SQL's UNKNOWN from ordinary equality must be masked in both directions.
  const auto equal = append(ExprKind::Binary, "=", {a, b});
  const auto nonNullA = append(ExprKind::IsNull, "IS NOT NULL", {a});
  const auto nonNullB = append(ExprKind::IsNull, "IS NOT NULL", {b});
  const auto bothNonNull = append(ExprKind::Binary, "AND", {nonNullA, nonNullB});
  const auto knownEqual = append(ExprKind::Binary, "AND", {equal, bothNonNull});
  const auto missingA = append(ExprKind::IsNull, "IS NULL", {a});
  const auto missingB = append(ExprKind::IsNull, "IS NULL", {b});
  const auto bothNull = append(ExprKind::Binary, "AND", {missingA, missingB});
  if (different) {
    const auto same = append(ExprKind::Binary, "OR", {knownEqual, bothNull});
    expression.kind = ExprKind::Unary;
    expression.value = "NOT";
    expression.operands = {same};
  } else {
    expression.value = "OR";
    expression.operands = {knownEqual, bothNull};
  }
  return true;
}

static LanguageOptions conversionTargetLanguage(const ConversionOptions &options) {
  auto language = options.targetLanguage.value_or(options.language);
  if (!options.targetLanguage) language.extension = SqlExtension::None;
  if (options.language.extension == SqlExtension::OpenGauss && language.extension == SqlExtension::OpenGauss) {
    if (!language.openGaussMode) language.openGaussMode = options.language.openGaussMode;
    if (!language.openGaussVersion) language.openGaussVersion = options.language.openGaussVersion;
  }
  return language;
}

// A count of non-NULL values whose result must have the signed 64-bit domain.
struct WideCountIR {
  ExprId operand;
  bool allRows;
  bool distinct;
};

static std::optional<WideCountIR> lowerWideCount(const ModelProgram &program,
                                               const ModelStatement &query,
                                               const ModelExpression &call) {
  if (program.sourceDialect != Dialect::SQLServer || call.routineResolved ||
      call.name.size() != 1 || call.operands.size() != 1)
    return std::nullopt;
  const auto builtin = builtinOperator(program.sourceProfile(), call.name, call.nameQuoted, 1);
  if (!builtin || builtin->name != "COUNT_BIG") return std::nullopt;
  const auto operand = call.operands.front();
  return WideCountIR{operand, query.expressions.at(operand).kind == ExprKind::Star, call.distinct};
}

static bool renderWideCount(const WideCountIR &count, DialectProfile target, const ModelStatement &query,
                            ModelExpression &result, std::vector<ModelExpression> &appended,
                            std::size_t nodeLimit, bool windowed) {
  if (target == DialectProfile{Dialect::PostgreSQL}) {
    // PostgreSQL's native COUNT has the required return domain. DISTINCT still
    // needs a separate proof of equivalent equality semantics.
    if (count.distinct) return false;
    result.name = {"COUNT"};
    result.nameQuoted = {false};
    return true;
  }
  if (target.extension != SqlExtension::Dameng || count.distinct || windowed ||
      query.expressions.size() + appended.size() + (count.allRows ? 5 : 7) > nodeLimit)
    return false;
  const auto origin = result.origin;
  const auto append = [&](ExprKind kind, std::string value, std::vector<ExprId> operands) {
    const auto id = static_cast<ExprId>(query.expressions.size() + appended.size());
    ModelExpression expression;
    expression.kind = kind;
    expression.origin = origin;
    expression.value = std::move(value);
    expression.operands = std::move(operands);
    appended.push_back(std::move(expression));
    return id;
  };
  const auto setCastType = [](ModelExpression &expression, std::string name,
                              std::vector<TypeArgument> arguments) {
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {std::move(name)};
    type.arguments = std::move(arguments);
    expression.name = type.name;
    expression.nameQuoted = {false};
    expression.castType = std::make_shared<const decltype(type)>(std::move(type));
  };

  // Dameng COUNT's width is session-dependent. Accumulate decimal indicators
  // and narrow once at the end, preserving zero for an empty input group.
  const auto zero = append(ExprKind::Number, "0", {});
  auto indicator = append(ExprKind::Number, "1", {});
  if (!count.allRows) {
    const auto isNull = append(ExprKind::IsNull, "IS NULL", {count.operand});
    indicator = append(ExprKind::Case, "searched", {isNull, zero, indicator});
  }
  const auto wide = append(ExprKind::Cast, {}, {indicator});
  setCastType(appended.back(), "DECIMAL", {{TokenKind::Number, "38"}, {TokenKind::Number, "0"}});
  const auto sum = append(ExprKind::Call, {}, {wide});
  appended.back().name = {"SUM"};
  const auto coalesce = append(ExprKind::Call, {}, {sum, zero});
  appended.back().name = {"COALESCE"};
  result = ModelExpression{};
  result.kind = ExprKind::Cast;
  result.origin = origin;
  result.operands = {coalesce};
  setCastType(result, "BIGINT", {});
  return true;
}

bool lowerTarget(ModelProgram &model, Dialect target,
                 const ConversionOptions &options,
                 std::vector<Diagnostic> &errors, const ConversionChanges &change,
                 std::vector<FidelityEntry> *fidelityEntries = nullptr) {
  using Change = ConversionChangeKind;
  std::vector<FidelityEntry> localFidelityEntries;
  auto &activeFidelity = fidelityEntries ? *fidelityEntries : localFidelityEntries;
  const auto source = model.sourceDialect;
  const bool useCanonicalMatrix = options.enableCanonicalFunctionMatrix && source != target;
  const bool family = sameFamily(source, target);
  const bool oracleSource = source == Dialect::Oracle;
  const auto targetLanguage = conversionTargetLanguage(options);
  const auto targetCaps = targetDialectCapabilities({target, targetLanguage.extension});
  const bool firebirdPrecisionEpochChange = source == Dialect::Firebird && target == source &&
      featureStatus(source, options.language, SqlFeature::FirebirdExtendedTypes) !=
          featureStatus(target, targetLanguage, SqlFeature::FirebirdExtendedTypes);
  const bool explicitGrouping =
      featureStatus(target, targetLanguage, SqlFeature::PostgresGroupingQuantifier) == FeatureStatus::Available;
  const bool nativeOracleGroupingAll =
      featureStatus(target, targetLanguage, SqlFeature::OracleGroupingAll) == FeatureStatus::Available;
  const bool inlineOracleAliases =
      featureStatus(source, options.language, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available &&
      (source != target ||
       featureStatus(target, targetLanguage, SqlFeature::OracleGroupingAliases) != FeatureStatus::Available);
  const bool legacySqlServer = target == Dialect::SQLServer &&
      featureStatus(target, targetLanguage, SqlFeature::SqlServerDistinctComparison) == FeatureStatus::RequiresNewerVersion;
  const auto mappedName=[&](auto &name,SourceRange origin) {
    if(options.qualifiers.empty() || name.size()<2)return;
    const auto before=joinNames(name);
    mapName(name,options);
    change(Change::Qualifier,origin,before,joinNames(name));
  };
  const auto mappedType=[&](auto &type) {
    const auto before=typeSpelling(type);
    mapType(type,source,target,errors);
    change(Change::Type,type.origin,before,typeSpelling(type));
  };
  std::set<QueryId> portableValueTables;
  std::set<QueryId> portableSeriesBodies;
  if ((source == Dialect::PostgreSQL && target == Dialect::SQLServer) ||
      (source == Dialect::SQLServer && target == Dialect::PostgreSQL)) {
    for (auto &query : model.queries)
      for (auto &table : query.tables) {
        resolveIntegerSeries(model, query, table, targetLanguage, portableSeriesBodies, errors, change);
        if (!table.name.empty() || table.alias.empty() || table.columnAliases.empty() ||
            !table.query || table.query > model.queries.size()) continue;
        const auto &values = model.queries[table.query - 1];
        if (values.valuesQuery && !values.rows.empty() &&
            table.columnAliases.size() == values.rows.front().size() && portableIntegerValues(values))
          portableValueTables.insert(table.query);
      }
    if (!errors.empty()) return false;
    for (auto &query : model.queries)
      for (auto &value : query.expressions) {
        if (value.extraOrEmpty().rowBinding) {
          const auto &scope = model.at(value.extraOrEmpty().rowBinding->scope - 1);
          if (scope.tables.at(value.extraOrEmpty().rowBinding->table).integerSeries)
            issue(errors, value.origin, "a whole-row series reference needs an equivalent target composite type");
        }
        if (source != Dialect::SQLServer || value.kind != ExprKind::Name || value.name.empty() || !value.binding) continue;
        const auto &scope = model.at(value.binding->scope - 1);
        const auto &table = scope.tables.at(value.binding->table);
        if (!table.integerSeries) continue;
        if (value.name.size() > 1) value.name = {table.alias, "value"};
        else value.name.front() = "value";
      }
    if (!errors.empty()) return false;
  }
  const std::set<std::string> portableCalls = {
      "COUNT",      "SUM",         "MIN",         "MAX",
      "AVG",        "ABS",         "COALESCE",    "NULLIF",
      "LOWER",      "UPPER",       "CHAR_LENGTH", "CHARACTER_LENGTH",
      "ROW_NUMBER", "RANK",        "DENSE_RANK",  "LAG",
      "LEAD",       "FIRST_VALUE", "LAST_VALUE", "GROUPING"};
  const auto nullFirst = [](Dialect dialect, bool descending) {
    if (dialect == Dialect::Trino) return false;
    const bool ascendingFirst = mysqlFamily(dialect) || dialect == Dialect::SQLite ||
        dialect == Dialect::SQLServer || dialect == Dialect::Firebird;
    return ascendingFirst != descending;
  };
  auto preserveNullOrdering = [&](const ModelStatement &query, auto &ordering, SourceRange origin) {
    if (family)
      return;
    for (auto &order : ordering) {
      if constexpr (std::is_same_v<std::decay_t<decltype(order)>, OrderItem>) {
        if (target == Dialect::SQLServer && query.tables.size() == 1 && query.tables.front().integerSeries &&
            query.groupingSets.empty() && !query.setOperation) {
          const auto &key = query.expressions.at(order.expression);
          const auto &value = key.outputColumn ? query.expressions.at(query.projections.at(*key.outputColumn).expression) : key;
          const bool seriesColumn = value.kind == ExprKind::Name && value.binding &&
                                    value.binding->scope == query.id && value.binding->table == 0;
          const bool wildcardPosition = query.projections.size() == 1 &&
              query.expressions.at(query.projections.front().expression).kind == ExprKind::Star &&
              exactSignedIntegerLiteral(query, order.expression, false) == 1;
          if (seriesColumn || wildcardPosition) {
            if (!order.nulls.empty()) change(Change::NullOrdering, origin, "NULLS " + order.nulls, "non-null series key");
            order.nulls.clear();
            continue;
          }
        }
      }
      if (source == Dialect::Db2 && order.nulls.empty()) {
        issue(errors, origin, "Db2 default NULL ordering depends on the server; specify NULLS FIRST or NULLS LAST");
        continue;
      }
      const auto explicitBefore = !order.nulls.empty();
      const auto desired =
          order.nulls.empty()
              ? (nullFirst(source, order.descending) ? "FIRST" : "LAST")
              : order.nulls;
      const bool explicitNulls = target == Dialect::PostgreSQL ||
                                 target == Dialect::Oracle ||
                                 target == Dialect::SQLite || target == Dialect::Db2 ||
                                 target == Dialect::Firebird || target == Dialect::Trino;
      if (explicitNulls) {
        if (!order.nulls.empty() || target == Dialect::Db2 || nullFirst(source, order.descending) != nullFirst(target, order.descending))
          order.nulls = desired;
      } else if (desired ==
                 (nullFirst(target, order.descending) ? "FIRST" : "LAST"))
        order.nulls.clear();
      else
        issue(errors, origin,
              "target cannot preserve NULL ordering without "
              "duplicating/retyping ordering expressions");
      const auto explicitAfter = !order.nulls.empty();
      if (explicitBefore != explicitAfter)
        change(Change::NullOrdering,origin,
               desired+(explicitBefore?" (explicit)":" (default)"),
               desired+(explicitAfter?" (explicit)":" (default)"));
    }
  };
  auto preserveExclusion=[&](WindowSpec &spec,SourceRange origin) {
    if(spec.exclusion==WindowExclusion::None || target==Dialect::PostgreSQL || target==Dialect::SQLite)return;
    if(spec.exclusion==WindowExclusion::NoOthers) {
      spec.exclusion=WindowExclusion::None;
      change(Change::WindowExclusion,origin,"EXCLUDE NO OTHERS","default frame exclusion");
    }
    else issue(errors,origin,"target has no supported equivalent for window EXCLUDE; frame subtraction is not an exact NULL / peer / aggregate rewrite");
  };
  std::vector<std::optional<bool>> exactSetArms(model.queries.size());
  canonicalizeCrossDialectExpressions(model, source, targetCaps, change);
  for (auto &q : model.queries) {
    if (portableSeriesBodies.count(q.id)) continue;
    if (options.language.shouldStop && options.language.shouldStop()) {
      errors.push_back(
          {DiagnosticCode::Stopped, q.origin, "conversion cancelled"});
      return false;
    }
    if (q.mysqlHandler && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "HANDLER requires native storage access and session state");
    if (q.db2Schema && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "Db2 SET SCHEMA requires the original session namespace");
    if (q.db2SetPath && (source != target || !options.qualifiers.empty()))
      issue(errors, q.origin, "Db2 SET PATH requires the original routine namespace and lookup order");
    if (q.sqlServerTriggerMode && (source != target || targetLanguage.extension != SqlExtension::None ||
                                   !options.qualifiers.empty()))
      issue(errors, q.origin, "trigger control requires its original SQL Server scope");
    if (q.oracleRoutineAlter) {
      auto &alter = *q.oracleRoutineAlter;
      const bool dmTrigger = model.sourceExtension == SqlExtension::Dameng && alter.object == OracleRoutineObject::Trigger;
      if (source != target || model.sourceExtension != targetLanguage.extension ||
          (model.sourceExtension != SqlExtension::None && !dmTrigger)) {
        issue(errors, q.origin, "Oracle routine compilation requires the native compiler and deployment context");
      } else {
        mappedName(alter.name, alter.nameOrigin);
        if (alter.ifExists &&
            featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "guarded routine ALTER requires an Oracle 19.28 or 23+ target"});
      }
    }
    if (source != target && (q.tableLock || q.kind == StatementKind::UnlockTables))
      issue(errors, q.origin, "target cannot preserve the source dialect's table lock and transaction semantics");
    if (q.db2Read && source != target)
      issue(errors, q.db2Read->origin, "target has no proven equivalent for Db2 isolation, cursor or optimization semantics");
    if (q.db2WriteIsolation && source != target)
      issue(errors, q.db2WriteIsolation->origin, "target has no proven equivalent for Db2 write isolation");
    if (q.db2SetIsolation && source != target)
      issue(errors, q.db2SetIsolation->origin, "target has no proven equivalent for Db2 session isolation or RESET");
    if (q.db2SetLockTimeout && source != target)
      issue(errors, q.db2SetLockTimeout->origin, "Db2 lock timeouts require the native session and lock-wait semantics");
    if (q.firebirdSession) {
      if (target != Dialect::Firebird)
        issue(errors, q.firebirdSession->origin, "Firebird session management requires the native attachment semantics");
      else if (featureStatus(target, targetLanguage, SqlFeature::FirebirdSessionManagement) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.firebirdSession->origin,
                          "Firebird session management requires Firebird 4 or later"});
    }
    if (q.db2Explain && source != target)
      issue(errors, q.db2Explain->origin, "Db2 EXPLAIN requires the native explain tables and planner semantics");
    if (q.mysqlExplain && q.mysqlExplain->olap &&
        (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.mysqlExplain->origin, "计划阶段、显示方式和执行语义需要保留源数据库方言");
    if (q.inspection && isDorisGrammar(model.sourceExtension) &&
        (q.inspection->dorisFunction || q.inspection->object == InspectionObject::Procedure) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "查询函数或存储过程定义需要保留原方言、签名与数据库范围");
    else if (q.inspection && (q.inspection->dorisBrief || !q.inspection->dorisBaseTable.empty()) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "简略表定义和同步物化视图查询需要保留原方言与基表");
    else if (q.inspection && isOlapExtension(model.sourceExtension) &&
        (source != target || model.sourceExtension != targetLanguage.extension) &&
        (olapShowListing(q.inspection->kind, model.sourceExtension) || q.inspection->target.size() == 3 ||
         q.inspection->describeAll || q.inspection->object == InspectionObject::Catalog ||
         (q.inspection->object == InspectionObject::Database && q.inspection->target.size() > 1)))
      issue(errors, q.origin, "目录查询需要保留原数据库的元数据语义");
    if (q.inspection && q.inspection->kind == InspectionKind::Indexes && q.where &&
        detail::dorisIndexListingNoFilter(targetLanguage))
      issue(errors, q.origin, "目标 Doris 版本的 SHOW INDEX 不支持 WHERE 筛选");
    if (q.inspection && dorisIndexPolicyListing(q.inspection->kind) && source == target &&
        model.sourceExtension == targetLanguage.extension &&
        !detail::dorisPolicyAvailable(targetLanguage, q.inspection->kind))
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin, "目标版本不支持该倒排索引分析组件"});
    if (q.dorisIndexPolicy) {
      const auto &policy = *q.dorisIndexPolicy;
      if (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty())
        issue(errors, policy.origin, "倒排索引组件位于服务器命名空间，不能自动转换或改写限定名");
      else if (!detail::dorisPolicyAvailable(targetLanguage, policy.listing))
        errors.push_back({DiagnosticCode::UnsupportedVersion, policy.kindRange, "目标版本不支持该倒排索引组件"});
      else if (policy.listing == InspectionKind::DorisTokenizers && detail::dorisPolicy415(targetLanguage) == false) {
        for (const auto &[key, value] : policy.properties)
          if (key == "max_ngram_diff" || (key == "type" && (value == "ik_smart" || value == "ik_max_word")))
            errors.push_back({DiagnosticCode::UnsupportedVersion, policy.propertiesRange,
                              "目标版本不支持 Doris 4.1.5 的分词器选项"});
      }
    }
    if ((q.dorisIndexBuild || (q.inspection && q.inspection->kind == InspectionKind::DorisIndexBuildJobs)) &&
        (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
      issue(errors, q.origin, "索引构建任务需要保留原方言、数据库范围和任务编号");
    if (q.olapRefresh && (source != target || model.sourceExtension != targetLanguage.extension ||
                          !options.qualifiers.empty()))
      issue(errors, q.olapRefresh->origin, "外部元数据刷新必须保留原方言和目标对象，不能自动映射目录或分区");
    if (q.olapNamespace && (source != target || model.sourceExtension != targetLanguage.extension ||
                            !options.qualifiers.empty()))
      issue(errors, q.origin, "目录或数据库切换需要保留源方言及其命名空间");
    if (q.useSchema && (source == Dialect::SQLServer || target == Dialect::SQLServer) &&
        (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.origin, "database selection requires native SQL Server session semantics");
    if (q.sqlServerSet && source != target)
      issue(errors, q.origin, "SQL Server SET options need native session semantics");
    if (q.sqlServerExecute && q.sqlServerExecute->resultSets != SqlServerResultSets::Default) {
      auto &execute = *q.sqlServerExecute;
      if (target != Dialect::SQLServer)
        issue(errors, execute.resultSetsOrigin, "EXECUTE RESULT SETS requires SQL Server's runtime result contract");
      else if (!targetLanguage.sqlServerAtLeast(11))
        errors.push_back({DiagnosticCode::UnsupportedVersion, execute.resultSetsOrigin,
                          "EXECUTE RESULT SETS requires a SQL Server 2012 or later target"});
      else if (execute.resultDefinitions && !options.qualifiers.empty()) {
        auto definitions = *execute.resultDefinitions;
        for (auto &definition : definitions) {
          if (auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
            mappedName(reference->name, reference->origin);
          } else if (auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
            for (auto &column : *columns) {
              mappedName(column.type.name, column.type.origin);
              if (column.type.sqlServerXml) {
                auto xml = *column.type.sqlServerXml;
                mappedName(xml.collection, column.type.origin);
                column.type.sqlServerXml =
                    std::make_shared<const BasicSqlServerXmlType<std::vector<std::string>>>(std::move(xml));
              }
            }
          }
        }
        execute.resultDefinitions =
            std::make_shared<const std::vector<SqlServerResultDefinition>>(std::move(definitions));
      }
    }
    if ((q.sqlServerScalarDeclarations || q.sqlServerScalarAssignment) && source != target)
      issue(errors, q.origin, "SQL Server scalar variables require a target batch or procedural scope");
    if (q.sqlServerAssignsFromSelect() && source != target)
      issue(errors, q.origin, "SQL Server SELECT assignments require the native variable and row-processing semantics");
    if (source == Dialect::SQLServer && source != target) {
      const auto requireNative = [&](const auto &assignments) {
        for (const auto &assignment : assignments)
          if (assignment.sqlServerVariable || assignment.sqlServerOperation != SqlServerScalarOperator::Assign)
            issue(errors, q.expressions.at(assignment.sqlServerVariable ? assignment.sqlServerVariable : assignment.value).origin,
                  "SQL Server compound and variable updates require exact target assignment and coercion semantics");
      };
      requireNative(q.assignments);
      for (const auto &branch : q.mergeClauses) requireNative(branch.assignments);
    }
    if (q.mysqlLoadData && source != target)
      issue(errors, q.origin, "MySQL LOAD DATA requires explicit file, encoding and duplicate-row mappings");
    if (q.mysqlFileOutput && source != target)
      issue(errors, q.mysqlFileOutput->origin, "MySQL file output requires explicit target path, file and encoding semantics");
    if (q.mysqlSelectInto && (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.mysqlSelectInto->origin,
            "MySQL SELECT INTO variables require preserving assignment scope and row-count behavior");
    if (q.mysqlExpressionWrites && !q.mysqlExpressionWrites->empty() &&
        (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.mysqlExpressionWrites->front().origin,
            "MySQL expression assignments require preserving session state and evaluation order");
    if (q.ddl && q.ddl->sqlServerSelectInto && (target != Dialect::SQLServer || targetLanguage.extension != SqlExtension::None))
      issue(errors, *q.ddl->sqlServerSelectInto, "SQL Server SELECT INTO requires native table creation semantics");
    if (q.postgresNotification && source != target)
      issue(errors, q.origin, "PostgreSQL notifications require a native channel and transaction delivery model");
    if (q.postgresRuntimeSetting && q.postgresRuntimeSetting->system) {
      const auto &options = *q.postgresRuntimeSetting->system;
      if (source != target || model.sourceExtension != targetLanguage.extension)
        issue(errors, options.origin, "ALTER SYSTEM requires the same PostgreSQL product and configuration scope");
      else if (!targetLanguage.postgresAtLeast(9))
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "ALTER SYSTEM requires PostgreSQL 9.4 or later"});
      else if ((options.cluster || options.reload || options.force) &&
               featureStatus(target, targetLanguage, SqlFeature::PolarDbAlterSystemOptions) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "ALTER SYSTEM options require PolarDB PostgreSQL 15 or later"});
    }
    if (q.postgresRuntimeSetting && q.postgresRuntimeSetting->polarPartitionValidation) {
      const auto status = featureStatus(target, targetLanguage, SqlFeature::PolarDbSkipPartitionConstraintValidation);
      if (status != FeatureStatus::Available)
        errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                       : DiagnosticCode::UnsupportedSyntax,
            q.postgresRuntimeSetting->parameterOrigin, "this partition validation parameter requires a compatible PolarDB target"});
    }
    if (q.postgresRole && source != target)
      issue(errors, q.origin, "PostgreSQL roles require explicit target account, membership and authentication mappings");
    if (q.oracleStorage) {
      if (source != target)
        issue(errors, q.origin, "Oracle storage commands need an explicit target tablespace, file and extent policy");
      else if (q.oracleStorage->guarded &&
               featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "guarded tablespace DDL requires an Oracle 19.28 or 23ai target"});
    }
    if (q.postgresEventTrigger) {
      const auto &trigger = *q.postgresEventTrigger;
      if (source != target)
        issue(errors, q.origin, "PostgreSQL event triggers require an explicit target event and callback mapping");
      else if (trigger.action == PgEventTriggerAction::Create) {
        if (trigger.event == PgEventTriggerEvent::Login && !targetLanguage.postgresAtLeast(17))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "LOGIN event triggers require a PostgreSQL 17 target"});
        else if (!trigger.executeProcedure && !targetLanguage.postgresAtLeast(11)) {
          auto downgraded = std::make_shared<ModelPgEventTrigger>(trigger);
          downgraded->executeProcedure = true;
          change(Change::TriggerCallbackSyntax, q.origin, "EXECUTE FUNCTION", "EXECUTE PROCEDURE");
          q.postgresEventTrigger = std::move(downgraded);
        }
      }
    }
    if (q.postgresForeignData) {
      if (source != target)
        issue(errors, q.origin, "PostgreSQL foreign-data commands need explicit remote server, credential and wrapper mappings");
      else if (q.postgresForeignData->connection && !targetLanguage.postgresAtLeast(19))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "foreign-data CONNECTION functions require a PostgreSQL 19 target"});
    }
    if (q.ddl && q.ddl->postgresForeignTable && source != target)
      issue(errors, q.origin, "PostgreSQL foreign tables require explicit remote connection and table mappings");
    if (q.oracleCloseLink && (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.oracleCloseLink->origin, "closing a remote database link requires a native Oracle session");
    if (q.oracleDatabaseLink) {
      if (source != target)
        issue(errors, q.origin, "Oracle database links require explicit remote connection and credential mappings");
      else if (q.oracleDatabaseLink->guarded &&
               featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.oracleDatabaseLink->nameOrigin,
                          "guarded database link DDL requires an Oracle 19.28 or 23ai+ target"});
    }
    if (q.oracleSynonym) {
      const auto &synonym = *q.oracleSynonym;
      if (source != target)
        issue(errors, q.origin, "Oracle synonyms require an explicit target name-resolution and deployment mapping");
      else if (synonym.guarded && featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, synonym.nameOrigin,
                          "guarded synonym DDL requires an Oracle 19.28 or 23ai+ target"});
      else if (synonym.sharing != OracleSynonymSharing::Default && !targetLanguage.oracleAtLeast(12))
        errors.push_back({DiagnosticCode::UnsupportedVersion, synonym.nameOrigin,
                          "Oracle synonym SHARING requires an Oracle Database 12c or later target"});
    }
    if (q.mySqlAccount && target != Dialect::MySQL)
      issue(errors, q.origin, "MySQL accounts require an explicit target authentication and authorization policy");
    if (q.mySqlReplication) {
      if (target != Dialect::MySQL) {
        issue(errors, q.origin, "MySQL replication controls have no verified target replication mapping");
      } else if (targetLanguage.mySqlVersion) {
        const auto &original = *q.mySqlReplication;
        auto mapped = std::make_shared<MySqlReplication>(original);
        selectMySqlReplicationTerminology(*mapped, targetLanguage);
        change(Change::ReplicationTerminology, q.origin,
               std::string(mySqlReplicationHead(original)), std::string(mySqlReplicationHead(*mapped)));
        for (std::size_t i = 0; i < original.resets.size(); ++i)
          change(Change::ReplicationTerminology, q.origin, std::string(mySqlReplicationResetSpelling(original.resets[i])),
                 std::string(mySqlReplicationResetSpelling(mapped->resets[i])));
        for (std::size_t i = 0; i < original.options.size(); ++i)
          change(Change::ReplicationTerminology, original.options[i].origin,
                 std::string(mySqlReplicationOptionSpelling(original.options[i])),
                 std::string(mySqlReplicationOptionSpelling(mapped->options[i])));
        q.mySqlReplication = std::move(mapped);
      }
    }
    for (auto &lock : q.rowLocks) {
      if (target != source || model.sourceExtension != targetLanguage.extension)
        issue(errors, lock.origin, "target has no proven equivalent for the source row locking semantics");
      else if (source == Dialect::MySQL)
        for (auto &name : lock.targets) mappedName(name, lock.origin);
    }
    if (!q.distinctOn.empty() && source != target) {
      if (const auto diagnostic = rewritePostgresDistinctSelection(model, q, target, targetLanguage)) {
        errors.push_back(*diagnostic);
      } else {
        change(Change::DistinctSelection, q.origin, "DISTINCT ON", "ROW_NUMBER() OVER (PARTITION BY … ORDER BY …) = 1");
        if ((target == Dialect::SQLServer || target == Dialect::MySQL) &&
            std::any_of(q.orderBy.begin(), q.orderBy.end(), [](const auto &item) {
              return item.nulls.empty() || (item.nulls == "FIRST") == item.descending;
            }))
          change(Change::NullOrdering, q.origin, "PostgreSQL NULL ordering", "CASE WHEN sort key IS NULL … END");
      }
    }
    if (q.groupQuantifier && !explicitGrouping) {
      const auto modifier = *q.groupQuantifier;
      const auto distinct = modifier.value == GroupingQuantifier::Distinct;
      const bool sets = !q.groupingSets.empty();
      const bool targetHasSets = target == Dialect::PostgreSQL || target == Dialect::SQLServer ||
                                target == Dialect::Oracle;
      const bool requiresAliasMapping = source != target && (!sets || !distinct) &&
          std::any_of(q.groupBy.begin(), q.groupBy.end(), [&](ExprId id) {
            return q.expressions.at(id).outputColumn.has_value();
          });
      if (!q.groupingSetMultiplicityResolved || (sets && !targetHasSets) || requiresAliasMapping) {
        issue(errors, modifier.origin, "target requires a proven rewrite of grouping-set multiplicity and keys");
      } else {
        change(Change::GroupingQuantifier, modifier.origin, distinct ? "GROUP BY DISTINCT" : "GROUP BY ALL",
               sets ? "GROUP BY GROUPING SETS" : "GROUP BY");
        q.groupQuantifier.reset();
      }
    }
    if (!q.sqlServerQueryHints.empty() && source != target)
      issue(errors, q.sqlServerQueryHints.front().origin, "OPTION hints require SQL Server execution semantics");
    if (q.sqlServerOutput && source != target)
      issue(errors, q.sqlServerOutput->origin, "SQL Server FOR output requires equivalent serialization or cursor semantics");
    if (q.hierarchy && source != target)
      issue(errors, q.hierarchy->connectByRange, "Oracle CONNECT BY requires a recursive rewrite preserving root selection, cycles, and sibling order");
    if (!family && q.having && q.groupBy.empty() && q.groupingSets.empty() &&
        mysqlFamily(source) != mysqlFamily(target)) {
      const auto features =
          inspectQueryFeatures(q, source, 250000, options.language.shouldStop);
      if (!features) {
        errors.push_back({DiagnosticCode::ResourceLimit, q.origin,
                          "query feature analysis stopped or exceeded limits"});
        return false;
      }
      if (!features->aggregate)
        issue(errors, q.origin,
              "HAVING without grouping/aggregates is a row filter in MySQL but "
              "an implicit group in this target/source; an explicit query "
              "rewrite is required");
    }
    if (!family &&
        (q.kind == StatementKind::Update || q.kind == StatementKind::Delete)) {
      if (!q.modifiers.empty() || q.limit || !q.orderBy.empty() ||
          !q.deleteTargets.empty())
        issue(errors, q.origin,
              "DML modifiers/multi-target/ordering/row limits need a "
              "deterministic target rewrite");
      if (q.kind == StatementKind::Update) {
        if (source == Dialect::Oracle && q.target) {
          const auto &table = *q.target;
          for (const auto &assignment : q.assignments)
            for (const auto id : assignment.targets) {
              auto &lhs = q.expressions.at(id);
              if (lhs.kind != ExprKind::Name || lhs.name.size() < 2) continue;
              const bool matchedBinding = lhs.binding && q.targetTable && lhs.binding->scope == q.id &&
                  lhs.binding->table == *q.targetTable;
              const bool matchedSpelling = table.alias.empty()
                  ? lhs.name.size() - 1 <= table.name.size() &&
                    std::equal(lhs.name.rbegin() + 1, lhs.name.rend(), table.name.rbegin())
                  : lhs.name.size() == 2 && lhs.name.front() == table.alias;
              if (!matchedBinding && !matchedSpelling) {
                issue(errors, lhs.origin, "Oracle SET qualifier could not be bound to the update target");
                continue;
              }
              lhs.name.erase(lhs.name.begin(), lhs.name.end() - 1);
              if (!lhs.nameQuoted.empty()) lhs.nameQuoted.erase(lhs.nameQuoted.begin(), lhs.nameQuoted.end() - 1);
              change(Change::UpdateTarget, lhs.origin, "Oracle qualified assignment", "target column assignment");
            }
        }
        if (mysqlFamily(source) != mysqlFamily(target) &&
            q.assignments.size() > 1) {
          // MySQL single-table assignments read earlier updated values; the
          // other baselines evaluate RHS expressions against the old row.
          // Detect dependencies instead of silently reordering or inventing
          // temporary values with different trigger/snapshot behavior.
          struct Earlier {
            std::string name;
            std::optional<ColumnBinding> binding;
          };
          std::vector<Earlier> earlier;
          auto key = [&](std::string name) {
            return mysqlFamily(source) || mysqlFamily(target) ? asciiUpper(name)
                                                              : name;
          };
          std::size_t inspected = 0;
          for (const auto &assignment : q.assignments) {
            std::vector<std::pair<QueryId, ExprId>> work{
                {q.id, assignment.value}};
            std::set<std::pair<QueryId, ExprId>> seen;
            bool dependent = false;
            while (!work.empty() && !earlier.empty()) {
              auto current = work.back();
              work.pop_back();
              if (!seen.insert(current).second)
                continue;
              if (++inspected > options.language.limits.nodes * 8) {
                errors.push_back(
                    {DiagnosticCode::ResourceLimit, q.origin,
                     "assignment dependency analysis limit exceeded"});
                return false;
              }
              if ((inspected & 127u) == 0 && options.language.shouldStop &&
                  options.language.shouldStop()) {
                errors.push_back({DiagnosticCode::Stopped, q.origin,
                                  "assignment dependency analysis stopped"});
                return false;
              }
              const auto &owner = model.queries.at(current.first - 1);
              const auto &e = owner.expressions.at(current.second);
              if (e.kind == ExprKind::Name && !e.localSymbol && !e.name.empty())
                for (const auto &old : earlier)
                  if (key(old.name) == key(e.name.back())) {
                    if (e.binding && old.binding) {
                      dependent = e.binding->scope == old.binding->scope &&
                                  e.binding->table == old.binding->table &&
                                  e.binding->column == old.binding->column;
                    } else {
                      dependent = true;
                      if (owner.id == q.id && e.name.size() > 1 && q.target) {
                        const auto targetName = q.target->alias.empty()
                                                    ? q.target->name.back()
                                                    : q.target->alias;
                        dependent =
                            key(e.name[e.name.size() - 2]) == key(targetName);
                      }
                    }
                    if (dependent)
                      break;
                  }
              if (dependent)
                break;
              for (auto operand : e.operands)
                work.push_back({owner.id, operand});
              if (e.query) {
                const auto &nested = model.queries.at(e.query - 1);
                for (ExprId id = 1; id < nested.expressions.size(); ++id)
                  work.push_back({nested.id, id});
                for (const auto &cte : nested.ctes)
                  if (cte.query) {
                    const auto &body = model.queries.at(cte.query - 1);
                    for (ExprId id = 1; id < body.expressions.size(); ++id)
                      work.push_back({body.id, id});
                  }
              }
            }
            if (dependent)
              issue(errors, q.expressions.at(assignment.value).origin,
                    "UPDATE assignment evaluation order differs: this RHS "
                    "reads a previously assigned target column; an explicit "
                    "old/new-row rewrite is required");
            for (auto id : assignment.targets) {
              const auto &lhs = q.expressions.at(id);
              if (!lhs.name.empty())
                earlier.push_back({lhs.name.back(), lhs.binding});
            }
          }
        }
        if (mysqlFamily(source) && q.sourceFrom) {
          const auto &root = q.relations.at(q.sourceFrom - 1);
          if (!root.left && !root.right && q.targetTable &&
              root.table == *q.targetTable) {
            q.sourceFrom = 0;
            change(Change::UpdateTarget,q.origin,"UPDATE table reference","UPDATE target");
          } else
            issue(errors, q.origin,
                  "joined UPDATE needs cardinality/key-based target rewriting");
        } else if (q.sourceFrom)
          issue(
              errors, q.origin,
              "UPDATE FROM joins need cardinality/key-based target rewriting");
        if (mysqlFamily(target) && !q.sourceFrom && q.targetTable) {
          ModelRelation leaf;
          leaf.table = *q.targetTable;
          q.relations.push_back(leaf);
          q.sourceFrom = RelationId(q.relations.size());
          change(Change::UpdateTarget,q.origin,"UPDATE target","UPDATE table reference");
        }
        if (target == Dialect::SQLServer && q.targetReference &&
            !q.targetReference->alias.empty())
          issue(errors, q.origin,
                "UPDATE aliases require a SQL Server FROM rewrite");
      } else if (q.sourceFrom && !rewriteJoinedDelete(q, source, target, targetLanguage, change)) {
        if (target == Dialect::Oracle && featureStatus(target, targetLanguage, SqlFeature::OracleDirectDelete) ==
              FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "direct joined DELETE requires Oracle Database 23ai or later"});
        else
          issue(errors, q.origin, "joined DELETE requires a supported single-table target and equivalent read sources");
      }
    }
    if (q.oracleErrorLogging && (source != target || model.sourceExtension != targetLanguage.extension ||
                                 !options.qualifiers.empty()))
      issue(errors, q.oracleErrorLogging->origin,
            "LOG ERRORS requires matching Oracle error-table ownership and reject-limit semantics");
    if (!family && q.kind == StatementKind::Merge)
      issue(errors, q.origin,
            "MERGE requires explicit uniqueness/cardinality, trigger and "
            "concurrency policies; dialect syntax alone does not establish an "
            "equivalent upsert");
    if (source != target && (q.identityOverride != IdentityOverride::None ||
        std::any_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &branch) {
          return branch.identityOverride != IdentityOverride::None;
        })))
      issue(errors, q.origin, "OVERRIDING requires an explicit target identity generation policy");
    if (source != target && std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
          return table.pivot != nullptr;
        }))
      issue(errors, q.origin, "PIVOT needs a target mapping for implicit groups, bucket values and aggregate result types");
    if (source!=target && std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return bool(table.unpivot); }))
      issue(errors,q.origin,"UNPIVOT requires explicit target NULL, label and output type semantics");
    if (q.pragma && source != target)
      issue(errors, q.origin, "SQLite PRAGMA settings and side effects require explicit target mapping");
    if (q.sqliteMaintenance && source != target)
      issue(errors, q.origin, "SQLite maintenance requires equivalent file, index and statistics semantics");
    if ((q.vacuum || q.postgresCluster || q.kind == StatementKind::PostgresCheckpoint) && source != target)
      issue(errors, q.origin, "PostgreSQL maintenance requires an explicit target policy for statistics, storage and transactions");
    if (q.copy) {
      const auto &copy = *q.copy;
      if (source != target)
        issue(errors, q.origin, "PostgreSQL COPY requires a matching client transfer protocol and data format");
      else if (featureStatus(target, targetLanguage, SqlFeature::PostgresCopyJson) != FeatureStatus::Available) {
        if (copy.format == CopyFormat::Json)
          errors.push_back({DiagnosticCode::UnsupportedVersion, copy.formatOrigin, "COPY FORMAT JSON requires a PostgreSQL 19 target"});
        else if (copy.forceArray == false) {
          auto native = std::make_shared<ModelCopy>(copy);
          native->forceArray.reset();
          change(Change::CopyOption, copy.forceArrayOrigin, "FORCE_ARRAY FALSE", "default row output");
          q.copy = std::move(native);
        }
      }
    }
    if (q.trigger && source != target)
      issue(errors, q.origin, "triggers need an explicit mapping for trigger rows, event timing, security, and transactional behavior");
    if(q.package && source!=target)
      issue(errors,q.origin,"Oracle packages require explicit mappings for their state, signatures, and authorization");
    if (q.ddl && !q.ddl->tableIndexes.empty() && source!=target)
      issue(errors,q.origin,"inline MySQL indexes need an explicit target deployment mapping");
    if (q.ddl && q.ddl->mysqlSpecialIndex && source != target)
      issue(errors, q.ddl->mysqlSpecialIndex->origin,
            "FULLTEXT and SPATIAL indexes need an explicit target access method and parser mapping");
    if (q.postgresExtension && (source != target || !usesCoreSqlGrammar(targetLanguage.extension)))
      issue(errors, q.postgresExtension->origin, "PostgreSQL extension changes require native installation and ownership semantics");
    if (q.postgresExtension && q.postgresExtension->member && target == Dialect::PostgreSQL &&
        !targetLanguage.postgresAtLeast(11) &&
        (q.postgresExtension->member->kind == PgExtensionMemberKind::Procedure ||
         q.postgresExtension->member->kind == PgExtensionMemberKind::Routine))
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.postgresExtension->member->origin,
                        "extension procedure and routine members require PostgreSQL 11 or later"});
    if (q.ddl && q.ddl->object == ObjectKind::View && q.kind == StatementKind::Alter &&
        source == Dialect::PostgreSQL && !q.source &&
        (q.ddl->postgresViewOwner || q.ddl->postgresViewSchema || !q.ddl->actions.empty())) {
      const auto &ddl = *q.ddl;
      if (target != Dialect::PostgreSQL || targetLanguage.extension != SqlExtension::None)
        issue(errors, q.origin, "PostgreSQL 视图维护需要明确映射目标操作");
      else if (!ddl.actions.empty() && ddl.actions.front().kind == AlterKind::RenameColumn &&
               !targetLanguage.postgresAtLeast(13))
        errors.push_back({DiagnosticCode::UnsupportedVersion, ddl.actions.front().origin,
                          "ALTER VIEW RENAME COLUMN 需要 PostgreSQL 13 或更高版本"});
      else if (ddl.postgresViewOwner && ddl.postgresViewOwner->kind == PgRoleReferenceKind::CurrentRole &&
               !targetLanguage.postgresAtLeast(14))
        errors.push_back({DiagnosticCode::UnsupportedVersion, ddl.postgresViewOwner->origin,
                          "OWNER TO CURRENT_ROLE 需要 PostgreSQL 14 或更高版本"});
    }
    if (q.ddl && q.ddl->postgresRecursiveView &&
        (target != Dialect::PostgreSQL || targetLanguage.extension != SqlExtension::None))
      issue(errors, *q.ddl->postgresRecursiveView, "递归视图需要保留其递归工作表和显式输出列");
    if (q.ddl && q.ddl->postgresViewOptions) {
      const auto &options = *q.ddl->postgresViewOptions;
      if (target != Dialect::PostgreSQL || targetLanguage.extension != SqlExtension::None)
        issue(errors, options.origin, "转换视图前需要明确映射 PostgreSQL 安全与检查选项");
      else if (!targetLanguage.postgresAtLeast(15) &&
               (options.securityInvoker || std::find(options.reset.begin(), options.reset.end(),
                                                      PgViewOptionKey::Invoker) != options.reset.end()))
        errors.push_back({DiagnosticCode::UnsupportedVersion, options.origin,
                          "security_invoker 需要 PostgreSQL 15 或更高版本"});
    }
    if (q.ddl && model.sourceExtension == SqlExtension::Doris && source == target &&
        targetLanguage.extension == model.sourceExtension) {
      const auto checkIndex = [&](const std::shared_ptr<const DorisIndexOptions> &index) {
        if (index && (index->type == DorisIndexType::Inverted || index->type == DorisIndexType::Implicit)) {
          for (const auto &entry : index->properties) {
            const auto key = asciiUpper(entry.first);
            if ((key == "ANALYZER" && !detail::dorisPolicyAvailable(targetLanguage, InspectionKind::DorisAnalyzers)) ||
                (key == "NORMALIZER" && !detail::dorisPolicyAvailable(targetLanguage, InspectionKind::DorisNormalizers)))
              errors.push_back({DiagnosticCode::UnsupportedVersion, index->propertiesRange,
                                "目标 Doris 版本不支持该倒排索引组件"});
          }
        }
        if (index && detail::dorisIndexUnavailable(targetLanguage, index->type))
          errors.push_back({DiagnosticCode::UnsupportedVersion, index->typeRange,
                            std::string("目标 Doris 版本不支持索引类型 ") + dorisIndexTypeName(index->type)});
      };
      checkIndex(q.ddl->dorisIndex);
      for (const auto &index : q.ddl->tableIndexes) checkIndex(index.doris);
      for (const auto &action : q.ddl->actions)
        if (action.index) checkIndex(action.index->doris);
    }
    if (q.ddl && isOlapExtension(model.sourceExtension) &&
        (source != target || targetLanguage.extension != model.sourceExtension)) {
      const auto collection = [](const auto &column) {
        return column.type.arrayDimensions || column.type.structured;
      };
      if (std::any_of(q.ddl->definitions.begin(), q.ddl->definitions.end(), collection) ||
          std::any_of(q.ddl->actions.begin(), q.ddl->actions.end(), [&](const auto &action) {
            return action.column && collection(*action.column);
          }))
        issue(errors, q.origin, "跨方言转换集合字段需要显式的类型映射");
    }
    if (q.ddl && isOlapExtension(model.sourceExtension) &&
        (source != target || targetLanguage.extension != model.sourceExtension) &&
        (q.ddl->object == ObjectKind::Index || !q.ddl->tableIndexes.empty() ||
         std::any_of(q.ddl->actions.begin(), q.ddl->actions.end(), [](const auto &action) {
           return action.kind == AlterKind::AddIndex || action.kind == AlterKind::DropIndex;
         })))
      issue(errors, q.origin, isDorisGrammar(model.sourceExtension)
          ? "Doris / SelectDB 索引需要显式映射索引方法和属性"
          : "StarRocks indexes require explicit access method and property mappings");
    if (q.ddl && q.ddl->olap && q.ddl->olap->view &&
        (source != target || model.sourceExtension != SqlExtension::StarRocks ||
         targetLanguage.extension != SqlExtension::StarRocks))
      issue(errors, q.origin, "StarRocks materialized views require explicit refresh, layout and partition mappings");
    if (q.ddl && q.ddl->postgresRefresh && (source != target || !usesCoreSqlGrammar(targetLanguage.extension)))
      issue(errors, q.ddl->postgresRefresh->origin, "materialized view refresh requires matching concurrency and population semantics");
    if (q.mysqlSignal && source != target)
      issue(errors, q.mysqlSignal->origin, "SIGNAL requires an explicit target mapping for SQLSTATE severity and diagnostics");
    if (q.ddl && q.ddl->oraclePartitionOperation && source != target)
      issue(errors, q.ddl->oraclePartitionOperation->origin,
            "Oracle partition maintenance needs a target mapping for row routing, locking and index maintenance");
    if (q.ddl && q.ddl->oraclePartition) {
      const auto &partition = *q.ddl->oraclePartition;
      if (source != target)
        issue(errors, partition.origin, "Oracle partition layout requires a target policy for boundaries, storage and row movement");
      else {
        const auto multiColumnList = [](const auto &key) {
          return key.method == OraclePartitionMethod::List && key.columns.size() > 1;
        };
        if ((!targetLanguage.oracleAtLeast(11) &&
             (partition.key.method == OraclePartitionMethod::System || partition.interval)) ||
            (!supportsOracleMultiColumnList(targetLanguage) &&
             (partition.automaticList || multiColumnList(partition.key) ||
              (partition.subpartitionKey && multiColumnList(*partition.subpartitionKey)))))
          errors.push_back({DiagnosticCode::UnsupportedVersion, partition.origin,
                            "Oracle target version cannot represent this partition layout"});
      }
    }
    if (q.ddl && q.ddl->oracleIndex && source != target)
      issue(errors, q.ddl->oracleIndex->origin,
            "Oracle bitmap, physical index options and maintenance require an explicit target mapping");
    if (q.ddl && q.ddl->oracleDomainIndex && source != target)
      issue(errors, q.ddl->oracleDomainIndex->origin,
            "Oracle domain indexes require an explicit mapping of the target access method and cartridge parameters");
    if (q.ddl && (source != target || model.sourceExtension != targetLanguage.extension) &&
        (q.ddl->mysqlIndexMethod != TableIndexMethod::Default || q.ddl->mysqlIndexComment))
      issue(errors, q.origin, "转换索引访问方法或注释需要明确的目标方言映射");
    if (q.ddl && source != target)
      for (const auto &action : q.ddl->actions)
        if (mysqlIndexAlteration(action.kind))
          issue(errors, action.origin, "ALTER INDEX actions require a matching access method and deployment policy");
    if (q.ddl && q.ddl->mysqlViewOptions && source != target)
      issue(errors, q.origin, "view algorithm, definer and security require an explicit target mapping");
    if (q.ddl && q.ddl->duckDbMacro &&
        (source != target || model.sourceExtension != targetLanguage.extension ||
         !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::DuckDbMacros)))
      issue(errors, q.origin, "a DuckDB macro requires a target with the same macro expansion semantics");
    if (q.ddl && q.ddl->mysqlLoadableFunction && source != target)
      issue(errors,q.origin,"loadable functions require a target library and deployment mapping");
    if (q.ddl && q.ddl->virtualTable && source != target)
      issue(errors, q.origin, "SQLite virtual tables require matching target modules and argument semantics");
    if (q.inspection && source != target)
      issue(errors, q.origin, "administrative inspection output, privileges and version semantics require explicit target mapping");
    if (q.inspection && q.inspection->object == InspectionObject::Sequence && source == target &&
        featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
      errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                        "SHOW CREATE SEQUENCE requires MariaDB 10.3 or later"});
    if (q.inspection && source == Dialect::MySQL && source == target && targetLanguage.mySqlVersion &&
        (q.inspection->kind == InspectionKind::BinaryLogStatus || q.inspection->kind == InspectionKind::BinaryLogs)) {
      auto &inspection = *q.inspection;
      const bool writtenLegacy = inspection.legacyReplicationTerminology;
      if (targetLanguage.mySqlAtLeast(8, 4)) inspection.legacyReplicationTerminology = false;
      else if (inspection.kind == InspectionKind::BinaryLogStatus && !targetLanguage.mySqlAtLeast(8, 2))
        inspection.legacyReplicationTerminology = true;
      if (writtenLegacy != inspection.legacyReplicationTerminology)
        change(Change::InspectionSyntax, q.origin,
               mysqlReplicationInspectionName(inspection.kind, writtenLegacy),
               mysqlReplicationInspectionName(inspection.kind, inspection.legacyReplicationTerminology));
    }
    if (q.mySqlQueryGroup) {
      if (source != target || targetLanguage.extension != SqlExtension::None)
        issue(errors, q.mySqlQueryGroup->origin, q.mySqlQueryGroup->layeredTail
            ? "parenthesized query tails require an exact target ordering and limit policy"
            : "nested MySQL WITH clauses require a target scope mapping");
      else if (q.mySqlQueryGroup->layeredTail &&
               featureStatus(target, targetLanguage, SqlFeature::MySqlLayeredQueryTail) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.mySqlQueryGroup->origin,
                          "defined semantics for layered query tails require MySQL 8.0.31"});
      else if (!q.mySqlQueryGroup->layeredTail && !targetLanguage.mySqlAtLeast(8, 0, 22))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.mySqlQueryGroup->origin,
                          "nested WITH on a parenthesized query requires MySQL 8.0.22"});
    }
    if (q.setOperation && q.setOperation->mySqlSharedCtes &&
        (source != target || targetLanguage.extension != SqlExtension::None))
      issue(errors, q.setOperation->origin, "shared MySQL WITH bindings between set operands require a target scope mapping");
    if (q.setOperation && q.setOperation->kind != SetKind::Union) {
      const auto &set = *q.setOperation;
      if (target == Dialect::MySQL &&
          featureStatus(target, targetLanguage, SqlFeature::MySqlIntersectExcept) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, set.origin, "INTERSECT and EXCEPT require MySQL 8.0.31 or later"});
      if (set.all) {
        if (target == Dialect::Oracle && targetLanguage.extension != SqlExtension::Dameng &&
            featureStatus(target, targetLanguage, SqlFeature::OracleModernSetOperators) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, set.origin, "INTERSECT ALL and MINUS ALL require Oracle 21c or later"});
        else if (!supportsSetAll({target, targetLanguage.extension}, set.kind))
          issue(errors, set.origin, "target has no native ALL form preserving duplicate counts");
        else if (source != target) {
          if (!exactSetArm(model, set.left, exactSetArms) || !exactSetArm(model, set.right, exactSetArms))
            issue(errors, set.origin, "ALL set conversion requires signed integer or NULL values with matching equality semantics");
        }
      }
    }
    if (source != target && q.setOperation && q.setOperation->recursive)
      issue(errors, q.origin, "recursive CTE conversion requires matching seed type, iteration and termination semantics");
    if (source != target && std::any_of(q.ctes.begin(), q.ctes.end(), [](const auto &cte) {
          return cte.materialization != CteMaterialization::Default;
        }))
      issue(errors, q.origin, "CTE materialization and evaluation sharing require matching target semantics");
    if (source != target && (source == Dialect::Trino || target == Dialect::Trino) &&
        q.kind != StatementKind::Select)
      issue(errors, q.origin, "cross-engine Trino writes require connector-specific DDL, DML and transaction mappings");
    const bool dmSource = model.sourceExtension == SqlExtension::Dameng;
    const bool convertLiteralNulls = (source == Dialect::Oracle || source == Dialect::SQLServer) &&
        target == Dialect::PostgreSQL &&
        (dmSource || model.sourceExtension == SqlExtension::None) && targetLanguage.extension == SqlExtension::None;
    const auto nativeNulls = convertLiteralNulls && source == Dialect::Oracle
                                 ? oracleNullTransfers(model, q) : std::vector<bool>{};
    const auto transferableNull = [&](const ModelExpression &e) {
      const auto id = static_cast<std::size_t>(&e - q.expressions.data());
      return id < nativeNulls.size() && nativeNulls[id];
    };
    const auto decodeToCase = [&](const ModelExpression &e) {
      return convertLiteralNulls && source == Dialect::Oracle && e.kind == ExprKind::Call &&
          e.name.size() == 1 && asciiUpper(e.name.front()) == "DECODE" &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && !e.routineResolved;
    };
    // A projected literal has no enclosing operator with additional
    // coercions. Nested queries and set operands can impose another type.
    std::vector<bool> projectedTemporal;
    std::set<ExprId> consumedConstructors;
    const bool wideOffsets = options.language.sqlServerMajor && options.language.sqlServerAtLeast(17);
    const bool nativeOracle = source == Dialect::Oracle && model.sourceExtension == SqlExtension::None;
    const bool nativeTsql = source == Dialect::SQLServer && model.sourceExtension == SqlExtension::None;
    const bool nativeMySql = model.sourceProfile(q) == DialectProfile{Dialect::MySQL};
    if ((dmSource || nativeOracle || nativeTsql || nativeMySql) &&
        target == Dialect::PostgreSQL && targetLanguage.extension == SqlExtension::None &&
        model.size() == 1 && !q.setOperation && q.kind == StatementKind::Select) {
      for (const auto &column : q.projections) {
        const auto id = column.expression;
        const auto &literal = q.expressions.at(id);
        if (nativeOracle && literal.kind == ExprKind::Call &&
            (oracleCalendarDate(model, q, literal) || oracleRoundedNumber(model, q, literal))) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = true;
          for (const auto arg : literal.operands) projectedTemporal.at(arg) = true;
          continue;
        }
        if (nativeTsql || nativeMySql) {
          if (literal.kind != ExprKind::Call) continue;
          const auto built = nativeTsql ? sqlServerConstructedValue(model, q, literal, wideOffsets) : std::nullopt;
          if (nativeTsql ? (built && built->mapsToPostgres()) || sqlServerCalendarInteger(model, q, literal) :
              (mySqlCalendarInteger(model, q, literal) || mySqlCalendarDate(model, q, literal))) {
            if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
            projectedTemporal[id] = true;
            // A proven calendar projection consumes these literal inputs.
            // Never convert an unsupported timestamp independently.
            for (const auto arg : literal.operands) {
              projectedTemporal.at(arg) = true;
              // Preserve the whole proven constructor subtree until its
              // projection is rewritten, including DATETRUNC over EOMONTH.
              if (nativeTsql && q.expressions.at(arg).kind == ExprKind::Call) {
                std::vector<ExprId> pending{arg};
                while (!pending.empty()) {
                  const auto next = pending.back();
                  pending.pop_back();
                  if (!consumedConstructors.insert(next).second) continue;
                  for (const auto part : q.expressions.at(next).operands)
                    if (q.expressions.at(part).kind == ExprKind::Call) pending.push_back(part);
                }
              }
            }
          }
          continue;
        }
        if (dmSource && literal.kind == ExprKind::Call &&
            (damengTemporalValue(model, q, literal) ||
             (literal.name.size() == 1 && (literal.name.front() == "DATEPART" || literal.name.front() == "DATE_PART" ||
                                           literal.name.front() == "TIMESTAMPDIFF") &&
              damengCalendarInteger(model, q, literal)))) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = true;
          for (const auto arg : literal.operands) {
            projectedTemporal.at(arg) = true;
            if (q.expressions.at(arg).kind == ExprKind::TypedLiteral) consumedConstructors.insert(arg);
          }
          continue;
        }
        if (const auto dates = damengDayDifference(model, q, literal)) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = projectedTemporal[dates->minuend] = projectedTemporal[dates->subtrahend] = true;
          continue;
        }
        if (literal.kind != ExprKind::Interval && !(dmSource && portableDamengTemporalLiteral(model, literal))) continue;
        if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
        projectedTemporal[id] = true;
      }
    }
    const bool nativePgCalendar = model.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL};
    if (nativePgCalendar && target == Dialect::SQLServer && targetLanguage.extension == SqlExtension::None &&
        model.size() == 1 && !q.setOperation && q.kind == StatementKind::Select) {
      for (const auto &column : q.projections) {
        const auto &call = q.expressions.at(column.expression);
        if (!postgresCalendarInteger(model, q, call)) continue;
        if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
        projectedTemporal[column.expression] = true;
        for (const auto id : call.operands) projectedTemporal.at(id) = true;
      }
    }
    const auto transferableTemporal = [&](const ModelExpression &e) {
      const auto id = static_cast<std::size_t>(&e - q.expressions.data());
      return id < projectedTemporal.size() && projectedTemporal[id];
    };
    if (model.sourceExtension == SqlExtension::Dameng &&
        targetLanguage.extension != SqlExtension::Dameng) {
      if (q.kind != StatementKind::Select || q.hierarchy || !q.rowLocks.empty())
        issue(errors, q.origin, "Dameng conversion of writes, hierarchy or locking requires native semantic mapping");
      if (q.limitUnit == RowLimitUnit::Percent || (q.limitWithTies && q.orderBy.empty()))
        issue(errors, q.origin, "Dameng TOP percent or unordered ties requires native row-selection semantics");
      for (const auto &expression : q.expressions) {
        const bool pseudocolumn = expression.kind == ExprKind::Name && expression.name.size() == 1 &&
            (expression.name.front() == "ROWNUM" || expression.name.front() == "ROWID");
        const bool unmappedCall = expression.kind == ExprKind::Call && !transferableTemporal(expression) &&
            !decodeToCase(expression) &&
            !transferableNull(expression) &&
            !(convertLiteralNulls && (literalNullChoice(model.sourceProfile(), q, expression) ||
                                       integerExtremum(model.sourceProfile(q), q, expression)));
        if (expression.kind == ExprKind::TypedLiteral) {
          if (!transferableTemporal(expression))
            issue(errors, expression.origin, "Dameng temporal conversion requires a direct ISO literal projection "
                  "in the Gregorian range without a zone and at most six fractional digits, targeting PostgreSQL");
          continue;
        }
        if (expression.castType || unmappedCall || pseudocolumn)
          issue(errors, expression.origin, "Dameng casts, routines and pseudocolumns require an explicit type mapping");
      }
    }
    if (source != target) {
      bool convertedRowsRange = false;
      if (q.rowNumberRange) {
        const auto range = *q.rowNumberRange;
        auto &firstValue = q.expressions.at(range.first);
        auto &lastValue = q.expressions.at(range.last);
        const auto first = exactSignedIntegerLiteral(q, range.first, false);
        const auto last = exactSignedIntegerLiteral(q, range.last, false);
        if (source == Dialect::Firebird && target == Dialect::PostgreSQL &&
            targetLanguage.extension == SqlExtension::None && q.kind == StatementKind::Select &&
            !q.orderBy.empty() && first && last && *first >= 1 && *last >= *first &&
            firstValue.kind == ExprKind::Number && lastValue.kind == ExprKind::Number) {
          const auto offset = *first - 1;
          const auto count = *last - *first + 1;
          change(Change::Pagination, range.origin, "ROWS " + firstValue.value + " TO " + lastValue.value,
                 "LIMIT " + std::to_string(count) + " OFFSET " + std::to_string(offset));
          firstValue.value = std::to_string(offset);
          lastValue.value = std::to_string(count);
          q.offset = range.first;
          q.limit = range.last;
          q.limitSyntax = LimitSyntax::LimitOffset;
          q.rowNumberRange.reset();
          convertedRowsRange = true;
        } else {
          issue(errors, range.origin,
                "inclusive ROWS TO converts to PostgreSQL for an ordered SELECT with positive, ascending integer bounds");
        }
      }
      if ((source == Dialect::Firebird || target == Dialect::Firebird) &&
          (q.kind == StatementKind::Update || q.kind == StatementKind::Delete) &&
          (q.limit || q.offset || !q.orderBy.empty()))
        issue(errors, q.origin, "ordered or bounded Firebird writes require explicit target row selection");
      if (target == Dialect::Firebird && q.setOperation) {
        if (q.setOperation->kind != SetKind::Union)
          issue(errors, q.origin, "Firebird only supports the UNION set operator");
        for (const auto &order : q.orderBy) {
          const auto &key = q.expressions.at(order.expression);
          if (key.kind != ExprKind::Number || !key.outputColumn)
            issue(errors, key.origin, "Firebird UNION ordering requires an output column position");
        }
      }
      if (q.limitUnit == RowLimitUnit::Percent)
        issue(errors, q.origin, "Oracle percentage pagination requires matching percentage, offset and ties semantics");
      if (q.limit || q.offset) {
        const auto simple=[&](ExprId id) {
          if (!id) return true;
          const auto &bound=q.expressions.at(id);
          return bound.kind==ExprKind::Number && !bound.value.empty() &&
              bound.value.find_first_not_of("0123456789")==std::string::npos &&
              bool(exactSignedIntegerLiteral(q,id,false));
        };
        if (!simple(q.limit) || !simple(q.offset))
          issue(errors,q.origin,"non-literal, NULL or dynamic pagination requires an explicit numeric, null and target grammar mapping");
      }
      if (!convertedRowsRange && (q.limit || q.offset)) {
        const auto pagination = [&](Dialect dialect) -> std::string {
          return canonicalPaginationDescription(dialect, q.limit != 0, q.offset != 0, q.limitWithTies);
        };
        auto written=pagination(source);
        if(q.limitSyntax==LimitSyntax::CommaLimit)written="LIMIT offset, count";
        else if(q.limitSyntax==LimitSyntax::Top && model.sourceExtension == SqlExtension::Dameng)written="TOP";
        else if(q.limitSyntax==LimitSyntax::FirebirdFirstSkip)
          written=q.limit ? (q.offset ? "FIRST … SKIP" : "FIRST") : "SKIP";
        else if(q.limitSyntax==LimitSyntax::FirebirdRows)written="ROWS";
        else if(q.limitSyntax==LimitSyntax::Fetch) {
          if(q.limitWithTies)written="FETCH FIRST … WITH TIES";
          else if(q.offset && q.limit)written="OFFSET … ROWS FETCH NEXT";
          else written=q.limit?"FETCH NEXT":"OFFSET … ROWS";
        }
        change(Change::Pagination,q.origin,std::move(written),pagination(target));
      }
      if (q.limitWithTies) {
        const auto literal = [&](ExprId id) {
          const auto value = exactSignedIntegerLiteral(q, id, false);
          return value && *value >= 0;
        };
        const bool compatibleKeys = std::all_of(q.orderBy.begin(), q.orderBy.end(), [&](const auto &order) {
          const auto &key = q.expressions.at(order.expression);
          const auto id = key.outputColumn ? q.projections.at(*key.outputColumn).expression : order.expression;
          if (exactSignedIntegerLiteral(q, id, false)) return true;
          const auto &type = model.types.get(q.expressions.at(id).sqlType);
          return type.family == TypeFamily::Integer && type.bits && !type.arrayDimensions &&
                 type.unsignedInteger == false && type.opaqueName.empty();
        });
        if ((target != Dialect::PostgreSQL && target != Dialect::Oracle && target != Dialect::SQLServer) ||
            q.orderBy.empty() || !compatibleKeys || !literal(q.limit) || (q.offset && !literal(q.offset)) ||
            (target == Dialect::SQLServer && (q.offset || q.setOperation)))
          issue(errors, q.origin, "WITH TIES requires matching ordered integer keys, literal bounds and target pagination");
      }
      if (std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) { return table.jsonTable != nullptr; }))
        issue(errors, q.origin, "JSON_TABLE path and conversion behavior require a native target implementation");
      for (const auto &cte : q.ctes) {
        if (cte.search) issue(errors, cte.search->origin, "CTE SEARCH requires native traversal order and record types");
        if (cte.cycle) issue(errors, cte.cycle->origin, "CTE CYCLE requires matching traversal termination and path types");
      }
      if (source == Dialect::PostgreSQL && q.recursiveWith) {
        // Lowering assigns query IDs to WITH definitions in dependency order.
        // The target receives that order when dropping the source RECURSIVE syntax.
        std::stable_sort(q.ctes.begin(), q.ctes.end(),
                         [](const auto &a, const auto &b) { return a.query < b.query; });
      }
      if(q.recursiveWith)
        change(Change::CteSyntax,q.origin,"WITH RECURSIVE","WITH");
      q.recursiveWith = false;
      if (target != Dialect::PostgreSQL && target != Dialect::SQLServer && target != Dialect::Oracle &&
          std::any_of(q.relations.begin(), q.relations.end(), [](const auto &r) { return r.lateral; }))
        issue(errors, q.origin, "lateral scope and null extension are not mapped for this target dialect");
      if (q.valuesQuery) {
        if (portableValueTables.count(q.id)) {
          const auto before = q.sqlServerValueConstructor?"T-SQL table value constructor":"VALUES query";
          q.sqlServerValueConstructor = target == Dialect::SQLServer;
          change(Change::DerivedValues,q.origin,before,
                 q.sqlServerValueConstructor?"T-SQL table value constructor":"VALUES query");
        } else
          issue(errors, q.origin, "VALUES query conversion requires compatible column names and coercion");
      }
      if (source == Dialect::PostgreSQL) for (auto &cte : q.ctes) {
        if (cte.columns.empty() || cte.search || cte.cycle) continue;
        if (!cte.definition || !cte.definition->arityKnown || !cte.definition->complete) {
          issue(errors, q.origin, "target requires one alias per CTE column; all source output names must be known");
          continue;
        }
        if (cte.columns.size() == cte.definition->columns.size()) continue;
        std::set<std::string> names;
        std::vector<std::string> expanded;
        for (const auto &column : cte.definition->columns) {
          if (!names.insert(asciiUpper(column.name)).second) {
            issue(errors, q.origin, "cannot expand a partial CTE column list with potentially ambiguous names");
            break;
          }
          expanded.push_back(column.name);
        }
        if (expanded.size() == cte.definition->columns.size()) {
          change(Change::CteSyntax,q.origin,joinNames(cte.columns,", "),joinNames(expanded,", "));
          cte.columns = std::move(expanded);
        }
      }
      for (const auto &table : q.tables) {
        if (table.columnAliases.empty()) continue;
        if (!allowsDerivedColumnAliases(target))
          issue(errors, q.origin, "target does not support the derived column alias list");
        else if (target != Dialect::PostgreSQL &&
                 (!table.definition || !table.definition->arityKnown ||
                  table.definition->columns.size() != table.columnAliases.size()))
          issue(errors, q.origin, "target requires one derived alias per column; source has a partial alias list");
      }
      if (q.tableQuery == TableQuerySyntax::Only || q.tableQuery == TableQuerySyntax::IncludeDescendants)
        issue(errors, q.origin, "TABLE inheritance modifiers require an equivalent target inheritance model");
      if ((q.targetReference && q.targetReference->inheritance != TableInheritance::Default) ||
          std::any_of(q.tables.begin(), q.tables.end(),
                      [](const auto &table) { return table.inheritance != TableInheritance::Default; }))
        issue(errors, q.origin, "explicit relation inheritance requires matching parent/child scan semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return table.sampling.has_value(); }))
        issue(errors,q.origin,"TABLESAMPLE requires equivalent native sampling and seed semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return table.rowMatch.has_value(); }))
        issue(errors,q.origin,"MATCH_RECOGNIZE requires equivalent target row pattern semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) {
            return !table.integerSeries && (table.postgresFunction!=PostgresRowFunction::None || bool(table.postgresTableFunction));
          }))
        issue(errors,q.origin,"PostgreSQL set-returning function requires equivalent target row-source semantics");
      if (std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
            return !table.integerSeries && bool(table.sqlServerFunction);
          }))
        issue(errors, q.origin, "SQL Server table-valued function requires equivalent target row-source semantics");
      if(q.tableQuery==TableQuerySyntax::Table)
        change(Change::TableShorthand,q.origin,"TABLE relation","SELECT * FROM relation");
      q.tableQuery = TableQuerySyntax::None;
    }
    if (q.oracleRoutineLink && (source != target || targetLanguage.extension != model.sourceExtension ||
                                !options.qualifiers.empty()))
      issue(errors, q.oracleRoutineLink->origin, "remote modules require a database link and signature mapping");
    else if (q.damengCall && (source != target || targetLanguage.extension != model.sourceExtension))
      issue(errors, q.origin, "Dameng module invocation requires a target signature and return-value policy");
    else if (!family && q.kind == StatementKind::Call)
      issue(errors, q.origin,
            "CALL/EXEC procedure calling conventions need signature/context "
            "mapping");
    if (!family && std::any_of(q.conflicts.begin(), q.conflicts.end(), [](const ModelConflict &arm) {
          return arm.action != ConflictClause::Action::None && arm.action != ConflictClause::Action::Select;
        }))
      issue(errors, q.origin,
            "upsert conflict targets and unique-key behavior have no automatic "
            "equivalent");
    for (const auto &arm : q.conflicts) {
      if (targetLanguage.extension == SqlExtension::OpenGauss &&
          arm.action != ConflictClause::Action::None && !isDuplicateKeyAction(arm.action) &&
          featureStatus(target, targetLanguage, SqlFeature::OpenGaussOnConflict) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, arm.origin, "ON CONFLICT requires openGauss 7 or later"});
      if (arm.action == ConflictClause::Action::Select &&
          featureStatus(target, targetLanguage, SqlFeature::PostgresConflictSelect) != FeatureStatus::Available) {
        errors.push_back({target == Dialect::PostgreSQL ? DiagnosticCode::UnsupportedVersion :
                                                         DiagnosticCode::UnsupportedSyntax,
                          arm.actionRange, "atomic INSERT or SELECT requires a compatible PostgreSQL 19 target"});
      }
    }
    if (q.mySqlDelayed && source == target && options.language.mySqlVersion && targetLanguage.mySqlVersion &&
        options.language.mySqlAtLeast(5, 7) != targetLanguage.mySqlAtLeast(5, 7))
      issue(errors, *q.mySqlDelayed, "the target MySQL version changes whether DELAYED actually queues rows");
    if (q.mySqlDelayed && source != target) {
      if (q.replaceExisting || !q.modifiers.empty() || !q.conflicts.empty() ||
          q.insertSource == InsertSource::Assignments || target == Dialect::MariaDB ||
          !options.language.mySqlVersion || !options.language.mySqlAtLeast(5, 7))
        issue(errors, *q.mySqlDelayed, "DELAYED needs a verified synchronous source with portable INSERT semantics");
      else {
        change(Change::LegacyInsertDelayed, *q.mySqlDelayed, "INSERT DELAYED (legacy warning)", "INSERT");
        q.mySqlDelayed.reset();
      }
    }
    if (source != target && q.replaceExisting)
      issue(errors, q.origin, "REPLACE requires explicit mapping of unique keys, delete triggers and insert defaults");
    if (q.cockroachUpsert && !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachUpsert))
      issue(errors, *q.cockroachUpsert,
            "CockroachDB UPSERT needs an explicit mapping for its primary key and omitted column defaults");
    if (q.cockroachReturningNothing &&
        !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachReturningNothing))
      issue(errors, *q.cockroachReturningNothing, "RETURNING NOTHING needs native CockroachDB write output");
    if (q.postgresExplain && (!usesCoreSqlGrammar(model.sourceExtension) ||
                             !usesCoreSqlGrammar(targetLanguage.extension))) {
      if (source != target || model.sourceExtension != targetLanguage.extension)
        issue(errors, q.origin, "EXPLAIN requires the original product's plan semantics");
      else if (model.sourceExtension == SqlExtension::YugabyteDb &&
               featureStatus(target, targetLanguage, SqlFeature::YugabyteExplainPlanIds) == FeatureStatus::RequiresNewerVersion &&
               std::any_of(q.postgresExplain->options.begin(), q.postgresExplain->options.end(), [](const auto &option) {
                 return option.kind == PgExplainOptionKind::QueryIdentifier || option.kind == PgExplainOptionKind::PlanIdentifier;
               }))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "EXPLAIN QUERYID and PLANID require YugabyteDB 2025.2.3 or later"});
      if (q.postgresExplain->sourceForIdentifiers && !options.qualifiers.empty())
        issue(errors, q.origin, "changing qualifiers would change the query and plan identifiers");
    }
    if (q.oceanBaseExplain && (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.oceanBaseExplain->origin, "OceanBase EXPLAIN requires matching tenant mode and plan output");
    if (q.trinoExplain && target != Dialect::Trino)
      issue(errors, q.trinoExplain->origin, "Trino EXPLAIN requires native distributed, validation and analysis modes");
    if (q.damengExplain && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, q.damengExplain->origin, "Dameng EXPLAIN requires native plan output and persistence");
    if (q.damengReadOnly && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, *q.damengReadOnly, "Dameng FOR READ ONLY requires a target cursor policy");
    if (q.firebirdUpsert && target != Dialect::Firebird)
      issue(errors, q.firebirdUpsert->origin, "Firebird UPDATE OR INSERT can update multiple NULL-matching rows");
    if (q.firebirdReturning && target != Dialect::Firebird)
      issue(errors, *q.firebirdReturning, "Firebird RETURNING requires native row versions and affected-row output");
    if (q.cockroachExplain) {
      if (!hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachExplain))
        issue(errors, q.origin, "CockroachDB EXPLAIN requires a target with equivalent plan semantics");
      else if (q.cockroachExplain->mode == CockroachExplainMode::Fingerprint) {
        if (featureStatus(target, targetLanguage, SqlFeature::CockroachExplainFingerprint) == FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "EXPLAIN (FINGERPRINT) requires CockroachDB 26.1 or later"});
        if (!options.qualifiers.empty())
          issue(errors, q.origin, "changing qualifiers would change the statement used for the fingerprint");
      }
    }
    if (q.systemTime && !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachHistoricalRead))
      issue(errors, q.expressions.at(q.systemTime).origin, "AS OF SYSTEM TIME requires a target with equivalent historical reads");
    if (source == Dialect::SQLite && source != target &&
        std::any_of(q.modifiers.begin(), q.modifiers.end(), [](const auto &modifier) {
          return modifier.rfind("OR ", 0) == 0;
        }))
      issue(errors, q.origin, "SQLite conflict algorithms require a target constraint and transaction policy");
    if (q.transaction && (source != target || (model.sourceExtension == SqlExtension::CockroachDb &&
                                               targetLanguage.extension != SqlExtension::CockroachDb)))
      issue(errors, q.origin, "transaction controls require explicit session, DDL and savepoint policy for the target");
    if (source != target && q.prepared)
      issue(errors, q.origin, "prepared statements require a target session and parameter-binding policy");
    if (source != target && q.role)
      issue(errors, q.origin, "MySQL role controls require a target account and privilege mapping");
    if (source != target && !mysqlFamily(target) &&
        (q.fixedJoinOrder || std::any_of(q.relations.begin(), q.relations.end(),
                                        [](const auto &relation) { return relation.fixedOrder; })))
      issue(errors, q.origin, "fixed join order has no equivalent directive in the target dialect");
    if (source == Dialect::SQLite && source != target &&
        std::any_of(q.relations.begin(), q.relations.end(), [](const auto &relation) {
          return relation.left && ((relation.comma && (relation.condition || !relation.usingColumns.empty())) ||
              (!relation.natural && relation.join != JoinKind::Cross && !relation.condition && relation.usingColumns.empty()));
        }))
      issue(errors, q.origin, "SQLite comma joins and omitted join conditions require a target rewrite");
    if (source != target && std::any_of(q.conflicts.begin(), q.conflicts.end(), [](const ModelConflict &arm) {
          return !arm.rowAlias.empty();
        }))
      issue(errors, q.origin, "MySQL incoming UPSERT row aliases require target conflict and assignment mapping");
    if (!family && (!q.returning.empty() || !q.returningInto.empty()))
      issue(errors, q.origin,
            "RETURNING/OUTPUT result and trigger semantics need explicit "
            "mapping");
    if (source!=target && q.outputInto)
      issue(errors,q.outputInto->origin,"OUTPUT INTO requires explicit mapping of its additional write target");
    if ((!family || (model.sourceExtension == SqlExtension::Dameng &&
                     targetLanguage.extension != SqlExtension::Dameng)) &&
        q.kind == StatementKind::Select && !q.setOperation) {
      if (targetCaps.requiresOneRowFrom && (target == Dialect::Oracle || target == Dialect::Firebird) &&
          !q.from && q.tables.empty()) {
        ModelTable dual;
        dual.name = target == Dialect::Firebird ? std::vector<std::string>{std::string(targetCaps.oneRowTable)}
                                                : std::vector<std::string>{"SYS", "DUAL"};
        q.scope.tables.push_back({dual.name.back(), 0});
        q.tables.push_back(std::move(dual));
        ModelRelation leaf;
        leaf.table = 0;
        q.relations.push_back(leaf);
        q.from = RelationId(q.relations.size());
        change(Change::OneRowSource, q.origin, "SELECT",
               target == Dialect::Firebird ? "SELECT … FROM RDB$DATABASE" : "SELECT … FROM SYS.DUAL");
      } else if (source == Dialect::Firebird && target != Dialect::Firebird &&
                 q.tables.size() == 1 && !q.tables.front().query &&
                 q.tables.front().name == std::vector<std::string>{"RDB$DATABASE"}) {
        // This singleton may expose real system columns. Only remove it for
        // independent scalar queries without nested references.
        const bool independent = model.queries.size() == 1 && q.relations.size() == 1 &&
            !q.tables.front().sampling && std::none_of(q.expressions.begin(), q.expressions.end(),
                [](const auto &e) { return e.kind == ExprKind::Star || e.kind == ExprKind::Name; });
        if (!independent) {
          issue(errors, q.origin, "RDB$DATABASE references require a target system catalog mapping");
        } else if (target == Dialect::Oracle) {
          q.tables.front().name = {"SYS", "DUAL"};
          change(Change::OneRowSource, q.origin, "FROM RDB$DATABASE", "FROM SYS.DUAL");
        } else {
          q.tables.clear();
          q.scope.tables.clear();
          q.relations.clear();
          q.from = 0;
          change(Change::OneRowSource, q.origin, "FROM RDB$DATABASE", "SELECT without FROM");
        }
      } else if (source == Dialect::Oracle && target != Dialect::Oracle &&
                 q.tables.size() == 1 &&
                 q.tables[0].name == std::vector<std::string>{"SYS", "DUAL"}) {
        const bool references =
            std::any_of(q.expressions.begin(), q.expressions.end(),
                        [](const auto &e) {
                          return (e.kind == ExprKind::Name && !e.localSymbol) ||
                                 (e.kind == ExprKind::Star && !e.name.empty());
                        }) ||
            std::any_of(
                q.projections.begin(), q.projections.end(), [&](const auto &p) {
                  return q.expressions.at(p.expression).kind == ExprKind::Star;
                });
        if (!references) {
          q.tables.clear();
          q.relations.clear();
          q.from = 0;
          q.scope.tables.clear();
          change(Change::OneRowSource,q.origin,"FROM SYS.DUAL","SELECT without FROM");
        }
      }
    }
    if (isMySqlDialect(source) && model.sourceExtension == SqlExtension::None &&
        target == Dialect::PostgreSQL && targetLanguage.extension == SqlExtension::None)
      lowerMySqlConditionals(model, q, std::min(options.language.limits.nodes, targetLanguage.limits.nodes),
                             errors, change);
    if (!family && (mysqlFamily(source) || source == Dialect::SQLite) &&
        (target == Dialect::PostgreSQL || target == Dialect::Oracle ||
         target == Dialect::SQLServer)) {
      auto condition = [&](ExprId id) {
        if (!id)
          return;
        const auto &e = q.expressions.at(id);
        if (e.type != ValueType::Boolean && e.type != ValueType::Null)
          issue(errors, e.origin,
                "truth-value coercion requires an explicit predicate rewrite "
                "for the target dialect");
      };
      condition(q.where);
      condition(q.having);
      for (const auto &arm : q.conflicts) {
        condition(arm.where);
        condition(arm.targetWhere);
      }
      for (const auto &r : q.relations)
        condition(r.condition);
      if (q.ddl) {
        const auto &d = *q.ddl;
        condition(d.predicate);
        auto constraint = [&](const auto &k) { condition(k.check); };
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
      for (const auto &e : q.expressions) {
        if ((e.kind == ExprKind::Binary &&
             (e.value == "AND" || e.value == "OR")) ||
            (e.kind == ExprKind::Unary && e.value == "NOT"))
          for (auto id : e.operands)
            condition(id);
        if (e.kind == ExprKind::Case && e.value == "searched")
          for (std::size_t i = 0; i + 1 < e.operands.size(); i += 2)
            condition(e.operands[i]);
        if (e.kind == ExprKind::AggregateFilter && e.operands.size() == 2)
          condition(e.operands[1]);
      }
    }
    if (q.target && !q.target->oracleDatabaseLink)
      mappedName(q.target->name, q.origin);
    if (q.targetReference) {
      if (!q.targetReference->oracleDatabaseLink) mappedName(q.targetReference->name, q.origin);
      if (q.targetReference->oracleDatabaseLink &&
          (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, q.targetReference->oracleDatabaseLink->origin,
              "Oracle remote DML targets require a target database link mapping");
    }
    if (source != target && q.targetReference && !q.targetReference->sqlServerHints.empty())
      issue(errors, q.targetReference->sqlServerHints.front().origin,
            "SQL Server target hints require native locking and access-path semantics");
    std::vector<ModelExpression> appended;
    const auto targetNodeLimit = std::min(options.language.limits.nodes, targetLanguage.limits.nodes);
    TrinoUnnestExpressions portableUnnest{appended, targetNodeLimit, {}, {}};
    for (auto &t : q.tables) {
      if (t.trinoUnnest && target != Dialect::Trino) {
        const auto origin = t.trinoUnnest->syntax.origin;
        if (target != Dialect::PostgreSQL || !usesCoreSqlGrammar(targetLanguage.extension))
          issue(errors, origin, "Trino UNNEST requires a target with verified array and ordinality semantics");
        else if (!targetLanguage.postgresAtLeast(10))
          errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                            "the array zip mapping requires a PostgreSQL 10 or later target profile"});
        else if (const auto lowering = lowerTrinoUnnestToPostgres(model, q, t, portableUnnest, errors);
                 lowering != TrinoUnnestLowering::Declined)
          change(Change::ArrayUnnest, origin, "Trino UNNEST",
                 lowering == TrinoUnnestLowering::RowArrays ? "one PostgreSQL array per ROW field with positional alignment" :
                 t.trinoUnnest->syntax.arguments.size() == 1 ? "pg_catalog.unnest with exact element type" :
                                                               "ROWS FROM with typed arrays and NULL padding");
      }
      if (t.oracleRowSource && (source != target || model.sourceExtension != targetLanguage.extension ||
                                !options.qualifiers.empty()))
        issue(errors, t.oracleRowSource->syntax.origin, "Oracle table functions and collections require native row-source semantics");
      if (source != target && t.definition && t.definition->postgresForeignServer)
        issue(errors, t.sourceNameOrigin, "PostgreSQL foreign table references require an explicit target mapping");
      if (t.oracleDatabaseLink &&
          (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, t.oracleDatabaseLink->origin, "Oracle remote relations require a target database link mapping");
      if (source != target && t.oracleSynonym != OracleSynonymResolution::None)
        issue(errors, t.sourceNameOrigin, "Oracle synonym references require a native target or a resolved relation name");
      if (source != target && !t.partitionSelection.empty())
        issue(errors, t.partitionSelectionRange, "partition selection requires an explicit target mapping");
      if (t.cockroachHints && (source != target || targetLanguage.extension != SqlExtension::CockroachDb ||
                               model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, t.cockroachHints->origin, "CockroachDB 表提示依赖原表和物理索引，不能自动改写");
      if (source != target && !t.indexHints.empty())
        issue(errors, t.indexHints.front().origin, "table index hints require the original dialect and physical indexes");
      if (source != target && !t.sqlServerHints.empty())
        issue(errors, t.sqlServerHints.front().origin, "SQL Server table hints require native locking and access-path semantics");
      if (!t.oracleDatabaseLink) mappedName(t.name, q.origin);
    }
    const bool countFilterTarget=source==Dialect::PostgreSQL &&
        (target==Dialect::MySQL || target==Dialect::SQLServer);
    std::set<ExprId> windowBases;
    if (countFilterTarget || targetLanguage.extension == SqlExtension::Dameng)
      for(const auto& value:q.expressions)
      if(value.kind==ExprKind::Window && !value.operands.empty())
        windowBases.insert(value.operands.front());
    std::set<ExprId> transferredWindowCalls, transferredWindows;
    const bool postgresOracleWindow = (source == Dialect::PostgreSQL && target == Dialect::Oracle) ||
                                      (source == Dialect::Oracle && target == Dialect::PostgreSQL);
    if (postgresOracleWindow && usesCoreSqlGrammar(model.sourceExtension))
      for (std::size_t i = 1; i < q.expressions.size(); ++i) {
        auto &window = q.expressions[i];
        if (window.kind != ExprKind::Window || !window.extraOrEmpty().window || window.operands.empty() ||
            (!window.extraOrEmpty().windowNullTreatment && !window.extraOrEmpty().windowValuePosition))
          continue;
        const auto status = featureStatus(target, targetLanguage, SqlFeature::WindowNullTreatment);
        if (window.extraOrEmpty().windowNullTreatment && window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore &&
            status != FeatureStatus::Available) {
          errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                                                                         DiagnosticCode::UnsupportedSyntax,
                            window.extraOrEmpty().windowNullTreatment->origin,
                            "target must support IGNORE NULLS to preserve the navigation result"});
        } else if (const auto reason = windowTransferRefusal(model, q, window, target)) {
          issue(errors, window.origin, std::string("cannot convert this navigation window: ") + reason);
        } else {
          if (window.extraOrEmpty().windowValuePosition && window.extraOrEmpty().windowValuePosition->direction == WindowValuePosition::Last) {
            const auto origin = window.extraOrEmpty().windowValuePosition->origin;
            if (source != Dialect::Oracle || !hasTotalWindowOrder(q, window)) {
              issue(errors, origin, "NTH_VALUE FROM LAST requires ORDER BY to cover a verified primary key on one table");
              continue;
            }
            reverseWindowFrame(window);
            change(Change::WindowValuePosition, origin, "FROM LAST", "reversed ORDER BY and ROWS frame");
            window.extraMut().windowValuePosition.reset();
          }
          transferredWindowCalls.insert(window.operands.front());
          transferredWindows.insert(static_cast<ExprId>(i));
        }
      }
    std::optional<std::vector<bool>> predicateContext;
    const bool postgresComparisonMayBeShadowed = source == Dialect::PostgreSQL && source != target &&
        !postgresCatalogOperatorsFirst(q.context);
    const bool needsStandardSqlServerNulls = source != target &&
        ((source == Dialect::SQLServer && q.context.sqlServerAnsiNulls != true) ||
         (target == Dialect::SQLServer && targetLanguage.sqlServerAnsiNulls != true));
    std::unordered_set<ExprId> matrixRewrittenIds;
    if (useCanonicalMatrix) {
      detail::applyCanonicalFunctionMatrix(
          model, q, source, target, {target, targetLanguage.extension},
          change.statement, targetNodeLimit, errors, matrixRewrittenIds, activeFidelity);
    }
    for (auto &e : q.expressions) {
      const ExprId exprIdx = static_cast<ExprId>(&e - q.expressions.data());
      if (matrixRewrittenIds.count(exprIdx))
        continue;
      if ((nativeMySql || nativePgCalendar || nativeOracle) &&
          e.kind == ExprKind::TypedLiteral && transferableTemporal(e)) continue;
      if (nativeOracle && source == target && targetLanguage.extension == SqlExtension::None &&
          !targetLanguage.oracleAtLeast(23) && e.kind == ExprKind::Call && !e.routineResolved &&
          e.name.size() == 1 && (e.nameQuoted.empty() || !e.nameQuoted.front()) &&
          oracleDirectedRounding(asciiUpper(e.name.front())) &&
          (e.argumentCount() == 2 || model.types.get(e.sqlType).flavor == "oracle-date"))
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "CEIL and FLOOR on datetime require Oracle 23 or later"});
      if (nativeOracle && (source != target || targetLanguage.extension != SqlExtension::None) &&
          e.kind == ExprKind::Call && e.name.size() == 1 && !e.routineResolved &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (oracleMonthFunction(name)) {
          issue(errors, e.origin, name + " depends on Oracle NLS_CALENDAR and month-end semantics");
          continue;
        }
        if (oracleRounding(name)) {
          const auto date = transferableTemporal(e) ? oracleCalendarDate(model, q, e) : std::nullopt;
          const auto number = !date && transferableTemporal(e) ? oracleRoundedNumber(model, q, e) : std::nullopt;
          if (!date && !number) {
            issue(errors, e.origin, name + " needs a direct projection with a proven Oracle date format or exact numeric scale");
            continue;
          }
          ModelExpression replacement;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.origin = e.origin;
          if (date) {
            // Oracle DATE stores the time of day, to whole seconds.
            type.name = {"TIMESTAMP"};
            type.arguments.push_back({TokenKind::Number, "0"});
            replacement.kind = ExprKind::TypedLiteral;
            replacement.value = *date;
            change(Change::DateLiteral, e.origin, name + "(...)", "TIMESTAMP(0) '" + *date + "'");
          } else {
            if (q.expressions.size() + appended.size() >= targetNodeLimit) {
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "numeric rewrite exceeds expression node limit"});
              continue;
            }
            type.name = {"NUMERIC"};
            ModelExpression value;
            value.origin = e.origin;
            value.kind = ExprKind::String;
            value.type = ValueType::String;
            value.value = *number;
            replacement.kind = ExprKind::Cast;
            replacement.type = ValueType::Decimal;
            replacement.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
            appended.push_back(std::move(value));
            change(Change::Type, e.origin, name + "(...)", "CAST('" + *number + "' AS NUMERIC)");
          }
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
      }
      if (nativePgCalendar && e.kind == ExprKind::Call && !e.name.empty() &&
          postgresCalendarFunction(asciiUpper(e.name.back()))) {
        if (target == source && targetLanguage.extension == SqlExtension::None) {
          const auto since = postgresCalendarVersion(asciiUpper(e.name.back()), e.argumentCount());
          if (postgresCalendarCall(q, e) && !targetLanguage.postgresAtLeast(since))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              e.name.back() + " is unavailable on this PostgreSQL version"});
          continue;
        }
        const auto exact = transferableTemporal(e) ? postgresCalendarInteger(model, q, e) : std::nullopt;
        if (!exact) {
          issue(errors, e.origin, e.name.back() + " needs an exact temporal overload, time zone and result type mapping");
          continue;
        }
        // Every selected field is exactly representable in PostgreSQL float8
        // and T-SQL FLOAT (default precision 53). Preserve that type for 0 too.
        if (q.expressions.size() + appended.size() >= targetNodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "calendar rewrite exceeds expression node limit"});
          continue;
        }
        ModelExpression value;
        value.kind = ExprKind::Number;
        value.type = ValueType::Integer;
        value.origin = e.origin;
        value.value = std::to_string(*exact);
        ModelExpression cast;
        cast.kind = ExprKind::Cast;
        cast.type = ValueType::Decimal;
        cast.origin = e.origin;
        cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
        BasicTypeSpec<std::vector<std::string>> type;
        type.name = {"FLOAT"};
        type.origin = e.origin;
        change(Change::DateLiteral, e.origin, "DATE_PART(" + q.expressions.at(e.operands.front()).value + ", ...)",
               "CAST(" + value.value + " AS FLOAT)");
        cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
        appended.push_back(std::move(value));
        e = std::move(cast);
        continue;
      }
      if (nativeMySql && target == source && targetLanguage.extension == SqlExtension::None) {
        if (e.mysqlOrEmpty().jsonValue && !targetLanguage.mySqlAtLeast(8, 0, 21))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "JSON_VALUE requires MySQL 8.0.21 or later"});
        if (e.kind == ExprKind::Window && !e.operands.empty() && !targetLanguage.mySqlAtLeast(8, 0, 14)) {
          const auto &call = q.expressions.at(e.operands.front());
          if (call.kind == ExprKind::Call && !call.routineResolved && call.name.size() == 1 &&
              (call.nameQuoted.empty() || !call.nameQuoted.front()) &&
              mySqlJsonAggregate(model.sourceProfile(q), asciiUpper(call.name.front())))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "windowed JSON aggregates require MySQL 8.0.14 or later"});
        }
      }
      if ((nativeMySql || model.sourceProfile(q) == DialectProfile{Dialect::MariaDB}) &&
          e.kind == ExprKind::Call && !e.routineResolved && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (mySqlJsonAggregate(model.sourceProfile(q), name)) {
          if (target != source || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, name + " requires native aggregation, ordering and JSON null semantics");
          else if (!mySqlJsonAggregateAvailable(target, targetLanguage))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              name + " is unavailable in the target database version"});
          continue;
        }
        if (const auto *fn = mySqlJsonFunction(model.sourceProfile(q), name)) {
          if (target != source || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, name + " requires a compatible JSON representation, path and error policy");
          else if (!fn->available(target, targetLanguage))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              name + " is unavailable in the target database version"});
          continue;
        }
      }
      if (e.sqlServerOrEmpty().triggerTest) {
        if (source != Dialect::SQLServer || source != target || model.sourceExtension != targetLanguage.extension ||
            !options.qualifiers.empty())
          issue(errors, e.origin, "trigger column tests require the original SQL Server trigger subject");
        continue;
      }
      if ((nativeTsql || nativeMySql) && e.kind == ExprKind::Call && !e.routineResolved && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (nativeTsql) {
          if (const auto *json = sqlServerJsonScalar(name)) {
            if (target != source || targetLanguage.extension != SqlExtension::None) {
              issue(errors, e.origin, name + " needs a native JSON path, null and error policy");
            } else if (featureStatus(target, targetLanguage, json->feature) != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                name + " is unavailable in the target SQL Server version"});
            } else if (e.sqlServerOrEmpty().jsonClause && featureStatus(target, targetLanguage,
                           e.sqlServerOrEmpty().jsonClause->requiresJsonInput() ? SqlFeature::SqlServerJsonPathClauses
                                                                     : SqlFeature::SqlServerIsJsonConstraint)
                           != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.sqlServerOrEmpty().jsonClause->origin,
                                e.sqlServerOrEmpty().jsonClause->requiresJsonInput()
                                    ? "native JSON path clauses require SQL Server 2025 or later"
                                    : "ISJSON type constraints require SQL Server 2022 or later"});
            } else if (json->pathIndex && e.operands.size() > json->pathIndex &&
                       q.expressions.at(e.operands[json->pathIndex]).kind == ExprKind::Parameter &&
                       featureStatus(target, targetLanguage, SqlFeature::SqlServerJsonVariablePath) != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, q.expressions.at(e.operands[json->pathIndex]).origin,
                                "a variable JSON path requires SQL Server 2017 or later"});
            }
            continue;
          }
        }
        if (nativeTsql && (sqlServerConstructor(name) ||
                           ((name == "DATETRUNC" || name == "DATEADD") && target == Dialect::PostgreSQL))) {
          if (target == source && targetLanguage.extension == SqlExtension::None) {
            if (!targetLanguage.sqlServerAtLeast(11))
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                name + " requires SQL Server 2012 or later"});
            continue;
          }
          if (consumedConstructors.count(static_cast<ExprId>(&e - q.expressions.data()))) continue;
          const auto value = transferableTemporal(e) ? sqlServerConstructedValue(model, q, e, wideOffsets) : std::nullopt;
          if (!value || !value->mapsToPostgres()) {
            issue(errors, e.origin, name == "DATETIMEOFFSETFROMPARTS" ?
                  "DATETIMEOFFSETFROMPARTS requires a target that preserves the original time zone offset" :
                  name == "DATEADD" ? "DATEADD requires an exact offset, a known date and a lossless PostgreSQL projection. Offsets outside int require SQL Server 2025" :
                  name == "DATETRUNC" ? "DATETRUNC requires a session-independent unit, an exact constructor and a PostgreSQL projection with at most six fractional digits" :
                  name + " requires a direct PostgreSQL projection with exact components and at most six fractional digits");
            continue;
          }
          ModelExpression replacement;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.origin = e.origin;
          type.name = {value->result == "DATE" ? "DATE" : value->result == "TIME" ? "TIME" : "TIMESTAMP"};
          auto after = type.name.front();
          if (value->result != "DATE") {
            const auto scale = std::to_string(value->precision);
            type.arguments.push_back({TokenKind::Number, scale});
            after += "(" + scale + ")";
          }
          if (value->isNull) {
            if (q.expressions.size() + appended.size() >= targetNodeLimit) {
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "temporal rewrite exceeds expression node limit"});
              continue;
            }
            ModelExpression null;
            null.kind = ExprKind::Null;
            null.type = ValueType::Null;
            null.origin = e.origin;
            replacement.kind = ExprKind::Cast;
            replacement.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
            appended.push_back(std::move(null));
            after = "CAST(NULL AS " + after + ")";
          } else {
            replacement.kind = ExprKind::TypedLiteral;
            replacement.value = value->isoText();
            after += " '" + replacement.value + "'";
          }
          change(Change::DateLiteral, e.origin, name + "(...)", after);
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
        const auto *fn = nativeTsql ? sqlServerDateFunction(name) : nullptr;
        if (fn || (nativeMySql && mySqlDateFunction(name))) {
          if (target == source && targetLanguage.extension == SqlExtension::None) {
            if (nativeMySql) continue;
            if (!targetLanguage.sqlServerAtLeast(fn->since))
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                e.name.front() + " is unavailable on this SQL Server version"});
            else if (fn->name == "DATEADD" && options.language.sqlServerAtLeast(17) &&
                     !targetLanguage.sqlServerAtLeast(17) && e.operands.size() == 3) {
              const auto &offset = q.expressions.at(e.operands[1]);
              const auto &domain = model.types.get(offset.sqlType);
              const bool narrow = domain.family == TypeFamily::Integer && domain.bits &&
                  (*domain.bits < 32 || (*domain.bits == 32 && domain.unsignedInteger == false));
              if (!narrow && offset.kind != ExprKind::Null && sqlServerOffsetFits(q, e, false) != true)
                errors.push_back({DiagnosticCode::UnsupportedVersion, offset.origin,
                                  "cannot prove DATEADD offset fits int before SQL Server 2025"});
            }
            continue;
          }
          if (nativeMySql && name == "TIMESTAMPADD") {
            const auto date = transferableTemporal(e) ? mySqlCalendarDate(model, q, e) : std::nullopt;
            if (!date) {
              issue(errors, e.origin, "TIMESTAMPADD requires a direct DATE projection, integral calendar offset and in-range result");
              continue;
            }
            auto result = q.expressions.at(e.operands.back());
            result.origin = e.origin;
            result.value = *date;
            change(Change::DateLiteral, e.origin, name + "(" + q.expressions.at(e.operands.front()).value + ", ...)",
                   "DATE '" + *date + "'");
            e = std::move(result);
            continue;
          }
          const auto fact = !transferableTemporal(e) ? std::nullopt :
              nativeMySql ? mySqlCalendarInteger(model, q, e) : sqlServerCalendarInteger(model, q, e);
          if (!fact) {
            issue(errors, e.origin, e.name.front() + " needs a proven calendar boundary, input type and session mapping");
            continue;
          }
          if (q.expressions.size() + appended.size() >= targetNodeLimit) {
            errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "calendar rewrite exceeds expression node limit"});
            continue;
          }
          // A generated signed decimal text cast preserves int vs bigint
          // even for negative differences and zero. No source text is parsed
          // according to the destination session's date settings.
          ModelExpression value;
          value.kind = ExprKind::String;
          value.origin = e.origin;
          value.type = ValueType::String;
          value.value = std::to_string(*fact);
          ModelExpression cast;
          cast.kind = ExprKind::Cast;
          cast.type = ValueType::Integer;
          cast.origin = e.origin;
          cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {nativeMySql || name == "DATEDIFF_BIG" ? "BIGINT" : "INTEGER"};
          type.origin = e.origin;
          const auto &part = q.expressions.at(e.operands.front());
          const auto before = part.kind == ExprKind::DatePart ? name + "(" + part.value + ", ...)" : name + "(...)";
          change(Change::DateLiteral, e.origin, before,
                 "CAST('" + value.value + "' AS " + type.name.front() + ")");
          cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          appended.push_back(std::move(value));
          e = std::move(cast);
          continue;
        }
      }
      if (dmSource && e.kind == ExprKind::Call && transferableTemporal(e)) {
        if (const auto date = damengTemporalValue(model, q, e)) {
          const auto resultFamily = model.types.get(e.sqlType).family;
          const bool time = resultFamily == TypeFamily::Time;
          const bool dateOnly = resultFamily == TypeFamily::Date;
          const auto &f = date->fields;
          const auto pad = [](int value, unsigned width = 2) {
            const auto s = std::to_string(value);
            return std::string(width - s.size(), '0') + s;
          };
          ModelExpression replacement;
          replacement.kind = ExprKind::TypedLiteral;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {dateOnly ? "DATE" : time ? "TIME" : "TIMESTAMP"};
          type.origin = e.origin;
          if (!time) replacement.value = pad(f[0],4) + "-" + pad(f[1]) + "-" + pad(f[2]);
          if (!dateOnly) {
            type.arguments.push_back({TokenKind::Number, "6"});
            if (!time) replacement.value += " ";
            replacement.value += pad(f[3]) + ":" + pad(f[4]) + ":" + pad(f[5]) + "." + pad(f[6]/1000,6);
          }
          const auto &first = q.expressions.at(e.operands.front());
          const auto before = e.name.front() + (first.kind == ExprKind::DatePart ? "(" + first.value + ", ...)" : "(...)");
          change(Change::DateLiteral, e.origin, before,
                 type.name.front() + (dateOnly ? " '" : "(6) '") + replacement.value + "'");
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
        if (e.name.size() == 1 && e.name.front() == "TIMESTAMPDIFF") {
          const auto amount = damengCalendarInteger(model, q, e);
          if (!amount) {
            issue(errors, e.origin, "TIMESTAMPDIFF needs an exact signed integer duration");
            continue;
          }
          if (q.expressions.size() + appended.size() >= targetNodeLimit) {
            errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "DM8 duration rewrite exceeds expression node limit"});
            continue;
          }
          ModelExpression value;
          value.kind = ExprKind::String;
          value.origin = e.origin;
          value.value = std::to_string(*amount);
          value.type = ValueType::String;
          ModelExpression cast;
          cast.origin = e.origin;
          cast.kind = ExprKind::Cast;
          cast.type = ValueType::Integer;
          cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {"INTEGER"};
          type.origin = e.origin;
          cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          change(Change::DateLiteral, e.origin, "TIMESTAMPDIFF(" + q.expressions.at(e.operands.front()).value + ", ...)",
                 "CAST('" + value.value + "' AS INTEGER)");
          appended.push_back(std::move(value));
          e = std::move(cast);
          continue;
        }
        if (e.name.size() == 1 && (e.name.front() == "DATEPART" || e.name.front() == "DATE_PART")) {
          if (const auto field = damengCalendarInteger(model, q, e)) {
            // All extracted fields in this subset are nonnegative int4.
            ModelExpression replacement;
            replacement.kind = ExprKind::Number;
            replacement.origin = e.origin;
            replacement.value = std::to_string(*field);
            replacement.type = ValueType::Integer;
            change(Change::DateLiteral, e.origin, e.name.front() + "(...)", replacement.value);
            e = std::move(replacement);
            continue;
          }
        }
        const auto dates = damengDayDifference(model, q, e);
        if (!dates) {
          issue(errors, e.origin, "DATEDIFF requires two unzoned DATE literals and day units");
          continue;
        }
        // A date minus a date yields int4 on PostgreSQL. This never
        // subtracts timestamps, changes units or invokes a session cast.
        const auto &lhs = q.expressions.at(dates->minuend).value;
        const auto &rhs = q.expressions.at(dates->subtrahend).value;
        const auto before = e.operands.size() == 2
            ? "DATEDIFF(DATE '" + lhs + "', DATE '" + rhs + "')"
            : "DATEDIFF(" + q.expressions.at(e.operands.front()).value + ", DATE '" + rhs + "', DATE '" + lhs + "')";
        change(Change::DateLiteral, e.origin, before, "DATE '" + lhs + "' - DATE '" + rhs + "'");
        ModelExpression difference;
        difference.origin = e.origin;
        difference.kind = ExprKind::Binary;
        difference.value = "-";
        difference.operands = {dates->minuend, dates->subtrahend};
        difference.type = e.type;
        difference.sqlType = e.sqlType;
        e = std::move(difference);
        continue;
      }
      if (e.kind == ExprKind::Call && e.name.size() == 1 &&
          extremumName(model.sourceProfile(q), asciiUpper(e.name.front())) &&
          extremumNulls(model.sourceProfile(q)) != ExtremumNulls::Unspecified &&
          (target == Dialect::SQLServer || target == Dialect::PostgreSQL) &&
          targetLanguage.extension == SqlExtension::None) {
        if (target == Dialect::SQLServer && !targetLanguage.sqlServerAtLeast(16) &&
            !e.routineResolved && (e.nameQuoted.empty() || !e.nameQuoted.front()))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                            "GREATEST and LEAST require SQL Server 2022 or later"});
        else if (source != target)
          transferExtremum(model, q, e, {target, targetLanguage.extension}, postgresComparisonMayBeShadowed,
                           appended, targetNodeLimit, errors, change);
        continue;
      }
      if (source == Dialect::SQLServer && model.sourceExtension == SqlExtension::None &&
          e.kind == ExprKind::Call && e.name.size() == 1 && !e.routineResolved &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "CHOOSE") {
        if (convertLiteralNulls)
          lowerSqlServerChoice(model, q, e, appended, targetNodeLimit, errors, change);
        else if (target != source || targetLanguage.extension != SqlExtension::None)
          issue(errors, e.origin, "CHOOSE requires a target with compatible index and result type semantics");
        else if (!targetLanguage.sqlServerAtLeast(11))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "CHOOSE requires SQL Server 2012 or later"});
        continue;
      }
      if (source != target && oracleLnnvl(model.sourceProfile(q), e)) {
        if (!convertLiteralNulls || !oracleConditionPortable(model, q, e.operands.front())) {
          issue(errors, e.origin, "Oracle LNNVL requires PostgreSQL and an exact numeric comparison, IN list or null test");
          continue;
        }
        ModelExpression test;
        test.kind = ExprKind::TruthTest;
        test.origin = e.origin;
        test.type = ValueType::Boolean;
        test.sqlType = e.sqlType;
        test.value = "IS NOT TRUE";
        test.operands = e.operands;
        change(Change::ConditionalExpression, e.origin, "LNNVL", test.value);
        e = std::move(test);
        continue;
      }
      if (source == Dialect::Oracle && source != target && e.kind == ExprKind::Call &&
          e.name.size() == 1 && oracleNullFunctionName(model.sourceProfile(q), asciiUpper(e.name.front()))) {
        if (!transferableNull(e)) {
          issue(errors, e.origin, "Oracle and Dameng NULLIF/COALESCE require proven numeric types, compatible "
                                  "NULL handling and repeatable operands for PostgreSQL");
        } else if (!dmSource) {
          lowerNullFunction(q, e, true, appended, targetNodeLimit, errors, change);
        }
        continue;
      }
      if (decodeToCase(e)) {
        const auto proof = literalDecode(model.sourceProfile(), q, e);
        if (!proof || !proof->numericResult) {
          issue(errors, e.origin, dmSource ?
              "Dameng DECODE requires non-null integer searches and an exact integer result mapping" :
              "Oracle DECODE requires proven search coercions, first-result type and repeatable inputs");
        } else {
          lowerNullFunction(q, e, !dmSource, appended, targetNodeLimit, errors, change);
        }
        continue;
      }
      if (convertLiteralNulls && e.kind == ExprKind::Call &&
          (literalNullChoice(model.sourceProfile(), q, e) ||
           (source == Dialect::SQLServer && sqlServerIntegerFallback(model, q, e)))) {
        lowerNullFunction(q, e, source == Dialect::Oracle && !dmSource, appended, targetNodeLimit, errors, change);
        continue;
      }
      if (source == Dialect::SQLServer && source != target && e.kind == ExprKind::Call && !e.routineResolved &&
          e.name.size() == 1 && (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "ISNULL") {
        issue(errors, e.origin, "ISNULL preserves the first argument's type and may truncate the replacement; "
                                "an explicit target type and length policy is required");
        continue;
      }
      if (source == Dialect::SQLServer && source != target && e.kind == ExprKind::Case &&
          e.name.size() == 1 && asciiUpper(e.name.front()) == "IIF") {
        change(Change::ConditionalExpression, e.origin, "IIF", "CASE WHEN ... THEN ... ELSE ... END");
        e.name.clear();
      }
      if (source == Dialect::Firebird && source != target &&
          ((e.kind == ExprKind::Number && firebirdHexInteger(e.value)) ||
           model.types.get(e.sqlType).flavor == "firebird-decfloat")) {
        issue(errors, e.origin, "Firebird hexadecimal sign and DECFLOAT precision require an explicit target mapping");
        continue;
      }
      if (firebirdPrecisionEpochChange &&
          ((e.kind == ExprKind::Binary && (e.value == "*" || e.value == "/")) ||
           (e.kind == ExprKind::Call && e.name.size() == 1 && asciiUpper(e.name.front()) == "SUM")) &&
          std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId operand) {
            const auto &type = model.types.get(q.expressions.at(operand).sqlType);
            return isFirebirdExactNumeric(type) && *type.bits >= 64;
          })) {
        issue(errors, e.origin, "Firebird 4 changed wide exact arithmetic and SUM result widths; this expression requires explicit version mapping");
        continue;
      }
      if (model.sourceExtension == SqlExtension::ClickHouse && targetLanguage.extension != SqlExtension::ClickHouse &&
          (e.clickHouseOrEmpty().tupleColumnParts || e.kind == ExprKind::ClickHouseTupleElement || e.kind == ExprKind::ClickHouseMap ||
           e.kind == ExprKind::ClickHouseMapFromArrays ||
           e.kind == ExprKind::ClickHouseArrayElementOrNull || e.kind == ExprKind::ClickHouseMapProjection ||
           e.kind == ExprKind::Subscript || e.kind == ExprKind::ArrayConstructor ||
           (e.kind == ExprKind::Row && e.value == "tuple"))) {
        issue(errors, e.origin, "ClickHouse tuple and collection access requires an explicit mapping");
        continue;
      }
      if (isDorisGrammar(model.sourceExtension) && e.kind == ExprKind::Convert && e.value == "TRY_CAST") {
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, e.origin, "转换 Doris TRY_CAST 需明确目标类型、转换失败及溢出的处理方式");
        else if (detail::dorisBefore4(targetLanguage))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "目标 Doris 版本不支持 TRY_CAST"});
        continue;
      }
      if (isDorisGrammar(model.sourceExtension) &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        const auto op = e.kind == ExprKind::Call && !e.routineResolved
            ? builtinOperator(model.sourceProfile(), e.name, e.nameQuoted, e.argumentCount())
            : std::optional<OperatorInfo>{};
        if (e.castType && (e.castType->structured || e.castType->arrayDimensions)) {
          issue(errors, e.castType->origin, "转换 Doris 集合目标类型需明确字段位置、键和值的对应关系");
          continue;
        }
        if (e.kind == ExprKind::Cast && e.castType && e.castType->name.size() == 1 &&
            detail::dorisSignatureType(asciiUpper(e.castType->name.front()))) {
          // The MySQL wire dialect says nothing about Doris conversion
          // failures, byte lengths or the domain of a native integer cast.
          issue(errors, e.castType->origin, "跨方言转换 Doris CAST 需要明确类型范围和严格模式语义");
          continue;
        }
        if (e.kind == ExprKind::Subscript || e.kind == ExprKind::ArrayConstructor ||
            (op && isDorisGrammar(op->nativeProfile) && detail::dorisCollectionFunction(op->name))) {
          issue(errors, e.origin, "转换 Doris 集合表达式需明确映射构造方式、下标和缺失键处理");
          continue;
        }
      }
      if (e.kind == ExprKind::Subscript && source != target &&
          (source == Dialect::Firebird || target == Dialect::Firebird))
        issue(errors, e.origin, "Firebird subscripting requires the source array bounds and dimensionality");
      if (e.oracleOrEmpty().macroExpansion && (source != target || model.sourceExtension != targetLanguage.extension ||
                                     !options.qualifiers.empty()))
        issue(errors, e.origin, "Oracle SQL macro expansion requires the original dialect and schema resolution");
      else if (e.oracleOrEmpty().macroExpansion &&
               featureStatus(target, targetLanguage, oracleMacroFeature(*e.oracleOrEmpty().macroExpansion)) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "target Oracle version does not support this SQL macro invocation"});
      if (e.kind == ExprKind::SqlTrim &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        const auto asciiString = [&](ExprId id) {
          const auto &operand = q.expressions.at(id);
          return operand.kind == ExprKind::String && operand.mysqlOrEmpty().literalIntroducer.empty() &&
              std::all_of(operand.value.begin(), operand.value.end(),
                  [](unsigned char ch) { return ch >= 0x20 && ch < 0x7f; });
        };
        const auto &input = q.expressions.at(e.operands.front());
        const auto trimCharacter = e.operands.size() == 1 ? std::string(" ") :
            asciiString(e.operands.back()) ? q.expressions.at(e.operands.back()).value : std::string{};
        const auto isUnaliased = [&](const auto &projection) {
          return &q.expressions.at(projection.expression) == &e &&
              (projection.alias.empty() || projection.implicitAlias);
        };
        const bool targetTrim = featureStatus(target, targetLanguage, SqlFeature::StandardTrim) == FeatureStatus::Available;
        const bool targetDirection = target != Dialect::SQLServer || e.value == "BOTH" ||
            featureStatus(target, targetLanguage, SqlFeature::SqlServerTrimDirection) == FeatureStatus::Available;
        if (!targetTrim || !targetDirection ||
            trimCharacter.size() != 1 || !asciiString(e.operands.front()) ||
            ((source == Dialect::Oracle || target == Dialect::Oracle ||
              source == Dialect::MariaDB || target == Dialect::MariaDB) &&
             input.value.find_first_not_of(trimCharacter.front()) == std::string::npos) ||
            std::any_of(q.projections.begin(), q.projections.end(), isUnaliased) ||
            std::any_of(q.returning.begin(), q.returning.end(), isUnaliased)) {
          issue(errors, e.origin, "TRIM conversion needs an aliased projection and a verified single-character text operation");
        } else {
          change(Change::TrimSyntax, e.origin, std::string(dialectProfileName(model.sourceProfile())) + " TRIM",
                 e.operands.size() == 1 && e.value == "BOTH" ? "TRIM(input)" :
                     "TRIM(" + e.value + " … FROM input)");
        }
        continue;
      }
      if (model.sourceExtension == SqlExtension::DuckDb && e.kind == ExprKind::Binary &&
          (e.value == "/" || e.value == "//") &&
          (targetLanguage.extension != SqlExtension::DuckDb ||
           (e.value == "/" && options.language.duckDbIntegerDivision != targetLanguage.duckDbIntegerDivision))) {
        issue(errors, e.origin, "DuckDB division requires matching target arithmetic and session semantics");
        continue;
      }
      if (source == Dialect::SQLServer && source != target && !e.localSymbol &&
          (e.kind == ExprKind::Parameter || e.kind == ExprKind::Variable) &&
          !e.value.empty() && e.value.front() == '@')
        issue(errors, e.origin, "SQL Server batch variables and system registers require a target binding or session mapping");
      if (needsStandardSqlServerNulls && sqlServerNullSensitive(q, e, source)) {
        const auto original = e.value;
        if (source == Dialect::SQLServer && q.context.sqlServerAnsiNulls == false &&
            lowerSqlServerNullEquality(model, q, e, target)) {
          change(Change::NullSafeComparison, e.origin, original + " (ANSI_NULLS OFF)", e.value);
        } else {
          issue(errors, e.origin, "this expression requires verified SQL Server ANSI_NULLS semantics for conversion");
          continue;
        }
      }
      if (source == Dialect::PostgreSQL && source != target && e.kind == ExprKind::Call &&
          e.name.size() == 1 && (asciiUpper(e.name.front()) == "NULLIF" || asciiUpper(e.name.front()) == "COALESCE")) {
        if (std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
              const auto &operand = q.expressions.at(id);
              return operand.extraOrEmpty().rowBinding || operand.kind == ExprKind::Row || operand.kind == ExprKind::Star;
            })) {
          issue(errors, e.origin, "conditional expressions on whole PostgreSQL rows require a composite type mapping");
          continue;
        }
        if (e.routineResolved || (!e.nameQuoted.empty() && e.nameQuoted.front())) {
          issue(errors, e.origin, "a PostgreSQL routine cannot be converted into a conditional keyword expression");
          continue;
        }
        if (asciiUpper(e.name.front()) == "NULLIF" && (postgresComparisonMayBeShadowed ||
            (isMySqlDialect(target) && !postgresNullIfToMySql(model, q, e)))) {
          issue(errors, e.origin, "NULLIF requires unshadowed equality, repeatable inputs and matching result types");
          continue;
        }
      }
      if (postgresComparisonMayBeShadowed &&
          (e.kind == ExprKind::Between || e.kind == ExprKind::In || e.kind == ExprKind::Quantified ||
           (e.kind == ExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=" ||
                e.value == "<" || e.value == "<=" || e.value == ">" || e.value == ">=" ||
                nullComparison(e.value) != NullComparison::None)))) {
        issue(errors, e.origin, "PostgreSQL comparison conversion needs pg_catalog ahead of custom operators");
        continue;
      }
      if (source != target && e.kind == ExprKind::Db2OrderOf) {
        issue(errors, e.origin, "Db2 ORDER OF inherits source sort keys that may not be projected");
        continue;
      }
      if (source != target && e.kind == ExprKind::Db2SpecialRegister) {
        issue(errors, e.origin, "Db2 " + e.value + " requires an explicit target session or clock mapping");
        continue;
      }
      if (source != target && e.extraOrEmpty().aggregateInputOrder) {
        issue(errors, e.origin, "aggregate ORDER BY requires equivalent target ordering and NULL semantics");
        continue;
      }
      if (source != target && e.kind == ExprKind::Collate) {
        issue(errors, e.origin, "COLLATE requires equivalent target collation and coercion rules");
        continue;
      }
      if (source != target && e.dialectOrEmpty().firebirdLiteralCharset) {
        issue(errors, e.dialectOrEmpty().firebirdLiteralCharset->origin,
              "Firebird character-set introducer requires a verified target encoding and string type");
        continue;
      }
      if (e.kind == ExprKind::AtTimeZone) {
        const bool local = e.value == "AT LOCAL";
        const auto feature = e.castType ? SqlFeature::MySqlUtcCast : local ? SqlFeature::AtLocalTimeZone : SqlFeature::AtTimeZone;
        if (source != target || model.sourceExtension != targetLanguage.extension) {
          issue(errors, e.origin, "time zone conversion requires an explicit target zone and result type mapping");
          continue;
        }
        if (local && source == Dialect::H2 && e.operands.size() == 1 &&
            !(options.language.nativeProductVersion == targetLanguage.nativeProductVersion)) {
          const auto &input = model.types.get(q.expressions.at(e.operands.front()).sqlType);
          const auto legacy = [](const std::optional<EngineVersion> &version) -> std::optional<bool> {
            if (!version) return {};
            if (!version->couldMeet(2, 2, 220)) return true;
            if (version->major > 2 || (version->minor && *version->minor > 2) || version->patch) return false;
            return {};
          };
          const auto from = legacy(options.language.nativeProductVersion);
          const auto to = legacy(targetLanguage.nativeProductVersion);
          // H2 2.2.220 changed AT LOCAL to convert already-zoned values to
          // the session zone. A target with the other behavior needs a mapping.
          if (input.timeZone != TimeZoneKind::Without && (!from || !to || from != to)) {
            issue(errors, e.origin, "H2 AT LOCAL on a zoned operand changes behavior across version 2.2.220");
            continue;
          }
        }
        if (featureStatus(target, targetLanguage, feature) == FeatureStatus::Available) continue;
        if (local && source == Dialect::PostgreSQL && usesCoreSqlGrammar(model.sourceExtension) &&
            e.operands.size() == 1) {
          const auto &input = model.types.get(q.expressions.at(e.operands.front()).sqlType);
          const auto &result = model.types.get(e.sqlType);
          const auto targetZone = input.timeZone == TimeZoneKind::With ? TimeZoneKind::Without : TimeZoneKind::With;
          if (input.family == TypeFamily::Timestamp && input.opaqueName.empty() && input.flavor.empty() &&
              !input.arrayDimensions && (input.timeZone == TimeZoneKind::With || input.timeZone == TimeZoneKind::Without) &&
              result.family == TypeFamily::Timestamp && result.timeZone == targetZone) {
            // PostgreSQL's timestamp AT LOCAL overloads call the same native
            // functions as the two casts, including DST and infinity handling.
            BasicTypeSpec<std::vector<std::string>> type;
            type.name = {"TIMESTAMP"};
            type.modifiers = {targetZone == TimeZoneKind::With ? "WITH TIME ZONE" : "WITHOUT TIME ZONE"};
            type.origin = e.origin;
            change(Change::Type, e.origin, "AT LOCAL", "CAST(value AS TIMESTAMP " + type.modifiers.front() + ")");
            e.kind = ExprKind::Cast;
            e.value.clear();
            e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
            continue;
          }
        }
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "target version does not support " + e.value + " for this operand type"});
        continue;
      }
      if (source!=target && e.kind==ExprKind::LikeEscape) {
        issue(errors,e.origin,"LIKE/ILIKE ESCAPE requires an explicit target escape and collation policy");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Binary &&
          (e.value=="GLOB" || e.value=="NOT GLOB")) {
        issue(errors,e.origin,"SQLite GLOB wildcard and case-sensitive matching requires an explicit target mapping");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Binary &&
          (e.value=="REGEXP" || e.value=="NOT REGEXP")) {
        issue(errors,e.origin,"regular-expression engines and collations require an explicit target mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::TruthTest) {
        const auto type = q.expressions.at(e.operands.front()).type;
        if ((target != Dialect::PostgreSQL && target != Dialect::H2 && !mysqlFamily(target)) ||
            (!family && type != ValueType::Boolean && type != ValueType::Null))
          issue(errors, e.origin, "IS TRUE/FALSE/UNKNOWN requires a compatible Boolean operand and target truth semantics");
      }
      if (source != target && e.kind == ExprKind::Between &&
          (e.value == "BETWEEN SYMMETRIC" || e.value == "NOT BETWEEN SYMMETRIC")) {
        const auto &value = q.expressions.at(e.operands[0]);
        const auto low = exactSignedIntegerLiteral(q, e.operands[1], false);
        const auto high = exactSignedIntegerLiteral(q, e.operands[2], false);
        const bool simple = value.kind == ExprKind::Null ||
                            (value.kind == ExprKind::Name && value.binding && value.type == ValueType::Integer) ||
                            exactSignedIntegerLiteral(q, e.operands[0], false).has_value();
        if (low && high && simple) {
          const auto before=e.value+" "+std::to_string(*low)+" AND "+std::to_string(*high);
          if (*low > *high) std::swap(e.operands[1], e.operands[2]);
          e.value.resize(e.value.size() - std::string_view(" SYMMETRIC").size());
          change(Change::SymmetricBounds,e.origin,before,e.value+" "+
                 std::to_string(std::min(*low,*high))+" AND "+std::to_string(std::max(*low,*high)));
        } else {
          issue(errors, e.origin, "BETWEEN SYMMETRIC needs exact integer bounds to preserve comparison and evaluation");
        }
      }
      if ((dmSource || nativeOracle) && e.kind == ExprKind::Interval &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        if (!transferableTemporal(e) || !lowerQualifiedInterval(model.sourceProfile(q), e, change))
          issue(errors, e.origin, "interval conversion requires a direct PostgreSQL projection with at most "
                                  "six fractional digits, no rounding and a month count in range");
        continue;
      }
      if(source!=target && (e.kind==ExprKind::Interval || e.kind==ExprKind::Extract)) {
        issue(errors,e.origin,"interval / EXTRACT conversion requires an explicit calendar, field, precision and result-type mapping");continue;
      }
      if (source == Dialect::Firebird && e.kind == ExprKind::Extract &&
          (e.value == "TIMEZONE_HOUR" || e.value == "TIMEZONE_MINUTE") &&
          featureStatus(target, targetLanguage, SqlFeature::AtTimeZone) != FeatureStatus::Available) {
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "Firebird EXTRACT of a time zone field requires Firebird 4 or later"});
        continue;
      }
      if (source == Dialect::Firebird && target == source && e.kind == ExprKind::TypedLiteral) {
        const auto &type = model.types.get(e.sqlType);
        const bool sourceLegacy =
            featureStatus(source, options.language, SqlFeature::FirebirdExtendedTypes) != FeatureStatus::Available;
        const bool targetLegacy =
            featureStatus(target, targetLanguage, SqlFeature::FirebirdExtendedTypes) != FeatureStatus::Available;
        if (sourceLegacy != targetLegacy &&
            (type.family == TypeFamily::Date || type.family == TypeFamily::Time || type.family == TypeFamily::Timestamp)) {
          const auto original = inspectFirebirdTemporalLiteral(type.family, e.value, sourceLegacy);
          const auto emitted = inspectFirebirdTemporalLiteral(type.family, e.value, targetLegacy);
          if (original.relative || (!original.zone.empty() && targetLegacy)) {
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, original.relative
                ? "relative typed datetime literals require Firebird 3 or earlier"
                : "zoned temporal literals require Firebird 4 or later"});
          } else if (!emitted.error.empty() || original.zone != emitted.zone ||
                     !(original.components == emitted.components)) {
            issue(errors, e.origin, "Firebird temporal literal spelling changes meaning across Firebird 4");
          }
        }
        continue;
      }
      if (dmSource && e.kind == ExprKind::TypedLiteral && source != target) {
        if (consumedConstructors.count(static_cast<ExprId>(&e - q.expressions.data()))) continue;
        // The profile check above has already diagnosed any unsafe site.
        if (!transferableTemporal(e)) continue;
        const auto &domain = model.types.get(e.sqlType);
        if (domain.family == TypeFamily::Date) continue;
        auto syntax = *e.castType;
        const auto oldName = syntax.name.front();
        syntax.name.front() = domain.family == TypeFamily::Time ? "TIME" : "TIMESTAMP";
        const auto precision = std::to_string(*domain.precision);
        syntax.arguments.push_back({TokenKind::Number, precision});
        change(Change::DateLiteral, e.origin, oldName + " '" + e.value + "'",
               syntax.name.front() + "(" + precision + ") '" + e.value + "'");
        e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
        continue;
      }
      if(e.kind==ExprKind::TypedLiteral && source!=target) {
        const auto &t=e.castType;
        // Only an explicit Gregorian ISO DATE is portable without session
        // DateStyle/NLS/time-zone/precision or custom input-function policy.
        const bool date=t && t->name.size()==1 && asciiUpper(t->name[0])=="DATE" &&
          (t->nameQuoted.empty() || !t->nameQuoted[0]) && t->arguments.empty() &&
          t->modifiers.empty() && !t->arrayDimensions && gregorianDateFields(e.value);
        if(!date || target==Dialect::SQLite) {
          issue(errors,e.origin,"typed literal requires an explicit target input/type/time-zone policy; only Gregorian DATE literals (1000..9999) have a proven mapping");
        } else if(target==Dialect::SQLServer) {
          if(q.expressions.size()+appended.size()>=options.language.limits.nodes) {
            issue(errors,e.origin,"target expression node limit exceeded");continue;
          }
          ModelExpression string;string.kind=ExprKind::String;string.type=ValueType::String;
          string.origin=e.origin;string.value=e.value.substr(0,4)+e.value.substr(5,2)+e.value.substr(8,2);
          change(Change::DateLiteral,e.origin,"DATE '"+e.value+"'","CAST('"+string.value+"' AS DATE)");
          const auto id=static_cast<ExprId>(q.expressions.size()+appended.size());
          appended.push_back(std::move(string));
          e.kind=ExprKind::Cast;e.value.clear();e.name={"DATE"};e.nameQuoted={false};e.operands={id};
        }
        continue;
      }
      if (e.kind == ExprKind::Name && !e.localSymbol) {
        if (e.name.size() > 2)
          mappedName(e.name, e.origin);
      }
      if (e.extra() && e.extra()->window)
        preserveNullOrdering(q, e.extraMut().window->ordering, e.origin);
      if (source!=target && e.extraOrEmpty().withinGroup) {
        issue(errors,e.origin,"ordered-set aggregate requires an explicit target mapping");
        continue;
      }
      if (source != target && e.hasDialectPayload()) {
        if (const auto *o = e.oracle(); o && o->listAgg) {
          issue(errors, e.origin, "Oracle LISTAGG requires equivalent overflow, byte limits, ordering and return type");
          continue;
        }
        if (const auto *m = e.mysql()) {
          if (m->fullText) {
            issue(errors, e.origin, "MATCH AGAINST requires a target mapping for tokenization, index coverage and relevance scores");
            continue;
          }
          if (m->groupConcat) {
            issue(errors, e.origin, "GROUP_CONCAT requires an explicit mapping for aggregate order, separator and length limits");
            continue;
          }
        }
      }
      if (source == Dialect::SQLServer && source != target && e.kind == ExprKind::Variable) {
        issue(errors, e.origin, "SQL Server system variable requires an explicit target session mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::SqlServerTypeMethod) {
        issue(errors, e.origin, "SQL Server CLR type methods require an equivalent target type and method mapping");
        continue;
      }
      if (e.kind == ExprKind::OracleRemoteCall) {
        if (source != target || targetLanguage.extension != model.sourceExtension || !options.qualifiers.empty())
          issue(errors, e.origin, "remote functions require a database link and signature mapping");
        continue;
      }
      if (e.kind == ExprKind::OracleSequenceValue) {
        // The program is relabelled with the target profile after this pass.
        // Check session-sensitive reads while the source profile is intact.
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, e.origin, "sequence values require an explicit mapping of target session and allocation semantics");
        else if (!e.oracleOrEmpty().sequenceDatabaseLink)
          mappedName(e.name, e.origin);
        continue;
      }
      if (e.kind == ExprKind::SequenceValue) {
        if (source == Dialect::SQLServer) {
          if (source != target || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, "SQL Server sequence allocation requires an explicit target migration policy");
          else if (featureStatus(target, targetLanguage, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "NEXT VALUE FOR requires SQL Server 2012 or later"});
          else
            mappedName(e.name, e.origin);
          continue;
        }
        if (source != target) {
          issue(errors, e.origin, "MariaDB sequence operations require equivalent target session and evaluation order");
          continue;
        }
        if (featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                            "the target requires MariaDB 10.3 or later for sequence values"});
          continue;
        }
      }
      if (source == target && model.sourceExtension != targetLanguage.extension &&
          (model.sourceExtension == SqlExtension::CockroachDb || targetLanguage.extension == SqlExtension::CockroachDb) &&
          e.kind == ExprKind::BinaryLiteral) {
        issue(errors, e.origin, "CockroachDB 与 PostgreSQL 的二进制字面量具有不同的位宽和编码语义");
        continue;
      }
      if (source != target && e.kind == ExprKind::BinaryLiteral) {
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        const auto next = q.expressions.size() + appended.size();
        if (!portableUnnest.binaryLiterals.count(id)) {
          issue(errors, e.origin, "binary literal requires a verified target type and encoding");
        } else if (next + 2 > targetNodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "target expression node limit exceeded"});
        } else {
          ModelExpression digits, encoding;
          digits.kind = encoding.kind = ExprKind::String;
          digits.type = encoding.type = ValueType::String;
          digits.origin = encoding.origin = e.origin;
          digits.value = std::move(e.value);
          encoding.value = "hex";
          appended.push_back(std::move(digits));
          appended.push_back(std::move(encoding));
          e.kind = ExprKind::Call;
          e.value.clear();
          e.name = {"pg_catalog", "decode"};
          e.nameQuoted = {false, false};
          e.operands = {static_cast<ExprId>(next), static_cast<ExprId>(next + 1)};
          change(Change::Type, e.origin, "Trino VARBINARY literal", "pg_catalog.decode with hex encoding");
        }
        continue;
      }
      if ((e.kind == ExprKind::PostgresCompositeField || e.kind == ExprKind::PostgresCompositeWildcard) &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        issue(errors, e.origin, "composite field selection requires equivalent target record semantics");
        continue;
      }
      if (source != target && e.kind == ExprKind::NamedArgument) {
        issue(errors, e.origin, "named argument requires a verified mapping to the target routine signature");
        continue;
      }
      if (e.extraOrEmpty().jsonConstructor) {
        if (source != target || model.sourceExtension != targetLanguage.extension) {
          issue(errors,e.origin,"JSON constructor requires an explicit target null policy, key syntax and result-type mapping");
          continue;
        }
        if (nativeTsql) {
          const auto feature = e.extraOrEmpty().jsonConstructor->aggregate ? SqlFeature::SqlServerJsonAggregate :
              e.extraOrEmpty().jsonConstructor->returningJson ? SqlFeature::SqlServerJsonReturning : SqlFeature::SqlServerJsonConstructor;
          if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "this JSON constructor syntax is unavailable in the target SQL Server version"});
        }
      }
      if (e.extra() && e.extra()->window)
        preserveExclusion(*e.extraMut().window, e.origin);
      if (e.extraOrEmpty().windowNullTreatment) {
        const auto status = featureStatus(target, targetLanguage, SqlFeature::WindowNullTreatment);
        const auto &treatment = *e.extraOrEmpty().windowNullTreatment;
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        const bool nativeTarget = source == target || transferredWindows.count(id);
        if (!nativeTarget || status != FeatureStatus::Available) {
          if (treatment.mode == WindowNullTreatment::Respect) {
            change(Change::WindowNullTreatment, treatment.origin, "RESPECT NULLS", "default window NULL treatment");
            e.extraMut().windowNullTreatment.reset();
          } else if (!postgresOracleWindow || !usesCoreSqlGrammar(model.sourceExtension)) {
            const auto code = source == target && status == FeatureStatus::RequiresNewerVersion ?
                              DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax;
            errors.push_back({code, treatment.origin, "target would need an exact rewrite to skip NULL window values"});
          }
        }
      }
      if (e.extraOrEmpty().windowValuePosition && (source != target ||
          featureStatus(target, targetLanguage, SqlFeature::WindowValuePosition) != FeatureStatus::Available)) {
        const auto &position = *e.extraOrEmpty().windowValuePosition;
        if (position.direction == WindowValuePosition::First) {
          change(Change::WindowValuePosition, position.origin, "FROM FIRST", "default NTH_VALUE direction");
          e.extraMut().windowValuePosition.reset();
        } else if (!postgresOracleWindow || !usesCoreSqlGrammar(model.sourceExtension)) {
          issue(errors, position.origin, "target needs an exact rewrite for NTH_VALUE from the end of the frame");
        }
      }
      if (e.kind == ExprKind::TypeAnnotation &&
          (target != Dialect::PostgreSQL || targetLanguage.extension != SqlExtension::CockroachDb)) {
        issue(errors, e.origin, "目标方言无法保留 CockroachDB 类型标注的约束语义");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Convert) {
        issue(errors, e.origin, source == Dialect::MySQL
            ? "MySQL character conversion requires a target-specific character set mapping"
            : "SQL Server CONVERT/TRY conversion requires an explicit style, failure/null and target-type mapping");
        continue;
      }
      if(e.kind==ExprKind::Cast && source!=target) {
        const auto before=e.castType?typeSpelling(*e.castType):joinNames(e.name);
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        if (portableUnnest.arrayCasts.count(id)) {
          auto type = *e.castType;
          const auto *element = postgresScalarArrayElement(model.types.get(e.sqlType));
          if (std::string_view(element) == "BYTEA") type.name = {"pg_catalog", "bytea"};
          else type.name = {element};
          type.nameQuoted.assign(type.name.size(), false);
          e.name = type.name;
          e.nameQuoted = type.nameQuoted;
          e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
        } else {
          convertCast(model,q,e,source,target,errors);
        }
        change(Change::Type,e.origin,before,e.castType?typeSpelling(*e.castType):joinNames(e.name));
        continue;
      }
      if (e.kind == ExprKind::Binary && nullComparison(e.value) != NullComparison::None) {
        if (!family || legacySqlServer) {
          if (!predicateContext) predicateContext = predicateSites(q);
          const auto id = static_cast<std::size_t>(&e - q.expressions.data());
          if (model.sourceExtension != SqlExtension::None || !nativeNullSafePredicate(source) ||
              !nativeNullSafePredicate(target) || !predicateContext->at(id) || e.operands.size() != 2 ||
              !std::all_of(e.operands.begin(), e.operands.end(), [&](auto operand) {
                return exactNullSafeOperand(model, q, operand, target, legacySqlServer);
              })) {
            if (legacySqlServer)
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                  "SQL Server versions before 2022 require repeatable signed integer or NULL operands in a search condition"});
            else
              issue(errors, e.origin,
                    "NULL-safe conversion requires an exact signed integer or NULL on each side of a search condition");
            continue;
          }
          const auto before = e.value == "NULL_SAFE_EQUAL" ? "<=>" : e.value;
          const bool different = e.value == "IS DISTINCT FROM";
          if (legacySqlServer) {
            const auto limit = std::min(options.language.limits.nodes, targetLanguage.limits.nodes);
            if (!lowerLegacySqlServerComparison(q, e, appended, limit))
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "target expression node limit exceeded"});
            else
              change(Change::NullSafeComparison, e.origin, before, "comparison with explicit NULL tests");
          } else if (mysqlFamily(target)) {
            e.value = "NULL_SAFE_EQUAL";
            if (different) {
              if (q.expressions.size() + appended.size() >= options.language.limits.nodes) {
                issue(errors, e.origin, "target expression node limit exceeded");
                continue;
              }
              const auto operand = static_cast<ExprId>(q.expressions.size() + appended.size());
              appended.push_back(e);
              e.kind = ExprKind::Unary;
              e.value = "NOT";
              e.operands = {operand};
            }
            change(Change::NullSafeComparison, e.origin, before, different ? "NOT (<=>)" : "<=>");
          } else {
            e.value = different ? "IS DISTINCT FROM" : "IS NOT DISTINCT FROM";
            const auto after = target == Dialect::SQLite ? (different ? "IS NOT" : "IS") : e.value;
            change(Change::NullSafeComparison, e.origin, before, after);
          }
          continue;
        }
      }
      if (e.kind == ExprKind::Call && model.sourceExtension != SqlExtension::None &&
          (model.sourceExtension != targetLanguage.extension ||
           !(options.language.nativeProductVersion == targetLanguage.nativeProductVersion)) &&
          (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
        const auto builtin = builtinOperator(model.sourceProfile(), e.name, e.nameQuoted, e.argumentCount());
        if (builtin && builtin->nativeProfile != SqlExtension::None && model.sourceExtension != targetLanguage.extension) {
          issue(errors, e.origin, builtin->name + " requires an explicit mapping for the target product");
          continue;
        }
        if (builtin && builtin->nativeTableResult) {
          const auto *before = builtin->nativeTableResult(options.language);
          const auto *after = builtin->nativeTableResult(targetLanguage);
          if (before->arityKnown && after->arityKnown && before->columns.size() != after->columns.size()) {
            issue(errors, e.origin, builtin->name + " returns different columns in the selected product releases");
            continue;
          }
        }
      }
      if (family) {
        if (source != target && e.kind == ExprKind::Call && !e.routineResolved) {
          const auto builtin = builtinOperator(source, e.name, e.nameQuoted, e.operands.size());
          if (builtin && !builtinOperator(target, e.name, e.nameQuoted, e.operands.size()))
            issue(errors, e.origin, builtin->name + " has no target builtin in this dialect");
        }
        continue;
      }
      auto numeric = [](ValueType t) {
        return t == ValueType::Integer || t == ValueType::Decimal;
      };
      auto temporal=[&](ExprId id) {
        const auto family=model.types.get(q.expressions.at(id).sqlType).family;
        return family==TypeFamily::Date || family==TypeFamily::Time || family==TypeFamily::Timestamp || family==TypeFamily::Interval;
      };
      if(e.kind==ExprKind::Binary && (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%"))
        for(auto id:e.operands)if(temporal(id)) {
          issue(errors,e.origin,"temporal arithmetic requires an explicit interval/calendar and result-type mapping");break;
        }
      auto mixed = [&](const std::vector<ExprId> &ids) {
        ValueType previous = ValueType::Unknown;
        const bool anyTemporal=std::any_of(ids.begin(),ids.end(),temporal);
        if(anyTemporal)for(auto id:ids) {
          const auto &expression=q.expressions.at(id);
          if(expression.kind!=ExprKind::Null && !temporal(id))return true;
        }
        for (auto id : ids) {
          const auto type = q.expressions.at(id).type;
          if (type == ValueType::Unknown || type == ValueType::Null)
            continue;
          if (previous != ValueType::Unknown && type != previous &&
              !(numeric(type) && numeric(previous)))
            return true;
          previous = type;
        }
        return false;
      };
      if (e.kind == ExprKind::Binary && e.operands.size() == 2) {
        if (e.value == "+" || e.value == "-" || e.value == "*")
          for (auto id : e.operands) {
            const auto type = q.expressions.at(id).type;
            if (type != ValueType::Unknown && type != ValueType::Null &&
                !numeric(type)) {
              issue(errors, e.origin,
                    "arithmetic/string/boolean implicit conversions differ "
                    "between dialects; use an explicit typed rewrite");
              break;
            }
          }
        else if ((e.value == "=" || e.value == "<>" || e.value == "<" ||
                  e.value == ">" || e.value == "<=" || e.value == ">=") &&
                 mixed(e.operands))
          issue(errors, e.origin,
                "mixed-type comparison requires an explicit coercion/collation "
                "policy");
      }
      if (e.kind == ExprKind::Call && e.name.size() == 1 &&
          (asciiUpper(e.name[0]) == "COALESCE" ||
           asciiUpper(e.name[0]) == "NULLIF") &&
          mixed(e.operands))
        issue(errors, e.origin,
              "mixed-type function arguments require an explicit "
              "result/coercion policy");
      if (e.kind == ExprKind::Case) {
        std::vector<ExprId> values;
        for (std::size_t i = e.value == "simple" ? 2 : 1; i < e.operands.size();
             i += 2)
          values.push_back(e.operands[i]);
        if (!e.operands.empty())
          values.push_back(e.operands.back());
        if (source == Dialect::MySQL && target == Dialect::PostgreSQL &&
            !mysqlResultScalePortable(model, q, values))
          issue(errors, e.origin, "CASE requires a typed result and matching decimal scales");
        else if (mixed(values))
          issue(errors, e.origin,
                "mixed-type CASE results require an explicit result/coercion "
                "policy");
      }
      if (e.kind == ExprKind::Variable ||
          (e.kind == ExprKind::Parameter && !e.localSymbol))
        issue(errors, e.origin,
              "session variables/bind parameters require an explicit target "
              "binding policy");
      if (e.extraOrEmpty().unresolvedBooleanName)
        issue(errors, e.origin, "SQLite TRUE/FALSE needs column metadata to distinguish a name from a literal");
      if (e.kind == ExprKind::Binary &&
          (e.value == "/" || e.value == "%" || e.value == "DIV" || e.value == "XOR" || e.value == "ILIKE" ||
           e.value == "NOT ILIKE" ||
           e.value == "CONCAT"))
        issue(errors, e.origin,
              "operator " + e.value +
                  " has precision/null/collation semantics requiring an "
                  "explicit rewrite");
      if ((source != target || model.sourceExtension != targetLanguage.extension) &&
          e.kind == ExprKind::Binary &&
          postgresDistanceOperator(model.sourceProfile(q), e.value) != PostgresDistance::None) {
        issue(errors, e.origin, "PostgreSQL " + e.value + " requires explicit distance operator and input type mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::Binary &&
          hasFeatureGrammar(model.sourceProfile(), SqlFeature::PostgresJsonOperators) &&
          (postgresJsonOperator(e.value) ||
           (e.value == "-" && e.operands.size() == 2 &&
            postgresNativeType(model.types.get(q.expressions.at(e.operands.front()).sqlType), "jsonb"))))
        issue(errors, e.origin, "PostgreSQL operator " + e.value +
            " needs an explicit target mapping for its operand types and result semantics");
      if (e.kind == ExprKind::String && e.value.empty() &&
          (source == Dialect::Oracle || target == Dialect::Oracle))
        issue(errors, e.origin, dmSource || targetLanguage.extension == SqlExtension::Dameng
              ? "Dameng empty strings depend on COMPATIBLE_MODE; an explicit string/null policy is required"
              : "Oracle empty string is NULL; an explicit string/null policy is required");
      if (e.kind == ExprKind::Call) {
        auto n = e.name.empty() ? "" : asciiUpper(e.name.back());
        if (source != target) {
          if (const auto count = lowerWideCount(model, q, e)) {
            const auto id = static_cast<ExprId>(&e - q.expressions.data());
            if (renderWideCount(*count, {target, targetLanguage.extension}, q, e, appended,
                                options.language.limits.nodes, windowBases.count(id) != 0)) {
              change(Change::WideCount, e.origin, "COUNT_BIG", e.kind == ExprKind::Call ? "COUNT" : "64-bit count");
            } else {
              issue(errors, e.origin, "COUNT_BIG requires an equivalent 64-bit aggregate and NULL/equality semantics");
            }
            continue;
          }
        }
        if (transferredWindowCalls.count(static_cast<ExprId>(&e - q.expressions.data()))) {
          if (e.name.size() > 1)
            change(Change::Qualifier, e.origin, joinNames(e.name), n);
          e.name = {n};
          e.nameQuoted = {false};
          e.routineResolved = false;
          e.extraMut().routineSchema.clear();
          continue;
        }
        if ((source == Dialect::Db2 || target == Dialect::Db2) &&
            (n == "COUNT" || n == "COUNT_BIG" || n == "SUM" || n == "AVG"))
          issue(errors, e.origin, "Db2 aggregates require an explicit result width, precision and overflow mapping");
        if((n=="SUM" || n=="AVG") && !e.routineResolved && e.operands.size()==1) {
          const auto &input=model.types.get(q.expressions.at(e.operands[0]).sqlType);
          const auto from=resolveAggregateType(source,n,input),to=resolveAggregateType(target,n,input);
          const auto known=[](const SqlType &type){return (type.family==TypeFamily::Integer && type.bits) || (type.family==TypeFamily::Floating && type.bits) || type.family==TypeFamily::Decimal;};
          if(!to.error.empty() || (known(from.type) && known(to.type) &&
             (from.type.family!=to.type.family || from.type.bits!=to.type.bits || from.type.unsignedInteger!=to.type.unsignedInteger ||
              from.type.precision!=to.type.precision || from.type.scale!=to.type.scale ||
              (from.type.family==TypeFamily::Decimal && (!from.type.precision || !from.type.scale || !to.type.precision || !to.type.scale)))))
            issue(errors,e.origin,"aggregate result domains / overflow or fractional behavior differ in this target; an explicit typed aggregate mapping is required");
        }
        if ((n == "CHAR_LENGTH" || n == "CHARACTER_LENGTH") &&
            (target == Dialect::Oracle || target == Dialect::SQLServer))
          issue(errors, e.origin,
                "character length functions differ for empty strings/trailing "
                "spaces in this target");
        if(e.routineResolved && portableCalls.count(n) && e.extraOrEmpty().routineSchema!="pg_catalog")
          issue(errors,e.origin,"resolved source routine cannot be assumed equivalent to a target builtin with the same name");
        if (e.name.size() != 1 || !portableCalls.count(n))
          issue(errors, e.origin,
                "function " + n +
                    " has no proven cross-dialect mapping (evaluation, types "
                    "or volatility may differ)");
        else {
          e.name = {n};
          e.nameQuoted = {false};
        }
      }
      if (e.kind==ExprKind::AggregateFilter &&
          target!=Dialect::PostgreSQL && target!=Dialect::SQLite) {
        const auto id=static_cast<ExprId>(&e-q.expressions.data());
        if(!countFilterTarget || e.operands.size()!=2 ||
           !portableCountPredicate(model,q,e.operands[1]) ||
           windowBases.count(id)) {
          issue(errors,e.origin,"aggregate FILTER needs a verified target rewrite for this expression and dialect");
          continue;
        }
        auto call=q.expressions.at(e.operands.front());
        const auto native=builtinOperator(source,call.name,call.nameQuoted,call.operands.size());
        const bool resolved=!call.routineResolved || (call.extraOrEmpty().routineSchema=="pg_catalog" &&
            call.routineKind==RoutineKind::Aggregate && call.routineVolatility==FunctionVolatility::Immutable);
        if(call.kind!=ExprKind::Call || !native || native->name!="COUNT" || !resolved ||
           call.distinct || call.operands.size()!=1) {
          issue(errors,e.origin,"only native COUNT without DISTINCT has an implemented FILTER-to-CASE rewrite");
          continue;
        }
        auto argument=call.operands.front();
        const auto &original=q.expressions.at(argument);
        const bool star=original.kind==ExprKind::Star && original.name.empty();
        if(!star && !portableCountOperand(q,model.types.get(original.sqlType),original) &&
           !exactSignedIntegerLiteral(q,argument,false)) {
          issue(errors,e.origin,"COUNT FILTER needs a portable scalar argument");
          continue;
        }
        if(q.expressions.size()+appended.size()+3>options.language.limits.nodes) {
          issue(errors,e.origin,"target expression node limit exceeded");
          continue;
        }
        const auto put=[&](ModelExpression value) {
          const auto next=static_cast<ExprId>(q.expressions.size()+appended.size());
          appended.push_back(std::move(value));
          return next;
        };
        if(star) {
          ModelExpression one;
          one.kind=ExprKind::Number;one.type=ValueType::Integer;one.value="1";one.origin=original.origin;
          argument=put(std::move(one));
        }
        ModelExpression null;
        null.kind=ExprKind::Null;null.type=ValueType::Null;null.origin=e.origin;
        ModelExpression conditional;
        conditional.kind=ExprKind::Case;conditional.value="searched";conditional.origin=e.origin;
        conditional.operands={e.operands[1],argument,put(std::move(null))};
        call.origin=e.origin;
        call.name={target==Dialect::SQLServer?"COUNT_BIG":"COUNT"};
        call.nameQuoted={false};
        call.operands={put(std::move(conditional))};
        change(Change::AggregateFilter,e.origin,"COUNT(…) FILTER (WHERE …)",
               call.name.front()+"(CASE WHEN … THEN … ELSE NULL END)");
        e=std::move(call);
      }
      if (e.kind == ExprKind::Boolean && target != Dialect::PostgreSQL &&
          target != Dialect::SQLite && target != Dialect::H2)
        issue(errors, e.origin,
              "target SQL boolean representation needs context-aware mapping");
    }
    q.expressions.insert(q.expressions.end(),std::make_move_iterator(appended.begin()),std::make_move_iterator(appended.end()));
    bool expandedGroupByAll = false;
    if (oracleSource && q.groupByAll && !nativeOracleGroupingAll) {
      if (!q.oracleGroupingKeysResolved) {
        issue(errors, q.origin, "GROUP BY ALL requires a proven SELECT expansion and routine kinds before conversion");
      } else if (q.expressions.size() + q.groupBy.size() > targetLanguage.limits.nodes) {
        errors.push_back({DiagnosticCode::ResourceLimit, q.origin, "GROUP BY ALL rewrite exceeds the expression budget"});
      } else {
        // Keep SELECT expressions independent of any target grouping-key rewrite.
        for (auto &key : q.groupBy) {
          auto expression = q.expressions.at(key);
          key = static_cast<ExprId>(q.expressions.size());
          q.expressions.push_back(std::move(expression));
        }
        q.groupByAll = false;
        expandedGroupByAll = true;
        change(Change::GroupingAll, q.origin, "GROUP BY ALL",
               q.groupBy.empty() ? "no explicit grouping key" : std::to_string(q.groupBy.size()) + " explicit grouping keys");
      }
    }
    if (!family || inlineOracleAliases || (oracleSource && !q.groupBy.empty())) {
      auto aliases = [&](ExprId root, bool inspectNested) {
        std::vector<ExprId> work;
        if (root)
          work.push_back(root);
        std::set<ExprId> seen;
        while (!work.empty()) {
          const auto id = work.back();
          work.pop_back();
          if (!id || id >= q.expressions.size() || !seen.insert(id).second)
            continue;
          auto &e = q.expressions[id];
          if (e.outputColumn && *e.outputColumn < q.projections.size()) {
            const auto index = *e.outputColumn;
            const auto ref = q.projections[index].expression;
            if (ref == id) {
              issue(errors, e.origin, "cyclic output alias reference");
              continue;
            }
            const auto origin = e.origin;
            const auto &replacement = q.expressions.at(ref);
            const bool positional = e.kind == ExprKind::Number || (oracleSource && oracleGroupingNumericLiteral(q, id));
            change(positional ? Change::GroupingPosition : Change::GroupingAlias, origin,
                   positional ? "position " + std::to_string(index + 1) : joinNames(e.name),
                   replacement.kind == ExprKind::Name ? joinNames(replacement.name) :
                                                        "SELECT expression " + std::to_string(index + 1));
            e = replacement;
            e.origin = origin;
          } else if (e.kind == ExprKind::Name && !e.binding && !e.localSymbol &&
                     e.name.size() == 1 &&
                     std::any_of(q.projections.begin(), q.projections.end(),
                                 [&](const auto &p) {
                                   return !p.alias.empty() &&
                                          p.alias == e.name[0];
                                 }))
            issue(errors, e.origin,
                  "column/output-alias precedence needs complete source "
                  "metadata before conversion");
          if (inspectNested)
            work.insert(work.end(), e.operands.begin(), e.operands.end());
        }
      };
      const bool targetGroupAlias = mysqlFamily(target) ||
                                    target == Dialect::PostgreSQL ||
                                    target == Dialect::SQLite;
      const bool targetHavingAlias =
          mysqlFamily(target) || target == Dialect::SQLite;
      for (auto id : q.groupBy) {
        if (q.groupByAll) break;
        const bool oraclePosition = oracleSource && q.context.oracleGroupByPositionEnabled &&
                                    oracleGroupingPosition(q, id).has_value();
        if (oraclePosition && !q.expressions.at(id).outputColumn) {
          issue(errors, q.expressions.at(id).origin, "Oracle GROUP BY position needs an expanded SELECT list");
          continue;
        }
        if (!expandedGroupByAll && ((!targetGroupAlias && !family) || inlineOracleAliases || oraclePosition)) {
          const auto &e = q.expressions.at(id);
          if ((mysqlFamily(source) || source == Dialect::PostgreSQL ||
               source == Dialect::SQLite) &&
              e.kind == ExprKind::Number && !e.outputColumn)
            issue(errors, e.origin,
                  "GROUP BY position needs a known expanded SELECT shape "
                  "before conversion");
          aliases(id, true);
        }
        if (!oracleSource || !oracleGroupingNumericLiteral(q, id)) continue;
        const auto group = q.expressions.at(id);
        if (target == Dialect::SQLServer) {
          issue(errors, group.origin, "SQL Server needs a row-dependent GROUP BY key or a separate aggregate rewrite");
          continue;
        }
        if (q.expressions.size() + 2 > targetLanguage.limits.nodes) {
          errors.push_back({DiagnosticCode::ResourceLimit, group.origin, "grouping value rewrite exceeds the expression budget"});
          continue;
        }
        // A bare number can denote a SELECT ordinal. A computed constant
        // preserves the value without depending on target session settings.
        const auto value = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(group);
        ModelExpression zero;
        zero.kind = ExprKind::Number;
        zero.origin = group.origin;
        zero.value = "0";
        const auto zeroId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(zero));
        auto &expression = q.expressions.at(id);
        expression.kind = ExprKind::Binary;
        expression.value = "+";
        expression.operands = {value, zeroId};
        const auto literal = group.kind == ExprKind::Unary ?
            group.value + q.expressions.at(group.operands.front()).value : group.value;
        change(Change::GroupingPosition, group.origin, literal, literal + " + 0");
      }
      if ((!targetHavingAlias && !family) || inlineOracleAliases || expandedGroupByAll)
        aliases(q.having, true);
    }
    if (!q.distinctSelection) preserveNullOrdering(q, q.orderBy, q.origin);
    if (source == Dialect::SQLServer && !q.namedWindows.empty()) {
      for (const auto &window : q.namedWindows)
        change(Change::WindowDeclaration, window.origin, "WINDOW " + window.name, "resolved inline OVER specification");
      q.namedWindows.clear();
    }
    for (auto &window : q.namedWindows) {
      preserveNullOrdering(q, window.specification.ordering, window.origin);
      preserveExclusion(window.specification,window.origin);
    }
    if (q.ddl) {
      auto &d = *q.ddl;
      if (d.sqlServerMemoryOptimization) {
        if (target != Dialect::SQLServer)
          issue(errors, d.sqlServerMemoryOptimization->origin, "SQL Server table type storage requires native In-Memory OLTP semantics");
        else if (auto version = sqlServerMemoryTypeVersionError(d, targetLanguage))
          errors.push_back(std::move(*version));
      }
      for (const auto &index : d.sqlServerLocalIndexes) {
        if (target != Dialect::SQLServer)
          issue(errors, index.origin, "SQL Server local table indexes require native index storage");
        else if (!targetLanguage.sqlServerAtLeast(12) ||
                 (index.unique && !targetLanguage.sqlServerAtLeast(13)) ||
                 (!index.included.empty() && !targetLanguage.sqlServerAtLeast(15)))
          errors.push_back({DiagnosticCode::UnsupportedVersion, index.origin,
                            "the target SQL Server version does not support this inline index"});
      }
      if (d.trino && target != Dialect::Trino)
        issue(errors, q.origin, "Trino table properties, LIKE options, and object security require a native target mapping");
      if (d.object == ObjectKind::Sequence && (source == Dialect::MariaDB || target == Dialect::MariaDB)) {
        if (source != target)
          issue(errors, q.origin, "MariaDB sequence DDL requires native storage and allocation semantics");
        else if (featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available ||
                 (d.mariaDbSequenceType &&
                  featureStatus(target, targetLanguage, SqlFeature::MariaDbTypedSequences) != FeatureStatus::Available))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            d.mariaDbSequenceType ? "typed sequences require MariaDB 11.5 or later" :
                                                    "sequences require MariaDB 10.3 or later"});
      }
      const auto checkColumnVisibility = [&](const std::optional<ColumnVisibility> &visibility) {
        if (!visibility) return;
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, visibility->origin, "column visibility changes wildcard and implicit INSERT semantics");
        else if (featureStatus(target, targetLanguage, SqlFeature::InvisibleColumns) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, visibility->origin, "target version lacks invisible columns"});
      };
      if (d.oracleView && target == Dialect::Oracle) {
        const auto &view = *d.oracleView;
        if (targetLanguage.extension != SqlExtension::None)
          issue(errors, view.origin, "Oracle view clauses require native Oracle semantics");
        else {
          for (const auto &property : view.visibility) checkColumnVisibility(property.second);
          if (!targetLanguage.oracleAtLeast(12) &&
              (view.editionable || view.bequeathCurrentUser || view.action == OracleViewAction::Editionable ||
               view.action == OracleViewAction::Noneditionable))
            errors.push_back({DiagnosticCode::UnsupportedVersion, view.origin,
                              "explicit editionability and BEQUEATH require Oracle 12c or later"});
          if (!targetLanguage.oracleAtLeast(11) && (view.editioning || view.action == OracleViewAction::ReadOnly ||
                                                    view.action == OracleViewAction::ReadWrite))
            errors.push_back({DiagnosticCode::UnsupportedVersion, view.origin, "target version lacks Oracle editioning views"});
        }
      }
      for (const auto &column : d.definitions) checkColumnVisibility(column.visibility);
      for (const auto &action : d.actions) {
        checkColumnVisibility(action.columnVisibility);
        if (action.column) checkColumnVisibility(action.column->visibility);
      }
      const auto checkKeyHeader = [&](const auto &index) {
        if (source == target && model.sourceExtension == targetLanguage.extension) return;
        if (index.mysqlConstraint || index.comment)
          issue(errors, index.origin, "不能自动映射索引约束名称或索引注释");
      };
      const auto checkExpressionKeys = [&](const auto &keys) {
        for (const auto &key : keys) {
          if (!key.mysqlExpressionKey) continue;
          const auto origin = q.expressions.at(key.expression).origin;
          if (key.mysqlArray) {
            const auto where = key.mysqlArray->keyword;
            if (source != Dialect::MySQL || target != Dialect::MySQL ||
                model.sourceExtension != SqlExtension::None || targetLanguage.extension != SqlExtension::None)
              issue(errors, where, "多值索引将一行展开为多个键，目标方言需要明确的映射方案");
            else if (featureStatus(target, targetLanguage, SqlFeature::MySqlMultiValuedIndex) != FeatureStatus::Available)
              errors.push_back({DiagnosticCode::UnsupportedVersion, where, "多值索引需要 MySQL 8.0.17 或更高版本"});
            continue;
          }
          if (source != target)
            issue(errors, origin, "functional index keys require an explicit target index mapping");
          else if (featureStatus(target, targetLanguage, SqlFeature::MySqlExpressionIndex) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                              "functional index keys require MySQL 8.0.13 or later"});
        }
      };
      const auto checkVisibility = [&](const std::optional<MySqlIndexVisibility> &visibility) {
        if (!visibility) return;
        if (source != target)
          issue(errors, visibility->origin, "index visibility requires an explicit target optimizer policy");
        else if (featureStatus(target, targetLanguage, SqlFeature::MySqlIndexVisibility) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, visibility->origin,
                            "target version lacks this index visibility option"});
      };
      const auto checkTiDbPredicate = [&](ExprId predicate) {
        if (!predicate) return;
        const auto origin = q.expressions.at(predicate).origin;
        if (source != target)
          issue(errors, origin, "TiDB partial indexes require an explicit target index mapping");
        else if (featureStatus(target, targetLanguage, SqlFeature::TiDbPartialIndex) != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, origin, "partial indexes require a TiDB 8.5.7 or later target"});
      };
      if (source == Dialect::TiDB || target == Dialect::TiDB) checkTiDbPredicate(d.predicate);
      checkVisibility(d.mysqlIndexVisibility);
      checkExpressionKeys(d.keys);
      for (const auto &index : d.tableIndexes) {
        checkKeyHeader(index);
        checkExpressionKeys(index.keys);
        checkVisibility(index.visibility);
        checkTiDbPredicate(index.predicate);
      }
      for (const auto &action : d.actions) {
        if (action.kind == AlterKind::SetGenerationExpression || action.kind == AlterKind::DropGenerationExpression) {
          const bool setting = action.kind == AlterKind::SetGenerationExpression;
          const auto feature = setting ? SqlFeature::PostgresSetGenerationExpression : SqlFeature::PostgresDropGenerationExpression;
          if (source != target)
            issue(errors, action.origin, "ALTER generation expression requires a target-specific storage migration");
          else if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, action.origin,
                              setting ? "SET EXPRESSION requires PostgreSQL 17 or later"
                                      : "DROP EXPRESSION requires PostgreSQL 13 or later"});
        }
        checkVisibility(action.indexVisibility);
        if (action.index) {
          checkKeyHeader(*action.index);
          checkExpressionKeys(action.index->keys);
          checkVisibility(action.index->visibility);
          checkTiDbPredicate(action.index->predicate);
        }
      }
      if (d.tiDbTtl) {
        const auto &ttl = *d.tiDbTtl;
        if (source != target)
          issue(errors, ttl.origin, "TiDB TTL deletes rows in the background and requires an explicit target policy");
        else if (featureStatus(target, targetLanguage, ttl.jobInterval ? SqlFeature::TiDbTtlJobInterval : SqlFeature::TiDbTtl)
                 != FeatureStatus::Available)
          errors.push_back({DiagnosticCode::UnsupportedVersion, ttl.origin,
                            ttl.jobInterval ? "TTL_JOB_INTERVAL requires TiDB 6.6 or later"
                                            : "table TTL requires TiDB 6.5 or later"});
      }
      if (!d.mysqlAlterDirectives.empty()) {
        if (source != target || (d.object == ObjectKind::Index && model.sourceExtension != targetLanguage.extension))
          issue(errors, d.mysqlAlterDirectives.front().origin,
                "在线 DDL 的存储算法和锁级别需要明确的目标方言映射");
        else if (const auto error = mysqlAlterDirectiveError(target, targetLanguage, d.mysqlAlterDirectives))
          errors.push_back(*error);
      }
      if (target == Dialect::Oracle && (d.ifExists || d.ifNotExists) &&
          featureStatus(target, targetLanguage, SqlFeature::OracleExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "guarded DDL requires an Oracle 19.28 or 23+ conversion target"});
      if (source == target && target == Dialect::PostgreSQL && usesCoreSqlGrammar(model.sourceExtension)) {
        const auto checkGeneration = [&](const auto &column) {
          if (!column.generated) return;
          const auto feature = column.stored ? SqlFeature::PostgresStoredGenerated : SqlFeature::PostgresVirtualGenerated;
          if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, column.origin,
                              column.stored ? "stored generated columns require PostgreSQL 12 or later"
                                            : "virtual generated columns require PostgreSQL 18 or later"});
        };
        for (const auto &column : d.definitions) checkGeneration(column);
        for (const auto &action : d.actions)
          if (action.column) checkGeneration(*action.column);
      }
      const auto checkConstraint = [&](const auto &constraint) {
        if ((source != target || model.sourceExtension != targetLanguage.extension) &&
            constraint.clustering != PrimaryKeyClustering::Unspecified)
          issue(errors, constraint.origin, "primary key clustering requires an explicit target mapping");
        else if (source != target && !constraint.sqlServerKeyDescending.empty())
          issue(errors, constraint.origin, "constraint index ordering requires an explicit target mapping");
        const auto &postgres = constraint.postgres;
        if (!postgres) return;
        if (source != target) {
          issue(errors, constraint.origin, "PostgreSQL constraint options require explicit target key and referential semantics");
        } else if (postgres->temporal() &&
                   featureStatus(target, targetLanguage, SqlFeature::PostgresTemporalConstraints) != FeatureStatus::Available) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "temporal constraints require a PostgreSQL 18 or later conversion target"});
        } else if (postgres->nullsNotDistinct && !targetLanguage.postgresAtLeast(15)) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "UNIQUE NULLS DISTINCT options require PostgreSQL 15 or later"});
        } else if (!postgres->includedColumns.empty() && !targetLanguage.postgresAtLeast(11)) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, constraint.origin,
                            "constraint INCLUDE requires PostgreSQL 11 or later"});
        }
      };
      const auto checkColumn = [&](const auto &column) {
        if (column.dorisRole && (source != target || model.sourceExtension != targetLanguage.extension))
          issue(errors, column.dorisRole->origin, "Doris key and aggregation roles require the same storage model");
        if (source != target && column.autoRandom)
          issue(errors, column.autoRandom->origin, "TiDB AUTO_RANDOM requires an explicit target mapping");
        for (const auto &constraint : column.constraints) checkConstraint(constraint);
      };
      for (const auto &column : d.definitions) checkColumn(column);
      for (const auto &constraint : d.constraints) checkConstraint(constraint);
      for (const auto &action : d.actions) {
        if (action.mysqlPlacement &&
            !mysqlPlacementSupported({target, targetLanguage.extension}, action.kind, action.mysqlPlacement->kind))
          issue(errors, action.mysqlPlacement->origin, "column order affects wildcard projections and positional writes");
        if (action.ifExists && (action.kind == AlterKind::ModifyColumn || action.kind == AlterKind::ChangeColumn) &&
            !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::MySqlGuardedColumnReplacement))
          issue(errors, action.origin, "target cannot preserve conditional column replacement");
        if (action.dorisChange && (!action.dorisChange->group || action.origin.begin == action.dorisChange->group->begin) &&
            (source != target || model.sourceExtension != targetLanguage.extension))
          issue(errors, action.dorisChange->origin, "Doris schema change options require the same rollup and column layout");
        if (action.column) checkColumn(*action.column);
        if (action.constraint) checkConstraint(*action.constraint);
      }
      if (d.object == ObjectKind::TableGroup &&
          (source != target || model.sourceExtension != targetLanguage.extension ||
           !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::OceanBaseTableGroup)))
        issue(errors, q.origin, "OceanBase TABLEGROUP requires a matching target mode");
      if (d.object == ObjectKind::Type &&
          (source != target || model.sourceExtension != targetLanguage.extension))
        issue(errors, q.origin, "user-defined types require an explicit mapping for the target product");
      if (d.object == ObjectKind::Type && source == Dialect::SQLServer && target == source) {
        if (q.kind == StatementKind::Create && !targetLanguage.sqlServerAtLeast(10))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "user-defined table types require SQL Server 2008 or later"});
        if (q.kind == StatementKind::Drop && d.ifExists && !targetLanguage.sqlServerAtLeast(13))
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "DROP TYPE IF EXISTS requires SQL Server 2016 or later"});
      }
      if (d.postgresTypeAlter && source == target && model.sourceExtension == targetLanguage.extension) {
        if (!options.qualifiers.empty())
          issue(errors, q.origin, "ALTER TYPE qualifier changes require mapping referenced types, collations and destination schemas");
        using Attribute = BasicPgTypeAttributeAlter<std::string, std::vector<std::string>>;
        if (const auto *attributes = std::get_if<std::vector<Attribute>>(d.postgresTypeAlter.get()))
          for (const auto &attribute : *attributes)
            if (attribute.action == PgTypeAttributeAction::Drop &&
                featureStatus(target, targetLanguage, SqlFeature::PostgresDropTypeAttribute) ==
                    FeatureStatus::RequiresNewerVersion)
              errors.push_back({DiagnosticCode::UnsupportedVersion, attribute.origin,
                                "DROP ATTRIBUTE requires YugabyteDB 2025.2.5 or 2026.1.1 and later"});
      }
      for (const auto &option : d.distribution)
        if (option.kind == DistributionOptionKind::Sharding &&
            featureStatus(target, targetLanguage, SqlFeature::OceanBaseTableGroupSharding) ==
                FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, option.origin,
                            "the target needs OceanBase 4.2 or later for TABLEGROUP SHARDING"});
      if (d.sqlServerCreateOrAlter && target == Dialect::SQLServer &&
          featureStatus(target, targetLanguage, SqlFeature::SqlServerCreateOrAlter) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "CREATE OR ALTER requires SQL Server 2016 SP1 or later"});
      if (source != target) {
        if ((q.kind == StatementKind::Alter && d.object == ObjectKind::View && q.source) ||
            d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty())
          issue(errors, q.origin, "view replacement and attributes require an explicit target deployment policy");
        if (d.oracleView)
          issue(errors, d.oracleView->origin, "Oracle view definition or maintenance requires an explicit target deployment policy");
        if (d.postgresNamespace)
          issue(errors, d.postgresNamespace->origin, "PostgreSQL database or schema policy requires its native target");
        for (const auto &option : d.distribution)
          issue(errors, option.origin, std::string(distributionOptionName(option.kind)) +
                                        " requires an explicit target mapping");
        if (d.indexScope != IndexScope::Unspecified)
          issue(errors, q.origin, "OceanBase index scope requires an explicit target mapping");
      }
      if (source == target && target == Dialect::PostgreSQL && d.postgresNamespace) {
        const auto &ns = *d.postgresNamespace;
        const int required = ns.action == PgNamespaceAction::ForceDrop ? 13 :
            ns.action == PgNamespaceAction::RefreshCollation ? 15 : 0;
        if (required && !targetLanguage.postgresAtLeast(required))
          errors.push_back({DiagnosticCode::UnsupportedVersion, ns.origin,
                            "this database operation requires PostgreSQL " + std::to_string(required) + " or later"});
        for (const auto &option : ns.options) {
          const auto &info = postgresDatabaseOption(option.kind);
          int major = info.major;
          if (option.kind == PgDatabaseOptionKind::LocaleProvider) {
            const auto *value = std::get_if<std::string>(&option.value);
            if (value && asciiUpper(*value) == "BUILTIN") major = 17;
          }
          if (major && !targetLanguage.postgresAtLeast(major))
            errors.push_back({DiagnosticCode::UnsupportedVersion, option.origin,
                              std::string(info.name) + " requires PostgreSQL " + std::to_string(major) + " or later"});
        }
      }
      if (targetLanguage.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database &&
          q.kind == StatementKind::Create && d.ifNotExists &&
          featureStatus(target, targetLanguage, SqlFeature::OpenGaussDatabaseExistenceGuard) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "CREATE DATABASE IF NOT EXISTS requires openGauss 7 or later"});
      if (d.sqlServerAlterIndex && source != target)
        issue(errors, d.sqlServerAlterIndex->origin,
              "SQL Server index maintenance requires an explicit target deployment policy");
      if (d.partition && source != target)
        issue(errors, d.partition->origin, "physical partition routing requires explicit target partition mapping");
      if (d.partitionOperation && source != target)
        issue(errors, d.partitionOperation->origin, "partition operation requires explicit mapping for this target");
      if (d.oracleView && !options.qualifiers.empty() && !d.oracleView->keys.empty()) {
        auto view = std::make_shared<ModelOracleView>(*d.oracleView);
        for (auto &key : view->keys) mappedName(key.referencedTable, key.origin);
        d.oracleView = std::move(view);
      }
      mappedName(d.name,q.origin);
      mappedName(d.indexedTable,q.origin);
      mappedName(d.likeTable,q.origin);
      if (d.postgresPartitionLink) {
        auto link = std::make_shared<BasicPgPartitionLink<std::vector<std::string>>>(*d.postgresPartitionLink);
        if (link->polarSkipConstraintValidation) {
          const auto status = featureStatus(target, targetLanguage, SqlFeature::PolarDbSkipPartitionConstraintValidation);
          if (status != FeatureStatus::Available)
            errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                           : DiagnosticCode::UnsupportedSyntax,
                *link->polarSkipConstraintValidation, "NOCHECK_CONSTRAINT requires a compatible PolarDB target and validation policy"});
        }
        mappedName(link->relation, link->relationOrigin);
        d.postgresPartitionLink = std::move(link);
      }
      for (auto &n : d.names)
        mappedName(n,q.origin);
      for (auto &member : d.oceanBaseTableGroupMembers)
        mappedName(member.table, member.origin);
      for (auto &r : d.renames) {
        mappedName(r.first,q.origin);
        mappedName(r.second,q.origin);
      }
      for (auto &t : d.truncateTargets)
        mappedName(t.name,q.origin);
      if (d.cockroachIndex && (target != Dialect::PostgreSQL || targetLanguage.extension != SqlExtension::CockroachDb ||
                               (!d.cockroachIndex->targets.empty() && !options.qualifiers.empty())))
        issue(errors, d.cockroachIndex->origin, "目标方言需要明确映射 CockroachDB 的索引所属表、方法、分片、存储列和可见性");
      if (source != target && d.object == ObjectKind::Index &&
          (d.postgresIndexConcurrently || d.postgresIndexOnly || d.postgresIndexDescendants ||
           d.postgresIndexNullsDistinct || !d.postgresIndexStorage.empty() ||
           std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
             return !key.collation.empty() || !key.operatorClass.empty();
           })))
        issue(errors, q.origin, "native PostgreSQL index options require an explicit target deployment policy");
      if (!family) {
        const bool sourceCommit =
            mysqlFamily(source) || source == Dialect::Oracle;
        const bool targetCommit =
            mysqlFamily(target) || target == Dialect::Oracle;
        if (sourceCommit != targetCommit && !options.allowDdlTransactionChange && !useCanonicalMatrix)
          issue(errors, q.origin,
                "DDL transaction behavior changes (implicit commit vs "
                "transactional DDL); explicit review is required");
        if (sourceCommit != targetCommit)
          change(Change::DdlCommit,q.origin,sourceCommit?"Implicit commit":"Transactional DDL",
                 targetCommit?"Implicit commit":"Transactional DDL");
        if (d.object == ObjectKind::MaterializedView &&
            target != Dialect::PostgreSQL && target != Dialect::Oracle)
          issue(errors, q.origin,
                "target has no equivalent native materialized view; refusing "
                "to downgrade it to an ordinary view/table");
        if (d.object == ObjectKind::Sequence) {
          if (target == Dialect::SQLServer && featureStatus(target, targetLanguage, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin, "sequences require SQL Server 2012 or later"});
          else if (const auto error = convertSequence(model, q, d, source, target, targetLanguage, change))
            issue(errors, q.origin, *error);
        }
        if (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)
          issue(errors, q.origin,
                "database/schema ownership and namespace semantics require an "
                "explicit migration plan");
        if (useCanonicalMatrix)
          detail::stripUnsupportedDdlMetadataForMatrix(
              q, source, target, change.statement, activeFidelity);
        if (!d.engine.empty() || !d.characterSet.empty() ||
            !d.collation.empty() || !d.tablespace.empty() ||
            !d.onCommit.empty() || d.tableComment || d.temporary ||
            d.unlogged || !d.likeTable.empty())
          issue(errors, q.origin,
                "physical/charset/collation/temporary-table options require "
                "explicit target mappings");
        auto constraint = [&](auto &k) {
          mappedName(k.referencedTable,k.origin);
          if (k.deferrable || k.initiallyDeferred)
            if (target != Dialect::PostgreSQL && target != Dialect::Oracle)
              issue(errors, k.origin,
                    "target cannot preserve deferrable constraints");
        };
        auto column = [&](auto &col) {
          const bool matrixHandledCol = useCanonicalMatrix &&
              detail::applyCanonicalDdlColumnMatrix(
                  q, col, source, target, {target, targetLanguage.extension},
                  change.statement, activeFidelity);
          if (!matrixHandledCol)
            mappedType(col.type);
          if (col.identity != IdentityKind::None && !useCanonicalMatrix)
            issue(errors, col.origin,
                  "identity/auto-increment explicit-value and zero/sequence "
                  "semantics need an explicit policy");
          if (col.comment || !col.collation.empty() ||
              !col.characterSet.empty() || col.generated)
            issue(errors, col.origin,
                  "column comments/collation/generated-column semantics "
                  "require explicit mapping");
          for (auto &k : col.constraints)
            constraint(k);
        };
        for (auto &col : d.definitions)
          column(col);
        for (auto &k : d.constraints)
          constraint(k);
        for (auto &a : d.actions) {
          if (a.column)
            column(*a.column);
          if (a.type)
            mappedType(*a.type);
          if (a.constraint)
            constraint(*a.constraint);
        }
        if (q.kind == StatementKind::Truncate)
          issue(errors, q.origin,
                "TRUNCATE identity, foreign-key and transaction effects "
                "require explicit target policy");
        if (q.kind == StatementKind::Alter)
          for (auto &a : d.actions)
            if (a.kind == AlterKind::ModifyColumn ||
                a.kind == AlterKind::ChangeColumn)
              issue(errors, a.origin,
                    "MySQL full column replacement cannot be converted without "
                    "the previous table definition");
        if (d.withNoData && target != Dialect::PostgreSQL)
          issue(errors, q.origin,
                "WITH NO DATA has no equivalent unreadable/unpopulated state "
                "in this target");
      }
    }
  }
  if (!errors.empty())
    return false;
  model.sourceDialect = target;
  model.sourceExtension = targetLanguage.extension;
  if (options.targetLanguage && isMySqlDialect(target)) {
    model.mysqlNoBackslashEscapes = options.targetLanguage->mysqlNoBackslashEscapes;
    model.mysqlPipesAsConcat = options.targetLanguage->mysqlPipesAsConcat;
  }
  return true;
}
bool lowerTarget(ModelProgram &model, Dialect target, const ConversionOptions &options,
                 std::vector<Diagnostic> &errors) {
  return lowerTarget(model,target,options,errors,{});
}
bool lowerTypeTarget(BasicTypeSpec<std::vector<std::string>> &type,
                     Dialect source, Dialect target,
                     std::vector<Diagnostic> &errors) {
  const auto count = errors.size();
  mapType(type, source, target, errors);
  return errors.size() == count;
}
ConversionResult convertSql(Dialect source, Dialect target, std::string text,
                            ConversionOptions options) {
  ConversionResult result;
  std::vector<FidelityEntry> fidelityEntries;
  result.source = source;
  result.target = target;
  const bool bestEffort = options.mode == ConversionMode::BestEffortAnnotated;
  const auto makeFallbackComment = [&](std::string_view rawText, const std::vector<Diagnostic> &diags) {
    std::string sanitized(rawText);
    while (!sanitized.empty() &&
           (sanitized.back() == ' ' || sanitized.back() == '\t' ||
            sanitized.back() == '\r' || sanitized.back() == '\n' || sanitized.back() == ';')) {
      sanitized.pop_back();
    }
    for (std::size_t pos = 0; (pos = sanitized.find("*/", pos)) != std::string::npos;) {
      sanitized.replace(pos, 2, "* /");
      pos += 3;
    }
    std::string header = "-- [Quesail Migration: Manual review required]";
    if (!diags.empty() && !diags.front().message.empty()) {
      header += " ";
      header += diags.front().message;
    }
    return header + "\n/* ORIGINAL SQL (" + dialectName(source) + " -> " + dialectName(target) +
           "):\n" + sanitized + "\n*/";
  };
  const auto finishResult = [&]() -> ConversionResult {
    detail::finalizeConversionFidelity(result, std::move(fidelityEntries));
    return result;
  };
  const auto finishBestEffortTopLevelError = [&]() -> ConversionResult {
    result.sql = makeFallbackComment(text, result.diagnostics);
    result.manualStatements = 1;
    result.statementOutcomes.push_back({1, {0, text.size()}, ConversionDisposition::ManualRequired,
                                      result.sql, result.diagnostics});
    result.targetValidated = false;
    detail::finalizeConversionFidelity(result, std::move(fidelityEntries));
    return result;
  };
  auto targetLanguage = conversionTargetLanguage(options);
  const DialectProfile targetProfile{target, targetLanguage.extension};
  const bool damengSource = options.language.extension == SqlExtension::Dameng;
  const bool damengTarget = targetProfile.extension == SqlExtension::Dameng;
  const bool damengReadOnlyQuery = damengTarget && !damengSource && options.allowDamengReadOnlyQuery;
  if (damengTarget && !damengSource && !damengReadOnlyQuery) {
    issue(result.diagnostics, {}, "target Dameng conversion requires verified source type and session mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  const bool openGaussSource = options.language.extension == SqlExtension::OpenGauss;
  const bool openGaussTarget = targetProfile.extension == SqlExtension::OpenGauss;
  if ((openGaussSource || openGaussTarget) &&
      (openGaussSource != openGaussTarget || options.language.openGaussMode != targetLanguage.openGaussMode)) {
    issue(result.diagnostics, {}, "openGauss conversion across database products or compatibility modes requires explicit semantic mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (!usesCoreSqlGrammar(targetProfile.extension) &&
      !openGaussTarget && !damengTarget &&
      !(targetProfile.extension == SqlExtension::PrestoSql && source == Dialect::Trino) &&
      !(targetProfile.extension == SqlExtension::CockroachDb && options.language.extension == targetProfile.extension) &&
      !(hasFeatureGrammar(targetProfile, SqlFeature::YugabyteExplain) &&
        options.language.extension == targetProfile.extension) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::OceanBaseTableGroup) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::DuckDbMacros)) {
    issue(result.diagnostics, {}, "the conversion target has no SQL emitter for this dialect extension");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (options.targetLanguage && options.language.shouldStop) {
    const auto stopSource = options.language.shouldStop;
    const auto stopTarget = targetLanguage.shouldStop;
    targetLanguage.shouldStop = [stopSource, stopTarget] {
      return stopSource() || (stopTarget && stopTarget());
    };
  }
  try {
    std::vector<std::size_t> separators;
    auto normalized = normalizeConversionScript(source, text, options.language,
                                                result.diagnostics, &separators);
    if (!result.diagnostics.empty())
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    Compilation tokens(source, normalized, options.language, "<conversion>");
    lex(tokens, true, true);
    if (!tokens.diagnostics.empty()) {
      result.diagnostics = tokens.diagnostics;
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    }
    std::vector<Token> stream;
    for (const auto &t : tokens.tokens) {
      if (t.kind != TokenKind::Comment)
        stream.push_back(t);
      else if (polarDbHintAt(tokens, t.range.begin)) {
        // Statement splitting would discard a leading hint before lowering.
        issue(result.diagnostics, t.range, "conversion cannot preserve PolarDB optimizer hints");
        return bestEffort ? finishBestEffortTopLevelError() : finishResult();
      }
    }
    ConversionCatalog catalog(options.catalog);
    ScriptContext context(source, &catalog, options.names);
    ScriptLexicalHazards lexicalHazards;
    std::size_t cursor = 0, count = 0;
    BoundedOutputBuffer reportBuffer(options.maxModelBytes, options.language.shouldStop);
    std::ostream report(&reportBuffer);
    report.exceptions(std::ios::badbit | std::ios::failbit);
    const auto reportModel = [&](const auto &write) {
      if (!options.maxModelBytes || result.modelReportTruncated) return;
      try {
        write();
      } catch (const std::length_error &) {
        result.modelReportTruncated = true;
        reportBuffer.value.clear();
      }
    };
    reportModel([&] {
      report << "{\"source\":\"" << dialectName(source) << "\",\"target\":\""
             << dialectName(target) << "\",\"statements\":[";
    });
    bool comma = false;
    const auto reportStatement = [&](std::size_t begin, std::size_t end, const auto &dump) {
      reportModel([&] {
        if (comma) report << ',';
        report << "{\"sourceRange\":{\"begin\":" << begin << ",\"end\":" << end
               << "},\"model\":" << dump(reportBuffer.remaining()) << "}";
        comma = true;
      });
    };
    std::string generated;
    bool sqlServerBatchClosed=false,insertedSqlServerBatch=false;
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    const std::size_t diagLimit = std::max<std::size_t>(1, options.language.limits.diagnostics);
    const auto recordOutcome = [&](std::size_t stmtNo, SourceRange origin, ConversionDisposition disp,
                                   std::string stmtSql, std::vector<Diagnostic> stmtDiags,
                                   bool sourceBatch, bool needsBatch, bool closesBatch) -> bool {
      if (disp == ConversionDisposition::Equivalent) ++result.equivalentStatements;
      else if (disp == ConversionDisposition::Degraded) ++result.degradedStatements;
      else ++result.manualStatements;
      result.statementOutcomes.push_back({stmtNo, origin, disp, stmtSql, stmtDiags});
      for (auto &d : stmtDiags) {
        if (result.diagnostics.size() < diagLimit)
          result.diagnostics.push_back(std::move(d));
      }
      const bool newTargetBatch = needsBatch || (sourceBatch && target == Dialect::SQLServer);
      const std::string separator = generated.empty() ? ""
          : (newTargetBatch && !sqlServerBatchClosed ? "\nGO\n\n" : "\n\n");
      if (separator == "\nGO\n\n") insertedSqlServerBatch = true;
      if (generated.size() > options.generation.maxBytes ||
          separator.size() > options.generation.maxBytes - generated.size() ||
          stmtSql.size() > options.generation.maxBytes - generated.size() - separator.size()) {
        issue(result.diagnostics, origin, "conversion output byte limit exceeded");
        return false;
      }
      generated += separator;
      generated += stmtSql;
      sqlServerBatchClosed = closesBatch;
      return true;
    };
    const auto emitManualFallback = [&](std::size_t stmtNo, std::size_t begin, std::size_t end,
                                        std::vector<Diagnostic> stmtDiags, bool sourceBatch) -> bool {
      if (end <= begin) {
        end = scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (end <= begin && cursor < stream.size())
          end = std::max(stream[cursor].range.end, begin + 1);
      }
      std::string raw = end > begin && end <= normalized.size()
          ? normalized.substr(begin, end - begin) : std::string{};
      while (cursor < stream.size() && stream[cursor].range.begin < end)
        ++cursor;
      return recordOutcome(stmtNo, {begin, end}, ConversionDisposition::ManualRequired,
                           makeFallbackComment(raw, stmtDiags), std::move(stmtDiags),
                           sourceBatch, false, false);
    };
    while (cursor < stream.size() && stream[cursor].kind != TokenKind::End) {
      if (statementSeparator(stream[cursor])) {
        ++cursor;
        continue;
      }
      if (++count > options.language.limits.statements) {
        issue(result.diagnostics, stream[cursor].range,
              "conversion statement limit exceeded");
        break;
      }
      auto begin = stream[cursor].range.begin;
      bool sourceBatch = false;
      if (source == Dialect::SQLServer)
        while (batch != separators.end() && *batch < begin) {
          context.sqlServerBatchBoundary();
          sourceBatch = true;
          ++batch;
        }
      std::size_t end = begin;
      std::string sql;
      bool needsSqlServerBatch=false,closesSqlServerBatch=false;
      std::vector<Diagnostic> stmtDiags;
      auto &activeDiags = bestEffort ? stmtDiags : result.diagnostics;
      const auto checkLexicalMode = [&](bool routine) {
        if (const auto range = lexicalHazards.firstSensitiveToken(stream, cursor, end, normalized, routine)) {
          issue(activeDiags, *range, source == Dialect::PostgreSQL ?
              "earlier settings may change how PostgreSQL reads this string literal" :
              "earlier SQL_MODE changes may change how MySQL reads this token; use the matching session mode for this statement");
          return false;
        }
        return true;
      };
      const bool routineStart = isRoutineStart(source, stream, cursor, options.language);
      bool controlBatch = false;
      const auto useEnd = source == Dialect::SQLServer && begin >= scannedBatch
          ? sqlServerUsePrefixEnd(stream, cursor, options.language) : 0;
      if (!useEnd && source == Dialect::SQLServer && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        controlBatch = !routineStart && sqlServerControlSyntax(stream, cursor, scannedBatch, options.language);
      }
      bool stmtDegraded = false;
      if (routineStart || controlBatch) {
        if (damengReadOnlyQuery) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion accepts a SELECT body only");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool sameProduct = source == target && options.language.extension == targetProfile.extension;
        if (!usesCoreSqlGrammar(targetProfile.extension) &&
            (!sameProduct || !hasFeatureGrammar(targetProfile, SqlFeature::NativeRoutineEmission))) {
          issue(activeDiags, stream[cursor].range,
                "the target compatibility profile has no verified routine emitter");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto sourceNames = context.namesAtStatement(options.names);
        auto routine = compileRoutinePrefix(source, normalized.substr(begin,
          source == Dialect::SQLServer ? scannedBatch - begin : std::string::npos),
                                            options.language, &context, sourceNames, controlBatch);
        if (!routine.ok()) {
          activeDiags = routine.diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        end = controlBatch ? scannedBatch
                           : (source == Dialect::SQLServer
                                  ? std::min(scannedBatch, begin + routine.ast.origin.end)
                                  : begin + routine.ast.scriptEnd());
        if (!checkLexicalMode(true)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (!controlBatch)
          if (auto error = context.observe(routine)) {
            activeDiags.push_back(*error);
            shift(activeDiags, begin);
            if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
            break;
          }
        auto emitted = emitRoutine(routine.model, target, options);
        if (!emitted.ok()) {
          activeDiags = emitted.diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        sql = emitted.sql;
        const bool sqlBody = routine.ast.postgresBody != PostgresRoutineBody::PlPgSql;
        const auto samePostgresTypes = sameProduct &&
            hasFeatureGrammar({source, options.language.extension}, SqlFeature::PostgresUserTypes);
        const bool sameSqlServerTableTypes = sameProduct && source == Dialect::SQLServer &&
            std::any_of(routine.ast.symbols.begin(), routine.ast.symbols.end(),
                        [](const auto &symbol) { return symbol.sqlServerTableVariable; });
        const auto *targetCatalog = (sqlBody || routine.ast.oraclePackageBody || samePostgresTypes ||
            sameSqlServerTableTypes || (sameProduct && routine.ast.sqlServerTrigger)) &&
            source == target && options.qualifiers.empty() ? &context : nullptr;
        auto targetNames = options.names;
        if (sameProduct && source == Dialect::PostgreSQL)
          targetNames.postgresRoutineNamePolicy = sourceNames.postgresRoutineNamePolicy;
        auto validated = controlBatch
            ? compileRoutinePrefix(target, sql, targetLanguage, targetCatalog, std::move(targetNames), true)
            : compileRoutine(target, sql, targetLanguage, targetCatalog, std::move(targetNames));
        if (!validated.ok()) {
          activeDiags = validated.diagnostics;
          for (auto &d : activeDiags) {
            d.range = {begin, end};
            d.message = "target routine validation failed: " + d.message;
          }
          if (bestEffort) {
            stmtDegraded = true;
            std::string note = "-- [Quesail Migration: Degraded] " +
                (stmtDiags.empty() ? std::string("target routine validation note") : stmtDiags.front().message) + "\n";
            sql = note + sql;
          } else {
            break;
          }
        }
        if(source!=target && validated.ok()) {
          const ConversionChanges change{&result,count,begin,end};
          const auto &from=routine.ast, &to=validated.ast;
          change(ConversionChangeKind::RoutineBody, from.origin,
                 dialectName(source),dialectName(target));
          change(ConversionChangeKind::Qualifier, from.origin,joinNames(from.name),joinNames(to.name));
          if(from.function && to.function)
            change(ConversionChangeKind::Type,from.result.origin,
                   typeSpelling(from.result),typeSpelling(to.result));
          for(std::size_t i=0;i<std::min(from.parameters.size(),to.parameters.size());++i) {
            const auto &input=from.symbols.at(from.parameters[i]);
            const auto &output=to.symbols.at(to.parameters[i]);
            change(ConversionChangeKind::Type,input.type.origin,
                   typeSpelling(input.type),typeSpelling(output.type));
          }
        }
        if (mysqlFamily(target)) {
          sql = mysqlClientDefinition(std::move(sql));
        } else if (target == Dialect::Firebird) {
          sql = firebirdClientDefinition(std::move(sql));
        } else if (target == Dialect::SQLServer && !controlBatch) {
          sql += "\nGO";
          needsSqlServerBatch=true;
          closesSqlServerBatch=true;
        } else if (target == Dialect::Oracle)
          sql += "\n/";
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) {
            return dumpRoutineModel(routine, remaining, options.language.shouldStop);
          });
      } else {
        end = useEnd ? useEnd : scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (!checkLexicalMode(false)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto sourceNames = context.namesAtStatement(options.names);
        sourceNames.sqlServerTablesComplete = false;
        auto targetNames = source == Dialect::SQLServer && source == target
            ? sourceNames : NameResolutionContext{};
        auto c = compile(source, normalized.substr(begin, end - begin),
                         options.language, &context, std::move(sourceNames));
        if (!c->ok()) {
          activeDiags = c->diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (damengReadOnlyQuery && (count != 1 || c->model.roots.size() != 1 ||
            std::any_of(c->model.queries.begin(), c->model.queries.end(), [](const auto &query) {
              return query.kind != StatementKind::Select || query.ddl || query.hierarchy ||
                     !query.rowLocks.empty() || query.sqlServerAssignsFromSelect() ||
                     query.selectInto || query.mysqlSelectInto || query.mysqlFileOutput ||
                     !query.oracleBulkSelectInto.empty();
            }))) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion needs one read-only SELECT");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto statementNumber = count;
        if (source == Dialect::SQLServer && c->statements.size() > 1) {
          count += c->statements.size() - 1;
          if (count > options.language.limits.statements) {
            issue(activeDiags, {begin, end}, "conversion statement limit exceeded");
            if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
            break;
          }
        }
        for (auto root : c->model.roots) {
          lexicalHazards.observe(c->model.queries.at(root - 1), options.language);
          if (auto error = context.observe(c->model, root))
            activeDiags.push_back(*error);
        }
        if (!activeDiags.empty()) {
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto program = c->model;
        const ConversionChanges change{&result,statementNumber,begin,end,&c->statements};
        const std::size_t prevFidelityCount = fidelityEntries.size();
        if (!lowerTarget(program, target, options, activeDiags, change, &fidelityEntries)) {
          fidelityEntries.resize(prevFidelityCount);
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        for (std::size_t fi = prevFidelityCount; fi < fidelityEntries.size(); ++fi) {
          fidelityEntries[fi].range.begin = std::min(begin + fidelityEntries[fi].range.begin, end);
          fidelityEntries[fi].range.end = std::min(begin + fidelityEntries[fi].range.end, end);
        }
        auto emitted = generateSql(program, targetProfile, options.generation);
        if (!emitted.ok()) {
          activeDiags = emitted.diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool verifyOracleMacros = source == Dialect::Oracle && source == target &&
            options.language.extension == SqlExtension::None && targetLanguage.extension == SqlExtension::None &&
            options.qualifiers.empty() && std::any_of(program.queries.begin(), program.queries.end(), [](const auto &query) {
              return std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
                return expression.oracleOrEmpty().macroExpansion.has_value();
              });
            });
        if (verifyOracleMacros) targetNames = context.namesAtStatement(options.names);
        auto verified = compile(target, emitted.sql, targetLanguage, verifyOracleMacros ? &context : nullptr,
                                std::move(targetNames));
        if (!verified->ok()) {
          activeDiags = verified->diagnostics;
          for (auto &d : activeDiags) {
            d.range = {begin, end};
            d.message = "target grammar validation failed: " + d.message;
          }
          if (bestEffort) {
            stmtDegraded = true;
            std::string note = "-- [Quesail Migration: Degraded] " +
                (stmtDiags.empty() ? std::string("target grammar validation note") : stmtDiags.front().message) + "\n";
            sql = note + emitted.sql;
          } else {
            break;
          }
        } else {
          sql = emitted.sql;
        }
        if (target==Dialect::SQLServer && program.roots.size()==1) {
          const auto &root=program.queries.at(program.roots.front()-1);
          needsSqlServerBatch=root.ddl && sqlServerDefinitionRequiresBatch(root.kind,root.ddl->object);
        }
        if(mysqlFamily(target) && program.roots.size()==1) {
          const auto &trigger=program.queries.at(program.roots.front()-1).trigger;
          if(trigger && trigger->compound)sql=mysqlClientDefinition(std::move(sql));
        }
        if(target==Dialect::Oracle && program.roots.size()==1) {
          const auto &package=program.queries.at(program.roots.front()-1).package;
          if(package && !package->drop)sql+="\n/";
        }
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) { return dumpModel(*c, remaining); });
      }
      if (end <= begin) {
        issue(result.diagnostics, {begin, begin},
              "conversion made no progress");
        break;
      }
      while (cursor < stream.size() && stream[cursor].range.begin < end)
        ++cursor;
      if (needsSqlServerBatch && !closesSqlServerBatch) {
        auto next=cursor;
        while (next<stream.size() && statementSeparator(stream[next])) ++next;
        if (next<stream.size() && stream[next].kind!=TokenKind::End) {
          sql+="\nGO";
          closesSqlServerBatch=true;
          insertedSqlServerBatch=true;
        }
      }
      if (!recordOutcome(count, {begin, end},
                         stmtDegraded ? ConversionDisposition::Degraded : ConversionDisposition::Equivalent,
                         std::move(sql), std::move(stmtDiags), sourceBatch, needsSqlServerBatch, closesSqlServerBatch))
        break;
    }
    reportModel([&] { report << "]}"; });
    if (!count && result.diagnostics.empty())
      issue(result.diagnostics, {}, "no SQL statements to convert");
    if (result.diagnostics.empty() || (bestEffort && !generated.empty())) {
      std::stable_sort(result.changes.begin(), result.changes.end(),
        [](const auto& left,const auto& right){return left.origin.begin<right.origin.begin;});
      result.changes.erase(std::unique(result.changes.begin(),result.changes.end(),
          [](const auto& left,const auto& right){
            return left.statement==right.statement && left.kind==right.kind &&
                   left.origin.begin==right.origin.begin && left.origin.end==right.origin.end &&
                   left.before==right.before && left.after==right.after;
          }),result.changes.end());
      result.sql = std::move(generated);
      result.modelJson = std::move(reportBuffer.value);
      result.targetValidated = result.diagnostics.empty() && result.manualStatements == 0 && result.degradedStatements == 0;
      if (insertedSqlServerBatch)
        result.notes.push_back("SQL Server definition batches use GO client separators; execute with a batch-aware client.");
      if (options.allowDdlTransactionChange)
        result.notes.push_back(
            "DDL transaction behavior differences were explicitly allowed; "
            "review implicit commits before execution.");
      result.notes.push_back(
          "Object existence is not required for conversion. Source metadata "
          "is optional enrichment; unresolved shapes/types can still prevent "
          "rewrites that require proof. No objects have been created.");
      result.notes.push_back(
          "Target grammar validated offline. Server versions, catalog "
          "identities, collation, privileges and runtime data still require "
          "target-side review. SQL has not been executed.");
    }
  } catch (const CompilationAborted &) {
    result.diagnostics.push_back(
        {DiagnosticCode::Stopped,
         {},
         "conversion stopped by cancellation or resource limits"});
  } catch (const std::exception &e) {
    result.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  if (!bestEffort && !result.diagnostics.empty()) {
    result.sql.clear();
    result.modelJson.clear();
    result.changes.clear();
    result.changesTruncated=false;
    result.modelReportTruncated = false;
    result.targetValidated = false;
  }
  return finishResult();
}
} // namespace quesail::sql::compiler
