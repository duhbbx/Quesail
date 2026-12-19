#include "conversion_dialect_rules.hpp"

namespace quesail::sql::compiler::conversion_detail {

bool defaultNullsFirst(Dialect dialect, bool descending) noexcept {
  if (dialect == Dialect::Trino) return false;
  const DialectSpec &spec = dialectSpecFor(dialect);
  // Firebird sorts NULLs first on ASC in conversion's historical null-order rule.
  const bool ascendingFirst = !spec.nullsSortHighByDefault || spec.isFamily(DialectFamily::Firebird);
  return ascendingFirst != descending;
}

bool targetSupportsExplicitNullOrdering(Dialect target) noexcept {
  const DialectSpec &spec = dialectSpecFor(target);
  return spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Oracle) ||
         spec.isFamily(DialectFamily::Sqlite) || spec.isFamily(DialectFamily::Db2) ||
         spec.isFamily(DialectFamily::Firebird) || target == Dialect::Trino;
}

bool targetSupportsGroupingSetsForConversion(Dialect target) noexcept {
  const DialectSpec &spec = dialectSpecFor(target);
  return spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::SqlServer) ||
         spec.isFamily(DialectFamily::Oracle);
}

bool targetSupportsWindowExclusion(Dialect target) noexcept {
  const DialectSpec &spec = dialectSpecFor(target);
  return spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Sqlite);
}

bool castHasNoProvedCrossProductMapping(Dialect source, Dialect target) noexcept {
  const DialectSpec &src = dialectSpecFor(source);
  const DialectSpec &dst = dialectSpecFor(target);
  const auto blocked = [](const DialectSpec &s) {
    return s.isFamily(DialectFamily::Sqlite) || s.profile.dialect == Dialect::MariaDB ||
           s.profile.dialect == Dialect::OceanBase || s.profile.dialect == Dialect::TiDB;
  };
  return blocked(src) || blocked(dst);
}

bool supportsSequenceConversion(Dialect dialect) noexcept {
  const DialectSpec &spec = dialectSpecFor(dialect);
  return spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Oracle) ||
         spec.isFamily(DialectFamily::SqlServer);
}

std::string_view sequenceNoCacheLabel(Dialect dialect) noexcept {
  return dialectSpecFor(dialect).sequenceNoCacheSpelling;
}

