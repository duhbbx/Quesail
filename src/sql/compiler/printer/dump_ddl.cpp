#include "dump_ddl_internal.hpp"
#include "postgres_namespace.hpp"

namespace quesail::sql::compiler::dump_detail {

void DdlJson::ddl(const ModelDdl &d) {
  out << "{\"object\":";
  value(std::string(objectKindName(d.object)));
  key("name");
  list(d.name);
  ddlAlterAndIndexes(d);
  key("ifExists");
  value(d.ifExists);
  key("ifNotExists");
  value(d.ifNotExists);
  key("orReplace");
  value(d.orReplace);
  key("temporary");
  value(d.temporary);
  key("globalTemporary");
  value(d.globalTemporary);
  key("unlogged");
  value(d.unlogged);
  key("unique");
  value(d.unique);
  if (d.globalIndex) {
    key("globalIndex");
    value(true);
  }
  key("withNoData");
  value(d.withNoData);
  if (const auto &settings = d.timescaleContinuousAggregate) {
    key("timescaleContinuousAggregate");
    out << "{\"continuous\":true";
    if (settings->materializedOnly) { key("materializedOnly"); value(*settings->materializedOnly); }
    if (settings->createGroupIndexes) { key("createGroupIndexes"); value(*settings->createGroupIndexes); }
    out << ",\"range\":[" << settings->origin.begin << ',' << settings->origin.end << "]}";
  }
  key("purge");
  value(d.purge);
  key("truncateOnly");
  value(d.truncateOnly);
  key("truncateDescendants");
  value(d.truncateDescendants);
  key("restartIdentity");
  value(d.restartIdentity);
  key("reuseStorage");
  value(d.reuseStorage);
  key("dropBehavior");
  out << int(d.dropBehavior);
  key("engine");
  value(d.engine);
  key("characterSet");
  value(d.characterSet);
  key("collation");
  value(d.collation);
  key("tablespace");
  value(d.tablespace);
  key("onCommit");
  value(d.onCommit);
  if (d.postgresRecursiveView) {
    key("postgresRecursiveView");
    range(*d.postgresRecursiveView);
  }
  if (d.postgresViewSchema) {
    key("postgresViewSchema");
    value(*d.postgresViewSchema);
  }
  if (const auto &owner = d.postgresViewOwner) {
    key("postgresViewOwner");
    out << "{\"kind\":" << int(owner->kind);
    key("name"); value(owner->name);
    key("origin"); range(owner->origin);
    out << '}';
  }
  if (const auto &options = d.postgresViewOptions) {
    key("postgresViewOptions");
    out << "{\"securityBarrier\":";
    value(options->securityBarrier);
    key("origin"); range(options->origin);
    if (!options->reset.empty()) {
      key("reset");
      out << '[';
      for (std::size_t i = 0; i < options->reset.size(); ++i) {
        if (i) out << ',';
        value(std::string(pgViewOptionName(options->reset[i])));
      }
      out << ']';
    }
    key("securityInvoker");
    value(options->securityInvoker);
    if (options->check) {
      key("checkOption");
      value(std::string(*options->check == PgViewCheck::Local ? "local" : "cascaded"));
    }
    out << '}';
  }
  key("viewCheck");
  value(d.viewCheck);
  if (d.postgresForeignTable) {
    const auto &table = *d.postgresForeignTable;
    key("postgresForeignTable");
    out << "{\"server\":";
    value(table.server);
    key("parents");
    out << '[';
    for (std::size_t i = 0; i < table.parents.size(); ++i) {
      if (i) out << ',';
      list(table.parents[i]);
    }
    out << ']';
    postgresForeignOptions(table.options);
    out << '}';
  }
  if (d.postgresNamespace) {
    const auto &ns = *d.postgresNamespace;
    key("postgresNamespace");
    out << "{\"action\":";
    value(std::string(postgresNamespaceActionName(ns.action)));
    key("inferredSchemaName"); value(ns.inferredSchemaName);
    key("newName"); value(ns.newName);
    key("tablespace"); value(ns.tablespace);
    key("elements");
    out << '[';
    for (std::size_t index = 0; index < ns.elements.size(); ++index) {
      if (index) out << ',';
      out << ns.elements[index];
    }
    out << ']';
    if (ns.owner) {
      key("owner");
      out << "{\"kind\":" << int(ns.owner->kind);
      key("name"); value(ns.owner->name);
      key("origin"); range(ns.owner->origin);
      out << '}';
    }
    key("options");
    out << '[';
    for (std::size_t index = 0; index < ns.options.size(); ++index) {
      if (index) out << ',';
      const auto &option = ns.options[index];
      out << "{\"name\":";
      value(std::string(postgresDatabaseOption(option.kind).name));
      key("value");
      std::visit([&](const auto &setting) {
        using Value = std::decay_t<decltype(setting)>;
        if constexpr (std::is_same_v<Value, std::monostate>) out << "null";
        else if constexpr (std::is_same_v<Value, PgDatabaseNameValue<std::string>>) value(setting.name);
        else if constexpr (std::is_same_v<Value, std::int64_t>) out << setting;
        else if constexpr (std::is_same_v<Value, OpenGaussMode>) value(std::string(openGaussModeName(setting)));
        else value(setting);
      }, option.value);
      key("origin"); range(option.origin);
      out << '}';
    }
    out << ']';
    if (ns.setting) {
      key("setting");
      if (const auto *setting = std::get_if<PgRuntimeSetting>(&*ns.setting)) {
        out << "{\"action\":" << int(setting->action) << ",\"form\":" << int(setting->form);
        key("parameter"); list(setting->parameter);
        key("values");
        out << '[';
        for (std::size_t index = 0; index < setting->values.size(); ++index) {
          if (index) out << ',';
          const auto &argument = setting->values[index];
          out << "{\"kind\":" << int(argument.kind);
          key("value"); value(argument.value);
          key("intervalFields"); out << int(argument.intervalFields);
          key("intervalPrecision"); if (argument.intervalPrecision) out << *argument.intervalPrecision; else out << "null";
          key("origin"); range(argument.origin);
          out << '}';
        }
        out << "]}";
      } else if (const auto *path = std::get_if<PgSearchPath>(&*ns.setting)) {
        out << "{\"searchPathAction\":" << int(path->action);
        key("default"); value(path->useDefault);
        key("schemas");
        out << '[';
        for (std::size_t index = 0; index < path->schemas.size(); ++index) {
          if (index) out << ',';
          out << "{\"name\":";
          value(path->schemas[index].name);
          key("numeric"); value(path->schemas[index].numeric);
          out << '}';
        }
        out << "]}";
      } else {
        out << "{\"fromCurrent\":";
        list(std::get<PgRoleSettingFromCurrent>(*ns.setting).parameter);
        out << '}';
      }
    }
    key("origin"); range(ns.origin);
    out << '}';
  }
  if (d.oracleView) {
    const auto &view = *d.oracleView;
    key("oracleView");
    out << "{\"action\":";
    value(std::string(oracleViewActionName(view.action)));
    key("force"); value(view.force);
    key("editionable"); value(view.editionable);
    key("editioning");
    value(view.editioning);
    key("bequeathCurrentUser"); value(view.bequeathCurrentUser);
    if (view.restriction) {
      key("restriction");
      value(std::string(*view.restriction == OracleViewRestriction::ReadOnly ? "READ ONLY" : "CHECK OPTION"));
    }
    key("constraint"); value(view.constraint);
    if (view.alteredReliance) { key("alteredReliance"); value(view.alteredReliance); }
    if (!view.uniqueColumns.empty()) { key("uniqueColumns"); list(view.uniqueColumns); }
    if (!view.visibility.empty()) {
      key("visibility");
      out << '[';
      for (std::size_t i = 0; i < view.visibility.size(); ++i) {
        if (i) out << ',';
        const auto &[index, property] = view.visibility[i];
        out << "{\"columnIndex\":" << index;
        key("visible"); value(property.visible);
        key("origin"); range(property.origin);
        out << '}';
      }
      out << ']';
    }
    if (!view.keys.empty()) {
      key("keys");
      out << '[';
      for (std::size_t i = 0; i < view.keys.size(); ++i) {
        if (i) out << ',';
        const auto &item = view.keys[i];
        out << "{\"kind\":" << int(item.kind);
        key("name"); value(item.name);
        key("columns"); list(item.columns);
        key("inlineColumn"); value(item.inlineColumn);
        key("aliasesBefore"); out << item.aliasesBefore;
        key("referencedTable"); list(item.referencedTable);
        key("referencedColumns"); list(item.referencedColumns);
        key("rely"); value(item.rely);
        key("explicitNovalidate"); value(item.explicitNovalidate);
        key("origin"); range(item.origin);
        out << '}';
      }
      out << ']';
    }
    if (view.build) {
      key("build");
      value(std::string(oracleMaterializedBuildName(*view.build)));
    }
    key("tablespace"); value(view.tablespace);
    key("reducedPrecision"); value(view.reducedPrecision);
    key("usingIndex"); value(view.usingIndex);
    key("queryRewrite"); value(view.queryRewrite);
    if (view.refresh) {
      key("refresh");
      value(std::string(oracleMaterializedRefreshName(*view.refresh)));
    }
    if (view.timing) {
      key("timing");
      value(std::string(oracleRefreshTimingName(*view.timing)));
    }
    if (view.refreshIdentity) {
      key("refreshIdentity");
      value(std::string(*view.refreshIdentity == OracleMaterializedIdentity::RowId ? "ROWID" : "PRIMARY KEY"));
    }
    if (!view.deferredDiagnostics.empty()) {
      key("deferredDiagnostics");
      out << '[';
      for (std::size_t i = 0; i < view.deferredDiagnostics.size(); ++i) {
        if (i) out << ',';
        const auto &diagnostic = view.deferredDiagnostics[i];
        out << "{\"code\":" << int(diagnostic.code);
        key("origin");
        range(diagnostic.range);
        key("message");
        value(diagnostic.message);
        out << '}';
      }
      out << ']';
    }
    key("origin");
    range(view.origin);
    out << '}';
  }
  if (d.sqlServerCreateOrAlter) { key("sqlServerCreateOrAlter"); value(true); }
  if (!d.sqlServerViewAttributes.empty()) {
    key("sqlServerViewAttributes");
    out << '[';
    for (std::size_t index = 0; index < d.sqlServerViewAttributes.size(); ++index) {
      if (index) out << ',';
      value(std::string(sqlServerViewAttributeName(d.sqlServerViewAttributes[index])));
    }
    out << ']';
  }
  if (d.mysqlViewOptions) {
    const auto &header = *d.mysqlViewOptions;
    key("mysqlViewOptions");
    out << "{\"algorithm\":";
    value(std::string(mysqlViewAlgorithmName(header.algorithm)));
    out << ",\"security\":";
    value(std::string(mysqlViewSecurityName(header.security)));
    if (header.definer) {
      out << ",\"definer\":{\"currentUser\":";
      value(header.definer->currentUser);
      out << ",\"user\":";
      value(header.definer->user);
      out << ",\"host\":";
      value(header.definer->host);
      out << '}';
    }
    out << '}';
  }
  if (const auto *fn = d.getExt<MySqlLoadableFunction>()) {
    const auto &function=*fn;
    key("mysqlLoadableFunction");
    out << "{\"result\":";
    value(std::string(mysqlLoadableResultName(function.result)));
    out << ",\"aggregate\":";
    value(function.aggregate);
    out << ",\"library\":";
    value(function.library);
    out << '}';
  }
  key("tableComment");
  value(d.tableComment);
  if (!d.mysqlStorageOptions.empty()) {
    key("mysqlStorageOptions");
    out << '[';
    bool first = true;
    for (const auto &option : d.mysqlStorageOptions) {
      if (!first) out << ',';
      first = false;
      out << "{\"name\":";
      value(option.name);
      key("value");
      value(option.value);
      key("quoted");
      value(option.kind == TokenKind::String);
      out << '}';
    }
    out << ']';
  }
  if (d.mysqlNdbStorage) {
    const auto &storage = *d.mysqlNdbStorage;
    key("mysqlNdbStorage");
    out << "{\"tablespace\":";
    value(storage.tablespace);
    key("tablespaceRange");
    range(storage.tablespaceOrigin);
    if (storage.storage) {
      key("medium");
      value(std::string(mySqlNdbStorageMediumName(storage.storage->medium)));
      key("mediumRange");
      range(storage.storage->origin);
    }
    out << '}';
  }
  if (d.mysqlNdbTable) {
    const auto &ndb = *d.mysqlNdbTable;
    key("mysqlNdbTable");
    out << "{\"range\":";
    range(ndb.origin);
    if (ndb.deprecatedPartitioning) { key("deprecatedPartitioning"); value(true); }
    if (ndb.noLogging) { key("noLogging"); value(*ndb.noLogging); }
    if (ndb.readBackup) { key("readBackup"); value(*ndb.readBackup); }
    if (ndb.fullyReplicated) { key("fullyReplicated"); value(*ndb.fullyReplicated); }
    if (ndb.partitionBalance) {
      constexpr const char *schemes[]{"FOR_RP_BY_NODE", "FOR_RA_BY_NODE", "FOR_RP_BY_LDM", "FOR_RA_BY_LDM",
                                      "FOR_RA_BY_LDM_X_2", "FOR_RA_BY_LDM_X_3", "FOR_RA_BY_LDM_X_4"};
      key("partitionBalance");
      value(std::string(schemes[static_cast<std::size_t>(*ndb.partitionBalance)]));
    }
    out << '}';
  }
  if (d.damengIndexKind) {
    key("damengIndexKind");
    value(std::string(*d.damengIndexKind == DamengIndexKind::Spatial ? "SPATIAL" : "BITMAP"));
  }
  if (d.damengAutoIncrementStart) {
    key("damengAutoIncrementStart");
    out << *d.damengAutoIncrementStart;
  }
  if (d.damengStorage) {
    const auto &storage = *d.damengStorage;
    key("damengStorage");
    out << "{\"range\":";
    range(storage.origin);
    if (storage.initial) { key("initial"); out << *storage.initial; }
    if (storage.next) { key("next"); out << *storage.next; }
    if (storage.minExtents) { key("minExtents"); out << *storage.minExtents; }
    if (storage.tablespace) { key("tablespace"); value(*storage.tablespace); }
    if (storage.fillFactor) { key("fillFactor"); out << *storage.fillFactor; }
    if (storage.branch) {
      key("branch");
      out << '[' << storage.branch->first << ',' << storage.branch->second << ']';
    }
    if (storage.noBranch) { key("noBranch"); value(true); }
    if (storage.clusterBtr) { key("clusterBtr"); value(true); }
    if (storage.withCounter) { key("withCounter"); value(*storage.withCounter); }
    if (storage.usingLongRow) { key("usingLongRow"); value(*storage.usingLongRow); }
    if (storage.section) { key("section"); out << *storage.section; }
    if (storage.fileSize) { key("fileSize"); out << *storage.fileSize; }
    if (storage.hashPartMap) { key("hashPartMap"); out << *storage.hashPartMap; }
    if (storage.cache) { key("cache"); out << *storage.cache; }
    if (storage.statNone) { key("statNone"); value(true); }
    out << '}';
  }
  if (d.yellowbrickLayout) {
    const auto &layout = *d.yellowbrickLayout;
    key("yellowbrickLayout");
    out << "{\"distributionColumn\":";
    value(layout.distributionColumn);
    if (layout.placement) {
      key("placement");
      out << static_cast<unsigned>(*layout.placement);
    }
    key("orderColumns"); list(layout.orderColumns);
    key("clustered"); value(layout.clustered);
    key("withData"); value(layout.withData);
    key("distributionRange"); range(layout.distributionOrigin);
    key("orderRange"); range(layout.orderOrigin);
    if (!layout.partitions.empty()) {
      key("partitionRange"); range(layout.partitionOrigin);
      key("partitions");
      out << '[';
      bool comma = false;
      for (const auto &entry : layout.partitions) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":";
        value(entry.column);
        if (entry.buckets) {
          key("buckets"); out << *entry.buckets;
        } else {
          key("start"); out << entry.start;
          key("end"); out << entry.end;
          key("step"); out << entry.step;
        }
        key("outside"); value(entry.outside);
        key("nulls"); value(entry.nulls);
        key("range"); range(entry.origin);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  if (d.sqlServerSelectInto) {
    key("sqlServerSelectInto");
    range(*d.sqlServerSelectInto);
  }
  if (d.sapAseSelectInto) {
    key("sapAseSelectInto");
    out << "{\"segment\":";
    value(d.sapAseSelectInto->segment);
    if (d.sapAseSelectInto->logging) {
      out << ",\"logging\":";
      value(std::string(*d.sapAseSelectInto->logging == SapAseDmlLogging::Full ? "FULL" : "MINIMAL"));
    }
    out << ",\"range\":";
    range(d.sapAseSelectInto->origin);
    out << '}';
  }
  if (d.auroraDsqlAsync) {
    key("auroraDsqlAsync");
    range(*d.auroraDsqlAsync);
  }
  if (d.sapIqIndex) {
    const auto &index = *d.sapIqIndex;
    key("sapIqIndex");
    out << "{\"kind\":";
    value(std::string(sapIqIndexKindName(index.kind)));
    key("explicitKind");
    value(index.explicitKind);
    if (index.notifyRows) { key("notifyRows"); out << *index.notifyRows; }
    if (index.delimiters) { key("delimiters"); value(*index.delimiters); }
    if (index.wordLimit) { key("wordLimit"); out << *index.wordLimit; }
    key("range");
    range(index.origin);
    out << '}';
  }
  if (d.sapIqRlvStore) {
    key("sapIqRlvStore");
    value(*d.sapIqRlvStore);
  }
  if (const auto *lock = d.getExt<SapAseTableLock>()) {
    key("sapAseTableLock");
    out << "{\"scheme\":";
    switch (lock->scheme) {
    case SapAseLockScheme::AllPages: value(std::string("ALLPAGES")); break;
    case SapAseLockScheme::DataPages: value(std::string("DATAPAGES")); break;
    case SapAseLockScheme::DataRows: value(std::string("DATAROWS")); break;
    }
    out << ",\"range\":";
    range(lock->origin);
    out << '}';
  }
  if (d.athenaPartitionChange) {
    const auto &change = *d.athenaPartitionChange;
    key("athenaPartitionChange");
    out << "{\"action\":" << static_cast<unsigned>(change.action);
    key("guarded"); value(change.guarded);
    key("partitions"); out << '[';
    for (std::size_t i = 0; i < change.partitions.size(); ++i) {
      if (i) out << ',';
      const auto &partition = change.partitions[i];
      out << "{\"location\":"; value(partition.location);
      key("locationOrigin"); range(partition.locationOrigin);
      key("origin"); range(partition.origin);
      key("keys"); out << '[';
      for (std::size_t j = 0; j < partition.keys.size(); ++j) {
        if (j) out << ',';
        const auto &entry = partition.keys[j];
        out << "{\"column\":"; value(entry.column);
        key("value"); out << entry.value;
        key("origin"); range(entry.origin);
        out << '}';
      }
      out << "]}";
    }
    out << ']';
    key("origin"); range(change.origin);
    out << '}';
  }
  if (d.athenaTable) {
    const auto &table = *d.athenaTable;
    key("athenaTable");
    out << "{\"external\":";
    value(table.external);
    key("dataColumns"); out << table.dataColumns;
    key("partitions"); out << '[';
    for (std::size_t i = 0; i < table.partitions.size(); ++i) {
      if (i) out << ',';
      const auto &partition = table.partitions[i];
      out << "{\"column\":"; value(partition.column);
      key("transform"); out << static_cast<unsigned>(partition.transform);
      if (partition.width) { key("width"); out << *partition.width; }
      key("origin"); range(partition.origin);
      out << '}';
    }
    out << ']';
    key("bucketColumns"); out << '[';
    for (std::size_t i = 0; i < table.bucketColumns.size(); ++i) {
      if (i) out << ',';
      value(table.bucketColumns[i]);
    }
    out << ']';
    if (table.bucketCount) { key("bucketCount"); out << *table.bucketCount; }
    key("rowFormat"); out << static_cast<unsigned>(table.rowFormat);
    key("serde"); value(table.serde);
    key("storageFormat"); value(table.storageFormat);
    key("inputFormat"); value(table.inputFormat);
    key("outputFormat"); value(table.outputFormat);
    key("location"); value(table.location);
    key("locationOrigin"); range(table.locationOrigin);
    const auto properties = [&](const auto &entries) {
      out << '[';
      for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i) out << ',';
        const auto &entry = entries[i];
        out << "{\"name\":"; value(entry.key);
        key("value"); value(entry.value);
        key("origin"); range(entry.origin);
        key("valueOrigin"); range(entry.valueOrigin);
        out << '}';
      }
      out << ']';
    };
    key("delimiters"); properties(table.delimiters);
    key("serdeProperties"); properties(table.serdeProperties);
    key("tableProperties"); properties(table.tableProperties);
    key("origin"); range(table.origin);
    out << '}';
  }
  if (d.trino) {
    const auto &native = *d.trino;
    key("trino");
    out << '{';
    out << "\"properties\":";
    const auto properties = [&](const auto &entries) {
      out << '[';
      bool comma = false;
      for (const auto &entry : entries) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":";
        value(entry.name);
        key("value");
        out << entry.value;
        key("origin");
        range(entry.origin);
        out << '}';
      }
      out << ']';
    };
    properties(native.properties);
    key("columnProperties");
    out << '[';
    bool comma = false;
    for (const auto &entry : native.columnProperties) {
      if (comma) out << ',';
      comma = true;
      out << "{\"columnIndex\":" << entry.first;
      key("properties");
      properties(entry.second);
      out << '}';
    }
    out << ']';
    key("likes");
    out << '[';
    comma = false;
    for (const auto &like : native.likes) {
      if (comma) out << ',';
      comma = true;
      out << "{\"table\":";
      list(like.table);
      key("beforeColumn");
      out << like.beforeColumn;
      if (like.including) {
        key("includingProperties");
        value(*like.including);
      }
      key("origin");
      range(like.origin);
      out << '}';
    }
    out << ']';
    if (native.withData) {
      key("withData");
      value(*native.withData);
    }
    if (native.authorization) {
      key("authorization");
      out << "{\"kind\":" << int(native.authorization->kind);
      key("name");
      value(native.authorization->name);
      out << '}';
    }
    if (native.viewSecurity) {
      key("viewSecurity");
      value(std::string(*native.viewSecurity == TrinoViewSecurity::Invoker ? "INVOKER" : "DEFINER"));
    }
    if (native.gracePeriod) {
      key("gracePeriod");
      out << native.gracePeriod;
    }
    if (native.whenStale) {
      key("whenStale");
      value(std::string(*native.whenStale == TrinoStaleViewAction::Inline ? "INLINE" : "FAIL"));
    }
    out << '}';
  }
  if (d.redshiftLayout) {
    const auto &layout = *d.redshiftLayout;
    key("redshiftLayout");
    out << "{\"range\":";
    range(layout.origin);
    if (layout.distribution) {
      key("distribution");
      switch (*layout.distribution) {
      case RedshiftDistribution::Auto: value(std::string("AUTO")); break;
      case RedshiftDistribution::Even: value(std::string("EVEN")); break;
      case RedshiftDistribution::Key: value(std::string("KEY")); break;
      case RedshiftDistribution::All: value(std::string("ALL")); break;
      }
    }
    if (layout.distributionKey) { key("distributionKey"); value(*layout.distributionKey); }
    if (layout.sortStyle) {
      key("sortStyle");
      switch (*layout.sortStyle) {
      case RedshiftSortStyle::Auto: value(std::string("AUTO")); break;
      case RedshiftSortStyle::Compound: value(std::string("COMPOUND")); break;
      case RedshiftSortStyle::Interleaved: value(std::string("INTERLEAVED")); break;
      }
      key("sortKeys");
      list(layout.sortKeys);
    }
    if (layout.backup) { key("backup"); out << (*layout.backup ? "true" : "false"); }
    key("automaticEncoding");
    out << (layout.automaticEncoding ? "true" : "false") << '}';
  }
  if (d.spannerInterleave) {
    const auto &interleave = *d.spannerInterleave;
    key("spannerInterleave");
    out << "{\"parent\":";
    list(interleave.parent);
    key("enforceParent");
    out << (interleave.enforceParent ? "true" : "false");
    if (interleave.onDelete) {
      key("onDelete");
      value(std::string(*interleave.onDelete == ReferenceAction::Cascade ? "CASCADE" : "NO ACTION"));
    }
    key("range");
    range(interleave.origin);
    out << '}';
  }
  if (d.spannerIndexInterleave) {
    key("spannerIndexInterleave"); out << "{\"parent\":";
    list(d.spannerIndexInterleave->parent);
    key("range"); range(d.spannerIndexInterleave->origin);
    out << '}';
  }
  dump_detail::dumpDdlObjects(
      out, c, d,
      [&](const auto &col) { column(col); },
      [&](const auto &opts) { indexOptions(opts); },
      [&](const auto &enc) { mppEncoding(enc); },
      [&](const auto &opts) { cqlOptions(opts); },
      [&]() { drdsLayout(*d.drdsLayout); },
      [&]() { polarDbXIndex(*d.polarDbXIndex); },
      [&]() {
        const auto &table = *d.crateTable;
        key("crateTable"); out << "{\"partitions\":";
        list(table.partitions);
        if (table.routing) { key("routing"); value(*table.routing); }
        if (table.shards) { key("shards"); out << *table.shards; }
        if (table.clusterOrigin) { key("clusterRange"); range(*table.clusterOrigin); }
        if (table.settingsOrigin) { key("settingsRange"); range(*table.settingsOrigin); }
        if (!table.fullTextIndexes.empty()) { key("fullTextIndexes"); list(table.fullTextIndexes); }
        if (!table.settings.empty()) { key("settings"); list(table.settings); }
        out << '}';
      },
      [&]() { key("hologresProperties"); list(*d.hologresProperties); });
  if (d.igniteZone) {
    const auto &zone = *d.igniteZone;
    key("igniteZone");
    out << "{\"makeDefault\":";
    value(zone.makeDefault);
    key("legacySyntax"); value(zone.legacySyntax);
    key("renameTo"); value(zone.renameTo);
    key("origin"); range(zone.origin);
    key("storageProfiles"); out << '[';
    bool first = true;
    for (const auto &profile : zone.storageProfiles) {
      if (!first) out << ',';
      first = false;
      out << "{\"name\":"; value(profile.name);
      key("origin"); range(profile.origin);
      out << '}';
    }
    out << ']';
    key("options"); out << '[';
    first = true;
    for (const auto &option : zone.options) {
      if (!first) out << ',';
      first = false;
      out << "{\"kind\":"; value(std::string(igniteZoneParameterName(option.kind)));
      key("value");
      if (const auto *n = std::get_if<std::int64_t>(&option.value)) out << *n;
      else if (const auto *text = std::get_if<std::string>(&option.value)) value(*text);
      else value(std::string(std::get<IgniteZoneKeywordValue>(option.value) == IgniteZoneKeywordValue::All ? "ALL" : "OFF"));
      key("origin"); range(option.origin);
      out << '}';
    }
    out << "]}";
  }
  if (d.igniteTable) {
    const auto &table = *d.igniteTable;
    key("igniteTable");
    out << "{\"zone\":";
    value(table.zone);
    key("storageProfile");
    value(table.storageProfile);
    key("colocation");
    list(table.colocation);
    key("cacheOptions");
    out << '[';
    for (std::size_t i = 0; i < table.cacheOptions.size(); ++i) {
      if (i) out << ',';
      const auto &option = table.cacheOptions[i];
      out << "{\"name\":";
      value(option.name);
      key("value");
      value(option.value);
      key("range");
      range(option.origin);
      out << '}';
    }
    out << "]}";
  }
  if (d.risingWaveWatermark) {
    const auto &watermark = *d.risingWaveWatermark;
    key("risingWaveWatermark");
    out << "{\"column\":";
    value(watermark.column);
    key("expression");
    out << watermark.expression;
    key("withTtl");
    value(watermark.withTtl);
    key("range");
    range(watermark.origin);
    out << '}';
  }
  if (d.risingWaveAppendOnly) {
    key("risingWaveAppendOnly");
    value(true);
  }
  if (d.risingWaveEmit) {
    key("risingWaveEmit");
    value(std::string(*d.risingWaveEmit == RisingWaveEmit::OnWindowClose ? "ON WINDOW CLOSE" : "ON UPDATE"));
  }
  if (d.materializeView) {
    const auto &view = *d.materializeView;
    key("materializeView");
    out << "{\"cluster\":";
    value(view.cluster);
    const auto list = [&](const char *label, const auto &columns) {
      key(label);
      out << '[';
      for (std::size_t i = 0; i < columns.size(); ++i) {
        if (i) out << ',';
        value(columns[i].name);
      }
      out << ']';
    };
    list("assertNotNull", view.assertNotNull);
    list("partitionBy", view.partitionBy);
    out << '}';
  }
  if (d.mppLayout) {
    const auto &layout = *d.mppLayout;
    key("mppLayout");
    out << "{\"range\":";
    range(layout.origin);
    const auto list = [&](const char *label, const auto &columns) {
      if (columns.empty()) return;
      key(label);
      out << '[';
      bool first = true;
      for (const auto &column : columns) {
        if (!first) out << ',';
        first = false;
        value(column);
      }
      out << ']';
    };
    list("distributionColumns", layout.distributionColumns);
    if (layout.placement) {
      key("placement");
      constexpr const char *placements[]{"HASH", "RANDOMLY", "REPLICATED", "MODULO"};
      value(std::string(placements[static_cast<std::size_t>(*layout.placement)]));
    }
    if (layout.targetGroup) {
      key("targetGroup");
      value(layout.targetGroup);
    }
    list("targetNodes", layout.targetNodes);
    if (!layout.distributionOperatorClasses.empty()) {
      key("distributionOperatorClasses");
      out << '[';
      for (std::size_t i = 0; i < layout.distributionOperatorClasses.size(); ++i) {
        if (i) out << ',';
        out << '[';
        const auto &parts = layout.distributionOperatorClasses[i];
        for (std::size_t j = 0; j < parts.size(); ++j) {
          if (j) out << ',';
          value(parts[j]);
        }
        out << ']';
      }
      out << ']';
    }
    list("partitionColumns", layout.partitionColumns);
    list("sortColumns", layout.sortColumns);
    if (layout.segmentation) {
      key("segmentation");
      out << layout.segmentation;
    }
    if (layout.replicated) {
      key("replicated");
      out << "true";
    }
    if (layout.primaryIndex) {
      key("primaryIndex");
      const auto index = *layout.primaryIndex;
      value(std::string(index == TeradataPrimaryIndex::None ? "NONE" :
                        index == TeradataPrimaryIndex::Unique ? "UNIQUE" : "NONUNIQUE"));
    }
    if (layout.primaryIndexName) {
      key("primaryIndexName");
      value(*layout.primaryIndexName);
    }
    out << '}';
  }
  if (const auto *storagePtr = d.getExt<HanaTableStorage>()) {
    const auto &storage = *storagePtr;
    key("hanaStorage");
    out << '{';
    if (storage.store) {
      out << "\"store\":";
      value(std::string(*storage.store == HanaTableStore::Row ? "ROW" : "COLUMN"));
    }
    if (storage.loadUnit) {
      if (storage.store) out << ',';
      out << "\"loadUnit\":";
      const auto unit = *storage.loadUnit;
      value(std::string(unit == HanaLoadUnit::Page ? "PAGE" :
                        unit == HanaLoadUnit::Column ? "COLUMN" : "DEFAULT"));
    }
    out << '}';
  }
  if (d.phoenixLayout) {
    const auto &layout = *d.phoenixLayout;
    key("phoenixLayout");
    out << "{\"range\":";
    range(layout.origin);
    if (layout.saltBuckets) {
      key("saltBuckets");
      out << *layout.saltBuckets;
    }
    if (layout.immutableRows) {
      key("immutableRows");
      out << (*layout.immutableRows ? "true" : "false");
    }
    key("splitPoints");
    out << '[';
    for (std::size_t i = 0; i < layout.splitPoints.size(); ++i) {
      if (i) out << ',';
      out << layout.splitPoints[i];
    }
    out << "]}";
  }
  if (d.lakehouseLayout) {
    const auto &layout = *d.lakehouseLayout;
    key("lakehouseLayout");
    out << "{\"range\":";
    range(layout.origin);
    key("partitions");
    out << '[';
    bool first = true;
    for (const auto &part : layout.partitions) {
      if (!first) out << ',';
      first = false;
      out << "{\"column\":";
      value(part.column);
      key("transform");
      const char *transform = "IDENTITY";
      switch (part.transform) {
      case LakehouseTransform::Identity: break;
      case LakehouseTransform::Year: transform = "YEAR"; break;
      case LakehouseTransform::Month: transform = "MONTH"; break;
      case LakehouseTransform::Day: transform = "DAY"; break;
      case LakehouseTransform::Hour: transform = "HOUR"; break;
      case LakehouseTransform::Bucket: transform = "BUCKET"; break;
      case LakehouseTransform::Truncate: transform = "TRUNCATE"; break;
      }
      value(std::string(transform));
      if (part.size) {
        key("size");
        out << *part.size;
      }
      key("range");
      range(part.origin);
      out << '}';
    }
    out << ']';
    key("localSort");
    list(layout.localSort);
    const auto expressions = [&](const char *label, const std::vector<ExprId> &keys) {
      if (keys.empty()) return;
      key(label);
      out << '[';
      bool comma = false;
      for (const auto expression : keys) {
        if (comma) out << ',';
        comma = true;
        out << expression;
      }
      out << ']';
    };
    expressions("clustering", layout.clustering);
    if (layout.clusteringMethod) {
      key("clusteringMethod");
      value(std::string(*layout.clusteringMethod == LakehouseClustering::Hilbert ? "HILBERT" : "LINEAR"));
    }
    expressions("partitionExpressions", layout.partitionExpressions);
    if (!layout.fileFormat.empty()) { key("fileFormat"); value(layout.fileFormat); }
    if (layout.location) { key("location"); value(*layout.location); }
    out << '}';
  }
  if (d.tabletCount) {
    key("tabletCount");
    out << *d.tabletCount;
  }
  if (!d.yugabyteSplitPoints.empty()) {
    key("yugabyteSplitPoints");
    out << '[';
    bool first = true;
    for (const auto &point : d.yugabyteSplitPoints) {
      if (!first) out << ',';
      first = false;
      out << "{\"origin\":";
      range(point.origin);
      out << ",\"bounds\":[";
      bool firstBound = true;
      for (const auto &bound : point.bounds) {
        if (!firstBound) out << ',';
        firstBound = false;
        out << "{\"kind\":";
        value(std::string(bound.kind == YugabyteSplitBoundKind::Minimum ? "MINVALUE" :
                          bound.kind == YugabyteSplitBoundKind::Maximum ? "MAXVALUE" : "expression"));
        key("expression"); out << bound.expression;
        key("origin"); range(bound.origin);
        out << '}';
      }
      out << "]}";
    }
    out << ']';
  }
  if (d.olap) {
    const auto &layout = *d.olap;
    key("olapLayout");
    out << "{\"key\":" << int(layout.key);
    key("keyColumns"); list(layout.keyColumns);
    key("distribution"); out << int(layout.distribution);
    key("distributionColumns"); list(layout.distributionColumns);
    key("sortColumns"); list(layout.sortColumns);
    if (layout.buckets) { key("buckets"); out << *layout.buckets; }
    key("automaticBuckets"); value(layout.automaticBuckets);
    if (layout.view) {
      const auto &view = *layout.view;
      if (!view.indexes.empty()) {
        key("indexes"); out << '[';
        bool first = true;
        for (const auto &index : view.indexes) {
          if (!first) out << ',';
          first = false;
          out << "{\"name\":"; value(index.name);
          key("column"); value(index.column);
          key("range"); range(index.origin);
          starRocksIndexFields(index);
          out << '}';
        }
        out << ']';
      }
      if (!view.columnComments.empty()) {
        key("columnComments"); out << '[';
        bool first = true;
        for (const auto &comment : view.columnComments) {
          if (!first) out << ',';
          first = false;
          out << "{\"index\":" << comment.index;
          key("text"); value(comment.text);
          key("range"); range(comment.origin);
          out << '}';
        }
        out << ']';
      }
      if (view.action != StarRocksViewAction::Definition) {
        constexpr const char *actions[]{"definition", "changeRefresh", "activate", "deactivate",
            "rename", "swap", "setProperties", "refresh", "cancelRefresh", "forceDrop"};
        static_assert(sizeof(actions) / sizeof(*actions) == static_cast<unsigned>(StarRocksViewAction::ForceDrop) + 1);
        key("viewAction"); value(std::string(actions[static_cast<unsigned>(view.action)]));
        key("actionRange"); range(view.actionOrigin);
        if (!view.swapTarget.empty()) { key("swapTarget"); list(view.swapTarget); }
      }
      if (view.schedule) {
        const auto &schedule = *view.schedule;
        key("schedule"); out << "{\"interval\":" << schedule.interval;
        key("intervalRange"); range(schedule.intervalRange);
        key("unit"); value(schedule.unit);
        key("unitRange"); range(schedule.unitRange);
        if (schedule.startRange.end) {
          key("start"); value(schedule.startTime);
          key("startRange"); range(schedule.startRange);
        }
        out << '}';
      }
      if (view.request) {
        const auto &request = *view.request;
        key("request"); out << "{\"force\":"; value(request.force);
        if (request.wait != StarRocksRefreshWait::Unspecified) {
          key("wait"); value(std::string(request.wait == StarRocksRefreshWait::Sync ? "SYNC" : "ASYNC"));
        }
        if (request.priority) {
          key("priority"); out << *request.priority;
          key("priorityRange"); range(request.priorityRange);
        }
        if (request.lowerRange.end) {
          key("lower"); value(request.lower);
          key("lowerRange"); range(request.lowerRange);
          key("upper"); value(request.upper);
          key("upperRange"); range(request.upperRange);
        }
        if (!request.keys.empty()) {
          key("compositeKeys"); value(request.compositeKeys);
          key("partitionKeys"); out << '[';
          bool comma = false;
          for (const auto &tuple : request.keys) {
            if (comma) out << ',';
            comma = true;
            out << '[';
            bool separator = false;
            for (const auto &field : tuple) {
              if (separator) out << ',';
              separator = true;
              out << "{\"value\":"; value(field.value);
              key("range"); range(field.origin);
              out << '}';
            }
            out << ']';
          }
          out << ']';
        }
        out << '}';
      }
      if (view.partitionColumn) {
        key("partitionColumn"); value(*view.partitionColumn);
        key("partitionRange"); range(view.partitionOrigin);
        if (!view.additionalPartitionColumns.empty()) {
          key("additionalPartitionColumns"); list(view.additionalPartitionColumns);
        }
        if (!view.str2dateFormat.empty()) { key("str2dateFormat"); value(view.str2dateFormat); }
        if (!view.partitionColumnRanges.empty()) {
          key("partitionColumnRanges"); out << '[';
          for (std::size_t i = 0; i < view.partitionColumnRanges.size(); ++i) {
            if (i) out << ',';
            range(view.partitionColumnRanges[i]);
          }
          out << ']';
        }
        if (!view.dateTruncUnit.empty()) { key("dateTruncUnit"); value(view.dateTruncUnit); }
      }
      if (view.refresh != OlapRefreshMode::Unspecified) {
        key("refreshMode");
        value(std::string(view.refresh == OlapRefreshMode::Schedule ? "SCHEDULE" :
                          view.refresh == OlapRefreshMode::OnChange ? "ON_CHANGE" :
                          view.refresh == OlapRefreshMode::Async ? "ASYNC" : "MANUAL"));
        key("refreshRange"); range(view.refreshOrigin);
        if (view.start != OlapRefreshStart::Unspecified) {
          key("refreshStart"); value(std::string(view.start == OlapRefreshStart::Deferred ? "DEFERRED" : "IMMEDIATE"));
        }
      }
    }
    key("properties"); out << '{';
    bool comma = false;
    for (const auto &[name, property] : layout.properties) {
      if (comma) out << ',';
      comma = true;
      value(name); out << ':'; value(property);
    }
    out << "}}";
  }
  if (d.indexScope != IndexScope::Unspecified) {
    key("indexScope");
    value(std::string(d.indexScope == IndexScope::Local ? "local" : "global"));
  }
  if (d.tiDbTtl) {
    const auto &ttl = *d.tiDbTtl;
    key("tiDbTtl");
    out << "{\"remove\":";
    value(ttl.remove);
    key("enabled");
    value(ttl.enabled);
    key("jobInterval");
    out << ttl.jobInterval;
    if (ttl.rule) {
      key("column");
      value(ttl.rule->column);
      key("amount");
      out << ttl.rule->amount;
      key("unit");
      value(std::string(intervalUnitName(ttl.rule->unit)));
    }
    key("origin");
    range(ttl.origin);
    out << '}';
  }
  if (!d.distribution.empty()) {
    key("distribution");
    out << '[';
    bool comma = false;
    for (const auto &option : d.distribution) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":";
      value(std::string(distributionOptionName(option.kind)));
      key("value");
      if (const auto *number = std::get_if<std::uint64_t>(&option.value)) out << *number;
      else if (const auto *name = std::get_if<std::string>(&option.value)) value(*name);
      else out << "null";
      key("origin");
      range(option.origin);
      out << '}';
    }
    out << ']';
  }
  if (!d.oceanBaseTableGroupMembers.empty()) {
    key("oceanBaseTableGroupMembers");
    out << '[';
    bool comma = false;
    for (const auto &member : d.oceanBaseTableGroupMembers) {
      if (comma) out << ',';
      comma = true;
      out << "{\"table\":";
      list(member.table);
      key("origin");
      range(member.origin);
      out << '}';
    }
    out << ']';
  }
  if (d.partitionOperation) {
    const auto &operation = *d.partitionOperation;
    key("partitionOperation"); out << "{\"kind\":";
    value(std::string(partitionOperationName(operation.kind)));
    key("all"); value(operation.all);
    key("targets"); list(operation.targets);
    key("count");
    if (operation.count) out << *operation.count; else out << "null";
    if (operation.partitionMethod) {
      const auto method = *operation.partitionMethod;
      key("partitionMethod");
      value(std::string(method == PartitionMethod::Range ? "range" : method == PartitionMethod::List ? "list" : "hash"));
      key("definitions"); partitionDefinitions(operation.definitions);
    }
    key("exchangeTable"); list(operation.exchangeTable);
    key("validation");
    if (operation.validation) value(*operation.validation); else out << "null";
    key("origin"); range(operation.origin);
    out << '}';
  }
  if (d.partition) {
    key("partition");
    mysqlPartition(*d.partition);
  }
  if (!d.postgresSequenceType.empty()) {
    key("postgresSequenceType");
    value(d.postgresSequenceType);
  }
  if (d.openGaussLargeSequence) {
    key("openGaussLargeSequence");
    out << "true";
  }
  if (d.h2SequenceType) {
    key("h2SequenceType");
    type(*d.h2SequenceType);
  }
  if (d.mariaDbSequenceType) {
    key("mariaDbSequenceType");
    type(*d.mariaDbSequenceType);
  }
  if (d.auroraDsqlSequence) auroraDsqlSequence(*d.auroraDsqlSequence, "auroraDsqlSequence");
  sequenceOptions(d.sequenceOptions);
  out << '}';
}

} // namespace quesail::sql::compiler::dump_detail

namespace quesail::sql::compiler {
void dumpDdl(std::ostream &out, const Compilation &c, const ModelDdl &ddl) {
  dump_detail::DdlJson writer(out, c);
  writer.ddl(ddl);
}
void dumpTypeSpec(std::ostream &out, const Compilation &c,
                  const BasicTypeSpec<std::vector<std::string>> &type) {
  dump_detail::DdlJson(out, c).type(type);
}
} // namespace quesail::sql::compiler
