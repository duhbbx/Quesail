#include "dump_internal.hpp"
#include <functional>
namespace quesail::sql::compiler::dump_detail {
void dumpTransactionJson(std::ostream &, const Compilation &, const Statement &);
void dumpTransactionJson(std::ostream &, const Compilation &, const ModelStatement &);
void dumpStatementAdminObjects(std::ostream &, const Compilation &, const Statement &, const std::function<void()> &);
void dumpStatementAdminObjects(std::ostream &, const Compilation &, const ModelStatement &, const std::function<void()> &);
void dumpStatementMiscObjects(std::ostream &, const Compilation &, const Statement &);
void dumpStatementMiscObjects(std::ostream &, const Compilation &, const ModelStatement &);
} // namespace quesail::sql::compiler::dump_detail

namespace quesail::sql::compiler {
using namespace dump_detail;
namespace {

template <class Opt>
void setJson(std::ostream &out, const Opt &set) {
  if (!set)
    return;
  out << ",\"setOperation\":{\"operator\":"
      << json(set->kind == SetKind::Union       ? "UNION"
              : set->kind == SetKind::Intersect ? "INTERSECT"
                                                : "EXCEPT")
      << ",\"all\":" << (set->all ? "true" : "false")
      << ",\"recursive\":" << (set->recursive ? "true" : "false")
      << ",\"left\":" << set->left << ",\"right\":" << set->right;
  if (set->mySqlTrailingRowLocks) out << ",\"mySqlTrailingRowLocks\":" << set->mySqlTrailingRowLocks;
  if (set->mySqlSharedCtes) out << ",\"mySqlSharedCtes\":true";
  out << '}';
}
template <class Opt>
void windowJson(std::ostream &out, const Opt &spec) {
  if (!spec)
    return;
  windowSpecJson(out, *spec);
}
template <class Opt>
void windowNullTreatmentJson(std::ostream &out, const Opt &treatment) {
  if (!treatment) return;
  out << ",\"windowNullTreatment\":{\"mode\":" << json(windowNullTreatmentName(treatment->mode));
  if (treatment->db2StringArgument) out << ",\"db2StringArgument\":true";
  out << ",\"range\":[" << treatment->origin.begin << ',' << treatment->origin.end << "]}";
}
template <class Opt>
void windowValuePositionJson(std::ostream &out, const Opt &position) {
  if (!position) return;
  out << ",\"windowValuePosition\":{\"direction\":" << json(windowValuePositionName(position->direction))
      << ",\"range\":[" << position->origin.begin << ',' << position->origin.end << "]}";
}
template <class Opt>
void windowSourceJson(std::ostream &out,const Opt &source) {
  if (!source) return;
  out << ",\"windowSource\":{\"reference\":" << json(source->reference)
      << ",\"bare\":" << (source->bare?"true":"false") << ",\"keys\":" << source->keys;
  windowSpecJson(out, source->specification);
  out << '}';
}
constexpr std::array<const char *, 3> postgresJsonFunctions{{"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"}};
constexpr std::array<const char *, 3> postgresJsonFormats{{"default", "JSON", "JSON ENCODING UTF8"}};
constexpr std::array<const char *, 4> postgresJsonWrappers{{"default", "without", "conditional", "unconditional"}};
constexpr std::array<const char *, 3> postgresJsonQuotes{{"default", "keep", "omit"}};
constexpr std::array<const char *, 9> postgresJsonResponses{{
    "unspecified", "NULL", "ERROR", "DEFAULT", "TRUE", "FALSE", "UNKNOWN", "EMPTY ARRAY", "EMPTY OBJECT"}};
constexpr std::array<const char *, 4> postgresJsonColumnKinds{{"path", "exists", "ordinality", "nested"}};
template<class Name, class Spelling>
void postgresJsonCall(std::ostream &out,
                      const std::shared_ptr<const BasicPostgresJsonCall<Name>> &syntax,
                      Spelling spelling) {
  if (!syntax) return;
  out << ",\"postgresJson\":{\"function\":" << json(postgresJsonFunctions.at(std::size_t(syntax->function)))
      << ",\"inputFormat\":" << json(postgresJsonFormats.at(std::size_t(syntax->inputFormat)))
      << ",\"returnFormat\":" << json(postgresJsonFormats.at(std::size_t(syntax->outputFormat)))
      << ",\"wrapper\":" << json(postgresJsonWrappers.at(std::size_t(syntax->wrapper)))
      << ",\"quotes\":" << json(postgresJsonQuotes.at(std::size_t(syntax->quotes)))
      << ",\"onEmpty\":" << json(postgresJsonResponses.at(std::size_t(syntax->onEmpty)))
      << ",\"onError\":" << json(postgresJsonResponses.at(std::size_t(syntax->onError)))
      << ",\"passing\":[";
  bool first = true;
  for (const auto &argument : syntax->passing) {
    if (!first) out << ',';
    first = false;
    out << "{\"name\":" << json(spelling(argument.name))
        << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(argument.format))) << '}';
  }
  out << "]}";
}
void oracleIteratorPartsJson(std::ostream &out, const Compilation &c,
                             const std::vector<ExprId> &operands,
                             std::uint32_t iteratorSymbol,
                             const std::shared_ptr<const OracleIteratorCursorBinding> &cursor,
                             const std::shared_ptr<const OracleAssociativeIteration> &iterator) {
  if (iteratorSymbol) out << ",\"oracleIteratorSymbol\":" << iteratorSymbol;
  if (cursor)
    out << ",\"oracleIteratorCursor\":{\"cursor\":" << cursor->cursor << ",\"variable\":" << cursor->variable
        << ",\"weak\":" << (cursor->weak ? "true" : "false") << '}';
  if (!iterator) return;
  const auto association = iterator->association == OracleIteratorAssociation::ExplicitIndex ? "index" :
      iterator->association == OracleIteratorAssociation::Sequence ? "sequence" : "iterand";
  const auto iterand = [&](const auto &binding) {
    out << "\"name\":" << json(binding.name) << ",\"symbol\":" << binding.symbol
        << ",\"origin\":[" << binding.origin.begin << ',' << binding.origin.end << ']';
    if (binding.declaredType) {
      out << ",\"iterandType\":";
      dumpTypeSpec(out, c, *binding.declaredType);
    }
    if (binding.writable) out << ",\"mutable\":" << (*binding.writable ? "true" : "false");
  };
  out << ",\"oracleIterator\":{";
  iterand(iterator->iterand);
  if (iterator->valueIterand) {
    out << ",\"valueIterand\":{";
    iterand(*iterator->valueIterand);
    out << '}';
  }
  out << ",\"association\":" << json(association);
  const auto operand = [&](const char *label, std::optional<std::size_t> position) {
    if (position) out << ',' << json(label) << ':' << operands.at(*position);
  };
  operand("index", iterator->index);
  out << ",\"value\":" << operands.back() << ",\"controls\":[";
  for (std::size_t i = 0; i < iterator->controls.size(); ++i) {
    if (i) out << ',';
    const auto &control = iterator->controls[i];
    out << "{\"first\":" << operands.at(control.first);
    switch (control.source) {
    case OracleIteratorSource::Scalar: break;
    case OracleIteratorSource::Values: out << ",\"source\":\"values\""; break;
    case OracleIteratorSource::Indices: out << ",\"source\":\"indices\""; break;
    case OracleIteratorSource::Pairs: out << ",\"source\":\"pairs\""; break;
    }
    if (control.reverse) out << ",\"reverse\":true";
    if (control.repeat) out << ",\"repeat\":true";
    operand("upper", control.upper);
    operand("step", control.step);
    operand("while", control.stoppingPredicate);
    operand("when", control.filter);
    out << '}';
  }
  out << "]}";
}
void oracleIteratorJson(std::ostream &out, const Compilation &c, const Expr &expression) {
  oracleIteratorPartsJson(out, c, expression.operands, expression.oracleIteratorSymbol,
                          expression.oracleIteratorCursor, expression.oracleAssociativeIteration);
}
void oracleIteratorJson(std::ostream &out, const Compilation &c, const ModelExpression &expression) {
  if (const auto *o = expression.oracle())
    oracleIteratorPartsJson(out, c, expression.operands, o->iteratorSymbol,
                            o->iteratorCursor, o->associativeIteration);
}
template<class Name, class WriteName>
void lambdaJson(std::ostream &out,
                     const std::shared_ptr<const std::vector<DuckDbLambdaParameter<Name>>> &parameters,
                     std::uint32_t reference, WriteName writeName) {
  if (reference) out << ",\"lambdaSymbol\":" << reference;
  if (!parameters) return;
  out << ",\"lambdaParameters\":[";
  for (std::size_t i = 0; i < parameters->size(); ++i) {
    if (i) out << ',';
    const auto &parameter = parameters->at(i);
    out << "{\"name\":" << json(writeName(parameter.name)) << ",\"symbol\":" << parameter.symbol << '}';
  }
  out << ']';
}
template<class Wildcard>
void duckDbColumnsJson(std::ostream &out, const std::shared_ptr<const DuckDbColumnSelection<Wildcard>> &selection) {
  if (!selection) return;
  const auto kind = selection->kind;
  out << ",\"duckDbColumns\":{\"selection\":"
      << json(kind == DuckDbColumnSelectionKind::Star ? "star" :
              kind == DuckDbColumnSelectionKind::Names ? "names" :
              kind == DuckDbColumnSelectionKind::Regex ? "regex" :
              kind == DuckDbColumnSelectionKind::Lambda ? "lambda" : "computed");
  if (!selection->literals.empty()) {
    out << ",\"literals\":[";
    for (std::size_t i = 0; i < selection->literals.size(); ++i) {
      if (i) out << ',';
      out << json(selection->literals[i].value);
    }
    out << ']';
  }
  if (selection->wildcard) {
    const auto &wildcard = *selection->wildcard;
    out << ",\"excludedColumns\":" << wildcard.excludedColumns.size()
        << ",\"replacements\":" << wildcard.replacements.size()
        << ",\"renames\":" << wildcard.renames.size();
  }
  out << '}';
}
template <class Opt>
void constructorJson(std::ostream &out,const Opt &spec) {
  if (!spec) return;
  const auto policy=spec->nullPolicy==JsonNullPolicy::NullOnNull?"NULL ON NULL":
                    spec->nullPolicy==JsonNullPolicy::AbsentOnNull?"ABSENT ON NULL":"DEFAULT";
  out << ",\"jsonConstructor\":{\"nullPolicy\":" << json(policy)
      << ",\"returningJson\":" << (spec->returningJson?"true":"false");
  if (spec->aggregate) out << ",\"aggregate\":true";
  if (spec->ordering) {
    out << ",\"ordering\":[";
    bool first = true;
    for (const auto &item : *spec->ordering) {
      if (!first) out << ',';
      first = false;
      out << "{\"descending\":" << (item.descending ? "true" : "false")
          << ",\"explicitAscending\":" << (item.explicitAscending ? "true" : "false") << '}';
    }
    out << ']';
  }
  out << '}';
}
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
template<class Name, class PrintName>
void cockroachHintsJson(std::ostream &out, const std::shared_ptr<const BasicCockroachTableHints<Name>> &hints,
                        PrintName printName) {
  if (!hints) return;
  out << ",\"cockroachHints\":{\"shorthand\":" << (hints->shorthand ? "true" : "false") << ",\"range\":";
  range(out, hints->origin);
  out << ",\"items\":[";
  bool comma = false;
  for (const auto &item : hints->items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(cockroachHintName(item.kind)) << ",\"range\":";
    range(out, item.origin);
    if (const auto *name = std::get_if<Name>(&item.index)) {
      out << ",\"name\":";
      printName(*name);
    } else if (const auto *id = std::get_if<std::uint32_t>(&item.index)) {
      out << ",\"id\":" << *id;
    }
    if (!std::holds_alternative<std::monostate>(item.index)) {
      out << ",\"indexRange\":";
      range(out, item.indexOrigin);
    }
    out << '}';
  }
  out << "]}";
}
template<class Name, class PrintNames>
void indexHintsJson(std::ostream &out, const std::vector<BasicIndexHint<Name>> &hints, PrintNames printNames) {
  if (hints.empty()) return;
  static constexpr const char *kinds[] = {"indexedBy", "notIndexed", "use", "force", "ignore"};
  static constexpr const char *scopes[] = {"default", "join", "orderBy", "groupBy"};
  out << ",\"indexHints\":[";
  bool comma = false;
  for (const auto &hint : hints) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(hint.kind)])
        << ",\"scope\":" << json(scopes[static_cast<std::size_t>(hint.scope)]) << ",\"indexes\":";
    printNames(hint.indexes);
    out << ",\"range\":";
    range(out, hint.origin);
    out << '}';
  }
  out << ']';
}
template<class Name, class PrintIndex, class PrintNames>
void sqlServerHintsJson(std::ostream &out, const std::vector<BasicSqlServerTableHint<Name>> &hints,
                        PrintIndex printIndex, PrintNames printNames) {
  if (hints.empty()) return;
  out << ",\"tableHints\":[";
  bool comma = false;
  for (const auto &hint : hints) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(sqlServerTableHintName(hint.kind)) << ",\"indexes\":[";
    bool separateIndex = false;
    for (const auto &index : hint.indexes) {
      if (separateIndex) out << ',';
      separateIndex = true;
      if (const auto *number = std::get_if<std::uint32_t>(&index)) out << *number;
      else printIndex(std::get<Name>(index));
    }
    out << "],\"seekColumns\":";
    printNames(hint.seekColumns);
    if (hint.spatialCells) out << ",\"spatialCells\":" << *hint.spatialCells;
    out << ",\"range\":";
    range(out, hint.origin);
    out << '}';
  }
  out << ']';
}
template<class Cte, class PrintName, class PrintNames>
void cteTraversalJson(std::ostream &out, const Cte &cte, PrintName printName, PrintNames printNames) {
  if (cte.search) {
    const auto &search = *cte.search;
    out << ",\"search\":{\"order\":" << json(search.order == CteSearchOrder::DepthFirst ? "depthFirst" : "breadthFirst")
        << ",\"keys\":";
    printNames(search.keys);
    out << ",\"sequenceColumn\":";
    printName(search.sequenceColumn);
    out << ",\"range\":";
    range(out, search.origin);
    out << '}';
  }
  if (cte.cycle) {
    const auto &cycle = *cte.cycle;
    out << ",\"cycle\":{\"keys\":";
    printNames(cycle.keys);
    out << ",\"markColumn\":";
    printName(cycle.markColumn);
    out << ",\"pathColumn\":";
    printName(cycle.pathColumn);
    out << ",\"markValue\":" << cycle.markValue << ",\"defaultValue\":" << cycle.defaultValue << ",\"range\":";
    range(out, cycle.origin);
    out << '}';
  }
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
template <class Opt>
void samplingJson(std::ostream &out,const Opt &sampling) {
  if (!sampling) return;
  out << ",\"sampling\":{\"method\":\"" << tableSamplingMethodName(sampling->method)
      << "\",\"percent\":" << tableSamplePercent(sampling->milliPercent);
  if (sampling->repeatable) out << ",\"repeatable\":" << *sampling->repeatable;
  out << '}';
}
template<class Items, class WriteName>
void clickHouseScalarsJson(std::ostream &out, const Items &items, WriteName writeName) {
  if (items.empty()) return;
  out << ",\"clickHouseScalars\":[";
  bool comma = false;
  for (const auto &item : items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeName(item.name);
    out << ",\"expression\":" << item.expression << ",\"range\":";
    range(out, item.origin);
    out << '}';
  }
  out << ']';
}
template <class Opt>
void clickHouseSamplingJson(std::ostream &out, const Opt &sample) {
  if (!sample) return;
  const auto ratio = [&](const ClickHouseSampleRatio &value) {
    out << "{\"numerator\":" << json(value.numerator);
    if (!value.denominator.empty())
      out << ",\"denominator\":" << json(value.denominator);
    out << '}';
  };
  out << ",\"clickHouseSampling\":{\"size\":";
  ratio(sample->size);
  if (sample->offset) {
    out << ",\"offset\":";
    ratio(*sample->offset);
  }
  out << '}';
}
template <class Opt>
void limitByJson(std::ostream &out, const Opt &limit) {
  if (!limit) return;
  out << ",\"limitBy\":{\"count\":" << limit->count << ",\"offset\":" << limit->offset
      << ",\"all\":" << (limit->all ? "true" : "false") << ",\"keys\":[";
  for (std::size_t i = 0; i < limit->keys.size(); ++i) {
    if (i) out << ',';
    out << limit->keys[i];
  }
  out << ']';
  if (!limit->order.empty()) {
    out << ",\"range\":";
    range(out, limit->origin);
    out << ",\"order\":[";
    for (std::size_t i = 0; i < limit->order.size(); ++i) {
      if (i) out << ',';
      const auto &item = limit->order[i];
      out << "{\"expression\":" << item.expression
          << ",\"descending\":" << (item.descending ? "true" : "false")
          << ",\"nulls\":" << json(item.nulls) << '}';
    }
    out << ']';
  }
  out << '}';
}
template <class Name, class Opt, class WritePath>
void iotDbTreeJson(std::ostream &out, const Opt &read, bool alignedWrite,
                   const std::shared_ptr<const BasicIoTDbTreeCommand<Name>> &command, WritePath writePath) {
  if (read) {
    constexpr const char *alignment[]{"DEFAULT", "TIME", "DEVICE"};
    out << ",\"iotDbRead\":{\"last\":" << (read->last ? "true" : "false")
        << ",\"alignment\":" << json(alignment[static_cast<std::size_t>(read->alignment)]);
    if (read->seriesLimit) out << ",\"seriesLimit\":" << *read->seriesLimit;
    if (read->seriesOffset) out << ",\"seriesOffset\":" << *read->seriesOffset;
    out << '}';
  }
  if (alignedWrite) out << ",\"iotDbAlignedWrite\":true";
  if (command) {
    constexpr const char *kinds[]{"SHOW DATABASES", "SHOW DEVICES", "SHOW TIMESERIES",
                                  "DELETE DATABASES", "DELETE TIMESERIES", "DELETE DATA"};
    out << ",\"iotDbCommand\":{\"kind\":" << json(kinds[static_cast<std::size_t>(command->kind)])
        << ",\"withDatabase\":" << (command->withDatabase ? "true" : "false") << ",\"paths\":[";
    bool first = true;
    for (const auto &path : command->paths) {
      if (!first) out << ',';
      first = false;
      out << "{\"parts\":";
      writePath(path.parts);
      out << ",\"wildcards\":";
      numbers(out, path.wildcards);
      out << '}';
    }
    out << "]}";
  }
}
template <class Name, class WriteName>
void manticoreOptionsJson(std::ostream &out,
    const std::shared_ptr<const std::vector<BasicManticoreQueryOption<Name>>> &options, WriteName writeName) {
  if (!options) return;
  out << ",\"manticoreOptions\":[";
  bool first = true;
  for (const auto &option : *options) {
    if (!first) out << ',';
    first = false;
    out << "{\"name\":";
    writeName(option.name);
    out << ",\"value\":" << option.value << ",\"weights\":[";
    bool firstWeight = true;
    for (const auto &[label, weight] : option.weights) {
      if (!firstWeight) out << ',';
      firstWeight = false;
      out << "{\"name\":";
      writeName(label);
      out << ",\"weight\":" << weight << '}';
    }
    out << "],\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << ']';
}
template <class Opt>
void tdengineWindowJson(std::ostream &out, const Opt &window) {
  if (!window) return;
  out << ",\"tdengineWindow\":{\"range\":";
  range(out, window->origin);
  const auto duration = [&](std::string_view label, const std::optional<TdengineDuration> &value) {
    if (!value) return;
    out << ',' << json(label) << ":{\"amount\":" << value->amount
        << ",\"unit\":" << json(std::string_view(&value->unit, 1)) << ",\"range\":";
    range(out, value->origin);
    out << '}';
  };
  duration("interval", window->interval);
  duration("offset", window->offset);
  duration("sliding", window->sliding);
  out << ",\"fillMode\":" << json(window->fillMode);
  const auto expressions = [&](std::string_view label, const std::vector<ExprId> &values) {
    out << ',' << json(label) << ":[";
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i) out << ',';
      out << values[i];
    }
    out << ']';
  };
  expressions("keys", window->keys);
  expressions("fillValues", window->fillValues);
  out << '}';
}
template<class Opt, class ColumnName>
void questDbTimestampOverrideJson(std::ostream &out, const Opt &timestamp,
                                  ColumnName name) {
  if (!timestamp) return;
  out << ",\"questDbTimestampOverride\":{\"column\":" << json(name(timestamp->column)) << ",\"range\":";
  range(out, timestamp->origin);
  out << '}';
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
template <class LatestOpt, class SampleOpt>
void questDbQueryJson(std::ostream &out, const LatestOpt &latest,
                      const SampleOpt &sample) {
  if (latest) {
    out << ",\"questDbLatest\":{\"timestamp\":" << latest->timestamp << ",\"keys\":[";
    for (std::size_t i = 0; i < latest->keys.size(); ++i) {
      if (i) out << ',';
      out << latest->keys[i];
    }
    out << "],\"range\":";
    range(out, latest->origin);
    out << '}';
  }
  if (sample) {
    out << ",\"questDbSample\":{\"amount\":" << sample->amount
        << ",\"unit\":" << json(std::string_view(&sample->unit, 1)) << ",\"range\":";
    range(out, sample->origin);
    if (sample->alignment)
      out << ",\"alignment\":" << json(*sample->alignment == QuestDbSampleAlignment::Calendar
                                          ? "calendar" : "first-observation");
    out << ",\"fill\":[";
    for (std::size_t i = 0; i < sample->fill.size(); ++i) {
      if (i) out << ',';
      const auto &entry = sample->fill[i];
      const char *kind = "";
      switch (entry.kind) {
      case QuestDbFillKind::None: kind = "none"; break;
      case QuestDbFillKind::Null: kind = "null"; break;
      case QuestDbFillKind::Previous: kind = "previous"; break;
      case QuestDbFillKind::Linear: kind = "linear"; break;
      case QuestDbFillKind::Value: kind = "value"; break;
      }
      out << "{\"kind\":" << json(kind) << ",\"value\":" << entry.value << ",\"range\":";
      range(out, entry.origin);
      out << '}';
    }
    out << "]}";
  }
}
template <class Opt>
void sapAseIsolationJson(std::ostream &out, const Opt &read) {
  if (!read) return;
  out << ",\"sapAseIsolation\":{\"level\":" << static_cast<unsigned>(read->level)
      << ",\"numeric\":" << (read->numeric ? "true" : "false") << ",\"range\":";
  range(out, read->origin);
  out << '}';
}
template<class Opt, class WriteColumns>
void derbyCursorJson(std::ostream &out, const Opt &cursor,
                     WriteColumns writeColumns) {
  if (!cursor) return;
  out << ",\"derbyCursor\":{\"range\":";
  range(out, cursor->origin);
  if (cursor->mode) {
    constexpr std::array<std::string_view, 3> modes{"READ ONLY", "FETCH ONLY", "UPDATE"};
    out << ",\"mode\":" << json(modes.at(static_cast<std::size_t>(*cursor->mode)));
  }
  if (cursor->isolation) out << ",\"isolation\":" << json(db2IsolationName(*cursor->isolation));
  if (!cursor->columns.empty()) {
    out << ",\"columns\":";
    writeColumns(cursor->columns);
  }
  out << '}';
}
template <class Opt>
void db2BusinessPortionJson(std::ostream &out, const Opt &portion) {
  if (!portion) return;
  out << ",\"db2BusinessPortion\":{\"from\":" << portion->from << ",\"to\":" << portion->to
      << ",\"range\":";
  range(out, portion->origin);
  out << '}';
}
template <class Opt>
void db2ReadJson(std::ostream &out, const Opt &read) {
  if (!read) return;
  out << ",\"db2Read\":{\"range\":";
  range(out, read->origin);
  out << ",\"readOnly\":" << (read->readOnly ? "true" : "false");
  if (read->isolation) out << ",\"isolation\":" << json(db2IsolationName(*read->isolation));
  if (read->keepLocks) out << ",\"keepLocks\":" << json(db2KeepLocksName(*read->keepLocks));
  if (read->optimizeForRows) out << ",\"optimizeForRows\":" << *read->optimizeForRows;
  out << '}';
}
template <class Opt>
void db2IsolationJson(std::ostream &out, std::string_view key,
                      const Opt &setting) {
  if (!setting) return;
  out << ',' << json(key) << ":{\"level\":"
      << json(setting->level ? db2IsolationName(*setting->level) : std::string_view("RESET"))
      << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
template <class Opt>
void db2LockTimeoutJson(std::ostream &out, const Opt &setting) {
  if (!setting) return;
  out << ",\"db2SetLockTimeout\":{";
  if (setting->seconds) out << "\"seconds\":" << *setting->seconds;
  else if (!setting->hostVariable.empty()) out << "\"hostVariable\":" << json(setting->hostVariable);
  else out << "\"databaseDefault\":true";
  out << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
template <class Opt>
void firebirdSessionJson(std::ostream &out, const Opt &setting) {
  if (!setting) return;
  out << ",\"firebirdSession\":{";
  if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&setting->action)) {
    out << "\"rounding\":" << json(firebirdDecFloatRoundingName(*rounding));
  } else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&setting->action)) {
    out << "\"traps\":";
    firebirdTrapsJson(out, *traps);
  } else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&setting->action)) {
    out << "\"timeZone\":" << (zone->zone ? json(*zone->zone) : "null");
    if (zone->binary) out << ",\"binaryLiteral\":true";
    firebirdLiteralCharsetJson(out, zone->charset);
    out << ",\"zoneRange\":";
    range(out, zone->origin);
  } else out << "\"reset\":true";
  out << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}
