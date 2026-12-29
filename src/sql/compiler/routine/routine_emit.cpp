#include "routine_internal.hpp"
#include "postgres_routine_inputs.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler {
using namespace routine_detail;
RoutineDefinition oracleRecordSignature(const RoutineModel &ast, OracleRecordTypeId id) {
  const auto &definition = ast.oracleRecordTypes.at(id);
  RoutineDefinition signature;
  signature.name = definition.name;
  signature.kind = RoutineKind::Scalar;
  signature.proceduralScope = definition.scope;
  signature.proceduralLabel = ast.scopes.at(definition.scope).label;
  signature.oracleRecordType = id;
  auto fields = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (const auto &field : definition.fields)
    fields->push_back({field.name, true, false, true,
                      field.type.name.empty() ? std::string{} : field.type.name.back(),
                      false, field.notNull});
  signature.maxArguments = fields->size();
  signature.parameters = std::move(fields);
  return signature;
}

RoutineDefinition oracleCollectionSignature(const RoutineModel &ast, OracleCollectionTypeId id) {
  const auto &definition = ast.oracleCollectionTypes.at(id);
  RoutineDefinition signature;
  signature.name = definition.name;
  signature.kind = RoutineKind::Scalar;
  signature.proceduralScope = definition.scope;
  signature.proceduralLabel = ast.scopes.at(definition.scope).label;
  if (definition.index) signature.oracleAssociativeType = id;
  signature.variadic = true;
  // The VARRAY bound is enforced when the constructor runs.
  signature.maxArguments = std::numeric_limits<std::size_t>::max();
  SqlType result;
  result.opaqueName = {definition.name};
  signature.sqlType = std::make_shared<const SqlType>(std::move(result));
  return signature;
}
RoutineDefinition oracleLocalSignature(const RoutineModel &ast, const OracleLocalSubprogram &local) {
  const auto &member = local.declaration;
  RoutineDefinition signature;
  signature.name = member.name;
  signature.proceduralScope = local.enclosingScope;
  signature.proceduralLabel = ast.scopes.at(local.enclosingScope).label;
  signature.procedure = !member.function;
  signature.kind = signature.procedure ? RoutineKind::Procedure : RoutineKind::Scalar;
  if (member.function && member.result.anchor == TypeAnchor::None) {
    const auto profile = DialectProfile{referenceEngineDialect(CoreReferenceEngine::Oracle),
        ast.extension == SqlExtension::Dameng ? SqlExtension::Dameng : SqlExtension::None};
    const auto declared = resolveDeclaredType(member.result, profile, TypeUse::Signature);
    signature.resultType = valueCategory(declared.type);
    signature.sqlType = std::make_shared<const SqlType>(declared.type);
  }
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (const auto id : member.parameters) {
    const auto &parameter = ast.symbols.at(id);
    const bool optional = parameter.initializer.end > parameter.initializer.begin;
    if (!optional) ++signature.minArguments;
    parameters->push_back({parameter.name, optional, false, true,
        parameter.type.name.empty() ? std::string{} : parameter.type.name.back()});
    if (ast.extension == SqlExtension::Dameng) parameters->back().damengMode = parameter.mode;
  }
  signature.maxArguments = parameters->size();
  signature.parameters = std::move(parameters);
  return signature;
}

