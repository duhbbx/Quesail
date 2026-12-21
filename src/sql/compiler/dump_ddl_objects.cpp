#include "dump_internal.hpp"
#include <functional>
#include <iomanip>
#include <ostream>

namespace quesail::sql::compiler::dump_detail {
namespace {
struct ValueHelper {
  std::ostream &out; const Compilation &c;
  void operator()(const std::string &t) const { out << json(t); }
  void operator()(const NamePart &p) const { namePartJson(out, c, p); }
  void operator()(bool b) const { out << (b ? "true" : "false"); }
  template <class T> void operator()(const std::optional<T> &o) const {
    if (o) (*this)(*o); else out << "null";
  }
  template <class T> auto operator()(T v) const -> std::enable_if_t<std::is_arithmetic_v<T> && !std::is_same_v<T, bool>> {
    out << v;
  }
};
template <class Name, class Qualified>
void emitDdlObjects(
    std::ostream &out, const Compilation &c, const BasicDdl<Name, Qualified> &d,
    const std::function<void(const BasicColumnSpec<Name, Qualified> &)> &column,
    const std::function<void(const std::vector<typename ConflictTarget<Qualified>::Option> &)> &indexOptions,
    const std::function<void(const MppColumnEncoding &)> &mppEncoding,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &cqlOptions,
    const std::function<void()> &onDrdsLayout,
    const std::function<void()> &onPolarDbXIndex,
    const std::function<void()> &onCrateTable,
    const std::function<void()> &onHologresProperties) {
  auto range = [&](SourceRange origin) { dump_detail::range(out, origin); };
  ValueHelper value{out, c};
  auto key = [&](const char *name) { out << ','; value(std::string(name)); out << ':'; };
  auto list = [&](const auto &values) {
    out << '['; bool comma = false;
    for (const auto &v : values) { if (comma) out << ','; comma = true; value(v); }
    out << ']';
  };
    if (const auto *securityPtr = d.template getExt<SpannerViewSecurity>()) {
      const auto &security = *securityPtr;
      key("spannerViewSecurity"); out << "{\"mode\":";
      value(std::string(security.mode == SpannerViewSecurityMode::Invoker ? "INVOKER" : "DEFINER"));
      key("explicitClause"); out << (security.explicitClause ? "true" : "false");
      if (security.postgresInvokerOption) {
        key("postgresInvokerOption"); out << (*security.postgresInvokerOption ? "true" : "false");
      }
      key("range"); range(security.origin);
      out << '}';
    }
    if (d.spannerTtl) {
      const auto &ttl = *d.spannerTtl;
      key("spannerTtl"); out << "{\"action\":";
      constexpr const char *actions[]{"create", "add", "alter", "drop"};
      value(std::string(actions[static_cast<std::size_t>(ttl.action)]));
      if (ttl.column) {
        key("column"); value(*ttl.column);
        key("interval"); value(ttl.interval);
        key("days"); if (ttl.days) out << *ttl.days; else out << "null";
        key("columnOrigin"); range(ttl.columnOrigin);
        key("intervalOrigin"); range(ttl.intervalOrigin);
      }
      key("range"); range(ttl.origin);
      out << '}';
    }
    if (d.tdengineSuperTable) {
      key("tdengineSuperTable");
      out << "true";
      key("tdengineTags");
      out << '[';
      for (std::size_t i = 0; i < d.tdengineTags.size(); ++i) {
        if (i) out << ',';
        column(d.tdengineTags[i]);
      }
      out << ']';
    }
    if (d.tdengineSubtable) {
      const auto &child = *d.tdengineSubtable;
      key("tdengineSubtable");
      out << "{\"range\":";
      range(child.origin);
      key("tagColumns");
      out << '[';
      for (std::size_t i = 0; i < child.columns.size(); ++i) {
        if (i) out << ',';
        value(child.columns[i]);
      }
      out << ']';
      key("tagValues");
      out << '[';
      for (std::size_t i = 0; i < child.values.size(); ++i) {
        if (i) out << ',';
        out << child.values[i];
      }
      out << "]}";
    }
    if (const auto *ttl = d.template getExt<IoTDbTtl>()) {
      key("iotDbTtl");
      out << "{\"range\":";
      range(ttl->origin);
      if (ttl->kind == IoTDbTtlKind::Default)
        out << ",\"default\":true";
      else
        out << ",\"milliseconds\":" << ttl->milliseconds;
      out << '}';
    }
    if (d.questDbTable) {
      const auto &layout = *d.questDbTable;
      key("questDbTable");
      out << '{';
      if (layout.timestamp) {
        out << "\"timestamp\":";
        value(*layout.timestamp);
      }
      if (layout.partition) {
        if (layout.timestamp) out << ',';
        const char *unit = "";
        switch (*layout.partition) {
        case QuestDbPartition::None: unit = "NONE"; break;
        case QuestDbPartition::Hour: unit = "HOUR"; break;
        case QuestDbPartition::Day: unit = "DAY"; break;
        case QuestDbPartition::Week: unit = "WEEK"; break;
        case QuestDbPartition::Month: unit = "MONTH"; break;
        case QuestDbPartition::Year: unit = "YEAR"; break;
        }
        out << "\"partition\":";
        value(std::string(unit));
        key("partitionRange");
        range(layout.partitionRange);
      }
      out << '}';
    }
    if (!d.cnosDbDatabaseOptions.empty()) {
      key("cnosDbDatabaseOptions");
      out << '[';
      bool comma = false;
      for (const auto &option : d.cnosDbDatabaseOptions) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":";
        value(std::string(cnosDbDatabaseOptionName(option.kind)));
        key("spelling"); value(option.spelling);
        key("range"); range(option.origin);
        key("valueRange"); range(option.valueOrigin);
        if (const auto *duration = std::get_if<CnosDbDuration>(&option.value)) {
          key("unlimited"); value(duration->unlimited);
          key("seconds"); out << duration->seconds;
          key("nanoseconds"); out << duration->nanoseconds;
        } else if (const auto *number = std::get_if<std::uint64_t>(&option.value)) {
          key("number"); out << *number;
        } else if (const auto *precision = std::get_if<CnosDbPrecision>(&option.value)) {
          key("fractionalDigits"); out << static_cast<int>(*precision);
        } else if (const auto *flag = std::get_if<bool>(&option.value)) {
          key("enabled"); value(*flag);
        }
        out << '}';
      }
      out << ']';
    }
    if (!d.cnosDbTags.empty()) {
      key("cnosDbTags");
      out << '[';
      for (std::size_t i = 0; i < d.cnosDbTags.size(); ++i) {
        if (i) out << ',';
        value(d.cnosDbTags[i]);
      }
      out << ']';
    }
    if (d.informixNoLog) {
      key("informixNoLog");
      range(*d.informixNoLog);
    }
    if (d.teradataCtas) {
      const auto &ctas = *d.teradataCtas;
      const auto statistics = ctas.statistics == TeradataCtasStatistics::Copy ? "copy" :
          ctas.statistics == TeradataCtasStatistics::EmptyHistograms ? "empty-histograms" :
          ctas.statistics == TeradataCtasStatistics::Omit ? "omit" : "default";
      key("teradataCtas");
      out << "{\"source\":";
      value(std::string(ctas.tableSource ? "table" : "query"));
      key("statistics"); value(std::string(statistics));
      key("range"); range(ctas.origin);
      key("sourceRange"); range(ctas.sourceOrigin);
      key("dataRange"); range(ctas.dataOrigin);
      if (ctas.statisticsOrigin.end) {
        key("statisticsRange");
        range(ctas.statisticsOrigin);
      }
      out << '}';
    }
    if (d.teradataMultiset) {
      key("teradataMultiset");
      out << (*d.teradataMultiset ? "true" : "false");
    }
    if (d.transwarpLayout) {
      const auto &layout = *d.transwarpLayout;
      key("transwarpLayout");
      out << "{\"format\":";
      value(layout.format);
      key("external");
      value(layout.external);
      key("location");
      value(layout.location);
      key("range");
      range(layout.origin);
      if (layout.bucketCount) {
        key("bucketCount");
        out << *layout.bucketCount;
      }
      const auto list = [&](const char *label, const auto &nodes, auto write) {
        key(label);
        out << '[';
        bool first = true;
        for (const auto &node : nodes) {
          if (!first) out << ',';
          first = false;
          write(node);
        }
        out << ']';
      };
      list("bucketColumns", layout.bucketColumns, [&](const auto &entry) { value(entry); });
      list("rowKey", layout.rowKey, [&](const auto &entry) { value(entry); });
      list("partitionColumns", layout.partitionColumns, [&](const auto &entry) { column(entry); });
      list("order", layout.order, [&](const auto &entry) {
        out << "{\"column\":";
        value(entry.column);
        key("descending");
        value(entry.descending);
        key("range");
        range(entry.origin);
        out << '}';
      });
      list("properties", layout.properties, [&](const auto &entry) {
        out << "{\"name\":";
        value(entry.name);
        key("value");
        value(entry.value);
        key("range");
        range(entry.origin);
        out << '}';
      });
      out << '}';
    }
    if (d.transwarpSecondaryIndex) {
      key("transwarpSecondaryIndex");
      out << "{\"column\":";
      value(d.transwarpSecondaryIndex->column);
      key("add");
      value(d.transwarpSecondaryIndex->add);
      key("range");
      range(d.transwarpSecondaryIndex->origin);
      out << '}';
    }
    if (d.cqlIndex) {
      const auto &index = *d.cqlIndex;
      constexpr const char *implementations[]{"default", "local-table", "storage-attached", "custom"};
      constexpr const char *selectors[]{"column", "keys", "values", "entries", "full"};
      key("cqlIndex");
      out << "{\"range\":";
      range(index.origin);
      key("implementation"); value(std::string(implementations[static_cast<std::size_t>(index.implementation)]));
      key("custom"); value(index.custom);
      if (index.className) { key("class"); value(*index.className); }
      key("localPartition"); list(index.localPartition);
      key("targets");
      out << '[';
      bool comma = false;
      for (const auto &target : index.targets) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":";
        value(target.column);
        key("selector"); value(std::string(selectors[static_cast<std::size_t>(target.selector)]));
        key("range"); range(target.origin);
        out << '}';
      }
      out << ']';
      if (index.optionsSpecified) { key("options"); cqlOptions(index.options); }
      out << '}';
    }
    if (d.couchbaseIndex) {
      const auto &index = *d.couchbaseIndex;
      constexpr const char *actions[]{"create", "build", "drop"};
      key("couchbaseIndex");
      out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(index.action)]));
      key("engine"); value(std::string(index.engine == CouchbaseIndexEngine::Fts ? "fts" : "gsi"));
      if (index.engine != CouchbaseIndexEngine::ImplicitGsi) { key("explicitUsing"); value(true); }
      if (index.primary) { key("primary"); value(true); }
      if (index.legacyDropTarget) { key("legacyDropTarget"); value(true); }
      if (index.nameSpace) { key("namespace"); value(*index.nameSpace); }
      if (index.guard != CouchbaseExistencePlacement::None) {
        key("existenceGuard");
        value(std::string(index.guard == CouchbaseExistencePlacement::Prefix ? "prefix" : "suffix"));
      }
      if (!index.includeMissing.empty()) {
        key("includeMissing");
        out << '[';
        bool first = true;
        for (const auto &[position, origin] : index.includeMissing) {
          if (!first) out << ',';
          first = false;
          out << "{\"key\":";
          value(position);
          key("range"); range(origin);
          out << '}';
        }
        out << ']';
      }
      if (index.options) { key("options"); value(index.options); }
      if (!index.hashPartitionKeys.empty()) {
        key("hashPartitionKeys");
        out << '[';
        bool first = true;
        for (const auto part : index.hashPartitionKeys) {
          if (!first) out << ',';
          first = false;
          value(part);
        }
        out << ']';
      }
      if (!index.build.empty()) {
        key("build");
        out << '[';
        bool first = true;
        for (const auto &entry : index.build) {
          if (!first) out << ',';
          first = false;
          out << '{';
          if (const auto *expression = std::get_if<ExprId>(&entry.value)) {
            out << "\"expression\":";
            value(*expression);
          } else {
            out << "\"name\":";
            value(std::get<Name>(entry.value));
          }
          key("range"); range(entry.origin);
          out << '}';
        }
        out << ']';
      }
      key("range"); range(index.origin);
      out << '}';
    }
    if (d.couchbaseNamespace) {
      const auto &spec = *d.couchbaseNamespace;
      key("couchbaseNamespace");
      out << "{\"object\":";
      value(std::string(spec.object == CouchbaseNamespaceObject::Scope ? "scope" : "collection"));
      if (spec.nameSpace) { key("namespace"); value(*spec.nameSpace); }
      if (spec.guard != CouchbaseExistencePlacement::None) {
        key("existenceGuard");
        value(std::string(spec.guard == CouchbaseExistencePlacement::Prefix ? "prefix" : "suffix"));
      }
      if (spec.options) { key("options"); value(spec.options); }
      key("nameRange"); range(spec.nameOrigin);
      key("range"); range(spec.origin);
      out << '}';
    }
    if (const auto *specPtr = d.template getExt<CqlKeyspaceSpec>()) {
      const auto &spec = *specPtr;
      key("cqlKeyspace");
      out << "{\"range\":";
      range(spec.origin);
      if (spec.durableWrites) { key("durableWrites"); value(*spec.durableWrites); }
      if (spec.replication) {
        const auto &policy = *spec.replication;
        constexpr const char *strategies[]{"default", "simple", "network-topology", "local", "custom"};
        key("replication");
        out << "{\"strategy\":";
        value(std::string(strategies[static_cast<std::size_t>(policy.strategy)]));
        if (policy.className) { key("class"); value(*policy.className); }
        key("range"); range(policy.origin);
        key("options"); cqlOptions(policy.options);
        out << '}';
      }
      if (spec.tablets) {
        key("tablets");
        out << "{\"range\":";
        range(spec.tablets->origin);
        if (spec.tablets->enabled) { key("enabled"); value(*spec.tablets->enabled); }
        if (spec.tablets->initial) { key("initial"); out << *spec.tablets->initial; }
        out << '}';
      }
      out << '}';
    }
    if (d.cqlLayout) {
      const auto &layout = *d.cqlLayout;
      key("cqlLayout");
      out << "{\"clusteringOrder\":[";
      for (std::size_t i = 0; i < layout.clusteringOrder.size(); ++i) {
        if (i) out << ',';
        const auto &column = layout.clusteringOrder[i];
        out << "{\"column\":";
        value(column.name);
        key("descending");
        value(column.descending);
        out << '}';
      }
      out << ']';
      if (layout.defaultTtl) {
        key("defaultTtl");
        out << *layout.defaultTtl;
      }
      out << '}';
    }
    if (d.flinkLayout) {
      const auto &layout = *d.flinkLayout;
      key("flinkLayout");
      out << "{\"partitionColumns\":";
      list(layout.partitionColumns);
      if (layout.watermark) {
        key("watermark");
        out << "{\"column\":";
        value(layout.watermark->column);
        key("expression");
        out << layout.watermark->expression;
        out << '}';
      }
      key("options");
      out << '[';
      bool first = true;
      for (const auto &option : layout.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"key\":";
        value(option.key);
        key("value");
        value(option.value);
        out << '}';
      }
      out << "]}";
    }
    if (d.vastbaseLayout) {
      const auto &layout = *d.vastbaseLayout;
      key("vastbaseLayout");
      out << "{\"clusterKey\":";
      list(layout.clusterKey);
      if (layout.orientation) {
        key("orientation");
        value(std::string(*layout.orientation == TableStorageOrientation::Column ? "COLUMN" : "ROW"));
      }
      if (layout.compressed) {
        key("compressed");
        value(*layout.compressed);
      }
      key("parameters");
      out << '[';
      bool first = true;
      for (const auto &parameter : layout.parameters) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(parameter.name);
        key("kind");
        out << static_cast<int>(parameter.kind);
        key("value");
        value(parameter.value);
        key("range");
        range(parameter.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.sunDbLayout) {
      constexpr std::string_view placements[]{"CLONED", "HASH", "RANGE", "LIST", "REBALANCE"};
      constexpr std::string_view boundaries[]{"VALUES", "MAXVALUE", "DEFAULT"};
      const auto &layout = *d.sunDbLayout;
      key("sunDbLayout");
      out << "{\"placement\":";
      value(std::string(placements[static_cast<unsigned>(layout.placement)]));
      key("keys");
      list(layout.keys);
      key("clusterWide");
      value(layout.clusterWide);
      key("groups");
      list(layout.groups);
      if (layout.count) {
        key("count");
        out << *layout.count;
      }
      key("shards");
      out << '[';
      bool first = true;
      for (const auto &shard : layout.shards) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(shard.name);
        if (shard.group) {
          key("group");
          value(*shard.group);
        }
        key("boundary");
        value(std::string(boundaries[static_cast<unsigned>(shard.boundary)]));
        key("values");
        out << '[';
        for (std::size_t i = 0; i < shard.values.size(); ++i) {
          if (i) out << ',';
          out << shard.values[i];
        }
        out << ']';
        key("range");
        range(shard.origin);
        out << '}';
      }
      out << ']';
      key("range");
      range(layout.origin);
      out << '}';
    }
    if (d.goldenDistribution) {
      const auto &distribution = *d.goldenDistribution;
      key("goldenDistribution");
      out << "{\"method\":";
      value(std::string(distribution.range ? "RANGE" : "HASH"));
      key("keys");
      out << '[';
      for (std::size_t i = 0; i < distribution.keys.size(); ++i) {
        if (i) out << ',';
        value(distribution.keys[i]);
      }
      out << ']';
      key("shards");
      out << '[';
      bool first = true;
      for (const auto &shard : distribution.shards) {
        if (!first) out << ',';
        first = false;
        out << "{\"group\":";
        value(shard.group);
        key("maximum");
        value(shard.maximum);
        key("bound");
        out << '[';
        for (std::size_t i = 0; i < shard.bound.size(); ++i) {
          if (i) out << ',';
          out << shard.bound[i];
        }
        out << ']';
        key("range");
        range(shard.origin);
        out << '}';
      }
      out << ']';
      key("range");
      range(distribution.origin);
      out << '}';
    }
    if (!d.manticoreTableOptions.empty()) {
      key("manticoreTableOptions");
      out << '[';
      bool first = true;
      for (const auto &option : d.manticoreTableOptions) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(option.name);
        key("value");
        value(option.value);
        key("range");
        range(option.origin);
        out << '}';
      }
      out << ']';
    }
    if (d.xuguPartitions) {
      const auto write = [&](const auto &level) {
        out << "{\"method\":";
        value(std::string(level.method == PartitionMethod::Hash ? "HASH" :
                          level.method == PartitionMethod::Range ? "RANGE" : "LIST"));
        key("range");
        range(level.origin);
        key("keys");
        out << '[';
        bool first = true;
        for (const auto &column : level.keys) {
          if (!first) out << ',';
          first = false;
          value(column);
        }
        out << ']';
        if (level.count) {
          key("count");
          out << *level.count;
        }
        if (level.interval) {
          key("interval");
          out << "{\"amount\":" << level.interval->amount;
          key("unit");
          value(std::string(intervalUnitName(level.interval->unit)));
          out << '}';
        }
        key("entries");
        out << '[';
        first = true;
        for (const auto &entry : level.entries) {
          if (!first) out << ',';
          first = false;
          out << "{\"name\":";
          value(entry.name);
          constexpr const char *boundaries[]{"VALUES", "MAXVALUES", "OTHERVALUES"};
          key("boundary");
          value(std::string(boundaries[static_cast<std::size_t>(entry.boundary)]));
          key("range");
          range(entry.origin);
          key("values");
          out << '[';
          for (std::size_t i = 0; i < entry.values.size(); ++i) {
            if (i) out << ',';
            out << entry.values[i];
          }
          out << "]}";
        }
        out << "]}";
      };
      key("xuguPartitions");
      out << "{\"primary\":";
      write(d.xuguPartitions->primary);
      if (d.xuguPartitions->secondary) {
        key("secondary");
        write(*d.xuguPartitions->secondary);
      }
      out << '}';
    }
    if (d.mppStorage) {
      const auto &storage = *d.mppStorage;
      key("mppStorage");
      out << "{\"range\":";
      range(storage.origin);
      key("accessMethod");
      list(storage.accessMethod);
      if (storage.orientation) {
        key("orientation");
        value(std::string(*storage.orientation == MppStorageOrientation::Row ? "row" : "column"));
      }
      if (storage.appendOptimized) { key("appendOptimized"); value(*storage.appendOptimized); }
      if (storage.checksum) { key("checksum"); value(*storage.checksum); }
      if (storage.encoding) { key("encoding"); mppEncoding(*storage.encoding); }
      if (!storage.relOptions.empty()) { key("options"); indexOptions(storage.relOptions); }
      key("columnEncodings");
      out << '[';
      bool comma = false;
      for (const auto &column : storage.columnEncodings) {
        if (comma) out << ',';
        comma = true;
        out << "{\"column\":";
        value(column.column);
        key("encoding"); mppEncoding(column.encoding);
        out << '}';
      }
      out << "]}";
    }
    if (const auto *storagePtr = d.template getExt<GBase8cStorage>()) {
      const auto &storage = *storagePtr;
      key("gbase8cStorage");
      out << "{\"range\":";
      range(storage.origin);
      if (storage.orientation) {
        key("orientation");
        value(std::string(*storage.orientation == GBase8cOrientation::Row ? "ROW" : "COLUMN"));
      }
      if (storage.fillFactor) {
        key("fillFactor");
        out << *storage.fillFactor;
      }
      if (storage.compressed) {
        key("compressed");
        value(*storage.compressed);
      }
      out << '}';
    }
    if (d.iotDbTree) {
      const auto &tree = *d.iotDbTree;
      key("iotDbTree");
      out << "{\"aligned\":";
      value(tree.aligned);
      key("measurements");
      out << '[';
      bool first = true;
      for (const auto &measurement : tree.measurements) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(measurement.name);
        key("alias");
        value(measurement.alias);
        key("type");
        value(measurement.type);
        key("encoding");
        value(measurement.encoding);
        key("compressor");
        value(measurement.compressor);
        const auto properties = [&](const char *label, const auto &entries) {
          key(label);
          out << '[';
          bool firstProperty = true;
          for (const auto &entry : entries) {
            if (!firstProperty) out << ',';
            firstProperty = false;
            out << "{\"key\":";
            value(entry.first);
            key("value");
            value(entry.second);
            out << '}';
          }
          out << ']';
        };
        properties("tags", measurement.tags);
        properties("attributes", measurement.attributes);
        key("range");
        range(measurement.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.gbase8sLayout) {
      const auto &layout = *d.gbase8sLayout;
      key("gbase8sLayout");
      out << "{\"dbspace\":";
      value(layout.dbspace);
      if (layout.tableKind) {
        key("tableKind");
        value(std::string(*layout.tableKind == GBase8sTableKind::Raw ? "RAW" : "STANDARD"));
      }
      if (layout.logging) {
        constexpr const char *modes[]{"UNBUFFERED", "BUFFERED", "ANSI"};
        key("logging");
        value(std::string(modes[static_cast<std::size_t>(*layout.logging)]));
      }
      if (layout.nlsCaseInsensitive) {
        key("nlsCaseInsensitive");
        value(*layout.nlsCaseInsensitive);
      }
      if (layout.lockMode) {
        key("lockMode");
        value(std::string(*layout.lockMode == GBase8sLockMode::Row ? "ROW" : "PAGE"));
      }
      if (layout.fragmentation) {
        const auto &fragments = *layout.fragmentation;
        key("fragmentation");
        out << "{\"strategy\":";
        value(std::string(fragments.roundRobin ? "ROUND ROBIN" : "EXPRESSION"));
        key("range");
        range(fragments.origin);
        key("entries");
        out << '[';
        bool first = true;
        for (const auto &entry : fragments.entries) {
          if (!first) out << ',';
          first = false;
          out << "{\"name\":";
          value(entry.name);
          key("dbspace");
          value(entry.dbspace);
          key("remainder");
          value(entry.remainder);
          key("predicate");
          out << entry.predicate;
          key("range");
          range(entry.origin);
          out << '}';
        }
        out << "]}";
      }
      out << '}';
    }
    if (d.sharding) {
      const auto &sharding = *d.sharding;
      constexpr const char *placements[]{"DEFAULT", "HASH", "BROADCAST", "SINGLE", "SHARD"};
      key("sharding");
      out << "{\"placement\":";
      value(std::string(placements[static_cast<std::size_t>(sharding.placement)]));
      key("key");
      value(sharding.key);
      key("group");
      value(sharding.group);
      key("range");
      range(sharding.origin);
      out << '}';
    }
    if (d.drdsLayout) {
      key("drdsLayout");
      onDrdsLayout();
    }
    if (d.fireboltTable) {
      const auto &layout = *d.fireboltTable;
      key("fireboltTable"); out << "{\"kind\":";
      value(std::string(layout.kind == FireboltTableKind::Dimension ? "dimension" : "fact"));
      if (layout.kindOrigin) { key("kindRange"); range(*layout.kindOrigin); }
      if (layout.clone) { key("clone"); value(true); }
      if (layout.primaryOrigin) {
        constexpr const char *actions[]{"none", "define", "replace", "drop"};
        key("primaryIndexAction"); value(std::string(actions[static_cast<std::size_t>(layout.primaryIndexAction)]));
        key("primaryIndex"); list(layout.primaryIndex);
        key("primaryRange"); range(*layout.primaryOrigin);
      }
      if (layout.partitionOrigin) {
        key("partitionExpressions"); out << '[';
        bool comma = false;
        for (const auto expression : layout.partitions) {
          if (comma) out << ',';
          comma = true;
          out << expression;
        }
        out << ']';
        key("partitionRange"); range(*layout.partitionOrigin);
      }
      if (layout.optionsOrigin) {
        key("options"); out << '[';
        bool comma = false;
        for (const auto &option : layout.options) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":"; value(option.name);
          key("expression"); out << option.expression;
          key("range"); range(option.origin);
          out << '}';
        }
        out << ']';
        key("optionsRange"); range(*layout.optionsOrigin);
      }
      out << '}';
    }
    if (d.synapseTable) {
      const auto &layout = *d.synapseTable;
      constexpr const char *distributions[]{"default", "round-robin", "hash", "replicate"};
      constexpr const char *storage[]{"default", "heap", "clustered-index", "columnstore"};
      key("synapseTable"); out << "{\"distribution\":";
      value(std::string(distributions[static_cast<std::size_t>(layout.distribution)]));
      key("distributionKeys"); list(layout.distributionKeys);
      key("storage"); value(std::string(storage[static_cast<std::size_t>(layout.storage)]));
      if (layout.maxDop) { key("maxDop"); out << *layout.maxDop; }
      if (layout.maxDopOrigin) { key("maxDopRange"); range(*layout.maxDopOrigin); }
      if (!layout.indexKeys.empty()) {
        key("indexKeys"); out << '[';
        bool comma = false;
        for (const auto &index : layout.indexKeys) {
          if (comma) out << ',';
          comma = true;
          out << "{\"column\":"; value(index.column);
          if (index.descending) { key("descending"); value(*index.descending); }
          key("range"); range(index.origin);
          out << '}';
        }
        out << ']';
      }
      if (layout.partition) {
        key("partition"); out << "{\"column\":"; value(layout.partition->column);
        key("right"); value(layout.partition->right);
        key("boundaries"); out << '[';
        bool comma = false;
        for (const auto bound : layout.partition->boundaries) {
          if (comma) out << ',';
          comma = true;
          out << bound;
        }
        out << ']';
        key("range"); range(layout.partition->origin);
        out << '}';
      }
      key("range"); range(layout.origin);
      out << '}';
    }
    if (const auto *rowIds = d.template getExt<EdbTableRowIds>()) {
      key("edbTableRowIds");
      out << "{\"enabled\":" << (rowIds->enabled ? "true" : "false");
      if (rowIds->origin) {
        out << ",\"range\":";
        range(*rowIds->origin);
      }
      out << '}';
    }
    if (d.snowflakeClone) {
      const auto &clone = *d.snowflakeClone;
      key("snowflakeClone"); out << "{\"source\":";
      list(clone.source);
      if (clone.snapshot) {
        constexpr const char *kinds[]{"timestamp", "offset", "statement"};
        const auto &point = *clone.snapshot;
        out << ",\"snapshot\":{\"kind\":";
        value(std::string(kinds[static_cast<std::size_t>(point.kind)]));
        key("value"); out << point.value;
        key("before"); value(point.before);
        key("range"); range(point.origin);
        out << '}';
      }
      if (clone.ignoreRetention) { key("ignoreRetention"); value(true); }
      if (clone.ignoreHybridTables) { key("ignoreHybridTables"); value(true); }
      if (clone.includeInternalStages) { key("includeInternalStages"); value(true); }
      if (clone.copyGrants) { key("copyGrants"); value(true); }
      if (clone.copyTags) { key("copyTags"); value(true); }
      if (clone.copyComments) { key("copyComments"); value(true); }
      key("range"); range(clone.origin);
      out << '}';
    }
    if (d.verticaProjection) {
      const auto &projection = *d.verticaProjection;
      constexpr const char *actions[]{"create", "drop", "rename", "enable", "disable", "set-range", "remove-range"};
      constexpr const char *kinds[]{"standard", "live-aggregate", "top-k"};
      constexpr const char *segmentations[]{"default", "hash", "unsegmented"};
      key("verticaProjection"); out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(projection.action)]));
      if (projection.action == VerticaProjectionAction::Create) {
        key("kind"); value(std::string(kinds[static_cast<std::size_t>(projection.kind)]));
        key("segmentation"); value(std::string(segmentations[static_cast<std::size_t>(projection.segmentation)]));
      }
      if (projection.rename) { key("rename"); value(*projection.rename); }
      if (projection.offset) { key("offset"); out << *projection.offset; }
      if (projection.ksafeWritten) {
        key("ksafe");
        if (projection.ksafe) out << *projection.ksafe;
        else out << "null";
      }
      if (projection.lower) { key("rangeLower"); out << projection.lower; }
      if (projection.upper) { key("rangeUpper"); out << projection.upper; }
      key("columns"); out << '[';
      for (std::size_t i = 0; i < projection.columns.size(); ++i) {
        if (i) out << ',';
        const auto &column = projection.columns[i];
        out << "{\"name\":";
        value(column.name);
        if (column.encoding) { key("encoding"); value(*column.encoding); }
        if (column.accessRank) { key("accessRank"); out << *column.accessRank; }
        if (column.storageGroup) { key("storageGroup"); out << column.storageGroup; }
        key("range"); range(column.origin);
        out << '}';
      }
      out << ']';
      key("range"); range(projection.origin);
      out << '}';
    }
    if (d.db2BusinessPeriod) {
      const auto &period = *d.db2BusinessPeriod;
      key("db2BusinessPeriod"); out << "{\"start\":";
      value(period.start);
      key("end"); value(period.end);
      key("range"); range(period.origin);
      out << '}';
    }
    if (d.snowflakeDynamicTable) {
      const auto &table = *d.snowflakeDynamicTable;
      constexpr const char *actions[] = {"define", "drop", "suspend", "resume", "refresh", "rename", "set"};
      constexpr const char *refresh[] = {"auto", "full", "incremental", "adaptive"};
      key("snowflakeDynamicTable"); out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(table.action)]));
      if (table.transient) { key("transient"); value(true); }
      if (table.copySession) { key("copySession"); value(true); }
      if (table.lag) {
        if (table.lag->seconds) { key("lagSeconds"); out << *table.lag->seconds; }
        else { key("downstream"); value(true); }
        key("lagRange"); range(table.lag->origin);
      }
      if (table.warehouse) { key("warehouse"); value(*table.warehouse); }
      if (table.initializationWarehouse) { key("initializationWarehouse"); value(*table.initializationWarehouse); }
      if (table.refresh) { key("refresh"); value(std::string(refresh[static_cast<std::size_t>(*table.refresh)])); }
      if (table.initialize) {
        key("initialize"); value(std::string(*table.initialize == SnowflakeDynamicInitialize::OnCreate
                                              ? "on-create" : "on-schedule"));
      }
      if (table.schedulerEnabled) { key("schedulerEnabled"); value(*table.schedulerEnabled); }
      if (table.retentionDays) { key("retentionDays"); out << *table.retentionDays; }
      if (table.extensionDays) { key("extensionDays"); out << *table.extensionDays; }
      if (!table.columnComments.empty()) { key("columnComments"); list(table.columnComments); }
      key("range"); range(table.origin);
      out << '}';
    }
    if (d.fabricWarehouseTable) {
      const auto &table = *d.fabricWarehouseTable;
      constexpr const char *storage[] = {"warehouse", "local-temporary", "distributed-temporary"};
      key("fabricWarehouseTable"); out << "{\"storage\":";
      value(std::string(storage[static_cast<std::size_t>(table.storage)]));
      key("clusteringColumns"); list(table.clusteringColumns);
      if (table.selectInto) { key("selectInto"); range(*table.selectInto); }
      key("range"); range(table.options);
      out << '}';
    }
    if (d.cubridSerial) { key("cubridSerial"); range(*d.cubridSerial); }
    if (d.cubridSerialOwner) { key("cubridSerialOwner"); value(*d.cubridSerialOwner); }
    if (d.voltDbTable) {
      const auto &table = *d.voltDbTable;
      key("voltDbTable"); out << "{\"range\":"; range(table.origin);
      key("stream"); value(table.stream);
      if (table.partition) { key("partition"); value(*table.partition); }
      if (table.dropTtl) { key("dropTtl"); value(true); }
      if (table.ttl) {
        const auto &ttl = *table.ttl;
        key("ttl"); out << "{\"column\":"; value(ttl.column);
        key("value"); out << ttl.value;
        key("unit"); out << int(ttl.unit);
        if (ttl.batchSize) { key("batchSize"); out << *ttl.batchSize; }
        if (ttl.maxFrequency) { key("maxFrequency"); out << *ttl.maxFrequency; }
        key("range"); range(ttl.origin); out << '}';
      }
      if (table.route) {
        const auto &route = *table.route;
        key("route"); out << "{\"target\":"; value(route.target);
        key("topic"); value(route.topic);
        key("migrate"); value(route.migrate);
        const auto columns = [&](const char *label, const auto &values) {
          key(label); out << '[';
          for (std::size_t i = 0; i < values.size(); ++i) {
            if (i) out << ',';
            value(values[i]);
          }
          out << ']';
        };
        columns("keyColumns", route.key);
        columns("valueColumns", route.value);
        key("events"); out << '[';
        bool comma = false;
        constexpr const char *events[]{"insert", "delete", "update-old", "update-new"};
        for (const auto event : route.events) {
          if (comma) out << ',';
          comma = true;
          value(std::string(events[static_cast<std::size_t>(event)]));
        }
        out << ']';
        key("range"); range(route.origin); out << '}';
      }
      out << '}';
    }
    if (d.timesTenTable) {
      const auto &table = *d.timesTenTable;
      key("timesTenTable"); out << "{\"range\":"; range(table.origin);
      if (table.hashPages) {
        key("hashColumns"); list(table.hashColumns);
        key("hashPages"); out << *table.hashPages;
      }
      if (table.distribution) {
        constexpr const char *modes[]{"hash", "reference", "duplicate"};
        key("distribution"); value(std::string(modes[static_cast<std::size_t>(*table.distribution)]));
        if (!table.distributionColumns.empty()) { key("distributionColumns"); list(table.distributionColumns); }
        if (table.foreignKey) { key("foreignKey"); value(*table.foreignKey); }
      }
      if (table.aging) {
        key("aging"); out << "{\"enabled\":"; value(table.aging->enabled);
        if (table.aging->column) { key("column"); value(*table.aging->column); }
        const auto writePeriod = [&](const char *field, const TimesTenAgingPeriod &period) {
          key(field); out << "{\"amount\":" << period.amount;
          key("unit"); value(std::string(intervalUnitName(period.unit)));
          key("range"); range(period.origin); out << '}';
        };
        if (table.aging->lifetime) writePeriod("lifetime", *table.aging->lifetime);
        if (table.aging->cycle) writePeriod("cycle", *table.aging->cycle);
        out << '}';
      }
      out << '}';
    }
    if (const auto *tablePtr = d.template getExt<NetezzaTableOptions>()) {
      const auto &table = *tablePtr;
      key("netezzaTable"); out << "{\"range\":"; range(table.origin);
      if (table.backup) {
        constexpr const char *options[]{"on", "off", "data-off"};
        key("backup"); value(std::string(options[static_cast<std::size_t>(*table.backup)]));
      }
      if (table.storage) {
        key("storage"); value(std::string(*table.storage == NetezzaStorage::Block ? "block" : "object"));
      }
      if (table.retentionDays) { key("retentionDays"); out << *table.retentionDays; }
      key("organizeNone"); value(table.organizeNone);
      key("rowSecurity"); value(table.rowSecurity);
      out << '}';
    }
    if (const auto *indexPtr = d.template getExt<AlloyDbScannIndex>()) {
      const auto &index = *indexPtr;
      const auto &putInteger = [&](const char *name, const std::optional<std::uint64_t> &n) {
        if (n) { key(name); out << *n; }
      };
      key("alloyDbScann"); out << "{\"range\":"; range(index.origin);
      if (index.distance) {
        constexpr const char *names[]{"l2", "dot_product", "cosine"};
        key("distance"); value(std::string(names[static_cast<std::size_t>(*index.distance)]));
      }
      if (index.mode) { key("mode"); value(std::string(*index.mode == AlloyDbScannMode::Auto ? "auto" : "manual")); }
      if (index.quantizer) {
        constexpr const char *names[]{"flat", "sq8", "ah"};
        key("quantizer"); value(std::string(names[static_cast<std::size_t>(*index.quantizer)]));
      }
      if (index.optimization) {
        key("optimization");
        value(std::string(*index.optimization == AlloyDbScannOptimization::Balanced ? "balanced" : "search-optimized"));
      }
      putInteger("dimensions", index.dimensions);
      putInteger("leaves", index.leaves);
      putInteger("levels", index.levels);
      if (index.pca) { key("pca"); value(*index.pca); }
      if (index.autoMaintenance) { key("autoMaintenance"); value(*index.autoMaintenance); }
      out << '}';
    }
    if (d.ksqlSource) {
      const auto &source = *d.ksqlSource;
      key("ksqlSource"); out << "{\"kind\":";
      value(std::string(source.kind == KsqlSourceKind::Stream ? "stream" : "table"));
      key("readOnly"); value(source.readOnly);
      key("deleteTopic"); value(source.deleteTopic);
      key("properties"); out << '[';
      bool comma = false;
      for (const auto &property : source.properties) {
        if (comma) out << ',';
        comma = true;
        out << "{\"name\":"; value(property.name);
        key("value"); value(property.value);
        key("valueKind"); out << int(property.valueKind);
        key("range"); range(property.origin);
        out << '}';
      }
      out << ']';
      key("range"); range(source.origin);
      out << '}';
    }
    if (d.sqlAnywhereTemporaryTable) {
      const auto &table = *d.sqlAnywhereTemporaryTable;
      constexpr const char *scopes[]{"global", "local", "declared-local", "hash-local"};
      constexpr const char *policies[]{"delete", "preserve", "non-transactional"};
      key("sqlAnywhereTemporaryTable");
      out << "{\"scope\":"; value(std::string(scopes[static_cast<std::size_t>(table.scope)]));
      key("commitRows"); value(std::string(policies[static_cast<std::size_t>(table.commitRows())]));
      key("explicitCommitPolicy"); value(table.writtenCommit.has_value());
      key("shared"); value(table.shared);
      key("range"); range(table.origin);
      out << '}';
    }
    if (d.pinotTable) {
      const auto &table = *d.pinotTable;
      key("pinotTable"); out << "{\"externalOptions\":";
      value(table.externalOptions);
      if (table.type) {
        key("type"); value(std::string(*table.type == PinotTableType::Offline ? "OFFLINE" : "REALTIME"));
      }
      key("properties"); out << '[';
      bool comma = false;
      for (const auto &property : table.properties) {
        if (comma) out << ',';
        comma = true;
        out << "{\"key\":"; value(property.key);
        key("value"); value(property.value);
        key("range"); range(property.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.drillTable) {
      key("drillTable"); out << "{\"partitionColumns\":";
      list(d.drillTable->partitions);
      out << '}';
    }
    if (d.crateTable) onCrateTable();
    if (d.ydbTable) {
      const auto &layout = *d.ydbTable;
      key("ydbTable"); out << "{\"partitions\":";
      list(layout.partitions);
      if (layout.storage) {
        key("storage");
        value(std::string(*layout.storage == YdbStorage::Row ? "row" : "column"));
      }
      if (layout.settingsOrigin) { key("settingsRange"); range(*layout.settingsOrigin); }
      if (!layout.settings.empty()) {
        key("settings"); out << '[';
        bool comma = false;
        for (const auto &setting : layout.settings) {
          if (comma) out << ',';
          comma = true;
          out << "{\"name\":";
          value(setting.name);
          key("value"); value(setting.value);
          key("range"); range(setting.origin);
          if (setting.reset) { key("reset"); value(true); }
          if (setting.integer) { key("integer"); out << *setting.integer; }
          if (setting.enabled) { key("enabled"); value(*setting.enabled); }
          if (setting.expression) { key("expression"); out << setting.expression; }
          out << '}';
        }
        out << ']';
      }
      if (layout.ttl) {
        const auto &policy = *layout.ttl;
        key("ttl"); out << "{\"column\":";
        value(policy.column);
        key("columnRange"); range(policy.columnOrigin);
        key("range"); range(policy.origin);
        if (policy.unit) {
          constexpr const char *units[]{"seconds", "milliseconds", "microseconds", "nanoseconds"};
          key("unit"); value(std::string(units[static_cast<std::size_t>(*policy.unit)]));
        }
        key("tiers"); out << '[';
        bool comma = false;
        for (const auto &tier : policy.tiers) {
          if (comma) out << ',';
          comma = true;
          out << "{\"duration\":";
          value(tier.duration);
          if (tier.microseconds) { key("microseconds"); out << *tier.microseconds; }
          key("externalSource"); list(tier.externalSource);
          key("range"); range(tier.origin);
          out << '}';
        }
        out << "]}";
      }
      if (layout.resetTtl) { key("resetTtl"); value(true); }
      out << '}';
    }
    if (d.monetDbTable) {
      constexpr const char *kinds[]{"regular", "merge", "replica"};
      constexpr const char *strategies[]{"none", "range", "values"};
      const auto &layout = *d.monetDbTable;
      key("monetDbTable");
      out << "{\"kind\":";
      value(std::string(kinds[static_cast<std::size_t>(layout.kind)]));
      key("partitionStrategy"); value(std::string(strategies[static_cast<std::size_t>(layout.strategy)]));
      key("range"); range(layout.origin);
      if (layout.key) {
        key("key"); out << layout.key;
        key("namedColumn"); value(layout.namedColumn);
      }
      out << '}';
    }
    if (const auto *indexPtr = d.template getExt<MonetDbIndexSyntax>()) {
      constexpr const char *kinds[]{"declared", "imprints", "ordered"};
      const auto &index = *indexPtr;
      key("monetDbIndex");
      out << "{\"kind\":";
      value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
      key("uniqueSpelling"); value(index.uniqueSpelling);
      key("origin"); range(index.origin);
      out << '}';
    }
    if (const auto *accessPtr = d.template getExt<MonetDbTableAccess>()) {
      constexpr const char *modes[]{"read-write", "read-only", "insert-only"};
      key("monetDbTableAccess");
      value(std::string(modes[static_cast<std::size_t>(accessPtr->mode)]));
      key("monetDbTableAccessRange"); range(accessPtr->origin);
    }
    if (d.monetDbLink) {
      constexpr const char *actions[]{"add", "set", "drop"};
      constexpr const char *bounds[]{"none", "range", "values", "null-only"};
      const auto &link = *d.monetDbLink;
      key("monetDbLink");
      out << "{\"action\":";
      value(std::string(actions[static_cast<std::size_t>(link.action)]));
      key("relation"); list(link.relation);
      key("relationRange"); range(link.relationOrigin);
      key("bound"); value(std::string(bounds[static_cast<std::size_t>(link.bound)]));
      key("range"); range(link.origin);
      key("withNullValues"); value(link.withNullValues);
      if (link.lower) { key("lower"); out << link.lower; }
      if (link.upper) { key("upper"); out << link.upper; }
      if (!link.values.empty()) {
        key("values");
        out << '[';
        bool comma = false;
        for (const auto expression : link.values) {
          if (comma) out << ',';
          comma = true;
          out << expression;
        }
        out << ']';
      }
      if (link.restrict) { key("restrict"); value(true); }
      if (link.cascade) { key("cascade"); value(true); }
      out << '}';
    }
    if (d.hologresProperties) onHologresProperties();
    if (d.singleStoreLayout) {
      const auto &layout = *d.singleStoreLayout;
      key("singleStoreLayout"); out << "{\"rowstore\":";
      value(layout.rowstore);
      key("reference"); value(layout.reference);
      key("prefix"); range(layout.prefix);
      const auto writeKey = [&](const char *label, const auto &spec) {
        if (!spec) return;
        key(label); out << "{\"name\":";
        value(spec->name);
        key("columns"); list(spec->columns);
        if (!spec->descending.empty()) {
          key("descending"); out << '[';
          bool first = true;
          for (const auto &descending : spec->descending) {
            if (!first) out << ',';
            first = false;
            if (descending) value(*descending); else out << "null";
          }
          out << ']';
        }
        if (spec->method) {
          key("method"); value(std::string(*spec->method == TableIndexMethod::Hash ? "hash" : "btree"));
        }
        key("metadataOnly"); value(spec->metadataOnly);
        key("range"); range(spec->origin);
        out << '}';
      };
      writeKey("shard", layout.shard);
      writeKey("sort", layout.sort);
      if (layout.columnGroup) {
        key("columnGroupName"); value(layout.columnGroupName);
        key("columnGroup"); range(*layout.columnGroup);
      }
      key("options"); out << '[';
      bool first = true;
      constexpr const char *options[]{"AUTOSTATS_CARDINALITY_MODE", "AUTOSTATS_HISTOGRAM_MODE",
                                      "AUTOSTATS_SAMPLING", "SQL_MODE"};
      for (const auto &option : layout.options) {
        if (!first) out << ',';
        first = false;
        out << "{\"name\":";
        value(std::string(options[static_cast<std::size_t>(option.kind)]));
        key("value"); value(option.value);
        key("range"); range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    if (d.polarDbXPartitionPrefix) {
      key("polarDbXPartitionPrefix");
      range(*d.polarDbXPartitionPrefix);
    }
    if (d.polarDbXIndex) onPolarDbXIndex();
    if (d.polarDbXDatabase) {
      const auto &options = *d.polarDbXDatabase;
      key("polarDbXDatabase");
      out << "{\"mode\":";
      if (options.mode) value(std::string(*options.mode == PolarDbXDatabaseMode::Auto ? "auto" : "drds"));
      else out << "null";
      key("defaultSingle");
      if (options.defaultSingle) value(*options.defaultSingle); else out << "null";
      key("locality"); value(options.locality);
      out << '}';
    }
    if (d.yashanTable) {
      const auto &table = *d.yashanTable;
      key("yashanTable");
      out << "{\"organization\":";
      if (table.organization) {
        constexpr const char *names[]{"HEAP", "TAC", "LSC"};
        value(std::string(names[static_cast<std::size_t>(*table.organization)]));
      } else out << "null";
      key("sortColumns");
      list(table.sortColumns);
      key("sortDescending");
      value(table.sortDescending);
      key("sortNullsFirst");
      value(table.sortNullsFirst);
      key("sortScol");
      value(table.sortScol);
      key("maintenance");
      out << '[';
      for (std::size_t i = 0; i < table.maintenance.size(); ++i) {
        if (i) out << ',';
        const auto &option = table.maintenance[i];
        constexpr const char *actions[]{"TRANSFORM", "COMPACT", "BUILD AC", "MCOL"};
        out << "{\"action\":";
        value(std::string(actions[static_cast<std::size_t>(option.action)]));
        key("enable");
        value(option.enable);
        key("range");
        range(option.origin);
        out << '}';
      }
      out << "]}";
    }
    const auto duration = [&](const char *label, const std::optional<KwDbRetention> &spec) {
      if (!spec) return;
      constexpr const char *units[]{"second", "minute", "hour", "day", "week", "month", "year"};
      key(label);
      out << "{\"amount\":" << spec->amount;
      key("unit");
      value(std::string(units[static_cast<std::size_t>(spec->unit)]));
      key("range");
      range(spec->origin);
      out << '}';
    };
    if (const auto *databasePtr = d.template getExt<KwDbTimeSeriesDatabase>()) {
      const auto &database = *databasePtr;
      key("kwDbTimeSeriesDatabase");
      out << "{\"range\":";
      range(database.origin);
      duration("retention", database.retention);
      duration("partitionInterval", database.partitionInterval);
      out << '}';
    }
    if (d.kwDbTimeSeriesTable) {
      const auto &table = *d.kwDbTimeSeriesTable;
      key("kwDbTimeSeriesTable");
      out << "{\"range\":";
      range(table.origin);
      key("tags");
      out << '[';
      for (std::size_t i = 0; i < table.tags.size(); ++i) {
        if (i) out << ',';
        column(table.tags[i]);
      }
      out << ']';
      key("primaryTags");
      list(table.primaryTags);
      if (table.hashSize) {
        key("hashSize");
        out << *table.hashSize;
      }
      duration("retention", table.retention);
      out << '}';
    }
    if (d.hsqlDbTemporal) {
      const auto &temporal = *d.hsqlDbTemporal;
      constexpr const char *operations[]{"define", "add-period", "drop-period", "enable-versioning", "disable-versioning"};
      key("hsqlDbTemporal"); out << "{\"operation\":";
      value(std::string(operations[static_cast<std::size_t>(temporal.operation)]));
      key("versioned"); value(temporal.versioned);
      if (temporal.dropBehavior != DropBehavior::Default) {
        key("dropBehavior");
        value(std::string(temporal.dropBehavior == DropBehavior::Cascade ? "cascade" : "restrict"));
      }
      if (temporal.period) {
        key("period"); out << "{\"start\":";
        value(temporal.period->start);
        key("end"); value(temporal.period->end);
        key("range"); range(temporal.period->origin);
        out << '}';
      }
      key("range"); range(temporal.origin);
      out << '}';
    }
    if (d.hsqlTableStorage) {
      key("hsqlTableStorage");
      const auto storage = *d.hsqlTableStorage;
      value(std::string(storage == HsqlTableStorage::Memory ? "MEMORY" :
                        storage == HsqlTableStorage::Cached ? "CACHED" : "TEXT"));
    }
    if (const auto *temporaryPtr = d.template getExt<DerbyTemporaryTable>()) {
      key("derbyTemporaryTable");
      const auto &temporary = *temporaryPtr;
      out << "{\"preserveRowsOnCommit\":" << (temporary.preserveRowsOnCommit.value_or(false) ? "true" : "false")
          << ",\"explicitCommit\":" << (temporary.preserveRowsOnCommit ? "true" : "false")
          << ",\"explicitRollback\":" << (temporary.explicitRollback ? "true" : "false")
          << ",\"origin\":[" << temporary.origin.begin << ',' << temporary.origin.end << "]}";
    }
    if (const auto *indexPtr = d.template getExt<IgniteSecondaryIndex>()) {
      const auto &index = *indexPtr;
      key("igniteIndex");
      out << "{\"kind\":";
      constexpr const char *kinds[]{"SORTED", "HASH", "SPATIAL"};
      value(std::string(kinds[static_cast<std::size_t>(index.kind)]));
      if (index.inlineSize) {
        key("inlineSize"); out << *index.inlineSize;
      }
      if (index.parallel) {
        key("parallel"); out << *index.parallel;
      }
      key("origin"); range(index.origin);
      out << '}';
    }
}
} // namespace
void dumpDdlObjects(
    std::ostream &out, const Compilation &c, const DdlSyntax &d,
    const std::function<void(const BasicColumnSpec<NamePart, QualifiedName> &)> &column,
    const std::function<void(const std::vector<ConflictTarget<QualifiedName>::Option> &)> &indexOptions,
    const std::function<void(const MppColumnEncoding &)> &mppEncoding,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &cqlOptions,
    const std::function<void()> &onDrdsLayout,
    const std::function<void()> &onPolarDbXIndex,
    const std::function<void()> &onCrateTable,
    const std::function<void()> &onHologresProperties) {
  emitDdlObjects(out, c, d, column, indexOptions, mppEncoding, cqlOptions,
                 onDrdsLayout, onPolarDbXIndex, onCrateTable, onHologresProperties);
}
void dumpDdlObjects(
    std::ostream &out, const Compilation &c, const ModelDdl &d,
    const std::function<void(const BasicColumnSpec<std::string, std::vector<std::string>> &)> &column,
    const std::function<void(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &)> &indexOptions,
    const std::function<void(const MppColumnEncoding &)> &mppEncoding,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &cqlOptions,
    const std::function<void()> &onDrdsLayout,
    const std::function<void()> &onPolarDbXIndex,
    const std::function<void()> &onCrateTable,
    const std::function<void()> &onHologresProperties) {
  emitDdlObjects(out, c, d, column, indexOptions, mppEncoding, cqlOptions,
                 onDrdsLayout, onPolarDbXIndex, onCrateTable, onHologresProperties);
}
} // namespace quesail::sql::compiler::dump_detail
