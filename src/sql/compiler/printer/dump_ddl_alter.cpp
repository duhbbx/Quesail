#include "cockroach_index.hpp"
#include "dump_ddl_internal.hpp"
#include "mysql_online_ddl.hpp"
#include "sqlserver_alter_index.hpp"

namespace quesail::sql::compiler::dump_detail {

void DdlJson::ddlAlterAndIndexes(const ModelDdl &d) {
  if (d.db2zTable) db2zTable(*d.db2zTable);
  if (d.db2iObject) {
    const auto &options = *d.db2iObject;
    key("db2iObject");
    out << "{\"systemName\":";
    value(options.systemName);
    if (options.recordFormat) { key("recordFormat"); value(*options.recordFormat); }
    if (options.volatileTable) { key("volatile"); value(*options.volatileTable); }
    out << '}';
  }
  if (d.postgresEnumLabels) {
    key("enumLabels");
    out << '[';
    bool first = true;
    for (const auto &label : *d.postgresEnumLabels) {
      if (!first) out << ',';
      first = false;
      out << "{\"value\":";
      value(label.value);
      key("origin");
      range(label.origin);
      out << '}';
    }
    out << ']';
  }
  if (d.postgresTypeAlter) {
    key("postgresTypeAlter");
    out << "{\"action\":";
    std::visit([&](const auto &change) {
      using Change = std::decay_t<decltype(change)>;
      if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) {
        value(std::string("rename"));
        key("newName"); value(change.newName);
      } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
        value(std::string("set-schema"));
        key("schema"); value(change.schema);
      } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
        value(std::string("owner"));
        key("ownerKind"); out << int(change.kind);
        if (change.name) { key("owner"); value(*change.name); }
      } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
        value(std::string(change.action == PgEnumValueAction::Rename ? "rename-value" : "add-value"));
        key("label"); value(change.label.value);
        key("labelOrigin"); range(change.label.origin);
        if (change.existing) {
          key("existing"); value(change.existing->value);
          key("existingOrigin"); range(change.existing->origin);
          if (change.action != PgEnumValueAction::Rename) {
            key("placement");
            value(std::string(change.action == PgEnumValueAction::InsertBefore ? "before" : "after"));
          }
        }
        key("ifNotExists"); value(change.ifNotExists);
      } else {
        value(std::string("attributes"));
        key("attributes");
        out << '[';
        bool first = true;
        for (const auto &attribute : change) {
          if (!first) out << ',';
          first = false;
          out << "{\"action\":";
          switch (attribute.action) {
          case PgTypeAttributeAction::Add: value(std::string("add")); break;
          case PgTypeAttributeAction::Drop: value(std::string("drop")); break;
          case PgTypeAttributeAction::Retype: value(std::string("retype")); break;
          case PgTypeAttributeAction::Rename: value(std::string("rename")); break;
          }
          key("attribute"); value(attribute.attribute);
          if (attribute.newName) { key("newName"); value(*attribute.newName); }
          if (attribute.type) { key("type"); type(*attribute.type); }
          if (!attribute.collation.empty()) { key("collation"); list(attribute.collation); }
          key("ifExists"); value(attribute.ifExists);
          key("behavior"); out << int(attribute.behavior);
          key("origin"); range(attribute.origin);
          out << '}';
        }
        out << ']';
      }
    }, *d.postgresTypeAlter);
    out << '}';
  }
  if (d.duckDbMacro) {
    key("duckDbMacro");
    out << "{\"table\":" << (d.duckDbMacro->table ? "true" : "false")
        << ",\"functionKeyword\":" << (d.duckDbMacro->functionKeyword ? "true" : "false")
        << ",\"parameters\":[";
    bool first = true;
    for (const auto &parameter : d.duckDbMacro->parameters) {
      if (!first) out << ',';
      first = false;
      out << "{\"name\":";
      value(parameter.name);
      if (parameter.type) {
        key("type");
        type(*parameter.type);
      }
      key("defaultValue");
      out << parameter.defaultValue;
      key("origin");
      range(parameter.origin);
      out << '}';
    }
    out << "]}";
  }
  key("indexedTable");
  list(d.indexedTable);
  key("indexMethod");
  list(d.indexMethod);
  if (d.dorisIndex) dorisIndex(*d.dorisIndex);
  if (d.starRocksIndex) starRocksIndex(*d.starRocksIndex);
  if (d.mysqlIndexMethod != TableIndexMethod::Default) {
    key("mysqlIndexMethod");
    value(std::string(d.mysqlIndexMethod == TableIndexMethod::Btree ? "BTREE" : "HASH"));
  }
  if (d.mysqlIndexComment) {
    key("mysqlIndexComment");
    value(*d.mysqlIndexComment);
  }
  if (!d.mysqlAlterDirectives.empty()) {
    key("mysqlAlterDirectives");
    out << '[';
    bool first = true;
    for (const auto &directive : d.mysqlAlterDirectives) {
      if (!first) out << ',';
      first = false;
      out << '{';
      if (const auto *algorithm = std::get_if<MySqlAlterAlgorithm>(&directive.value)) {
        out << "\"algorithm\":";
        value(std::string(mysqlAlterAlgorithmName(*algorithm)));
      } else {
        out << "\"lock\":";
        value(std::string(mysqlAlterLockName(std::get<MySqlAlterLock>(directive.value))));
      }
      key("origin"); range(directive.origin);
      out << '}';
    }
    out << ']';
  }
  if (const auto &placement = d.sqlServerTablePlacement) {
    key("sqlServerTablePlacement"); out << '{';
    out << "\"dataSpace\":";
    value(placement->dataSpace);
    key("partitionColumn"); value(placement->partitionColumn);
    key("range"); range(placement->origin);
    out << '}';
  }
  if (d.sqlServerTableSwitch) {
    const auto &command = *d.sqlServerTableSwitch;
    key("sqlServerTableSwitch"); out << '{';
    out << "\"target\":";
    list(command.target);
    key("sourcePartition"); out << command.sourcePartition;
    key("targetPartition"); out << command.targetPartition;
    key("range"); range(command.origin);
    if (command.wait) {
      key("wait"); out << "{\"duration\":" << command.wait->duration;
      key("minutes"); value(command.wait->minutes);
      key("abort"); value(std::string(sqlServerIndexWaitAbortName(command.wait->abort)));
      out << '}';
    }
    out << '}';
  }
  if (d.sqlServerAlterIndex) {
    const auto &action = *d.sqlServerAlterIndex;
    key("sqlServerAlterIndex");
    out << "{\"action\":";
    value(std::string(sqlServerIndexActionName(action.action)));
    key("allPartitions"); value(action.allPartitions);
    key("partition"); out << action.partition;
    key("resumable"); value(action.resumable);
    key("options"); out << '[';
    bool first = true;
    for (const auto &option : action.options) {
      if (!first) out << ',';
      first = false;
      out << "{\"kind\":";
      value(std::string(sqlServerIndexOptionName(option.kind)));
      key("value");
      if (option.kind == SqlServerIndexOptionKind::WaitAtLowPriority) out << "null";
      else if (const auto *toggle = std::get_if<bool>(&option.value)) value(*toggle);
      else if (const auto *number = std::get_if<unsigned>(&option.value)) out << *number;
      else value(std::string(sqlServerIndexCompressionName(std::get<SqlServerIndexCompression>(option.value))));
      if (option.minutes) { key("minutes"); value(true); }
      if (option.wait) {
        key("wait"); out << "{\"duration\":" << option.wait->duration;
        key("minutes"); value(option.wait->minutes);
        key("abort"); value(std::string(sqlServerIndexWaitAbortName(option.wait->abort)));
        out << '}';
      }
      if (!option.partitions.empty()) {
        key("partitions"); out << '[';
        bool firstPartition = true;
        for (const auto &partition : option.partitions) {
          if (!firstPartition) out << ',';
          firstPartition = false;
          out << '[' << partition.first;
          if (partition.second) out << ',' << *partition.second;
          out << ']';
        }
        out << ']';
      }
      key("origin"); range(option.origin);
      out << '}';
    }
    out << "]}";
  }
  key("likeTable");
  list(d.likeTable);
  if (d.virtualTable) {
    key("virtualTable");
    out << "{\"module\":";
    value(d.virtualTable->module);
    key("argumentList");
    value(d.virtualTable->argumentList);
    key("arguments");
    out << '[';
    for (std::size_t i = 0; i < d.virtualTable->arguments.size(); ++i) {
      if (i) out << ',';
      const auto &arg = d.virtualTable->arguments[i];
      out << "{\"payload\":";
      value(arg.payload);
      key("origin");
      range(arg.origin);
      out << '}';
    }
    out << "]}";
  }
  key("names");
  out << '[';
  bool comma = false;
  for (const auto &n : d.names) {
    if (comma)
      out << ',';
    comma = true;
    list(n);
  }
  out << ']';
  key("renames");
  out << '[';
  comma = false;
  for (const auto &pair : d.renames) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"from\":";
    list(pair.first);
    key("to");
    list(pair.second);
    out << '}';
  }
  out << ']';
  key("columns");
  list(d.columns);
  key("includeColumns");
  list(d.includeColumns);
  key("definitions");
  out << '[';
  comma = false;
  for (const auto &col : d.definitions) {
    if (comma)
      out << ',';
    comma = true;
    column(col);
  }
  out << ']';
  key("constraints");
  out << '[';
  comma = false;
  for (const auto &k : d.constraints) {
    if (comma)
      out << ',';
    comma = true;
    constraint(k);
  }
  out << ']';
  key("actions");
  out << '[';
  comma = false;
  for (const auto &a : d.actions) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"kind\":" << int(a.kind);
    if (a.kind == AlterKind::PostgresTriggerMode || a.kind == AlterKind::PostgresRuleMode) {
      out << ",\"fireMode\":" << int(a.fireMode);
      if (a.kind == AlterKind::PostgresTriggerMode)
        out << ",\"triggerSelector\":" << int(a.triggerSelector);
    }
    postgresForeignOptions(a.postgresForeignOptions);
    if (a.auroraDsqlStorage) auroraDsqlStorage(*a.auroraDsqlStorage);
    if (a.cnosDbCodec) {
      key("cnosDbCodec"); value(a.cnosDbCodec->name);
      key("cnosDbCodecRange"); range(a.cnosDbCodec->origin);
    }
    if (a.auroraDsqlDeferrable) { key("deferrable"); value(a.auroraDsqlDeferrable); }
    if (a.auroraDsqlInitiallyDeferred) { key("initiallyDeferred"); value(a.auroraDsqlInitiallyDeferred); }
    if (a.kind == AlterKind::PostgresReplicaIdentity)
      out << ",\"replicaIdentity\":" << int(a.replicaIdentity);
    key("name");
    value(a.name);
    key("newName");
    value(a.newName);
    key("column");
    if (a.column)
      column(*a.column);
    else
      out << "null";
    if (a.mysqlPlacement) {
      key("mysqlPlacement");
      out << "{\"first\":";
      value(a.mysqlPlacement->kind == MySqlColumnPosition::First);
      key(a.mysqlPlacement->kind == MySqlColumnPosition::Before ? "before" : "after");
      value(a.mysqlPlacement->anchor);
      key("origin"); range(a.mysqlPlacement->origin);
      out << '}';
    }
    if (a.dorisChange && a.dorisChange->group) {
      key("dorisAddGroup"); range(*a.dorisChange->group);
    }
    if (const auto &change = a.dorisChange; change && (!change->group || change->group->end == a.origin.end)) {
      if (!change->order.empty()) {
        key("dorisColumnOrder"); out << '[';
        bool comma = false;
        for (const auto &field : change->order) {
          if (comma) out << ',';
          comma = true;
          value(field);
        }
        out << ']';
      }
      key("dorisChangeRange"); range(change->origin);
      if (change->first) { key("first"); value(true); }
      if (change->after) { key("after"); value(*change->after); }
      if (change->rollup) { key("rollup"); value(*change->rollup); }
      if (!change->properties.empty()) {
        key("dorisProperties"); out << '{';
        bool comma = false;
        for (const auto &[name, setting] : change->properties) {
          if (comma) out << ',';
          comma = true;
          value(name); out << ':'; value(setting);
        }
        out << '}';
      }
    }
    if (a.columnVisibility) {
      key("columnVisible");
      value(a.columnVisibility->visible);
    }
    key("constraint");
    if (a.constraint)
      constraint(*a.constraint);
    else
      out << "null";
    key("type");
    if (a.type)
      type(*a.type);
    else
      out << "null";
    key("value");
    out << a.value;
    key("defaultParenthesized");
    value(a.defaultParenthesized);
    if (a.defaultOnNull) { key("defaultOnNull"); value(true); }
    key("nullable");
    value(a.nullable);
    key("dropBehavior");
    out << int(a.dropBehavior);
    if (a.oracleConstraintDropOnline) { key("oracleConstraintDropOnline"); value(true); }
    if (const auto &state = a.constraintModification) {
      key("constraintModification");
      out << "{\"initiallyDeferred\":";
      value(state->initiallyDeferred);
      key("rely"); value(state->rely);
      key("enabled"); value(state->enabled);
      key("validateExisting"); value(state->validateExisting);
      out << '}';
    }
    if (const auto &change = a.mysqlTableCharacterSet) {
      key("mysqlTableCharacterSet");
      out << "{\"convertsColumns\":";
      value(change->convertsColumns);
      key("databaseDefault"); value(change->databaseDefault);
      key("characterSet"); value(change->characterSet);
      key("collation"); value(change->collation);
      out << '}';
    }
    if (a.constraintIndexDrop != ConstraintIndexDrop::Default) {
      key("constraintIndexDrop");
      value(std::string(a.constraintIndexDrop == ConstraintIndexDrop::Keep ? "keep" : "drop"));
    }
    key("ifExists");
    value(a.ifExists);
    key("ifNotExists");
    value(a.ifNotExists);
    if (a.index) {
      key("index");
      tableIndex(*a.index);
    }
    if (a.indexVisibility) mysqlIndexVisibility(*a.indexVisibility);
    if (a.postgresNotValid) {
      key("notValid");
      range(*a.postgresNotValid);
    }
    if (a.mysqlIndexKeysEnabled) {
      key("mysqlIndexKeysEnabled");
      value(*a.mysqlIndexKeysEnabled);
    }
    if (a.tableConstraintMode) {
      key("tableConstraintMode");
      out << "{\"enabled\":" << (a.tableConstraintMode->enabled ? "true" : "false") << ",\"names\":";
      list(a.tableConstraintMode->names);
      if (a.tableConstraintMode->validateExisting) {
        key("validateExisting");
        value(*a.tableConstraintMode->validateExisting);
      }
      out << '}';
    }
    if (a.tableTriggerMode) {
      key("tableTriggerMode");
      out << "{\"enabled\":" << (a.tableTriggerMode->enabled ? "true" : "false") << ",\"names\":";
      list(a.tableTriggerMode->names);
      out << '}';
    }
    if (a.checkEnforced) {
      key("checkEnforced");
      value(*a.checkEnforced);
    }
    key("origin");
    range(a.origin);
    out << '}';
  }
  out << ']';
  key("keys");
  out << '[';
  comma = false;
  for (const auto &k : d.keys) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << k.expression
        << ",\"prefixLength\":" << k.prefixLength << ",\"nulls\":";
    value(k.nulls);
    out << ",\"descending\":";
    value(k.descending);
    mysqlKeyLocation(k);
    if (k.mysqlExpressionKey) {
      key("mysqlExpressionKey");
      value(true);
    }
    if (k.mysqlNdbIgnoredPrefix) {
      key("mysqlNdbIgnoredPrefix");
      out << k.mysqlNdbIgnoredPrefix;
    }
    if (k.yugabyteOrder != YugabyteIndexOrder::Implicit) {
      key("yugabyteOrder");
      value(std::string(k.yugabyteOrder == YugabyteIndexOrder::Hash ? "HASH" :
                        k.yugabyteOrder == YugabyteIndexOrder::Ascending ? "ASC" : "DESC"));
    }
    if (k.yugabyteHashGroupSize) {
      key("yugabyteHashGroupSize");
      out << k.yugabyteHashGroupSize;
    }
    if (!k.collation.empty()) {
      key("collation");
      list(k.collation);
      key("collationOrigin");
      range(k.collationOrigin);
    }
    if (!k.operatorClass.empty()) {
      key("operatorClass");
      list(k.operatorClass);
      key("operatorClassOptions");
      indexOptions(k.operatorClassOptions);
    }
    out << '}';
  }
  out << ']';
  if (d.postgresIndexConcurrently) {
    key("indexConcurrently");
    value(true);
  }
  if (const auto &index = d.cockroachIndex) {
    key("cockroachIndex");
    out << "{\"prefix\":";
    value(std::string(index->prefix == CockroachIndexPrefix::Inverted ? "INVERTED" :
                      index->prefix == CockroachIndexPrefix::Vector ? "VECTOR" : "INDEX"));
    key("range"); range(index->origin);
    if (!index->targets.empty()) {
      key("indexTargets");
      out << '[';
      bool comma = false;
      for (const auto &target : index->targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"owner\":";
        list(target.owner);
        key("range"); range(target.origin);
        out << '}';
      }
      out << ']';
    }
    if (index->renameTo) {
      key("renameTo"); value(*index->renameTo);
      key("renameRange"); range(index->renameOrigin);
    }
    if (index->stored != CockroachStoredColumns::None) {
      key("stored"); value(std::string(cockroachStoredName(index->stored)));
    }
    if (index->hashSharded) {
      key("hashSharded"); value(true);
      key("hashRange"); range(index->hashOrigin);
      if (index->bucketCount) {
        key("bucketCount"); out << *index->bucketCount;
        key("bucketRange"); range(index->bucketOrigin);
        key("legacyBucketCount"); value(index->legacyBucketCount);
      }
      if (!index->shardColumns.empty()) { key("shardColumns"); list(index->shardColumns); }
    }
    if (index->visibility != CockroachVisibility::Default) {
      key("visibility"); value(std::string(cockroachVisibilityName(index->visibility)));
      key("visibilityRange"); range(index->visibilityOrigin);
      if (!index->fraction.empty()) { key("fraction"); value(index->fraction); }
    }
    out << '}';
  }
  if (d.yugabyteIndexNonconcurrently) {
    key("yugabyteIndexNonconcurrently");
    value(true);
  }
  if (d.postgresRefresh) {
    key("postgresRefresh");
    out << "{\"concurrently\":";
    value(d.postgresRefresh->concurrently);
    key("withData"); value(d.postgresRefresh->withData);
    key("range"); range(d.postgresRefresh->origin);
    out << '}';
  }
  if (d.oraclePartition) oraclePartition(*d.oraclePartition);
  if (d.oraclePartitionOperation) oraclePartitionOperation(*d.oraclePartitionOperation);
  if (d.postgresPartition) {
    key("postgresPartition");
    const auto &partition = *d.postgresPartition;
    out << "{\"strategy\":";
    value(std::string(pgPartitionStrategyName(partition.strategy)));
    out << ",\"keys\":[";
    bool keyComma = false;
    for (const auto &part : partition.keys) {
      if (keyComma) out << ',';
      keyComma = true;
      out << "{\"column\":";
      value(part.column);
      out << ",\"expression\":" << part.expression << ",\"collation\":";
      list(part.collation);
      out << ",\"operatorClass\":";
      list(part.operatorClass);
      out << '}';
    }
    out << "]}";
  }
  if (d.postgresPartitionLink) {
    const auto &link = *d.postgresPartitionLink;
    key("postgresPartitionLink");
    out << "{\"action\":" << int(link.action) << ",\"relation\":";
    list(link.relation);
    if (link.polarSkipConstraintValidation) {
      key("polarSkipConstraintValidation");
      range(*link.polarSkipConstraintValidation);
    }
    if (link.bounds) {
      const auto &bounds = *link.bounds;
      out << ",\"bounds\":{\"kind\":" << int(bounds.kind);
      if (bounds.kind == PgPartitionBoundKind::Hash)
        out << ",\"modulus\":" << bounds.modulus << ",\"remainder\":" << bounds.remainder;
      const auto endpoint = [&](const char *label, const auto &values) {
        if (values.empty()) return;
        key(label);
        out << '[';
        bool comma = false;
        for (const auto &datum : values) {
          if (comma) out << ',';
          comma = true;
          out << "{\"kind\":" << int(datum.kind) << ",\"expression\":" << datum.expression << '}';
        }
        out << ']';
      };
      endpoint("lower", bounds.lower);
      endpoint("upper", bounds.upper);
      out << '}';
    }
    out << '}';
  }
  if (const auto &space = d.mySqlTablespace) {
    key("mySqlInnoDbTablespace");
    out << "{\"undo\":";
    value(space->undo);
    key("renamed"); value(space->renamed);
    key("file"); value(space->file);
    key("comment"); value(space->comment);
    key("engineAttribute"); value(space->engineAttribute);
    key("engineWritten"); value(space->engineWritten);
    key("waitWritten"); value(space->waitWritten);
    key("autoextend"); if (space->autoextend) out << *space->autoextend; else out << "null";
    key("blockSize"); if (space->blockSize) out << *space->blockSize; else out << "null";
    key("encrypted"); value(space->encrypted);
    key("active"); value(space->active);
    key("range"); range(space->origin);
    out << '}';
  }
  if (const auto &inheritance = d.postgresInheritance) {
    key("postgresInheritance");
    out << '[';
    bool separator = false;
    for (const auto &parent : inheritance->parents) {
      if (separator) out << ',';
      separator = true;
      out << "{\"relation\":";
      list(parent.name);
      key("range"); range(parent.origin);
      out << '}';
    }
    out << ']';
  }
  if (const auto &move = d.postgresTablespaceMove) {
    key("postgresTablespaceMove");
    out << "{\"from\":";
    value(move->from);
    key("to"); value(move->to);
    key("nowait"); value(move->nowait);
    key("owners");
    out << '[';
    bool separator = false;
    for (const auto &role : move->owners) {
      if (separator) out << ',';
      separator = true;
      out << "{\"kind\":" << int(role.kind);
      key("name"); value(role.name);
      out << '}';
    }
    out << ']';
    key("range"); range(move->origin);
    out << '}';
  }
  if (d.postgresAlterScope != PgAlterTableScope::Implicit)
    out << ",\"postgresAlterScope\":" << int(d.postgresAlterScope);
  if (d.postgresIndexOnly) {
    key("indexOnly");
    value(true);
  }
  if (d.postgresIndexDescendants) {
    key("indexDescendants");
    value(true);
  }
  if (d.postgresIndexNullsDistinct) {
    key("indexNullsDistinct");
    value(*d.postgresIndexNullsDistinct);
  }
  if (!d.postgresIndexStorage.empty()) {
    key("indexStorage");
    indexOptions(d.postgresIndexStorage);
  }
  if (d.oracleIndex) {
    const auto &index = *d.oracleIndex;
    key("oracleIndex");
    out << "{\"operation\":"; value(std::string(oracleIndexOperationName(index.operation)));
    key("range"); range(index.origin);
    key("bitmap"); value(index.bitmap);
    if (index.partition) {
      key("partition"); value(*index.partition);
      key("subpartition"); value(index.subpartition);
    }
    if (index.rename) { key("rename"); value(*index.rename); }
    key("options"); out << '[';
    bool comma = false;
    for (const auto &option : index.options) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":"; value(std::string(oracleIndexOptionName(option.kind)));
      key("value");
      std::visit([&](const auto &setting) {
        using Value = std::decay_t<decltype(setting)>;
        if constexpr (std::is_same_v<Value, std::monostate>) value(true);
        else if constexpr (std::is_same_v<Value, unsigned>) out << setting;
        else if constexpr (std::is_same_v<Value, OracleIndexParallel>) {
          out << "{\"mode\":" << int(setting.mode);
          if (setting.degree) { key("degree"); out << setting.degree; }
          out << '}';
        } else if constexpr (std::is_same_v<Value, OracleIndexCompression>) {
          out << "{\"mode\":"; value(std::string(oracleIndexCompressionName(setting.mode)));
          if (setting.prefix) { key("prefix"); out << *setting.prefix; }
          out << '}';
        } else value(setting);
      }, option.value);
      key("range"); range(option.origin);
      out << '}';
    }
    out << "]}";
  }
  if (d.oracleDomainIndex) {
    const auto &index = *d.oracleDomainIndex;
    key("oracleDomainIndex");
    out << "{\"type\":"; list(index.type);
    key("range"); range(index.origin);
    key("local"); value(index.local);
    key("online"); value(index.online);
    key("unusable"); value(index.unusable);
    key("parallelism"); out << int(index.parallelism);
    if (index.degree) { key("degree"); out << index.degree; }
    if (index.parameters) { key("parameters"); value(*index.parameters); }
    key("filterColumns"); out << '[';
    for (std::size_t i = 0; i < index.filterColumns.size(); ++i) {
      if (i) out << ',';
      out << index.filterColumns[i];
    }
    out << ']';
    key("orderColumns"); out << '[';
    bool comma = false;
    for (const auto &order : index.orderColumns) {
      if (comma) out << ',';
      comma = true;
      out << "{\"column\":" << order.column;
      key("descending"); value(order.descending);
      out << '}';
    }
    out << ']';
    key("partitions"); out << '[';
    comma = false;
    for (const auto &partition : index.partitions) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":"; value(partition.name);
      key("range"); range(partition.origin);
      if (partition.parameters) { key("parameters"); value(*partition.parameters); }
      out << '}';
    }
    out << "]}";
  }
  if (d.mysqlSpecialIndex) mysqlSpecialIndex(*d.mysqlSpecialIndex);
  if (d.mysqlIndexVisibility) mysqlIndexVisibility(*d.mysqlIndexVisibility);
  key("tableIndexes");
  out << '[';
  comma=false;
  for (const auto &index:d.tableIndexes) {
    if (comma) out << ',';
    comma=true;
    tableIndex(index);
  }
  out << ']';
  if (!d.sqlServerLocalIndexes.empty()) {
    key("sqlServerLocalIndexes");
    out << '[';
    bool separator = false;
    for (const auto &index : d.sqlServerLocalIndexes) {
      if (separator) out << ',';
      separator = true;
      out << "{\"name\":"; value(index.name);
      key("range"); range(index.origin);
      key("unique"); value(index.unique);
      key("explicitKeys"); value(index.explicitKeys);
      if (index.hashBuckets) { key("hashBuckets"); out << index.hashBuckets->count; }
      if (index.clustering != PrimaryKeyClustering::Unspecified) {
        key("clustering"); value(std::string(index.clustering == PrimaryKeyClustering::Clustered ? "clustered" : "nonclustered"));
      }
      if (index.inlineColumn) { key("inlineColumn"); out << *index.inlineColumn; }
      const auto columns = [&](const char *field, const auto &items) {
        key(field);
        out << '[';
        bool comma = false;
        for (const auto &column : items) {
          if (comma) out << ',';
          comma = true;
          out << "{\"column\":"; value(column.name);
          key("range"); range(column.origin);
          if (column.descending) { key("descending"); value(*column.descending); }
          out << '}';
        }
        out << ']';
      };
      columns("keys", index.keys);
      if (!index.included.empty()) columns("included", index.included);
      out << '}';
    }
    out << ']';
  }
  if (d.sqlServerMemoryOptimization) {
    key("sqlServerMemoryOptimized"); value(d.sqlServerMemoryOptimization->enabled);
    key("sqlServerMemoryOptimizationRange"); range(d.sqlServerMemoryOptimization->origin);
  }
  key("truncateTargets");
  out << '[';
  comma = false;
  for (const auto &target : d.truncateTargets) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"name\":";
    list(target.name);
    key("only");
    value(target.only);
    key("descendants");
    value(target.descendants);
    out << '}';
  }
  out << ']';
  key("predicate");
  out << d.predicate;
  key("commentValue");
  out << d.commentValue;
  if (d.commentColumn) {
    key("commentColumn");
    value(*d.commentColumn);
  }
  if (!d.routineIdentities.empty()) {
    key("routineIdentities");
    out << '[';
    for (std::size_t i = 0; i < d.routineIdentities.size(); ++i) {
      if (i) out << ',';
      const auto &signature = d.routineIdentities[i];
      if (!signature) { out << "null"; continue; }
      out << '[';
      for (std::size_t j = 0; j < signature->arguments.size(); ++j) {
        if (j) out << ',';
        const auto &argument = signature->arguments[j];
        out << "{\"mode\":" << int(argument.mode);
        if (argument.name) { key("name"); value(*argument.name); }
        key("type");
        type(argument.type);
        out << '}';
      }
      out << ']';
    }
    out << ']';
  }
}

} // namespace quesail::sql::compiler::dump_detail