bool rewriteJoinedDeleteViaSpec(ModelStatement &query, Dialect source, Dialect target,
                                const LanguageOptions &targetLanguage,
                                const ConversionChanges &change) {
  const DialectSpec &srcSpec = dialectSpecFor(source);
  const DialectSpec &dstSpec = dialectSpecFor(target);
  if ((!srcSpec.supportsDeleteUsing && !srcSpec.supportsDeleteMultiFrom) ||
      (!dstSpec.supportsDeleteUsing && !dstSpec.supportsDeleteMultiFrom &&
       !dstSpec.isFamily(DialectFamily::MySql) && !dstSpec.isFamily(DialectFamily::SqlServer)) ||
      (dstSpec.isFamily(DialectFamily::Oracle) &&
       featureStatus(target, targetLanguage, SqlFeature::OracleDirectDelete) != FeatureStatus::Available) ||
      !query.targetTable || !query.targetReference || !query.from ||
      !query.ctes.empty() || query.currentOf || !query.returning.empty() || !query.returningInto.empty() ||
      std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
        return expression.query != 0;
      })) {
    return false;
  }
  std::set<std::string> exposedNames;
  for (const auto &table : query.tables) {
    if (table.rowVersion) continue;
    if (table.name.empty() || table.query || table.pseudo ||
        table.inheritance != TableInheritance::Default || table.oracleFlashback || table.sampling ||
        (table.definition && table.definition->kind != ObjectKind::Table)) {
      return false;
    }
    if (!exposedNames.insert(asciiUpper(table.alias.empty() ? table.name.back() : table.alias)).second) {
      return false;
    }
  }
  const auto before = srcSpec.supportsDeleteMultiFrom ? "DELETE … FROM source" : "DELETE … USING source";
  if (dstSpec.supportsDeleteMultiFrom || dstSpec.supportsDeleteUsing) {
    change(ConversionChangeKind::DeleteTarget, query.origin, before,
           dstSpec.supportsDeleteMultiFrom ? "DELETE … FROM source" : "DELETE … USING source");
    return true;
  }
  const auto &table = query.tables.at(*query.targetTable);
  const auto &targetName = table.alias.empty() ? table.name.back() : table.alias;
  if (dstSpec.isFamily(DialectFamily::MySql)) {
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

std::optional<std::string> convertSequenceViaSpec(ModelProgram &model, ModelStatement &query,
                                                  ModelDdl &ddl, Dialect source, Dialect target,
                                                  const LanguageOptions &targetLanguage,
                                                  const ConversionChanges &change,
                                                  bool portable) {
  const DialectSpec &srcSpec = dialectSpecFor(source);
  const DialectSpec &dstSpec = dialectSpecFor(target);
  const auto validExt = [portable](SqlExtension ext) {
    return ext == SqlExtension::None || (portable && ext == SqlExtension::Dameng);
  };
  if (!supportsSequenceConversion(source) || !supportsSequenceConversion(target) ||
      !validExt(model.sourceExtension) || !validExt(targetLanguage.extension) ||
      query.kind != StatementKind::Create || ddl.temporary || ddl.orReplace ||
      (ddl.ifNotExists && dstSpec.isFamily(DialectFamily::SqlServer))) {
    return "sequence conversion requires a standalone native CREATE SEQUENCE and a compatible guard";
  }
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
      if (!portable) return "native sequence bounds differ; specify explicit MINVALUE and MAXVALUE";
      break;
    case Kind::Restart:
      return "sequence RESTART depends on existing native sequence state";
    case Kind::Order:
    case Kind::NoOrder:
      if (!portable) return "sequence ordering requires an explicit target allocation policy";
      break;
    case Kind::Cache:
      if (!portable && (!srcSpec.isFamily(DialectFamily::Postgres) ||
                        exactSignedIntegerLiteral(query, expression) != 1)) {
        return "sequence preallocation differs between engines; use CACHE 1 on PostgreSQL or NO CACHE/NOCACHE";
      }
      cache = i;
      break;
    case Kind::NoCache:
      if (!portable && srcSpec.isFamily(DialectFamily::Postgres))
        return "PostgreSQL sequences use CACHE 1 for single-value allocation";
      cache = i;
      break;
    case Kind::Cycle:
    case Kind::NoCycle:
      break;
    }
  }
  if (!portable) {
    if (!first || !step || !minimum || !maximum)
      return "sequence conversion requires explicit signed 64-bit START WITH, INCREMENT BY, MINVALUE and MAXVALUE";
    if (!*step || *maximum <= *minimum || *first < *minimum || *first > *maximum)
      return "sequence increment, starting point and bounds do not describe a valid sequence";
    const auto span = static_cast<std::uint64_t>(*maximum) - static_cast<std::uint64_t>(*minimum);
    const auto increment = static_cast<std::uint64_t>(*step);
    const auto magnitude = *step < 0 ? std::uint64_t{0} - increment : increment;
    if (magnitude >= span)
      return "sequence increment must be smaller than the explicit range for portable allocation";
    if (!cache && !srcSpec.isFamily(DialectFamily::Postgres))
      return "the source default sequence cache is engine-specific; specify NO CACHE or NOCACHE";
  } else {
    if (step && !*step)
      return "sequence increment, starting point and bounds do not describe a valid sequence";
    return {};
  }
  const std::string oldCache = cache ? std::string(srcSpec.sequenceNoCacheSpelling) : "default CACHE 1";
  std::pair<Kind, ExprId> single{Kind::NoCache, 0};
  if (dstSpec.isFamily(DialectFamily::Postgres)) {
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
  change(ConversionChangeKind::SequenceCache, query.origin, oldCache,
         std::string(dstSpec.sequenceNoCacheSpelling));
  return {};
}

