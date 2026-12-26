#include "cockroach_index.hpp"
#include "sqlserver_alter_index.hpp"
#include "doris_columns.hpp"
#include "mysql_online_ddl.hpp"
#include "postgres_namespace.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <iomanip>
#include <ostream>
#include <functional>
namespace quesail::sql::compiler::dump_detail {
void dumpDdlObjects(
    std::ostream &, const Compilation &, const DdlSyntax &,
    const std::function<void(const BasicColumnSpec<NamePart, QualifiedName> &)> &,
    const std::function<void(const std::vector<ConflictTarget<QualifiedName>::Option> &)> &,
    const std::function<void(const MppColumnEncoding &)> &,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &,
    const std::function<void()> &, const std::function<void()> &,
    const std::function<void()> &, const std::function<void()> &);
void dumpDdlObjects(
    std::ostream &, const Compilation &, const ModelDdl &,
    const std::function<void(const BasicColumnSpec<std::string, std::vector<std::string>> &)> &,
    const std::function<void(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &)> &,
    const std::function<void(const MppColumnEncoding &)> &,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &,
    const std::function<void()> &, const std::function<void()> &,
    const std::function<void()> &, const std::function<void()> &);
} // namespace quesail::sql::compiler::dump_detail
namespace quesail::sql::compiler {
const std::string &compilationIdent(const Compilation &, IdentifierId);
namespace {
class DdlJson {
  std::ostream &out;
  const Compilation &c;
public:
  DdlJson(std::ostream &stream, const Compilation &compilation)
      : out(stream), c(compilation) {}
  template<class Name>
  void mysqlSpecialIndex(const BasicMySqlSpecialIndex<Name> &index) {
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
  void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) {
    key("indexVisibility");
    out << "{\"visible\":";
    value(visibility.visible);
    key("origin");
    range(visibility.origin);
    out << '}';
  }
  template<class Options>
  void olapIndexFields(const Options &index, const char *method) {
    key("nameRange"); range(index.nameRange);
    key("columnRange"); range(index.columnRange);
    if (*method) {
      key("using"); value(std::string(method));
      key("typeRange"); range(index.typeRange);
    }
    if (!index.properties.empty()) {
      key("properties"); out << '{';
      bool comma = false;
      for (const auto &[name, property] : index.properties) {
        if (comma) out << ',';
        comma = true;
        value(name); out << ':'; value(property);
      }
      out << '}';
    }
    if (index.comment) {
      key("comment"); value(*index.comment);
      key("commentRange"); range(index.commentRange);
    }
  }
  void starRocksIndexFields(const StarRocksIndexOptions &index) {
    olapIndexFields(index, starRocksIndexTypeName(index.type));
  }
  void dorisIndex(const DorisIndexOptions &index) {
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
  void starRocksIndex(const StarRocksIndexOptions &index) {
    key("starRocksIndex");
    out << "{\"implicitBitmap\":";
    value(index.type == StarRocksIndexType::Implicit);
    starRocksIndexFields(index);
    out << '}';
  }
  void mysqlKeyLocation(const IndexElement &part) {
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
  template<class Name> void tableIndex(const BasicTableIndex<Name> &index) {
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
  void value(const std::string &text) {
    out << '"';
    for (unsigned char ch : text) {
      if (ch == '"' || ch == '\\')
        out << '\\' << char(ch);
      else if (ch < 32)
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(ch)
            << std::dec;
      else
        out << char(ch);
    }
    out << '"';
  }
  void value(const NamePart &p) {
    out << "{\"text\":";
    value(compilationIdent(c, p.identifier));
    out << ",\"quoted\":" << (p.quoted ? "true" : "false") << '}';
  }
  void value(bool b) { out << (b ? "true" : "false"); }
  void value(const Db2iPhysicalName &name) {
    out << "{\"name\":";
    value(name.name);
    if (name.delimited) { key("delimited"); value(true); }
    key("origin");
    range(name.origin);
    out << '}';
  }
  template <class T> void value(const std::optional<T> &opt) {
    if (opt)
      value(*opt);
    else
      out << "null";
  }
  template <class Name> void value(const BasicCrateColumnPath<Name> &path) {
    out << "{\"column\":";
    value(path.column);
    key("fields"); list(path.fields);
    key("range"); range(path.origin);
    out << '}';
  }
  template <class Name> void value(const BasicCrateFullText<Name> &index) {
    out << "{\"name\":";
    value(index.name);
    key("columns"); list(index.columns);
    if (index.analyzer) { key("analyzer"); value(*index.analyzer); }
    key("range"); range(index.origin);
    out << '}';
  }
  void value(const CrateTableSetting &setting) {
    out << "{\"name\":";
    value(setting.name);
    if (setting.expression) { key("expression"); out << setting.expression; }
    if (setting.reset) { key("reset"); value(true); }
    key("range"); range(setting.origin);
    out << '}';
  }
  void value(const HologresPropertyColumn &column) {
    constexpr const char *modes[]{"default", "asc", "desc", "on", "off", "auto"};
    out << "{\"name\":";
    value(column.name);
    key("mode"); value(std::string(modes[static_cast<std::size_t>(column.mode)]));
    out << '}';
  }
  void value(const HologresProperty &property) {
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
  template <class T> void list(const std::vector<T> &values) {
    out << '[';
    bool comma = false;
    for (const auto &v : values) {
      if (comma)
        out << ',';
      comma = true;
      value(v);
    }
    out << ']';
  }
  void key(const char *name) {
    out << ',';
    value(std::string(name));
    out << ':';
  }
  template<class Name>
  void oraclePartitionQuantity(const OraclePartitionQuantity<Name> &quantity) {
    out << "{\"count\":" << quantity.count;
    key("tablespaces");
    list(quantity.tablespaces);
    out << '}';
  }
  template<class Name>
  void oraclePartitionDescriptor(const OraclePartitionDescriptor<Name> &part) {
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
  void oraclePartitionTuple(const std::vector<OraclePartitionBound> &tuple) {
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
  void oraclePartitionBounds(const std::vector<std::vector<OraclePartitionBound>> &bounds) {
    out << '[';
    for (std::size_t i = 0; i < bounds.size(); ++i) {
      if (i) out << ',';
      oraclePartitionTuple(bounds[i]);
    }
    out << ']';
  }
  template<class Name, class Qualified>
  void oraclePartitionOperation(const BasicOraclePartitionOperation<Name, Qualified> &operation) {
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
  template<class Name>
  void oraclePartition(const BasicOraclePartitionSpec<Name> &partition) {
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
  template<class Name>
  void partitionDefinitions(const std::vector<PartitionDefinition<Name>> &definitions) {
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

  template<class Name>
  void mysqlPartition(const BasicTablePartition<Name> &partition) {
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
  template<class Name>
  void drdsLayout(const BasicDrdsLayout<Name> &layout) {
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

  template<class Name>
  void polarDbXIndex(const BasicPolarDbXIndex<Name> &index) {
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

  void range(SourceRange origin) {
    out << '[' << origin.begin << ',' << origin.end << ']';
  }
  template <class Q> void type(const BasicTypeSpec<Q> &t) {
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
  template <class N, class Q> void constraint(const BasicConstraint<N, Q> &k) {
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
  void postgresForeignOptions(const std::vector<PgForeignOption> &options) {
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
  void mppEncoding(const MppColumnEncoding &encoding) {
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
  void sequenceOptions(const SequenceOptions &options) {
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
  template <class Q> void auroraDsqlSequence(const BasicAuroraDsqlSequence<Q> &seq, const char *field) {
    key(field); out << "{\"range\":"; range(seq.origin);
    if (seq.explicitBigint) { key("explicitBigint"); range(*seq.explicitBigint); }
    if (seq.ownedBy) { key("ownedBy"); list(*seq.ownedBy); }
    if (!seq.identitySequenceName.empty()) { key("sequenceName"); list(seq.identitySequenceName); }
    if (!seq.identityOptions.empty()) sequenceOptions(seq.identityOptions);
    out << '}';
  }
  void auroraDsqlStorage(const AuroraDsqlColumnStorage &storage) {
    constexpr const char *modes[]{"PLAIN", "EXTERNAL", "EXTENDED", "MAIN", "DEFAULT"};
    key("auroraDsqlStorage");
    out << "{\"mode\":";
    value(std::string(modes[static_cast<std::size_t>(storage.mode)]));
    key("range"); range(storage.origin);
    out << '}';
  }
  template <class N, class Q> void column(const BasicColumnSpec<N, Q> &col) {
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
  template <class Options> void indexOptions(const Options &options) {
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
  void cqlOptions(const std::vector<CqlOptionEntry> &options) {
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
  void db2zTable(const Db2zTableOptions &table) {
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
  template <class N, class Q> void ddl(const BasicDdl<N, Q> &d) {
    out << "{\"object\":";
    value(std::string(objectKindName(d.object)));
    key("name");
    list(d.name);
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
        if constexpr (std::is_same_v<Change, PgTypeRename<N>>) {
          value(std::string("rename"));
          key("newName"); value(change.newName);
        } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<N>>) {
          value(std::string("set-schema"));
          key("schema"); value(change.schema);
        } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<N>>) {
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
          else if constexpr (std::is_same_v<Value, PgDatabaseNameValue<NamePart>> ||
                             std::is_same_v<Value, PgDatabaseNameValue<std::string>>) value(setting.name);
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
    if (const auto *fn = d.template getExt<MySqlLoadableFunction>()) {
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
    if (const auto *lock = d.template getExt<SapAseTableLock>()) {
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
    if (const auto *storagePtr = d.template getExt<HanaTableStorage>()) {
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
      comma = false;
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
      comma = false;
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
};
} // namespace
void dumpDdl(std::ostream &out, const Compilation &c, const DdlSyntax &ddl) {
  DdlJson writer(out, c);
  writer.ddl(ddl);
}
void dumpDdl(std::ostream &out, const Compilation &c, const ModelDdl &ddl) {
  DdlJson writer(out, c);
  writer.ddl(ddl);
}
} // namespace quesail::sql::compiler

namespace quesail::sql::compiler {
void dumpTypeSpec(std::ostream &out,const Compilation &c,const BasicTypeSpec<QualifiedName> &type) {DdlJson(out,c).type(type);}
void dumpTypeSpec(std::ostream &out,const Compilation &c,const BasicTypeSpec<std::vector<std::string>> &type) {DdlJson(out,c).type(type);}
}
