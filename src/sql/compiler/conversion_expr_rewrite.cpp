// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "conversion_dialect_rules.hpp"
#include "procedural_portable_converter.hpp"

namespace quesail::sql::compiler {
namespace conversion_detail {

void rewriteQueryExpressions(LowerQueryExpressionsContext &ctx) {
  using Change = ConversionChangeKind;
  auto &model = ctx.model;
  auto &q = ctx.q;
  const auto source = ctx.source;
  const auto target = ctx.target;
  const auto &options = ctx.options;
  auto &errors = ctx.errors;
  const auto &change = ctx.change;
  const auto &targetLanguage = ctx.targetLanguage;
  const bool family = ctx.family;
  const bool nativeOracle = ctx.nativeOracle;
  const bool nativeTsql = ctx.nativeTsql;
  const bool nativeMySql = ctx.nativeMySql;
  const bool nativePgCalendar = ctx.nativePgCalendar;
  const bool dmSource = ctx.dmSource;
  const bool legacySqlServer = ctx.legacySqlServer;
  const bool firebirdPrecisionEpochChange = ctx.firebirdPrecisionEpochChange;
  const bool convertLiteralNulls = ctx.convertLiteralNulls;
  const bool wideOffsets = ctx.wideOffsets;
  const std::size_t targetNodeLimit = ctx.targetNodeLimit;
  const bool countFilterTarget = ctx.countFilterTarget;
  const bool postgresOracleWindow = ctx.postgresOracleWindow;
  const bool postgresComparisonMayBeShadowed = ctx.postgresComparisonMayBeShadowed;
  const bool needsStandardSqlServerNulls = ctx.needsStandardSqlServerNulls;
  auto &predicateContext = ctx.predicateContext;
  const auto &windowBases = ctx.windowBases;
  const auto &transferredWindowCalls = ctx.transferredWindowCalls;
  const auto &transferredWindows = ctx.transferredWindows;
  const auto &matrixRewrittenIds = ctx.matrixRewrittenIds;
  const auto &portableCalls = ctx.portableCalls;
  auto &appended = ctx.appended;
  const auto &consumedConstructors = ctx.consumedConstructors;
  auto &portableUnnest = ctx.portableUnnest;
  const auto &preserveNullOrdering = ctx.preserveNullOrderingFn;
  const auto &preserveExclusion = ctx.preserveExclusionFn;
  const auto &transferableTemporal = ctx.transferableTemporal;
  const auto &transferableNull = ctx.transferableNull;
  const auto &decodeToCase = ctx.decodeToCase;
  const auto &mappedName = ctx.mappedName;
  const auto &convertCast = ctx.convertCastFn;
  (void)family; (void)nativeOracle; (void)nativeTsql; (void)nativeMySql; (void)nativePgCalendar;
  (void)dmSource; (void)legacySqlServer; (void)firebirdPrecisionEpochChange; (void)convertLiteralNulls;
  (void)wideOffsets; (void)targetNodeLimit; (void)countFilterTarget; (void)postgresOracleWindow;
  (void)postgresComparisonMayBeShadowed; (void)needsStandardSqlServerNulls; (void)predicateContext;
  (void)windowBases; (void)transferredWindowCalls; (void)transferredWindows; (void)matrixRewrittenIds;
  (void)portableCalls; (void)appended; (void)transferableTemporal; (void)transferableNull;
  (void)decodeToCase; (void)mappedName; (void)convertCast; (void)options; (void)targetLanguage;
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
      if ((nativeMySql || dialectSemanticTraits(model.sourceProfile(q)).isNativeMariaDb) &&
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
        if (!dialectSpecFor(source).isFamily(DialectFamily::SqlServer) || source != target || model.sourceExtension != targetLanguage.extension ||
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
                           ((name == "DATETRUNC" || name == "DATEADD") && dialectSpecFor(target).isFamily(DialectFamily::Postgres)))) {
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
          (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || dialectSpecFor(target).isFamily(DialectFamily::Postgres)) &&
          targetLanguage.extension == SqlExtension::None) {
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && !targetLanguage.sqlServerAtLeast(16) &&
            !e.routineResolved && (e.nameQuoted.empty() || !e.nameQuoted.front()))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                            "GREATEST and LEAST require SQL Server 2022 or later"});
        else if (source != target)
          transferExtremum(model, q, e, {target, targetLanguage.extension}, postgresComparisonMayBeShadowed,
                           appended, targetNodeLimit, errors, change);
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && model.sourceExtension == SqlExtension::None &&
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
      if (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && source != target && e.kind == ExprKind::Call &&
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
           (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && sqlServerIntegerFallback(model, q, e)))) {
        lowerNullFunction(q, e, dialectSpecFor(source).isFamily(DialectFamily::Oracle) && !dmSource, appended, targetNodeLimit, errors, change);
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Call && !e.routineResolved &&
          e.name.size() == 1 && (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "ISNULL") {
        issue(errors, e.origin, "ISNULL preserves the first argument's type and may truncate the replacement; "
                                "an explicit target type and length policy is required");
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Case &&
          e.name.size() == 1 && asciiUpper(e.name.front()) == "IIF") {
        change(Change::ConditionalExpression, e.origin, "IIF", "CASE WHEN ... THEN ... ELSE ... END");
        e.name.clear();
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && source != target &&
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
          (dialectSpecFor(source).isFamily(DialectFamily::Firebird) || dialectSpecFor(target).isFamily(DialectFamily::Firebird)))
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
        const bool targetDirection = !dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || e.value == "BOTH" ||
            featureStatus(target, targetLanguage, SqlFeature::SqlServerTrimDirection) == FeatureStatus::Available;
        if (!targetTrim || !targetDirection ||
            trimCharacter.size() != 1 || !asciiString(e.operands.front()) ||
            ((dialectConversionTraits(source).supportsMariaDbEmptyTrimBehavior ||
              dialectConversionTraits(target).supportsMariaDbEmptyTrimBehavior) &&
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
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && !e.localSymbol &&
          (e.kind == ExprKind::Parameter || e.kind == ExprKind::Variable) &&
          !e.value.empty() && e.value.front() == '@')
        issue(errors, e.origin, "SQL Server batch variables and system registers require a target binding or session mapping");
      if (needsStandardSqlServerNulls && sqlServerNullSensitive(q, e, source)) {
        const auto original = e.value;
        if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && q.context.sqlServerAnsiNulls == false &&
            lowerSqlServerNullEquality(model, q, e, target)) {
          change(Change::NullSafeComparison, e.origin, original + " (ANSI_NULLS OFF)", e.value);
        } else {
          issue(errors, e.origin, "this expression requires verified SQL Server ANSI_NULLS semantics for conversion");
          continue;
        }
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Postgres) && source != target && e.kind == ExprKind::Call &&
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
            (dialectSemanticTraits(target).isMySqlFamily && !postgresNullIfToMySql(model, q, e)))) {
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
        if (local && dialectConversionTraits(source).supportsH2AtLocalVersionCheck && e.operands.size() == 1 &&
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
        if (local && dialectSpecFor(source).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(model.sourceExtension) &&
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
        if ((!dialectConversionTraits(target).supportsH2TruthTestTarget) ||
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
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && e.kind == ExprKind::Extract &&
          (e.value == "TIMEZONE_HOUR" || e.value == "TIMEZONE_MINUTE") &&
          featureStatus(target, targetLanguage, SqlFeature::AtTimeZone) != FeatureStatus::Available) {
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "Firebird EXTRACT of a time zone field requires Firebird 4 or later"});
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && target == source && e.kind == ExprKind::TypedLiteral) {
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
        if(!date || !dialectConversionTraits(target).supportsDateLiteralTarget) {
          issue(errors,e.origin,"typed literal requires an explicit target input/type/time-zone policy; only Gregorian DATE literals (1000..9999) have a proven mapping");
        } else if(dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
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
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Variable) {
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
      if (e.kind == ExprKind::SequenceValue) { if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && source == target) { mappedName(e.name, e.origin); continue; }
        if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer)) {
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
          (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::CockroachDb)) {
        issue(errors, e.origin, "目标方言无法保留 CockroachDB 类型标注的约束语义");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Convert) {
        issue(errors, e.origin, dialectConversionTraits(source).supportsMySqlCharacterConvertNote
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
            const auto after = dialectSpecFor(target).isFamily(DialectFamily::Sqlite) ? (different ? "IS NOT" : "IS") : e.value;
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
        if (dialectConversionTraits(source).supportsMySqlDecimalCaseScaleCheck && dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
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
          (dialectSpecFor(source).isFamily(DialectFamily::Oracle) || dialectSpecFor(target).isFamily(DialectFamily::Oracle)))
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
        if ((dialectSpecFor(source).isFamily(DialectFamily::Db2) || dialectSpecFor(target).isFamily(DialectFamily::Db2)) &&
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
            (dialectSpecFor(target).isFamily(DialectFamily::Oracle) || dialectSpecFor(target).isFamily(DialectFamily::SqlServer)))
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
          !dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::Sqlite)) {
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
        call.name={dialectSpecFor(target).isFamily(DialectFamily::SqlServer)?"COUNT_BIG":"COUNT"};
        call.nameQuoted={false};
        call.operands={put(std::move(conditional))};
        change(Change::AggregateFilter,e.origin,"COUNT(…) FILTER (WHERE …)",
               call.name.front()+"(CASE WHEN … THEN … ELSE NULL END)");
        e=std::move(call);
      }
      if (e.kind == ExprKind::Boolean && !dialectConversionTraits(target).supportsH2BooleanTarget)
        issue(errors, e.origin,
              "target SQL boolean representation needs context-aware mapping");
    }
}

} // namespace conversion_detail
} // namespace quesail::sql::compiler
