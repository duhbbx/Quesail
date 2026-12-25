#include "dump_internal.hpp"
#include <functional>
#include <type_traits>

namespace quesail::sql::compiler::dump_detail {
namespace {
template<class Opt, class WriteName>
void preparedJson(std::ostream &out, const Compilation &c, const Opt &prepared,
                  QueryId query, WriteName writeName) {
  out << ",\"prepared\":";
  if (!prepared) {
    out << "null";
    return;
  }
  out << "{\"action\":" << int(prepared->action) << ",\"name\":";
  if (prepared->all || prepared->action == PreparedAction::ExecuteImmediate) out << "null";
  else writeName(prepared->name);
  out << ",\"source\":" << prepared->source << ",\"arguments\":";
  numbers(out, prepared->arguments);
  if (query) out << ",\"query\":" << query;
  if (prepared->all) out << ",\"all\":true";
  if (!prepared->parameterTypes.empty()) {
    out << ",\"parameterTypes\":[";
    bool comma = false;
    for (const auto &type : prepared->parameterTypes) {
      if (comma) out << ',';
      comma = true;
      dumpTypeSpec(out, c, type);
    }
    out << ']';
  }
  out << '}';
}
template<class Opt, class WriteName>
void pragmaJson(std::ostream &out, const Opt &pragma, WriteName writeName) {
  if (!pragma) return;
  out << ",\"pragma\":{\"name\":";
  writeName(pragma->name);
  const auto style = pragma->style == PragmaArgumentStyle::Assignment ? "assignment" :
      pragma->style == PragmaArgumentStyle::Parenthesized ? "parenthesized" : "none";
  out << ",\"argumentStyle\":" << json(style) << ",\"argument\":" << pragma->argument << '}';
}
template<class Opt, class WriteName>
void sqliteMaintenanceJson(std::ostream &out, const Opt &operation, WriteName writeName) {
  if (!operation) return;
  out << ",\"sqliteMaintenance\":{\"action\":" << json(sqliteMaintenanceName(operation->action)) << ",\"target\":";
  writeName(operation->target);
  out << ",\"filename\":" << operation->filename << ",\"targetRange\":";
  range(out, operation->targetRange);
  out << '}';
}
template<class T, class WriteName>
void sqlServerPartitionDdlJson(std::ostream &out, const Compilation &c, const T &command, WriteName writeName) {
  if (!command) return;
  out << ",\"sqlServerPartitionDdl\":{\"action\":" << int(command->action) << ",\"name\":";
  writeName(command->name);
  out << ",\"origin\":";
  range(out, command->origin);
  if (command->function) {
    out << ",\"partitionFunction\":";
    writeName(*command->function);
  }
  if (command->parameterType) {
    out << ",\"parameterType\":";
    dumpTypeSpec(out, c, *command->parameterType);
  }
  if (command->collation) {
    out << ",\"collation\":";
    writeName(*command->collation);
  }
  if (command->rangeRight) out << ",\"rangeRight\":" << (*command->rangeRight ? "true" : "false");
  out << ",\"boundaries\":[";
  bool comma = false;
  for (const auto id : command->boundaries) {
    if (comma) out << ',';
    comma = true;
    out << id;
  }
  out << "],\"allFilegroups\":" << (command->allFilegroups ? "true" : "false") << ",\"filegroups\":[";
  comma = false;
  for (const auto &filegroup : command->filegroups) {
    if (comma) out << ',';
    comma = true;
    writeName(filegroup);
  }
  out << "]}";
}
template<class Opt, class WriteNames>
void sqlServerStatisticsJson(std::ostream &out, const Opt &statistics, WriteNames names) {
  if (!statistics) return;
  out << ",\"sqlServerUpdateStatistics\":{\"table\":";
  names(statistics->table);
  out << ",\"statistics\":";
  names(statistics->statistics);
  out << ",\"parenthesized\":" << (statistics->parenthesized ? "true" : "false") << ",\"options\":";
  sqlServerStatisticsOptionsJson(out, statistics->options);
  out << ",\"tableOrigin\":";
  range(out, statistics->tableOrigin);
  out << '}';
}
template<class Opt, class Target, class WriteNames, class WriteName>
void sqlServerStatisticsDdlJson(std::ostream &out, const Opt &create,
                                const std::vector<Target> &drop, WriteNames writeNames, WriteName writeName) {
  if (create) {
    out << ",\"sqlServerCreateStatistics\":{\"name\":";
    writeName(create->name);
    out << ",\"table\":";
    writeNames(create->table);
    out << ",\"columns\":";
    writeNames(create->columns);
    out << ",\"filter\":" << create->filter << ",\"options\":";
    sqlServerStatisticsOptionsJson(out, create->options);
    out << '}';
  }
  if (!drop.empty()) {
    out << ",\"sqlServerDropStatistics\":[";
    bool first = true;
    for (const auto &target : drop) {
      if (!first) out << ',';
      first = false;
      out << "{\"table\":";
      writeNames(target.table);
      out << ",\"name\":";
      writeName(target.name);
      out << ",\"range\":";
      range(out, target.origin);
      out << '}';
    }
    out << ']';
  }
}
template<class Opt, class WriteName, class WritePart>
void postgresStatisticsJson(std::ostream &out, const Opt &statistics,
                           WriteName writeName, WritePart writePart) {
  if (!statistics) return;
  constexpr std::string_view actions[] = {"create", "target", "rename", "schema", "owner", "drop"};
  out << ",\"postgresStatistics\":{\"action\":" << json(actions[static_cast<std::size_t>(statistics->action)])
      << ",\"names\":[";
  bool first = true;
  for (const auto &name : statistics->names) {
    if (!first) out << ',';
    first = false;
    writeName(name);
  }
  out << "],\"kinds\":[";
  first = true;
  for (const auto kind : statistics->kinds) {
    if (!first) out << ',';
    first = false;
    out << json(postgresStatisticsKindName(kind));
  }
  out << "],\"elements\":[";
  first = true;
  for (const auto &element : statistics->elements) {
    if (!first) out << ',';
    first = false;
    out << "{\"expression\":" << element.expression << ",\"parenthesized\":"
        << (element.parenthesized ? "true" : "false") << ",\"origin\":";
    range(out, element.origin);
    out << '}';
  }
  out << "],\"newName\":";
  writePart(statistics->newName);
  out << ",\"relationAlias\":";
  writePart(statistics->relationAlias);
  out << ",\"owner\":";
  writePart(statistics->owner.name);
  out << ",\"ownerKind\":" << json(rowPolicyRoleName(statistics->owner.kind));
  out << ",\"target\":";
  if (statistics->target) out << *statistics->target;
  else out << "null";
  out << ",\"ifExists\":" << (statistics->ifExists ? "true" : "false")
      << ",\"ifNotExists\":" << (statistics->ifNotExists ? "true" : "false")
      << ",\"dropBehavior\":" << int(statistics->dropBehavior) << '}';
}
template<class Spec, class WriteName>
void rowPolicyJson(std::ostream &out, const std::shared_ptr<const Spec> &spec,
                    ExprId usingPredicate, WriteName writeName) {
  if (!spec) return;
  out << ",\"rowPolicy\":{\"action\":" << json(spec->action == RowPolicyAction::Create ? "CREATE" :
        spec->action == RowPolicyAction::Drop ? "DROP" :
        spec->action == RowPolicyAction::Rename ? "RENAME" : "ALTER") << ",\"name\":";
  writeName(spec->name);
  if (spec->newName) {
    out << ",\"newName\":";
    writeName(*spec->newName);
  }
  if (spec->behavior)
    out << ",\"behavior\":" << json(*spec->behavior == RowPolicyBehavior::Permissive ? "PERMISSIVE" : "RESTRICTIVE");
  if (spec->command) out << ",\"command\":" << json(rowPolicyCommandName(*spec->command));
  out << ",\"ifExists\":" << (spec->ifExists ? "true" : "false");
  if (spec->dropBehavior != DropBehavior::Default)
    out << ",\"dropBehavior\":" << json(spec->dropBehavior == DropBehavior::Cascade ? "CASCADE" : "RESTRICT");
  out << ",\"using\":" << usingPredicate << ",\"check\":" << spec->check << ",\"roles\":[";
  bool comma = false;
  for (const auto &role : spec->roles) {
    if (comma) out << ',';
    comma = true;
    if (role.name) {
      out << "{\"name\":";
      writeName(*role.name);
    } else {
      out << "{\"keyword\":" << json(rowPolicyRoleName(role.kind));
    }
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames, class WriteName>
void tableLockJson(std::ostream &out, const std::shared_ptr<const Spec> &lock,
                   WriteNames writeNames, WriteName writeName) {
  if (!lock) return;
  out << ",\"tableLock\":{\"mode\":";
  if (lock->mode) out << json(tableLockModeName(*lock->mode));
  else out << "null";
  out << ",\"nowait\":" << (lock->nowait ? "true" : "false");
  if (lock->waitSeconds) out << ",\"waitSeconds\":" << *lock->waitSeconds;
  if (lock->decimalWaitSeconds) out << ",\"decimalWaitSeconds\":" << json(*lock->decimalWaitSeconds);
  out << ",\"targets\":[";
  bool comma = false;
  for (const auto &target : lock->targets) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeNames(target.name);
    if (target.alias) {
      out << ",\"alias\":";
      writeName(*target.alias);
    }
    if (target.sessionMode)
      out << ",\"sessionMode\":" << json(tableLockModeName(*target.sessionMode));
    out << ",\"inheritance\":" << json(target.inheritance == TableInheritance::Only ? "only" :
        target.inheritance == TableInheritance::IncludeDescendants ? "include descendants" : "default");
    if (target.partition) {
      out << (target.subpartition ? ",\"subpartition\":" : ",\"partition\":");
      writeName(*target.partition);
    }
    out << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void vacuumJson(std::ostream &out, const std::shared_ptr<const Spec> &vacuum, bool analyze, WriteNames writer) {
  if (!vacuum) return;
  out << (analyze ? ",\"analyze\":{\"options\":[" : ",\"vacuum\":{\"options\":[");
  for (std::size_t i = 0; i < vacuum->options.size(); ++i) {
    if (i) out << ',';
    const auto &option = vacuum->options[i];
    out << "{\"name\":" << json(vacuumOptionName(option.kind)) << ",\"value\":";
    if (const auto boolean = std::get_if<bool>(&option.argument)) out << (*boolean ? "true" : "false");
    else if (const auto workers = std::get_if<int>(&option.argument)) out << *workers;
    else if (const auto size = std::get_if<std::string>(&option.argument)) out << json(*size);
    else if (const auto mode = std::get_if<VacuumIndexCleanup>(&option.argument)) out << json(vacuumIndexCleanupName(*mode));
    else out << "null";
    out << '}';
  }
  out << "],\"targets\":[";
  for (std::size_t i = 0; i < vacuum->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = vacuum->targets[i];
    out << "{\"name\":";
    writer(target.name);
    if (target.only) out << ",\"only\":true";
    if (target.descendants) out << ",\"descendants\":true";
    out << ",\"columns\":";
    writer(target.columns);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void packageJson(std::ostream &out,const Compilation &c,
                 const std::shared_ptr<const Spec> &package,WriteNames writer) {
  if(!package)return;
  using Kind=PackageDeclarationKind;
  out<<",\"package\":{\"name\":";
  writer(package->name);
  out<<",\"drop\":"<<(package->drop?"true":"false")
     <<",\"bodyOnly\":"<<(package->bodyOnly?"true":"false")
     <<",\"replace\":"<<(package->replace?"true":"false")
     <<",\"edition\":"<<json(package->edition==PackageEdition::Editionable?"EDITIONABLE":
          package->edition==PackageEdition::NonEditionable?"NONEDITIONABLE":"default")
     <<",\"authid\":"<<json(package->auth==PackageAuth::Definer?"DEFINER":
          package->auth==PackageAuth::CurrentUser?"CURRENT_USER":"default");
  if(package->endName) {
    out<<",\"endName\":";
    writer(decltype(package->name){*package->endName});
  }
  if (!package->edbRestrictions.empty()) {
    out << ",\"edbRestrictions\":[";
    bool comma = false;
    for (const auto &pragma : package->edbRestrictions) {
      if (comma) out << ',';
      comma = true;
      out << "{\"routine\":";
      writer(decltype(package->name){pragma.routine});
      out << ",\"flags\":";
      strings(out, pragma.flags);
      out << ",\"range\":";
      range(out, pragma.origin);
      out << '}';
    }
    out << ']';
  }
  out<<",\"declarations\":[";
  bool first=true;
  for(const auto &declaration:package->declarations) {
    if(!first)out<<',';
    first=false;
    const auto kind=declaration.kind;
    out<<"{\"kind\":"<<json(kind==Kind::Procedure?"procedure":kind==Kind::Function?"function":
        kind==Kind::Variable?"variable":kind==Kind::Constant?"constant":kind==Kind::RecordType?"record-type":
        kind==Kind::RefCursorType?"ref-cursor-type":"exception")
       <<",\"name\":";
    writer(decltype(package->name){declaration.name});
    out<<",\"type\":";
    if(kind==Kind::Procedure || kind==Kind::Exception || kind==Kind::RecordType || kind==Kind::RefCursorType)
      out<<"null";
    else dumpTypeSpec(out,c,declaration.type);
    if (kind == Kind::RecordType) {
      out << ",\"fields\":[";
      bool fieldComma = false;
      for (const auto &field : declaration.recordFields) {
        if (std::exchange(fieldComma, true)) out << ',';
        out << "{\"name\":";
        writer(decltype(package->name){field.name});
        out << ",\"type\":";
        dumpTypeSpec(out, c, field.type);
        out << ",\"notNull\":" << (field.notNull ? "true" : "false") << ",\"initializer\":" << field.initializer
            << ",\"origin\":";
        range(out, field.origin);
        out << '}';
      }
      out << ']';
    }
    if (declaration.cursorResult) {
      out << ",\"cursorResult\":";
      dumpTypeSpec(out, c, *declaration.cursorResult);
    }
    if (declaration.oracleSqlMacro) {
      out << ",\"oracleSqlMacro\":" << json(declaration.oracleSqlMacro->kind == OracleSqlMacroKind::Table ? "table" : "scalar");
      out << ",\"oracleSqlMacroOrigin\":";
      range(out, declaration.oracleSqlMacro->origin);
    }
    out<<",\"initializer\":"<<declaration.initializer<<",\"deterministic\":"
       <<(declaration.deterministic?"true":"false")<<",\"parameters\":[";
    bool firstParameter=true;
    for(const auto &parameter:declaration.parameters) {
      if(!firstParameter)out<<',';
      firstParameter=false;
      out<<"{\"name\":";
      writer(decltype(package->name){parameter.name});
      out<<",\"mode\":"<<json(parameter.mode==ParameterMode::In?"IN":
          parameter.mode==ParameterMode::InOut?"IN OUT":"OUT")
         <<",\"noCopy\":"<<(parameter.noCopy?"true":"false")
         <<",\"default\":"<<parameter.defaultValue<<",\"type\":";
      dumpTypeSpec(out,c,parameter.type);
      out<<'}';
    }
    out<<"]}";
  }
  out<<"]}";
}
template<class Spec, class WriteNames>
void triggerJson(std::ostream &out, const std::shared_ptr<const Spec> &trigger, WriteNames writer) {
  if (!trigger) return;
  out << ",\"trigger\":{\"name\":";
  writer(trigger->name);
  out << ",\"drop\":" << (trigger->drop ? "true" : "false")
      << ",\"temporary\":" << (trigger->temporary ? "true" : "false")
      << ",\"ifGuard\":" << (trigger->ifGuard ? "true" : "false");
  if (!trigger->drop) {
    out << ",\"timing\":" << json(triggerTimingName(trigger->timing))
        << ",\"event\":" << json(triggerEventName(trigger->event))
        << ",\"explicitRow\":" << (trigger->explicitRow ? "true" : "false")
        << ",\"compound\":" << (trigger->compound ? "true" : "false") << ",\"target\":";
    writer(trigger->target);
    if(trigger->definer) {
      out << ",\"definer\":{\"currentUser\":" << (trigger->definer->currentUser?"true":"false")
          << ",\"user\":" << json(trigger->definer->user)
          << ",\"host\":" << json(trigger->definer->host) << '}';
    }
    if(trigger->relativeTrigger) {
      out << ",\"order\":" << json(trigger->order==TriggerOrder::Follows?"FOLLOWS":"PRECEDES")
          << ",\"relativeTrigger\":";
      const decltype(trigger->updateColumns) relative{*trigger->relativeTrigger};
      writer(relative);
    }
    out << ",\"updateColumns\":";
    writer(trigger->updateColumns);
    out << ",\"when\":" << trigger->when << ",\"body\":[";
    for (std::size_t i = 0; i < trigger->body.size(); ++i) {
      if (i) out << ',';
      out << trigger->body[i];
    }
    out << ']';
  }
  if (const auto &native = trigger->derby) {
    out << ",\"derby\":{\"explicitStatement\":" << (native->explicitStatement ? "true" : "false")
        << ",\"db2SqlMode\":" << (native->db2SqlMode ? "true" : "false") << ",\"transitions\":[";
    bool comma = false;
    for (const auto &transition : native->transitions) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":";
      writer(decltype(trigger->updateColumns){transition.name});
      out << ",\"old\":" << (transition.oldValue ? "true" : "false")
          << ",\"table\":" << (transition.table ? "true" : "false") << ",\"range\":";
      range(out, transition.origin);
      out << '}';
    }
    out << "]}";
  }
  if (trigger->postgres) {
    const auto &native = *trigger->postgres;
    if (trigger->drop) {
      out << ",\"target\":";
      writer(trigger->target);
    }
    out << ",\"postgres\":{\"constraint\":" << (native.constraint ? "true" : "false")
        << ",\"replace\":" << (native.replace ? "true" : "false")
        << ",\"useProcedureKeyword\":" << (native.useProcedureKeyword ? "true" : "false")
        << ",\"events\":[";
    for (std::size_t i = 0; i < native.events.size(); ++i) {
      if (i) out << ',';
      out << json(triggerEventName(native.events[i]));
    }
    out << "],\"function\":";
    writer(native.function);
    out << ",\"referencedTable\":";
    writer(native.referencedTable);
    out << ",\"arguments\":";
    strings(out, native.arguments);
    if (native.deferrable) out << ",\"deferrable\":" << (*native.deferrable ? "true" : "false");
    if (native.initiallyDeferred) out << ",\"initiallyDeferred\":" << (*native.initiallyDeferred ? "true" : "false");
    if (native.cascade) out << ",\"cascade\":" << (*native.cascade ? "true" : "false");
    out << ",\"transitionTables\":[";
    bool comma = false;
    for (const auto &table : native.transitionTables) {
      if (comma) out << ',';
      comma = true;
      out << "{\"oldRow\":" << (table.oldRow ? "true" : "false") << ",\"name\":";
      const decltype(trigger->updateColumns) names{table.name};
      writer(names);
      out << '}';
    }
    out << "]}";
  }
  out << '}';
}
template<class Spec, class WriteNames>
void copyJson(std::ostream &out, const std::shared_ptr<const Spec> &copy, WriteNames writer) {
  if (!copy) return;
  out << ",\"copy\":{\"direction\":" << json(copy->direction == CopyDirection::From ? "from" : "to")
      << ",\"stream\":" << json(copy->direction == CopyDirection::From ? "stdin" : "stdout")
      << ",\"columns\":";
  writer(copy->columns);
  if (copy->format) out << ",\"format\":" << json(copyFormatName(*copy->format));
  if (copy->header) out << ",\"header\":" << json(copyHeaderName(*copy->header));
  if (copy->freeze) out << ",\"freeze\":" << (*copy->freeze ? "true" : "false");
  if (copy->forceArray) out << ",\"forceArray\":" << (*copy->forceArray ? "true" : "false");
  const auto option = [&](std::string_view key, const std::optional<std::string> &value) {
    if (value) out << ',' << json(key) << ':' << json(*value);
  };
  option("delimiter", copy->delimiter);
  option("nullMarker", copy->nullMarker);
  option("quote", copy->quote);
  option("escape", copy->escape);
  option("encoding", copy->encoding);
  if (copy->forceQuoteAll) out << ",\"forceQuoteAll\":true";
  out << ",\"forceQuote\":"; writer(copy->forceQuote);
  out << ",\"forceNotNull\":"; writer(copy->forceNotNull);
  out << ",\"forceNull\":"; writer(copy->forceNull);
  out << '}';
}
template <class Name, class WriteName>
void sqlServerBulkInsertJson(std::ostream &out, const std::shared_ptr<const BasicSqlServerBulkInsert<Name>> &bulk,
                             WriteName writeName) {
  if (!bulk) return;
  constexpr const char *formats[] = {"text", "csv", "parquet"};
  constexpr const char *locations[] = {"serverPath", "storageUri", "externalDataSource"};
  out << ",\"sqlServerBulkInsert\":{\"format\":" << json(formats[static_cast<std::size_t>(bulk->format)])
      << ",\"sourceKind\":" << json(locations[static_cast<std::size_t>(bulk->sourceKind)])
      << ",\"sourceLocation\":\"[redacted]\",\"sourceRange\":";
  range(out, bulk->sourceLocation);
  out << ",\"options\":[";
  bool comma = false;
  for (const auto &option : bulk->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(sqlServerBulkOptionName(option.kind))
        << ",\"ignored\":" << (option.ignored ? "true" : "false") << ",\"value\":";
    std::visit([&](const auto &value) {
      using Value = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<Value, bool>) out << (value ? "true" : "false");
      else if constexpr (std::is_same_v<Value, std::uint64_t>) out << value;
      else if constexpr (std::is_same_v<Value, std::string>) out << json(value);
      else if constexpr (std::is_same_v<Value, SqlServerBulkFormat>) out << json(formats[static_cast<std::size_t>(value)]);
      else if constexpr (std::is_same_v<Value, SourceRange>) {
        out << "{\"location\":\"[redacted]\",\"range\":";
        range(out, value);
        out << '}';
      } else {
        out << '[';
        bool next = false;
        for (const auto &order : value) {
          if (next) out << ',';
          next = true;
          out << "{\"column\":";
          writeName(order.column);
          out << ",\"descending\":" << (order.descending ? "true" : "false") << '}';
        }
        out << ']';
      }
    }, option.value);
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template <class Name, class WriteName>
void fabricCopyJson(std::ostream &out, const BasicFabricCopy<Name> *copy, WriteName writeName) {
  if (!copy) return;
  constexpr const char *formats[] = {"csv", "jsonl", "parquet"};
  constexpr const char *locations[] = {"azureBlob", "azureDataLake", "oneLake"};
  constexpr const char *authentication[] = {"sharedAccessSignature", "storageAccountKey", "workspaceIdentity"};
  out << ",\"fabricCopy\":{\"format\":" << json(formats[static_cast<std::size_t>(copy->format)])
      << ",\"sources\":[";
  bool comma = false;
  for (const auto &source : copy->sources) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(locations[static_cast<std::size_t>(source.kind)])
        << ",\"location\":\"[redacted]\",\"range\":";
    range(out, source.origin);
    out << '}';
  }
  out << "],\"mapping\":[";
  comma = false;
  for (const auto &column : copy->columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"target\":";
    writeName(column.target);
    if (column.defaultValue) out << ",\"defaultExpression\":" << column.defaultValue;
    if (const auto *ordinal = std::get_if<std::uint64_t>(&column.sourceField)) out << ",\"sourceField\":" << *ordinal;
    if (const auto *path = std::get_if<std::string>(&column.sourceField)) out << ",\"jsonPath\":" << json(*path);
    out << ",\"range\":";
    range(out, column.origin);
    out << '}';
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &option : copy->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(fabricCopyOptionName(option.kind)) << ",\"value\":";
    if (const auto *format = std::get_if<FabricCopyFormat>(&option.value)) out << json(formats[static_cast<std::size_t>(*format)]);
    else if (const auto *auth = std::get_if<FabricCopyAuthentication>(&option.value))
      out << json(authentication[static_cast<std::size_t>(*auth)]);
    else if (const auto *text = std::get_if<std::string>(&option.value)) out << json(*text);
    else if (const auto *number = std::get_if<std::uint64_t>(&option.value)) out << *number;
    else if (const auto *flag = std::get_if<bool>(&option.value)) out << (*flag ? "true" : "false");
    else out << json("[redacted]");
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template <class Opt>
void roleJson(std::ostream &out, const Opt &role) {
  out << ",\"role\":";
  if (!role) {
    out << "null";
    return;
  }
  out << "{\"scope\":" << int(role->scope) << ",\"mode\":" << int(role->mode) << ",\"roles\":";
  mySqlAccountsJson(out, role->roles);
  out << ",\"recipients\":";
  mySqlAccountsJson(out, role->recipients);
  out << '}';
}
template <class Spec, class WriteNames>
void mySqlPrivilegeJson(std::ostream &out, const std::shared_ptr<const Spec> &grant, WriteNames writeNames) {
  if (!grant) return;
  out << ",\"mySqlPrivilege\":{\"form\":" << int(grant->form);
  if (grant->form == MySqlPrivilegeForm::Objects) {
    out << ",\"scope\":" << int(grant->scope) << ",\"target\":";
    writeNames(grant->target);
    out << ",\"targetRange\":";
    range(out, grant->targetOrigin);
    out << ",\"items\":[";
    bool comma = false;
    for (const auto &item : grant->items) {
      if (comma) out << ',';
      comma = true;
      out << "{\"privilege\":" << json(item.privilege) << ",\"range\":";
      range(out, item.origin);
      out << ",\"columns\":";
      writeNames(item.columns);
      out << '}';
    }
    out << ']';
  } else if (grant->form == MySqlPrivilegeForm::Roles) {
    out << ",\"roles\":";
    mySqlAccountsJson(out, grant->roles);
  } else if (grant->proxyTarget) {
    out << ",\"proxyTarget\":";
    mySqlAccountJson(out, *grant->proxyTarget);
  }
  out << ",\"grantees\":";
  mySqlAccountsJson(out, grant->grantees);
  if (grant->grantor) {
    out << ",\"grantor\":";
    mySqlAccountJson(out, *grant->grantor);
  }
  if (grant->grantorRoleMode) {
    out << ",\"grantorRoleMode\":" << int(*grant->grantorRoleMode) << ",\"grantorRoles\":";
    mySqlAccountsJson(out, grant->grantorRoles);
  }
  if (grant->grantOption) out << ",\"grantOption\":true";
  if (grant->adminOption) out << ",\"adminOption\":true";
  if (grant->ifExists) out << ",\"ifExists\":true";
  if (grant->ignoreUnknownUser) out << ",\"ignoreUnknownUser\":true";
  out << '}';
}
template<class Spec, class WriteNames>
void sqlServerPermissionJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
    WriteNames writeNames) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->targetColumns)>;
  out << ",\"sqlServerPermission\":{\"securable\":" << json(sqlServerSecurableName(command->securable))
      << ",\"explicitSecurable\":" << (command->explicitSecurable ? "true" : "false") << ",\"target\":";
  writeNames(command->target);
  if (!command->target.empty()) {
    out << ",\"targetRange\":";
    range(out, command->targetOrigin);
  }
  if (!command->targetColumns.empty()) {
    out << ",\"targetColumns\":";
    writeNames(command->targetColumns);
  }
  out << ",\"permissions\":[";
  bool comma = false;
  for (const auto &permission : command->permissions) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(permission.name) << ",\"range\":";
    range(out, permission.origin);
    out << ",\"columns\":";
    writeNames(permission.columns);
    out << '}';
  }
  out << "],\"principals\":[";
  comma = false;
  for (const auto &principal : command->principals) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(principal.kind) << ",\"range\":";
    range(out, principal.origin);
    if (principal.name) {
      out << ",\"name\":";
      writeNames(Names{*principal.name});
    }
    out << '}';
  }
  out << ']';
  if (command->asPrincipal) {
    out << ",\"asPrincipal\":";
    writeNames(Names{*command->asPrincipal});
  }
  if (command->grantOption) out << ",\"grantOption\":true";
  if (command->grantOptionFor) out << ",\"grantOptionFor\":true";
  if (command->cascade) out << ",\"cascade\":true";
  if (command->revokeTo) out << ",\"revokeTo\":true";
  out << '}';
}
template<class Command, class WriteNames>
void vitessShowJson(std::ostream &out, const Command &show, WriteNames names) {
  out << ",\"vitessShow\":{\"command\":" << json(vitessShowName(show.kind));
  if (!show.table.empty()) {
    out << ",\"table\":";
    names(show.table);
  }
  if (show.route) vitessTargetJson(out, *show.route, "route");
  if (show.migrationId) out << ",\"migrationId\":" << json(*show.migrationId);
  if (show.pattern) out << ",\"pattern\":" << show.pattern;
  if (show.filter) out << ",\"filter\":" << show.filter;
  if (show.filterIgnored) out << ",\"filterIgnored\":true";
  out << ",\"range\":";
  range(out, show.origin);
  out << '}';
}
template<class Command, class WriteName, class WriteNames>
void vitessVSchemaJson(std::ostream &out, const Command &command, WriteName name, WriteNames names) {
  constexpr const char *actions[]{"create-vindex", "drop-vindex", "add-table", "drop-table",
                                  "add-sequence", "drop-sequence", "attach-vindex", "detach-vindex",
                                  "add-auto-increment", "drop-auto-increment"};
  constexpr const char *kinds[]{"identifier", "string", "integer"};
  out << ",\"vitessVSchema\":{\"action\":" << json(actions[static_cast<std::size_t>(command.action)])
      << ",\"object\":";
  names(command.object);
  if (command.indexName) {
    out << ",\"vindex\":";
    name(*command.indexName);
  }
  if (command.indexType) {
    out << ",\"type\":";
    name(*command.indexType);
  }
  if (!command.sequence.empty()) {
    out << ",\"sequence\":";
    names(command.sequence);
  }
  out << ",\"columns\":[";
  for (std::size_t i = 0; i < command.columns.size(); ++i) {
    if (i) out << ',';
    const auto &[column, origin] = command.columns[i];
    out << "{\"name\":";
    name(column);
    out << ",\"range\":";
    range(out, origin);
    out << '}';
  }
  out << "],\"parameters\":[";
  for (std::size_t i = 0; i < command.parameters.size(); ++i) {
    if (i) out << ',';
    const auto &parameter = command.parameters[i];
    out << "{\"name\":";
    name(parameter.name);
    out << ",\"kind\":" << json(kinds[static_cast<std::size_t>(parameter.kind)]) << ",\"value\":";
    if (parameter.kind == VitessVindexValueKind::Identifier) names(parameter.identifier);
    else out << json(parameter.literal);
    out << ",\"range\":";
    range(out, parameter.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, command.origin);
  out << '}';
}
template<class Opt, class WriteName, class WriteQualified>
void transactionJson(std::ostream &out, const Opt &transaction,
                     WriteName writeName, WriteQualified writeQualified) {
  out << ",\"transaction\":";
  if (!transaction) {
    out << "null";
    return;
  }
  const auto &control = *transaction;
  out << "{\"action\":" << int(control.action)
      << ",\"mode\":" << int(control.mode)
      << ",\"isolation\":" << int(control.isolation)
      << ",\"access\":" << int(control.access)
      << ",\"chain\":" << int(control.chain)
      << ",\"release\":" << int(control.release)
      << ",\"consistentSnapshot\":" << (control.consistentSnapshot ? "true" : "false")
      << ",\"deferrable\":";
  if (control.deferrable) out << (*control.deferrable ? "true" : "false");
  else out << "null";
  out << ",\"name\":";
  if (control.name) writeName(*control.name);
  else out << "null";
  if (control.snapshotAtBegin) out << ",\"snapshotAtBegin\":true";
  if (control.constraintsDeferred) {
    out << ",\"constraintMode\":" << json(*control.constraintsDeferred ? "deferred" : "immediate")
        << ",\"constraints\":[";
    for (std::size_t i = 0; i < control.constraintNames.size(); ++i) {
      if (i) out << ',';
      writeQualified(control.constraintNames[i]);
    }
    out << ']';
  }
  if (control.action == TransactionAction::OracleSet) {
    out << ",\"oracleRollbackSegment\":";
    if (control.oracleRollbackSegment) writeName(*control.oracleRollbackSegment);
    else out << "null";
    out << ",\"oracleTransactionName\":";
    if (control.oracleTransactionName) out << json(*control.oracleTransactionName);
    else out << "null";
    out << ",\"oracleNationalName\":" << (control.oracleNationalName ? "true" : "false");
  }
  if (control.cockroachTimestamp)
    out << ",\"cockroachTimestamp\":" << control.cockroachTimestamp;
  if (control.cockroachPriority != TransactionPriority::Default)
    out << ",\"cockroachPriority\":" << int(control.cockroachPriority);
  tiDbSnapshotJson(out, control.tiDbSnapshot);
  if (control.tiDbExplicitSession) out << ",\"explicitSession\":true";
  out << '}';
}
template<class Spec, class WriteNames>
void spannerStreamJson(std::ostream &out, const std::shared_ptr<const Spec> &stream, WriteNames writeNames) {
  if (!stream) return;
  constexpr std::array<std::string_view, 6> actions{
      "create", "drop", "set-tracking", "drop-tracking", "set-options", "reset-options"};
  constexpr std::array<std::string_view, 3> modes{"none", "all", "tables"};
  constexpr std::array<std::string_view, 7> options{
      "retention_period", "value_capture_type", "exclude_ttl_deletes", "exclude_insert",
      "exclude_update", "exclude_delete", "allow_txn_exclusion"};
  constexpr std::array<std::string_view, 4> captures{
      "OLD_AND_NEW_VALUES", "NEW_ROW", "NEW_VALUES", "NEW_ROW_AND_OLD_VALUES"};
  out << ",\"spannerChangeStream\":{\"action\":" << json(actions.at(static_cast<std::size_t>(stream->action)))
      << ",\"tracking\":" << json(modes.at(static_cast<std::size_t>(stream->tracking)))
      << ",\"guarded\":" << (stream->guarded ? "true" : "false") << ",\"name\":";
  writeNames(stream->name);
  out << ",\"origin\":";
  range(out, stream->origin);
  out << ",\"targets\":[";
  bool comma = false;
  for (const auto &target : stream->targets) {
    if (std::exchange(comma, true)) out << ',';
    out << "{\"table\":";
    writeNames(target.table);
    out << ",\"columns\":";
    if (target.columns) writeNames(*target.columns);
    else out << "null";
    out << ",\"origin\":";
    range(out, target.origin);
    out << '}';
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &option : stream->options) {
    if (std::exchange(comma, true)) out << ',';
    out << "{\"name\":" << json(options.at(static_cast<std::size_t>(option.kind))) << ",\"value\":";
    if (const auto *duration = std::get_if<SpannerStreamDuration>(&option.value))
      out << "{\"spelling\":" << json(duration->spelling) << ",\"seconds\":" << duration->seconds << '}';
    else if (const auto *capture = std::get_if<SpannerStreamCapture>(&option.value))
      out << json(captures.at(static_cast<std::size_t>(*capture)));
    else if (const auto *flag = std::get_if<bool>(&option.value))
      out << (*flag ? "true" : "false");
    else out << "null";
    out << ",\"origin\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames, class WriteFilter>
void postgresPublicationJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
                             WriteNames writeNames, WriteFilter writeFilter) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->names)>;
  out << ",\"postgresPublication\":{\"action\":" << json(pgPublicationActionName(command->action)) << ",\"names\":";
  writeNames(command->names);
  out << ",\"allTables\":" << (command->allTables ? "true" : "false")
      << ",\"allSequences\":" << (command->allSequences ? "true" : "false")
      << ",\"ifExists\":" << (command->ifExists ? "true" : "false");
  if (command->rename) {
    out << ",\"rename\":";
    writeNames(Names{*command->rename});
  }
  if (command->owner) {
    out << ",\"owner\":";
    if (command->owner->name) writeNames(Names{*command->owner->name});
    else out << json(postgresRoleReferenceName(command->owner->kind));
  }
  if (command->options) {
    const auto &options = *command->options;
    if (options.publish) out << ",\"publish\":" << json(pgPublicationOperationsText(*options.publish));
    if (options.viaPartitionRoot)
      out << ",\"viaPartitionRoot\":" << (*options.viaPartitionRoot ? "true" : "false");
    if (options.generatedColumns)
      out << ",\"generatedColumns\":" << json(*options.generatedColumns == PgPublicationGeneratedColumns::Stored ? "stored" : "none");
  }
  const auto members = [&](std::string_view key, const auto &list) {
    out << ',' << json(key) << ":[";
    bool comma = false;
    for (const auto &member : list) {
      if (comma) out << ',';
      comma = true;
      const auto kind = member.kind == PgPublicationMemberKind::Table ? "table" :
          member.kind == PgPublicationMemberKind::Schema ? "schema" : "current schema";
      out << "{\"kind\":" << json(kind) << ",\"name\":";
      writeNames(member.name);
      out << ",\"range\":";
      range(out, member.origin);
      out << ",\"columns\":";
      writeNames(member.columns);
      if (member.inheritance != TableInheritance::Default)
        out << ",\"inheritance\":" << json(member.inheritance == TableInheritance::Only ? "only" : "descendants");
      if (member.filter) writeFilter(*member.filter);
      out << '}';
    }
    out << ']';
  };
  members("members", command->members);
  members("exclusions", command->exclusions);
  out << '}';
}
template<class Spec, class WriteNames>
void postgresSubscriptionJson(std::ostream &out, const std::shared_ptr<const Spec> &command, WriteNames writeNames) {
  if (!command) return;
  using Names = std::decay_t<decltype(command->publications)>;
  out << ",\"postgresSubscription\":{\"action\":" << json(pgSubscriptionActionName(command->action)) << ",\"name\":";
  writeNames(Names{command->name});
  out << ",\"nameRange\":";
  range(out, command->nameOrigin);
  if (command->connection) {
    out << ",\"connection\":\"[redacted]\",\"connectionRange\":";
    range(out, command->connectionOrigin);
  }
  if (command->server) {
    out << ",\"server\":";
    writeNames(Names{*command->server});
  }
  if (command->rename) {
    out << ",\"rename\":";
    writeNames(Names{*command->rename});
  }
  if (command->owner) {
    out << ",\"owner\":";
    if (command->owner->name) writeNames(Names{*command->owner->name});
    else out << json(postgresRoleReferenceName(command->owner->kind));
  }
  if (command->skipLsn) out << ",\"skipLsn\":" << json(std::to_string(*command->skipLsn));
  out << ",\"publications\":";
  writeNames(command->publications);
  out << ",\"settings\":[";
  bool comma = false;
  for (const auto &option : command->settings) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(pgSubscriptionOptionName(option.option)) << ",\"value\":";
    if (const auto *boolean = std::get_if<bool>(&option.value)) out << (*boolean ? "true" : "false");
    else if (const auto *integer = std::get_if<std::int32_t>(&option.value)) out << *integer;
    else if (const auto *duration = std::get_if<PgSubscriptionDuration>(&option.value))
      out << json(duration->setting) << ",\"milliseconds\":" << duration->milliseconds;
    else out << json(std::get<std::string>(option.value));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteNames>
void postgresReindexJson(std::ostream &out, const std::shared_ptr<const Spec> &index, WriteNames writeNames) {
  if (!index) return;
  out << ",\"postgresReindex\":{\"target\":" << json(pgReindexTargetName(index->target)) << ",\"name\":";
  writeNames(index->name);
  if (!index->name.empty()) {
    out << ",\"nameRange\":";
    range(out, index->nameOrigin);
  }
  if (index->tablespace) {
    out << ",\"tablespace\":";
    using Names = std::decay_t<decltype(index->name)>;
    writeNames(Names{*index->tablespace});
  }
  if (index->verbose) out << ",\"verbose\":" << (*index->verbose ? "true" : "false");
  if (index->concurrently) out << ",\"concurrentlyOption\":" << (*index->concurrently ? "true" : "false");
  out << ",\"concurrently\":" << (index->usesConcurrentRebuild() ? "true" : "false")
      << ",\"partitionedTarget\":" << (index->partitionedTarget ? "true" : "false") << '}';
}
template<class Spec, class WriteNames>
void postgresClusterJson(std::ostream &out, const std::shared_ptr<const Spec> &cluster, WriteNames writeNames) {
  if (!cluster) return;
  out << ",\"postgresCluster\":{\"table\":";
  writeNames(cluster->table);
  if (cluster->index) {
    out << ",\"index\":";
    writeNames({*cluster->index});
  }
  if (cluster->verbose) out << ",\"verbose\":" << (*cluster->verbose ? "true" : "false");
  out << ",\"parenthesizedOptions\":" << (cluster->parenthesizedOptions ? "true" : "false");
  out << ",\"partitioned\":" << (cluster->partitioned ? "true" : "false") << '}';
}
template<class Spec, class WriteNames>
void postgresRepackJson(std::ostream &out, const std::shared_ptr<const Spec> &repack, WriteNames writeNames) {
  if (!repack) return;
  out << ",\"postgresRepack\":{\"table\":";
  writeNames(repack->table);
  out << ",\"tableRange\":";
  range(out, repack->tableOrigin);
  out << ",\"columns\":";
  writeNames(repack->columns);
  if (repack->usingIndex) out << ",\"usingIndex\":true";
  if (repack->index) {
    out << ",\"index\":";
    using Names = std::decay_t<decltype(repack->columns)>;
    writeNames(Names{*repack->index});
    out << ",\"indexRange\":";
    range(out, repack->indexOrigin);
  }
  const auto option = [&](std::string_view key, const std::optional<bool> &value) {
    if (value) out << ',' << json(key) << ':' << (*value ? "true" : "false");
  };
  option("verbose", repack->settings.verbose);
  option("analyze", repack->settings.analyze);
  option("concurrently", repack->settings.concurrently);
  out << '}';
}
template <class Name, class Emit>
void postgresNotificationJson(std::ostream &out, const std::shared_ptr<const BasicPgNotification<Name>> &notification,
                              Emit emitName) {
  if (!notification) return;
  out << ",\"postgresNotification\":{\"channel\":";
  if (notification->channel) emitName(*notification->channel);
  else out << "null";
  if (notification->payload) {
    out << ",\"payload\":" << json(*notification->payload) << ",\"payloadRange\":";
    range(out, notification->payloadOrigin);
  }
  out << '}';
}
template<class Name, class WriteName>
void postgresRoleJson(std::ostream &out, const std::shared_ptr<const BasicPgRole<Name>> &role, WriteName writeName) {
  if (!role) return;
  out << ",\"postgresRole\":{\"action\":" << int(role->action) << ",\"spelling\":" << int(role->spelling)
      << ",\"all\":" << (role->all ? "true" : "false") << ",\"ifExists\":" << (role->ifExists ? "true" : "false");
  const auto list = [&](std::string_view key, const auto &refs) {
    out << ',' << json(key) << ":[";
    bool comma = false;
    for (const auto &ref : refs) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":" << int(ref.kind) << ",\"name\":";
      if (ref.name) writeName(*ref.name);
      else out << "null";
      out << ",\"range\":";
      range(out, ref.origin);
      out << '}';
    }
    out << ']';
  };
  list("targets", role->targets);
  if (!role->members.empty()) list("members", role->members);
  if (role->newName) { out << ",\"newName\":"; writeName(*role->newName); }
  if (role->database) { out << ",\"database\":"; writeName(*role->database); }
  if (role->connectionLimit) out << ",\"connectionLimit\":" << *role->connectionLimit;
  if (role->validUntil) out << ",\"validUntil\":" << json(*role->validUntil);
  if (role->sysid) out << ",\"sysid\":" << *role->sysid;
  if (role->password) {
    out << ",\"password\":{\"present\":" << (role->password->value ? "true" : "false")
        << ",\"encryptedKeyword\":" << (role->password->encrypted ? "true" : "false") << '}';
  }
  if (role->setting) {
    postgresRuntimeSettingJson(out, std::get_if<PgRuntimeSetting>(&*role->setting));
    postgresSearchPathJson(out, std::get_if<PgSearchPath>(&*role->setting));
    if (const auto *current = std::get_if<PgRoleSettingFromCurrent>(&*role->setting)) {
      out << ",\"settingFromCurrent\":";
      strings(out, current->parameter);
    }
  }
  out << ",\"attributes\":{";
  bool comma = false;
  for (const auto &[kind, enabled] : role->flags) {
    const auto flag = std::find_if(postgresRoleFlags.begin(), postgresRoleFlags.end(),
        [&](const auto &entry) { return entry.kind == kind; });
    if (flag == postgresRoleFlags.end()) continue;
    if (comma) out << ',';
    comma = true;
    out << json(flag->enabled) << ':' << (enabled ? "true" : "false");
  }
  out << "},\"membership\":[";
  comma = false;
  for (const auto &membership : role->membership) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(membership.kind);
    list("roles", membership.roles);
    out << '}';
  }
  out << "]}";
}
template<class Trigger, class WriteName, class WriteNames>
void postgresEventTriggerJson(std::ostream &out, const std::shared_ptr<const Trigger> &trigger,
                               WriteName writeName, WriteNames writeNames) {
  if (!trigger) return;
  out << ",\"postgresEventTrigger\":{\"action\":" << int(trigger->action) << ",\"name\":";
  writeName(trigger->name);
  if (trigger->action == PgEventTriggerAction::Create) {
    out << ",\"event\":" << json(std::string(postgresEventTriggerEventName(trigger->event))) << ",\"function\":";
    writeNames(trigger->function);
    out << ",\"tags\":";
    strings(out, trigger->tags);
    out << ",\"executeProcedure\":" << (trigger->executeProcedure ? "true" : "false");
  }
  if (trigger->rename) {
    out << ",\"rename\":";
    writeName(*trigger->rename);
  }
  if (trigger->owner) {
    out << ",\"ownerKind\":" << int(trigger->owner->kind);
    if (trigger->owner->name) {
      out << ",\"owner\":";
      writeName(*trigger->owner->name);
    }
  }
  if (trigger->action == PgEventTriggerAction::Comment)
    out << ",\"comment\":" << (trigger->comment ? json(*trigger->comment) : "null");
  out << ",\"fireMode\":" << int(trigger->fireMode) << ",\"dropBehavior\":" << int(trigger->dropBehavior)
      << ",\"guarded\":" << (trigger->guarded ? "true" : "false") << '}';
}
template<class Command, class WriteName, class WriteNames>
void postgresForeignDataJson(std::ostream &out, const std::shared_ptr<const Command> &command,
                             WriteName writeName, WriteNames writeNames) {
  if (!command) return;
  out << ",\"postgresForeignData\":{\"action\":" << int(command->action)
      << ",\"object\":" << int(command->object)
      << ",\"guarded\":" << (command->guarded ? "true" : "false")
      << ",\"dropBehavior\":" << int(command->dropBehavior) << ",\"filter\":" << int(command->filter)
      << ",\"setVersion\":" << (command->setVersion ? "true" : "false");
  const auto field = [&](const char *key, const auto &value, auto write) {
    if (!value) return;
    out << ',' << json(key) << ':';
    write(*value);
  };
  for (const auto item : {std::pair{"name", &command->name}, {"server", &command->server},
                          {"wrapper", &command->wrapper}, {"rename", &command->rename},
                          {"namespaceTarget", &command->namespaceTarget}})
    field(item.first, *item.second, writeName);
  for (const auto item : {std::pair{"handler", &command->handler}, {"validator", &command->validator},
                          {"connection", &command->connection}})
    field(item.first, *item.second, writeNames);
  const auto role = [&](const auto &reference) {
    out << "{\"kind\":" << int(reference.kind);
    field("name", reference.name, writeName);
    out << '}';
  };
  field("principal", command->principal, role);
  field("owner", command->owner, role);
  if (!command->tables.empty()) {
    out << ",\"tables\":[";
    for (std::size_t i = 0; i < command->tables.size(); ++i) {
      if (i) out << ',';
      writeName(command->tables[i]);
    }
    out << ']';
  }
  field("serverType", command->serverType, [&](const auto &value) { out << json(value); });
  field("serverVersion", command->serverVersion, [&](const auto &value) { out << json(value); });
  if (!command->options.empty()) {
    out << ",\"options\":[";
    for (std::size_t i = 0; i < command->options.size(); ++i) {
      if (i) out << ',';
      const auto &option = command->options[i];
      out << "{\"action\":" << int(option.action) << ",\"name\":" << json(option.name);
      if (option.value) out << ",\"value\":\"[redacted]\"";
      out << '}';
    }
    out << ']';
  }
  out << '}';
}
template<class Qualified, class WriteNames>
void oracleSynonymJson(std::ostream &out, const std::shared_ptr<const BasicOracleSynonym<Qualified>> &synonym,
                       WriteNames writeNames) {
  if (!synonym) return;
  out << ",\"oracleSynonym\":{\"action\":" << int(synonym->action) << ",\"name\":";
  writeNames(synonym->name);
  out << ",\"nameRange\":";
  range(out, synonym->nameOrigin);
  if (!synonym->target.empty()) {
    out << ",\"target\":";
    writeNames(synonym->target);
    out << ",\"targetRange\":";
    range(out, synonym->targetOrigin);
  }
  if (!synonym->databaseLink.empty()) {
    out << ",\"databaseLink\":";
    writeNames(synonym->databaseLink);
  }
  if (!synonym->newOwner.empty()) {
    out << ",\"newOwner\":";
    writeNames(synonym->newOwner);
  }
  out << ",\"sharing\":" << int(synonym->sharing);
  if (synonym->editionable) out << ",\"editionable\":" << (*synonym->editionable ? "true" : "false");
  out << ",\"public\":" << (synonym->publicSynonym ? "true" : "false")
      << ",\"replace\":" << (synonym->replace ? "true" : "false")
      << ",\"guarded\":" << (synonym->guarded ? "true" : "false")
      << ",\"force\":" << (synonym->force ? "true" : "false") << '}';
}
template<class Link, class WriteName, class WriteNames>
void oracleDatabaseLinkJson(std::ostream &out, const std::shared_ptr<const Link> &link,
                            WriteName writeName, WriteNames writeNames) {
  if (!link) return;
  out << ",\"oracleDatabaseLink\":{\"action\":" << int(link->action)
      << ",\"name\":" << json(link->name) << ",\"mode\":" << int(link->mode)
      << ",\"shared\":" << (link->shared ? "true" : "false")
      << ",\"public\":" << (link->publicLink ? "true" : "false")
      << ",\"guarded\":" << (link->guarded ? "true" : "false") << ",\"nameRange\":";
  range(out, link->nameOrigin);
  const auto identity = [&](const char *key, const auto &value) {
    if (!value) return;
    out << ',' << json(key) << ":{";
    if (value->password) {
      out << "\"user\":";
      writeName(value->user);
      out << ",\"password\":\"[redacted]\"";
    } else {
      out << "\"credential\":";
      writeNames(value->credential);
    }
    out << '}';
  };
  identity("connection", link->connection);
  identity("authentication", link->authentication);
  if (link->service) out << ",\"service\":\"[redacted]\"";
  if (link->edbConnector)
    out << ",\"edbConnector\":" << json(*link->edbConnector == EdbDatabaseLinkConnector::Oci ? "oci" : "postgres_fdw");
  if (link->edbOwner) {
    out << ",\"edbOwner\":{\"kind\":" << int(link->edbOwner->kind) << ",\"range\":";
    range(out, link->edbOwner->origin);
    if (link->edbOwner->name) {
      out << ",\"name\":";
      writeName(*link->edbOwner->name);
    }
    out << '}';
  }
  out << '}';
}
template<class Name, class WriteName>
void oracleStorageJson(std::ostream &out, const std::shared_ptr<const BasicOracleStorage<Name>> &storage,
                       WriteName writeName) {
  if (!storage) return;
  out << ",\"oracleStorage\":{\"action\":" << int(storage->action) << ",\"kind\":" << int(storage->kind)
      << ",\"extents\":" << int(storage->extents) << ",\"state\":" << int(storage->state) << ",\"range\":";
  range(out, storage->origin);
  const auto flag = [&](std::string_view key, std::optional<bool> value) {
    if (value) out << ',' << json(key) << ':' << (*value ? "true" : "false");
  };
  const auto named = [&](std::string_view key, const auto &value) {
    if (!value) return;
    out << ',' << json(key) << ':';
    writeName(*value);
  };
  const auto size = [&](std::string_view key, const std::optional<OracleStorageSize> &value) {
    if (value) out << ',' << json(key) << ":{\"written\":" << json(oracleStorageSizeText(*value))
                   << ",\"bytes\":" << value->bytes() << '}';
  };
  const auto automatic = [&](const std::optional<OracleFileAutoextend> &setting) {
    if (!setting) return;
    out << ",\"autoextend\":{\"enabled\":" << (setting->enabled ? "true" : "false");
    if (setting->unlimited) flag("unlimited", true);
    size("next", setting->next);
    size("maximum", setting->maximum);
    out << '}';
  };
  named("name", storage->name);
  named("rename", storage->rename);
  named("group", storage->group);
  flag("guarded", storage->guarded);
  flag("bigfile", storage->bigfile);
  flag("tempfile", storage->tempfile || storage->kind == OracleStorageKind::Temporary);
  flag("logging", storage->logging);
  flag("forceLogging", storage->forceLogging);
  flag("segmentAuto", storage->segmentAuto);
  flag("flashback", storage->flashback);
  flag("retention", storage->retention);
  flag("clearGroup", storage->clearGroup);
  flag("includingContents", storage->includingContents);
  flag("removeFiles", storage->removeFiles);
  flag("cascadeConstraints", storage->cascadeConstraints);
  size("size", storage->size);
  size("blockSize", storage->blockSize);
  size("minimumExtent", storage->minimumExtent);
  size("uniformSize", storage->uniformSize);
  automatic(storage->autoextend);
  if (storage->reference) {
    out << ",\"reference\":";
    if (const auto *path = std::get_if<std::string>(&*storage->reference)) out << json(*path);
    else out << std::get<std::uint64_t>(*storage->reference);
  }
  if (!storage->files.empty()) {
    out << ",\"files\":[";
    bool first = true;
    for (const auto &file : storage->files) {
      if (!first) out << ',';
      first = false;
      out << "{\"reuse\":" << (file.reuse ? "true" : "false");
      if (file.name) out << ",\"name\":" << json(*file.name);
      size("size", file.size);
      automatic(file.autoextend);
      out << '}';
    }
    out << ']';
  }
  out << '}';
}
template <class Name, class Qualified, class WriteNames>
void oraclePrivilegeJson(std::ostream &out,
    const std::shared_ptr<const BasicOraclePrivilegeChange<Name, Qualified>> &grant, WriteNames writeNames) {
  if (!grant) return;
  out << ",\"oraclePrivilege\":{\"target\":";
  writeNames(grant->target);
  if (grant->targetKind) {
    const auto name = oraclePrivilegeTargetName(*grant->targetKind);
    out << ",\"targetKind\":" << json(name.empty() ? "OBJECT" : name) << ",\"targetRange\":";
    range(out, grant->targetOrigin);
  }
  out << ",\"delegation\":" << json(oraclePrivilegeDelegationName(grant->delegation))
      << ",\"container\":" << int(grant->container) << ",\"hierarchy\":" << (grant->hierarchy ? "true" : "false")
      << ",\"cascadeConstraints\":" << (grant->cascadeConstraints ? "true" : "false")
      << ",\"force\":" << (grant->force ? "true" : "false") << ",\"items\":[";
  bool comma = false;
  for (const auto &item : grant->items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"range\":";
    range(out, item.origin);
    if (item.role) {
      out << ",\"role\":";
      writeNames(Qualified{*item.role});
    } else out << ",\"privilege\":" << json(item.keyword);
    out << ",\"columns\":";
    writeNames(item.columns);
    out << '}';
  }
  out << "],\"grantees\":[";
  comma = false;
  for (const auto &grantee : grant->grantees) {
    if (comma) out << ',';
    comma = true;
    out << "{\"range\":";
    range(out, grantee.origin);
    if (grantee.name) {
      out << ",\"name\":";
      writeNames(Qualified{*grantee.name});
    } else out << ",\"public\":true";
    out << '}';
  }
  out << "]}";
}
template<class Spec, class WriteName, class WriteQualified>
void mysqlHandlerJson(std::ostream &out, const std::shared_ptr<const Spec> &command,
                      WriteName writeName, WriteQualified writeQualified) {
  if (!command) return;
  out << ",\"mysqlHandler\":{\"action\":" << json(command->action == MySqlHandlerAction::Open ? "open"
      : command->action == MySqlHandlerAction::Read ? "read" : "close") << ",\"name\":";
  writeQualified(command->name);
  if (command->alias) {
    out << ",\"alias\":";
    writeName(*command->alias);
  }
  if (command->action == MySqlHandlerAction::Read) {
    if (command->index) {
      out << ",\"index\":";
      writeName(*command->index);
    }
    out << ",\"access\":" << json(mysqlHandlerAccess(command->access));
  }
  out << '}';
}

template <class Stmt, class WriteName, class WritePart, class WriteNames, class WritePubFilter>
void emitAdminObjects(std::ostream &out, const Compilation &c, const Stmt &s,
                      bool includeSessionTarget,
                      WriteName writeName, WritePart writePart, WriteNames writeNames,
                      WritePubFilter writePubFilter,
                      const std::function<void()> &onPgExtAndPriv) {
  if (s.vitessVSchema) vitessVSchemaJson(out, *s.vitessVSchema, writePart, writeNames);
  if (includeSessionTarget) {
    if constexpr (std::is_same_v<Stmt, ModelStatement>) {
      if (s.context.vitessTarget) vitessTargetJson(out, *s.context.vitessTarget, "vitessSessionTarget");
    }
  }
  if (s.vitessShow) vitessShowJson(out, *s.vitessShow, writeNames);
  if (s.vitessExplain) vitessExplainJson(out, *s.vitessExplain, s.source);
  if (s.vitessSequence) vitessSequenceJson(out, *s.vitessSequence);
  if (s.vitessRows) out << ",\"vitessRows\":" << s.vitessRows;
  postgresRuntimeSettingJson(out, s.postgresRuntimeSetting.get());
  postgresRoleJson(out, s.postgresRole, writePart);
  postgresEventTriggerJson(out, s.postgresEventTrigger, writeName, writeNames);
  postgresForeignDataJson(out, s.postgresForeignData, writeName, writeNames);
  oracleSynonymJson(out, s.oracleSynonym, writeNames);
  oracleDatabaseLinkJson(out, s.oracleDatabaseLink, writeName, writeNames);
  oracleStorageJson(out, s.oracleStorage, writeName);
  postgresNotificationJson(out, s.postgresNotification, writePart);
  postgresReindexJson(out, s.postgresReindex, writeNames);
  postgresClusterJson(out, s.postgresCluster, writeNames);
  spannerStreamJson(out, s.spannerChangeStream, writeNames);
  postgresPublicationJson(out, s.postgresPublication, writeNames, writePubFilter);
  postgresSubscriptionJson(out, s.postgresSubscription, writeNames);
  postgresRepackJson(out, s.postgresRepack, writeNames);
  postgresWalWaitJson(out, s.postgresWalWait);
  onPgExtAndPriv();
  mySqlPrivilegeJson(out, s.mySqlPrivilege, writeNames);
  mySqlAccountManagementJson(out, s.mySqlAccount);
  mySqlReplicationJson(out, s.mySqlReplication);
  sqlServerPermissionJson(out, s.sqlServerPermission, writeNames);
  sqlServerSetJson(out, s.sqlServerSet);
  oraclePrivilegeJson(out, s.oraclePrivilege, writeNames);
}

template <class Stmt, class WriteName, class WriteSingleName, class WriteNames, class WriteStatAlias, class WriteOptAlias>
void emitMiscObjects(std::ostream &out, const Compilation &c, const Stmt &s,
                     WriteName writeName, WriteSingleName writeSingleName,
                     WriteNames writeNames, WriteStatAlias writeStatAlias, WriteOptAlias writeOptAlias) {
  preparedJson(out, c, s.prepared, s.source, writeSingleName);
  roleJson(out, s.role);
  pragmaJson(out, s.pragma, writeNames);
  sqliteMaintenanceJson(out, s.sqliteMaintenance, writeNames);
  sqlServerPartitionDdlJson(out, c, s.sqlServerPartitionDdl, writeName);
  sqlServerStatisticsJson(out, s.sqlServerUpdateStatistics, writeNames);
  sqlServerStatisticsDdlJson(out, s.sqlServerCreateStatistics, s.sqlServerDropStatistics, writeNames, writeStatAlias);
  postgresStatisticsJson(out, s.postgresStatistics, writeNames, writeOptAlias);
  rowPolicyJson(out, s.rowPolicy, s.where, writeName);
  tableLockJson(out, s.tableLock, writeNames, writeName);
  mysqlHandlerJson(out, s.mysqlHandler, writeName, writeNames);
  vacuumJson(out, s.vacuum, s.kind == StatementKind::PostgresAnalyze, writeNames);
  triggerJson(out, s.trigger, writeNames);
  packageJson(out, c, s.package, writeNames);
  copyJson(out, s.copy, writeNames);
}
} // namespace

void dumpTransactionJson(std::ostream &out, const Compilation &c, const Statement &s) {
  transactionJson(out, s.transaction, [&](const auto &n) { names(out, c, {n}); },
      [&](const auto &name) { names(out, c, name); });
}
void dumpTransactionJson(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  transactionJson(out, m.transaction, [&](const auto &n) { out << json(n); },
      [&](const auto &name) { strings(out, name); });
}
void dumpStatementAdminObjects(std::ostream &out, const Compilation &c, const Statement &s,
                               const std::function<void()> &onPgExtAndPriv) {
  emitAdminObjects(out, c, s, false,
      [&](const auto &n) { out << json(model_detail::syntaxIdent(c, n.identifier)); },
      [&](const auto &n) { namePartJson(out, c, n); },
      [&](const std::vector<NamePart> &n) { names(out, c, n); },
      [&](ExprId filter) { out << ",\"filterExpression\":" << filter; },
      onPgExtAndPriv);
}
void dumpStatementAdminObjects(std::ostream &out, const Compilation &c, const ModelStatement &m,
                               const std::function<void()> &onPgExtAndPriv) {
  emitAdminObjects(out, c, m, true,
      [&](const auto &n) { out << json(n); },
      [&](const auto &n) { out << json(n); },
      [&](const std::vector<std::string> &n) { strings(out, n); },
      [&](const ModelPgPublicationPredicate &f) {
        out << ",\"filterScope\":" << f.scope << ",\"filterExpression\":" << f.expression;
      },
      onPgExtAndPriv);
}
void dumpStatementMiscObjects(std::ostream &out, const Compilation &c, const Statement &s) {
  emitMiscObjects(out, c, s,
      [&](const auto &n) { out << json(model_detail::syntaxIdent(c, n.identifier)); },
      [&](const auto &n) { names(out, c, {n}); },
      [&](const std::vector<NamePart> &n) { names(out, c, n); },
      [&](const NamePart &n) { alias(out, c, n); },
      [&](const auto &n) { alias(out, c, n); });
  fabricCopyJson(out, s.ext<BasicFabricCopy<NamePart>>(),
      [&](const NamePart &n) { out << json(model_detail::syntaxIdent(c, n.identifier)); });
  sqlServerBulkInsertJson(out, s.sqlServerBulkInsert,
      [&](const NamePart &n) { out << json(model_detail::syntaxIdent(c, n.identifier)); });
  dumpDialectAstStatements(out, c, s);
}
void dumpStatementMiscObjects(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  emitMiscObjects(out, c, m,
      [&](const auto &n) { out << json(n); },
      [&](const auto &n) { out << json(n); },
      [&](const std::vector<std::string> &n) { strings(out, n); },
      [&](const std::string &n) { out << json(n); },
      [&](const auto &n) { out << (n ? json(*n) : "null"); });
  fabricCopyJson(out, m.ext<BasicFabricCopy<std::string>>(),
      [&](const std::string &n) { out << json(n); });
  sqlServerBulkInsertJson(out, m.sqlServerBulkInsert,
      [&](const std::string &n) { out << json(n); });
  dumpDialectAstStatements(out, c, m);
}

} // namespace quesail::sql::compiler::dump_detail
