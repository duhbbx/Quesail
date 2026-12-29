#include "dump_internal.hpp"
#include <functional>

namespace quesail::sql::compiler::dump_detail {
void dumpTransactionJson(std::ostream &, const Compilation &, const ModelStatement &);
void dumpStatementAdminObjects(std::ostream &, const Compilation &, const ModelStatement &, const std::function<void()> &);
void dumpStatementMiscObjects(std::ostream &, const Compilation &, const ModelStatement &);
namespace {
template <class Opt>
void nativeUpsertJson(std::ostream &out, const Opt &upsert) {
  if (!upsert) return;
  const char *mode = "";
  switch (upsert->mode) {
  case NativeUpsertMode::Hana: mode = "hana"; break;
  case NativeUpsertMode::HanaPrimaryKey: mode = "hana-primary-key"; break;
  case NativeUpsertMode::HanaPredicate: mode = "hana-predicate"; break;
  case NativeUpsertMode::Phoenix: mode = "phoenix"; break;
  case NativeUpsertMode::YdbUpsert: mode = "ydb-upsert"; break;
  case NativeUpsertMode::YdbReplace: mode = "ydb-replace"; break;
  }
  out << ",\"nativeUpsert\":{\"mode\":" << json(mode) << ",\"range\":";
  range(out, upsert->origin);
  if (upsert->partition) out << ",\"partition\":" << *upsert->partition;
  out << '}';
}
template<class QName, class TargetWriter>
void olapRefreshJson(std::ostream &out, const BasicOlapRefresh<QName> &refresh, TargetWriter writeTarget) {
  out << ",\"olapRefresh\":{\"object\":" << json(olapRefreshObjectName(refresh.kind)) << ",\"target\":";
  writeTarget(refresh.target);
  out << ",\"range\":";
  range(out, refresh.origin);
  if (refresh.invalidCache) {
    out << ",\"invalidCache\":" << (*refresh.invalidCache ? "true" : "false") << ",\"policyRange\":";
    range(out, refresh.policyRange);
  }
  out << ",\"partitions\":[";
  bool comma = false;
  for (const auto &partition : refresh.partitions) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(partition.value) << ",\"range\":";
    range(out, partition.origin);
    out << '}';
  }
  out << "]}";
}
template<class Policy, class NameWriter>
void dorisIndexPolicyJson(std::ostream &out, const Policy &policy, NameWriter writeName,
                          const std::vector<DorisPolicyReference> *references = nullptr) {
  out << ",\"dorisIndexPolicy\":{\"component\":" << json(detail::dorisPolicyKeyword(policy.listing))
      << ",\"guarded\":" << (policy.guarded ? "true" : "false") << ",\"name\":";
  writeName(policy.name);
  out << ",\"range\":";
  range(out, policy.origin);
  out << ",\"kindRange\":";
  range(out, policy.kindRange);
  out << ",\"nameRange\":";
  range(out, policy.nameRange);
  if (!policy.properties.empty()) {
    out << ",\"propertiesRange\":";
    range(out, policy.propertiesRange);
    out << ",\"properties\":[";
    for (std::size_t i = 0; i < policy.properties.size(); ++i) {
      if (i) out << ',';
      out << "{\"key\":" << json(policy.properties[i].first) << ",\"value\":" << json(policy.properties[i].second);
      if (i < policy.propertyRanges.size()) {
        out << ",\"range\":";
        range(out, policy.propertyRanges[i]);
      }
      out << '}';
    }
    out << ']';
  }
  if (references && !references->empty()) {
    out << ",\"references\":[";
    bool comma = false;
    for (const auto &ref : *references) {
      if (comma) out << ',';
      comma = true;
      out << "{\"component\":" << json(detail::dorisPolicyKeyword(ref.listing))
          << ",\"name\":" << json(ref.name) << ",\"range\":";
      range(out, ref.origin);
      out << '}';
    }
    out << ']';
  }
  out << '}';
}
template<class Build, class TableWriter, class IndexWriter>
void dorisIndexBuildJson(std::ostream &out, const Build &build, TableWriter writeTable,
                         IndexWriter writeIndex, const std::vector<std::string> *knownKeys = nullptr) {
  out << ",\"dorisIndexBuild\":{\"table\":";
  writeTable(build.table);
  out << ",\"range\":";
  range(out, build.origin);
  out << ",\"tableRange\":";
  range(out, build.tableRange);
  if (build.index) {
    out << ",\"index\":";
    writeIndex(*build.index);
    out << ",\"indexRange\":";
    range(out, build.indexRange);
  }
  if (knownKeys && !knownKeys->empty()) {
    out << ",\"keyColumns\":";
    strings(out, *knownKeys);
  }
  if (!build.partitions.empty() || !build.jobs.empty()) {
    out << ",\"selectorRange\":";
    range(out, build.selectorRange);
  }
  out << ",\"temporary\":" << (build.temporary ? "true" : "false") << ",\"partitions\":[";
  for (std::size_t i = 0; i < build.partitions.size(); ++i) {
    if (i) out << ',';
    out << "{\"name\":" << json(build.partitions[i].value) << ",\"range\":";
    range(out, build.partitions[i].origin);
    out << '}';
  }
  out << "],\"jobs\":[";
  for (std::size_t i = 0; i < build.jobs.size(); ++i) {
    if (i) out << ',';
    // A job id may exceed the exact integer range of JSON viewer clients.
    out << "{\"id\":" << json(std::to_string(build.jobs[i].id)) << ",\"range\":";
    range(out, build.jobs[i].origin);
    out << '}';
  }
  out << "]}";
}
template<class Join, class Name>
void questDbTimeJoinJson(std::ostream &out, const Join &join, Name name) {
  if (!join) return;
  constexpr const char *kinds[]{"asof", "lt", "splice"};
  out << ",\"questDbTimeJoin\":{\"kind\":" << json(kinds[static_cast<std::size_t>(join->kind)])
      << ",\"range\":";
  range(out, join->origin);
  if (join->tolerance) {
    const auto &value = *join->tolerance;
    out << ",\"tolerance\":{\"amount\":" << value.amount
        << ",\"unit\":" << json(std::string(1, value.unit)) << ",\"range\":";
    range(out, value.origin);
    out << '}';
  }
  out << ",\"sameNameKeys\":[";
  bool comma = false;
  for (const auto &key : join->sameNameKeys) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(name(key.name)) << ",\"range\":";
    range(out, key.origin);
    out << '}';
  }
  out << "]}";
}
template<class Name, class WriteName>
void couchbaseBindingsJson(std::ostream &out, const std::vector<BasicCouchbaseBinding<Name>> &bindings,
                           WriteName writeName) {
  if (bindings.empty()) return;
  constexpr const char *kinds[]{"let", "groupKey", "groupRows", "letting", "iterationItem", "iterationPosition"};
  out << ",\"couchbaseBindings\":[";
  bool first = true;
  for (const auto &binding : bindings) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(binding.kind)]) << ",\"name\":";
    writeName(binding.name);
    if (binding.value) out << ",\"value\":" << binding.value;
    out << ",\"range\":";
    range(out, binding.origin);
    out << '}';
  }
  out << ']';
}
template <class Opt>
void damengCallJson(std::ostream &out, const Opt &call) {
  if (!call) return;
  out << ",\"damengCall\":{\"explicitCall\":" << (call->explicitCall ? "true" : "false")
      << ",\"parenthesized\":" << (call->parenthesized ? "true" : "false") << '}';
}
template <class Name, class Qualified, class WriteNames>
void postgresExtensionJson(std::ostream &out, const Compilation &compilation,
    const std::shared_ptr<const BasicPgExtension<Name, Qualified>> &edit, WriteNames writeNames) {
  if (!edit) return;
  out << ",\"postgresExtension\":{\"action\":" << json(postgresExtensionActionName(edit->action)) << ",\"names\":";
  writeNames(edit->names);
  out << ",\"hasExistenceGuard\":" << (edit->hasExistenceGuard ? "true" : "false")
      << ",\"cascade\":" << (edit->cascade ? "true" : "false")
      << ",\"dropBehavior\":" << int(edit->dropBehavior) << ",\"range\":";
  range(out, edit->origin);
  if (edit->schema) {
    out << ",\"schema\":";
    writeNames(Qualified{*edit->schema});
  }
  if (edit->version) out << ",\"version\":" << json(*edit->version);
  if (edit->member) {
    const auto &member = *edit->member;
    out << ",\"member\":{\"kind\":" << json(postgresExtensionMemberName(member.kind)) << ",\"name\":";
    writeNames(member.name);
    out << ",\"range\":";
    range(out, member.origin);
    if (member.accessMethod) {
      out << ",\"accessMethod\":";
      writeNames(Qualified{*member.accessMethod});
    }
    if (member.language) {
      out << ",\"language\":";
      writeNames(Qualified{*member.language});
    }
    if (member.sourceType) {
      out << ",\"sourceType\":";
      dumpTypeSpec(out, compilation, *member.sourceType);
    }
    if (member.targetType) {
      out << ",\"targetType\":";
      dumpTypeSpec(out, compilation, *member.targetType);
    }
    if (member.signature) {
      out << ",\"signature\":[";
      for (std::size_t i = 0; i < member.signature->arguments.size(); ++i) {
        if (i) out << ',';
        const auto &argument = member.signature->arguments[i];
        out << "{\"mode\":" << int(argument.mode);
        if (argument.name) {
          out << ",\"name\":";
          writeNames(Qualified{*argument.name});
        }
        out << ",\"type\":";
        dumpTypeSpec(out, compilation, argument.type);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << '}';
}
template <class Name, class Qualified, class WriteNames>
void postgresPrivilegeJson(std::ostream &out, const Compilation &compilation,
    const std::shared_ptr<const BasicPgPrivilegeChange<Name, Qualified>> &change, WriteNames writeNames) {
  if (!change) return;
  const auto principal = [&](const auto &role) {
    out << "{\"kind\":" << int(role.kind) << ",\"range\":";
    range(out, role.origin);
    if (role.name) {
      out << ",\"name\":";
      writeNames(Qualified{*role.name});
    }
    out << '}';
  };
  out << ",\"postgresPrivilege\":{\"allInSchema\":" << (change->allInSchema ? "true" : "false");
  if (change->objectKind) out << ",\"objectKind\":" << json(postgresPrivilegeObjectName(*change->objectKind));
  out << ",\"roles\":";
  writeNames(change->roles);
  out << ",\"privileges\":[";
  bool comma = false;
  for (const auto &privilege : change->privileges) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(postgresPrivilegeName(privilege.kind)) << ",\"columns\":";
    writeNames(privilege.columns);
    out << ",\"range\":";
    range(out, privilege.origin);
    out << '}';
  }
  out << "],\"targets\":[";
  comma = false;
  for (const auto &object : change->objects) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeNames(object.name);
    out << ",\"range\":";
    range(out, object.origin);
    if (object.oid) out << ",\"oid\":" << *object.oid;
    if (object.signature) {
      out << ",\"signature\":[";
      bool argumentComma = false;
      for (const auto &argument : object.signature->arguments) {
        if (argumentComma) out << ',';
        argumentComma = true;
        out << "{\"mode\":" << int(argument.mode);
        if (argument.name) {
          out << ",\"name\":";
          writeNames(Qualified{*argument.name});
        }
        out << ",\"type\":";
        dumpTypeSpec(out, compilation, argument.type);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"grantees\":[";
  comma = false;
  for (const auto &role : change->grantees) {
    if (comma) out << ',';
    comma = true;
    principal(role);
  }
  out << "],\"options\":[";
  comma = false;
  for (const auto &[option, enabled] : change->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(postgresPrivilegeOptionName(option)) << ",\"enabled\":" << (enabled ? "true" : "false") << '}';
  }
  out << "],\"behavior\":" << int(change->behavior);
  if (change->revokeOption) out << ",\"revokeOption\":" << json(postgresPrivilegeOptionName(*change->revokeOption));
  if (change->grantor) {
    out << ",\"grantor\":";
    principal(*change->grantor);
  }
  out << '}';
}
template<class Command, class WriteNames, class WriteName>
void db2iLabelJson(std::ostream &out, const Command &label, WriteNames names, WriteName name) {
  constexpr const char *styles[]{"object-text", "column-text", "column-heading"};
  out << ",\"db2iLabel\":{\"table\":";
  names(label.table);
  out << ",\"range\":";
  range(out, label.origin);
  out << ",\"entries\":[";
  for (std::size_t index = 0; index < label.entries.size(); ++index) {
    if (index) out << ',';
    const auto &entry = label.entries[index];
    out << "{\"style\":" << json(styles[static_cast<std::size_t>(entry.style)])
        << ",\"text\":" << json(entry.text);
    if (entry.column) {
      out << ",\"column\":";
      name(*entry.column);
      out << ",\"columnRange\":";
      range(out, entry.columnOrigin);
    }
    if (entry.resolvedColumn) {
      out << ",\"resolvedColumn\":";
      name(*entry.resolvedColumn);
    }
    out << ",\"textRange\":";
    range(out, entry.textOrigin);
    out << '}';
  }
  out << "]}";
}
template<class Opt, class WriteName>
void oracleRoutineAlterJson(std::ostream &out, const Opt &alter,
                           WriteName writeName) {
  if (!alter) return;
  out << ",\"oracleRoutineAlter\":{\"object\":" << json(oracleRoutineObjectName(alter->object))
      << ",\"name\":";
  writeName(alter->name);
  out << ",\"range\":";
  range(out, alter->nameOrigin);
  out << ",\"ifExists\":" << (alter->ifExists ? "true" : "false")
      << ",\"compile\":" << (alter->compile ? "true" : "false")
      << ",\"debug\":" << (alter->debug ? "true" : "false")
      << ",\"reuseSettings\":" << (alter->reuseSettings ? "true" : "false")
      << ",\"part\":" << json(oraclePackageCompilePartName(alter->part));
  if (alter->editionable) out << ",\"editionable\":" << (*alter->editionable ? "true" : "false");
  if (alter->triggerEnabled) out << ",\"triggerEnabled\":" << (*alter->triggerEnabled ? "true" : "false");
  out << ",\"settings\":";
  oracleSettingsJson(out, alter->settings);
  out << '}';
}
template<class Opt, class WriteName>
void sqlServerTriggerModeJson(std::ostream &out, const Opt &mode,
                              WriteName writeName) {
  if (!mode) return;
  out << ",\"sqlServerTriggerMode\":{\"enabled\":" << (mode->enabled ? "true" : "false")
      << ",\"scope\":" << json(mode->scope == SqlServerTriggerScope::Database ? "database" :
                                 mode->scope == SqlServerTriggerScope::Server ? "server" : "relation")
      << ",\"names\":[";
  bool comma = false;
  for (const auto &name : mode->names) {
    if (comma) out << ',';
    writeName(name);
    comma = true;
  }
  out << ']';
  if (!mode->relation.empty()) {
    out << ",\"relation\":";
    writeName(mode->relation);
  }
  out << '}';
}
template<class Opt, class WriteName>
void damengIdentityInsertJson(std::ostream &out, const Opt &spec,
                              WriteName writeName) {
  if (!spec) return;
  out << ",\"damengIdentityInsert\":{\"table\":";
  writeName(spec->table);
  out << ",\"enabled\":" << (spec->enabled ? "true" : "false")
      << ",\"replaceNull\":" << (spec->replaceNull ? "true" : "false")
      << ",\"range\":";
  range(out, spec->origin);
  out << "}";
}
template<class Name, class WriteName>
void athenaUnloadJson(std::ostream &out, const BasicAthenaUnload<Name> &unload, WriteName writeName) {
  out << ",\"athenaUnload\":{\"destination\":" << json(unload.destination) << ",\"destinationRange\":";
  range(out, unload.destinationOrigin);
  out << ",\"range\":";
  range(out, unload.origin);
  out << ",\"properties\":[";
  for (std::size_t i = 0; i < unload.properties.size(); ++i) {
    if (i) out << ',';
    const auto &property = unload.properties[i];
    out << "{\"name\":";
    writeName(property.name);
    out << ",\"value\":" << property.value << ",\"range\":";
    range(out, property.origin);
    out << '}';
  }
  out << "]}";
}
template<class Opt, class WriteName>
void trinoSessionJson(std::ostream &out, const Opt &spec, WriteName writeName) {
  if (!spec) return;
  out << ",\"trinoSession\":{\"action\":" << json(trinoSessionActionName(spec->action)) << ",\"name\":";
  writeName(spec->name);
  if (spec->value) out << ",\"value\":" << spec->value;
  if (!spec->path.empty()) {
    out << ",\"path\":[";
    for (std::size_t index = 0; index < spec->path.size(); ++index) {
      if (index) out << ',';
      writeName(spec->path[index]);
    }
    out << ']';
  }
  if (spec->action == TrinoSessionAction::SetRole) {
    out << ",\"role\":" << json(spec->role == TrinoRoleSelection::All ? "ALL" :
        spec->role == TrinoRoleSelection::None ? "NONE" : "NAMED");
    if (!spec->roleCatalog.empty()) {
      out << ",\"roleCatalog\":";
      writeName(spec->roleCatalog);
    }
  }
  out << ",\"origin\":";
  range(out, spec->origin);
  out << '}';
}
template<class Opt, class WriteName, class WriteTarget>
void inspectionJson(std::ostream &out, const Compilation &c, const Opt &inspection,
                    WriteName writeName, WriteTarget writeTarget) {
  out << ",\"inspection\":";
  if (!inspection) { out << "null"; return; }
  const auto &value = *inspection;
  out << "{\"kind\":" << json(inspectionKindName(value.kind))
      << ",\"object\":" << json(inspectionObjectName(value.object))
      << ",\"scope\":" << json(value.scope == InspectionScope::Global ? "global" :
                                  value.scope == InspectionScope::Session ? "session" : "default")
      << ",\"full\":" << (value.full ? "true" : "false")
      << ",\"extended\":" << (value.extended ? "true" : "false")
      << ",\"ifNotExists\":" << (value.ifNotExists ? "true" : "false")
      << ",\"pattern\":" << value.pattern << ",\"target\":";
  writeTarget(value.target);
  out << ",\"database\":";
  if (value.database) writeName(*value.database); else out << "null";
  out << ",\"column\":";
  if (value.column) writeName(*value.column); else out << "null";
  if (value.escape) out << ",\"escape\":" << value.escape;
  if (value.jobCount) out << ",\"jobCount\":" << *value.jobCount;
  if (value.catalog) { out << ",\"catalog\":"; writeName(*value.catalog); }
  if (value.catalogLiteral) out << ",\"catalogLiteral\":true";
  if (value.dorisFunction) {
    const auto &signature = *value.dorisFunction;
    out << ",\"functionSignature\":{\"scope\":" << json(dorisFunctionScopeName(signature.scope))
        << ",\"range\":";
    range(out, signature.origin);
    out << ",\"owner\":";
    writeTarget(signature.owner);
    out << ",\"arguments\":[";
    bool comma = false;
    for (const auto &argument : signature.arguments) {
      if (comma) out << ',';
      dumpTypeSpec(out, c, argument);
      comma = true;
    }
    out << "]}";
  }
  if (value.dorisBrief) {
    out << ",\"briefRange\":";
    range(out, *value.dorisBrief);
  }
  if (!value.dorisBaseTable.empty()) {
    out << ",\"baseTable\":";
    writeTarget(value.dorisBaseTable);
  }
  if (value.describeAll) out << ",\"describeAll\":true";
  if (value.pinotTableType)
    out << ",\"pinotTableType\":" << json(*value.pinotTableType == PinotTableType::Offline ? "OFFLINE" : "REALTIME");
  doltRevisionJson(out, value.doltRevision ? &*value.doltRevision : nullptr);
  if (const auto &diagnostics = value.diagnosticOptions) {
    out << ",\"diagnosticOptions\":{\"countOnly\":" << (diagnostics->countOnly ? "true" : "false");
    if (diagnostics->count) out << ",\"count\":" << *diagnostics->count;
    if (diagnostics->offset) out << ",\"offset\":" << *diagnostics->offset;
    out << '}';
  }
  if (value.legacyReplicationTerminology) out << ",\"legacyReplicationTerminology\":true";
  if (value.replicationChannel) out << ",\"replicationChannel\":" << json(*value.replicationChannel);
  out << '}';
}
template <class Arm, class Names, class Collation>
void conflictsJson(std::ostream &out, const std::vector<Arm> &arms, Names names, Collation collation) {
  auto write = [&](const Arm &arm) {
    out << "{\"action\":" << int(arm.action) << ",\"targets\":[";
    for (std::size_t i = 0; i < arm.targets.size(); ++i) {
      if (i) out << ',';
      out << arm.targets[i].expression;
    }
    out << ']';
    names(arm);
    out << ",\"targetWhere\":" << arm.targetWhere << ",\"where\":" << arm.where
        << ",\"assignments\":";
    assignments(out, arm.assignments);
    if (arm.selectLock)
      out << ",\"selectLock\":" << json(rowLockStrengthName(*arm.selectLock));
    if (std::any_of(arm.targets.begin(), arm.targets.end(), [](const auto &target) {
          return !target.collation.empty() || target.sort != ConflictSort::Unspecified ||
              target.parenthesized || !target.operatorClass.empty();
        })) {
      out << ",\"targetModifiers\":[";
      for (std::size_t i = 0; i < arm.targets.size(); ++i) {
        if (i) out << ',';
        const auto &target = arm.targets[i];
        out << "{\"collation\":";
        collation(target.collation);
        out << ",\"sort\":" << int(target.sort) << ",\"parenthesized\":" << (target.parenthesized ? "true" : "false");
        if (!target.operatorClass.empty()) {
          out << ",\"operatorClass\":";
          collation(target.operatorClass);
          out << ",\"operatorClassOptions\":[";
          for (std::size_t n = 0; n < target.operatorClassOptions.size(); ++n) {
            if (n) out << ',';
            const auto &option = target.operatorClassOptions[n];
            out << "{\"name\":";
            collation(option.name);
            out << ",\"kind\":" << int(option.argument.kind) << ",\"argument\":" << json(option.argument.value) << '}';
          }
          out << ']';
        }
        out << '}';
      }
      out << ']';
    }
    out << '}';
  };
  // Keep the existing single-arm export for readers of IR version 1.
  out << ",\"conflict\":";
  if (arms.empty()) write(Arm{});
  else write(arms.front());
  if (arms.size() <= 1) return;
  out << ",\"conflicts\":[";
  for (std::size_t i = 0; i < arms.size(); ++i) {
    if (i) out << ',';
    write(arms[i]);
  }
  out << ']';
}
template <class Opt, class WriteName>
void postgresReturningJson(std::ostream &out, const Opt &output,
                           WriteName writeName) {
  if (!output) return;
  out << ",\"postgresReturning\":{\"aliases\":[";
  for (std::size_t i = 0; i < output->aliases.size(); ++i) {
    if (i) out << ',';
    const auto &alias = output->aliases[i];
    out << "{\"version\":" << json(alias.version == DmlRowVersion::Old ? "old" : "new") << ",\"name\":";
    writeName(alias.name);
    out << '}';
  }
  out << "],\"origin\":";
  range(out, output->origin);
  out << '}';
}
template <class Opt, class Table>
void oracleErrorLoggingJson(std::ostream &out, const Opt &log,
                            Table table) {
  if (!log) return;
  out << ",\"oracleErrorLogging\":{\"range\":";
  range(out, log->origin);
  if (!log->table.empty()) {
    out << ",\"table\":";
    table(log->table);
    out << ",\"tableRange\":";
    range(out, log->tableOrigin);
  }
  if (log->tag) out << ",\"tag\":" << log->tag;
  if (log->unlimited) out << ",\"rejectLimit\":\"UNLIMITED\"";
  else if (log->rejectLimit) out << ",\"rejectLimit\":" << *log->rejectLimit;
  out << '}';
}
template <class Branch, class Columns>
void mergeJson(std::ostream &out, ExprId on, RelationId source,
               const std::vector<Branch> &clauses,
               const std::optional<SourceRange> &db2ElseIgnore, Columns columns) {
  out << ",\"merge\":{\"on\":" << on << ",\"source\":" << source;
  if (db2ElseIgnore) {
    out << ",\"db2ElseIgnore\":";
    range(out, *db2ElseIgnore);
  }
  out << ",\"clauses\":[";
  for (std::size_t i = 0; i < clauses.size(); ++i) {
    if (i)
      out << ',';
    const auto &clause = clauses[i];
    out << "{\"match\":"
        << json(clause.match == MergeMatch::Matched ? "matched"
                : clause.match == MergeMatch::NotMatchedTarget
                    ? "notMatchedTarget"
                    : "notMatchedSource")
        << ",\"action\":"
        << json(clause.action == MergeAction::Update   ? "update"
                : clause.action == MergeAction::Delete ? "delete"
                : clause.action == MergeAction::Insert ? "insert"
                : clause.action == MergeAction::Signal ? "signal"
                                                       : "nothing")
        << ",\"condition\":" << clause.condition
        << ",\"deleteAfterUpdateWhere\":" << clause.deleteWhere
        << ",\"defaultValues\":" << (clause.defaultValues ? "true" : "false")
        << ",\"origin\":";
    range(out, clause.origin);
    db2BusinessPortionJson(out, clause.db2BusinessPortion ? &*clause.db2BusinessPortion : nullptr);
    if (clause.db2Signal) {
      out << ",\"db2Signal\":{\"sqlState\":" << json(clause.db2Signal->sqlState)
          << ",\"stateOrigin\":";
      range(out, clause.db2Signal->stateOrigin);
      out << ",\"message\":" << clause.db2Signal->message << '}';
    }
    if (clause.identityOverride != IdentityOverride::None)
      out << ",\"identityOverride\":" << json(clause.identityOverride == IdentityOverride::System ? "system" : "user");
    out << ",\"columns\":";
    columns(clause.columns);
    out << ",\"values\":";
    numbers(out, clause.values);
    out << ",\"assignments\":";
    assignments(out, clause.assignments);
    out << '}';
  }
  out << "]}";
}
template <class Opt>
void sqlServerExecuteJson(std::ostream &out, const Compilation &c,
                          const Opt &execute) {
  if (!execute) return;
  out << ",\"sqlServerExecute\":{\"returnStatus\":" << execute->returnStatus
      << ",\"moduleVariable\":" << execute->moduleVariable
      << ",\"recompile\":" << (execute->recompile ? "true" : "false")
      << ",\"resultSets\":" << static_cast<int>(execute->resultSets);
  if (const auto &setting = execute->babelfishRowversion) {
    const auto mode = setting->mode == BabelfishRowversionMode::Strict ? "strict"
                    : setting->mode == BabelfishRowversionMode::Ignore ? "ignore" : "unknown";
    out << ",\"babelfishRowversion\":{\"mode\":" << json(mode)
        << ",\"server\":" << (setting->serverScope ? "true" : "false") << ",\"range\":";
    range(out, setting->origin);
    out << '}';
  }
  if (const auto &sets = execute->resultDefinitions) {
    out << ",\"resultDefinitions\":[";
    for (std::size_t i = 0; i < sets->size(); ++i) {
      if (i) out << ',';
      const auto &definition = sets->at(i);
      out << "{\"range\":";
      range(out, definition.origin);
      if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
        out << ",\"columns\":[";
        for (std::size_t j = 0; j < columns->size(); ++j) {
          if (j) out << ',';
          const auto &column = columns->at(j);
          out << "{\"name\":" << json(column.name) << ",\"type\":";
          dumpTypeSpec(out, c, column.type);
          if (column.collation) out << ",\"collation\":" << json(*column.collation);
          if (column.nullable) out << ",\"nullable\":" << (*column.nullable ? "true" : "false");
          out << '}';
        }
        out << ']';
      } else if (const auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
        out << (reference->kind == SqlServerResultReference::Kind::Object ? ",\"object\":" : ",\"tableType\":");
        strings(out, reference->name);
      } else {
        out << ",\"xml\":true";
      }
      out << '}';
    }
    out << ']';
  }
  if (execute->dynamic) {
    const auto &dynamic = *execute->dynamic;
    out << ",\"dynamic\":{\"command\":";
    numbers(out, dynamic.command);
    out << ",\"principalKind\":" << int(dynamic.principalKind)
        << ",\"principal\":" << dynamic.principal;
    if (dynamic.linkedServer) {
      out << ",\"linkedServer\":";
      out << json(*dynamic.linkedServer);
    }
    out << '}';
  }
  if (const auto &system = execute->spExecuteSql) {
    out << ",\"spExecuteSql\":{\"statement\":" << system->statement
        << ",\"declarations\":" << system->declarations
        << ",\"parametersKnown\":" << (system->parametersKnown ? "true" : "false")
        << ",\"parameters\":[";
    bool comma = false;
    for (const auto &parameter : system->parameters) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":" << json(parameter.name) << ",\"type\":" << json(parameter.typeName)
          << ",\"output\":" << (parameter.output ? "true" : "false")
          << ",\"readOnly\":" << (parameter.readOnly ? "true" : "false")
          << ",\"hasDefault\":" << (parameter.hasDefault ? "true" : "false") << '}';
    }
    out << ']';
    if (!system->bindings.empty()) {
      out << ",\"bindings\":[";
      for (std::size_t i = 0; i < system->bindings.size(); ++i) {
        if (i) out << ',';
        const auto &binding = system->bindings[i];
        out << "{\"parameter\":" << binding.parameter << ",\"value\":" << binding.value
            << ",\"output\":" << (binding.output ? "true" : "false") << '}';
      }
      out << ']';
    }
    out << '}';
  }
  if (const auto &batch = execute->embeddedBatch) {
    out << ",\"embeddedBatch\":{\"resultCountKnown\":" << (batch->resultCountKnown ? "true" : "false")
        << ",\"resultSets\":[";
    for (std::size_t i = 0; i < batch->resultSets.size(); ++i) {
      if (i) out << ',';
      const auto &set = *batch->resultSets[i];
      out << "{\"arityKnown\":" << (set.arityKnown ? "true" : "false") << ",\"columns\":[";
      for (std::size_t j = 0; j < set.columns.size(); ++j) {
        if (j) out << ',';
        const auto &column = set.columns[j];
        out << "{\"name\":" << json(column.name) << ",\"valueType\":" << static_cast<int>(column.type);
        if (column.sqlType) {
          out << ",\"type\":";
          sqlTypeJson(out, *column.sqlType);
        }
        out << '}';
      }
      out << "]}";
    }
    out << "],\"advisories\":[";
    for (std::size_t i = 0; i < batch->advisories.size(); ++i) {
      if (i) out << ',';
      const auto &advisory = batch->advisories[i];
      out << "{\"message\":" << json(advisory.message) << ",\"range\":";
      range(out, advisory.range);
      out << '}';
    }
    out << "]}";
  }
  out << '}';
}
template <class Opt>
void synapseCompatibilityJson(std::ostream &out, const Opt &setting) {
  if (!setting) return;
  out << ",\"synapseCompatibility\":{\"level\":" << setting->level << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
template <class Opt, class Print>
void drillCommandJson(std::ostream &out, const Opt &command, Print writeNames) {
  if (!command) return;
  constexpr const char *kinds[]{"use", "show-files", "show-tables", "show-schemas", "quoting"};
  out << ",\"drillCommand\":{\"kind\":" << json(kinds[static_cast<std::size_t>(command->kind)])
      << ",\"workspace\":";
  writeNames(command->workspace);
  if (command->pattern) out << ",\"pattern\":" << json(*command->pattern);
  if (const auto &quoting = command->quoting) {
    out << ",\"quoting\":{\"scope\":" << json(quoting->system ? "system" : "session")
        << ",\"mode\":";
    if (quoting->value) out << json(drillQuoteName(*quoting->value));
    else out << "null";
    out << '}';
  }
  out << ",\"range\":";
  range(out, command->origin);
  out << '}';
}
template <class Opt>
void ydbDeclarationJson(std::ostream &out, const Compilation &c,
                        const Opt &declaration) {
  if (!declaration) return;
  out << ",\"ydbDeclaration\":{\"name\":" << json(declaration->name) << ",\"type\":";
  dumpTypeSpec(out, c, declaration->type);
  out << ",\"optional\":" << (declaration->optional ? "true" : "false");
  out << ",\"nameRange\":";
  range(out, declaration->nameOrigin);
  out << '}';
}
template<class Statement, class Name>
void sqlServerScalarsJson(std::ostream &out, const Compilation &c, const Statement &statement, Name name) {
  if (statement.ext().sqlServerScalarDeclarations) {
    out << ",\"sqlServerScalarDeclarations\":[";
    for (std::size_t i = 0; i < statement.ext().sqlServerScalarDeclarations->size(); ++i) {
      if (i) out << ',';
      const auto &declaration = (*statement.ext().sqlServerScalarDeclarations)[i];
      const auto &variable = name(declaration);
      out << "{\"name\":" << json(variable.name) << ",\"range\":";
      range(out, variable.origin);
      out << ",\"type\":";
      dumpTypeSpec(out, c, declaration.type);
      out << ",\"initializer\":" << statement.arguments[i] << '}';
    }
    out << ']';
  }
  if (statement.ext().sqlServerScalarAssignment)
    sqlServerAssignmentJson(out, *statement.ext().sqlServerScalarAssignment, statement.arguments.front());
}
template<class Name, class QName, class WriteName, class WriteQualified>
void sqlServerCursorJson(std::ostream &out, const BasicSqlServerCursor<Name, QName> &cursor,
                         QueryId source, WriteName writeName, WriteQualified writeQualified) {
  out << ",\"sqlServerCursor\":{\"action\":" << static_cast<int>(cursor.action)
      << ",\"reference\":" << static_cast<int>(cursor.reference) << ",\"name\":";
  writeName(cursor.name);
  out << ",\"scope\":" << static_cast<int>(cursor.scope) << ",\"scroll\":" << static_cast<int>(cursor.scroll)
      << ",\"storage\":" << static_cast<int>(cursor.storage) << ",\"access\":" << static_cast<int>(cursor.access)
      << ",\"tail\":" << static_cast<int>(cursor.tail) << ",\"query\":" << source;
  if (cursor.insensitive) out << ",\"insensitive\":true";
  if (cursor.isoScroll) out << ",\"isoScroll\":true";
  if (cursor.typeWarning) out << ",\"typeWarning\":true";
  if (cursor.fetch) out << ",\"direction\":" << json(pgCursorDirectionName(*cursor.fetch));
  if (cursor.offset) out << ",\"offset\":" << *cursor.offset;
  if (cursor.offsetVariable) {
    out << ",\"offsetVariable\":";
    writeName(*cursor.offsetVariable);
  }
  const auto nameList = [&](const char *field, const std::vector<Name> &list) {
    if (list.empty()) return;
    out << ',' << json(field) << ":[";
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (i) out << ',';
      writeName(list[i]);
    }
    out << ']';
  };
  nameList("destinations", cursor.destinations);
  if (!cursor.updateColumns.empty()) {
    out << ",\"updateColumns\":[";
    for (std::size_t i = 0; i < cursor.updateColumns.size(); ++i) {
      if (i) out << ',';
      writeQualified(cursor.updateColumns[i]);
    }
    out << ']';
  }
  out << '}';
}
template<class Name, class WriteName>
void postgresCursorJson(std::ostream &out, const std::shared_ptr<const BasicPgCursor<Name>> &cursor,
                        QueryId query, WriteName writeName) {
  if (!cursor) return;
  out << ",\"postgresCursor\":{\"action\":" << int(cursor->action) << ",\"name\":";
  if (cursor->action == PgCursorAction::Close && cursor->all) out << "null";
  else writeName(cursor->name);
  if (query) out << ",\"query\":" << query;
  if (cursor->hold) out << ",\"hold\":" << (*cursor->hold ? "true" : "false");
  if (cursor->count) out << ",\"count\":" << *cursor->count;
  out << ",\"scroll\":" << int(cursor->scroll)
      << ",\"sensitivity\":" << int(cursor->sensitivity)
      << ",\"direction\":" << json(pgCursorDirectionName(cursor->direction))
      << ",\"binary\":" << (cursor->binary ? "true" : "false")
      << ",\"all\":" << (cursor->all ? "true" : "false") << '}';
}
} // namespace

void modelDml(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  if (m.ext().couchbaseInsert) couchbaseInsertJson(out, *m.ext().couchbaseInsert);
  couchbaseUpdateJson(out, m.ext().couchbaseUpdates);
  couchbaseProjectionJson(out, m.ext().couchbaseReturning, "couchbaseReturning");
  if (m.ext().firebirdUpsert) {
    out << ",\"firebirdUpsert\":{\"matching\":";
    strings(out, m.ext().firebirdUpsert->matching);
    out << ",\"range\":";
    range(out, m.ext().firebirdUpsert->origin);
    out << '}';
  }
  if (m.ext().firebirdReturning) {
    out << ",\"firebirdReturning\":";
    range(out, *m.ext().firebirdReturning);
  }
  if (m.ext().h2Replace) { out << ",\"h2Replace\":"; range(out, *m.ext().h2Replace); }
  if (m.ext().h2MergeKeys) {
    out << ",\"h2MergeKeys\":";
    strings(out, *m.ext().h2MergeKeys);
  } else if (m.kind == StatementKind::Merge)
    mergeJson(out, m.mergeOn, m.sourceFrom, m.mergeClauses, m.ext().db2MergeElseIgnore,
              [&](const auto &columns) { strings(out, columns); });

  out << ",\"routine\":";
  strings(out, m.routine);
  oracleErrorLoggingJson(out, m.ext().oracleErrorLogging, [&](const auto &table) { strings(out, table); });
  damengCallJson(out, m.ext().damengCall);
  oracleDatabaseLinkReferenceJson(out, m.ext().oracleRoutineLink.get());
  if (const auto &invocation = m.ext().oracleCollectionProcedure) {
    if (const auto *method = oracleCollectionMethodSpec(invocation->method))
      out << ",\"oracleCollectionProcedure\":{\"method\":" << json(method->name)
          << ",\"receiver\":" << invocation->receiver << '}';
  }
  out << ",\"arguments\":";
  numbers(out, m.arguments);
  sqlServerExecuteJson(out, c, m.ext().sqlServerExecute);
  out << ",\"target\":";
  if (m.target) {
    out << "{\"name\":";
    strings(out, m.target->name);
    couchbaseSourceJson(out, m.target->couchbaseSource ? &*m.target->couchbaseSource : nullptr);
    out << ",\"alias\":" << json(m.target->alias)
        << ",\"inheritance\":" << int(m.target->inheritance);
    indexHintsJson(out, m.target->indexHints);
    cockroachHintsJson(out, m.target->cockroachHints.get());
    sqlServerHintsJson(out, m.target->sqlServerHints);
    out << '}';
  } else
    out << "null";
  out << ",\"targetReference\":";
  if (m.targetReference) {
    out << "{\"name\":";
    strings(out, m.targetReference->name);
    oracleDatabaseLinkReferenceJson(out, m.targetReference->oracleDatabaseLink ? &*m.targetReference->oracleDatabaseLink : nullptr);
    informixLocationJson(out, m.targetReference->informixLocation.get());
    out << ",\"alias\":" << json(m.targetReference->alias)
        << ",\"inheritance\":" << int(m.targetReference->inheritance);
    indexHintsJson(out, m.targetReference->indexHints);
    cockroachHintsJson(out, m.targetReference->cockroachHints.get());
    sqlServerHintsJson(out, m.targetReference->sqlServerHints);
    out << '}';
  } else
    out << "null";
  out << ",\"targetTable\":";
  if (m.targetTable)
    out << *m.targetTable;
  else
    out << "null";
  out << ",\"columns\":";
  strings(out, m.columns);
  out << ",\"insertSource\":" << int(m.insertSource)
      << ",\"replaceExisting\":" << (m.replaceExisting ? "true" : "false")
      << ",\"source\":" << m.source;
  nativeUpsertJson(out, m.nativeUpsert);
  synapseCompatibilityJson(out, m.ext<SynapseCompatibility>());
  drillCommandJson(out, m.ext().drillCommand, [&](const auto &parts) { strings(out, parts); });
  ydbDeclarationJson(out, c, m.ext().ydbDeclaration);
  if (m.ext().cockroachUpsert) {
    out << ",\"cockroachUpsert\":";
    range(out, *m.ext().cockroachUpsert);
  }
  if (m.ext().cockroachReturningNothing) {
    out << ",\"cockroachReturningNothing\":";
    range(out, *m.ext().cockroachReturningNothing);
  }
  if (m.identityOverride != IdentityOverride::None)
    out << ",\"identityOverride\":" << json(m.identityOverride == IdentityOverride::System ? "system" : "user");
  out << ",\"rows\":";
  rows(out, m.rows);
  out << ",\"assignments\":";
  assignments(out, m.assignments);
  out << ",\"returning\":[";
  bool comma = false;
  for (const auto &p : m.returning) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":" << json(p.alias)
        << '}';
  }
  out << "],\"returningInto\":";
  numbers(out, m.returningInto);
  if (m.ext().oracleBulkReturning) out << ",\"oracleBulkReturning\":true";
  if (!m.ext().oracleBulkSelectInto.empty()) {
    out << ",\"oracleBulkSelectInto\":";
    numbers(out, m.ext().oracleBulkSelectInto);
  }
  postgresReturningJson(out, m.ext().postgresReturning, [&](const std::string &name) { out << json(name); });
  if (m.ext().outputInto) {
    const auto &sink=*m.ext().outputInto;
    out << ",\"outputInto\":{\"table\":";
    strings(out,sink.table);
    out << ",\"tableVariable\":" << json(sink.tableVariable) << ",\"columns\":";
    strings(out,sink.columns);
    out << ",\"projections\":[";
    for (std::size_t i=0;i<sink.projections.size();++i) {
      if (i) out << ',';
      out << "{\"expression\":" << sink.projections[i].expression
          << ",\"alias\":" << json(sink.projections[i].alias) << '}';
    }
    out << "]}";
  }
  out << ",\"modifiers\":";
  strings(out, m.modifiers);
  if (m.ext().mySqlDelayed) { out << ",\"mySqlDelayed\":"; range(out, *m.ext().mySqlDelayed); }
  out << ",\"deleteTargets\":[";
  comma = false;
  for (const auto &target : m.deleteTargets) {
    if (comma)
      out << ',';
    comma = true;
    strings(out, target);
  }
  out << ']';
  conflictsJson(out, m.conflicts, [&](const ModelConflict &arm) {
    out << ",\"constraint\":" << json(arm.constraint) << ",\"rowAlias\":" << json(arm.rowAlias)
        << ",\"columnAliases\":";
    strings(out, arm.columnAliases);
    out << ",\"incomingTable\":";
    if (arm.incomingTable) out << *arm.incomingTable;
    else out << "null";
  }, [&](const std::vector<std::string> &collation) { strings(out, collation); });
  out << ",\"sourceFrom\":" << m.sourceFrom << ",\"from\":" << m.from
      << ",\"relations\":[";
  comma = false;
  for (const auto &r : m.relations) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"left\":" << r.left << ",\"right\":" << r.right
        << ",\"table\":" << r.table << ",\"join\":" << int(r.join)
        << ",\"on\":" << r.condition
        << ",\"natural\":" << (r.natural ? "true" : "false")
        << ",\"lateral\":" << (r.lateral ? "true" : "false")
        << ",\"implicitLateral\":" << (r.implicitLateral ? "true" : "false")
        << ",\"comma\":" << (r.comma?"true":"false")
        << ",\"fixedOrder\":" << (r.fixedOrder ? "true" : "false") << ",\"using\":";
    strings(out, r.usingColumns);
    ksqlJoinJson(out, r.ksqlJoinWindow);
    clickHouseJoinJson(out, r.clickHouseJoin);
    questDbTimeJoinJson(out, r.questDbTimeJoin, [](const auto &name) -> const auto & { return name; });
    out << '}';
  }
  out << ']';
}
void dumpModelStatementExtras(std::ostream &out, const Compilation &c, const ModelStatement &m) {
    explainJson(out, m.ext().postgresExplain, m.source);
    postgresCursorJson(out, m.ext().postgresCursor, m.source, [&](const auto &n) { out << json(n); });
    if (m.ext().sqlServerCursor)
      sqlServerCursorJson(out, static_cast<const BasicSqlServerCursor<std::string,
                              std::vector<std::string>>&>(*m.ext().sqlServerCursor),
                          m.source, [&](const auto &n) { out << json(n); },
                          [&](const auto &q) { strings(out, q); });
    sqlServerScalarsJson(out, c, m, [](const auto &item) -> const auto & { return item.binding.variable; });
    inspectionJson(out, c, m.inspection, [&](const auto &n) { out << json(n); },
                    [&](const auto &target) { strings(out, target); });
    couchbaseProjectionJson(out, m.ext().couchbaseProjection);
    couchbaseBindingsJson(out, m.ext().couchbaseBindings, [&](const auto &name) { out << json(name); });
    dump_detail::dumpTransactionJson(out, c, m);
    oracleSessionJson(out, m.ext().oracleSession);
    oracleDatabaseLinkReferenceJson(out, m.ext().oracleCloseLink.get(), "oracleCloseLink");
    db2SchemaJson(out, m.ext().db2Schema);
    db2zStorageJson(out, m.ext().db2zStorage);
    if (m.ext().mariaDbDual) {
      out << ",\"mariaDbDual\":";
      range(out, *m.ext().mariaDbDual);
    }
    if (m.ext().db2iLabel)
      db2iLabelJson(out, *m.ext().db2iLabel, [&](const auto &q) { strings(out, q); },
                   [&](const auto &name) { out << json(name); });
    trinoSessionJson(out, m.ext().trinoSession, [&](const auto &q) { strings(out, q); });
    if (const auto *unload = m.ext<BasicAthenaUnload<std::string>>())
      athenaUnloadJson(out, *unload, [&](const std::string &name) { out << json(name); });
    damengIdentityInsertJson(out, m.ext().damengIdentityInsert, [&](const auto &q) { strings(out, q); });
    postgresSearchPathJson(out, m.ext().postgresSearchPath.get());
    informixDatabaseSessionJson(out, m.ext().informixDatabaseSession);
    if (m.ext().dorisIndexPolicy)
      dorisIndexPolicyJson(out, *m.ext().dorisIndexPolicy, [&](const std::string &name) { out << json(name); },
                           &m.ext().dorisIndexPolicy->references);
    if (m.ext().dorisIndexBuild)
      dorisIndexBuildJson(out, *m.ext().dorisIndexBuild, [&](const auto &table) { strings(out, table); },
                          [&](const auto &index) { out << json(index); }, &m.ext().dorisIndexBuild->keyColumns);
    if (m.ext().olapRefresh) olapRefreshJson(out, *m.ext().olapRefresh, [&](const auto &target) { strings(out, target); });
    if (m.ext().olapNamespace) olapNamespaceJson(out, *m.ext().olapNamespace);
    if (m.useSchema) out << ",\"useSchema\":" << json(*m.useSchema);
    if (m.ext().vitessTarget) vitessTargetJson(out, *m.ext().vitessTarget);
    dump_detail::dumpStatementAdminObjects(out, c, m, [&]() {
      postgresExtensionJson(out, c, m.ext().postgresExtension, [&](const auto &n) { strings(out, n); });
      postgresPrivilegeJson(out, c, m.ext().postgresPrivilege, [&](const auto &n) { strings(out, n); });
    });
    mysqlSignalJson(out, m.ext().mysqlSignal, m.arguments);
    mysqlSetVariablesJson(out, m.ext().mysqlSetTargets, m.arguments);
    mySqlLoadDataJson(out, m.ext().mysqlLoadData);
    mySqlFileOutputJson(out, m.ext().mysqlFileOutput);
    mySqlSelectIntoJson(out, m.ext().mysqlSelectInto);
    db2PathJson(out, m.ext().db2SetPath);
    oracleRoutineAlterJson(out, m.ext().oracleRoutineAlter, [&](const auto &n) { strings(out, n); });
    sqlServerTriggerModeJson(out, m.ext().sqlServerTriggerMode, [&](const auto &n) { strings(out, n); });
    dump_detail::dumpStatementMiscObjects(out, c, m);
}
} // namespace quesail::sql::compiler::dump_detail