template<class Name, class WriteName>
void rowLocksJson(std::ostream &out, const std::vector<BasicRowLock<Name>> &locks, WriteName write) {
  if (locks.empty()) return;
  out << ",\"rowLocks\":[";
  for (std::size_t i = 0; i < locks.size(); ++i) {
    if (i) out << ',';
    const auto &lock = locks[i];
    out << "{\"strength\":" << json(rowLockStrengthName(lock.strength))
        << ",\"wait\":" << json(rowLockWaitName(lock.wait))
        << ",\"legacyShare\":" << (lock.legacyShare ? "true" : "false");
    if (lock.checkAtCommit) out << ",\"checkAtCommit\":true";
    if (lock.waitSeconds) out << ",\"waitSeconds\":" << json(*lock.waitSeconds);
    if (lock.explicitWait)
      out << ",\"waitInterval\":" << json(lock.explicitWait->interval)
          << ",\"waitUnit\":" << json(rowLockWaitUnitName(lock.explicitWait->unit));
    out << ",\"targets\":[";
    for (std::size_t j = 0; j < lock.targets.size(); ++j) {
      if (j) out << ',';
      write(lock.targets[j]);
    }
    out << "]}";
  }
  out << ']';
}
template <class Opt>
void sqlServerOutputJson(std::ostream &out, const Opt &output) {
  if (!output) return;
  out << ",\"sqlServerOutput\":{\"mode\":" << json(sqlServerOutputName(output->mode))
      << ",\"rowName\":" << output->rowName << ",\"rootName\":" << output->rootName
      << ",\"root\":" << (output->root ? "true" : "false")
      << ",\"includeNullValues\":" << (output->includeNullValues ? "true" : "false")
      << ",\"withoutArrayWrapper\":" << (output->withoutArrayWrapper ? "true" : "false")
      << ",\"typedXml\":" << (output->typedXml ? "true" : "false")
      << ",\"binaryBase64\":" << (output->binaryBase64 ? "true" : "false")
      << ",\"xmlData\":" << (output->xmlData ? "true" : "false")
      << ",\"xmlSchema\":" << (output->xmlSchema ? "true" : "false")
      << ",\"schemaNamespace\":" << output->schemaNamespace
      << ",\"elements\":" << static_cast<int>(output->elements) << '}';
}
template <class Opt>
void hierarchyJson(std::ostream &out, const Opt &tree) {
  if (!tree) return;
  out << ",\"hierarchy\":{\"startWith\":" << tree->startWith << ",\"connectBy\":" << tree->connectBy
      << ",\"noCycle\":" << (tree->noCycle ? "true" : "false")
      << ",\"orderSiblings\":" << (tree->orderSiblingsRange.end ? "true" : "false") << '}';
}
template<class Opt,class WriteName>
void rowMatchJson(std::ostream &out,const Opt &match,WriteName write) {
  if (!match) return;
  out << ",\"rowMatch\":{\"partition\":";
  if (match->partition) write(*match->partition);
  else out << "null";
  out << ",\"order\":";
  write(match->order);
  out << ",\"descending\":" << (match->descending?"true":"false")
      << ",\"nullOrdering\":" << json(match->nullOrdering) << ",\"measure\":";
  write(match->measure);
  out << ",\"variable\":";
  write(match->variable);
  out << ",\"testColumn\":";
  write(match->testColumn);
  out << ",\"comparison\":" << json(match->comparison) << ",\"threshold\":" << match->threshold << '}';
}
template<class Column, class WriteName>
void jsonTableColumnsJson(std::ostream &out, const Compilation &c,
                         const std::vector<Column> &columns, WriteName writeName,
                         std::size_t depth) {
  if (depth > c.options.limits.nesting)
    throw std::length_error("JSON_TABLE report nesting limit exceeded");
  out << '[';
  bool comma = false;
  for (const auto &column : columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(column.kind) << ",\"name\":";
    if (column.name) writeName(*column.name);
    else out << "null";
    out << ",\"path\":" << json(column.path) << ",\"type\":";
    dumpTypeSpec(out, c, column.type);
    out << ",\"onEmpty\":{\"kind\":" << int(column.onEmpty.kind) << ",\"json\":" << json(column.onEmpty.json)
        << "},\"onError\":{\"kind\":" << int(column.onError.kind) << ",\"json\":" << json(column.onError.json)
        << "},\"columns\":";
    jsonTableColumnsJson(out, c, column.children, writeName, depth+1);
    out << '}';
  }
  out << ']';
}
template<class Table, class WriteName>
void jsonTableJson(std::ostream &out, const Compilation &c,
                   const std::shared_ptr<const Table> &table, WriteName writeName) {
  if (!table) return;
  out << ",\"jsonTable\":{\"document\":" << table->document << ",\"path\":" << json(table->path)
      << ",\"documentTables\":";
  numbers(out, table->documentTables);
  out << ",\"columns\":";
  jsonTableColumnsJson(out, c, table->columns, writeName, 0);
  out << '}';
}
template<class Name, class WriteName>
void redshiftSuperSourceJson(std::ostream &out, const BasicRedshiftSuperSource<Name> &source,
                            WriteName writeName, const std::vector<std::size_t> *argumentTables = nullptr) {
  constexpr std::array<std::string_view, 3> kinds{"unnest", "array-path", "object-unpivot"};
  out << ",\"redshiftSuperSource\":{\"kind\":" << json(kinds.at(static_cast<std::size_t>(source.kind)))
      << ",\"input\":" << source.input << ",\"withOffset\":" << (source.withOffset ? "true" : "false");
  if (source.valueName) { out << ",\"valueName\":"; writeName(*source.valueName); }
  if (source.keyName) { out << ",\"keyName\":"; writeName(*source.keyName); }
  if (argumentTables) { out << ",\"argumentTables\":"; numbers(out, *argumentTables); }
  out << ",\"origin\":";
  range(out, source.origin);
  out << '}';
}
template<class Name, class WriteName>
void googleSqlUnnestJson(std::ostream &out, const BasicGoogleSqlUnnest<Name> &unnest, WriteName writeName) {
  out << ",\"googleSqlUnnest\":{\"expression\":" << unnest.expression
      << ",\"implicit\":" << (unnest.implicit ? "true" : "false")
      << ",\"withOffset\":" << (unnest.withOffset ? "true" : "false") << ",\"range\":";
  range(out, unnest.origin);
  if (unnest.offsetAlias) {
    out << ",\"offsetAlias\":";
    writeName(*unnest.offsetAlias);
  }
  out << '}';
}
template<class Qualified, class WriteName>
void sparkGeneratorJson(std::ostream &out, const BasicSparkGenerator<Qualified> &view, WriteName writeName) {
  out << ",\"sparkGenerator\":{\"function\":";
  writeName(view.function);
  out << ",\"kind\":" << static_cast<int>(view.kind)
      << ",\"site\":\"" << (view.site == SparkGeneratorSite::LateralView ? "lateral-view" : "table-reference") << '"'
      << ",\"outer\":" << (view.outer ? "true" : "false")
      << ",\"outerFunction\":" << (view.outerFunction ? "true" : "false") << ",\"range\":";
  range(out, view.origin);
  out << ",\"arguments\":[";
  for (std::size_t i = 0; i < view.arguments.size(); ++i) {
    if (i) out << ',';
    out << view.arguments[i];
  }
  out << "]}";
}
template <class Opt>
void sqliteJsonWalkJson(std::ostream &out, const Opt &walk) {
  if (!walk) return;
  out << ",\"sqliteJsonWalk\":{\"function\":" << json(sqliteJsonWalkName(walk->kind))
      << ",\"explicitCall\":" << (walk->explicitCall ? "true" : "false") << ",\"arguments\":[";
  for (std::size_t i = 0; i < walk->arguments.size(); ++i) {
    if (i) out << ',';
    out << walk->arguments[i];
  }
  out << "]}";
}
template <class Opt>
void doltRevisionJson(std::ostream &out, const Opt &revision) {
  if (!revision) return;
  out << ",\"doltRevision\":{\"expression\":" << revision->expression
      << ",\"range\":[" << revision->origin.begin << ',' << revision->origin.end << ']';
  if (revision->ignoredOnCte) out << ",\"ignoredOnCte\":true";
  if (revision->explicitSystemTime) out << ",\"explicitSystemTime\":true";
  out << '}';
}
template<class Opt, class IndexName>
void ydbIndexViewJson(std::ostream &out, const Opt &view,
                      IndexName indexName) {
  if (!view) return;
  out << ",\"ydbIndexView\":{\"range\":";
  range(out, view->origin);
  if (view->index) out << ",\"index\":" << json(indexName(*view->index));
  else out << ",\"primary\":true";
  out << '}';
}
template <class Opt>
void netezzaTimeTravelJson(std::ostream &out, const Opt &temporal) {
  if (!temporal) return;
  constexpr const char *modes[]{"as-of", "before", "between", "from-to"};
  out << ",\"netezzaTimeTravel\":{\"mode\":" << json(modes[static_cast<std::size_t>(temporal->mode)])
      << ",\"lower\":" << temporal->lower << ",\"upper\":" << temporal->upper
      << ",\"retentionStart\":" << (temporal->retentionStart ? "true" : "false") << ",\"range\":";
  range(out, temporal->origin);
  out << '}';
}
template <class Opt>
void snowflakeTimeTravelJson(std::ostream &out, const Opt &snapshot) {
  if (!snapshot) return;
  constexpr const char *kinds[]{"timestamp", "offset", "statement", "versionTag", "versionReference", "version"};
  out << ",\"snowflakeTimeTravel\":{\"kind\":" << json(kinds[static_cast<std::size_t>(snapshot->kind)])
      << ",\"before\":" << (snapshot->before ? "true" : "false") << ",\"value\":" << snapshot->value
      << ",\"range\":";
  range(out, snapshot->origin);
  out << '}';
}
template <class Opt>
void oracleFlashbackJson(std::ostream &out, const Opt &flashback) {
  if (!flashback) return;
  const auto unit = [](OracleFlashbackUnit value) { return value == OracleFlashbackUnit::Scn ? "SCN" : "TIMESTAMP"; };
  out << ",\"oracleFlashback\":{\"range\":[" << flashback->origin.begin << ',' << flashback->origin.end << ']';
  if (flashback->asOf) {
    const auto &point = *flashback->asOf;
    out << ",\"asOf\":{\"unit\":" << json(unit(point.unit)) << ",\"value\":" << point.value << '}';
  }
  if (flashback->versions) {
    const auto &range = *flashback->versions;
    out << ",\"versions\":{\"unit\":" << json(unit(range.unit))
        << ",\"lower\":" << range.lower << ",\"upper\":" << range.upper << '}';
  }
  out << '}';
}
template<class Opt, class Name>
void h2RowFunctionJson(std::ostream &out, const Compilation &c,
                       const Opt &function, Name name) {
  if (!function) return;
  out << ",\"h2RowFunction\":{\"name\":" << json(h2RowFunctionName(function->kind))
      << ",\"withOrdinality\":" << (function->withOrdinality ? "true" : "false");
  if (function->rangeSchema) out << ",\"schema\":" << json(*function->rangeSchema);
  out << ",\"arguments\":[";
  bool comma = false;
  for (const auto argument : function->arguments) {
    if (comma) out << ',';
    comma = true;
    out << argument;
  }
  out << ']';
  if (!function->columns.empty()) {
    out << ",\"columns\":[";
    bool comma = false;
    for (const auto &column : function->columns) {
      if (comma) out << ',';
      comma = true;
      out << "{\"name\":" << json(name(column.name)) << ",\"type\":";
      dumpTypeSpec(out, c, *column.type);
      out << '}';
    }
    out << ']';
  }
  out << ",\"origin\":";
  range(out, function->origin);
  out << '}';
}
template<class Table, class Spelling>
void postgresJsonTableJson(std::ostream &out, const Compilation &c,
                           const std::shared_ptr<const Table> &table, Spelling spelling) {
  if (!table) return;
  const auto behavior = [&](const char *name, const PostgresJsonBehavior &setting) {
    if (setting.response == PostgresJsonResponse::Unspecified) return;
    out << ",\"" << name << "\":{\"response\":" << json(postgresJsonResponses.at(std::size_t(setting.response)))
        << ",\"fallback\":" << setting.fallback << '}';
  };
  out << ",\"postgresJsonTable\":{\"document\":" << table->document
      << ",\"path\":" << json(table->path) << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(table->format)));
  if (table->pathName) out << ",\"pathName\":" << json(spelling(*table->pathName));
  behavior("onError", table->onError);
  out << ",\"argumentTables\":";
  numbers(out, table->argumentTables);
  out << ",\"passing\":[";
  bool comma = false;
  for (const auto &argument : table->passing) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(spelling(argument.declaration.name)) << ",\"format\":"
        << json(postgresJsonFormats.at(std::size_t(argument.declaration.format))) << ",\"value\":" << argument.value << '}';
  }
  out << "],\"columns\":";
  const auto columns = [&](const auto &walk, const auto &items, std::size_t depth) -> void {
    using Kind = JsonTableColumnKind;
    if (depth >= 128) throw std::length_error("PostgreSQL JSON_TABLE dump depth exceeded");
    out << '[';
    bool comma = false;
    for (const auto &column : items) {
      if (comma) out << ',';
      comma = true;
      out << "{\"kind\":" << json(postgresJsonColumnKinds.at(std::size_t(column.kind))) << ",\"origin\":";
      range(out, column.origin);
      if (column.name) out << ",\"name\":" << json(spelling(*column.name));
      if (column.pathName) out << ",\"pathName\":" << json(spelling(*column.pathName));
      if (column.path) out << ",\"path\":" << json(*column.path);
      if (column.kind == Kind::Path || column.kind == Kind::Exists) {
        out << ",\"type\":";
        dumpTypeSpec(out, c, column.type);
        out << ",\"format\":" << json(postgresJsonFormats.at(std::size_t(column.format)))
            << ",\"wrapper\":" << json(postgresJsonWrappers.at(std::size_t(column.wrapper)))
            << ",\"quotes\":" << json(postgresJsonQuotes.at(std::size_t(column.quotes)));
        behavior("onEmpty", column.onEmpty);
        behavior("onError", column.onError);
      }
      if (!column.children.empty()) {
        out << ",\"columns\":";
        walk(walk, column.children, depth + 1);
      }
      out << '}';
    }
    out << ']';
  };
  columns(columns, table->columns, 0);
  out << '}';
}
template<class Spec, class WriteName>
void postgresTableFunctionJson(std::ostream &out, const Compilation &c,
                               const std::shared_ptr<const Spec> &function, WriteName writeName) {
  if (!function) return;
  out << ",\"postgresTableFunction\":{\"rowsFrom\":" << (function->rowsFrom ? "true" : "false")
      << ",\"withOrdinality\":" << (function->withOrdinality ? "true" : "false") << ",\"members\":[";
  bool memberComma = false;
  for (const auto &member : function->members) {
    if (memberComma) out << ',';
    memberComma = true;
    out << "{\"call\":" << member.call << ",\"columns\":[";
    bool columnComma = false;
    for (const auto &column : member.columns) {
      if (columnComma) out << ',';
      columnComma = true;
      out << "{\"name\":";
      writeName(column.name);
      out << ",\"type\":";
      dumpTypeSpec(out, c, column.type);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}
template<class Spec, class WriteName>
void sqlServerTableFunctionJson(std::ostream &out, const Compilation &c,
                                const std::shared_ptr<const Spec> &function, WriteName writeName) {
  if (!function) return;
  const auto builtin = sqlServerRowFunctionName(function->kind);
  out << ",\"tableFunction\":{\"kind\":" << json(builtin.empty() ? "user-defined" : std::string(builtin))
      << ",\"arguments\":";
  numbers(out, function->arguments);
  if (function->xmlReceiver) out << ",\"xmlReceiver\":" << function->xmlReceiver;
  out << ",\"columns\":[";
  bool comma = false;
  for (const auto &column : function->columns) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeName(column.name);
    out << ",\"type\":";
    dumpTypeSpec(out, c, column.type);
    out << ",\"path\":" << column.path << ",\"asJson\":" << (column.asJson ? "true" : "false") << '}';
  }
  out << ']';
  if (const auto &fts = function->fullText) {
    out << ",\"fullTextRowSource\":{\"relation\":[";
    for (std::size_t i = 0; i < fts->relation.size(); ++i) {
      if (i) out << ',';
      writeName(fts->relation[i]);
    }
    out << "],\"targetColumns\":[";
    for (std::size_t i = 0; i < fts->columns.size(); ++i) {
      if (i) out << ',';
      out << "{\"name\":";
      writeName(fts->columns[i].name);
      out << ",\"origin\":";
      range(out, fts->columns[i].origin);
      out << '}';
    }
    out << "],\"language\":" << (fts->language ? "true" : "false")
        << ",\"rankLimit\":" << (fts->limit ? "true" : "false");
    sqlServerFullTextJson(out, &fts->target);
    out << '}';
  }
  out << '}';
}
template<class Spec, class WriteName, class WriteQName>
void pivotJson(std::ostream &out, const std::shared_ptr<const Spec> &pivot,
               WriteName writeName, WriteQName writeQName) {
  if (!pivot) return;
  const auto optionalName = [&](const auto &name) {
    if (name) writeName(*name);
    else out << "null";
  };
  out << ",\"pivot\":{\"aggregate\":" << json(pivot->aggregate) << ",\"argument\":";
  writeQName(pivot->argument);
  out << ",\"axis\":";
  writeQName(pivot->axes);
  out << ",\"aggregateAlias\":";
  optionalName(pivot->aggregateAlias);
  out << ",\"inputAlias\":";
  optionalName(pivot->inputAlias);
  out << ",\"relationAlias\":";
  optionalName(pivot->relationAlias);
  out << ",\"buckets\":[";
  for (std::size_t i = 0; i < pivot->buckets.size(); ++i) {
    if (i) out << ',';
    const auto &values=pivot->buckets[i].values;
    if (values.size()<=1) out << "{\"value\":" << (values.empty()?0:values.front());
    else {
      out << "{\"values\":";
      numbers(out,values);
    }
    out << ",\"name\":";
    optionalName(pivot->buckets[i].name);
    out << '}';
  }
  out << "]}";
}
template<class Spec,class WriteName>
void unpivotJson(std::ostream &out,const std::shared_ptr<const Spec> &unpivot,WriteName write) {
  if (!unpivot) return;
  const auto columns=[&](const auto &list) {
    out << '[';
    for (std::size_t i=0;i<list.size();++i) {
      if (i) out << ',';
      write(list[i]);
    }
    out << ']';
  };
  out << ",\"unpivot\":{\"measures\":";
  columns(unpivot->measures);
  out << ",\"descriptors\":";
  columns(unpivot->descriptors);
  out << ",\"inputAlias\":";
  if (unpivot->inputAlias) write(*unpivot->inputAlias);
  else out << "null";
  out << ",\"relationAlias\":";
  if (unpivot->relationAlias) write(*unpivot->relationAlias);
  else out << "null";
  out << ",\"includeNulls\":";
  if (unpivot->includeNulls) out << (*unpivot->includeNulls?"true":"false");
  else out << "null";
  out << ",\"inputs\":[";
  for (std::size_t i=0;i<unpivot->inputs.size();++i) {
    if (i) out << ',';
    const auto &input=unpivot->inputs[i];
    out << "{\"columns\":";
    columns(input.columns);
    out << ",\"labels\":";
    numbers(out,input.labels);
    out << '}';
  }
  out << "]}";
}
template<class Opt, class WriteName>
void couchbaseSourceJson(std::ostream &out, const Opt &source,
                         WriteName writeName) {
  if (!source) return;
  constexpr const char *kinds[]{"keyspace", "expression", "unnest"};
  out << ",\"couchbaseSource\":{\"kind\":" << json(kinds[static_cast<std::size_t>(source->kind)]);
  if (source->nameSpace) {
    out << ",\"namespace\":";
    writeName(*source->nameSpace);
  }
  if (source->expression) out << ",\"expression\":" << source->expression;
  if (source->keys) out << ",\"useKeys\":" << source->keys;
  if (source->primaryKeysKeyword) out << ",\"primaryKeysKeyword\":true";
  if (source->indexes) {
    out << ",\"useIndexes\":[";
    bool first = true;
    for (const auto &hint : *source->indexes) {
      if (!first) out << ',';
      first = false;
      out << "{\"engine\":" << json(hint.engine == CouchbaseIndexEngine::Fts ? "fts" : "gsi");
      if (hint.engine != CouchbaseIndexEngine::ImplicitGsi) out << ",\"explicitUsing\":true";
      if (hint.name) {
        out << ",\"name\":";
        writeName(*hint.name);
      }
      out << ",\"range\":";
      range(out, hint.origin);
      out << '}';
    }
    out << ']';
  }
  if (source->flatten) out << ",\"flatten\":true";
  out << ",\"range\":";
  range(out, source->origin);
  out << '}';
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
template <typename Reference>
void oracleDatabaseLinkReferenceJson(std::ostream &out, const Reference &link,
                                     const char *key = "oracleDatabaseLink") {
  if (!link) return;
  out << ',' << json(key) << ":{\"name\":" << json(link->name) << ",\"range\":";
  range(out, link->origin);
  out << '}';
}
template <class Opt>
void damengCallJson(std::ostream &out, const Opt &call) {
  if (!call) return;
  out << ",\"damengCall\":{\"explicitCall\":" << (call->explicitCall ? "true" : "false")
      << ",\"parenthesized\":" << (call->parenthesized ? "true" : "false") << '}';
}
template<class Name, class WriteName>
void informixLocationJson(std::ostream &out, const std::shared_ptr<const BasicInformixRelationLocation<Name>> &location,
                          WriteName writeName) {
  if (!location) return;
  out << ",\"informixLocation\":{\"range\":";
  range(out, location->origin);
  if (location->database) {
    out << ",\"database\":";
    writeName(*location->database);
  }
  if (location->server) {
    out << ",\"server\":";
    writeName(*location->server);
  }
  out << '}';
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
  doltRevisionJson(out, value.doltRevision);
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
void header(std::ostream &out, const Compilation &c) {
  out << "{\"dialect\":" << json(dialectName(c.dialect))
      << ",\"dialectProfile\":" << json(dialectProfileName({c.dialect, c.options.extension}));
  if (!c.model.polarDbHints.empty()) {
    out << ",\"polarDbHints\":[";
    bool separator = false;
    for (const auto span : c.model.polarDbHints) {
      if (separator) out << ',';
      range(out, span);
      separator = true;
    }
    out << ']';
  }
  if (c.options.extension == SqlExtension::OpenGauss && c.options.openGaussMode)
    out << ",\"openGaussMode\":" << json(openGaussModeName(*c.options.openGaussMode));
  out << ",\"syntaxValid\":" << (c.syntaxValid ? "true" : "false")
      << ",\"ok\":" << (c.ok() ? "true" : "false") << ",\"diagnostics\":[";
  bool comma = false;
  for (const auto &d : c.diagnostics) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"code\":" << int(d.code) << ",\"range\":";
    range(out, d.range);
    out << ",\"message\":" << json(d.message);
    if (!d.expected.empty()) out << ",\"expected\":" << json(d.expected);
    if (!d.found.empty()) out << ",\"found\":" << json(d.found);
    out << '}';
  }
  out << ']';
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
    db2BusinessPortionJson(out, clause.db2BusinessPortion);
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
void drillFileReadJson(std::ostream &out, const Compilation &c, const std::shared_ptr<const DrillFileRead> &read) {
  if (!read) return;
  const auto options = [&](const auto &list) {
    out << '[';
    for (std::size_t index = 0; index < list.size(); ++index) {
      if (index) out << ',';
      const auto &option = list[index];
      out << "{\"name\":" << json(option.name) << ",\"value\":" << json(option.value)
          << ",\"kind\":" << int(option.kind) << ",\"range\":";
      range(out, option.valueOrigin);
      out << '}';
    }
    out << ']';
  };
  const char *schema = read->schemaKind == DrillFileRead::SchemaKind::Inline ? "inline" :
                       read->schemaKind == DrillFileRead::SchemaKind::Path ? "path" : "none";
  out << ",\"drillFileRead\":{\"schema\":" << json(schema) << ",\"strict\":" << (read->strict ? "true" : "false")
      << ",\"options\":";
  options(read->options);
  out << ",\"properties\":";
  options(read->schemaProperties);
  out << ",\"fields\":[";
  for (std::size_t index = 0; index < read->fields.size(); ++index) {
    if (index) out << ',';
    const auto &field = read->fields[index];
    out << "{\"name\":" << json(field.name) << ",\"notNull\":" << (field.notNull ? "true" : "false")
        << ",\"type\":";
    dumpTypeSpec(out, c, *field.type);
    if (field.format) out << ",\"format\":" << json(*field.format);
    if (field.defaultValue) out << ",\"default\":" << json(*field.defaultValue);
    out << ",\"properties\":";
    options(field.properties);
    out << ",\"range\":";
    range(out, field.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, read->origin);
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
template <class Command, class WriteTable, class WriteColumns>
void netezzaMaintenanceJson(std::ostream &out, const Command &command,
                            WriteTable table, WriteColumns columns) {
  if (!command) return;
  out << ",\"netezzaMaintenance\":{\"table\":";
  table(command->table);
  out << ",\"columns\":";
  columns(command->columns);
  if (command->groom) {
    constexpr const char *modes[]{"default", "records-ready", "records-all", "pages-all", "pages-start", "versions"};
    out << ",\"groom\":" << json(modes[static_cast<std::size_t>(*command->groom)]);
  }
  if (command->reclaim) {
    constexpr const char *modes[]{"none", "default", "named"};
    out << ",\"reclaim\":" << json(modes[static_cast<std::size_t>(*command->reclaim)]);
    if (*command->reclaim == NetezzaReclaimMode::Named) out << ",\"backupSet\":" << json(command->backupSet);
  }
  out << ",\"range\":";
  range(out, command->origin);
  out << '}';
}
template <class Opt>
void ksqlQueryJson(std::ostream &out, const Opt &query) {
  if (!query) return;
  constexpr const char *modes[]{"pull", "changes", "final"};
  out << ",\"ksqlQuery\":{\"emit\":" << json(modes[static_cast<std::size_t>(query->emission)]);
  if (query->emission != KsqlEmitMode::Pull) {
    out << ",\"emitRange\":";
    range(out, query->emitOrigin);
  }
  if (query->partition) {
    out << ",\"partition\":{\"keys\":[";
    bool comma = false;
    for (const auto key : query->partition->keys) {
      if (comma) out << ',';
      comma = true;
      out << key;
    }
    out << "],\"range\":";
    range(out, query->partition->origin);
    out << '}';
  }
  if (query->window) {
    const auto &window = *query->window;
    constexpr const char *kinds[]{"tumbling", "hopping", "session"};
    out << ",\"window\":{\"kind\":" << json(kinds[static_cast<std::size_t>(window.kind)]);
    if (window.name) out << ",\"name\":" << json(*window.name);
    ksqlDurationJson(out, "size", window.size);
    if (window.advance) ksqlDurationJson(out, "advance", *window.advance);
    if (window.retention) ksqlDurationJson(out, "retention", *window.retention);
    if (window.grace) ksqlDurationJson(out, "grace", *window.grace);
    out << ",\"range\":";
    range(out, window.origin);
    out << '}';
  }
  out << '}';
}
template <class StatementType, class WriteQualified, class WriteColumn>
void sqlAnywhereJson(std::ostream &out, const Compilation &c, const StatementType &statement,
                     WriteQualified writeQualified, WriteColumn writeColumn) {
  if (statement.sqlAnywhereStartAt) out << ",\"sqlAnywhereStartAt\":" << statement.sqlAnywhereStartAt;
  if (statement.sqlAnywhereSetting) {
    const auto &setting = *statement.sqlAnywhereSetting;
    constexpr const char *kinds[]{"quoted-identifier", "reserved-keywords", "non-keywords"};
    out << ",\"sqlAnywhereSetting\":{\"kind\":" << json(kinds[static_cast<std::size_t>(setting.kind)])
        << ",\"temporary\":" << (setting.temporary ? "true" : "false")
        << ",\"public\":" << (setting.publicScope ? "true" : "false");
    if (setting.value) out << ",\"value\":" << json(*setting.value);
    out << ",\"range\":";
    range(out, setting.origin);
    out << '}';
  }
  if (statement.sqlAnywhereVariable) {
    const auto &variable = *statement.sqlAnywhereVariable;
    constexpr const char *actions[]{"create", "drop", "assign"};
    out << ",\"sqlAnywhereVariable\":{\"action\":" << json(actions[static_cast<std::size_t>(variable.action)])
        << ",\"name\":";
    writeQualified(variable.name);
    if (variable.type) {
      out << ",\"type\":";
      dumpTypeSpec(out, c, *variable.type);
    }
    out << ",\"database\":" << (variable.database ? "true" : "false")
        << ",\"replace\":" << (variable.replace ? "true" : "false")
        << ",\"existenceGuard\":" << (variable.existenceGuard ? "true" : "false")
        << ",\"range\":";
    range(out, variable.origin);
    out << '}';
  }
  if (statement.sqlAnywhereCursor) {
    const auto &cursor = *statement.sqlAnywhereCursor;
    constexpr const char *modes[]{"read-only", "update", "lock", "values", "timestamp", "columns"};
    out << ",\"sqlAnywhereCursor\":{\"mode\":" << json(modes[static_cast<std::size_t>(cursor.mode)])
        << ",\"columns\":[";
    bool comma = false;
    for (const auto &column : cursor.columns) {
      if (comma) out << ',';
      comma = true;
      writeColumn(column);
    }
    out << "],\"range\":";
    range(out, cursor.origin);
    out << '}';
  }
}
void syntaxDml(std::ostream &out, const Compilation &c, const Statement &s) {
  if (s.couchbaseInsert) couchbaseInsertJson(out, *s.couchbaseInsert);
  couchbaseUpdateJson(out, s.couchbaseUpdates);
  couchbaseProjectionJson(out, s.couchbaseReturning, "couchbaseReturning");
  if (s.firebirdUpsert) {
    out << ",\"firebirdUpsert\":{\"matching\":";
    names(out, c, s.firebirdUpsert->matching);
    out << ",\"range\":";
    range(out, s.firebirdUpsert->origin);
    out << '}';
  }
  if (s.firebirdReturning) {
    out << ",\"firebirdReturning\":";
    range(out, *s.firebirdReturning);
  }
  if (s.h2Replace) { out << ",\"h2Replace\":"; range(out, *s.h2Replace); }
  if (s.h2MergeKeys) {
    out << ",\"h2MergeKeys\":";
    names(out, c, *s.h2MergeKeys);
  } else if (s.kind == StatementKind::Merge)
    mergeJson(out, s.mergeOn, s.from, s.mergeClauses, s.db2MergeElseIgnore,
              [&](const auto &columns) { names(out, c, columns); });
  out << ",\"routine\":";
  names(out, c, s.routine);
  oracleErrorLoggingJson(out, s.oracleErrorLogging, [&](const auto &table) { names(out, c, table); });
  damengCallJson(out, s.damengCall);
  oracleDatabaseLinkReferenceJson(out, s.oracleRoutineLink);
  out << ",\"arguments\":";
  numbers(out, s.arguments);
  sqlServerExecuteJson(out, c, s.sqlServerExecute);
  out << ",\"target\":";
  if (s.target) {
    out << "{\"name\":";
    names(out, c, s.target->name);
    oracleDatabaseLinkReferenceJson(out, s.target->oracleDatabaseLink);
    informixLocationJson(out, s.target->informixLocation, [&](const auto &n) { names(out, c, {n}); });
    couchbaseSourceJson(out, s.target->couchbaseSource, [&](const auto &name) { namePartJson(out, c, name); });
    out << ",\"alias\":";
    alias(out, c, s.target->alias);
    out << ",\"inheritance\":" << int(s.target->inheritance);
    if (!s.target->partitionSelection.empty()) {
      out << ",\"partitionSelection\":";
      names(out, c, s.target->partitionSelection);
    }
    indexHintsJson(out, s.target->indexHints, [&](const auto &entries) { names(out, c, entries); });
    cockroachHintsJson(out, s.target->cockroachHints, [&](const auto &entry) { alias(out, c, entry); });
    sqlServerHintsJson(out, s.target->sqlServerHints, [&](const auto &entry) { alias(out, c, entry); },
                       [&](const auto &entries) { names(out, c, entries); });
    out << '}';
  } else
    out << "null";
  out << ",\"columns\":";
  names(out, c, s.columns);
  out << ",\"insertSource\":" << int(s.insertSource)
      << ",\"replaceExisting\":" << (s.replaceExisting ? "true" : "false")
      << ",\"source\":" << s.source;
  nativeUpsertJson(out, s.nativeUpsert);
  synapseCompatibilityJson(out, s.ext<SynapseCompatibility>());
  drillCommandJson(out, s.drillCommand, [&](const auto &parts) { names(out, c, parts); });
  ydbDeclarationJson(out, c, s.ydbDeclaration);
  if (s.cockroachUpsert) {
    out << ",\"cockroachUpsert\":";
    range(out, *s.cockroachUpsert);
  }
  if (s.cockroachReturningNothing) {
    out << ",\"cockroachReturningNothing\":";
    range(out, *s.cockroachReturningNothing);
  }
  if (s.identityOverride != IdentityOverride::None)
    out << ",\"identityOverride\":" << json(s.identityOverride == IdentityOverride::System ? "system" : "user");
  out << ",\"rows\":";
  rows(out, s.rows);
  out << ",\"assignments\":";
  assignments(out, s.assignments);
  out << ",\"returning\":[";
  bool comma = false;
  for (const auto &p : s.returning) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":";
    alias(out, c, p.alias);
    out << '}';
  }
  out << "],\"returningInto\":";
  numbers(out, s.returningInto);
  if (s.oracleBulkReturning) out << ",\"oracleBulkReturning\":true";
  if (!s.oracleBulkSelectInto.empty()) {
    out << ",\"oracleBulkSelectInto\":";
    numbers(out, s.oracleBulkSelectInto);
  }
  postgresReturningJson(out, s.postgresReturning, [&](const NamePart &part) { names(out, c, {part}); });
  if (s.outputInto) {
    const auto &sink=*s.outputInto;
    out << ",\"outputInto\":{\"table\":";
    names(out,c,sink.table);
    out << ",\"tableVariable\":" << json(sink.tableVariable) << ",\"columns\":";
    names(out,c,sink.columns);
    out << ",\"projections\":[";
    for (std::size_t i=0;i<sink.projections.size();++i) {
      if (i) out << ',';
      out << "{\"expression\":" << sink.projections[i].expression << ",\"alias\":";
      alias(out,c,sink.projections[i].alias);
      out << '}';
    }
    out << "]}";
  }
  out << ",\"modifiers\":";
  strings(out, s.modifiers);
  if (s.mySqlDelayed) { out << ",\"mySqlDelayed\":"; range(out, *s.mySqlDelayed); }
  out << ",\"deleteTargets\":[";
  comma = false;
  for (const auto &target : s.deleteTargets) {
    if (comma)
      out << ',';
    comma = true;
    names(out, c, target);
  }
  out << ']';
  conflictsJson(out, s.conflicts, [&](const ConflictClause &arm) {
    out << ",\"constraint\":";
    alias(out, c, arm.constraint);
    out << ",\"rowAlias\":";
    alias(out, c, arm.rowAlias);
    out << ",\"columnAliases\":";
    names(out, c, arm.columnAliases);
  }, [&](const QualifiedName &collation) { names(out, c, collation); });
  out << ",\"from\":" << s.from << ",\"relations\":[";
  comma = false;
  for (const auto &r : s.relations) {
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
    names(out, c, r.usingColumns);
    ksqlJoinJson(out, r.ksqlJoinWindow);
    clickHouseJoinJson(out, r.clickHouseJoin);
    questDbTimeJoinJson(out, r.questDbTimeJoin, [&](const auto &name) { return model_detail::syntaxIdent(c, name.identifier); });
    out << '}';
  }
  out << ']';
}
void modelDml(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  if (m.couchbaseInsert) couchbaseInsertJson(out, *m.couchbaseInsert);
  couchbaseUpdateJson(out, m.couchbaseUpdates);
  couchbaseProjectionJson(out, m.couchbaseReturning, "couchbaseReturning");
  if (m.firebirdUpsert) {
    out << ",\"firebirdUpsert\":{\"matching\":";
    strings(out, m.firebirdUpsert->matching);
    out << ",\"range\":";
    range(out, m.firebirdUpsert->origin);
    out << '}';
  }
  if (m.firebirdReturning) {
    out << ",\"firebirdReturning\":";
    range(out, *m.firebirdReturning);
  }
  if (m.h2Replace) { out << ",\"h2Replace\":"; range(out, *m.h2Replace); }
  if (m.h2MergeKeys) {
    out << ",\"h2MergeKeys\":";
    strings(out, *m.h2MergeKeys);
  } else if (m.kind == StatementKind::Merge)
    mergeJson(out, m.mergeOn, m.sourceFrom, m.mergeClauses, m.db2MergeElseIgnore,
              [&](const auto &columns) { strings(out, columns); });

  out << ",\"routine\":";
  strings(out, m.routine);
  oracleErrorLoggingJson(out, m.oracleErrorLogging, [&](const auto &table) { strings(out, table); });
  damengCallJson(out, m.damengCall);
  oracleDatabaseLinkReferenceJson(out, m.oracleRoutineLink);
  if (const auto &invocation = m.oracleCollectionProcedure) {
    if (const auto *method = oracleCollectionMethodSpec(invocation->method))
      out << ",\"oracleCollectionProcedure\":{\"method\":" << json(method->name)
          << ",\"receiver\":" << invocation->receiver << '}';
  }
  out << ",\"arguments\":";
  numbers(out, m.arguments);
  sqlServerExecuteJson(out, c, m.sqlServerExecute);
  out << ",\"target\":";
  if (m.target) {
    out << "{\"name\":";
    strings(out, m.target->name);
    couchbaseSourceJson(out, m.target->couchbaseSource, [&](const auto &name) { out << json(name); });
    out << ",\"alias\":" << json(m.target->alias)
        << ",\"inheritance\":" << int(m.target->inheritance);
    indexHintsJson(out, m.target->indexHints, [&](const auto &entries) { strings(out, entries); });
    cockroachHintsJson(out, m.target->cockroachHints, [&](const auto &entry) { out << json(entry); });
    sqlServerHintsJson(out, m.target->sqlServerHints, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &entries) { strings(out, entries); });
    out << '}';
  } else
    out << "null";
  out << ",\"targetReference\":";
  if (m.targetReference) {
    out << "{\"name\":";
    strings(out, m.targetReference->name);
    oracleDatabaseLinkReferenceJson(out, m.targetReference->oracleDatabaseLink);
    informixLocationJson(out, m.targetReference->informixLocation, [&](const auto &n) { out << json(n); });
    out << ",\"alias\":" << json(m.targetReference->alias)
        << ",\"inheritance\":" << int(m.targetReference->inheritance);
    indexHintsJson(out, m.targetReference->indexHints, [&](const auto &entries) { strings(out, entries); });
    cockroachHintsJson(out, m.targetReference->cockroachHints, [&](const auto &entry) { out << json(entry); });
    sqlServerHintsJson(out, m.targetReference->sqlServerHints, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &entries) { strings(out, entries); });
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
  drillCommandJson(out, m.drillCommand, [&](const auto &parts) { strings(out, parts); });
  ydbDeclarationJson(out, c, m.ydbDeclaration);
  if (m.cockroachUpsert) {
    out << ",\"cockroachUpsert\":";
    range(out, *m.cockroachUpsert);
  }
  if (m.cockroachReturningNothing) {
    out << ",\"cockroachReturningNothing\":";
    range(out, *m.cockroachReturningNothing);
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
  if (m.oracleBulkReturning) out << ",\"oracleBulkReturning\":true";
  if (!m.oracleBulkSelectInto.empty()) {
    out << ",\"oracleBulkSelectInto\":";
    numbers(out, m.oracleBulkSelectInto);
  }
  postgresReturningJson(out, m.postgresReturning, [&](const std::string &name) { out << json(name); });
  if (m.outputInto) {
    const auto &sink=*m.outputInto;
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
  if (m.mySqlDelayed) { out << ",\"mySqlDelayed\":"; range(out, *m.mySqlDelayed); }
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
template<class Statement, class Name>
void sqlServerScalarsJson(std::ostream &out, const Compilation &c, const Statement &statement, Name name) {
  if (statement.sqlServerScalarDeclarations) {
    out << ",\"sqlServerScalarDeclarations\":[";
    for (std::size_t i = 0; i < statement.sqlServerScalarDeclarations->size(); ++i) {
      if (i) out << ',';
      const auto &declaration = (*statement.sqlServerScalarDeclarations)[i];
      const auto &variable = name(declaration);
      out << "{\"name\":" << json(variable.name) << ",\"range\":";
      range(out, variable.origin);
      out << ",\"type\":";
      dumpTypeSpec(out, c, declaration.type);
      out << ",\"initializer\":" << statement.arguments[i] << '}';
    }
    out << ']';
  }
  if (statement.sqlServerScalarAssignment)
    sqlServerAssignmentJson(out, *statement.sqlServerScalarAssignment, statement.arguments.front());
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
template <class Opt, class Destination>
void oceanBaseExplainJson(std::ostream &out, const Opt &explain,
                          QueryId query, Destination destination) {
  if (!explain) return;
  out << ",\"oceanBaseExplain\":{\"mode\":" << json(oceanBaseExplainModeName(explain->mode))
      << ",\"pretty\":" << json(oceanBaseExplainPrettyName(explain->pretty)) << ",\"query\":" << query;
  if (!explain->into.empty()) {
    out << ",\"into\":";
    destination(explain->into);
  }
  if (explain->statementId) out << ",\"statementId\":" << json(*explain->statementId);
  out << '}';
}
template <class Opt, class NameWriter>
void damengExplainJson(std::ostream &out, const Opt &explain,
                       QueryId source, NameWriter printName) {
  if (!explain) return;
  out << ",\"damengExplain\":{\"structured\":" << (explain->structured ? "true" : "false")
      << ",\"query\":" << source << ",\"range\":";
  range(out, explain->origin);
  if (explain->planName) {
    out << ",\"planName\":";
    printName(*explain->planName);
  }
  out << '}';
}
template <class Opt>
void trinoExplainJson(std::ostream &out, const Opt &explain, QueryId query) {
  if (!explain) return;
  out << ",\"trinoExplain\":{\"query\":" << query
      << ",\"analyze\":" << (explain->analyze ? "true" : "false")
      << ",\"verbose\":" << (explain->verbose ? "true" : "false") << ",\"options\":[";
  bool comma = false;
  for (const auto &option : explain->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << json(std::holds_alternative<TrinoExplainType>(option.value) ? "TYPE" : "FORMAT")
        << ",\"value\":" << json(trinoExplainOptionName(option.value)) << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "],\"range\":";
  range(out, explain->origin);
  out << '}';
}
template <class Opt>
void cockroachExplainJson(std::ostream &out, const Opt &explain, QueryId query) {
  if (!explain) return;
  const auto mode = cockroachExplainModeName(explain->mode);
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze ? "true" : "false")
      << ",\"mode\":" << json(mode.empty() ? "PLAN" : mode) << ",\"flags\":[";
  bool comma = false;
  for (const auto flag : cockroachExplainFlagNames(*explain)) {
    if (comma) out << ',';
    comma = true;
    out << json(flag);
  }
  out << "]}";
}
template <class Opt>
void tiDbExplainJson(std::ostream &out, const Opt &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze ? "true" : "false");
  if (explain->format) out << ",\"format\":" << json(tiDbExplainFormatName(*explain->format));
  if (explain->connection) out << ",\"connection\":" << json(std::to_string(*explain->connection));
  out << '}';
}
template <class Opt>
void h2ModeJson(std::ostream &out, const std::optional<SqlExtension> &active,
                const Opt &setting, SqlExtension original) {
  if (active && *active != original)
    out << ",\"h2ActiveMode\":" << json(h2ModeName(*active));
  if (setting)
    out << ",\"h2SetMode\":{\"mode\":" << json(h2ModeName(setting->extension))
        << ",\"begin\":" << setting->origin.begin << ",\"end\":" << setting->origin.end << '}';
}
template<class Name, class WriteName>
void mysqlNdbDiskJson(std::ostream &out, const std::shared_ptr<const BasicMySqlNdbDiskCommand<Name>> &disk,
                     WriteName name) {
  if (!disk) return;
  out << ",\"mysqlNdbDisk\":{\"object\":"
      << json(disk->object == MySqlNdbStorageObject::LogfileGroup ? "logfileGroup" : "tablespace")
      << ",\"operation\":" << json(statementKindName(disk->operation)) << ",\"name\":";
  name(disk->name);
  out << ",\"nameRange\":";
  range(out, disk->nameOrigin);
  if (disk->file) {
    out << ",\"file\":" << json(*disk->file) << ",\"fileRange\":";
    range(out, disk->fileOrigin);
  }
  if (disk->logfileGroup) {
    out << ",\"logfileGroup\":";
    name(*disk->logfileGroup);
    out << ",\"logfileGroupRange\":";
    range(out, disk->logfileGroupOrigin);
  }
  if (disk->engine) out << ",\"engine\":" << json(*disk->engine);
  if (disk->comment) out << ",\"comment\":" << json(*disk->comment);
  if (disk->dropFile) out << ",\"dropFile\":true";
  if (disk->wait) out << ",\"wait\":true";
  out << ",\"parameters\":[";
  bool comma = false;
  for (const auto &parameter : disk->parameters) {
    if (comma) out << ',';
    comma = true;
    out << "{\"option\":" << json(mySqlNdbStorageOptionName(parameter.kind))
        << ",\"value\":" << json(std::to_string(parameter.value)) << ",\"range\":";
    range(out, parameter.origin);
    out << '}';
  }
  out << "]}";
}
template <class Opt>
void h2ExplainJson(std::ostream &out, const Opt &mode, QueryId query) {
  if (!mode) return;
  out << ",\"explain\":{\"query\":" << query
      << ",\"analyze\":" << (*mode == H2ExplainMode::Analyze ? "true" : "false")
      << ",\"planFor\":" << (*mode == H2ExplainMode::PlanFor ? "true" : "false") << '}';
}
template <class Opt>
void db2ExplainJson(std::ostream &out, const Opt &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"plan\":"
      << json(explain->plan == Db2ExplainPlan::All ? "ALL"
              : explain->plan == Db2ExplainPlan::Plan ? "PLAN" : "PLAN SELECTION");
  if (explain->snapshot != Db2ExplainSnapshot::None)
    out << ",\"snapshot\":" << json(explain->snapshot == Db2ExplainSnapshot::Only ? "only" : "include");
  if (explain->reoptOnce) out << ",\"reoptOnce\":true";
  if (explain->queryNumber) out << ",\"queryNumber\":" << *explain->queryNumber;
  if (explain->queryTag) out << ",\"queryTag\":" << json(*explain->queryTag);
  out << ",\"range\":";
  range(out, explain->origin);
  out << '}';
}
template <class Opt>
void mySqlExplainJson(std::ostream &out, const Opt &mode, QueryId query) {
  if (!mode) return;
  out << ",\"explain\":{\"query\":" << query
      << ",\"analyze\":" << (mode->analyze ? "true" : "false");
  if (mode->olap) {
    const auto *option = detail::olapExplainOption(mode->olap->mode);
    out << ",\"planMode\":" << json(option ? option->word : "DEFAULT")
        << ",\"process\":" << (mode->olap->process ? "true" : "false") << ",\"prefixRange\":";
    range(out, mode->olap->prefix);
  }
  if (mode->format) out << ",\"format\":" << json(mySqlExplainFormatName(*mode->format));
  if (mode->connection) out << ",\"connection\":" << *mode->connection;
  if (mode->schema) out << ",\"schema\":" << json(*mode->schema);
  if (mode->intoVariable) out << ",\"intoVariable\":" << json(*mode->intoVariable);
  out << '}';
}
template<class Opt, class WriteName>
void cubridIndexHintsJson(std::ostream &out, const Opt &hints, WriteName writeName) {
  if (!hints) return;
  constexpr const char *modes[]{"named", "none", "all-except"};
  constexpr const char *dispositions[]{"use", "force", "ignore", "no-table-index"};
  out << ",\"cubridIndexHints\":{\"mode\":" << json(modes[static_cast<std::size_t>(hints->mode)])
      << ",\"range\":";
  range(out, hints->origin);
  out << ",\"indexes\":[";
  bool comma = false;
  for (const auto &index : hints->indexes) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":";
    writeName(index.name);
    out << ",\"disposition\":" << json(dispositions[static_cast<std::size_t>(index.disposition)]);
    if (index.keyLimit.count) out << ",\"keyLimit\":" << index.keyLimit.count;
    if (index.keyLimit.offset) out << ",\"keyOffset\":" << index.keyLimit.offset;
    out << ",\"range\":";
    range(out, index.origin);
    out << '}';
  }
  out << "]}";
}
template <class Opt>
void druidIngestionJson(std::ostream &out, const Opt &ingestion) {
  if (!ingestion) return;
  const auto &load = *ingestion;
  constexpr const char *modes[]{"append", "all", "filter"};
  constexpr const char *styles[]{"identifier", "literal", "floor", "time-floor"};
  out << ",\"druidIngestion\":{\"overwrite\":"
      << json(modes[static_cast<std::size_t>(load.overwrite)])
      << ",\"overwriteWhere\":" << load.overwriteWhere
      << ",\"granularity\":" << json(load.granularity)
      << ",\"granularitySyntax\":" << json(styles[static_cast<std::size_t>(load.granularitySyntax)])
      << ",\"range\":";
  range(out, load.origin);
  out << ",\"partitionRange\":";
  range(out, load.partitionOrigin);
  if (load.overwrite != DruidOverwriteMode::Append) {
    out << ",\"overwriteRange\":";
    range(out, load.overwriteOrigin);
  }
  if (!load.clusteredBy.empty()) {
    out << ",\"clusterRange\":";
    range(out, load.clusterOrigin);
  }
  if (load.overwriteIntervals) {
    out << ",\"overwriteIntervals\":[";
    bool comma = false;
    for (const auto &interval : *load.overwriteIntervals) {
      if (comma) out << ',';
      comma = true;
      out << "{\"startMillis\":" << interval.startMillis << ",\"endMillis\":" << interval.endMillis << '}';
    }
    out << ']';
  }
  out << ",\"clusteredBy\":[";
  bool comma = false;
  for (const auto &key : load.clusteredBy) {
    if (comma) out << ',';
    comma = true;
    out << "{\"expr\":" << key.expression << ",\"descending\":" << (key.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (key.explicitAscending ? "true" : "false") << '}';
  }
  out << "]}";
}
template<class Spec, class WriteName, class WriteColumn>
void multiInsertJson(std::ostream &out, const std::shared_ptr<const Spec> &insert, QueryId source,
                     WriteName writeName, WriteColumn writeColumns) {
  if (!insert) return;
  out << ",\"multiInsert\":{\"source\":" << source << ",\"first\":" << (insert->first ? "true" : "false")
      << ",\"branches\":[";
  bool comma = false;
  for (const auto &branch : insert->branches) {
    if (comma) out << ',';
    comma = true;
    out << "{\"when\":" << branch.condition << ",\"else\":" << (branch.fallback ? "true" : "false")
        << ",\"targets\":[";
    bool separator = false;
    for (const auto &target : branch.targets) {
      if (separator) out << ',';
      separator = true;
      out << "{\"table\":";
      writeName(target.table);
      out << ",\"columns\":";
      writeColumns(target.columns);
      out << ",\"values\":";
      numbers(out, target.values);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}
template<class Opt, class WriteName>
void currentOfJson(std::ostream &out, const Opt &cursor, WriteName writeName) {
  if (!cursor) return;
  out << ",\"currentOf\":{\"cursor\":";
  writeName(cursor->name);
  out << ",\"kind\":" << int(cursor->kind) << ",\"range\":";
  range(out, cursor->origin);
  out << '}';
}
template<class Opt, class WriteQualified, class WriteName>
void tiDbRecoveryJson(std::ostream &out, const Opt &recovery,
                      WriteQualified writeQualified, WriteName writeName) {
  if (!recovery) return;
  out << ",\"tiDbRecovery\":{\"command\":" << json(tiDbRecoveryName(recovery->action))
      << ",\"historicalName\":";
  writeQualified(recovery->historicalName);
  if (recovery->newName) {
    out << ",\"newName\":";
    writeName(*recovery->newName);
  }
  if (recovery->job) out << ",\"job\":" << json(std::to_string(*recovery->job));
  out << ",\"range\":";
  range(out, recovery->origin);
  out << '}';
}
template<class Query> void cqlOptionsJson(std::ostream &out, const Query &query) {
  if (query.cqlRead) {
    const auto &read = *query.cqlRead;
    out << ",\"cqlRead\":{\"perPartitionLimit\":" << read.perPartitionLimit
        << ",\"allowFiltering\":" << (read.allowFiltering ? "true" : "false")
        << ",\"bypassCache\":" << (read.bypassCache ? "true" : "false") << '}';
  }
  if (query.cqlWrite) {
    const auto &write = *query.cqlWrite;
    out << ",\"cqlWrite\":{\"ttl\":" << write.ttl << ",\"timestamp\":" << write.timestamp
        << ",\"ifNotExists\":" << (write.ifNotExists ? "true" : "false") << '}';
  }
}
void syntaxQuery(std::ostream &out, const Compilation &c,
                 const SelectStatement &s) {
  out << "{\"kind\":" << json(statementKindName(s.kind)) << ",\"range\":";
  range(out, s.range);
  syntaxDml(out, c, s);
  tiDbRecoveryJson(out, s.tiDbRecovery, [&](const auto &n) { names(out, c, n); },
                  [&](const auto &n) { out << json(model_detail::syntaxIdent(c, n.identifier)); });
  currentOfJson(out, s.currentOf, [&](const auto &n) { names(out, c, {n}); });
  pinotOptionsJson(out, "pinotOptions", s.ext<PinotQueryOptions>());
  clickHouseSettingsJson(out, s.clickHouseSettings);
  clickHouseOutputJson(out, s.clickHouseOutput);
  netezzaMaintenanceJson(out, s.ext<BasicNetezzaMaintenance<QualifiedName, NamePart>>(), [&](const auto &n) { names(out, c, n); },
                         [&](const auto &n) { names(out, c, n); });
  ksqlQueryJson(out, s.ksqlQuery);
  sqlAnywhereJson(out, c, s, [&](const auto &name) { names(out, c, name); },
                  [&](const auto &column) { names(out, c, {column}); });
  cubridIndexHintsJson(out, s.cubridIndexHints, [&](const auto &name) { names(out, c, name); });
  if (s.cubridOrderFilter) out << ",\"cubridOrderFilter\":" << s.cubridOrderFilter;
  druidIngestionJson(out, s.druidIngestion);
  multiInsertJson(out, s.oracleMultiInsert, s.source,
      [&](const auto &n) { names(out, c, n); }, [&](const auto &columns) { names(out, c, columns); });
  h2ExplainJson(out, s.h2Explain, s.source);
  h2ModeJson(out, s.h2ActiveMode, s.h2SetMode, c.options.extension);
  mysqlNdbDiskJson(out, s.mysqlNdbDisk,
      [&](const NamePart &name) { out << json(model_detail::syntaxIdent(c, name.identifier)); });
  db2ExplainJson(out, s.db2Explain, s.source);
  mySqlExplainJson(out, s.mysqlExplain, s.source);
  tiDbExplainJson(out, s.tiDbExplain, s.source);
  oceanBaseExplainJson(out, s.oceanBaseExplain, s.source, [&](const auto &name) { names(out, c, name); });
  trinoExplainJson(out, s.trinoExplain, s.source);
  damengExplainJson(out, s.damengExplain, s.source, [&](const auto &name) { namePartJson(out, c, name); });
  if (s.damengReadOnly) {
    out << ",\"damengReadOnly\":";
    range(out, *s.damengReadOnly);
  }
  cockroachExplainJson(out, s.cockroachExplain, s.source);
  tiDbAdvisorJson(out, s.tiDbIndexAdvisor);
  if (s.h2TableCall) out << ",\"h2TableCall\":true";
  explainJson(out, s.postgresExplain, s.source);
  postgresCursorJson(out, s.postgresCursor, s.source, [&](const auto &n) { names(out, c, {n}); });
  if (s.sqlServerCursor)
    sqlServerCursorJson(out, *s.sqlServerCursor, s.source, [&](const auto &n) { names(out, c, {n}); },
                        [&](const auto &q) { names(out, c, q); });
  sqlServerScalarsJson(out, c, s, [](const auto &item) -> const auto & { return item.variable; });
  inspectionJson(out, c, s.inspection, [&](const auto &n) { names(out, c, {n}); },
                  [&](const auto &target) { names(out, c, target); });
  couchbaseProjectionJson(out, s.couchbaseProjection);
  couchbaseBindingsJson(out, s.couchbaseBindings, [&](const auto &name) { namePartJson(out, c, name); });
  dump_detail::dumpTransactionJson(out, c, s);
  oracleSessionJson(out, s.oracleSession);
  oracleDatabaseLinkReferenceJson(out, s.oracleCloseLink, "oracleCloseLink");
  db2SchemaJson(out, s.db2Schema);
  db2zStorageJson(out, s.db2zStorage);
  if (s.mariaDbDual) {
    out << ",\"mariaDbDual\":";
    range(out, *s.mariaDbDual);
  }
  if (s.db2iLabel)
    db2iLabelJson(out, *s.db2iLabel, [&](const auto &q) { names(out, c, q); },
                 [&](const auto &name) { namePartJson(out, c, name); });
  trinoSessionJson(out, s.trinoSession, [&](const auto &q) { names(out, c, q); });
  if (const auto *unload = s.ext<BasicAthenaUnload<NamePart>>())
    athenaUnloadJson(out, *unload, [&](const NamePart &name) { out << json(model_detail::syntaxIdent(c, name.identifier)); });
  damengIdentityInsertJson(out, s.damengIdentityInsert, [&](const auto &q) { names(out, c, q); });
  postgresSearchPathJson(out, s.postgresSearchPath.get());
  informixDatabaseSessionJson(out, s.informixDatabaseSession);
  if (s.dorisIndexPolicy)
    dorisIndexPolicyJson(out, *s.dorisIndexPolicy, [&](const NamePart &name) { namePartJson(out, c, name); });
  if (s.dorisIndexBuild)
    dorisIndexBuildJson(out, *s.dorisIndexBuild, [&](const auto &table) { names(out, c, table); },
                        [&](const auto &index) { namePartJson(out, c, index); });
  if (s.olapRefresh) olapRefreshJson(out, *s.olapRefresh, [&](const auto &target) { names(out, c, target); });
  if (s.olapNamespace) olapNamespaceJson(out, *s.olapNamespace);
  if (s.useSchema) out << ",\"useSchema\":" << json(model_detail::syntaxIdent(c, s.useSchema->identifier));
  if (s.vitessTarget) vitessTargetJson(out, *s.vitessTarget);
  dump_detail::dumpStatementAdminObjects(out, c, s, [&]() {
    postgresExtensionJson(out, c, s.postgresExtension, [&](const auto &n) { names(out, c, n); });
    postgresPrivilegeJson(out, c, s.postgresPrivilege, [&](const auto &n) { names(out, c, n); });
  });
  mysqlSignalJson(out, s.mysqlSignal, s.arguments);
  mysqlSetVariablesJson(out, s.mysqlSetTargets, s.arguments);
  mySqlLoadDataJson(out, s.mysqlLoadData);
  mySqlFileOutputJson(out, s.mysqlFileOutput);
  mySqlSelectIntoJson(out, s.mysqlSelectInto);
  db2PathJson(out, s.db2SetPath);
  oracleRoutineAlterJson(out, s.oracleRoutineAlter, [&](const auto &n) { names(out, c, n); });
  sqlServerTriggerModeJson(out, s.sqlServerTriggerMode, [&](const auto &n) { names(out, c, n); });
  dump_detail::dumpStatementMiscObjects(out, c, s);
  out << ",\"ddl\":";
  if (s.ddl)
    dumpDdl(out, c, *s.ddl);
  else
    out << "null";
  clickHouseScalarsJson(out, s.clickHouseScalars, [&](const auto &name) { alias(out, c, name); });
  out << ",\"distinct\":" << (s.distinct ? "true" : "false")
      << ",\"fixedJoinOrder\":" << (s.fixedJoinOrder ? "true" : "false")
      << ",\"tableQuery\":" << int(s.tableQuery)
      << ",\"valuesQuery\":" << (s.valuesQuery ? "true" : "false")
      << ",\"sqlServerValueConstructor\":" << (s.sqlServerValueConstructor ? "true" : "false")
      << ",\"recursiveWith\":" << (s.recursiveWith ? "true" : "false") << ",\"ctes\":[";
  bool comma = false;
  for (const auto &cte : s.ctes) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"name\":";
    names(out, c, {cte.name});
    out << ",\"columns\":";
    names(out, c, cte.columns);
    out << ",\"query\":" << cte.query
        << ",\"materialization\":" << int(cte.materialization);
    cteTraversalJson(out, cte, [&](const auto &entry) { alias(out, c, entry); },
                     [&](const auto &keys) { names(out, c, keys); });
    out << '}';
  }
  out << "],\"projections\":[";
  comma = false;
  for (const auto &p : s.projections) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << p.expression << ",\"alias\":";
    alias(out, c, p.alias);
    if (!p.trinoWildcardAliases.empty()) {
      out << ",\"trinoWildcardAliases\":";
      names(out, c, p.trinoWildcardAliases);
    }
    if (p.sqlServerAssignment) sqlServerAssignmentJson(out, *p.sqlServerAssignment, p.expression);
    if (!p.excludedColumns.empty()) {
      out << ",\"excludedColumns\":[";
      for (std::size_t i = 0; i < p.excludedColumns.size(); ++i) {
        if (i) out << ',';
        const auto &name = p.excludedColumns[i];
        if (name.size() == 1) namePartJson(out, c, name.front());
        else names(out, c, name);
      }
      out << ']';
    }
    if (!p.replacements.empty()) {
      out << ",\"replacements\":[";
      bool first = true;
      for (const auto &replacement : p.replacements) {
        if (!first) out << ',';
        first = false;
        out << "{\"expression\":" << replacement.expression << ",\"target\":";
        namePartJson(out, c, replacement.target);
        out << ",\"targetRange\":";
        range(out, replacement.targetOrigin);
        out << '}';
      }
      out << ']';
    }
    if (!p.renames.empty()) {
      out << ",\"renames\":[";
      bool first = true;
      for (const auto &rename : p.renames) {
        if (!first) out << ',';
        first = false;
        out << "{\"source\":";
        names(out, c, rename.source);
        out << ",\"target\":";
        namePartJson(out, c, rename.target);
        out << ",\"range\":";
        range(out, rename.origin);
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << "],\"tables\":[";
  comma = false;
  for (const auto &t : s.tables) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"name\":";
    names(out, c, t.name);
    couchbaseSourceJson(out, t.couchbaseSource, [&](const auto &name) { namePartJson(out, c, name); });
    drillFileReadJson(out, c, t.drillFileRead);
    if (t.xuguSubpartition) out << ",\"xuguSubpartition\":true";
    if (!t.iotDbWildcards.empty()) {
      out << ",\"iotDbWildcards\":";
      numbers(out, t.iotDbWildcards);
    }
    oracleDatabaseLinkReferenceJson(out, t.oracleDatabaseLink);
    informixLocationJson(out, t.informixLocation, [&](const auto &n) { names(out, c, {n}); });
    out << ",\"alias\":";
    alias(out, c, t.alias);
    out << ",\"columnAliases\":";
    names(out, c, t.columnAliases);
    out << ",\"join\":" << int(t.join) << ",\"on\":" << t.condition
        << ",\"query\":" << t.query << ",\"lateralLeft\":" << t.lateralLeft
        << ",\"inheritance\":" << int(t.inheritance);
    samplingJson(out,t.sampling);
    if (!t.partitionSelection.empty()) {
      out << ",\"partitionSelection\":";
      names(out, c, t.partitionSelection);
    }
    indexHintsJson(out, t.indexHints, [&](const auto &entries) { names(out, c, entries); });
    cockroachHintsJson(out, t.cockroachHints, [&](const auto &entry) { alias(out, c, entry); });
    sqlServerHintsJson(out, t.sqlServerHints, [&](const auto &entry) { alias(out, c, entry); },
                       [&](const auto &entries) { names(out, c, entries); });
    clickHouseSamplingJson(out, t.clickHouseSampling);
    clickHouseMergeJson(out, t.clickHouseMerge);
    if (t.finalRead) out << ",\"finalRead\":true";
    rowMatchJson(out,t.rowMatch,[&](const auto &field) { names(out,c,{field}); });
    if (t.postgresFunction==PostgresRowFunction::Unnest) out << ",\"unnestFunction\":true";
    if (t.postgresFunction==PostgresRowFunction::GenerateSeries) out << ",\"postgresFunction\":\"generate_series\"";
    if (t.ordinalityColumn) {
      out << (t.postgresFunction==PostgresRowFunction::Unnest?",\"unnestOrdinality\":":",\"ordinalityColumn\":");
      alias(out,c,t.ordinalityColumn);
    }
    jsonTableJson(out, c, t.jsonTable, [&](const auto &n) { names(out, c, {n}); });
    postgresJsonTableJson(out, c, t.postgresJsonTable,
                          [&](const NamePart &n) { return model_detail::syntaxIdent(c, n.identifier); });
    h2RowFunctionJson(out, c, t.h2RowFunction, [&](const NamePart &name) { return model_detail::syntaxIdent(c, name.identifier); });
    if (t.snowflakeFlatten) snowflakeFlattenJson(out, *t.snowflakeFlatten);
    sqliteJsonWalkJson(out, t.sqliteJsonWalk);
    questDbTimestampOverrideJson(out, t.questDbTimestampOverride, [&](const auto &column) { return model_detail::syntaxIdent(c, column.identifier); });
    spannerChangeReadJson(out, t.spannerChangeRead);
    if (t.oracleRowSource) oracleRowSourceJson(out, *t.oracleRowSource);
    if (t.trinoUnnest) trinoUnnestJson(out, *t.trinoUnnest);
    if (t.googleSqlUnnest)
      googleSqlUnnestJson(out, *t.googleSqlUnnest, [&](const auto &part) { names(out, c, {part}); });
    if (t.redshiftSuperSource)
      redshiftSuperSourceJson(out, *t.redshiftSuperSource, [&](const auto &part) { names(out, c, {part}); });
    if (t.sparkGenerator)
      sparkGeneratorJson(out, *t.sparkGenerator, [&](const auto &name) { names(out, c, name); });
    if (t.firebirdProcedure) firebirdProcedureSourceJson(out, *t.firebirdProcedure);
    if (t.derbyTableFunction) out << ",\"derbyTableFunction\":" << t.derbyTableFunction;
    oracleFlashbackJson(out, t.oracleFlashback);
    netezzaTimeTravelJson(out, t.netezzaTimeTravel);
    snowflakeTimeTravelJson(out, t.snowflakeTimeTravel);
    hsqlDbHistoryJson(out, t.hsqlDbHistory);
    ydbIndexViewJson(out, t.ydbIndexView, [&](const auto &name) { return model_detail::syntaxIdent(c, name.identifier); });
    tiDbSnapshotJson(out, t.tiDbSnapshot);
    doltRevisionJson(out, t.doltRevision);
    postgresTableFunctionJson(out, c, t.postgresTableFunction, [&](const auto &n) { names(out, c, {n}); });
    sqlServerTableFunctionJson(out, c, t.sqlServerFunction, [&](const auto &n) { names(out, c, {n}); });
    pivotJson(out, t.pivot, [&](const auto &n) { names(out, c, {n}); },
             [&](const auto &n) { names(out, c, n); });
    unpivotJson(out,t.unpivot,[&](const auto &n) { names(out,c,{n}); });
    out << '}';
  }
  out << "],\"prewhere\":" << s.prewhere << ",\"where\":" << s.where
      << ",\"qualify\":" << s.qualify;
  if (s.systemTime) out << ",\"systemTime\":" << s.systemTime;
  fabricWarehouseSnapshotJson(out, s.fabricWarehouseSnapshot);
  if (s.fabricWarehouseFromFirst) out << ",\"fromFirst\":true";
  if (s.fabricWarehouseOrderAll)
    out << ",\"orderByAll\":\"" << (s.fabricWarehouseOrderAll->descending == true ? "DESC" : "ASC") << '"';
  if (s.groupByAll) out << ",\"groupByAll\":true";
  if (s.groupQuantifier)
    out << ",\"groupQuantifier\":" << json(s.groupQuantifier->value == GroupingQuantifier::All ? "all" : "distinct");
  limitByJson(out, s.limitBy);
  if (s.verticaProjectionSegmentation) out << ",\"verticaProjectionSegmentation\":" << s.verticaProjectionSegmentation;
  cqlOptionsJson(out, s);
  if (s.accessDistinctRow) out << ",\"accessDistinctRow\":true";
  if (s.irisDistinctBy) { out << ",\"irisDistinctBy\":"; range(out, *s.irisDistinctBy); }
  if (s.irisNoLock) { out << ",\"irisNoLock\":"; range(out, *s.irisNoLock); }
  questDbQueryJson(out, s.questDbLatest, s.questDbSample);
  tdengineWindowJson(out, s.tdengineWindow);
  manticoreOptionsJson(out, s.manticoreOptions,
                        [&](const auto &name) { out << json(model_detail::syntaxIdent(c, name.identifier)); });
  iotDbTreeJson(out, s.iotDbRead, s.iotDbAlignedWrite, s.iotDbCommand,
                [&](const auto &path) { names(out, c, path); });
  rowLocksJson(out, s.rowLocks, [&](const auto &target) { names(out, c, target); });
  db2ReadJson(out, s.db2Read);
  db2BusinessPortionJson(out, s.db2BusinessPortion);
  derbyCursorJson(out, s.derbyCursor, [&](const auto &columns) { names(out, c, columns); });
  sapAseIsolationJson(out, s.sapAseIsolation);
  db2IsolationJson(out, "db2SetIsolation", s.db2SetIsolation);
  db2LockTimeoutJson(out, s.db2SetLockTimeout);
  firebirdSessionJson(out, s.firebirdSession);
  db2IsolationJson(out, "db2WriteIsolation", s.db2WriteIsolation);
  queryHintsJson(out, s.sqlServerQueryHints);
  sqlServerOutputJson(out, s.sqlServerOutput);
  hierarchyJson(out, s.hierarchy);
  exasolSkylineJson(out, s.exasolSkyline);
  teradataSampleJson(out, s.teradataSample);
  out << ",\"groupBy\":";
  numbers(out, s.groupBy);
  out<<",\"groupingSets\":[";for(std::size_t i=0;i<s.groupingSets.size();++i){if(i)out<<',';numbers(out,s.groupingSets[i]);}out<<']';
  out << ",\"having\":" << s.having << ",\"orderBy\":";
  order(out, s.orderBy);
  sparkPartitioning(out, s.sparkPartitioning);
  if (s.googleSqlValueTable) {
    googleSqlValueTableBegin(out, *s.googleSqlValueTable);
    out << '}';
  }
  interpolationJson(out, s.clickHouseInterpolation);
  out << ",\"limit\":{\"syntax\":" << int(s.limit.syntax)
      << ",\"count\":" << s.limit.count << ",\"offset\":" << s.limit.offset
      << ",\"withTies\":" << (s.limit.withTies ? "true" : "false")
      << ",\"unit\":" << json(s.limit.unit == RowLimitUnit::Percent ? "percent" : "rows");
  if (s.limit.rowNumberRange)
    out << ",\"rowNumberRange\":{\"first\":" << s.limit.rowNumberRange->first
        << ",\"last\":" << s.limit.rowNumberRange->last << '}';
  out << "},\"namedWindows\":[";
  bool windowComma = false;
  for (const auto &w : s.namedWindows) {
    if (windowComma)
      out << ',';
    windowComma = true;
    out << "{\"name\":";
    names(out, c, QualifiedName{w.name});
    out << ",\"keys\":";
    numbers(out, w.keys);
    windowSpecJson(out, w.specification);windowSourceJson(out,w.source);
    out << '}';
  }
  out << "]";
  if (!s.distinctOn.empty()) {
    out << ",\"distinctOn\":";
    numbers(out, s.distinctOn);
  }
  setJson(out, s.setOperation);
  if (s.mySqlQueryGroup) {
    out << ",\"mySqlQueryGroup\":" << s.tables.front().query;
    if (s.mySqlQueryGroup->trailingRowLocks)
      out << ",\"mySqlGroupedTrailingRowLocks\":" << s.mySqlQueryGroup->trailingRowLocks;
  }
  out << '}';
}

} // namespace
std::string dumpAST(const Compilation &orig) {
  std::unique_ptr<Compilation> temp;
  const Compilation &c = resolveDumpCompilation(orig, temp);
  const auto &arena = requireParseArena(c);
  std::ostringstream out; header(out, orig); out << ",\"expressions\":[";
  for (ExprId id = 1; id <= arena.size(); ++id) {
    if (id > 1) out << ',';
    const auto &e = model_detail::syntaxExpr(c, id);
    out << "{\"id\":" << id << ",\"kind\":" << json(kind(e.kind, e.value))
        << ",\"range\":";
    range(out, e.range);
    out << ",\"value\":" << json(e.value) << ",\"name\":";
    clickHouseSubstitutionJson(out, e.clickHouseSubstitution);
    names(out, c, e.name);
    if (e.exasolLocalAlias) {
      out << ",\"exasolLocalAlias\":";
      range(out, *e.exasolLocalAlias);
    }
    oracleDatabaseLinkReferenceJson(out, e.oracleRoutineLink);
    if (e.oracleSequenceDatabaseLink) {
      out << ",\"databaseLink\":";
      names(out, c, *e.oracleSequenceDatabaseLink);
    }
    if (!e.mySqlLiteralIntroducer.empty()) out << ",\"mySqlLiteralIntroducer\":" << json(e.mySqlLiteralIntroducer);
    firebirdLiteralCharsetJson(out, e.firebirdLiteralCharset);
    if (e.openGaussIncomingValue) out << ",\"openGaussIncomingValue\":true";
    if (e.h2IncomingValue) out << ",\"h2IncomingValue\":true";
    out << ",\"operands\":";
    numbers(out, e.operands);
    if(e.castType){out<<(e.kind==ExprKind::TypedLiteral ? ",\"literalType\":" : e.kind == ExprKind::TypeAnnotation ? ",\"annotationType\":" : e.kind == ExprKind::ArrayConstructor ? ",\"arrayType\":" : (e.mySqlJsonValue || e.postgresJson || e.sqlServerJsonClause) ? ",\"returnType\":" : ",\"castType\":");dumpTypeSpec(out,c,*e.castType);}
    windowJson(out, e.window);windowNullTreatmentJson(out,e.windowNullTreatment);windowValuePositionJson(out,e.windowValuePosition);windowSourceJson(out,e.windowSource);intervalJson(out,e.interval);withinGroupJson(out,e.withinGroup);constructorJson(out,e.jsonConstructor);sqlServerJsonClauseJson(out,e.sqlServerJsonClause);
    informixLocationJson(out, e.informixLocation, [&](const auto &n) { names(out, c, {n}); });
    oracleIteratorJson(out, c, e);
    oracleListAggJson(out, e.oracleListAgg);
    groupConcatJson(out, e.mysqlGroupConcat);
    aggregateInputOrderJson(out, e.aggregateInputOrder);
    sqlServerFullTextJson(out, e.sqlServerFullText.get());
    sqlServerTriggerTestJson(out, e.sqlServerTriggerTest.get());
    mySqlFullTextJson(out, e.mySqlFullText);
    postgresJsonPredicateJson(out, e.postgresJsonPredicate);
    postgresJsonCall(out, e.postgresJson, [&](const NamePart &name) { return model_detail::syntaxIdent(c, name.identifier); });
    duckDbColumnsJson(out, e.duckDbColumns);
    lambdaJson(out, e.duckDbLambda, e.duckDbLambdaSymbol,
                     [&](const NamePart &name) { return model_detail::syntaxIdent(c, name.identifier); });
    mySqlJsonValueJson(out, e.mySqlJsonValue);
    out << ",\"query\":" << e.query
        << ",\"distinct\":" << (e.distinct ? "true" : "false")
        << ",\"explicitElse\":" << (e.explicitElse ? "true" : "false") << '}';
  }
  out << "],\"statements\":[";
  bool comma = false;
  for (const auto &s : arena.statements) {
    if (comma) out << ',';
    comma = true; syntaxQuery(out, c, s);
  }
  out << "],\"nestedQueries\":[";
  for (QueryId id = 1; id <= arena.queryCount(); ++id) {
    if (id > 1) out << ',';
    out << "{\"id\":" << id << ",\"select\":"; syntaxQuery(out, c, model_detail::syntaxQuery(c, id)); out << '}';
  }
  out << "]}";
  return out.str();
}
std::string dumpModel(const Compilation &c, std::size_t maxBytes) {
  BoundedOutputBuffer buffer(maxBytes, c.options.shouldStop,
                             "AST JSON size limit exceeded");
  std::ostream out(&buffer);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  header(out, c);
  out << ",\"roots\":";
  numbers(out, c.model.roots);
  out << ",\"irVersion\":" << ModelProgram::formatVersion
      << ",\"sourceDialect\":" << json(dialectName(c.model.sourceDialect));
  out<<",\"types\":[";
  bool typeComma=false;
  for(const auto &type:c.model.types.all()) {
    if(typeComma)out<<',';typeComma=true;sqlTypeJson(out,type);
  }
  out<<']';
  out << ",\"queries\":[";
  bool comma = false;
  for (const auto &m : c.model) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"id\":" << m.id << ",\"kind\":" << json(statementKindName(m.kind))
        << ",\"origin\":";
    range(out, m.origin);
    modelDml(out, c, m);
    tiDbRecoveryJson(out, m.tiDbRecovery, [&](const auto &n) { strings(out, n); },
                    [&](const auto &n) { out << json(n); });
    currentOfJson(out, m.currentOf, [&](const auto &n) { out << json(n); });
    pinotOptionsJson(out, "pinotOptions", m.ext<PinotQueryOptions>());
    clickHouseSettingsJson(out, m.clickHouseSettings);
    clickHouseOutputJson(out, m.clickHouseOutput);
    pinotOptionsJson(out, "pinotEffectiveOptions", m.pinotEffectiveOptions.get());
    if (m.pinotMultiStage) out << ",\"pinotMultiStage\":" << (*m.pinotMultiStage ? "true" : "false");
    netezzaMaintenanceJson(out, m.ext<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>(), [&](const auto &n) { strings(out, n); },
                           [&](const auto &n) { strings(out, n); });
    ksqlQueryJson(out, m.ksqlQuery);
    sqlAnywhereJson(out, c, m, [&](const auto &name) { strings(out, name); },
                    [&](const auto &column) { out << json(column); });
    cubridIndexHintsJson(out, m.cubridIndexHints, [&](const auto &name) { strings(out, name); });
    if (m.cubridOrderFilter) out << ",\"cubridOrderFilter\":" << m.cubridOrderFilter;
    druidIngestionJson(out, m.druidIngestion);
    multiInsertJson(out, m.oracleMultiInsert, m.source,
        [&](const auto &n) { strings(out, n); }, [&](const auto &columns) { strings(out, columns); });
    h2ExplainJson(out, m.h2Explain, m.source);
    h2ModeJson(out, m.h2ActiveMode, m.h2SetMode, c.model.sourceExtension);
    mysqlNdbDiskJson(out, m.mysqlNdbDisk, [&](const std::string &name) { out << json(name); });
    db2ExplainJson(out, m.db2Explain, m.source);
    mySqlExplainJson(out, m.mysqlExplain, m.source);
    tiDbExplainJson(out, m.tiDbExplain, m.source);
    oceanBaseExplainJson(out, m.oceanBaseExplain, m.source, [&](const auto &name) { strings(out, name); });
    trinoExplainJson(out, m.trinoExplain, m.source);
    damengExplainJson(out, m.damengExplain, m.source, [&](const auto &name) { out << json(name); });
    if (m.damengReadOnly) {
      out << ",\"damengReadOnly\":";
      range(out, *m.damengReadOnly);
    }
    cockroachExplainJson(out, m.cockroachExplain, m.source);
    tiDbAdvisorJson(out, m.tiDbIndexAdvisor);
    if (m.h2TableCall) out << ",\"h2TableCall\":true";
    explainJson(out, m.postgresExplain, m.source);
    postgresCursorJson(out, m.postgresCursor, m.source, [&](const auto &n) { out << json(n); });
    if (m.sqlServerCursor)
      sqlServerCursorJson(out, static_cast<const BasicSqlServerCursor<std::string,
                              std::vector<std::string>>&>(*m.sqlServerCursor),
                          m.source, [&](const auto &n) { out << json(n); },
                          [&](const auto &q) { strings(out, q); });
    sqlServerScalarsJson(out, c, m, [](const auto &item) -> const auto & { return item.binding.variable; });
    inspectionJson(out, c, m.inspection, [&](const auto &n) { out << json(n); },
                    [&](const auto &target) { strings(out, target); });
    couchbaseProjectionJson(out, m.couchbaseProjection);
    couchbaseBindingsJson(out, m.couchbaseBindings, [&](const auto &name) { out << json(name); });
    dump_detail::dumpTransactionJson(out, c, m);
    oracleSessionJson(out, m.oracleSession);
    oracleDatabaseLinkReferenceJson(out, m.oracleCloseLink, "oracleCloseLink");
    db2SchemaJson(out, m.db2Schema);
    db2zStorageJson(out, m.db2zStorage);
    if (m.mariaDbDual) {
      out << ",\"mariaDbDual\":";
      range(out, *m.mariaDbDual);
    }
    if (m.db2iLabel)
      db2iLabelJson(out, *m.db2iLabel, [&](const auto &q) { strings(out, q); },
                   [&](const auto &name) { out << json(name); });
    trinoSessionJson(out, m.trinoSession, [&](const auto &q) { strings(out, q); });
    if (const auto *unload = m.ext<BasicAthenaUnload<std::string>>())
      athenaUnloadJson(out, *unload, [&](const std::string &name) { out << json(name); });
    damengIdentityInsertJson(out, m.damengIdentityInsert, [&](const auto &q) { strings(out, q); });
    postgresSearchPathJson(out, m.postgresSearchPath.get());
    informixDatabaseSessionJson(out, m.informixDatabaseSession);
    if (m.dorisIndexPolicy)
      dorisIndexPolicyJson(out, *m.dorisIndexPolicy, [&](const std::string &name) { out << json(name); },
                           &m.dorisIndexPolicy->references);
    if (m.dorisIndexBuild)
      dorisIndexBuildJson(out, *m.dorisIndexBuild, [&](const auto &table) { strings(out, table); },
                          [&](const auto &index) { out << json(index); }, &m.dorisIndexBuild->keyColumns);
    if (m.olapRefresh) olapRefreshJson(out, *m.olapRefresh, [&](const auto &target) { strings(out, target); });
    if (m.olapNamespace) olapNamespaceJson(out, *m.olapNamespace);
    if (m.useSchema) out << ",\"useSchema\":" << json(*m.useSchema);
    if (m.vitessTarget) vitessTargetJson(out, *m.vitessTarget);
    dump_detail::dumpStatementAdminObjects(out, c, m, [&]() {
      postgresExtensionJson(out, c, m.postgresExtension, [&](const auto &n) { strings(out, n); });
      postgresPrivilegeJson(out, c, m.postgresPrivilege, [&](const auto &n) { strings(out, n); });
    });
    mysqlSignalJson(out, m.mysqlSignal, m.arguments);
    mysqlSetVariablesJson(out, m.mysqlSetTargets, m.arguments);
    mySqlLoadDataJson(out, m.mysqlLoadData);
    mySqlFileOutputJson(out, m.mysqlFileOutput);
    mySqlSelectIntoJson(out, m.mysqlSelectInto);
    db2PathJson(out, m.db2SetPath);
    oracleRoutineAlterJson(out, m.oracleRoutineAlter, [&](const auto &n) { strings(out, n); });
    sqlServerTriggerModeJson(out, m.sqlServerTriggerMode, [&](const auto &n) { strings(out, n); });
    dump_detail::dumpStatementMiscObjects(out, c, m);
    if (m.prepared && m.prepared->parameterCount)
      out << ",\"preparedParameterCount\":" << *m.prepared->parameterCount;
    setJson(out, m.setOperation);
    if (m.mySqlQueryGroup) {
      out << ",\"mySqlQueryGroup\":" << m.tables.front().query;
      if (m.mySqlQueryGroup->trailingRowLocks)
        out << ",\"mySqlGroupedTrailingRowLocks\":" << m.mySqlQueryGroup->trailingRowLocks;
    }
    out << ",\"sourceFile\":" << json(m.sourceFile) << ",\"transactionEffect\":"
        << json(transactionEffectName(m.transactionEffect)) << ",\"ddl\":";
    if (m.ddl)
      dumpDdl(out, c, *m.ddl);
    else
      out << "null";
    out << ",\"context\":{\"database\":" << json(m.context.database)
        << ",\"schema\":" << json(m.context.schema)
        << ",\"semanticEnvironment\":"
        << json(m.context.environment == SemanticEnvironment::Sql ? "sql"
                : m.context.environment ==
                        SemanticEnvironment::ProceduralCondition
                    ? "proceduralCondition"
                    : "proceduralScalar");
    if (m.context.db2iLibraryLookup) out << ",\"db2iLibraryLookup\":true";
    if (m.context.edbAutonomous) out << ",\"edbAutonomous\":true";
    if (m.context.derbySchemaUnknown) out << ",\"derbySchemaUnknown\":true";
    out << "},\"catalogChecked\":" << (m.catalogChecked ? "true" : "false")
        << ",\"distinct\":" << (m.distinct ? "true" : "false")
        << ",\"fixedJoinOrder\":" << (m.fixedJoinOrder ? "true" : "false")
        << ",\"expressions\":[";
    for (ExprId id = 1; id < m.expressions.size(); ++id) {
      if (id > 1)
        out << ',';
      const auto &e = m.expressions[id];
      const auto *ext = e.extra();
      const auto *o = ext ? ext->oracle.get() : nullptr;
      const auto *pg = ext ? ext->postgres.get() : nullptr;
      const auto *my = ext ? ext->mysql.get() : nullptr;
      const auto *ss = ext ? ext->sqlServer.get() : nullptr;
      const auto *ch = ext ? ext->clickHouse.get() : nullptr;
      const auto *dk = ext ? ext->duckDb.get() : nullptr;
      const auto *dl = ext ? ext->dialect.get() : nullptr;
      out << "{\"id\":" << id << ",\"kind\":" << json(kind(e.kind, e.value))
          << ",\"value\":" << json(e.value) << ",\"name\":";
      if (ch) clickHouseSubstitutionJson(out, ch->substitution);
      strings(out, e.name);
      out << ",\"nameQuoted\":[";
      bool quoteComma = false;
      for (bool quoted : e.nameQuoted) {
        if (quoteComma)
          out << ',';
        quoteComma = true;
        out << (quoted ? "true" : "false");
      }
      out << "],\"unicodeString\":" << (ext && ext->unicodeString ? "true" : "false");
      if (o) {
        oracleDatabaseLinkReferenceJson(out, o->routineLink);
        if (o->sequenceDatabaseLink) {
          out << ",\"databaseLink\":";
          strings(out, *o->sequenceDatabaseLink);
        }
      }
      if (my && !my->literalIntroducer.empty())
        out << ",\"mySqlLiteralIntroducer\":" << json(my->literalIntroducer);
      if (dl) firebirdLiteralCharsetJson(out, dl->firebirdLiteralCharset);
      if (pg && pg->openGaussIncomingValue) out << ",\"openGaussIncomingValue\":true";
      if (dl && dl->h2IncomingValue) out << ",\"h2IncomingValue\":true";
      if (ext && ext->unresolvedBooleanName) out << ",\"unresolvedBooleanName\":true";
      out << ",\"localSymbol\":" << e.localSymbol;
      if (ss && ss->scalar) out << ",\"sqlServerScalar\":" << *ss->scalar;
      if (o) {
        if (o->recordConstructor) out << ",\"oracleRecordConstructor\":" << o->recordConstructor;
        if (o->associativeConstructor)
          out << ",\"oracleAssociativeConstructor\":" << o->associativeConstructor;
        if (o->collectionSubscript) out << ",\"oracleCollectionSubscript\":true";
        if (o->collectionMethod)
          if (const auto *method = oracleCollectionMethodSpec(*o->collectionMethod))
            out << ",\"oracleCollectionMethod\":" << json(method->name);
        if (o->recordOthers) out << ",\"oracleRecordOthers\":true";
      }
      if (ext) {
        if (ext->localRecordMember)
          out << ",\"localRecordField\":" << json(e.name.back());
        if (ext->localRecordMembers > 1)
          out << ",\"localRecordMembers\":" << static_cast<unsigned>(ext->localRecordMembers);
      }
      if (dl && dl->exasolLocalAlias) {
        out << ",\"exasolLocalAlias\":";
        range(out, *dl->exasolLocalAlias);
      }
      if (e.outputColumn)
        out << ",\"outputColumn\":" << *e.outputColumn;
      if (ext && ext->expandedOutputField)
        out << ",\"expandedOutputField\":" << ext->expandedOutputField;
      if (isDorisGrammar(c.model.sourceExtension) && e.kind == ExprKind::Subscript && e.value == "." &&
          e.operands.size() == 2) {
        const auto &key = m.expressions.at(e.operands.back());
        out << ",\"dorisStructField\":" << json(key.value) << ",\"dorisStructFieldRange\":";
        range(out, key.origin);
      }
      if (ch && ch->tupleColumnParts)
        out << ",\"clickHouseTupleColumnParts\":" << unsigned(ch->tupleColumnParts);
      if (ext && ext->castInputHint && e.kind == ExprKind::Parameter)
        out << ",\"castInputHint\":" << ext->castInputHint;
      if (ch && ch->tupleReceiver)
        out << ",\"clickHouseTupleReceiver\":" << ch->tupleReceiver;
      if (dl) {
        if (dl->trinoRowColumnParts)
          out << ",\"trinoRowColumnParts\":" << unsigned(dl->trinoRowColumnParts);
        if (dl->redshiftSuperColumnParts)
          out << ",\"redshiftSuperColumnParts\":" << unsigned(dl->redshiftSuperColumnParts);
        if (dl->couchbaseName) {
          const auto &binding = *dl->couchbaseName;
          if (binding.kind == CouchbaseNameBinding::Kind::Document)
            out << ",\"couchbaseFieldBinding\":{\"table\":";
          else
            out << ",\"couchbaseVariableBinding\":{\"declaration\":";
          out << binding.index << ",\"scope\":" << binding.scope
              << ",\"firstField\":" << binding.firstField << '}';
        }
      }
      out << ",\"operands\":";
      numbers(out, e.operands);
      if (e.castType) {
        out << (e.kind == ExprKind::TypedLiteral ? ",\"literalType\":"
                : e.kind == ExprKind::TypeAnnotation ? ",\"annotationType\":"
                : e.kind == ExprKind::ArrayConstructor ? ",\"arrayType\":"
                : ((my && my->jsonValue) || (pg && pg->json) || (ss && ss->jsonClause)) ? ",\"returnType\":"
                : ",\"castType\":");
        dumpTypeSpec(out, c, *e.castType);
      }
      if (ext) {
        windowJson(out, ext->window);
        windowNullTreatmentJson(out, ext->windowNullTreatment);
        windowValuePositionJson(out, ext->windowValuePosition);
        windowSourceJson(out, ext->windowSource);
      }
      intervalJson(out, e.interval);
      if (ext) {
        withinGroupJson(out, ext->withinGroup);
        constructorJson(out, ext->jsonConstructor);
        if (ss) sqlServerJsonClauseJson(out, ss->jsonClause);
        if (dl) informixLocationJson(out, dl->informixLocation, [&](const auto &n) { out << json(n); });
        if (o) {
          oracleIteratorJson(out, c, e);
          oracleListAggJson(out, o->listAgg);
        }
        if (my) groupConcatJson(out, my->groupConcat);
        aggregateInputOrderJson(out, ext->aggregateInputOrder);
        if (ss) {
          sqlServerFullTextJson(out, ss->fullText.get());
          sqlServerTriggerTestJson(out, ss->triggerTest.get());
        }
        if (my) mySqlFullTextJson(out, my->fullText);
        if (pg) {
          postgresJsonPredicateJson(out, pg->jsonPredicate);
          postgresJsonCall(out, pg->json, [](const std::string &name) { return name; });
        }
        if (dk) {
          duckDbColumnsJson(out, dk->columns);
          lambdaJson(out, dk->lambda, dk->lambdaSymbol, [](const auto &name) { return name; });
        }
        if (my) mySqlJsonValueJson(out, my->jsonValue);
      }
      if (e.kind == ExprKind::Case)
        out << ",\"implicitCaseElse\":" << ((ext && ext->implicitCaseElse) ? "true" : "false");
      if (e.kind == ExprKind::Call)
        out << ",\"routineKind\":" << json(routineKindName(callKind(e, c.dialect)))
            << ",\"volatility\":" << json(volatilityName(callVolatility(e, c.dialect)))
            << ",\"routineResolved\":" << (e.routineResolved ? "true" : "false")
            << ",\"routineSchema\":" << json(ext ? ext->routineSchema : std::string{});
      if (o) {
        if (o->macroExpansion)
          out << ",\"oracleMacroExpansion\":"
              << json(*o->macroExpansion == OracleSqlMacroKind::Table ? "table" : "scalar");
        if (o->macroOperand) {
          out << ",\"oracleMacroOperand\":"
              << json(o->macroOperand->kind == OracleMacroOperandKind::Relation ? "relation" : "columnNames");
        }
      }
      out << ",\"type\":" << int(e.type) << ",\"sqlType\":" << e.sqlType << ",\"origin\":";
      range(out, e.origin);
      out << ",\"query\":" << e.query
          << ",\"distinct\":" << (e.distinct ? "true" : "false");
      if (ext && !ext->coalescedBindings.empty()) {
        out << ",\"coalescedBindings\":[";
        bool first = true;
        for (const auto &b : ext->coalescedBindings) {
          if (!first)
            out << ',';
          first = false;
          out << "{\"scope\":" << b.scope << ",\"table\":" << b.table
              << ",\"column\":" << b.column << '}';
        }
        out << ']';
      }
      if (e.clickHouseOrEmpty().scalar.scope)
        out << ",\"clickHouseScalar\":{\"scope\":" << e.clickHouseOrEmpty().scalar.scope
            << ",\"expression\":" << e.clickHouseOrEmpty().scalar.expression << '}';
      if (e.binding)
        out << ",\"binding\":{\"table\":" << e.binding->table
            << ",\"column\":" << e.binding->column
            << ",\"scope\":" << e.binding->scope << '}';
      if (e.extraOrEmpty().rowBinding)
        out << ",\"rowBinding\":{\"table\":" << e.extraOrEmpty().rowBinding->table << ",\"scope\":" << e.extraOrEmpty().rowBinding->scope << '}';
      out << '}';
    }
    out << ']';
    clickHouseScalarsJson(out, m.clickHouseScalars, [&](const auto &name) { out << json(name); });
    out << ",\"tableQuery\":" << int(m.tableQuery)
        << ",\"valuesQuery\":" << (m.valuesQuery ? "true" : "false")
        << ",\"sqlServerValueConstructor\":" << (m.sqlServerValueConstructor ? "true" : "false")
        << ",\"recursiveWith\":" << (m.recursiveWith ? "true" : "false") << ",\"ctes\":[";
    bool pc = false;
    for (const auto &cte : m.ctes) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":" << json(cte.name) << ",\"columns\":";
      strings(out, cte.columns);
      out << ",\"query\":" << cte.query
          << ",\"materialization\":" << int(cte.materialization);
      cteTraversalJson(out, cte, [&](const auto &entry) { out << json(entry); },
                       [&](const auto &keys) { strings(out, keys); });
      if (cte.definition) {
        out << ",\"arityKnown\":" << (cte.definition->arityKnown ? "true" : "false")
            << ",\"outputColumns\":[";
        for (std::size_t i = 0; i < cte.definition->columns.size(); ++i) {
          if (i) out << ',';
          out << json(cte.definition->columns[i].name);
        }
        out << ']';
      }
      out << '}';
    }
    out << "],\"projections\":[";
    pc = false;
    for (const auto &p : m.projections) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"expression\":" << p.expression
          << ",\"alias\":" << json(p.alias) << ",\"implicitAlias\":" << (p.implicitAlias?"true":"false");
      if (!p.trinoWildcardAliases.empty()) {
        out << ",\"trinoWildcardAliases\":";
        strings(out, p.trinoWildcardAliases);
      }
      if (p.compositeFields) {
        out << ",\"compositeWidthKnown\":" << (p.compositeFields->arityKnown ? "true" : "false")
            << ",\"expandedFields\":[";
        bool first = true;
        for (const auto &field : p.compositeFields->columns) {
          if (!first) out << ',';
          first = false;
          out << json(field.name);
        }
        out << ']';
      }
      if (p.sqlServerAssignment) sqlServerAssignmentJson(out, *p.sqlServerAssignment, p.expression);
      if (!p.excludedColumns.empty()) {
        out << ",\"excludedColumns\":[";
        for (std::size_t i = 0; i < p.excludedColumns.size(); ++i) {
          if (i) out << ',';
          const auto &name = p.excludedColumns[i].name;
          if (name.size() == 1) out << json(name.front());
          else strings(out, name);
        }
        out << ']';
      }
      if (!p.replacements.empty()) {
        out << ",\"replacements\":[";
        bool first = true;
        for (const auto &replacement : p.replacements) {
          if (!first) out << ',';
          first = false;
          out << "{\"expression\":" << replacement.expression << ",\"target\":" << json(replacement.target)
              << ",\"targetRange\":";
          range(out, replacement.targetOrigin);
          out << '}';
        }
        out << ']';
      }
      if (!p.renames.empty()) {
        out << ",\"renames\":[";
        bool first = true;
        for (const auto &rename : p.renames) {
          if (!first) out << ',';
          first = false;
          out << "{\"source\":";
          strings(out, rename.source);
          out << ",\"target\":" << json(rename.target) << ",\"range\":";
          range(out, rename.origin);
          out << '}';
        }
        out << ']';
      }
      out << '}';
    }
    out << "],\"tables\":[";
    pc = false;
    for (const auto &t : m.tables) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":";
      strings(out, t.name);
      couchbaseSourceJson(out, t.couchbaseSource, [&](const auto &name) { out << json(name); });
      drillFileReadJson(out, c, t.drillFileRead);
      if (t.xuguSubpartition) out << ",\"xuguSubpartition\":true";
      if (!t.iotDbWildcards.empty()) {
        out << ",\"iotDbWildcards\":";
        numbers(out, t.iotDbWildcards);
      }
      out << ",\"columnAliases\":";
      strings(out, t.columnAliases);
      out << ",\"alias\":" << json(t.alias) << ",\"join\":" << int(t.join)
          << ",\"on\":" << t.condition << ",\"query\":" << t.query
          << ",\"workingTableOf\":" << t.workingTableOf
          << ",\"inheritance\":" << int(t.inheritance)
          << ",\"pseudo\":" << (t.pseudo ? "true" : "false");
      oracleDatabaseLinkReferenceJson(out, t.oracleDatabaseLink);
      informixLocationJson(out, t.informixLocation, [&](const auto &n) { out << json(n); });
      if (t.mysqlDual) out << ",\"mysqlDual\":true";
      if (t.sqlServerTableVariable) out << ",\"tableVariable\":true";
      if (t.sqlServerTriggerRowset) out << ",\"triggerRowset\":true";
      if (t.oracleSynonym != OracleSynonymResolution::None)
        out << ",\"oracleSynonymResolution\":" << int(t.oracleSynonym);
      if (t.definition && (t.oracleSynonym == OracleSynonymResolution::Resolved ||
                           t.oracleSynonym == OracleSynonymResolution::Provisional)) {
        out << ",\"synonymTarget\":{\"database\":" << json(t.definition->database)
            << ",\"schema\":" << json(t.definition->schema)
            << ",\"name\":" << json(t.definition->name)
            << ",\"provisional\":" << (t.oracleSynonym == OracleSynonymResolution::Provisional ? "true" : "false")
            << "}";
      }
      if (t.rowVersion) out << ",\"rowVersion\":" << json(*t.rowVersion == DmlRowVersion::Old ? "old" : "new");
      samplingJson(out,t.sampling);
      if (!t.partitionSelection.empty()) {
        out << ",\"partitionSelection\":";
        strings(out, t.partitionSelection);
      }
      indexHintsJson(out, t.indexHints, [&](const auto &entries) { strings(out, entries); });
      cockroachHintsJson(out, t.cockroachHints, [&](const auto &entry) { out << json(entry); });
      sqlServerHintsJson(out, t.sqlServerHints, [&](const auto &entry) { out << json(entry); },
                         [&](const auto &entries) { strings(out, entries); });
      clickHouseSamplingJson(out, t.clickHouseSampling);
      clickHouseMergeJson(out, t.clickHouseMerge);
      if (t.finalRead) out << ",\"finalRead\":true";
      rowMatchJson(out,t.rowMatch,[&](const auto &field) { out << json(field); });
      if (t.postgresFunction==PostgresRowFunction::Unnest) out << ",\"unnestFunction\":true";
      if (t.postgresFunction==PostgresRowFunction::GenerateSeries) out << ",\"postgresFunction\":\"generate_series\"";
      if (t.ordinalityColumn)
        out << (t.postgresFunction==PostgresRowFunction::Unnest?",\"unnestOrdinality\":":",\"ordinalityColumn\":")
            << json(*t.ordinalityColumn);
      jsonTableJson(out, c, t.jsonTable, [&](const auto &n) { out << json(n); });
      postgresJsonTableJson(out, c, t.postgresJsonTable, [](const std::string &n) { return n; });
      h2RowFunctionJson(out, c, t.h2RowFunction, [](const std::string &name) { return name; });
      if (t.snowflakeFlatten) snowflakeFlattenJson(out, t.snowflakeFlatten->syntax);
      sqliteJsonWalkJson(out, t.sqliteJsonWalk);
      questDbTimestampOverrideJson(out, t.questDbTimestampOverride, [](const auto &column) -> const auto & { return column; });
      spannerChangeReadJson(out, t.spannerChangeRead);
      if (t.oracleRowSource) oracleRowSourceJson(out, t.oracleRowSource->syntax);
      if (t.trinoUnnest) trinoUnnestJson(out, t.trinoUnnest->syntax);
      if (t.googleSqlUnnest)
        googleSqlUnnestJson(out, t.googleSqlUnnest->syntax, [&](const auto &name) { out << json(name); });
      if (t.redshiftSuperSource)
        redshiftSuperSourceJson(out, t.redshiftSuperSource->syntax, [&](const auto &name) { out << json(name); },
                                &t.redshiftSuperSource->argumentTables);
      if (t.sparkGenerator)
        sparkGeneratorJson(out, t.sparkGenerator->syntax, [&](const auto &name) { strings(out, name); });
      if (t.firebirdProcedure) firebirdProcedureSourceJson(out, *t.firebirdProcedure);
      if (t.derbyTableFunction) out << ",\"derbyTableFunction\":" << t.derbyTableFunction;
      oracleFlashbackJson(out, t.oracleFlashback);
      netezzaTimeTravelJson(out, t.netezzaTimeTravel);
      snowflakeTimeTravelJson(out, t.snowflakeTimeTravel);
      hsqlDbHistoryJson(out, t.hsqlDbHistory);
      ydbIndexViewJson(out, t.ydbIndexView, [](const auto &name) -> const auto & { return name; });
      tiDbSnapshotJson(out, t.tiDbSnapshot);
      doltRevisionJson(out, t.doltRevision);
      postgresTableFunctionJson(out, c, t.postgresTableFunction, [&](const auto &n) { out << json(n); });
      sqlServerTableFunctionJson(out, c, t.sqlServerFunction, [&](const auto &n) { out << json(n); });
      pivotJson(out, t.pivot, [&](const auto &n) { out << json(n); },
                [&](const auto &n) { strings(out, n); });
      unpivotJson(out,t.unpivot,[&](const auto &n) { out << json(n); });
      out << '}';
    }
    out << "],\"scope\":{\"parent\":";
    if (m.scope.parent)
      out << *m.scope.parent;
    else
      out << "null";
    if (m.scope.parentTables) {
      out << ",\"parentTables\":";
      numbers(out, *m.scope.parentTables);
    }
    out << ",\"tables\":[";
    pc = false;
    for (const auto &symbol : m.scope.tables) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":" << json(symbol.name) << ",\"table\":" << symbol.table
          << '}';
    }
    out << "]},\"prewhere\":" << m.prewhere << ",\"where\":" << m.where
        << ",\"qualify\":" << m.qualify;
    if (m.systemTime) out << ",\"systemTime\":" << m.systemTime;
    fabricWarehouseSnapshotJson(out, m.fabricWarehouseSnapshot);
    if (m.fabricWarehouseFromFirst) out << ",\"fromFirst\":true";
    if (m.fabricWarehouseOrderAll)
      out << ",\"orderByAll\":\"" << (m.fabricWarehouseOrderAll->descending == true ? "DESC" : "ASC") << '"';
    if (m.groupByAll) out << ",\"groupByAll\":true";
    if (m.oracleGroupingKeysResolved) out << ",\"oracleGroupingKeysResolved\":true";
    if (m.context.oracleGroupByPositionEnabled) out << ",\"oracleGroupByPositionEnabled\":true";
    if (const auto &super = m.context.redshiftSuperSettings) {
      out << ",\"redshiftSuperSettings\":{\"caseSensitiveAttributes\":" << (super->caseSensitiveAttributes ? "true" : "false")
          << ",\"caseSensitiveIdentifiers\":" << (super->caseSensitiveIdentifiers ? "true" : "false")
          << ",\"nullOnNavigationError\":" << (super->nullOnNavigationError ? "true" : "false")
          << ",\"nullOnCastError\":" << (super->nullOnCastError ? "true" : "false")
          << ",\"nullOnParseError\":" << (super->nullOnParseError ? "true" : "false") << '}';
    }
    if (c.options.extension == SqlExtension::IvorySql)
      out << ",\"effectiveIvorySqlMode\":" <<
          json(m.context.ivorySqlMode == IvorySqlMode::Oracle ? "oracle" : "pg");
    if (m.context.polarSkipPartitionValidation)
      out << ",\"effectivePolarSkipPartitionValidation\":" << (*m.context.polarSkipPartitionValidation ? "true" : "false");
    if (m.groupQuantifier)
      out << ",\"groupQuantifier\":" << json(m.groupQuantifier->value == GroupingQuantifier::All ? "all" : "distinct")
          << ",\"groupingSetMultiplicityResolved\":" << (m.groupingSetMultiplicityResolved ? "true" : "false");
    limitByJson(out, m.limitBy);
    if (m.verticaProjectionSegmentation) out << ",\"verticaProjectionSegmentation\":" << m.verticaProjectionSegmentation;
    cqlOptionsJson(out, m);
    if (m.accessDistinctRow) out << ",\"accessDistinctRow\":true";
    if (m.irisDistinctBy) { out << ",\"irisDistinctBy\":"; range(out, *m.irisDistinctBy); }
    if (m.irisNoLock) { out << ",\"irisNoLock\":"; range(out, *m.irisNoLock); }
    questDbQueryJson(out, m.questDbLatest, m.questDbSample);
    tdengineWindowJson(out, m.tdengineWindow);
    manticoreOptionsJson(out, m.manticoreOptions, [&](const auto &name) { out << json(name); });
    iotDbTreeJson(out, m.iotDbRead, m.iotDbAlignedWrite, m.iotDbCommand,
                  [&](const auto &path) { strings(out, path); });
    rowLocksJson(out, m.rowLocks, [&](const auto &target) { strings(out, target); });
    if (m.spannerViewReferences) {
      out << ",\"spannerViewReferences\":[";
      bool comma = false;
      for (const auto &ref : *m.spannerViewReferences) {
        if (comma) out << ',';
        comma = true;
        out << "{\"database\":" << json(ref.database) << ",\"schema\":" << json(ref.schema)
            << ",\"relation\":" << json(ref.relation) << ",\"columns\":";
        strings(out, ref.columns);
        out << ",\"projectedColumns\":";
        strings(out, ref.projectedColumns);
        out << ",\"range\":";
        range(out, ref.origin);
        out << '}';
      }
      out << ']';
    }
    db2ReadJson(out, m.db2Read);
    db2BusinessPortionJson(out, m.db2BusinessPortion);
    derbyCursorJson(out, m.derbyCursor, [&](const auto &columns) { strings(out, columns); });
    sapAseIsolationJson(out, m.sapAseIsolation);
    db2IsolationJson(out, "db2SetIsolation", m.db2SetIsolation);
    db2LockTimeoutJson(out, m.db2SetLockTimeout);
    firebirdSessionJson(out, m.firebirdSession);
    if (m.context.firebirdDecFloat.rounding)
      out << ",\"firebirdDecFloatRounding\":" << json(firebirdDecFloatRoundingName(*m.context.firebirdDecFloat.rounding));
    if (m.context.firebirdDecFloat.traps) {
      out << ",\"firebirdDecFloatTraps\":";
      firebirdTrapsJson(out, *m.context.firebirdDecFloat.traps);
    }
    if (m.context.firebirdTimeZone)
      out << ",\"firebirdTimeZone\":" << json(*m.context.firebirdTimeZone);
    db2IsolationJson(out, "db2WriteIsolation", m.db2WriteIsolation);
    if (m.context.db2SessionIsolation)
      out << ",\"db2SessionIsolation\":" << json(db2IsolationName(*m.context.db2SessionIsolation));
    if (m.context.db2LockTimeoutSeconds)
      out << ",\"db2LockTimeoutSeconds\":" << *m.context.db2LockTimeoutSeconds;
    if (m.context.sqlServerAnsiNulls)
      out << ",\"sqlServerAnsiNulls\":" << (*m.context.sqlServerAnsiNulls ? "true" : "false");
    if (m.context.db2RoutinePath) {
      out << ",\"db2RoutinePath\":";
      strings(out, *m.context.db2RoutinePath);
    }
    if (m.context.trinoRoutinePath) {
      out << ",\"trinoRoutinePath\":[";
      for (std::size_t i = 0; i < m.context.trinoRoutinePath->size(); ++i) {
        if (i) out << ',';
        strings(out, m.context.trinoRoutinePath->at(i));
      }
      out << ']';
    }
    queryHintsJson(out, m.sqlServerQueryHints);
    sqlServerOutputJson(out, m.sqlServerOutput);
    hierarchyJson(out, m.hierarchy);
    exasolSkylineJson(out, m.exasolSkyline);
    teradataSampleJson(out, m.teradataSample);
    if (!m.distinctOn.empty()) {
      out << ",\"distinctOn\":";
      numbers(out, m.distinctOn);
    }
    out << ",\"groupBy\":";
    numbers(out, m.groupBy);
    out<<",\"groupingSets\":[";for(std::size_t i=0;i<m.groupingSets.size();++i){if(i)out<<',';numbers(out,m.groupingSets[i]);}out<<']';
    out << ",\"having\":" << m.having << ",\"orderBy\":";
    order(out, m.orderBy);
    sparkPartitioning(out, m.sparkPartitioning);
    if (m.googleSqlValueTable) {
      const auto &value = *m.googleSqlValueTable;
      googleSqlValueTableBegin(out, value.syntax);
      out << ",\"arityKnown\":" << (value.arityKnown ? "true" : "false")
          << ",\"rowType\":" << value.rowType << ",\"fields\":[";
      for (std::size_t i = 0; i < value.fields.size(); ++i) {
        if (i) out << ',';
        const auto &field = value.fields[i];
        out << "{\"name\":" << json(field.name) << ",\"expression\":" << field.expression << ",\"bindings\":[";
        for (std::size_t j = 0; j < field.bindings.size(); ++j) {
          if (j) out << ',';
          const auto &column = field.bindings[j];
          out << "{\"table\":" << column.table << ",\"column\":" << column.column << ",\"scope\":" << column.scope << '}';
        }
        out << "]}";
      }
      out << "]}";
    }
    interpolationJson(out, m.clickHouseInterpolation);
    out << ",\"namedWindows\":[";
    bool namedComma = false;
    for (const auto &w : m.namedWindows) {
      if (namedComma)
        out << ',';
      namedComma = true;
      out << "{\"name\":" << json(w.name) << ",\"keys\":";
      numbers(out, w.keys);
      windowSpecJson(out, w.specification);windowSourceJson(out,w.source);
      out << '}';
    }
    out << "],\"limit\":" << m.limit << ",\"offset\":" << m.offset
        << ",\"limitWithTies\":" << (m.limitWithTies ? "true" : "false")
        << ",\"limitUnit\":" << json(m.limitUnit == RowLimitUnit::Percent ? "percent" : "rows");
    if (m.rowNumberRange)
      out << ",\"rowNumberRange\":{\"first\":" << m.rowNumberRange->first
          << ",\"last\":" << m.rowNumberRange->last << '}';
    if (m.selectInto) {
      out << ",\"selectInto\":{\"mode\":" << int(m.selectInto->mode) << ",\"targets\":";
      numbers(out, m.selectInto->targets);
      if (!m.selectInto->fields.empty()) {
        out << ",\"fields\":[";
        for (std::size_t i = 0; i < m.selectInto->fields.size(); ++i) {
          const auto &field = m.selectInto->fields[i];
          if (i) out << ',';
          out << "{\"target\":" << field.target << ",\"path\":";
          strings(out, field.path);
          out << ",\"range\":";
          range(out, field.origin);
          out << '}';
        }
        out << ']';
      }
      if (m.selectInto->recordTarget) out << ",\"recordTarget\":true";
      if (m.selectInto->mariaDbRecordFieldWidth) out << ",\"mariaDbRecordFieldWidth\":true";
      out << '}';
    }
    out << '}';
  }
  out << "]}";
  return std::move(buffer.value);
}
} // namespace quesail::sql::compiler
