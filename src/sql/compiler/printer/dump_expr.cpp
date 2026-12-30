#include "dump_internal.hpp"
#include <cstdint>
#include <stdexcept>

namespace quesail::sql::compiler::dump_detail {
namespace {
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
void samplingJson(std::ostream &out,const Opt &sampling) {
  if (!sampling) return;
  out << ",\"sampling\":{\"method\":\"" << tableSamplingMethodName(sampling->method)
      << "\",\"percent\":" << tableSamplePercent(sampling->milliPercent);
  if (sampling->repeatable) out << ",\"repeatable\":" << *sampling->repeatable;
  out << '}';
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
template<class Opt, class ColumnName>
void questDbTimestampOverrideJson(std::ostream &out, const Opt &timestamp,
                                  ColumnName name) {
  if (!timestamp) return;
  out << ",\"questDbTimestampOverride\":{\"column\":" << json(name(timestamp->column)) << ",\"range\":";
  range(out, timestamp->origin);
  out << '}';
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
template <class Opt>
void windowSourceJsonImpl(std::ostream &out,const Opt &source) {
  if (!source) return;
  out << ",\"windowSource\":{\"reference\":" << json(source->reference)
      << ",\"bare\":" << (source->bare?"true":"false") << ",\"keys\":" << source->keys;
  windowSpecJson(out, source->specification);
  out << '}';
}
template<class Name, class PrintName>
void cockroachHintsJsonImpl(std::ostream &out, const std::shared_ptr<const BasicCockroachTableHints<Name>> &hints,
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
void indexHintsJsonImpl(std::ostream &out, const std::vector<BasicIndexHint<Name>> &hints, PrintNames printNames) {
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
void sqlServerHintsJsonImpl(std::ostream &out, const std::vector<BasicSqlServerTableHint<Name>> &hints,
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
template <class Opt>
void doltRevisionJsonImpl(std::ostream &out, const Opt &revision) {
  if (!revision) return;
  out << ",\"doltRevision\":{\"expression\":" << revision->expression
      << ",\"range\":[" << revision->origin.begin << ',' << revision->origin.end << ']';
  if (revision->ignoredOnCte) out << ",\"ignoredOnCte\":true";
  if (revision->explicitSystemTime) out << ",\"explicitSystemTime\":true";
  out << '}';
}
template<class Opt, class WriteName>
void couchbaseSourceJsonImpl(std::ostream &out, const Opt &source,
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
template <typename Reference>
void oracleDatabaseLinkReferenceJsonImpl(std::ostream &out, const Reference &link,
                                     const char *key = "oracleDatabaseLink") {
  if (!link) return;
  out << ',' << json(key) << ":{\"name\":" << json(link->name) << ",\"range\":";
  range(out, link->origin);
  out << '}';
}
template<class Name, class WriteName>
void informixLocationJsonImpl(std::ostream &out, const std::shared_ptr<const BasicInformixRelationLocation<Name>> &location,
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
} // namespace

void windowSourceJson(std::ostream &out, const WindowSource *source) {
  windowSourceJsonImpl(out, source);
}
void cockroachHintsJson(std::ostream &out, const BasicCockroachTableHints<std::string> *hints) {
  if (!hints) return;
  std::shared_ptr<const BasicCockroachTableHints<std::string>> wrap(hints, [](const BasicCockroachTableHints<std::string> *) {});
  cockroachHintsJsonImpl(out, wrap, [&](const auto &entry) { out << json(entry); });
}
void indexHintsJson(std::ostream &out, const std::vector<BasicIndexHint<std::string>> &hints) {
  indexHintsJsonImpl(out, hints, [&](const auto &entries) { strings(out, entries); });
}
void sqlServerHintsJson(std::ostream &out, const std::vector<BasicSqlServerTableHint<std::string>> &hints) {
  sqlServerHintsJsonImpl(out, hints, [&](const auto &entry) { out << json(entry); },
                         [&](const auto &entries) { strings(out, entries); });
}
void doltRevisionJson(std::ostream &out, const DoltTableRevision *revision) {
  doltRevisionJsonImpl(out, revision);
}
void couchbaseSourceJson(std::ostream &out, const BasicCouchbaseSource<std::string> *source) {
  couchbaseSourceJsonImpl(out, source, [&](const auto &name) { out << json(name); });
}
void oracleDatabaseLinkReferenceJson(std::ostream &out, const OracleDatabaseLinkReference *link, const char *key) {
  oracleDatabaseLinkReferenceJsonImpl(out, link, key);
}
void informixLocationJson(std::ostream &out, const BasicInformixRelationLocation<std::string> *location) {
  if (!location) return;
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> wrap(location, [](const BasicInformixRelationLocation<std::string> *) {});
  informixLocationJsonImpl(out, wrap, [&](const auto &n) { out << json(n); });
}

void dumpModelExpressionsJson(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  out << ",\"expressions\":[";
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
        oracleDatabaseLinkReferenceJson(out, o->routineLink.get());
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
        windowSourceJson(out, ext->windowSource ? &*ext->windowSource : nullptr);
      }
      intervalJson(out, e.interval);
      if (ext) {
        withinGroupJson(out, ext->withinGroup);
        constructorJson(out, ext->jsonConstructor);
        if (ss) sqlServerJsonClauseJson(out, ss->jsonClause);
        if (dl) informixLocationJson(out, dl->informixLocation.get());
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
}
void dumpModelTablesJson(std::ostream &out, const Compilation &c, const ModelStatement &m) {
  out << ",\"tables\":[";
  bool pc = false;
    for (const auto &t : m.tables) {
      if (pc)
        out << ',';
      pc = true;
      out << "{\"name\":";
      strings(out, t.name);
      couchbaseSourceJson(out, t.couchbaseSource ? &*t.couchbaseSource : nullptr);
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
      oracleDatabaseLinkReferenceJson(out, t.oracleDatabaseLink ? &*t.oracleDatabaseLink : nullptr);
      informixLocationJson(out, t.informixLocation.get());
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
      indexHintsJson(out, t.indexHints);
      cockroachHintsJson(out, t.cockroachHints.get());
      sqlServerHintsJson(out, t.sqlServerHints);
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
      doltRevisionJson(out, t.doltRevision ? &*t.doltRevision : nullptr);
      postgresTableFunctionJson(out, c, t.postgresTableFunction, [&](const auto &n) { out << json(n); });
      sqlServerTableFunctionJson(out, c, t.sqlServerFunction, [&](const auto &n) { out << json(n); });
      pivotJson(out, t.pivot, [&](const auto &n) { out << json(n); },
                [&](const auto &n) { strings(out, n); });
      unpivotJson(out,t.unpivot,[&](const auto &n) { out << json(n); });
      out << '}';
    }
  out << ']';
}
} // namespace quesail::sql::compiler::dump_detail