void mapTypeViaSpec(BasicTypeSpec<std::vector<std::string>> &type, Dialect source, Dialect target,
                    std::vector<Diagnostic> &errors) {
  if (sameFamily(source, target)) return;
  const DialectSpec &srcSpec = dialectSpecFor(source);
  const DialectSpec &dstSpec = dialectSpecFor(target);
  if (srcSpec.isFamily(DialectFamily::Postgres) && type.name.size() == 2) {
    const auto known = resolveDeclaredType(type, source).type;
    if (known.family == TypeFamily::Integer && known.bits && known.opaqueName.empty()) {
      type.name = {*known.bits == 16 ? "SMALLINT" : *known.bits == 32 ? "INTEGER" : "BIGINT"};
      type.nameQuoted = {false};
    }
  }
  if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted[0])) {
    issue(errors, type.origin, "user-defined/qualified types require an explicit type mapping");
    return;
  }
  const auto n = asciiUpper(type.name[0]);
  if (!type.modifiers.empty() || type.arrayDimensions || type.lengthSemantics) {
    issue(errors, type.origin, "type modifiers/arrays/length semantics need an explicit semantic mapping");
    return;
  }
  if (srcSpec.supportsOracleIntegerNumberMapping && (n == "INT" || n == "INTEGER" || n == "SMALLINT")) {
    issue(errors, type.origin,
          "Oracle integer synonyms have NUMBER(38,0) domain; mapping them to a native narrow integer requires explicit range constraints");
    return;
  }
  if (n == "INT" || n == "INTEGER") {
    type.name = {dstSpec.supportsOracleIntegerNumberMapping ? "NUMBER" : "INTEGER"};
    if (dstSpec.supportsOracleIntegerNumberMapping) {
      issue(errors, type.origin,
            "Oracle NUMBER has no exact built-in 32-bit INTEGER domain; add explicit range constraints");
      return;
    }
    type.arguments.clear();
  } else if (n == "SMALLINT" || n == "BIGINT") {
    if (dstSpec.supportsOracleIntegerNumberMapping) {
      issue(errors, type.origin, "integer range enforcement requires explicit Oracle constraints");
    }
    type.name = {n};
  } else if (n == "DECIMAL" || n == "NUMERIC" || n == "NUMBER") {
    if (srcSpec.isFamily(DialectFamily::Firebird) || dstSpec.isFamily(DialectFamily::Firebird)) {
      issue(errors, type.origin,
            "Firebird fixed-point types use physical integer ranges; an explicit target domain is required");
      return;
    }
    if (type.arguments.size() != 2) {
      issue(errors, type.origin, "decimal precision and scale must both be explicit for exact conversion");
      return;
    }
    if (dstSpec.isFamily(DialectFamily::Sqlite)) {
      issue(errors, type.origin, "SQLite numeric affinity cannot preserve fixed decimal precision");
      return;
    }
    type.name = {dstSpec.supportsOracleIntegerNumberMapping ? "NUMBER" : "DECIMAL"};
  } else if (n == "VARCHAR" || n == "VARCHAR2") {
    if (srcSpec.emptyStringIsNull || dstSpec.emptyStringIsNull) {
      issue(errors, type.origin,
            "Oracle empty strings/length semantics differ; an explicit string policy is required");
      return;
    }
    type.name = {"VARCHAR"};
  } else if (n == "TEXT" && srcSpec.isFamily(DialectFamily::Postgres) &&
             dstSpec.isFamily(DialectFamily::Sqlite)) {
    type.name = {"TEXT"};
  } else if (n == "BOOLEAN" &&
             (srcSpec.isFamily(DialectFamily::Postgres) || srcSpec.isFamily(DialectFamily::Sqlite)) &&
             (dstSpec.isFamily(DialectFamily::Postgres) || dstSpec.isFamily(DialectFamily::Sqlite))) {
    type.name = {"BOOLEAN"};
  } else if (n == "DATE") {
    issue(errors, type.origin,
          "native DATE domains / SQL modes differ, and SQLite DATE is numeric affinity; only proved portable date constants have an automatic mapping");
  } else {
    issue(errors, type.origin,
          "no proven equivalent mapping for type " + n +
              "; precision/time-zone/collation/domain semantics may differ");
  }
}

