#include "parser.hpp"
#include "oracle_partition.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <algorithm>
namespace quesail::sql::compiler {
namespace {
template <class T>
std::shared_ptr<T> cloneShared(const std::shared_ptr<const T> &ptr) {
  return std::make_shared<T>(*ptr);
}
} // namespace

std::size_t typeSyntaxBytes(const BasicTypeSpec<std::vector<std::string>> &syntax) {
  std::size_t bytes = sizeof(syntax) + syntax.nameQuoted.size();
  for (const auto &name : syntax.name) bytes += sizeof(name) + name.size();
  for (const auto &argument : syntax.arguments) bytes += sizeof(argument) + argument.value.size();
  for (const auto &modifier : syntax.modifiers) bytes += sizeof(modifier) + modifier.size();
  if (syntax.lengthSemantics) bytes += syntax.lengthSemantics->size();
  if (syntax.intervalType) bytes += sizeof(IntervalSpec);
  if (syntax.sqlServerXml) {
    bytes += sizeof(*syntax.sqlServerXml);
    for (const auto &part : syntax.sqlServerXml->collection) bytes += sizeof(part) + part.size();
  }
  if (syntax.structured) {
    bytes += sizeof(*syntax.structured);
    for (const auto &comment : syntax.structured->fieldComments)
      bytes += sizeof(comment) + (comment ? comment->size() : 0);
    for (const auto &field : syntax.structured->fields) bytes += typeSyntaxBytes(field);
    for (const auto &name : syntax.structured->names)
      for (const auto &part : name) bytes += sizeof(part) + part.size();
  }
  return bytes;
}

void collectDdlExpressions(const ModelDdl &d, std::vector<ExprId> &work) {
  if (d.couchbaseNamespace) work.push_back(d.couchbaseNamespace->options);
  if (d.couchbaseIndex) {
    const auto &index = *d.couchbaseIndex;
    work.push_back(index.options);
    work.insert(work.end(), index.hashPartitionKeys.begin(), index.hashPartitionKeys.end());
    for (const auto &entry : index.build)
      if (const auto *value = std::get_if<ExprId>(&entry.value)) work.push_back(*value);
  }
  const auto constraint = [&](const auto &k) { work.push_back(k.check); };
  const auto partitionValues = [&](const auto &definitions) {
    for (const auto &definition : definitions)
      for (const auto &tuple : definition.values)
        for (const auto &value : tuple) work.push_back(value.expression);
  };
  const auto partitionExpressions = [&](const auto &partition) {
    if (!partition) return;
    work.push_back(partition->keyExpression);
    if (partition->subpartition) work.push_back(partition->subpartition->keyExpression);
    partitionValues(partition->definitions);
  };
  const auto indexKeys = [&](const auto &index) {
    if (index.polarDbX) partitionExpressions(index.polarDbX->partition);
    work.push_back(index.predicate);
    for (const auto &key : index.keys) {
      work.push_back(key.expression);
      work.push_back(key.prefixLength);
    }
  };
  const auto column = [&](const auto &col) {
    work.push_back(col.defaultValue);
    work.push_back(col.generated);
    work.push_back(col.identityStart);
    work.push_back(col.identityIncrement);
    if (col.auroraDsqlIdentity)
      for (const auto &option : col.auroraDsqlIdentity->identityOptions)
        work.push_back(option.second);
    for (const auto &k : col.constraints) constraint(k);
  };
  for (const auto &col : d.definitions) column(col);
  if (d.tdengineSubtable)
    work.insert(work.end(), d.tdengineSubtable->values.begin(), d.tdengineSubtable->values.end());
  for (const auto &tag : d.tdengineTags) column(tag);
  if (d.kwDbTimeSeriesTable)
    for (const auto &tag : d.kwDbTimeSeriesTable->tags) column(tag);
  if (d.mppLayout) work.push_back(d.mppLayout->segmentation);
  if (d.transwarpLayout)
    for (const auto &partition : d.transwarpLayout->partitionColumns) column(partition);
  if (d.sunDbLayout)
    for (const auto &shard : d.sunDbLayout->shards)
      work.insert(work.end(), shard.values.begin(), shard.values.end());
  if (d.goldenDistribution)
    for (const auto &shard : d.goldenDistribution->shards)
      work.insert(work.end(), shard.bound.begin(), shard.bound.end());
  if (d.xuguPartitions) {
    const auto &partition = *d.xuguPartitions;
    const auto collect = [&](const auto &level) {
      for (const auto &entry : level.entries)
        work.insert(work.end(), entry.values.begin(), entry.values.end());
    };
    collect(partition.primary);
    if (partition.secondary) collect(*partition.secondary);
  }
  if (d.gbase8sLayout && d.gbase8sLayout->fragmentation)
    for (const auto &entry : d.gbase8sLayout->fragmentation->entries)
      work.push_back(entry.predicate);
  if (d.risingWaveWatermark) work.push_back(d.risingWaveWatermark->expression);
  if (d.flinkLayout && d.flinkLayout->watermark) work.push_back(d.flinkLayout->watermark->expression);
  if (d.phoenixLayout)
    work.insert(work.end(), d.phoenixLayout->splitPoints.begin(), d.phoenixLayout->splitPoints.end());
  if (d.lakehouseLayout) {
    const auto &layout = *d.lakehouseLayout;
    work.insert(work.end(), layout.clustering.begin(), layout.clustering.end());
    work.insert(work.end(), layout.partitionExpressions.begin(), layout.partitionExpressions.end());
  }
  if (d.yellowbrickLayout)
    for (const auto &partition : d.yellowbrickLayout->partitions) {
      work.push_back(partition.start);
      work.push_back(partition.end);
      work.push_back(partition.step);
    }
  if (d.athenaPartitionChange)
    for (const auto &partition : d.athenaPartitionChange->partitions)
      for (const auto &key : partition.keys) work.push_back(key.value);
  if (d.trino) {
    work.push_back(d.trino->gracePeriod);
    for (const auto &property : d.trino->properties) work.push_back(property.value);
    for (const auto &entry : d.trino->columnProperties)
      for (const auto &property : entry.second) work.push_back(property.value);
  }
  for (const auto &k : d.constraints) constraint(k);
  for (const auto &a : d.actions) {
    work.push_back(a.value);
    if (a.column) column(*a.column);
    if (a.constraint) constraint(*a.constraint);
    if (a.index) indexKeys(*a.index);
  }
  for (const auto &key : d.keys) {
    work.push_back(key.expression);
    work.push_back(key.prefixLength);
  }
  if (d.oracleDomainIndex) {
    for (const auto colExpr : d.oracleDomainIndex->filterColumns) work.push_back(colExpr);
    for (const auto &order : d.oracleDomainIndex->orderColumns) work.push_back(order.column);
  }
  for (const auto &point : d.yugabyteSplitPoints)
    for (const auto &bound : point.bounds) work.push_back(bound.expression);
  for (const auto &index : d.tableIndexes) indexKeys(index);
  for (const auto &option : d.sequenceOptions) work.push_back(option.second);
  if (d.auroraDsqlSequence)
    for (const auto &option : d.auroraDsqlSequence->identityOptions) work.push_back(option.second);
  partitionExpressions(d.partition);
  if (d.polarDbXIndex) partitionExpressions(d.polarDbXIndex->partition);
  if (d.partitionOperation) partitionValues(d.partitionOperation->definitions);
  if (d.oraclePartition)
    visitOraclePartitionExpressions(*d.oraclePartition, [&](ExprId expression) { work.push_back(expression); });
  if (d.oraclePartitionOperation)
    visitOraclePartitionOperationExpressions(*d.oraclePartitionOperation,
                                             [&](ExprId expression) { work.push_back(expression); });
  if (d.postgresPartition)
    for (const auto &key : d.postgresPartition->keys) work.push_back(key.expression);
  if (d.postgresPartitionLink && d.postgresPartitionLink->bounds) {
    const auto &bounds = *d.postgresPartitionLink->bounds;
    for (const auto &datum : bounds.lower) work.push_back(datum.expression);
    for (const auto &datum : bounds.upper) work.push_back(datum.expression);
  }
  if (d.fireboltTable) {
    work.insert(work.end(), d.fireboltTable->partitions.begin(), d.fireboltTable->partitions.end());
    for (const auto &option : d.fireboltTable->options) work.push_back(option.expression);
  }
  if (d.synapseTable && d.synapseTable->partition)
    for (const auto bound : d.synapseTable->partition->boundaries) work.push_back(bound);
  if (d.crateTable)
    for (const auto &setting : d.crateTable->settings) work.push_back(setting.expression);
  if (d.ydbTable)
    for (const auto &setting : d.ydbTable->settings) work.push_back(setting.expression);
  if (d.monetDbTable) work.push_back(d.monetDbTable->key);
  if (d.monetDbLink) {
    work.push_back(d.monetDbLink->lower);
    work.push_back(d.monetDbLink->upper);
    work.insert(work.end(), d.monetDbLink->values.begin(), d.monetDbLink->values.end());
  }
  if (d.sqlServerAlterIndex) work.push_back(d.sqlServerAlterIndex->partition);
  if (d.sqlServerTableSwitch) {
    work.push_back(d.sqlServerTableSwitch->sourcePartition);
    work.push_back(d.sqlServerTableSwitch->targetPartition);
  }
  work.push_back(d.predicate);
  work.push_back(d.commentValue);
  if (d.duckDbMacro)
    for (const auto &parameter : d.duckDbMacro->parameters)
      work.push_back(parameter.defaultValue);
  if (d.verticaProjection) {
    work.push_back(d.verticaProjection->lower);
    work.push_back(d.verticaProjection->upper);
  }
  if (d.snowflakeClone && d.snowflakeClone->snapshot)
    work.push_back(d.snowflakeClone->snapshot->value);
  if (d.tiDbTtl) {
    if (d.tiDbTtl->rule) work.push_back(d.tiDbTtl->rule->amount);
    work.push_back(d.tiDbTtl->jobInterval);
  }
}

ModelDdl lowerDdl(const Compilation &c, StatementKind kind, const ModelDdl &in,
                  const std::unordered_map<ExprId, ExprId> &ids) {
  ModelDdl out = in;
  const auto id = [&](ExprId e) -> ExprId { return e ? ids.at(e) : 0; };
  const auto remapVec = [&](std::vector<ExprId> &values) {
    for (auto &v : values) v = id(v);
  };
  const auto remapConstraint = [&](BasicConstraint<std::string, std::vector<std::string>> &k) {
    k.check = id(k.check);
  };
  const auto remapSequence = [&](std::shared_ptr<const BasicAuroraDsqlSequence<std::vector<std::string>>> &ptr) {
    if (!ptr || ptr->identityOptions.empty()) return;
    auto copy = cloneShared(ptr);
    for (auto &option : copy->identityOptions) option.second = id(option.second);
    ptr = std::move(copy);
  };
  const auto remapPartitionValues = [&](std::vector<PartitionDefinition<std::string>> &definitions) {
    for (auto &definition : definitions)
      for (auto &tuple : definition.values)
        for (auto &value : tuple) value.expression = id(value.expression);
  };
  const auto remapPartition = [&](BasicTablePartition<std::string> &partition) {
    partition.keyExpression = id(partition.keyExpression);
    if (partition.subpartition)
      partition.subpartition->keyExpression = id(partition.subpartition->keyExpression);
    remapPartitionValues(partition.definitions);
  };
  const auto remapPolarDbX = [&](std::shared_ptr<const BasicPolarDbXIndex<std::string>> &ptr) {
    if (!ptr || !ptr->partition) return;
    auto copy = cloneShared(ptr);
    remapPartition(*copy->partition);
    ptr = std::move(copy);
  };
  const auto remapIndex = [&](BasicTableIndex<std::string> &index) {
    remapPolarDbX(index.polarDbX);
    index.predicate = id(index.predicate);
    for (auto &key : index.keys) {
      key.expression = id(key.expression);
      key.prefixLength = id(key.prefixLength);
    }
  };
  const auto remapColumn = [&](BasicColumnSpec<std::string, std::vector<std::string>> &col) {
    col.defaultValue = id(col.defaultValue);
    col.generated = id(col.generated);
    col.identityStart = id(col.identityStart);
    col.identityIncrement = id(col.identityIncrement);
    remapSequence(col.auroraDsqlIdentity);
    for (auto &k : col.constraints) remapConstraint(k);
  };

  if (out.couchbaseNamespace) out.couchbaseNamespace->options = id(out.couchbaseNamespace->options);
  if (out.couchbaseIndex) {
    out.couchbaseIndex->options = id(out.couchbaseIndex->options);
    remapVec(out.couchbaseIndex->hashPartitionKeys);
    for (auto &entry : out.couchbaseIndex->build)
      if (auto *value = std::get_if<ExprId>(&entry.value)) *value = id(*value);
  }
  for (auto &col : out.definitions) remapColumn(col);
  if (out.tdengineSubtable) remapVec(out.tdengineSubtable->values);
  for (auto &tag : out.tdengineTags) remapColumn(tag);
  if (out.kwDbTimeSeriesTable)
    for (auto &tag : out.kwDbTimeSeriesTable->tags) remapColumn(tag);
  if (out.mppLayout) out.mppLayout->segmentation = id(out.mppLayout->segmentation);
  if (out.transwarpLayout)
    for (auto &partition : out.transwarpLayout->partitionColumns) remapColumn(partition);
  if (out.sunDbLayout)
    for (auto &shard : out.sunDbLayout->shards) remapVec(shard.values);
  if (out.goldenDistribution)
    for (auto &shard : out.goldenDistribution->shards) remapVec(shard.bound);
  if (out.xuguPartitions) {
    const auto remapLevel = [&](auto &level) {
      for (auto &entry : level.entries) remapVec(entry.values);
    };
    remapLevel(out.xuguPartitions->primary);
    if (out.xuguPartitions->secondary) remapLevel(*out.xuguPartitions->secondary);
  }
  if (out.gbase8sLayout && out.gbase8sLayout->fragmentation)
    for (auto &entry : out.gbase8sLayout->fragmentation->entries)
      entry.predicate = id(entry.predicate);
  if (out.risingWaveWatermark) out.risingWaveWatermark->expression = id(out.risingWaveWatermark->expression);
  if (out.flinkLayout && out.flinkLayout->watermark)
    out.flinkLayout->watermark->expression = id(out.flinkLayout->watermark->expression);
  if (out.phoenixLayout) remapVec(out.phoenixLayout->splitPoints);
  if (out.lakehouseLayout) {
    remapVec(out.lakehouseLayout->clustering);
    remapVec(out.lakehouseLayout->partitionExpressions);
  }
  if (out.yellowbrickLayout) {
    auto layout = cloneShared(out.yellowbrickLayout);
    for (auto &partition : layout->partitions) {
      partition.start = id(partition.start);
      partition.end = id(partition.end);
      partition.step = id(partition.step);
    }
    out.yellowbrickLayout = std::move(layout);
  }
  if (out.athenaPartitionChange) {
    auto change = cloneShared(out.athenaPartitionChange);
    for (auto &partition : change->partitions)
      for (auto &key : partition.keys) key.value = id(key.value);
    out.athenaPartitionChange = std::move(change);
  }
  if (out.trino) {
    auto trino = cloneShared(out.trino);
    trino->gracePeriod = id(trino->gracePeriod);
    for (auto &property : trino->properties) property.value = id(property.value);
    for (auto &entry : trino->columnProperties)
      for (auto &property : entry.second) property.value = id(property.value);
    out.trino = std::move(trino);
  }
  for (auto &k : out.constraints) remapConstraint(k);
  for (auto &a : out.actions) {
    a.value = id(a.value);
    if (a.column) remapColumn(*a.column);
    if (a.constraint) remapConstraint(*a.constraint);
    if (a.index) remapIndex(*a.index);
  }
  for (auto &key : out.keys) {
    key.expression = id(key.expression);
    key.prefixLength = id(key.prefixLength);
  }
  if (out.oracleDomainIndex) {
    auto index = cloneShared(out.oracleDomainIndex);
    remapVec(index->filterColumns);
    for (auto &order : index->orderColumns) order.column = id(order.column);
    out.oracleDomainIndex = std::move(index);
  }
  for (auto &point : out.yugabyteSplitPoints)
    for (auto &bound : point.bounds) bound.expression = id(bound.expression);
  for (auto &index : out.tableIndexes) remapIndex(index);
  for (auto &option : out.sequenceOptions) option.second = id(option.second);
  remapSequence(out.auroraDsqlSequence);
  if (out.partition) remapPartition(*out.partition);
  remapPolarDbX(out.polarDbXIndex);
  if (out.partitionOperation) remapPartitionValues(out.partitionOperation->definitions);
  if (out.oraclePartition) {
    auto partition = cloneShared(out.oraclePartition);
    visitOraclePartitionExpressions(*partition, [&](ExprId &e) { e = id(e); });
    out.oraclePartition = std::move(partition);
  }
  if (out.oraclePartitionOperation) {
    auto operation = cloneShared(out.oraclePartitionOperation);
    visitOraclePartitionOperationExpressions(*operation, [&](ExprId &e) { e = id(e); });
    out.oraclePartitionOperation = std::move(operation);
  }
  if (out.postgresPartition) {
    auto partition = cloneShared(out.postgresPartition);
    for (auto &key : partition->keys) key.expression = id(key.expression);
    out.postgresPartition = std::move(partition);
  }
  if (out.postgresPartitionLink && out.postgresPartitionLink->bounds) {
    auto link = cloneShared(out.postgresPartitionLink);
    for (auto &datum : link->bounds->lower) datum.expression = id(datum.expression);
    for (auto &datum : link->bounds->upper) datum.expression = id(datum.expression);
    out.postgresPartitionLink = std::move(link);
  }
  if (out.fireboltTable) {
    remapVec(out.fireboltTable->partitions);
    for (auto &option : out.fireboltTable->options) option.expression = id(option.expression);
  }
  if (out.synapseTable && out.synapseTable->partition)
    remapVec(out.synapseTable->partition->boundaries);
  if (out.crateTable)
    for (auto &setting : out.crateTable->settings) setting.expression = id(setting.expression);
  if (out.ydbTable)
    for (auto &setting : out.ydbTable->settings) setting.expression = id(setting.expression);
  if (out.monetDbTable) out.monetDbTable->key = id(out.monetDbTable->key);
  if (out.monetDbLink) {
    out.monetDbLink->lower = id(out.monetDbLink->lower);
    out.monetDbLink->upper = id(out.monetDbLink->upper);
    remapVec(out.monetDbLink->values);
  }
  if (out.sqlServerAlterIndex) {
    auto alteration = cloneShared(out.sqlServerAlterIndex);
    alteration->partition = id(alteration->partition);
    out.sqlServerAlterIndex = std::move(alteration);
  }
  if (out.sqlServerTableSwitch) {
    auto action = cloneShared(out.sqlServerTableSwitch);
    action->sourcePartition = id(action->sourcePartition);
    action->targetPartition = id(action->targetPartition);
    out.sqlServerTableSwitch = std::move(action);
  }
  out.predicate = id(out.predicate);
  out.commentValue = id(out.commentValue);
  if (out.duckDbMacro) {
    auto macro = cloneShared(out.duckDbMacro);
    for (auto &parameter : macro->parameters) parameter.defaultValue = id(parameter.defaultValue);
    out.duckDbMacro = std::move(macro);
  }
  if (out.verticaProjection) {
    auto projection = cloneShared(out.verticaProjection);
    projection->lower = id(projection->lower);
    projection->upper = id(projection->upper);
    out.verticaProjection = std::move(projection);
  }
  if (out.snowflakeClone && out.snowflakeClone->snapshot) {
    auto clone = cloneShared(out.snowflakeClone);
    clone->snapshot->value = id(clone->snapshot->value);
    out.snowflakeClone = std::move(clone);
  }
  if (out.tiDbTtl) {
    auto ttl = cloneShared(out.tiDbTtl);
    if (ttl->rule) ttl->rule->amount = id(ttl->rule->amount);
    ttl->jobInterval = id(ttl->jobInterval);
    out.tiDbTtl = std::move(ttl);
  }

  // Semantic rule (a): Manticore TEXT/STRING defaults.
  if (c.options.extension == SqlExtension::ManticoreSearch) {
    const auto applyManticore = [](BasicColumnSpec<std::string, std::vector<std::string>> &col) {
      if (!col.manticoreText && col.type.name.size() == 1) {
        const auto family = asciiUpper(col.type.name.front());
        if (family == "TEXT") col.manticoreText = ManticoreTextProperties{true, true, false};
        else if (family == "STRING") col.manticoreText = ManticoreTextProperties{false, false, true};
      }
    };
    for (auto &col : out.definitions) applyManticore(col);
    for (auto &action : out.actions)
      if (action.column) applyManticore(*action.column);
  }

  // Semantic rule (b): CnosDB / IoTDB implicit time and tag columns.
  const auto traits = dialectSemanticTraits(c.dialect);
  if (traits.isCnosDb || traits.isIoTDbTable) {
    std::vector<BasicColumnSpec<std::string, std::vector<std::string>>> prefix;
    if (traits.isCnosDb && in.object == ObjectKind::Table && !out.definitions.empty()) {
      // The storage engine exposes the implicit time column before tags and fields.
      BasicColumnSpec<std::string, std::vector<std::string>> time;
      time.name = "time";
      time.type.name = {"TIMESTAMP"};
      time.nullable = false;
      time.cnosDbRole = CnosDbColumnRole::Time;
      prefix.push_back(std::move(time));
      for (std::size_t i = 0; i < out.cnosDbTags.size(); ++i) {
        BasicColumnSpec<std::string, std::vector<std::string>> column;
        column.name = out.cnosDbTags[i];
        column.type.name = {"STRING"};
        column.cnosDbRole = CnosDbColumnRole::Tag;
        if (in.parseOrigins && i < in.parseOrigins->cnosDbTags.size())
          column.origin = in.parseOrigins->cnosDbTags[i];
        prefix.push_back(std::move(column));
      }
    }
    if (traits.isIoTDbTable && kind == StatementKind::Create && in.object == ObjectKind::Table &&
        std::none_of(out.definitions.begin(), out.definitions.end(),
                     [](const auto &entry) { return entry.iotDbRole == IoTDbColumnRole::Time; })) {
      BasicColumnSpec<std::string, std::vector<std::string>> time;
      time.name = "time";
      time.type.name = {"timestamp"};
      time.nullable = false;
      time.iotDbRole = IoTDbColumnRole::Time;
      prefix.push_back(std::move(time));
    }
    for (auto &entry : out.definitions) {
      if (traits.isCnosDb) entry.cnosDbRole = CnosDbColumnRole::Field;
      if (traits.isIoTDbTable && !entry.iotDbRole) entry.iotDbRole = IoTDbColumnRole::Field;
    }
    if (!prefix.empty()) {
      prefix.reserve(prefix.size() + out.definitions.size());
      for (auto &entry : out.definitions) prefix.push_back(std::move(entry));
      out.definitions = std::move(prefix);
    }
  }

  // Semantic rule (c): Derby temporary tables default to the SESSION schema.
  if (out.hasExt<DerbyTemporaryTable>() && out.name.size() == 1)
    out.name.insert(out.name.begin(), "SESSION");

  // Semantic rule (d): Redshift case-folding when caseSensitiveIdentifiers is off.
  if (c.options.extension == SqlExtension::Redshift &&
      !(c.names.redshiftSuperSettings && c.names.redshiftSuperSettings->caseSensitiveIdentifiers)) {
    const auto fold = [&](std::string &s) { s = canonicalIdentifier(c.dialect, std::move(s), false); };
    const auto foldOpt = [&](std::optional<std::string> &s) { if (s) fold(*s); };
    const auto foldVec = [&](std::vector<std::string> &v) { for (auto &s : v) fold(s); };
    const auto foldConstraint = [&](BasicConstraint<std::string, std::vector<std::string>> &k) {
      foldOpt(k.name);
      foldVec(k.columns);
      foldVec(k.referencedColumns);
      foldVec(k.referencedTable);
      if (k.postgres) {
        auto pg = cloneShared(k.postgres);
        foldVec(pg->includedColumns);
        k.postgres = std::move(pg);
      }
      if (k.auroraDsql) {
        auto ad = cloneShared(k.auroraDsql);
        foldOpt(ad->usingIndex);
        foldVec(ad->deleteActionColumns);
        k.auroraDsql = std::move(ad);
      }
    };
    const auto foldColumn = [&](BasicColumnSpec<std::string, std::vector<std::string>> &col) {
      fold(col.name);
      foldVec(col.collation);
      foldVec(col.characterSet);
      for (auto &k : col.constraints) foldConstraint(k);
    };
    const auto foldPartitionDefs = [&](std::vector<PartitionDefinition<std::string>> &definitions) {
      for (auto &def : definitions) {
        fold(def.name);
        foldOpt(def.engine);
        for (auto &sub : def.subpartitions) {
          fold(sub.name);
          foldOpt(sub.engine);
        }
      }
    };
    foldVec(out.name);
    foldVec(out.indexedTable);
    foldVec(out.likeTable);
    for (auto &n : out.names) foldVec(n);
    for (auto &pair : out.renames) {
      foldVec(pair.first);
      foldVec(pair.second);
    }
    foldVec(out.columns);
    foldVec(out.includeColumns);
    if (out.commentColumn) fold(*out.commentColumn);
    for (auto &col : out.definitions) foldColumn(col);
    for (auto &k : out.constraints) foldConstraint(k);
    for (auto &a : out.actions) {
      foldOpt(a.name);
      foldOpt(a.newName);
      if (a.column) foldColumn(*a.column);
      if (a.constraint) foldConstraint(*a.constraint);
      if (a.index) {
        foldOpt(a.index->name);
        foldOpt(a.index->mysqlConstraintName);
        if (a.index->mysqlSpecialIndex) foldOpt(a.index->mysqlSpecialIndex->parser);
      }
    }
    for (auto &idx : out.tableIndexes) {
      foldOpt(idx.name);
      foldOpt(idx.mysqlConstraintName);
      if (idx.mysqlSpecialIndex) foldOpt(idx.mysqlSpecialIndex->parser);
    }
    for (auto &key : out.keys) {
      foldVec(key.collation);
      foldVec(key.operatorClass);
    }
    if (out.redshiftLayout) {
      auto layout = cloneShared(out.redshiftLayout);
      foldOpt(layout->distributionKey);
      foldVec(layout->sortKeys);
      out.redshiftLayout = std::move(layout);
    }
    if (out.partition) {
      foldVec(out.partition->columns);
      if (out.partition->subpartition) foldVec(out.partition->subpartition->columns);
      foldPartitionDefs(out.partition->definitions);
    }
    if (out.partitionOperation) {
      foldPartitionDefs(out.partitionOperation->definitions);
      foldVec(out.partitionOperation->targets);
      foldVec(out.partitionOperation->exchangeTable);
    }
  }

  return out;
}
} // namespace quesail::sql::compiler
