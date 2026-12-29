#include "doris_columns.hpp"
#include "dump_ddl_internal.hpp"

namespace quesail::sql::compiler::dump_detail {

void DdlJson::mysqlSpecialIndex(const BasicMySqlSpecialIndex<std::string> &index) {
  key("mysqlSpecialIndex");
  out << "{\"kind\":";
  value(std::string(index.kind == MySqlIndexKind::FullText ? "FULLTEXT" : "SPATIAL"));
  if (index.parser) {
    key("parser");
    value(*index.parser);
  }
  key("origin");
  range(index.origin);
  out << '}';
}
void DdlJson::mysqlIndexVisibility(const MySqlIndexVisibility &visibility) {
  key("indexVisibility");
  out << "{\"visible\":";
  value(visibility.visible);
  key("origin");
  range(visibility.origin);
  out << '}';
}
void DdlJson::starRocksIndexFields(const StarRocksIndexOptions &index) {
  olapIndexFields(index, starRocksIndexTypeName(index.type));
}
void DdlJson::dorisIndex(const DorisIndexOptions &index) {
  key("dorisIndex");
  out << "{\"implicitMethod\":";
  value(index.type == DorisIndexType::Implicit);
  olapIndexFields(index, dorisIndexTypeName(index.type));
  if (index.ifNotExists) { key("ifNotExists"); value(true); }
  if (!index.propertyRanges.empty()) {
    key("propertyRanges");
    out << '[';
    for (std::size_t i = 0; i < index.propertyRanges.size(); ++i) {
      if (i) out << ',';
      range(index.propertyRanges[i]);
    }
    out << ']';
  }
  if (!index.properties.empty()) { key("propertiesRange"); range(index.propertiesRange); }
  out << '}';
}
void DdlJson::starRocksIndex(const StarRocksIndexOptions &index) {
  key("starRocksIndex");
  out << "{\"implicitBitmap\":";
  value(index.type == StarRocksIndexType::Implicit);
  starRocksIndexFields(index);
  out << '}';
}
void DdlJson::mysqlKeyLocation(const IndexElement &part) {
  if (part.mysqlFunctionalInputs) {
    const auto &inputs = *part.mysqlFunctionalInputs;
    key("mysqlInputColumns");
    out << '[';
    for (std::size_t i = 0; i < inputs.columns.size(); ++i) {
      if (i) out << ',';
      out << inputs.columns[i];
    }
    out << ']';
    key("mysqlInputsResolved"); value(inputs.resolved);
  }
  if (part.mysqlArray) {
    key("mysqlMultiValued"); value(true);
    key("arrayKeyword"); range(part.mysqlArray->keyword);
    if (part.mysqlArray->explicitInteger) { key("explicitInteger"); value(true); }
  }
  if (part.mysqlExplicitAsc) { key("explicitAsc"); value(true); }
  if (part.mysqlKeyRange.end > part.mysqlKeyRange.begin) {
    key("keyRange"); range(part.mysqlKeyRange);
  }
}
void DdlJson::tableIndex(const BasicTableIndex<std::string> &index) {
  out << "{\"name\":";
  if (index.name) value(*index.name);
  else out << "null";
  key("unique");
  value(index.unique);
  if (index.mysqlConstraint) {
    key("mysqlConstraint"); value(true);
    if (index.mysqlConstraintName) {
      key("constraintName"); value(*index.mysqlConstraintName);
      key("nameFromConstraint"); value(index.mysqlNameFromConstraint);
    }
  }
  if (index.global) {
    key("global");
    value(true);
  }
  key("method");
  out << int(index.method);
  if (index.doris) dorisIndex(*index.doris);
  if (index.starRocks) starRocksIndex(*index.starRocks);
  if (index.mysqlSpecialIndex) mysqlSpecialIndex(*index.mysqlSpecialIndex);
  if (index.polarDbX) polarDbXIndex(*index.polarDbX);
  if (index.ydb) {
    key("ydbIndex");
    out << "{\"asynchronous\":";
    value(index.ydb->asynchronous);
    key("keyColumns");
    list(index.ydb->keyColumns);
    key("coveredColumns");
    list(index.ydb->coveredColumns);
    out << '}';
  }
  if (index.visibility) mysqlIndexVisibility(*index.visibility);
  if (index.predicate) {
    key("predicate");
    out << index.predicate;
  }
  if (index.comment) {
    key("comment");
    value(*index.comment);
  }
  key("origin");
  range(index.origin);
  key("keys");
  out << '[';
  for (std::size_t i=0;i<index.keys.size();++i) {
    if (i) out << ',';
    const auto &part=index.keys[i];
    out << "{\"expression\":" << part.expression << ",\"prefixLength\":" << part.prefixLength;
    key("descending");
    value(part.descending);
    mysqlKeyLocation(part);
    if (part.mysqlExpressionKey) {
      key("mysqlExpressionKey");
      value(true);
    }
    if (part.mysqlNdbIgnoredPrefix) {
      key("mysqlNdbIgnoredPrefix");
      out << part.mysqlNdbIgnoredPrefix;
    }
    out << '}';
  }
  out << "]}";
}
void DdlJson::value(const Db2iPhysicalName &name) {
  out << "{\"name\":";
  value(name.name);
  if (name.delimited) { key("delimited"); value(true); }
  key("origin");
  range(name.origin);
  out << '}';
}
void DdlJson::value(const BasicCrateColumnPath<std::string> &path) {
  out << "{\"column\":";
  value(path.column);
  key("fields"); list(path.fields);
  key("range"); range(path.origin);
  out << '}';
}
void DdlJson::value(const BasicCrateFullText<std::string> &index) {
  out << "{\"name\":";
  value(index.name);
  key("columns"); list(index.columns);
  if (index.analyzer) { key("analyzer"); value(*index.analyzer); }
  key("range"); range(index.origin);
  out << '}';
}
void DdlJson::value(const CrateTableSetting &setting) {
  out << "{\"name\":";
  value(setting.name);
  if (setting.expression) { key("expression"); out << setting.expression; }
  if (setting.reset) { key("reset"); value(true); }
  key("range"); range(setting.origin);
  out << '}';
}
void DdlJson::value(const HologresPropertyColumn &column) {
  constexpr const char *modes[]{"default", "asc", "desc", "on", "off", "auto"};
  out << "{\"name\":";
  value(column.name);
  key("mode"); value(std::string(modes[static_cast<std::size_t>(column.mode)]));
  out << '}';
}
void DdlJson::value(const HologresProperty &property) {
  out << "{\"name\":";
  value(property.name);
  key("value"); value(property.value);
  key("range"); range(property.origin);
  key("valueRange"); range(property.valueOrigin);
  if (property.ttlSeconds) {
    key("ttlSeconds"); out << *property.ttlSeconds;
  }
  if (property.orientation) {
    constexpr const char *orientations[]{"row", "column", "row,column"};
    key("orientation"); value(std::string(orientations[static_cast<std::size_t>(*property.orientation)]));
  }
  if (!property.columns.empty()) {
    key("columns"); list(property.columns);
  }
  out << '}';
}
void DdlJson::oraclePartitionQuantity(const OraclePartitionQuantity<std::string> &quantity) {
  out << "{\"count\":" << quantity.count;
  key("tablespaces");
  list(quantity.tablespaces);
  out << '}';
}
void DdlJson::oraclePartitionDescriptor(const OraclePartitionDescriptor<std::string> &part) {
  out << "{\"name\":";
  value(part.name);
  key("tablespace"); value(part.tablespace);
  key("default"); value(part.defaultPartition);
  key("range"); range(part.origin);
  key("bounds");
  oraclePartitionBounds(part.bounds);
  key("groupedValues"); value(part.groupedValues);
  key("rangeUpperBound"); value(part.rangeUpperBound);
}
void DdlJson::oraclePartitionTuple(const std::vector<OraclePartitionBound> &tuple) {
  out << '[';
  for (std::size_t i = 0; i < tuple.size(); ++i) {
    if (i) out << ',';
    const auto &bound = tuple[i];
    out << "{\"expression\":" << bound.expression;
    key("maximum"); value(bound.maximum);
    key("range"); range(bound.origin);
    out << '}';
  }
  out << ']';
}
void DdlJson::oraclePartitionBounds(const std::vector<std::vector<OraclePartitionBound>> &bounds) {
  out << '[';
  for (std::size_t i = 0; i < bounds.size(); ++i) {
    if (i) out << ',';
    oraclePartitionTuple(bounds[i]);
  }
  out << ']';
}
void DdlJson::oraclePartitionOperation(
  const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) {
  key("oraclePartitionOperation");
  out << "{\"kind\":";
  value(std::string(oraclePartitionOperationName(operation.kind)));
  key("range"); range(operation.origin);
  key("subpartition"); value(operation.subpartition);
  key("plural"); value(operation.plural);
  key("storage"); out << int(operation.storage);
  key("indexes"); out << int(operation.indexes);
  key("splitKind"); out << int(operation.splitKind);
  if (operation.addMethod) {
    key("addMethod"); value(std::string(oraclePartitionMethodName(*operation.addMethod)));
  }
  key("renamed"); value(operation.renamed);
  key("tablespace"); value(operation.tablespace);
  key("includeIndexes"); value(operation.includeIndexes);
  key("validate"); value(operation.validate);
  if (operation.parallel) {
    key("parallel"); out << *operation.parallel;
  }
  key("exchangeTable"); list(operation.exchangeTable);
  key("mergeThrough"); value(operation.mergeThrough);
  key("splitGroupedValues"); value(operation.splitGroupedValues);
  key("online"); value(operation.online);
  key("cascade"); value(operation.cascade);
  key("splitValues"); oraclePartitionBounds(operation.splitValues);
  key("targets");
  out << '[';
  for (std::size_t i = 0; i < operation.targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = operation.targets[i];
    out << "{\"name\":";
    value(target.name);
    key("range"); range(target.origin);
    key("keyValues"); oraclePartitionTuple(target.keyValues);
    out << '}';
  }
  out << ']';
  key("definitions");
  out << '[';
  for (std::size_t i = 0; i < operation.definitions.size(); ++i) {
    if (i) out << ',';
    oraclePartitionDescriptor(operation.definitions[i]);
    out << '}';
  }
  out << "]}";
}
void DdlJson::oraclePartition(const BasicOraclePartitionSpec<std::string> &partition) {
  const auto partitionKey = [&](const auto &layout) {
    out << "{\"method\":";
    value(std::string(oraclePartitionMethodName(layout.method)));
    key("columns"); list(layout.columns);
    key("range"); range(layout.origin);
    out << '}';
  };
  const auto children = [&](const auto &descriptors) {
    out << '[';
    for (std::size_t i = 0; i < descriptors.size(); ++i) {
      if (i) out << ',';
      oraclePartitionDescriptor(descriptors[i]);
      out << '}';
    }
    out << ']';
  };
  key("oraclePartition");
  out << "{\"key\":";
  partitionKey(partition.key);
  key("range"); range(partition.origin);
  key("interval"); out << partition.interval;
  key("automaticList"); value(partition.automaticList);
  key("tablespaces"); list(partition.tablespaces);
  key("rowMovement"); value(partition.rowMovement);
  if (partition.quantity) {
    key("quantity"); oraclePartitionQuantity(*partition.quantity);
  }
  if (partition.subpartitionKey) {
    key("subpartitionKey"); partitionKey(*partition.subpartitionKey);
    if (partition.subpartitionQuantity) {
      key("subpartitionQuantity"); oraclePartitionQuantity(*partition.subpartitionQuantity);
      key("subpartitionQuantityIsTemplate"); value(partition.subpartitionQuantityIsTemplate);
    }
    if (!partition.subpartitionTemplate.empty()) {
      key("subpartitionTemplate"); children(partition.subpartitionTemplate);
    }
  }
  key("partitions");
  out << '[';
  for (std::size_t i = 0; i < partition.partitions.size(); ++i) {
    if (i) out << ',';
    const auto &part = partition.partitions[i];
    oraclePartitionDescriptor(part);
    if (part.subpartitionQuantity) {
      key("subpartitionQuantity"); oraclePartitionQuantity(*part.subpartitionQuantity);
    }
    if (!part.subpartitions.empty()) {
      key("subpartitions"); children(part.subpartitions);
    }
    out << '}';
  }
  out << "]}";
}
void DdlJson::partitionDefinitions(const std::vector<PartitionDefinition<std::string>> &definitions) {
  out << '[';
  for (std::size_t i = 0; i < definitions.size(); ++i) {
    if (i) out << ',';
    const auto &definition = definitions[i];
    out << "{\"name\":";
    value(definition.name);
    key("engine"); value(definition.engine);
    key("comment"); value(definition.comment);
    key("origin"); range(definition.origin);
    key("values"); out << '[';
    for (std::size_t n = 0; n < definition.values.size(); ++n) {
      if (n) out << ',';
      out << '[';
      for (std::size_t j = 0; j < definition.values[n].size(); ++j) {
        if (j) out << ',';
        const auto &bound = definition.values[n][j];
        out << "{\"expression\":" << bound.expression;
        key("maximum"); value(bound.maximum);
        key("origin"); range(bound.origin); out << '}';
      }
      out << ']';
    }
    out << ']';
    if (!definition.subpartitions.empty()) {
      key("subpartitions"); out << '[';
      bool comma = false;
      for (const auto &sub : definition.subpartitions) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":"; value(sub.name);
        key("engine"); value(sub.engine);
        key("comment"); value(sub.comment);
        key("origin"); range(sub.origin);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
}

void DdlJson::mysqlPartition(const BasicTablePartition<std::string> &partition) {
  out << "{\"method\":";
  value(std::string(partition.method == PartitionMethod::Hash ? "hash" : partition.method == PartitionMethod::Key ? "key" :
                    partition.method == PartitionMethod::Range ? "range" : "list"));
  key("linear");
  value(partition.linear);
  key("columnList");
  value(partition.columnList);
  key("keyExpression");
  out << partition.keyExpression;
  key("columns");
  list(partition.columns);
  key("count");
  if (partition.count) out << *partition.count; else out << "null";
  key("algorithm");
  if (partition.algorithm) out << *partition.algorithm; else out << "null";
  if (partition.subpartition) {
    const auto &sub = *partition.subpartition;
    key("subpartition");
    out << "{\"method\":";
    value(std::string(sub.method == PartitionMethod::Key ? "key" : "hash"));
    key("linear"); value(sub.linear);
    key("keyExpression"); out << sub.keyExpression;
    key("columns"); list(sub.columns);
    key("count");
    if (sub.count) out << *sub.count; else out << "null";
    key("algorithm");
    if (sub.algorithm) out << *sub.algorithm; else out << "null";
    key("origin"); range(sub.origin);
    out << '}';
  }
  key("definitions"); partitionDefinitions(partition.definitions);
  out << '}';
}
void DdlJson::drdsLayout(const BasicDrdsLayout<std::string> &layout) {
  out << "{\"locality\":";
  value(layout.locality);
  const auto rule = [&](const char *label, const auto &rule) {
    if (!rule) return;
    key(label);
    out << "{\"algorithm\":";
    value(rule->algorithm);
    key("columns");
    list(rule->columns);
    if (rule->argument) {
      key("argument");
      out << *rule->argument;
    }
    key("range");
    range(rule->origin);
    out << '}';
  };
  rule("database", layout.database);
  rule("table", layout.table);
  if (layout.tablePartitions) {
    key("tablePartitions");
    out << *layout.tablePartitions;
  }
  out << '}';
}

void DdlJson::polarDbXIndex(const BasicPolarDbXIndex<std::string> &index) {
  key("polarDbXIndex");
  out << "{\"kind\":";
  constexpr const char *kinds[]{"local", "global", "clustered"};
  value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
  key("coveringColumns"); list(index.coveringColumns);
  if (index.partition) {
    key("partition");
    mysqlPartition(*index.partition);
  }
  if (index.drds) {
    key("drdsLayout");
    drdsLayout(*index.drds);
  }
  key("origin"); range(index.origin);
  out << '}';
}

void DdlJson::type(const BasicTypeSpec<std::vector<std::string>> &t) {
  out << "{\"name\":";
  list(t.name);
  key("nameQuoted");list(t.nameQuoted);
  key("arguments");
  out << '[';
  bool comma = false;
  for (const auto &a : t.arguments) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"kind\":" << int(a.kind) << ",\"value\":";
    value(a.value);
    out << '}';
  }
  out << ']';
  key("modifiers");
  list(t.modifiers);
  key("lengthSemantics");
  value(t.lengthSemantics);
  key("arrayDimensions");
  out << t.arrayDimensions;
  if (t.firebirdLegacyFloatPrecision) {
    key("firebirdLegacyFloatPrecision");
    value(true);
  }
  if (t.structured) {
    key("structured");
    out << "{\"kind\":";
    value(std::string(structuredTypeKindName(t.structured->kind)));
    if (isDorisGrammar(t.structured->olapDialect)) {
      key("dialect");
      value(std::string(t.structured->olapDialect == SqlExtension::Doris ? "doris" : "selectdb"));
      if (!t.structured->fieldComments.empty()) {
        key("fieldComments");
        list(t.structured->fieldComments);
      }
    }
    key("names");
    out << '[';
    for (std::size_t i = 0; i < t.structured->names.size(); ++i) {
      if (i) out << ',';
      list(t.structured->names[i]);
    }
    out << ']';
    key("fields");
    out << '[';
    for (std::size_t i = 0; i < t.structured->fields.size(); ++i) {
      if (i) out << ',';
      type(t.structured->fields[i]);
    }
    out << "]}";
  }
  if (!t.firebirdArrayBounds.empty()) {
    key("firebirdArrayBounds");
    out << '[';
    for (std::size_t i = 0; i < t.firebirdArrayBounds.size(); ++i) {
      if (i) out << ',';
      const auto &bounds = t.firebirdArrayBounds[i];
      out << '[' << bounds.first << ',' << bounds.second << ']';
    }
    out << ']';
  }
  if (!t.h2ArrayCardinalities.empty()) {
    key("h2ArrayCardinalities");
    out << '[';
    for (std::size_t i = 0; i < t.h2ArrayCardinalities.size(); ++i) {
      if (i) out << ',';
      if (t.h2ArrayCardinalities[i]) out << *t.h2ArrayCardinalities[i];
      else out << "null";
    }
    out << ']';
  }
  if (t.anchor != TypeAnchor::None) {
    key("typeAnchor");
    value(std::string(t.anchor == TypeAnchor::Type ? "%TYPE" : "%ROWTYPE"));
  }
  if (t.sqlServerXml) {
    const auto &xml = *t.sqlServerXml;
    key("sqlServerXml"); out << "{\"mode\":";
    value(std::string(xml.mode == SqlServerXmlMode::Document ? "DOCUMENT" :
                      xml.mode == SqlServerXmlMode::Content ? "CONTENT" : "DEFAULT"));
    key("collection"); list(xml.collection); out << '}';
  }
  if(t.intervalType) {
    const auto &s=*t.intervalType;key("intervalType");out<<"{\"leading\":";value(std::string(intervalFieldName(s.leading)));
    key("trailing");value(std::string(intervalFieldName(s.trailing)));
    key("leadingPrecision");if(s.leadingPrecision)out<<*s.leadingPrecision;else out<<"null";
    key("fractionalPrecision");if(s.fractionalPrecision)out<<*s.fractionalPrecision;else out<<"null";
    key("prefixPrecision");value(s.prefixPrecision);out<<'}';
  }
  key("origin");
  range(t.origin);
  out << '}';
}
void DdlJson::constraint(const BasicConstraint<std::string, std::vector<std::string>> &k) {
  out << "{\"kind\":" << int(k.kind);
  key("name");
  value(k.name);
  key("columns");
  list(k.columns);
  key("referencedTable");
  list(k.referencedTable);
  key("referencedColumns");
  list(k.referencedColumns);
  key("check");
  out << k.check;
  key("onDelete");
  out << int(k.onDelete);
  key("onUpdate");
  out << int(k.onUpdate);
  key("deferrable");
  value(k.deferrable);
  key("initiallyDeferred");
  value(k.initiallyDeferred);
  if (k.cqlPartitionCount) {
    key("cqlPartitionCount");
    out << *k.cqlPartitionCount;
  }
  if (k.voltAssumeUnique) { key("voltAssumeUnique"); value(true); }
  if (k.auroraDsql) {
    const auto &spec = *k.auroraDsql;
    if (spec.notValid) { key("notValid"); range(*spec.notValid); }
    if (spec.usingIndex) { key("usingIndex"); value(*spec.usingIndex); }
    if (!spec.deleteActionColumns.empty()) {
      key("deleteActionColumns"); list(spec.deleteActionColumns);
    }
  }
  if (k.notEnforced) {
    key("notEnforced");
    value(true);
  }
  if (k.postgres) {
    const auto &options = *k.postgres;
    if (options.withoutOverlaps) { key("withoutOverlaps"); range(*options.withoutOverlaps); }
    if (options.period) { key("period"); range(*options.period); }
    if (options.referencedPeriod) { key("referencedPeriod"); range(*options.referencedPeriod); }
    if (options.noInherit) { key("noInherit"); range(*options.noInherit); }
    if (options.excludeClause) { key("excludeClause"); value(*options.excludeClause); }
    if (options.nullsNotDistinct) { key("nullsNotDistinct"); value(options.nullsNotDistinct); }
    if (!options.includedColumns.empty()) { key("includedColumns"); list(options.includedColumns); }
    if (options.match != PgForeignKeyMatch::Default) { key("match"); value(std::string(options.match == PgForeignKeyMatch::Full ? "FULL" : "SIMPLE")); }
  }
  if (k.clustering != PrimaryKeyClustering::Unspecified) {
    key("clustering");
    value(std::string(k.clustering == PrimaryKeyClustering::Clustered ? "clustered" : "nonclustered"));
  }
  if (!k.sqlServerKeyDescending.empty()) {
    key("sqlServerKeyDescending");
    list(k.sqlServerKeyDescending);
  }
  if (k.sqlServerHashBuckets) {
    key("sqlServerHashBuckets"); out << k.sqlServerHashBuckets->count;
  }
  if (k.sqlServerIgnoreDuplicateKeys) { key("sqlServerIgnoreDuplicateKeys"); value(*k.sqlServerIgnoreDuplicateKeys); }
  if (!k.spannerKeyDescending.empty()) {
    key("spannerKeyDescending");
    list(k.spannerKeyDescending);
  }
  if (k.ignitePrimaryKey) {
    const auto &index = *k.ignitePrimaryKey;
    key("ignitePrimaryKey");
    out << "{\"method\":";
    value(std::string(index.method == IgnitePrimaryIndex::Sorted ? "SORTED" : "HASH"));
    key("descending");
    list(index.descending);
    key("range");
    range(index.origin);
    out << '}';
  }
  if (!k.yugabyteKeyOrder.empty()) {
    key("yugabyteKeyOrder");
    out << '[';
    bool comma = false;
    for (const auto &part : k.yugabyteKeyOrder) {
      if (comma) out << ',';
      comma = true;
      using Order = YugabyteIndexOrder;
      out << "{\"order\":";
      value(std::string(part.order == Order::Hash ? "HASH" : part.order == Order::Ascending ? "ASC" :
                        part.order == Order::Descending ? "DESC" : "implicit"));
      if (part.hashGroupSize) {
        key("hashGroupSize");
        out << part.hashGroupSize;
      }
      if (!part.nulls.empty()) {
        key("nulls");
        value(part.nulls);
      }
      key("origin");
      range(part.origin);
      out << '}';
    }
    out << ']';
  }
  key("origin");
  range(k.origin);
  out << '}';
}
void DdlJson::postgresForeignOptions(const std::vector<PgForeignOption> &options) {
  if (options.empty()) return;
  key("options");
  out << '[';
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (i) out << ',';
    const auto &option = options[i];
    out << "{\"action\":" << int(option.action);
    key("name");
    value(option.name);
    if (option.value) out << ",\"value\":\"[redacted]\"";
    out << '}';
  }
  out << ']';
}
void DdlJson::mppEncoding(const MppColumnEncoding &encoding) {
  out << "{\"range\":";
  range(encoding.origin);
  if (encoding.compression) {
    constexpr const char *methods[]{"none", "zlib", "zstd", "rle_type"};
    key("compression");
    value(std::string(methods[static_cast<std::size_t>(*encoding.compression)]));
  }
  if (encoding.compressionLevel) { key("compressionLevel"); out << *encoding.compressionLevel; }
  if (encoding.blockSize) { key("blockSize"); out << *encoding.blockSize; }
  out << '}';
}
void DdlJson::sequenceOptions(const SequenceOptions &options) {
  key("sequenceOptions");
  out << '[';
  bool comma = false;
  for (const auto &[kind, value] : options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(kind) << ",\"value\":" << value << '}';
  }
  out << ']';
}
void DdlJson::auroraDsqlSequence(const BasicAuroraDsqlSequence<std::vector<std::string>> &seq,
                               const char *field) {
  key(field); out << "{\"range\":"; range(seq.origin);
  if (seq.explicitBigint) { key("explicitBigint"); range(*seq.explicitBigint); }
  if (seq.ownedBy) { key("ownedBy"); list(*seq.ownedBy); }
  if (!seq.identitySequenceName.empty()) { key("sequenceName"); list(seq.identitySequenceName); }
  if (!seq.identityOptions.empty()) sequenceOptions(seq.identityOptions);
  out << '}';
}
void DdlJson::auroraDsqlStorage(const AuroraDsqlColumnStorage &storage) {
  constexpr const char *modes[]{"PLAIN", "EXTERNAL", "EXTENDED", "MAIN", "DEFAULT"};
  key("auroraDsqlStorage");
  out << "{\"mode\":";
  value(std::string(modes[static_cast<std::size_t>(storage.mode)]));
  key("range"); range(storage.origin);
  out << '}';
}
void DdlJson::column(const BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  out << "{\"name\":";
  value(col.name);
  key("type");
  type(col.type);
  postgresForeignOptions(col.postgresForeignOptions);
  key("nullable");
  value(col.nullable);
  key("default");
  out << col.defaultValue;
  key("defaultParenthesized");
  value(col.defaultParenthesized);
  key("generated");
  out << col.generated;
  key("identity");
  out << int(col.identity);
  if (col.mysqlNdbStorage) {
    key("mysqlNdbStorage");
    out << "{\"medium\":";
    value(std::string(mySqlNdbStorageMediumName(col.mysqlNdbStorage->medium)));
    key("range");
    range(col.mysqlNdbStorage->origin);
    out << '}';
  }
  if (col.mysqlNdbBlob) {
    const auto &blob = *col.mysqlNdbBlob;
    key("mysqlNdbBlob");
    out << "{\"range\":";
    range(blob.origin);
    if (blob.inlineBytes) { key("inlineBytes"); out << *blob.inlineBytes; }
    if (blob.maximumPartSize) { key("maximumPartSize"); value(*blob.maximumPartSize); }
    out << '}';
  }
  if (col.ksqlColumn && col.ksqlColumn->role != KsqlColumnRole::Value) {
    const auto &column = *col.ksqlColumn;
    constexpr const char *roles[]{"value", "key", "primary-key", "header", "headers"};
    key("ksqlColumn"); out << "{\"role\":";
    value(std::string(roles[static_cast<std::size_t>(column.role)]));
    if (column.role == KsqlColumnRole::Header) { key("header"); value(column.header); }
    key("range"); range(column.origin);
    out << '}';
  }
  if (col.sqlAnywhereNumbering) {
    const auto &spec = *col.sqlAnywhereNumbering;
    constexpr const char *modes[]{"identity", "auto-increment", "global-auto-increment"};
    key("sqlAnywhereNumbering");
    out << "{\"mode\":";
    value(std::string(modes[static_cast<std::size_t>(spec.mode)]));
    if (spec.partitionSize) { key("partitionSize"); out << *spec.partitionSize; }
    key("range"); range(spec.origin);
    out << '}';
  }
  if (col.auroraDsqlIdentity) auroraDsqlSequence(*col.auroraDsqlIdentity, "auroraDsqlIdentity");
  if (col.auroraDsqlStorage) auroraDsqlStorage(*col.auroraDsqlStorage);
  if (col.db2iSystemColumn) { key("db2iSystemColumn"); value(*col.db2iSystemColumn); }
  if (col.sapIqCardinality) {
    key("sapIqCardinality");
    out << "{\"distinctValues\":" << col.sapIqCardinality->distinctValues;
    key("range");
    range(col.sapIqCardinality->origin);
    out << '}';
  }
  if (col.dorisRole) {
    key("dorisColumnRole"); value(std::string(dorisColumnRoleName(col.dorisRole->role)));
    key("dorisColumnRoleRange"); range(col.dorisRole->origin);
  }
  if (col.autoRandom) {
    key("autoRandom");
    out << "{\"shardBits\":";
    if (col.autoRandom->shardBits) out << *col.autoRandom->shardBits; else out << "null";
    key("rangeBits");
    if (col.autoRandom->rangeBits) out << *col.autoRandom->rangeBits; else out << "null";
    key("origin");
    range(col.autoRandom->origin);
    out << '}';
  }
  key("identityStart");
  out << col.identityStart;
  key("identityIncrement");
  out << col.identityIncrement;
  if (col.hsqlDbBoundary) {
    key("hsqlDbBoundary"); out << "{\"role\":";
    value(std::string(col.hsqlDbBoundary->role == HsqlDbRowBoundary::Start ? "start" : "end"));
    key("range"); range(col.hsqlDbBoundary->origin);
    out << '}';
  }
  if (col.identityCycle) {
    key("identityCycle");
    value(*col.identityCycle);
  }
  key("stored");
  value(col.stored);
  if (col.mariaDbPersistent) {
    key("mariaDbPersistent");
    value(true);
  }
  if (col.manticoreText) {
    key("manticoreText");
    out << "{\"indexed\":";
    value(col.manticoreText->indexed);
    key("stored");
    value(col.manticoreText->stored);
    key("attribute");
    value(col.manticoreText->attribute);
    out << '}';
  }
  if (col.iotDbRole) {
    key("iotDbRole");
    const char *role = "";
    switch (*col.iotDbRole) {
    case IoTDbColumnRole::Time: role = "TIME"; break;
    case IoTDbColumnRole::Tag: role = "TAG"; break;
    case IoTDbColumnRole::Attribute: role = "ATTRIBUTE"; break;
    case IoTDbColumnRole::Field: role = "FIELD"; break;
    }
    value(std::string(role));
  }
  if (col.cnosDbRole) {
    constexpr const char *roles[]{"time", "tag", "field"};
    key("cnosDbRole");
    value(std::string(roles[static_cast<std::size_t>(*col.cnosDbRole)]));
  }
  if (col.cnosDbCodec) {
    key("codec");
    value(col.cnosDbCodec->name);
  }
  if (col.visibility) {
    key("visible");
    value(col.visibility->visible);
  }
  key("collation");
  list(col.collation);
  if (col.fireboltCompression) {
    const auto &compression = *col.fireboltCompression;
    key("fireboltCompression");
    out << "{\"range\":";
    range(compression.origin);
    if (compression.codec) { key("codec"); value(*compression.codec); }
    if (compression.level) { key("level"); out << *compression.level; }
    out << '}';
  }
  if (col.mppEncoding) { key("mppEncoding"); mppEncoding(*col.mppEncoding); }
  if (col.pinot) {
    const auto &role = *col.pinot;
    constexpr const char *names[]{"DIMENSION", "METRIC", "DATETIME"};
    key("pinot"); out << "{\"role\":";
    value(std::string(names[static_cast<std::size_t>(role.role)]));
    key("explicitRole"); value(role.explicitRole);
    key("multiValue"); value(role.multiValue);
    if (role.format) { key("format"); value(*role.format); }
    if (role.granularity) { key("granularity"); value(*role.granularity); }
    out << '}';
  }
  if (col.crateIndex) {
    const auto &index = *col.crateIndex;
    constexpr const char *kinds[]{"off", "plain", "fulltext"};
    key("crateIndex"); out << "{\"kind\":";
    value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
    if (index.analyzer) { key("analyzer"); value(*index.analyzer); }
    key("range"); range(index.origin);
    out << '}';
  }
  if (col.cqlStatic) {
    key("cqlStatic");
    value(true);
  }
  if (col.singleStoreSeriesTimestamp) {
    key("singleStoreSeriesTimestamp");
    range(*col.singleStoreSeriesTimestamp);
  }
  if (col.flinkMetadata) {
    key("flinkMetadata");
    out << "{\"key\":";
    value(col.flinkMetadata->key);
    key("virtual");
    value(col.flinkMetadata->virtualColumn);
    out << '}';
  }
  if (col.vastbaseCompression) {
    constexpr const char *modes[]{"DELTA", "PREFIX", "DICTIONARY", "NUMSTR", "NOCOMPRESS"};
    key("vastbaseCompression");
    value(std::string(modes[static_cast<unsigned>(*col.vastbaseCompression)]));
  }
  key("characterSet");
  list(col.characterSet);
  key("comment");
  value(col.comment);
  key("constraints");
  out << '[';
  bool comma = false;
  for (const auto &k : col.constraints) {
    if (comma)
      out << ',';
    comma = true;
    constraint(k);
  }
  out << ']';
  key("origin");
  range(col.origin);
  out << '}';
}
void DdlJson::indexOptions(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &options) {
  out << '[';
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (i) out << ',';
    const auto &option = options[i];
    out << "{\"name\":";
    list(option.name);
    key("value");
    if (option.argument.kind == TokenKind::End) out << "null";
    else value(option.argument.value);
    out << '}';
  }
  out << ']';
}
void DdlJson::cqlOptions(const std::vector<CqlOptionEntry> &options) {
  out << '[';
  bool comma = false;
  for (const auto &option : options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    value(option.name);
    key("value"); value(option.value.value);
    key("range"); range(option.origin);
    out << '}';
  }
  out << ']';
}
void DdlJson::db2zTable(const Db2zTableOptions &table) {
  const auto identifier = [&](const Db2zIdentifier &name) {
    out << "{\"name\":";
    value(name.name);
    key("range"); range(name.origin);
    out << '}';
  };
  const auto option = [&](const char *name, const auto &setting, auto emit) {
    if (!setting) return;
    key(name);
    out << "{\"value\":";
    emit(setting->value);
    key("range"); range(setting->origin);
    out << '}';
  };
  const auto boolean = [&](bool enabled) { value(enabled); };
  key("db2zTable");
  out << "{\"location\":";
  if (table.location) {
    constexpr const char *kinds[]{"unqualified", "database", "tablespace"};
    out << "{\"kind\":";
    value(std::string(kinds[static_cast<unsigned>(table.location->kind)]));
    if (table.location->database) { key("database"); identifier(*table.location->database); }
    if (table.location->target) { key("target"); identifier(*table.location->target); }
    key("range"); range(table.location->origin);
    out << '}';
  } else {
    out << "null";
  }
  if (table.encoding) {
    constexpr const char *encodings[]{"ascii", "ebcdic", "unicode"};
    key("encoding");
    out << "{\"scheme\":";
    value(std::string(encodings[static_cast<unsigned>(table.encoding->scheme)]));
    key("range"); range(table.encoding->origin);
    out << '}';
  }
  if (table.editProcedure) {
    key("editProcedure");
    out << "{\"program\":";
    identifier(table.editProcedure->program);
    option("rowAttributes", table.editProcedure->rowAttributes, boolean);
    out << '}';
  }
  if (table.validationProcedure) {
    key("validationProcedure");
    identifier(*table.validationProcedure);
  }
  option("obid", table.obid, [&](std::uint64_t id) { out << id; });
  option("audit", table.audit, [&](Db2zTableAudit audit) {
    constexpr const char *audits[]{"none", "changes", "all"};
    value(std::string(audits[static_cast<unsigned>(audit)]));
  });
  option("restrictOnDrop", table.restrictOnDrop, boolean);
  option("dataCapture", table.dataCapture, boolean);
  option("logged", table.logged, boolean);
  option("volatile", table.volatileTable, boolean);
  option("append", table.append, boolean);
  out << '}';
}
} // namespace quesail::sql::compiler::dump_detail