RoutineDefinition routineSignature(const RoutineModel &ast) {
  RoutineDefinition result;
  result.postgresStrict = ast.postgresStrict;
  if (ast.function && postgresRoutineIdentities(ast.dialect, ast.extension)) {
    if (ast.volatility == "IMMUTABLE") result.volatility = FunctionVolatility::Immutable;
    else if (ast.volatility == "STABLE") result.volatility = FunctionVolatility::Stable;
    else if (ast.volatility == "VOLATILE") result.volatility = FunctionVolatility::Volatile;
  }
  result.name = ast.name.empty() ? std::string{} : ast.name.back();
  result.procedure = !ast.function;
  result.kind = ast.function ? RoutineKind::Scalar : RoutineKind::Procedure;
  if (ast.extension == SqlExtension::Dameng && ast.function)
    result.damengCalculate = ast.damengCalculate.has_value();
  if (ast.postgresTrigger)
    result.kind = RoutineKind::TriggerFunction;
  else if (ast.postgresEventTrigger)
    result.kind = RoutineKind::EventTriggerFunction;
  if (ast.postgresSetReturning || ast.sqlServerInlineTable)
    result.kind = RoutineKind::TableFunction;
  if (ast.oracleSqlMacro)
    result.oracleSqlMacro = ast.oracleSqlMacro->kind;
  result.minArguments = result.maxArguments = 0;
  const bool nativeTypes = ast.extension == SqlExtension::MariaDbOracle || ast.extension == SqlExtension::EdbAdvancedServer ||
                           ast.extension == SqlExtension::Dameng;
  const DialectProfile signatureProfile{ast.dialect, nativeTypes ? ast.extension : SqlExtension::None};
  if (ast.function && !ast.sqlServerInlineTable && ast.result.anchor == TypeAnchor::None) {
    result.sqlType = std::make_shared<const SqlType>(
        resolveDeclaredType(ast.result, signatureProfile, TypeUse::Signature).type);
    if (nativeTypes) result.resultType = valueCategory(*result.sqlType);
    else result.resultType = ast.result.arrayDimensions ? ValueType::Unknown : typeCategory(ast.result.name, ast.dialect);
  }
  if (ast.firebirdModule && result.procedure && !ast.firebirdModule->trigger) {
    if (std::any_of(ast.nodes.begin(), ast.nodes.end(), [](const auto &node) {
          return node.syntax.kind == ProceduralKind::FirebirdSuspend;
        })) result.kind = RoutineKind::TableFunction;
    auto shape = std::make_shared<TableDefinition>();
    shape->name = result.name;
    for (const auto id : ast.firebirdModule->outputs) {
      const auto &column = ast.symbols.at(id);
      const auto type = resolveDeclaredType(column.type, ast.dialect, TypeUse::Signature).type;
      shape->columns.push_back({column.name, valueCategory(type), std::make_shared<const SqlType>(type)});
    }
    result.tableResult = std::move(shape);
  }
  if (ast.postgresSetReturning) {
    auto shape = std::make_shared<TableDefinition>();
    shape->name = result.name;
    for (const auto &column : ast.postgresOutputColumns) {
      ColumnDefinition definition;
      definition.name = column.name;
      if (column.type.anchor == TypeAnchor::None) {
        const auto type = resolveDeclaredType(column.type, signatureProfile, TypeUse::Signature).type;
        definition.type = valueCategory(type);
        definition.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
      shape->columns.push_back(std::move(definition));
    }
    if (shape->columns.empty() && result.sqlType && result.sqlType->family != TypeFamily::Unknown &&
        result.sqlType->opaqueName.empty())
      shape->columns.push_back({result.name, result.resultType, result.sqlType});
    if (!shape->columns.empty()) result.tableResult = std::move(shape);
  }
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  for (auto id : ast.parameters) {
    if (id >= ast.symbols.size()) return result;
    const auto &parameter = ast.symbols[id];
    if (dialectRoutineTraits(ast.dialect).isPostgresEngine && ast.function && parameter.mode == ParameterMode::Out)
      continue;
    const bool hasDefault = parameter.initializer.end > parameter.initializer.begin ||
        (parameter.sqlServerReadOnly && result.procedure);
    if (!hasDefault) ++result.minArguments;
    ++result.maxArguments;
    auto &formal = parameters->emplace_back(RoutineFormalParameter{parameter.name, hasDefault, parameter.postgresVariadic});
    if (postgresRoutineIdentities(ast.dialect, ast.extension)) {
      formal.outputOnly = parameter.mode == ParameterMode::Out;
      formal.typeName = postgresRoutineInputName(parameter.type);
    }
    if (ast.extension == SqlExtension::Dameng) {
      formal.damengMode = parameter.mode;
      if (!parameter.type.name.empty()) formal.typeName = parameter.type.name.back();
    }
    result.variadic |= parameter.postgresVariadic;
    if (parameter.sqlServerReadOnly) {
      formal.sqlServerReadOnly = true;
      formal.sqlServerTableType = parameter.sqlServerDeclaredTableType;
      for (const auto &part : parameter.type.name) {
        if (!formal.typeName.empty()) formal.typeName += '.';
        formal.typeName += part;
      }
    }
    if (ast.oracleSqlMacro && parameter.type.anchor == TypeAnchor::None)
      formal.oracleMacroOperand = oracleMacroOperandKind(parameter.type.name);
  }
  result.parameters = std::move(parameters);
  return result;
}
SqlServerControlBatch compileSqlServerControlBatch(const std::string &source, LanguageOptions opts,
                                                  const CatalogSnapshot *catalog, NameResolutionContext names) {
  SqlServerControlBatch result;
  result.procedure = RoutineParser(referenceEngineDialect(CoreReferenceEngine::SqlServer), source, opts).parse(true);
  if (result.procedure.ok() && result.procedure.model.nodes.size() <= 128) {
    result.leafResults.resize(result.procedure.model.nodes.size());
    lower(result.procedure, source, opts, catalog, std::move(names), {}, nullptr, nullptr, &result.leafResults);
  }
  return result;
}

RoutineCompilation compileRoutinePrefix(Dialect d, std::string source,
                                        LanguageOptions opts,
                                        const CatalogSnapshot *catalog,
                                        NameResolutionContext names, bool sqlServerBatch) {
  RoutineCompilation out;
  if (dialectRoutineTraits(d).isSqlServerEngine)
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
      script->applyLanguageOptions(opts);
  if (sqlServerBatch) names.sqlServerScalarsComplete = true;
  if (source.size() > opts.limits.sourceBytes) {
    out.diagnostics.push_back(
        {DiagnosticCode::ResourceLimit, {}, "routine source limit exceeded"});
    return out;
  }
  if (const auto diagnostic = unavailableRoutine(d, opts, source.size())) {
    out.diagnostics.push_back(*diagnostic);
    return out;
  }
  try {
    out = RoutineParser(d, source, opts, false, nullptr, catalog, &names).parse(sqlServerBatch);
    lower(out, source, opts, catalog, names);
    checkCursorRuntime(out, opts);
    checkPreparedRuntime(out,opts);
    std::stable_sort(out.runtimeDiagnostics.begin(),out.runtimeDiagnostics.end(),
        [](const auto &a,const auto &b) { return a.range.begin<b.range.begin; });
    std::stable_sort(out.diagnostics.begin(), out.diagnostics.end(),
        [](const auto &a, const auto &b) { return a.range.begin < b.range.begin; });
  } catch (const CompilationAborted &) {
    out.diagnostics.push_back(
        {DiagnosticCode::Stopped, {}, "routine compilation stopped"});
  } catch (const std::exception &e) {
    out.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  return out;
}
RoutineCompilation compileRoutine(Dialect d, std::string source,
                                  LanguageOptions opts,
                                  const CatalogSnapshot *catalog,
                                  NameResolutionContext names) {
  const auto rt = dialectRoutineTraits(d);
  if (rt.isMySqlFamilyEngine || rt.isOracleEngine || rt.isFirebirdEngine) {
    RoutineCompilation wrapped;
    auto normalized = normalizeConversionScript(d, source, opts, wrapped.diagnostics);
    if (!wrapped.diagnostics.empty())
      return wrapped;
    source = std::move(normalized);
  }
  auto out = compileRoutinePrefix(d, source, opts, catalog, names);
  if (out.ok()) {
    const auto end = out.model.decl.scriptEnd;
    Compilation tail(d, source.substr(end), opts, "<trailing>");
    lex(tail, true, true);
    for (auto &t : tail.tokens)
      if (t.kind != TokenKind::End && t.kind != TokenKind::Comment &&
          t.value != ";") {
        out.diagnostics.push_back({DiagnosticCode::ExpectedToken,
                                   {end + t.range.begin, end + t.range.end},
                                   "unexpected statement after routine"});
        break;
      }
  }
  return out;
}
RoutineCompilation compileSqlServerBatch(std::string source, LanguageOptions opts,
                                         const CatalogSnapshot *catalog, NameResolutionContext names) {
  return compileRoutinePrefix(referenceEngineDialect(CoreReferenceEngine::SqlServer), std::move(source), std::move(opts), catalog, std::move(names), true);
}
std::string dumpRoutineModel(const RoutineCompilation &c, std::size_t maxBytes,
                             std::function<bool()> shouldStop) {
  BoundedOutputBuffer buffer(maxBytes, shouldStop);
  std::ostream out(&buffer);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  auto quoted = [&](const std::string &text) {
    out << '"';
    for (unsigned char ch : text) {
      if (ch == '"' || ch == '\\')
        out << '\\' << char(ch);
      else if (ch < 32) {
        static const char hex[] = "0123456789abcdef";
        out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
      } else
        out << char(ch);
    }
    out << '"';
  };
  const char *action = "CREATE";
  const auto &m = c.model;
  const auto &d = m.decl;
  switch (d.action) {
  case RoutineDefinitionAction::Create: break;
  case RoutineDefinitionAction::CreateOrReplace: action = "CREATE OR REPLACE"; break;
  case RoutineDefinitionAction::CreateOrAlter: action = "CREATE OR ALTER"; break;
  case RoutineDefinitionAction::Alter: action = "ALTER"; break;
  case RoutineDefinitionAction::Recreate: action = "RECREATE"; break;
  }
  if (d.anonymousBlock) action = "EXECUTE";
  out << "{\"action\":\"" << action << "\",\"kind\":\""
      << (m.oraclePackageBody ? "packageBody" : d.anonymousBlock ? "anonymousBlock" :
          d.isMySqlEvent ? "event" : d.isTriggerOrEvent ? "trigger" :
          d.function ? "function" : "procedure")
      << "\",\"sourceDialect\":";
  quoted(std::string(dialectName(m.dialect)));
  if (const auto &macro = c.model.oracleSqlMacro)
    out << ",\"oracleSqlMacro\":{\"kind\":\""
        << (macro->kind == OracleSqlMacroKind::Table ? "table" : "scalar")
        << "\",\"explicitKind\":" << (macro->explicitKind ? "true" : "false")
        << ",\"range\":[" << macro->origin.begin << ',' << macro->origin.end << "]}";
  if (c.model.explicitLanguageSql) out << ",\"explicitLanguageSql\":true";
  if (c.model.postgresStrict) out << ",\"strict\":" << (*c.model.postgresStrict ? "true" : "false");
  if (const auto &module = c.model.firebirdModule) {
    out << ",\"firebirdModule\":{\"outputs\":[";
    bool comma = false;
    for (const auto output : module->outputs) {
      if (comma) out << ',';
      comma = true;
      out << output;
    }
    out << "],\"inputMarkers\":[";
    comma = false;
    for (const auto marker : module->inputMarkers) {
      if (comma) out << ',';
      comma = true;
      out << '[' << marker.begin << ',' << marker.end << ']';
    }
    out << ']';
    if (module->securityDefiner) out << ",\"securityDefiner\":" << (*module->securityDefiner ? "true" : "false");
    if (module->resultCollation) {
      out << ",\"resultCollation\":";
      quoted(*module->resultCollation);
    }
    if (const auto &trigger = module->trigger) {
      out << ",\"trigger\":{\"relation\":";
      quoted(trigger->relation);
      out << ",\"relationOrigin\":[" << trigger->relationOrigin.begin << ',' << trigger->relationOrigin.end << ']';
      if (trigger->active) out << ",\"active\":" << (*trigger->active ? "true" : "false");
      if (trigger->timing) { out << ",\"timing\":"; quoted(triggerTimingName(*trigger->timing)); }
      if (trigger->databaseEvent) { out << ",\"databaseEvent\":"; quoted(firebirdDatabaseEventName(*trigger->databaseEvent)); }
      if (trigger->position) out << ",\"position\":" << *trigger->position;
      out << ",\"events\":[";
      for (std::size_t i = 0; i < trigger->events.size(); ++i) {
        if (i) out << ',';
        quoted(triggerEventName(trigger->events[i]));
      }
      out << "],\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow;
      if (trigger->dropSecurity) out << ",\"dropSecurity\":true";
      out << '}';
    }
    out << '}';
  }
  if (d.edbSpl) out << ",\"edbSpl\":true";
  if (const auto &gauss = c.model.gaussProcedure) {
    out << ",\"gaussProcedure\":{\"clause\":\"" << (d.anonymousBlock
        ? (gauss->explicitDeclare ? "DECLARE" : "BEGIN") : (gauss->isClause ? "IS" : "AS"))
        << "\",\"introducer\":[" << gauss->introducer.begin << ',' << gauss->introducer.end
        << "],\"explicitDeclare\":" << (gauss->explicitDeclare ? "true" : "false");
    if (gauss->separator)
      out << ",\"clientSeparator\":[" << gauss->separator->begin << ',' << gauss->separator->end << ']';
    out << '}';
  }
  if (c.model.postgresBody != PostgresRoutineBody::PlPgSql) {
    out << ",\"postgresBody\":";
    quoted(c.model.postgresBody == PostgresRoutineBody::SqlAtomic ? "sqlAtomic"
        : c.model.postgresBody == PostgresRoutineBody::SqlReturn ? "sqlReturn"
        : c.model.postgresBody == PostgresRoutineBody::External ? "external" : "sqlString");
  }
  if (const auto &ext = c.model.postgresExternal) {
    out << ",\"postgresExternal\":{\"language\":";
    quoted(ext->language);
    out << ",\"definition\":";
    quoted(ext->definition);
    if (ext->linkSymbol) {
      out << ",\"linkSymbol\":";
      quoted(*ext->linkSymbol);
    }
    out << '}';
  }
  if (!c.model.postgresDirectives.empty()) {
    out << ",\"postgresDirectives\":[";
    for (std::size_t i = 0; i < c.model.postgresDirectives.size(); ++i) {
      if (i) out << ',';
      const auto &directive = c.model.postgresDirectives[i];
      const auto [key, value] = pgDirectiveSpelling(directive);
      out << "{\"name\":\"" << key << "\",\"value\":\"" << value
          << "\",\"range\":[" << directive.origin.begin << ',' << directive.origin.end << "]}";
    }
    out << ']';
  }
  if (d.sqlServerInlineTable) out << ",\"sqlServerInlineTable\":true";
  if (const auto &range = c.model.sqlServerSchemaBinding)
    out << ",\"sqlServerSchemaBinding\":[" << range->begin << ',' << range->end << ']';
  if (const auto &range = c.model.sqlServerEncryption)
    out << ",\"sqlServerEncryption\":[" << range->begin << ',' << range->end << ']';
  if (const auto &range = c.model.sqlServerRecompile)
    out << ",\"sqlServerRecompile\":[" << range->begin << ',' << range->end << ']';
  if (const auto &execution = c.model.sqlServerExecuteAs) {
    out << ",\"sqlServerExecuteAs\":{\"mode\":";
    quoted(execution->modeName());
    if (execution->mode == SqlServerModuleExecution::Mode::Principal) {
      out << ",\"principal\":";
      quoted(execution->principal);
      if (execution->unicode) out << ",\"unicode\":true";
    }
    out << ",\"range\":[" << execution->origin.begin << ',' << execution->origin.end << "]}";
  }
  if (const auto &strict = c.model.sqlServerReturnsNullOnNullInput)
    out << ",\"sqlServerReturnsNullOnNullInput\":" << (*strict ? "true" : "false");
  if (c.model.postgresSetReturning) out << ",\"setReturning\":true";
  if (c.model.postgresEventTrigger) out << ",\"eventTriggerFunction\":true";
  if (!c.model.postgresOutputColumns.empty()) {
    out << ",\"resultColumns\":[";
    for (std::size_t i = 0; i < c.model.postgresOutputColumns.size(); ++i) {
      if (i) out << ',';
      const auto &column = c.model.postgresOutputColumns[i];
      out << "{\"name\":";
      quoted(column.name);
      out << ",\"type\":[";
      for (std::size_t part = 0; part < column.type.name.size(); ++part) {
        if (part) out << ',';
        quoted(column.type.name[part]);
      }
      out << "]}";
    }
    out << ']';
  }
  if (const auto &package = m.oraclePackageBody) {
    out << ",\"package\":{\"scope\":" << package->scope << ",\"declarations\":[";
    bool comma = false;
    for (const auto &entry : package->declarations) {
      if (comma) out << ',';
      comma = true;
      if (const auto *node = std::get_if<std::uint32_t>(&entry))
        out << "{\"declaration\":" << *node << '}';
      else {
        const auto &member = std::get<OraclePackageMember>(entry);
        out << "{\"name\":";
        quoted(member.name);
        if (member.oracleSqlMacro) {
          out << ",\"oracleSqlMacro\":";
          quoted(member.oracleSqlMacro->kind == OracleSqlMacroKind::Table ? "table" : "scalar");
        }
        if (const auto &options = member.edbOptions) {
          out << ",\"edbOptions\":{\"strict\":" << (options->strict ? "true" : "false")
              << ",\"leakproof\":" << (options->leakproof ? "true" : "false")
              << ",\"deterministic\":" << (options->deterministic ? "true" : "false");
          if (options->parallel) {
            const auto value = *options->parallel;
            out << ",\"parallel\":";
            quoted(value == EdbPackageParallelism::Safe ? "SAFE" :
                   value == EdbPackageParallelism::Restricted ? "RESTRICTED" : "UNSAFE");
          }
          const auto writeOptionRange = [&](const char *label, const std::optional<SourceRange> &value) {
            if (value) out << ",\"" << label << "\":[" << value->begin << ',' << value->end << ']';
          };
          writeOptionRange("costRange", options->cost);
          writeOptionRange("rowsRange", options->rows);
          if (!options->settings.empty()) {
            out << ",\"settings\":[";
            bool next = false;
            for (const auto &setting : options->settings) {
              if (next) out << ',';
              next = true;
              out << "{\"name\":[";
              for (std::size_t part = 0; part < setting.name.size(); ++part) {
                if (part) out << ',';
                quoted(setting.name[part]);
              }
              out << "],\"fromCurrent\":" << (setting.value ? "false" : "true");
              writeOptionRange("valueRange", setting.value);
              out << '}';
            }
            out << ']';
          }
          out << '}';
        }
        out << ",\"function\":" << (member.function ? "true" : "false")
            << ",\"body\":" << member.body << ",\"range\":[" << member.origin.begin << ',' << member.origin.end
            << "],\"parameters\":[";
        for (std::size_t i = 0; i < member.parameters.size(); ++i) {
          if (i) out << ',';
          out << member.parameters[i];
        }
        out << "]}";
      }
    }
    out << ']';
    if (package->initialization) out << ",\"initialization\":" << *package->initialization;
    out << '}';
  }
  if (const auto &event = c.model.mysqlEvent) {
    out << ",\"event\":{\"compoundBody\":" << (event->compoundBody ? "true" : "false");
    if (event->schedule) {
      const auto &schedule = *event->schedule;
      out << ",\"schedule\":{\"at\":" << schedule.at << ",\"every\":" << schedule.every
          << ",\"starts\":" << schedule.starts << ",\"ends\":" << schedule.ends << ",\"unit\":";
      quoted(intervalUnitName(schedule.unit));
      out << '}';
    }
    if (event->preserve) out << ",\"preserve\":" << (*event->preserve ? "true" : "false");
    if (event->status) out << ",\"status\":" << static_cast<int>(*event->status);
    if (event->currentRole) out << ",\"currentRole\":true";
    if (!event->renameTo.empty()) {
      out << ",\"renameTo\":[";
      for (std::size_t i = 0; i < event->renameTo.size(); ++i) {
        if (i) out << ',';
        quoted(event->renameTo[i]);
      }
      out << ']';
    }
    out << '}';
  }
  if (const auto &trigger = c.model.mySqlTrigger) {
    const auto &header = trigger->header;
    out << ",\"mySqlTrigger\":{\"event\":";
    quoted(triggerEventName(header.event));
    if (!header.additionalEvents.empty()) {
      out << ",\"events\":[";
      quoted(triggerEventName(header.event));
      for (const auto event : header.additionalEvents) {
        out << ',';
        quoted(triggerEventName(event));
      }
      out << ']';
    }
    if (!header.updateColumns.empty()) {
      out << ",\"updateColumns\":[";
      for (std::size_t i = 0; i < header.updateColumns.size(); ++i) {
        if (i) out << ',';
        quoted(header.updateColumns[i]);
      }
      out << ']';
    }
    out << ",\"timing\":";
    quoted(triggerTimingName(header.timing));
    if (trigger->currentRole) out << ",\"currentRole\":true";
    out << ",\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow
        << ",\"target\":[";
    for (std::size_t i = 0; i < header.target.size(); ++i) {
      if (i) out << ',';
      quoted(header.target[i]);
    }
    out << ']';
    if (header.ifGuard) out << ",\"ifNotExists\":true";
    if (header.relativeTrigger) {
      out << ",\"order\":\"" << (header.order == TriggerOrder::Follows ? "FOLLOWS" : "PRECEDES")
          << "\",\"relativeTrigger\":";
      quoted(*header.relativeTrigger);
    }
    out << '}';
  }
  if (d.ifNotExists) out << ",\"ifNotExists\":true";
  if (c.model.ifNotExistsOrigin)
    out << ",\"ifNotExistsRange\":[" << c.model.ifNotExistsOrigin->begin << ',' << c.model.ifNotExistsOrigin->end << ']';
  if (c.model.damengEncryption)
    out << ",\"damengEncryption\":[" << c.model.damengEncryption->begin << ',' << c.model.damengEncryption->end << ']';
  if (c.model.damengCalculate)
    out << ",\"damengCalculate\":[" << c.model.damengCalculate->begin << ',' << c.model.damengCalculate->end << ']';
  if (const auto &trigger = c.model.sqlServerTrigger) {
    out << ",\"sqlServerTrigger\":{\"scope\":";
    quoted(trigger->scope == SqlServerTriggerScope::Database ? "DATABASE" :
           trigger->scope == SqlServerTriggerScope::Server ? "ALL SERVER" : "RELATION");
    out << ",\"timing\":";
    quoted(trigger->forKeyword ? "FOR" : triggerTimingName(trigger->timing));
    out << ",\"relationOrigin\":[" << trigger->relationOrigin.begin << ',' << trigger->relationOrigin.end << ']';
    out << ",\"relation\":[";
    for (std::size_t i = 0; i < trigger->relation.size(); ++i) {
      if (i) out << ',';
      quoted(trigger->relation[i]);
    }
    out << "],\"events\":[";
    for (std::size_t i = 0; i < trigger->events.size(); ++i) {
      if (i) out << ',';
      quoted(triggerEventName(trigger->events[i]));
    }
    for (std::size_t i = 0; i < trigger->namedEvents.size(); ++i) {
      if (i || !trigger->events.empty()) out << ',';
      quoted(trigger->namedEvents[i].name);
    }
    out << "],\"notForReplication\":" << (trigger->notForReplication ? "true" : "false");
    if (c.model.sqlServerEncryption) out << ",\"encryption\":true";
    if (c.model.sqlServerSchemaBinding) out << ",\"schemaBinding\":true";
    if (trigger->nativeCompilation) out << ",\"nativeCompilation\":true";
    if (const auto &execution = c.model.sqlServerExecuteAs)
      out << ",\"executeAsRange\":[" << execution->origin.begin << ',' << execution->origin.end << ']';
    out << '}';
  }
  if (const auto &trigger = c.model.damengTrigger) {
    out << ",\"damengTrigger\":{\"timing\":";
    quoted(triggerTimingName(trigger->timing));
    out << ",\"rowLevel\":" << (trigger->rowLevel() ? "true" : "false") << ",\"relation\":[";
    for (std::size_t i = 0; i < trigger->relation.size(); ++i) {
      if (i) out << ',';
      quoted(trigger->relation[i]);
    }
    out << "],\"events\":[";
    for (std::size_t i = 0; i < trigger->events.size(); ++i) {
      if (i) out << ',';
      quoted(triggerEventName(trigger->events[i]));
    }
    out << "],\"updateColumns\":[";
    for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i) {
      if (i) out << ',';
      quoted(trigger->updateColumns[i].name);
    }
    out << "],\"oldRow\":" << trigger->oldRow << ",\"newRow\":" << trigger->newRow
        << ",\"condition\":" << trigger->condition << '}';
  }
  if (c.model.comment) {
    out << ",\"comment\":";
    quoted(*c.model.comment);
  }
  if (c.model.definer) {
    out << ",\"definer\":{\"currentUser\":" << (c.model.definer->currentUser?"true":"false")
        << ",\"user\":";
    quoted(c.model.definer->user);
    out << ",\"host\":";
    quoted(c.model.definer->host);
    out << '}';
  }
  out << ",\"name\":[";
  for (std::size_t i = 0; i < d.name.size(); ++i) {
    if (i)
      out << ',';
    quoted(d.name[i]);
  }
  out << "],\"body\":" << m.rootBody << ",\"origin\":[" << m.origin.begin
      << ',' << m.origin.end << "],\"parameters\":[";
  for (std::size_t i = 0; i < d.parameters.size(); ++i) {
    if (i)
      out << ',';
    out << d.parameters[i];
  }
  out << "],\"scopes\":[";
  for (std::size_t i = 1; i < c.model.scopes.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &s = c.model.scopes[i];
    out << "{\"id\":" << s.id << ",\"parent\":" << s.parent << ",\"origin\":["
        << s.origin.begin << ',' << s.origin.end << "],\"label\":";
    quoted(s.label);
    out << ",\"symbols\":[";
    for (std::size_t j = 0; j < s.symbols.size(); ++j) {
      if (j)
        out << ',';
      out << s.symbols[j];
    }
    out << "]}";
  }
  out << "],\"symbols\":[";
  for (std::size_t i = 1; i < m.symbols.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &s = m.symbols[i];
    out << "{\"id\":" << s.id << ",\"scope\":" << s.scope << ",\"name\":\"";
    for (char ch : s.name) {
      if (ch == '"' || ch == '\\')
        out << '\\';
      if (static_cast<unsigned char>(ch) < 32) {
        static const char hex[] = "0123456789abcdef";
        out << "\\u00" << hex[(static_cast<unsigned char>(ch) >> 4) & 15]
            << hex[ch & 15];
      } else
        out << ch;
    }
    out << "\",\"kind\":\""
        << (s.kind == SymbolKind::Parameter ? "parameter" :
            s.kind == SymbolKind::Implicit ? "implicit" :
            s.kind == SymbolKind::OutputParameter ? "outputParameter" :
            s.kind == SymbolKind::LoopIndex ? "loopIndex" :
            s.kind == SymbolKind::LoopRecord ? "loopRecord" :
            s.kind == SymbolKind::ExceptionStatus ? "exceptionStatus" : "variable")
        << "\",\"origin\":[" << s.origin.begin << ',' << s.origin.end
        << "],\"type\":[";
    for (std::size_t part = 0; part < s.type.name.size(); ++part) {
      if (part)
        out << ',';
      quoted(s.type.name[part]);
    }
    out << "],\"mode\":" << int(s.mode);
    if (s.postgresVariadic) out << ",\"variadic\":true";
    if (s.record) out << ",\"record\":true";
    if (s.edbPackagePublic) out << ",\"edbPackagePublic\":true";
    if (s.sqlServerTableVariable) out << ",\"sqlServerTableVariable\":true";
    if (s.sqlServerReadOnly) out << ",\"sqlServerReadOnly\":true";
    if (s.oracleIterandMutable)
      out << ",\"mutableIterand\":" << (*s.oracleIterandMutable ? "true" : "false");
    if (s.type.anchor != TypeAnchor::None) {
      const bool scalar = s.type.anchor == TypeAnchor::Type;
      out << ",\"typeAnchor\":\"" << (dialectRoutineTraits(m.dialect).isMariaDbEngine ? (scalar ? "TYPE OF" : "ROW TYPE OF") :
                                                                           (scalar ? "%TYPE" : "%ROWTYPE")) << '\"';
    }
    if (s.typeSource) out << ",\"anchorSymbol\":" << s.typeSource;
    if (s.typeCursor) out << ",\"anchorCursor\":" << s.typeCursor;
    if (s.oracleRefCursorType) out << ",\"refCursorType\":" << s.oracleRefCursorType;
    if (s.oracleCursorRowType) out << ",\"refCursorRowType\":" << s.oracleCursorRowType;
    if (s.oracleRecordType) out << ",\"oracleRecordType\":" << s.oracleRecordType;
    if (s.oracleCollectionType) out << ",\"oracleCollectionType\":" << s.oracleCollectionType;
    if (s.firebirdNotNull || s.oracleNotNull) out << ",\"notNull\":true";
    if (s.firebirdCollation) {
      out << ",\"collation\":";
      quoted(*s.firebirdCollation);
    }
    if (!s.typeSourceFields.empty()) {
      out << ",\"anchorFieldPath\":[";
      for (std::size_t part = 0; part < s.typeSourceFields.size(); ++part) {
        if (part) out << ',';
        quoted(s.typeSourceFields[part]);
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"cursors\":[";
  for (std::size_t i = 1; i < m.cursors.size(); ++i) {
    if (i > 1) out << ',';
    const auto &cursor = m.cursors[i];
    out << "{\"id\":" << cursor.id << ",\"scope\":" << cursor.scope
        << ",\"origin\":[" << cursor.origin.begin << ',' << cursor.origin.end << "],\"name\":";
    quoted(cursor.name);
    if (cursor.postgresVariable) out << ",\"variable\":" << cursor.postgresVariable;
    if (cursor.firebirdRecord) out << ",\"cursorRecord\":" << cursor.firebirdRecord;
    if (cursor.firebirdImplicit) out << ",\"implicit\":true";
    if (cursor.scroll != PgCursorScroll::Default)
      out << ",\"scroll\":" << static_cast<int>(cursor.scroll);
    if (!cursor.parameters.empty()) {
      out << ",\"parameters\":[";
      for (std::size_t j = 0; j < cursor.parameters.size(); ++j) {
        if (j) out << ',';
        const auto &parameter = cursor.parameters[j];
        out << "{\"symbol\":" << parameter.symbol << ",\"initializer\":" << parameter.initializer << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
  if (c.model.oracleRefCursorTypes.size() > 1) {
    out << ",\"refCursorTypes\":[";
    for (std::size_t id = 1; id < c.model.oracleRefCursorTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.model.oracleRefCursorTypes[id];
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      out << ",\"origin\":[" << definition.origin.begin << ',' << definition.origin.end << ']';
      if (definition.result) {
        out << ",\"returnType\":[";
        for (std::size_t i = 0; i < definition.result->name.size(); ++i) {
          if (i) out << ',';
          quoted(definition.result->name[i]);
        }
        out << ']';
        if (definition.result->anchor != TypeAnchor::None)
          out << ",\"returnAnchor\":\"" << (definition.result->anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE") << '"';
        if (definition.resultSymbol) out << ",\"returnSymbol\":" << definition.resultSymbol;
        if (definition.resultCursor) out << ",\"returnCursor\":" << definition.resultCursor;
        if (definition.resultRecord) out << ",\"returnRecord\":" << definition.resultRecord;
      }
      out << '}';
    }
    out << ']';
  }
  if (c.model.oracleRecordTypes.size() > 1) {
    out << ",\"oracleRecordTypes\":[";
    for (std::size_t id = 1; id < c.model.oracleRecordTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.model.oracleRecordTypes[id];
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      out << ",\"fields\":[";
      for (std::size_t i = 0; i < definition.fields.size(); ++i) {
        if (i) out << ',';
        const auto &field = definition.fields[i];
        out << "{\"name\":";
        quoted(field.name);
        out << ",\"type\":[";
        for (std::size_t j = 0; j < field.type.name.size(); ++j) {
          if (j) out << ',';
          quoted(field.type.name[j]);
        }
        out << "],\"notNull\":" << (field.notNull ? "true" : "false");
        if (field.initializer) out << ",\"initializer\":" << field.initializer;
        if (field.catalogDefault) out << ",\"catalogDefault\":true";
        if (field.recordType) out << ",\"recordType\":" << field.recordType;
        if (field.typeCursor) out << ",\"anchorCursor\":" << field.typeCursor;
        if (field.type.anchor != TypeAnchor::None)
          out << ",\"typeAnchor\":\"" << (field.type.anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE") << '"';
        out << '}';
      }
      out << "]}";
    }
    out << ']';
  }
  if (c.model.oracleCollectionTypes.size() > 1) {
    out << ",\"oracleCollectionTypes\":[";
    for (std::size_t id = 1; id < c.model.oracleCollectionTypes.size(); ++id) {
      if (id > 1) out << ',';
      const auto &definition = c.model.oracleCollectionTypes.at(id);
      out << "{\"id\":" << id << ",\"scope\":" << definition.scope << ",\"name\":";
      quoted(definition.name);
      const auto writeType = [&](std::string_view key, const auto &type) {
        out << ",\"" << key << "\":[";
        for (std::size_t i = 0; i < type.name.size(); ++i) {
          if (i) out << ',';
          quoted(type.name[i]);
        }
        out << ']';
      };
      writeType("elementType", definition.element);
      if (definition.index) writeType("indexType", *definition.index);
      if (definition.varrayLimit) out << ",\"varrayLimit\":" << *definition.varrayLimit;
      if (definition.elementNotNull) out << ",\"elementNotNull\":true";
      if (definition.elementRecord) out << ",\"elementRecord\":" << definition.elementRecord;
      if (definition.elementCollection) out << ",\"elementCollection\":" << definition.elementCollection;
      if (definition.elementCursor) out << ",\"elementCursor\":" << definition.elementCursor;
      if (definition.indexSource) out << ",\"indexTypeSource\":" << definition.indexSource;
      if (definition.elementSource) out << ",\"elementTypeSource\":" << definition.elementSource;
      out << '}';
    }
    out << ']';
  }
  const auto runtimeChecks=[&](const char *field,DiagnosticCode code) {
    out << ",\"" << field << "\":[";
    bool comma=false;
    for (const auto &check:c.runtimeDiagnostics) {
      if (check.code!=code) continue;
      if (comma) out << ',';
      comma=true;
      out << "{\"origin\":[" << check.range.begin << ',' << check.range.end << "],\"message\":";
      quoted(check.message);
      out << '}';
    }
    out << ']';
  };
  runtimeChecks("cursorRuntimeChecks",DiagnosticCode::CursorRuntime);
  runtimeChecks("preparedRuntimeChecks",DiagnosticCode::PreparedRuntime);
  runtimeChecks("embeddedSqlChecks", DiagnosticCode::DynamicSqlRuntime);
  out << ",\"nodes\":[";
  for (std::size_t i = 1; i < c.model.nodes.size(); ++i) {
    if (i > 1)
      out << ',';
    const auto &n = c.model.nodes[i];
    out << "{\"id\":" << i << ",\"kind\":" << int(n.syntax.kind)
        << ",\"scope\":" << n.syntax.scope << ",\"origin\":["
        << n.syntax.origin.begin << ',' << n.syntax.origin.end << "]"
        << ",\"targetSymbol\":" << n.syntax.target << ",\"loop\":" << n.syntax.loop << ",\"loopLabel\":";
    quoted(n.syntax.loopLabel);
    if (const auto pragma = n.syntax.edbAutonomousPragma)
      out << ",\"edbAutonomousPragma\":[" << pragma->begin << ',' << pragma->end << ']';
    if (n.syntax.oracleProcedureInvocation)
      out << ",\"oracleProcedureInvocation\":\""
          << (*n.syntax.oracleProcedureInvocation == OracleProcedureInvocation::ExplicitCall ? "explicitCall" :
              *n.syntax.oracleProcedureInvocation == OracleProcedureInvocation::Bare ? "bare" : "parenthesized") << '\"';
    if (n.syntax.blockTarget) out << ",\"blockTarget\":" << n.syntax.blockTarget;
    if (n.syntax.discardRows) out << ",\"discardRows\":true";
    if (const auto &bulk = n.syntax.oracleForall) {
      out << ",\"oracleForall\":{\"iteration\":";
      quoted(bulk->kind == OracleForallKind::Indices ? "INDICES OF" :
             bulk->kind == OracleForallKind::Values ? "VALUES OF" : "RANGE");
      out << ",\"collection\":" << bulk->collection << ",\"lower\":" << bulk->lower
          << ",\"upper\":" << bulk->upper << ",\"saveExceptions\":"
          << (bulk->saveExceptions ? "true" : "false") << '}';
    }
    if (n.syntax.queryFor) {
      const auto &loop = *n.syntax.queryFor;
      out << ",\"queryFor\":{\"source\":" << loop.source << ",\"targets\":[";
      bool comma = false;
      for (const auto &target : loop.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"symbol\":" << target.symbol;
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.pgRaise) {
      const auto &raise = *n.syntax.pgRaise;
      out << ",\"postgresRaise\":{\"level\":";
      if (raise.level) quoted(std::string(postgresRaiseLevels[static_cast<std::size_t>(*raise.level)]));
      else out << "null";
      if (raise.format) {
        out << ",\"format\":";
        quoted(*raise.format);
      }
      if (raise.condition) {
        if (raise.condition->kind == ExceptionConditionKind::SqlState) {
          out << ",\"sqlState\":";
          quoted(raise.condition->sqlState);
        } else {
          out << ",\"condition\":";
          quoted(raise.condition->name.front());
        }
      }
      out << ",\"arguments\":[";
      for (std::size_t i = 0; i < raise.arguments.size(); ++i) {
        if (i) out << ',';
        out << raise.arguments[i];
      }
      out << "],\"options\":[";
      for (std::size_t i = 0; i < raise.options.size(); ++i) {
        if (i) out << ',';
        const auto &[option, expression] = raise.options[i];
        out << "{\"option\":";
        quoted(std::string(postgresRaiseOptions[static_cast<std::size_t>(option)]));
        out << ",\"expression\":" << expression << '}';
      }
      out << "]}";
    }
    if (n.syntax.arrayForSource) out << ",\"arrayForSource\":" << n.syntax.arrayForSource;
    if (n.syntax.arrayFor) {
      const auto &loop = *n.syntax.arrayFor;
      out << ",\"arrayFor\":{\"slice\":";
      if (loop.slice) out << *loop.slice;
      else out << "null";
      out << ",\"targets\":[";
      for (std::size_t index = 0; index < loop.targets.size(); ++index) {
        if (index) out << ',';
        const auto &target = loop.targets[index];
        out << "{\"symbol\":" << target.symbol;
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.oracleDynamicSql) {
      const auto &command = *n.syntax.oracleDynamicSql;
      out << ",\"oracleDynamicSql\":{\"destination\":" << int(command.destination)
          << ",\"targets\":[";
      const auto writeTarget = [&](const ProceduralWriteTarget &target) {
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ','
            << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      };
      bool comma = false;
      for (const auto &target : command.targets) {
        if (comma) out << ',';
        comma = true;
        writeTarget(target);
      }
      out << "],\"using\":[";
      comma = false;
      for (const auto &binding : command.binds) {
        if (comma) out << ',';
        comma = true;
        out << "{\"mode\":" << int(binding.mode);
        if (binding.bulkIndex) out << ",\"bulkIndex\":" << binding.bulkIndex;
        if (const auto *target = std::get_if<ProceduralWriteTarget>(&binding.value)) {
          out << ",\"target\":";
          writeTarget(*target);
        } else {
          out << ",\"value\":" << std::get<std::uint32_t>(binding.value);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.postgresDynamicInto) {
      const auto &into = *n.syntax.postgresDynamicInto;
      out << ",\"postgresDynamicInto\":{\"strict\":" << (into.strict ? "true" : "false")
          << ",\"targets\":[";
      bool comma = false;
      for (const auto &target : into.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ','
            << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.dynamicSqlArguments) {
      out << ",\"dynamicSqlArguments\":[";
      bool comma = false;
      for (const auto id : *n.syntax.dynamicSqlArguments) {
        if (comma) out << ',';
        comma = true;
        out << id;
      }
      out << ']';
    }
    if (n.syntax.targetField) {
      out << ",\"targetField\":";
      quoted(*n.syntax.targetField);
      if (!n.syntax.targetFieldPath.empty()) {
        out << ",\"targetFieldPath\":[";
        for (std::size_t part = 0; part < n.syntax.targetFieldPath.size(); ++part) {
          if (part) out << ',';
          quoted(n.syntax.targetFieldPath[part]);
        }
        out << ']';
      }
      out << ",\"targetFieldOrigin\":[" << n.syntax.targetFieldOrigin.begin << ','
          << n.syntax.targetFieldOrigin.end << ']';
    }
    if (n.syntax.sqlServerOperation != SqlServerScalarOperator::Assign) {
      out << ",\"sqlServerOperation\":";
      quoted(std::string(sqlServerScalarOperatorName(n.syntax.sqlServerOperation)));
    }
    if (n.syntax.mariaDbAssignmentDefault) {
      const auto range = *n.syntax.mariaDbAssignmentDefault;
      out << ",\"mariaDbAssignmentDefault\":[" << range.begin << ',' << range.end << ']';
    }
    if (!n.syntax.handlers.empty()) {
      out << ",\"handlers\":[";
      for (std::size_t j = 0; j < n.syntax.handlers.size(); ++j) {
        if (j) out << ',';
        out << n.syntax.handlers[j];
      }
      out << ']';
    }
    if (n.syntax.mysqlHandlerMode)
      out << ",\"mysqlHandlerMode\":\""
          << (*n.syntax.mysqlHandlerMode == MySqlHandlerMode::Continue ? "CONTINUE" : "EXIT") << '\"';
    if (n.syntax.mysqlSignalField) {
      out << ",\"mysqlSignalField\":";
      const auto *field=mysqlDiagnosticInfo(*n.syntax.mysqlSignalField);
      quoted(field?field->spelling:"");
    }
    if (n.syntax.mysqlDiagnostics) {
      const auto &read=*n.syntax.mysqlDiagnostics;
      out << ",\"mysqlDiagnostics\":{\"stacked\":" << (read.stacked?"true":"false") << ",\"targets\":[";
      for (std::size_t i=0;i<read.targets.size();++i) {
        if (i) out << ',';
        const auto &target=read.targets[i];
        const auto *field=mysqlDiagnosticInfo(target.field);
        out << "{\"field\":";
        quoted(field?field->spelling:"");
        if (const auto symbol=std::get_if<ProceduralSymbolId>(&target.destination))
          out << ",\"symbol\":" << *symbol;
        else {
          out << ",\"userVariable\":";
          quoted(std::get<std::string>(target.destination));
        }
        out << '}';
      }
      out << "]}";
    }
    if (!n.syntax.conditionName.empty()) {
      out << ",\"conditionName\":";
      quoted(n.syntax.conditionName);
    }
    if (!n.syntax.sessionVariable.empty()) {
      out << ",\"sessionVariable\":";
      quoted(n.syntax.sessionVariable);
    }
    if (!n.syntax.conditions.empty()) {
      out << ",\"exceptionConditions\":[";
      for (std::size_t j = 0; j < n.syntax.conditions.size(); ++j) {
        if (j) out << ',';
        const auto &condition = n.syntax.conditions[j];
        out << "{\"kind\":" << int(condition.kind) << ",\"errorCode\":" << condition.errorCode
            << ",\"sqlState\":";
        quoted(condition.sqlState);
        if (condition.kind == ExceptionConditionKind::FirebirdSqlCode)
          out << ",\"firebirdSqlCode\":" << condition.firebirdSqlCode;
        out << ",\"name\":[";
        for (std::size_t k = 0; k < condition.name.size(); ++k) {
          if (k) out << ',';
          quoted(condition.name[k]);
        }
        out << "]}";
      }
      out << ']';
    }
    if (!n.syntax.iterationControls.empty()) {
      const auto &first = n.syntax.iterationControls.front();
      const bool onlyRanges = std::all_of(n.syntax.iterationControls.begin(), n.syntax.iterationControls.end(),
          [](const auto &control) { return control.kind == ForIterationKind::Range; });
      if (onlyRanges) {
        out << ",\"reverseFor\":" << (first.reverse ? "true" : "false")
            << ",\"rangeBounds\":[" << first.first << ',' << first.upper;
        if (first.step) out << ',' << first.step;
        out << "],\"numericRanges\":[";
      } else out << ",\"iterationControls\":[";
      bool comma = false;
      for (const auto &control : n.syntax.iterationControls) {
        if (comma) out << ',';
        comma = true;
        if (control.kind == ForIterationKind::Range) {
          out << "{\"lower\":" << control.first << ",\"upper\":" << control.upper
              << ",\"reverse\":" << (control.reverse ? "true" : "false");
          if (control.step) out << ",\"step\":" << control.step;
        } else {
          out << "{\"value\":" << control.first;
          if (const auto &source = m.nodes.at(control.first).syntax.oracleCursorIteration) {
            using Kind = OracleCursorIterationKind;
            const char *name = source->kind == Kind::Query ? "query" :
                source->kind == Kind::ExplicitCursor ? "cursor" :
                source->kind == Kind::RefCursor ? "refCursor" : "dynamicQuery";
            out << ",\"cursorSource\":";
            quoted(name);
          }
          if (control.kind == ForIterationKind::RepeatExpression) out << ",\"repeat\":true";
          if (const auto clause = forCollectionClause(control.kind); !clause.empty()) {
            out << ",\"collection\":";
            quoted(std::string(clause));
            if (control.reverse) out << ",\"reverse\":true";
          }
        }
        if (control.stoppingPredicate) out << ",\"while\":" << control.stoppingPredicate;
        if (control.skippingPredicate) out << ",\"when\":" << control.skippingPredicate;
        out << '}';
      }
      out << ']';
      if (n.syntax.explicitIterandType) out << ",\"explicitIterandType\":true";
      if (const auto &second = n.syntax.secondaryIterand)
        out << ",\"secondaryIterand\":{\"symbol\":" << second->symbol
            << ",\"explicitType\":" << (second->explicitType ? "true" : "false") << '}';
    }
    if (n.syntax.selectInto) {
      const auto &into = *n.syntax.selectInto;
      out << ",\"selectInto\":{\"mode\":" << int(into.mode) << ",\"origin\":["
          << into.origin.begin << ',' << into.origin.end << "],\"targets\":[";
      for (std::size_t j = 0; j < into.targets.size(); ++j) {
        if (j) out << ',';
        out << into.targets[j];
      }
      out << ']';
      if (!into.fields.empty()) {
        out << ",\"fields\":[";
        for (std::size_t j = 0; j < into.fields.size(); ++j) {
          if (j) out << ',';
          const auto &field = into.fields[j];
          out << "{\"target\":" << field.target << ",\"path\":[";
          for (std::size_t part = 0; part < field.path.size(); ++part) {
            if (part) out << ',';
            quoted(field.path[part]);
          }
          out << "]}";
        }
        out << ']';
      }
      out << '}';
    }
    if (n.postgresScalarQuery) out << ",\"postgresScalarQuery\":true";
    if (n.syntax.firebirdReturningInto) {
      const auto &into = *n.syntax.firebirdReturningInto;
      out << ",\"firebirdReturningInto\":{\"procedure\":" << (into.procedure ? "true" : "false")
          << ",\"origin\":["
          << into.origin.begin << ',' << into.origin.end << "],\"targets\":[";
      for (std::size_t j = 0; j < into.targets.size(); ++j) {
        if (j) out << ',';
        out << into.targets[j].symbol;
      }
      out << "]}";
    }
    if (n.syntax.firebirdDynamicSql) {
      const auto &command = *n.syntax.firebirdDynamicSql;
      out << ",\"firebirdDynamicSql\":{\"transaction\":" << int(command.transaction)
          << ",\"callerPrivileges\":" << (command.callerPrivileges ? "true" : "false")
          << ",\"dataSource\":" << command.dataSource << ",\"user\":" << command.user
          << ",\"password\":" << command.password << ",\"role\":" << command.role
          << ",\"bindings\":[";
      for (std::size_t index = 0; index < command.bindings.size(); ++index) {
        if (index) out << ',';
        const auto &binding = command.bindings[index];
        out << "{\"value\":" << binding.value << ",\"excess\":" << (binding.excess ? "true" : "false");
        if (binding.name) {
          out << ",\"name\":";
          quoted(*binding.name);
        }
        out << '}';
      }
      out << "],\"targets\":[";
      for (std::size_t index = 0; index < command.targets.size(); ++index) {
        if (index) out << ',';
        const auto &target = command.targets[index];
        out << "{\"symbol\":" << target.symbol << ",\"origin\":[" << target.origin.begin << ',' << target.origin.end << ']';
        if (target.field) {
          out << ",\"field\":";
          quoted(*target.field);
        }
        out << '}';
      }
      out << "]}";
    }
    if (n.syntax.firebirdForSelect) {
      const auto &loop = *n.syntax.firebirdForSelect;
      out << ",\"firebirdForSelect\":{\"cursor\":" << loop.cursor << ",\"targets\":[";
      for (std::size_t j = 0; j < loop.targets.size(); ++j) {
        if (j) out << ',';
        out << loop.targets[j].symbol;
      }
      out << "]}";
    }
    if (n.syntax.oracleRefCursor) out << ",\"refCursorType\":" << n.syntax.oracleRefCursor;
    if (n.syntax.oracleRecord) out << ",\"oracleRecordType\":" << n.syntax.oracleRecord;
    if (n.syntax.oracleCollection) out << ",\"oracleCollectionType\":" << n.syntax.oracleCollection;
    if (n.syntax.oracleCollectionIndex) out << ",\"oracleCollectionIndex\":" << n.syntax.oracleCollectionIndex;
    if (n.syntax.oracleAssignmentTarget) out << ",\"oracleAssignmentTarget\":" << n.syntax.oracleAssignmentTarget;
    if (n.syntax.oracleSubprogram) {
      const auto &local = c.model.oracleSubprograms.at(n.syntax.oracleSubprogram);
      out << ",\"localSubprogram\":{\"name\":";
      quoted(local.declaration.name);
      out << ",\"function\":" << (local.declaration.function ? "true" : "false")
          << ",\"scope\":" << local.declaration.scope << ",\"body\":" << local.declaration.body
          << ",\"parameters\":[";
      for (std::size_t i = 0; i < local.declaration.parameters.size(); ++i) {
        if (i) out << ',';
        out << "{\"symbol\":" << local.declaration.parameters[i] << ",\"default\":" << local.defaults[i] << '}';
      }
      out << "]}";
    }
    if (n.syntax.cursor) {
      const auto &use = *n.syntax.cursor;
      const char *operation = n.syntax.kind == ProceduralKind::CursorDeclare ? "declare"
                            : n.syntax.kind == ProceduralKind::CursorOpen ? "open"
                            : n.syntax.kind == ProceduralKind::CursorFetch ? "fetch"
                            : n.syntax.kind == ProceduralKind::CursorMove ? "move"
                            : n.syntax.kind == ProceduralKind::QueryForSource ? "iterate" : "close";
      out << ",\"cursor\":{\"id\":" << use.cursor << ",\"operation\":\"" << operation
          << "\",\"origin\":[" << use.origin.begin << ',' << use.origin.end << ']';
      if (use.variable) out << ",\"variable\":" << use.variable;
      if (!use.oracleQualifier.empty()) {
        out << ",\"qualifier\":";
        quoted(use.oracleQualifier);
      }
      if (use.openScroll != PgCursorScroll::Default) out << ",\"scroll\":" << static_cast<int>(use.openScroll);
      if (use.movement)
        out << ",\"movement\":{\"direction\":\"" << pgCursorDirectionName(use.movement->direction)
            << "\",\"count\":" << use.movement->count << ",\"all\":" << (use.movement->all ? "true" : "false") << '}';
      if (const auto &bulk = use.oracleBulkFetch) {
        out << ",\"bulkCollect\":{\"targets\":[";
        for (std::size_t i = 0; i < bulk->targets.size(); ++i) {
          if (i) out << ',';
          out << bulk->targets[i];
        }
        out << "],\"limit\":" << bulk->limit << ",\"origin\":[" << bulk->origin.begin << ',' << bulk->origin.end << "]}";
      }
      out << ",\"targets\":[";
      for (std::size_t j = 0; j < use.targets.size(); ++j) {
        if (j) out << ',';
        out << use.targets[j];
      }
      out << ']';
      if (!use.arguments.empty()) {
        out << ",\"arguments\":[";
        for (std::size_t j = 0; j < use.arguments.size(); ++j) {
          if (j) out << ',';
          const auto &argument = use.arguments[j];
          out << "{\"name\":";
          quoted(argument.name);
          out << ",\"expression\":" << argument.expression << '}';
        }
        out << ']';
      }
      if (!use.destinations.empty()) {
        out << ",\"destinations\":[";
        bool comma = false;
        for (const auto &destination : use.destinations) {
          if (comma) out << ',';
          comma = true;
          out << "{\"symbol\":" << destination.symbol;
          if (destination.field) {
            out << ",\"field\":";
            quoted(*destination.field);
          }
          out << '}';
        }
        out << ']';
      }
      if (n.cursorArity) out << ",\"columnCount\":" << *n.cursorArity;
      out << '}';
    }
    if (n.syntax.pgDiagnostics) {
      const auto &read = *n.syntax.pgDiagnostics;
      out << ",\"pgDiagnostics\":{\"area\":\""
          << (read.area == PgDiagnosticArea::Stacked ? "stacked" : "current") << "\",\"targets\":[";
      for (std::size_t j = 0; j < read.targets.size(); ++j) {
        if (j) out << ',';
        const auto &item = read.targets[j];
        out << "{\"symbol\":" << item.symbol << ",\"field\":" << int(item.field)
            << ",\"origin\":[" << item.origin.begin << ',' << item.origin.end << "]}";
      }
      out << "]}";
    }
    if (n.syntax.throwArguments) {
      out << ",\"throwArguments\":[";
      const auto &args = *n.syntax.throwArguments;
      for (std::size_t j = 0; j < args.size(); ++j) {
        if (j) out << ',';
        const auto &arg = args[j];
        out << "{\"origin\":[" << arg.origin.begin << ',' << arg.origin.end << ']';
        if (const auto symbol = std::get_if<ProceduralSymbolId>(&arg.value))
          out << ",\"symbol\":" << *symbol;
        else if (const auto integer = std::get_if<std::int64_t>(&arg.value))
          out << ",\"integer\":" << *integer;
        else {
          out << ",\"unicode\":" << (arg.unicode ? "true" : "false") << ",\"message\":";
          quoted(std::get<std::string>(arg.value));
        }
        out << '}';
      }
      out << ']';
    }
    out << ",\"children\":[";
    for (std::size_t j = 0; j < n.syntax.children.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.children[j];
    }
    out << "],\"otherwise\":[";
    for (std::size_t j = 0; j < n.syntax.otherwise.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.otherwise[j];
    }
    out << "],\"hasElse\":" << (n.syntax.hasElse ? "true" : "false")
        << ",\"caseOperands\":[";
    for (std::size_t j = 0; j < n.syntax.caseOperands.size(); ++j) {
      if (j)
        out << ',';
      out << n.syntax.caseOperands[j];
    }
    out << "],\"boundSymbols\":[";
    bool comma = false;
    for (const auto &q : n.code.queries)
      for (const auto &e : q.expressions)
        if (e.localSymbol) {
          if (comma)
            out << ',';
          comma = true;
          out << e.localSymbol;
        }
    out << "],\"code\":";
    if (n.code.empty())
      out << "null";
    else {
      LanguageOptions options;
      options.shouldStop = shouldStop;
      Compilation embedded(m.dialect, "", options, "<routine report>");
      embedded.syntaxValid = true;
      embedded.model = n.code;
      out << dumpModel(embedded, buffer.remaining());
    }
    out << '}';
  }
  out << "]}";
  return std::move(buffer.value);
}
} // namespace quesail::sql::compiler