void convertCastViaSpec(ModelProgram &program, ModelStatement &q, ModelExpression &e,
                        Dialect source, Dialect target, std::vector<Diagnostic> &errors) {
  auto syntax = e.castType ? *e.castType : BasicTypeSpec<std::vector<std::string>>{};
  if (!e.castType) {
    syntax.name = e.name;
    syntax.nameQuoted = e.nameQuoted;
    syntax.origin = e.origin;
  }
  if (!e.value.empty() || !syntax.arguments.empty()) {
    issue(errors, e.origin, "parameterized casts require typed precision and rounding mapping");
    return;
  }
  if (castHasNoProvedCrossProductMapping(source, target)) {
    issue(errors, e.origin, "this engine's CAST affinity / result domain has no proved cross-product mapping");
    return;
  }
  const DialectSpec &srcSpec = dialectSpecFor(source);
  const DialectSpec &dstSpec = dialectSpecFor(target);
  const auto original = resolveDeclaredType(syntax, source, TypeUse::Cast);
  if (srcSpec.isFamily(DialectFamily::Postgres) && syntax.name.size() == 2 &&
      original.type.family == TypeFamily::Integer && original.type.bits && original.type.opaqueName.empty()) {
    syntax.name = {*original.type.bits == 16 ? "SMALLINT" : *original.type.bits == 32 ? "INTEGER" : "BIGINT"};
    syntax.nameQuoted = {false};
  }
  const auto name = syntax.name.empty() ? std::string{} : asciiUpper(syntax.name[0]);
  if (((source == Dialect::H2 && dstSpec.isFamily(DialectFamily::Postgres)) ||
       (srcSpec.isFamily(DialectFamily::Postgres) && target == Dialect::H2)) &&
      name == "BOOLEAN" && syntax.name.size() == 1 && syntax.modifiers.empty() &&
      !syntax.arrayDimensions && original.error.empty() && original.type.family == TypeFamily::Boolean &&
      original.type.opaqueName.empty() && e.operands.size() == 1) {
    const auto &input = q.expressions.at(e.operands.front());
    if (input.kind == ExprKind::Null ||
        (input.kind == ExprKind::Boolean && !input.extraOrEmpty().unresolvedBooleanName)) {
      syntax.name = {"BOOLEAN"};
      syntax.nameQuoted = {false};
      e.name = syntax.name;
      e.nameQuoted = syntax.nameQuoted;
      e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
      return;
    }
  }
  if (srcSpec.profile.dialect == Dialect::MySQL && name == "SIGNED" &&
      (dstSpec.isFamily(DialectFamily::Postgres) || dstSpec.isFamily(DialectFamily::SqlServer))) {
    syntax.name = {"BIGINT"};
    syntax.nameQuoted = {false};
  } else if (dstSpec.profile.dialect == Dialect::MySQL && original.type.family == TypeFamily::Integer &&
             original.type.bits == 64 && original.type.unsignedInteger == false) {
    syntax.name = {"SIGNED"};
    syntax.nameQuoted = {false};
  } else {
    if (srcSpec.isFamily(DialectFamily::Postgres) && name == "INT2") syntax.name = {"SMALLINT"};
    if (srcSpec.isFamily(DialectFamily::Postgres) && name == "INT4") syntax.name = {"INTEGER"};
    if (srcSpec.isFamily(DialectFamily::Postgres) && name == "INT8") syntax.name = {"BIGINT"};
    const auto before = errors.size();
    mapTypeViaSpec(syntax, source, target, errors);
    if (errors.size() != before) return;
  }
  const auto lowered = resolveDeclaredType(syntax, target, TypeUse::Cast);
  if (!original.error.empty() || !lowered.error.empty()) {
    issue(errors, e.origin,
          "target CAST form is unavailable or changes the native result domain: " + lowered.error);
    return;
  }
  if (!exactIntegerCast(program, q, e, original.type, lowered.type)) {
    issue(errors, e.origin,
          "CAST input/result types do not prove identical rounding, overflow and input-conversion behavior; provide exact types or an explicit mapping policy");
    return;
  }
  e.name = syntax.name;
  e.nameQuoted = syntax.nameQuoted;
  e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
}

} // namespace quesail::sql::compiler::conversion_detail
