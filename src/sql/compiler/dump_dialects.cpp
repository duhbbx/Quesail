#include "dump_internal.hpp"

namespace quesail::sql::compiler::dump_detail {

void windowSpecJson(std::ostream &out, const WindowSpec &spec) {
  out << ",\"window\":{\"partitions\":" << spec.partitions
      << ",\"ordering\":[";
  for (std::size_t i = 0; i < spec.ordering.size(); ++i) {
    if (i)
      out << ',';
    const auto &item = spec.ordering[i];
    out << "{\"descending\":" << (item.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (item.explicitAscending?"true":"false")
        << ",\"nulls\":" << json(item.nulls) << '}';
  }
  out << "],\"frameUnit\":" << json(spec.frameUnit)
      << ",\"between\":" << (spec.between ? "true" : "false")
      << ",\"start\":" << int(spec.start) << ",\"end\":" << int(spec.end)
      << ",\"exclusion\":" << json(windowExclusionName(spec.exclusion))
      << '}';
}

void withinGroupJson(std::ostream &out,const std::shared_ptr<const WindowOrdering> &order) {
  if (!order) return;
  out << ",\"withinGroup\":{\"descending\":" << (order->descending?"true":"false")
      << ",\"nulls\":" << json(order->nulls) << '}';
}

void postgresJsonPredicateJson(std::ostream &out, const std::optional<PostgresJsonPredicate> &predicate) {
  if (!predicate) return;
  constexpr auto keys = std::array{"default", "withUnique", "withoutUnique"};
  const auto kind = postgresJsonPredicateKindName(predicate->kind);
  out << ",\"postgresJsonPredicate\":{\"kind\":" << json(kind.empty() ? "default" : kind)
      << ",\"keys\":" << json(keys.at(std::size_t(predicate->keys)))
      << ",\"negated\":" << (predicate->negated ? "true" : "false") << '}';
}

void sqlServerTriggerTestJson(std::ostream &out, const SqlServerTriggerTest *test) {
  if (!test) return;
  out << ",\"sqlServerTriggerTest\":{\"kind\":" << (test->column ? "\"UPDATE\"" : "\"COLUMNS_UPDATED\"");
  if (test->column) {
    out << ",\"column\":" << json(*test->column) << ",\"range\":[" << test->columnOrigin.begin
        << ',' << test->columnOrigin.end << ']';
    if (test->subjectColumn) out << ",\"subjectColumn\":" << *test->subjectColumn;
  }
  out << '}';
}

void sqlServerFullTextJson(std::ostream &out, const SqlServerFullTextPredicate *predicate) {
  if (!predicate) return;
  using Target = SqlServerFullTextTarget;
  const char *target = "column";
  switch (predicate->target) {
  case Target::Column: break;
  case Target::Columns: target = "columns"; break;
  case Target::AllColumns: target = "allColumns"; break;
  case Target::Property: target = "property"; break;
  }
  out << ",\"sqlServerFullText\":{\"target\":" << json(target);
  if (predicate->property) {
    const auto &property = *predicate->property;
    out << ",\"property\":" << json(property.name)
        << ",\"unicodeProperty\":" << (property.unicodeString ? "true" : "false")
        << ",\"propertyRange\":[" << property.origin.begin << ',' << property.origin.end << ']';
  }
  out << '}';
}

void mySqlFullTextJson(std::ostream &out, std::optional<MySqlFullTextMode> mode) {
  if (!mode) return;
  const auto name = mySqlFullTextModeName(*mode);
  out << ",\"mySqlFullText\":{\"mode\":" << json(name.empty() ? "DEFAULT" : name) << '}';
}

void aggregateInputOrderJson(std::ostream &out,
                                const std::shared_ptr<const AggregateInputOrder> &aggregate) {
  if (!aggregate) return;
  out << (aggregate->placement == AggregateOrderPlacement::WithinGroup
              ? ",\"withinGroupOrder\":{\"arguments\":"
              : ",\"postgresAggregateOrder\":{\"arguments\":") << aggregate->arguments
      << ",\"ordering\":[";
  for (std::size_t i = 0; i < aggregate->ordering.size(); ++i) {
    if (i) out << ',';
    const auto &key = aggregate->ordering[i];
    out << "{\"descending\":" << (key.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (key.explicitAscending ? "true" : "false")
        << ",\"nulls\":\"" << key.nulls << "\"}";
  }
  out << "]}";
}

void oracleListAggJson(std::ostream &out, const std::shared_ptr<const OracleListAgg> &list) {
  if (!list) return;
  static constexpr const char *overflow[] = {"default", "error", "truncate"};
  static constexpr const char *count[] = {"default", "withCount", "withoutCount"};
  out << ",\"oracleListAgg\":{\"arguments\":" << list->arguments
      << ",\"overflow\":" << json(overflow[static_cast<std::size_t>(list->overflow)])
      << ",\"count\":" << json(count[static_cast<std::size_t>(list->count)])
      << ",\"indicator\":" << (list->indicator ? "true" : "false") << ",\"ordering\":[";
  bool comma = false;
  for (const auto &order : list->ordering) {
    if (comma) out << ',';
    comma = true;
    out << "{\"descending\":" << (order.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (order.explicitAscending ? "true" : "false")
        << ",\"nulls\":" << json(order.nulls) << '}';
  }
  out << "]}";
}

void groupConcatJson(std::ostream &out, const std::shared_ptr<const MySqlGroupConcat> &aggregate) {
  if (!aggregate) return;
  static constexpr const char *separators[] = {"default", "text", "hexadecimal"};
  static constexpr const char *limits[] = {"none", "count", "countOffset", "offsetCount"};
  out << (aggregate->jsonArray ? ",\"mariaDbJsonArrayAgg\":{" : ",\"mysqlGroupConcat\":{")
      << "\"arguments\":" << aggregate->arguments;
  if (!aggregate->jsonArray)
    out << ",\"separator\":" << json(separators[static_cast<std::size_t>(aggregate->separator)]);
  out << ",\"limit\":" << json(limits[static_cast<std::size_t>(aggregate->limit)]);
  if (aggregate->separator == GroupConcatSeparator::Hexadecimal)
    out << ",\"hexSeparator\":" << json(aggregate->hexSeparator);
  out << ",\"ordering\":[";
  for (std::size_t i = 0; i < aggregate->ordering.size(); ++i) {
    if (i) out << ',';
    const auto &order = aggregate->ordering[i];
    out << "{\"descending\":" << (order.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (order.explicitAscending ? "true" : "false")
        << ",\"parenthesizedLiteral\":" << (order.parenthesizedLiteral ? "true" : "false") << '}';
  }
  out << "]}";
}

void mySqlJsonValueJson(std::ostream &out, const std::shared_ptr<const MySqlJsonValueSpec> &syntax) {
  if (!syntax) return;
  const auto label = [](JsonValueResponse mode) {
    switch (mode) {
    case JsonValueResponse::Unspecified: return "unspecified";
    case JsonValueResponse::Null: return "null";
    case JsonValueResponse::Error: return "error";
    case JsonValueResponse::Default: return "default";
    }
    return "unknown";
  };
  out << ",\"mySqlJsonValue\":{\"onEmpty\":" << json(label(syntax->onEmpty))
      << ",\"onError\":" << json(label(syntax->onError))
      << ",\"characterSet\":" << json(syntax->characterSet)
      << ",\"pathIntroducer\":" << json(syntax->pathIntroducer) << '}';
}

void sqlServerJsonClauseJson(std::ostream &out, const std::shared_ptr<const SqlServerJsonClause> &constraint) {
  if (!constraint) return;
  out << ",\"sqlServerJsonClause\":{\"kind\":" << json(constraint->keyword()) << ",\"range\":";
  range(out, constraint->origin);
  out << '}';
}

void intervalJson(std::ostream &out,const std::shared_ptr<const IntervalSpec> &spec) {
  if(!spec)return;
  out<<",\"interval\":{\"leading\":"<<json(intervalFieldName(spec->leading))
     <<",\"trailing\":"<<json(intervalFieldName(spec->trailing))
     <<",\"mysqlUnit\":"<<json(intervalUnitName(spec->mysqlUnit))
     <<",\"prefixPrecision\":"<<(spec->prefixPrecision?"true":"false");
  if(spec->leadingPrecision)out<<",\"leadingPrecision\":"<<*spec->leadingPrecision;
  if(spec->fractionalPrecision)out<<",\"fractionalPrecision\":"<<*spec->fractionalPrecision;
  out<<'}';
}

const char *kind(ExprKind k, std::string_view value) {
  switch (k) {
  case ExprKind::Name:
    return "name";
  case ExprKind::Number:
    return "number";
  case ExprKind::String:
    return "string";
  case ExprKind::TypedLiteral:
    return "typedLiteral";
  case ExprKind::Interval:return "interval";
  case ExprKind::Extract:return "extract";
  case ExprKind::Null:
    return "null";
  case ExprKind::Boolean:
    return "boolean";
  case ExprKind::Variable:
    return "variable";
  case ExprKind::MySqlUserVariableAssignment:
    return "mysqlUserVariableAssignment";
  case ExprKind::Parameter:
    return "parameter";
  case ExprKind::Star:
    return "star";
  case ExprKind::Unary:
    return "unary";
  case ExprKind::HierarchyValue:
    return "hierarchyValue";
  case ExprKind::OracleCursorAttribute:
    return "oracleCursorAttribute";
  case ExprKind::OracleExceptionStatus:
    return "oracleExceptionStatus";
  case ExprKind::MariaDbTriggerPredicate:
    return "mariaDbTriggerPredicate";
  case ExprKind::OracleRecordField:
    return "oracleRecordField";
  case ExprKind::OracleNestedCollectionElement:
    return "oracleNestedCollectionElement";
  case ExprKind::OracleReturningColumn:
    return "oracleReturningColumn";
  case ExprKind::OracleRemoteCall:
    return "oracleRemoteCall";
  case ExprKind::OracleSequenceValue:
    return "oracleSequenceValue";
  case ExprKind::SequenceValue:
    return "sequenceValue";
  case ExprKind::PostgresMultiUnnest:
    return "postgresMultiUnnest";
  case ExprKind::PostgresSubstring:
    return "postgresSubstring";
  case ExprKind::SqlTrim:
    return "trim";
  case ExprKind::Binary:
    return "binary";
  case ExprKind::LikeEscape:
    return "likeEscape";
  case ExprKind::Call:
    return "call";
  case ExprKind::NamedArgument:
    return "namedArgument";
  case ExprKind::OracleAssociativeChoice:
    return "oracleAssociativeChoice";
  case ExprKind::OracleAssociativeIterator:
    return "oracleAssociativeIterator";
  case ExprKind::OracleIteratorQuery:
    return "oracleIteratorQuery";
  case ExprKind::OracleIteratorDynamicQuery:
    return "oracleIteratorDynamicQuery";
  case ExprKind::OracleIteratorCursor:
    return "oracleIteratorCursor";
  case ExprKind::OutputArgument:
    return "outputArgument";
  case ExprKind::BinaryLiteral:
    return "binaryLiteral";
  case ExprKind::Window:
    return "window";
  case ExprKind::AggregateFilter:
    return "aggregateFilter";
  case ExprKind::Collate:
    return "collate";
  case ExprKind::AtTimeZone:
    return "atTimeZone";
  case ExprKind::TypeAnnotation:
    return "typeAnnotation";
  case ExprKind::Cast:
    return "cast";
  case ExprKind::Convert:
    return "convert";
  case ExprKind::HsqlDbPeriodPredicate:
    return "hsqldb-period-predicate";
  case ExprKind::HsqlDbRowOverlaps:
    return "hsqldb-row-overlaps";
  case ExprKind::Between:
    return "between";
  case ExprKind::In:
    return "in";
  case ExprKind::IsNull:
    return "isNull";
  case ExprKind::PostgresJsonPredicate:
    return "postgresJsonPredicate";
  case ExprKind::TruthTest:
    return "truthTest";
  case ExprKind::VitessOffset:
    return "vitessOffset";
  case ExprKind::DatePart:
    return "datePart";
  case ExprKind::SqlServerPartitionValue:
    return "sqlServerPartitionValue";
  case ExprKind::VitessSequenceValue:
    return "vitessSequenceValue";
  case ExprKind::Db2iRelativeRecordNumber:
    return "db2iRelativeRecordNumber";
  case ExprKind::CouchbaseMissing:
    return "couchbaseMissing";
  case ExprKind::CouchbaseObject:
    return "couchbaseObject";
  case ExprKind::TrinoRowWildcard: return "trino-row-wildcard";
  case ExprKind::TrinoRelationOrRowWildcard: return "trino-relation-or-row-wildcard";
  case ExprKind::TrinoRowField:
    return "trino-row-field";
  case ExprKind::CouchbaseField:
    return "couchbaseField";
  case ExprKind::CouchbaseSlice:
    return "couchbaseSlice";
  case ExprKind::CouchbasePresenceTest:
    return "couchbasePresenceTest";
  case ExprKind::Case:
    return "case";
  case ExprKind::Subquery:
    return "subquery";
  case ExprKind::Exists:
    return "exists";
  case ExprKind::Default:
    return "default";
  case ExprKind::Row:
    return "row";
  case ExprKind::DuckDbLambda:
    return value == "->" ? "ClickHouseLambda" : "DuckDbLambda";
  case ExprKind::CubridCollection:
    return "cubridCollection";
  case ExprKind::CubridCollectionPredicate:
    return "cubridCollectionPredicate";
  case ExprKind::CrateObject:
    return "crateObject";
  case ExprKind::ArrayConstructor:
    return "arrayConstructor";
  case ExprKind::Subscript:
    return "subscript";
  case ExprKind::PostgresCompositeField:
    return "composite-field";
  case ExprKind::PostgresCompositeWildcard:
    return "composite-wildcard";
  case ExprKind::SqlServerTypeMethod:
    return "sqlserver-type-method";
  case ExprKind::Db2OrderOf: return "db2OrderOf";
  case ExprKind::ClickHouseMap: return "clickHouseMap";
  case ExprKind::ClickHouseMapFromArrays: return "clickHouseMapFromArrays";
  case ExprKind::ClickHouseMapProjection: return "clickHouseMapProjection";
  case ExprKind::ClickHouseArrayElementOrNull: return "clickHouseArrayElementOrNull";
  case ExprKind::ClickHouseTupleElement: return "clickHouseTupleElement";
  case ExprKind::Db2SpecialRegister: return "db2SpecialRegister";
  case ExprKind::MergeAction:
    return "mergeAction";
  case ExprKind::Quantified:
    return "quantified";
  case ExprKind::Error:
    return "error";
  }
  return "unknown";
}

void olapNamespaceJson(std::ostream &out, const OlapNamespace &command) {
  const char *action = "useDatabase";
  switch (command.kind) {
  case OlapNamespaceKind::UseDatabase: break;
  case OlapNamespaceKind::UseCatalog: action = "useCatalog"; break;
  case OlapNamespaceKind::SetCatalog: action = "setCatalog"; break;
  case OlapNamespaceKind::SwitchCatalog: action = "switchCatalog"; break;
  }
  out << ",\"olapNamespace\":{\"action\":" << json(action) << ",\"range\":";
  range(out, command.origin);
  if (command.catalog) {
    out << ",\"catalog\":" << json(*command.catalog) << ",\"catalogRange\":";
    range(out, command.catalogRange);
    if (command.catalogLiteral) out << ",\"catalogLiteral\":true";
  }
  out << '}';
}

void clickHouseMergeJson(std::ostream &out, const std::optional<ClickHouseMergeSource> &merge) {
  if (!merge) return;
  out << ",\"clickHouseMerge\":{\"tablePattern\":" << merge->tablePattern;
  if (merge->database) out << ",\"database\":" << merge->database;
  out << ",\"range\":";
  range(out, merge->origin);
  out << '}';
}

const char *clickHouseSettingKind(ClickHouseSettings::Kind kind) {
  using Kind = ClickHouseSettings::Kind;
  constexpr const char *names[]{"number", "string", "boolean", "null", "default", "identifier",
                                "array", "tuple", "map", "mapConstructor", "substitution", "parameterType"};
  static_assert(sizeof(names) / sizeof(names[0]) == static_cast<std::size_t>(Kind::ParameterType) + 1);
  return names[static_cast<std::size_t>(kind)];
}

void clickHouseChildrenJson(std::ostream &out, const std::vector<ClickHouseSettings::Value> &values) {
  if (values.empty()) return;
  out << ",\"children\":[";
  bool first = true;
  for (const auto &value : values) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(clickHouseSettingKind(value.kind)) << ",\"range\":";
    range(out, value.origin);
    if (value.kind == ClickHouseSettings::Kind::ParameterType) {
      out << ",\"type\":" << json(value.text);
      if (!value.fieldName.empty()) {
        out << ",\"field\":" << json(value.fieldName) << ",\"fieldRange\":";
        range(out, value.fieldRange);
      }
    }
    clickHouseChildrenJson(out, value.children);
    out << '}';
  }
  out << ']';
}

void clickHouseSettingsJson(std::ostream &out, const std::shared_ptr<const ClickHouseSettings> &settings) {
  if (!settings) return;
  out << ",\"clickHouseSettings\":{\"range\":";
  range(out, settings->origin);
  out << ",\"entries\":[";
  using Kind = ClickHouseSettings::Kind;
  bool comma = false;
  for (const auto &entry : settings->entries) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(entry.name);
    if (entry.queryParameter) out << ",\"queryParameter\":true";
    else if (!settings->standalone || entry.kind != Kind::String) out << ",\"value\":" << json(entry.value);
    clickHouseChildrenJson(out, entry.children);
    out << ",\"kind\":" << json(clickHouseSettingKind(entry.kind)) << ",\"nameRange\":";
    range(out, entry.nameRange);
    out << ",\"valueRange\":";
    range(out, entry.valueRange);
    out << '}';
  }
  out << "]}";
}

void clickHouseSubstitutionJson(std::ostream &out, const std::shared_ptr<const ClickHouseSubstitution> &parameter) {
  if (!parameter) return;
  out << ",\"clickHouseSubstitution\":{\"name\":" << json(parameter->name) << ",\"nameRange\":";
  range(out, parameter->nameRange);
  out << ",\"type\":" << json(parameter->type.text) << ",\"typeRange\":";
  range(out, parameter->type.origin);
  clickHouseChildrenJson(out, parameter->type.children);
  out << '}';
}

void clickHouseOutputJson(std::ostream &out, const std::shared_ptr<const ClickHouseOutput> &output) {
  if (!output) return;
  out << ",\"clickHouseOutput\":{\"format\":" << json(output->format) << ",\"range\":";
  range(out, output->origin);
  out << ",\"formatRange\":";
  range(out, output->formatRange);
  clickHouseSettingsJson(out, output->settings);
  out << '}';
}

void clickHouseJoinJson(std::ostream &out, const std::optional<ClickHouseJoinModifiers> &join) {
  if (!join) return;
  constexpr const char *names[]{"default", "any", "all"};
  out << ",\"clickHouseJoin\":{\"global\":" << (join->global ? "true" : "false")
      << ",\"strictness\":" << json(names[static_cast<std::size_t>(join->strictness)])
      << ",\"range\":";
  range(out, join->origin);
  out << '}';
}

void firebirdTrapsJson(std::ostream &out, FirebirdDecFloatTraps traps) {
  out << '[';
  bool comma = false;
  for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i) {
    if (!(traps.mask & firebirdDecFloatTrapBit(i))) continue;
    if (comma) out << ',';
    out << json(firebirdDecFloatTrapNames[i]);
    comma = true;
  }
  out << ']';
}

void firebirdLiteralCharsetJson(std::ostream &out, const std::shared_ptr<const FirebirdLiteralCharset> &charset) {
  if (!charset) return;
  out << ",\"firebirdLiteralCharset\":{\"name\":" << json(charset->name) << ",\"range\":";
  range(out, charset->origin);
  out << '}';
}

void queryHintsJson(std::ostream &out, const std::vector<SqlServerQueryHint> &hints) {
  if (hints.empty()) return;
  out << ",\"sqlServerQueryHints\":[";
  bool comma = false;
  for (const auto &hint : hints) {
    if (comma) out << ',';
    comma = true;
    const auto *spec = sqlServerHintSpec(hint.kind);
    out << "{\"kind\":" << json(spec ? spec->spelling : "unknown") << ",\"range\":";
    range(out, hint.origin);
    if (hint.argument) out << ",\"argument\":" << *hint.argument;
    if (!hint.names.empty()) {
      out << ",\"names\":[";
      for (std::size_t i = 0; i < hint.names.size(); ++i) {
        if (i) out << ',';
        out << json(hint.names[i]);
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
}

void teradataSampleJson(std::ostream &out, const std::shared_ptr<const TeradataSample> &sample) {
  if (!sample) return;
  out << ",\"teradataSample\":{\"withReplacement\":" << (sample->withReplacement ? "true" : "false")
      << ",\"randomizedAllocation\":" << (sample->randomizedAllocation ? "true" : "false")
      << ",\"stratified\":" << (sample->stratified ? "true" : "false") << ",\"range\":";
  range(out, sample->origin);
  out << ",\"groups\":[";
  for (std::size_t i = 0; i < sample->groups.size(); ++i) {
    if (i) out << ',';
    const auto &group = sample->groups[i];
    out << "{\"predicate\":" << group.predicate << ",\"kind\":"
        << json(group.kind == TeradataSampleAmountKind::Count ? "count" : "fraction") << ",\"range\":";
    range(out, group.origin);
    out << ",\"amounts\":[";
    for (std::size_t j = 0; j < group.amounts.size(); ++j) {
      if (j) out << ',';
      const auto &amount = group.amounts[j];
      out << "{\"value\":" << json(amount.spelling) << ",\"range\":";
      range(out, amount.origin);
      out << '}';
    }
    out << "]}";
  }
  out << "]}";
}

void exasolSkylineJson(std::ostream &out, const std::shared_ptr<const ExasolSkyline> &skyline) {
  if (!skyline) return;
  constexpr std::string_view kinds[]{"predicate", "high", "low", "group", "inverse", "plus", "prior-to"};
  out << ",\"exasolSkyline\":{\"root\":" << skyline->root << ",\"range\":";
  range(out, skyline->origin);
  out << ",\"partitionBy\":";
  numbers(out, skyline->partitionBy);
  out << ",\"terms\":[";
  bool first = true;
  for (const auto &term : skyline->terms) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(term.kind)])
        << ",\"expression\":" << term.expression << ",\"left\":" << term.left
        << ",\"right\":" << term.right << ",\"range\":";
    range(out, term.origin);
    out << '}';
  }
  out << "]}";
}

void oracleRowSourceJson(std::ostream &out, const OracleRowSource &row) {
  out << ",\"oracleRowSource\":{\"form\":"
      << json(row.form == OracleRowSource::Form::Function ? "function" : "collection")
      << ",\"value\":" << row.value << ",\"origin\":";
  range(out, row.origin);
  out << '}';
}

void trinoUnnestJson(std::ostream &out, const TrinoUnnest &unnest) {
  out << ",\"trinoUnnest\":{\"withOrdinality\":" << (unnest.withOrdinality ? "true" : "false")
      << ",\"range\":[" << unnest.origin.begin << ',' << unnest.origin.end << "],\"arguments\":[";
  for (std::size_t i = 0; i < unnest.arguments.size(); ++i) {
    if (i) out << ',';
    out << unnest.arguments[i];
  }
  out << "]}";
}

void firebirdProcedureSourceJson(std::ostream &out, const FirebirdProcedureSource &procedure) {
  out << ",\"firebirdProcedure\":{\"origin\":";
  range(out, procedure.origin);
  out << ",\"arguments\":[";
  for (std::size_t i = 0; i < procedure.arguments.size(); ++i) {
    if (i) out << ',';
    out << procedure.arguments[i];
  }
  out << "]}";
}

void spannerChangeReadJson(std::ostream &out, const std::shared_ptr<const SpannerChangeRead> &read) {
  if (!read) return;
  out << ",\"spannerChangeRead\":{\"stream\":" << json(read->stream)
      << ",\"streamKnown\":" << (read->streamKnown ? "true" : "false")
      << ",\"range\":";
  range(out, read->origin);
  out << ",\"arguments\":[";
  bool first = true;
  for (const auto &argument : read->arguments) {
    if (!first) out << ',';
    first = false;
    out << "{\"slot\":" << json(spannerReadArgumentName(argument.slot))
        << ",\"expression\":" << argument.expression
        << ",\"association\":" << json(argument.association) << ",\"range\":";
    range(out, argument.origin);
    out << '}';
  }
  out << "]}";
}

void tiDbSnapshotJson(std::ostream &out, const std::optional<TiDbSnapshot> &snapshot) {
  if (!snapshot) return;
  out << ",\"tiDbSnapshot\":{\"timestamp\":" << snapshot->timestamp
      << ",\"range\":[" << snapshot->origin.begin << ',' << snapshot->origin.end << "]}";
}

void hsqlDbHistoryJson(std::ostream &out, const std::shared_ptr<const HsqlDbHistoricalRead> &history) {
  if (!history) return;
  constexpr const char *modes[]{"as-of", "from-to", "between"};
  out << ",\"hsqlDbHistory\":{\"mode\":" << json(modes[static_cast<std::size_t>(history->mode)])
      << ",\"lower\":" << history->lower << ",\"upper\":" << history->upper << ",\"range\":";
  range(out, history->origin);
  out << '}';
}

void snowflakeFlattenJson(std::ostream &out, const SnowflakeFlattenSyntax &flatten) {
  out << ",\"snowflakeFlatten\":{\"input\":" << flatten.input;
  if (flatten.path) out << ",\"path\":" << flatten.path;
  if (flatten.outer) out << ",\"outer\":" << (*flatten.outer ? "true" : "false");
  if (flatten.recursive) out << ",\"recursive\":" << (*flatten.recursive ? "true" : "false");
  if (flatten.mode) {
    const auto mode = *flatten.mode;
    out << ",\"mode\":" << json(mode == SnowflakeFlattenMode::Object ? "OBJECT" :
                                  mode == SnowflakeFlattenMode::Array ? "ARRAY" : "BOTH");
  }
  out << ",\"range\":";
  range(out, flatten.origin);
  out << '}';
}

void sqlServerStatisticsOptionsJson(std::ostream &out, const std::vector<SqlServerStatisticsOption> &options) {
  out << '[';
  bool first = true;
  for (const auto &option : options) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(sqlServerStatisticsOptionName(option.kind)) << ",\"origin\":";
    range(out, option.origin);
    if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
      out << ",\"size\":" << sample->size << ",\"unit\":" << json(sample->percent ? "PERCENT" : "ROWS");
    } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
      out << ",\"partitions\":[";
      bool firstRange = true;
      for (const auto &[begin, end] : *partitions) {
        if (!firstRange) out << ',';
        firstRange = false;
        out << '[' << begin;
        if (end) out << ',' << *end;
        out << ']';
      }
      out << ']';
    } else if (const auto *value = std::get_if<bool>(&option.value)) {
      out << ",\"value\":" << (*value ? "true" : "false");
    } else if (const auto *value = std::get_if<std::uint64_t>(&option.value)) {
      out << ",\"value\":" << *value;
    }
    out << '}';
  }
  out << ']';
}

void mySqlAccountJson(std::ostream &out, const RoleAccount &account) {
  out << "{\"name\":" << json(account.name) << ",\"host\":";
  if (account.host) out << json(*account.host);
  else out << "null";
  if (account.currentUser) out << ",\"currentUser\":true";
  out << ",\"range\":";
  range(out, account.range);
  out << '}';
}

void mySqlAccountsJson(std::ostream &out, const std::vector<RoleAccount> &accounts) {
  out << '[';
  bool comma = false;
  for (const auto &account : accounts) {
    if (comma) out << ',';
    comma = true;
    mySqlAccountJson(out, account);
  }
  out << ']';
}

void mySqlAccountManagementJson(std::ostream &out, const std::shared_ptr<const MySqlAccountManagement> &command) {
  if (!command) return;
  const auto authentication = [&](const MySqlAuthentication &value) {
    out << "{\"method\":" << int(value.method);
    if (value.plugin) out << ",\"plugin\":" << json(*value.plugin);
    if (value.credential) out << ",\"credential\":\"[redacted]\"";
    if (value.priorPassword) out << ",\"priorPassword\":\"[redacted]\"";
    if (value.retainPassword) out << ",\"retainPassword\":true";
    out << ",\"range\":";
    range(out, value.origin);
    out << '}';
  };
  out << ",\"mySqlAccount\":{\"action\":" << int(command->action)
      << ",\"guarded\":" << (command->guarded ? "true" : "false");
  if (command->explicitPasswordAccount) out << ",\"explicitPasswordAccount\":true";
  out << ",\"targets\":[";
  for (std::size_t i = 0; i < command->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = command->targets[i];
    out << "{\"account\":";
    mySqlAccountJson(out, target.account);
    if (target.currentSessionFunction) out << ",\"currentSessionFunction\":true";
    if (target.renameTo) {
      out << ",\"renameTo\":";
      mySqlAccountJson(out, *target.renameTo);
    }
    out << ",\"authentication\":[";
    for (std::size_t factor = 0; factor < target.authentication.size(); ++factor) {
      if (factor) out << ',';
      authentication(target.authentication[factor]);
    }
    out << ']';
    if (target.initialAuthentication) {
      out << ",\"initialAuthentication\":";
      authentication(*target.initialAuthentication);
    }
    if (!target.factorChanges.empty()) {
      out << ",\"factorChanges\":[";
      for (std::size_t j = 0; j < target.factorChanges.size(); ++j) {
        if (j) out << ',';
        const auto &factor = target.factorChanges[j];
        out << "{\"action\":" << int(factor.action) << ",\"factor\":" << factor.factor;
        if (factor.authentication) {
          out << ",\"authentication\":";
          authentication(*factor.authentication);
        }
        if (factor.challengeResponse) out << ",\"challengeResponse\":\"[redacted]\"";
        out << '}';
      }
      out << ']';
    }
    out << '}';
  }
  out << ']';
  if (command->defaultRoleMode) {
    out << ",\"defaultRoleMode\":" << int(*command->defaultRoleMode) << ",\"defaultRoles\":";
    mySqlAccountsJson(out, command->defaultRoles);
  }
  out << ",\"tls\":[";
  for (std::size_t i = 0; i < command->tls.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->tls[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"value\":" << json(rule.value) << '}';
  }
  out << "],\"resources\":[";
  for (std::size_t i = 0; i < command->resources.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->resources[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"count\":" << rule.count << '}';
  }
  out << "],\"passwordPolicy\":[";
  for (std::size_t i = 0; i < command->passwordPolicy.size(); ++i) {
    if (i) out << ',';
    const auto &rule = command->passwordPolicy[i];
    out << "{\"kind\":" << int(rule.kind) << ",\"value\":" << int(rule.value);
    if (rule.value == MySqlPolicyValue::Count) out << ",\"count\":" << rule.count;
    out << '}';
  }
  out << ']';
  if (command->comment) out << ",\"hasComment\":true";
  if (command->attribute) out << ",\"hasAttribute\":true";
  out << '}';
}

void mySqlReplicationJson(std::ostream &out, const std::shared_ptr<const MySqlReplication> &command) {
  if (!command) return;
  out << ",\"mySqlReplication\":{\"action\":" << int(command->action)
      << ",\"head\":" << json(mySqlReplicationHead(*command));
  if (command->channel) out << ",\"channel\":" << json(*command->channel);
  if (command->logFile) out << ",\"logFile\":" << json(*command->logFile);
  if (command->gtidSet) out << ",\"gtidSet\":" << json(*command->gtidSet);
  if (command->ioThread) out << ",\"ioThread\":true";
  if (command->sqlThread) out << ",\"sqlThread\":true";
  if (command->until != MySqlReplicationStopAt::None) out << ",\"until\":" << int(command->until);
  out << ",\"resets\":[";
  for (std::size_t i = 0; i < command->resets.size(); ++i) {
    if (i) out << ',';
    const auto &entry = command->resets[i];
    out << "{\"spelling\":" << json(mySqlReplicationResetSpelling(entry));
    if (entry.all) out << ",\"all\":true";
    if (entry.channel) out << ",\"channel\":" << json(*entry.channel);
    if (entry.nextLogIndex) out << ",\"nextLogIndex\":" << *entry.nextLogIndex;
    out << '}';
  }
  out << "],\"options\":[";
  for (std::size_t i = 0; i < command->options.size(); ++i) {
    if (i) out << ',';
    const auto &entry = command->options[i];
    out << "{\"name\":" << json(mySqlReplicationOptionSpelling(entry)) << ",\"value\":";
    if (mySqlReplicationOptionSecret(entry)) out << "\"[redacted]\"";
    else if (const auto *value = std::get_if<std::string>(&entry.value)) out << json(*value);
    else if (const auto *value = std::get_if<std::uint64_t>(&entry.value)) out << *value;
    else if (const auto *account = std::get_if<RoleAccount>(&entry.value)) mySqlAccountJson(out, *account);
    else if (const auto *ids = std::get_if<std::vector<std::uint64_t>>(&entry.value)) numbers(out, *ids);
    else out << "null";
    out << ",\"range\":";
    range(out, entry.origin);
    out << '}';
  }
  out << "]}";
}

void couchbaseUpdateJson(std::ostream &out, const std::vector<CouchbaseUpdateTerm> &terms) {
  if (terms.empty()) return;
  constexpr const char *kinds[]{"set", "unset", "setExpiration"};
  out << ",\"couchbaseUpdates\":[";
  bool first = true;
  for (const auto &term : terms) {
    if (!first) out << ',';
    first = false;
    out << "{\"kind\":" << json(kinds[static_cast<std::size_t>(term.kind)]) << ",\"target\":" << term.target;
    if (term.value) out << ",\"value\":" << term.value;
    if (term.when) out << ",\"when\":" << term.when;
    if (!term.iterators.empty()) {
      out << ",\"iterators\":[";
      bool firstIterator = true;
      for (const auto &iterator : term.iterators) {
        if (!firstIterator) out << ',';
        firstIterator = false;
        out << "{\"item\":" << iterator.item << ",\"input\":" << iterator.input;
        if (iterator.position) out << ",\"position\":" << *iterator.position;
        if (iterator.within) out << ",\"within\":true";
        if (iterator.startsGroup) out << ",\"startsGroup\":true";
        out << ",\"range\":";
        range(out, iterator.origin);
        out << '}';
      }
      out << ']';
    }
    out << ",\"range\":";
    range(out, term.origin);
    out << '}';
  }
  out << ']';
}

void vitessTargetJson(std::ostream &out, const VitessRoutingTarget &target, const char *field) {
  constexpr const char *kinds[]{"default", "shard", "keyspaceId", "keyRange"};
  constexpr const char *tablets[]{"default", "unknown", "primary", "replica", "rdonly", "spare",
                                   "experimental", "backup", "restore", "drained"};
  out << ',' << json(field) << ":{\"written\":" << json(target.written)
      << ",\"keyspace\":" << json(target.keyspace)
      << ",\"destination\":" << json(kinds[static_cast<std::size_t>(target.destination)])
      << ",\"tablet\":" << json(tablets[static_cast<std::size_t>(target.tablet)]);
  if (target.destination == VitessDestination::Shard) out << ",\"shard\":" << json(target.shard);
  if (target.destination == VitessDestination::KeyspaceId) out << ",\"keyspaceId\":" << json(target.keyspaceId);
  if (target.destination == VitessDestination::KeyRange)
    out << ",\"start\":" << json(target.low) << ",\"end\":" << json(target.high);
  if (target.tabletCell)
    out << ",\"tabletCell\":" << json(*target.tabletCell) << ",\"tabletUid\":" << target.tabletUid;
  out << ",\"range\":";
  range(out, target.origin);
  out << '}';
}

void vitessSequenceJson(std::ostream &out, const VitessSequenceRead &read) {
  constexpr const char *caching[]{"default", "cache", "no-cache"};
  out << ",\"vitessSequence\":{\"count\":" << read.count
      << ",\"cache\":" << json(caching[static_cast<std::size_t>(read.cache)])
      << ",\"implicitCount\":" << (read.implicitCount ? "true" : "false")
      << ",\"forSpelling\":" << (read.forSpelling ? "true" : "false") << ",\"range\":";
  range(out, read.origin);
  out << '}';
}

void vitessExplainJson(std::ostream &out, const VitessExplain &explain, QueryId source) {
  out << ",\"vitessExplain\":{\"mode\":" << json(vitessExplainName(explain.mode))
      << ",\"source\":" << source << ",\"executes\":" << (explain.executes() ? "true" : "false")
      << ",\"allowDml\":" << (explain.allowDml ? "true" : "false");
  if (explain.executeDmlDirective) {
    out << ",\"executeDmlDirective\":";
    range(out, *explain.executeDmlDirective);
  }
  out << ",\"range\":";
  range(out, explain.origin);
  out << '}';
}

void couchbaseInsertJson(std::ostream &out, const CouchbaseInsert &insert) {
  out << ",\"couchbaseInsert\":{\"upsert\":" << (insert.upsert ? "true" : "false");
  if (insert.primaryKeyword) out << ",\"primaryKeyword\":true";
  if (insert.valuesRolesWritten) out << ",\"valuesRolesWritten\":true";
  if (insert.valuesOptionsWritten) out << ",\"valuesOptionsWritten\":true";
  if (insert.key) out << ",\"key\":" << insert.key;
  if (insert.value) out << ",\"value\":" << insert.value;
  if (insert.options) out << ",\"options\":" << insert.options;
  out << ",\"range\":";
  range(out, insert.origin);
  out << '}';
}

void couchbaseProjectionJson(std::ostream &out, std::optional<CouchbaseProjectionMode> projection,
                             const char *field) {
  if (!projection) return;
  constexpr const char *modes[]{"raw", "value", "element"};
  out << ',' << json(field) << ':' << json(modes[static_cast<std::size_t>(*projection)]);
}

void sqlServerSetJson(std::ostream &out, const std::shared_ptr<const SqlServerSet> &setting) {
  if (!setting) return;
  out << ",\"sqlServerSet\":{\"enabled\":" << (setting->enabled ? "true" : "false") << ",\"options\":[";
  for (std::size_t i = 0; i < setting->options.size(); ++i) {
    if (i) out << ',';
    const auto *spelling = sqlServerSetSpelling(setting->options[i]);
    if (!spelling) out << "null";
    else if (spelling->statistics) out << json("STATISTICS " + std::string(spelling->name));
    else out << json(spelling->name);
  }
  out << "]}";
}

void oracleSettingsJson(std::ostream &out, const std::vector<OracleSessionSetting> &settings) {
  out << '[';
  for (std::size_t i = 0; i < settings.size(); ++i) {
    if (i) out << ',';
    const auto &setting = settings[i];
    out << "{\"parameter\":" << json(setting.parameter) << ",\"value\":" << json(setting.value)
        << ",\"kind\":" << static_cast<int>(setting.kind) << ",\"range\":";
    range(out, setting.valueOrigin);
    out << '}';
  }
  out << ']';
}

void oracleSessionJson(std::ostream &out, const std::shared_ptr<const std::vector<OracleSessionSetting>> &settings) {
  if (!settings) return;
  out << ",\"oracleSession\":";
  oracleSettingsJson(out, *settings);
}

void postgresSearchPathJson(std::ostream &out, const PgSearchPath *setting) {
  if (!setting) return;
  out << ",\"postgresSearchPath\":{\"action\":" << int(setting->action) << ",\"useDefault\":"
      << (setting->useDefault ? "true" : "false") << ",\"schemas\":[";
  bool comma = false;
  for (const auto &schema : setting->schemas) {
    if (comma) out << ',';
    comma = true;
    out << json(schema.name);
  }
  out << "]}";
}

void postgresWalWaitJson(std::ostream &out, const std::shared_ptr<const PgWalWait> &wait) {
  if (!wait) return;
  out << ",\"postgresWalWait\":{\"lsn\":" << json(std::to_string(wait->lsn))
      << ",\"lsnRange\":";
  range(out, wait->lsnOrigin);
  if (wait->mode) out << ",\"mode\":" << json(pgWalWaitModeName(*wait->mode));
  if (wait->timeoutMilliseconds) out << ",\"timeoutMilliseconds\":" << *wait->timeoutMilliseconds;
  if (wait->noThrow) out << ",\"noThrow\":" << (*wait->noThrow ? "true" : "false");
  out << '}';
}

void postgresRuntimeSettingJson(std::ostream &out, const PgRuntimeSetting *setting) {
  if (!setting) return;
  out << ",\"postgresRuntimeSetting\":{\"action\":" << int(setting->action) << ",\"form\":" << int(setting->form)
      << ",\"parameter\":";
  strings(out, setting->parameter);
  out << ",\"range\":";
  range(out, setting->parameterOrigin);
  if (const auto &system = setting->system) {
    out << ",\"system\":{\"range\":";
    range(out, system->origin);
    const auto option = [&](const char *name, const std::optional<SourceRange> &source) {
      if (!source) return;
      out << ',' << json(name) << ':';
      range(out, *source);
    };
    option("cluster", system->cluster);
    option("reload", system->reload);
    option("force", system->force);
    out << '}';
  }
  if (setting->ivoryCompatibility) {
    out << ",\"ivorySqlMode\":";
    if (const auto mode = setting->ivoryCompatibility->value)
      out << json(*mode == IvorySqlMode::Oracle ? "oracle" : "pg");
    else out << "null";
  }
  if (setting->edbAssignment && setting->edbAssignment->setting == EdbCompatibilitySetting::DefaultWithRowIds) {
    out << ",\"edbDefaultWithRowIds\":";
    if (const auto enabled = setting->edbAssignment->enabled) out << (*enabled ? "true" : "false");
    else out << "null";
  }
  if (const auto &policy = setting->crateObjectKeyPolicy) {
    out << ",\"crateErrorOnUnknownObjectKey\":";
    if (policy->errorOnUnknownKey) out << (*policy->errorOnUnknownKey ? "true" : "false");
    else out << "null";
  }
  if (const auto &assignment = setting->redshiftAssignment) {
    out << ",\"redshiftSuperOption\":" << int(assignment->option) << ",\"enabled\":";
    if (assignment->enabled) out << (*assignment->enabled ? "true" : "false");
    else out << "null";
  }
  if (setting->polarPartitionValidation) {
    out << ",\"polarSkipPartitionValidation\":";
    if (const auto skip = setting->polarPartitionValidation->skip) out << (*skip ? "true" : "false");
    else out << "null";
  }
  out << ",\"values\":[";
  bool comma = false;
  for (const auto &value : setting->values) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(value.kind) << ",\"value\":" << json(value.value) << ",\"range\":";
    range(out, value.origin);
    if (value.kind == PgSettingValueKind::Interval)
      out << ",\"intervalFields\":" << int(value.intervalFields);
    if (value.intervalPrecision) out << ",\"intervalPrecision\":" << *value.intervalPrecision;
    out << '}';
  }
  out << "]}";
}

void informixDatabaseSessionJson(std::ostream &out, const std::shared_ptr<const InformixDatabaseSession> &session) {
  if (!session) return;
  out << ",\"informixDatabaseSession\":{\"action\":" << json(session->close ? "close" : "open")
      << ",\"range\":";
  range(out, session->origin);
  if (!session->close) {
    out << ",\"database\":" << json(session->database) << ",\"nameRange\":";
    range(out, session->nameOrigin);
    if (!session->server.empty()) out << ",\"server\":" << json(session->server);
    if (session->exclusive) out << ",\"exclusive\":true";
    if (session->quoted) out << ",\"quoted\":true";
    if (session->path) out << ",\"path\":true";
  }
  out << '}';
}

void mysqlSignalJson(std::ostream &out, const std::shared_ptr<const MySqlSignalSpec> &signal,
                     const std::vector<ExprId> &values) {
  if (!signal) return;
  out << ",\"mysqlSignal\":{\"resignal\":" << (signal->resignal ? "true" : "false") << ",\"sqlState\":" << json(signal->sqlState);
  if (signal->conditionName) out << ",\"conditionName\":" << json(*signal->conditionName);
  out << ",\"conditionRange\":";
  range(out, signal->stateOrigin);
  out << ",\"assignments\":[";
  for (std::size_t i = 0; i < signal->assignments.size(); ++i) {
    if (i) out << ',';
    const auto &assignment = signal->assignments[i];
    const auto *field = mysqlDiagnosticInfo(assignment.field);
    out << "{\"field\":" << json(field ? field->spelling : "") << ",\"value\":" << values.at(i) << ",\"range\":";
    range(out, assignment.origin);
    out << '}';
  }
  out << "]}";
}

void mySqlFileFormatJson(std::ostream &out, const MySqlFileFormat &format) {
  out << "{\"delimiters\":[";
  for (std::size_t i = 0; i < format.delimiters.size(); ++i) {
    if (i) out << ',';
    const auto &item = format.delimiters[i];
    out << "{\"group\":" << json(mySqlLineDelimiter(item.kind) ? "lines" : "fields")
        << ",\"kind\":" << json(mySqlFileDelimiterName(item.kind)) << ",\"value\":" << json(item.value)
        << ",\"range\":";
    range(out, item.origin);
    out << '}';
  }
  out << ']';
  if (format.characterSet) out << ",\"characterSet\":" << json(*format.characterSet);
  out << '}';
}

void mySqlFileOutputJson(std::ostream &out, const std::shared_ptr<const MySqlFileOutput> &output) {
  if (!output) return;
  out << ",\"mysqlFileOutput\":{\"kind\":" << json(output->dumpFile ? "DUMPFILE" : "OUTFILE")
      << ",\"placement\":" << int(output->placement) << ",\"file\":" << json(output->filePath)
      << ",\"range\":";
  range(out, output->origin);
  out << ",\"format\":";
  mySqlFileFormatJson(out, output->format);
  out << '}';
}

void mySqlSelectIntoJson(std::ostream &out, const std::shared_ptr<const MySqlSelectInto> &into) {
  if (!into) return;
  out << ",\"mysqlSelectInto\":{\"placement\":" << int(into->placement) << ",\"range\":";
  range(out, into->origin);
  out << ",\"targets\":[";
  for (std::size_t i = 0; i < into->targets.size(); ++i) {
    if (i) out << ',';
    const auto &target = into->targets[i];
    out << (target.userVariable ? "{\"userVariable\":" : "{\"localName\":") << json(target.name);
    if (target.localSymbol) out << ",\"localSymbol\":" << target.localSymbol;
    out << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << "]}";
}

void mySqlLoadDataJson(std::ostream &out, const std::shared_ptr<const MySqlLoadData> &load) {
  if (!load) return;
  out << ",\"mysqlLoadData\":{\"local\":" << (load->local ? "true" : "false")
      << ",\"priority\":" << int(load->priority) << ",\"duplicates\":" << int(load->duplicates)
      << ",\"file\":" << json(load->filePath) << ",\"fileRange\":";
  range(out, load->fileOrigin);
  out << ",\"format\":";
  mySqlFileFormatJson(out, load->format);
  if (load->skipRows) out << ",\"skipRows\":" << *load->skipRows;
  if (load->inputFields) {
    out << ",\"inputFields\":[";
    for (std::size_t i = 0; i < load->inputFields->size(); ++i) {
      if (i) out << ',';
      const auto &field = load->inputFields->at(i);
      if (field.column) out << "{\"columnIndex\":" << *field.column << '}';
      else out << "{\"userVariable\":" << json(field.userVariable) << '}';
    }
    out << ']';
  }
  out << '}';
}

void mysqlSetVariablesJson(std::ostream &out, const std::shared_ptr<const std::vector<MySqlSetTarget>> &targets,
                           const std::vector<ExprId> &values) {
  if (!targets) return;
  out << ",\"mysqlSetVariables\":[";
  for (std::size_t i = 0; i < targets->size(); ++i) {
    if (i) out << ',';
    const auto &target = targets->at(i);
    out << "{\"kind\":" << int(target.kind) << ",\"scope\":" << int(target.scope) << ",\"name\":[";
    bool comma = false;
    for (const auto &part : target.name) {
      if (comma) out << ',';
      comma = true;
      out << json(part);
    }
    out << "],\"value\":" << values.at(i) << ",\"range\":";
    range(out, target.origin);
    out << '}';
  }
  out << ']';
}

void db2PathJson(std::ostream &out, const std::shared_ptr<const Db2PathSetting> &setting) {
  if (!setting) return;
  out << ",\"db2SetPath\":[";
  bool comma = false;
  for (const auto &term : setting->terms) {
    if (comma) out << ',';
    comma = true;
    out << "{\"kind\":" << int(term.kind) << ",\"value\":" << json(term.value)
        << ",\"range\":[" << term.origin.begin << ',' << term.origin.end << "]}";
  }
  out << ']';
}

void db2zStorageJson(std::ostream &out, const std::shared_ptr<const Db2zStorageCommand> &command) {
  if (!command) return;
  constexpr std::string_view encodings[]{"ascii", "ebcdic", "unicode"};
  const auto identifier = [&](const Db2zIdentifier &value) {
    out << "{\"name\":" << json(value.name) << ",\"range\":";
    range(out, value.origin);
    out << '}';
  };
  const auto optional = [&](std::string_view key, const std::optional<Db2zIdentifier> &value) {
    if (!value) return;
    out << ',' << json(key) << ':';
    identifier(*value);
  };
  const auto volumes = [&](std::string_view key, const std::vector<Db2zIdentifier> &values) {
    if (values.empty()) return;
    out << ',' << json(key) << ":[";
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i) out << ',';
      identifier(values[i]);
    }
    out << ']';
  };
  const auto marker = [&](std::string_view key, const std::optional<SourceRange> &origin) {
    if (!origin) return;
    out << ',' << json(key) << ':';
    range(out, *origin);
  };
  const auto encoding = [&](const std::optional<Db2zEncodingClause> &scheme, const std::optional<Db2zCodePage> &ccsid) {
    if (scheme) {
      out << ",\"encoding\":{\"scheme\":" << json(encodings[static_cast<unsigned>(scheme->scheme)]) << ",\"range\":";
      range(out, scheme->origin);
      out << '}';
    }
    if (ccsid) {
      out << ",\"ccsid\":{\"number\":" << ccsid->number << ",\"range\":";
      range(out, ccsid->origin);
      out << '}';
    }
  };
  const auto write = [&](std::string_view key, const auto &entry, auto value) {
    if (!entry) return;
    out << ',' << json(key) << ":{\"value\":";
    value(entry->value);
    out << ",\"range\":";
    range(out, entry->origin);
    out << '}';
  };
  const auto number = [&](auto value) { out << value; };
  const auto flag = [&](bool value) { out << (value ? "true" : "false"); };
  const auto enumeration = [&](auto value) { out << static_cast<unsigned>(value); };
  const auto tuning = [&](const Db2zSpaceTuning &options) {
    out << ",\"tuning\":{\"allocation\":";
    if (options.allocation) {
      out << "{\"owner\":" << json(options.allocation->owner == Db2zStorageOwner::Db2 ? "stogroup" : "vcat")
          << ",\"target\":";
      identifier(options.allocation->target);
      out << '}';
    } else {
      out << "null";
    }
    write("primaryKilobytes", options.primaryKilobytes, number);
    write("secondaryKilobytes", options.secondaryKilobytes, number);
    write("dataSetGigabytes", options.dataSetGigabytes, number);
    write("freePage", options.freePage, number);
    write("freePercent", options.freePercent, number);
    write("updateFreePercent", options.updateFreePercent, number);
    write("erase", options.erase, flag);
    write("trackMod", options.trackMod, flag);
    write("compression", options.compression, enumeration);
    write("groupCache", options.groupCache, enumeration);
    out << '}';
  };
  out << ",\"db2zStorage\":{\"name\":";
  identifier(command->name);
  out << ",\"range\":";
  range(out, command->origin);
  if (const auto *options = std::get_if<Db2zDatabaseOptions>(&command->options)) {
    out << ",\"object\":\"database\"";
    optional("storageGroup", options->storageGroup);
    optional("bufferPool", options->bufferPool);
    optional("indexBufferPool", options->indexBufferPool);
    optional("member", options->member);
    marker("workFile", options->workFile);
    encoding(options->encoding, options->ccsid);
  } else if (const auto *group = std::get_if<Db2zStorageGroupOptions>(&command->options)) {
    out << ",\"object\":\"stogroup\"";
    optional("catalog", group->catalog);
    optional("dataClass", group->dataClass);
    optional("managementClass", group->managementClass);
    optional("storageClass", group->storageClass);
    optional("keyLabel", group->keyLabel);
    volumes("volumes", group->volumes);
    volumes("addVolumes", group->addVolumes);
    volumes("removeVolumes", group->removeVolumes);
  } else {
    const auto &space = std::get<Db2zTableSpaceOptions>(command->options);
    out << ",\"object\":\"tablespace\"";
    optional("database", space.database);
    optional("bufferPool", space.bufferPool);
    encoding(space.encoding, space.ccsid);
    if (space.layout)
      out << ",\"layout\":" << json(*space.layout == Db2zSpaceLayout::Growth ? "growth" : "range");
    write("pageNumbering", space.pageNumbering, enumeration);
    write("initialPartitions", space.initialPartitions, number);
    write("maxPartitions", space.maxPartitions, number);
    write("segmentPages", space.segmentPages, number);
    write("maxRows", space.maxRows, number);
    write("insertAlgorithm", space.insertAlgorithm, number);
    write("lockMax", space.lockMax, [&](const auto &maximum) {
      if (maximum) out << *maximum;
      else out << "\"system\"";
    });
    write("lockSize", space.lockSize, enumeration);
    write("close", space.close, flag);
    write("define", space.define, flag);
    write("logged", space.logged, flag);
    write("lockPart", space.lockPart, flag);
    write("workUse", space.workUse, enumeration);
    marker("memberCluster", space.memberCluster);
    marker("dropPendingChanges", space.dropPendingChanges);
    tuning(space.tuning);
    if (!space.partitions.empty()) {
      out << ",\"partitions\":[";
      for (std::size_t i = 0; i < space.partitions.size(); ++i) {
        if (i) out << ',';
        const auto &partition = space.partitions[i];
        out << "{\"number\":" << partition.number.value << ",\"range\":";
        range(out, partition.number.origin);
        tuning(partition.tuning);
        out << '}';
      }
      out << ']';
    }
  }
  out << '}';
}

void db2SchemaJson(std::ostream &out, const std::shared_ptr<const Db2SchemaSetting> &setting) {
  if (!setting) return;
  out << ",\"db2Schema\":{\"kind\":" << int(setting->kind) << ",\"value\":" << json(setting->value)
      << ",\"range\":";
  range(out, setting->origin);
  out << '}';
}

void order(std::ostream &out, const std::vector<OrderItem> &items) {
  out << '[';
  bool comma = false;
  for (const auto &i : items) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"expression\":" << i.expression
        << ",\"descending\":" << (i.descending ? "true" : "false")
        << ",\"explicitAscending\":" << (i.explicitAscending?"true":"false")
        << ",\"nulls\":" << json(i.nulls);
    if (const auto &fill = i.clickHouseFill) {
      out << ",\"clickHouseFill\":{\"from\":" << fill->from << ",\"to\":" << fill->to
          << ",\"step\":" << fill->step << ",\"staleness\":" << fill->staleness << ",\"range\":";
      range(out, fill->origin);
      out << '}';
    }
    out << '}';
  }
  out << ']';
}

void googleSqlValueTableBegin(std::ostream &out, const GoogleSqlValueTableSyntax &syntax) {
  out << ",\"googleSqlValueTable\":{\"mode\":"
      << json(syntax.mode == GoogleSqlSelectAs::Struct ? "struct" : "value") << ",\"range\":";
  range(out, syntax.origin);
}

void sparkPartitioning(std::ostream &out, const std::shared_ptr<const SparkPartitioning> &partition) {
  if (!partition) return;
  out << ",\"sparkPartitioning\":{\"cluster\":" << (partition->cluster ? "true" : "false")
      << ",\"keys\":[";
  for (std::size_t i = 0; i < partition->keys.size(); ++i) {
    if (i) out << ',';
    out << partition->keys[i];
  }
  out << "],\"localOrder\":";
  order(out, partition->localOrder);
  out << ",\"range\":";
  range(out, partition->origin);
  out << '}';
}

void interpolationJson(std::ostream &out, const std::shared_ptr<const ClickHouseInterpolation> &value) {
  if (!value) return;
  out << ",\"clickHouseInterpolation\":{\"explicitList\":" << (value->explicitList ? "true" : "false")
      << ",\"range\":";
  range(out, value->origin);
  out << ",\"items\":[";
  bool comma = false;
  for (const auto &item : value->items) {
    if (comma) out << ',';
    comma = true;
    out << "{\"target\":" << item.target << ",\"expression\":" << item.expression << ",\"range\":";
    range(out, item.origin);
    out << '}';
  }
  out << "]}";
}

void assignments(std::ostream &out, const std::vector<Assignment> &values) {
  out << '[';
  bool comma = false;
  for (const auto &a : values) {
    if (comma)
      out << ',';
    comma = true;
    out << "{\"targets\":";
    numbers(out, a.targets);
    out << ",\"value\":" << a.value;
    if (a.sqlServerVariable) out << ",\"sqlServerVariable\":" << a.sqlServerVariable;
    if (a.sqlServerOperation != SqlServerScalarOperator::Assign)
      out << ",\"sqlServerOperation\":" << json(sqlServerScalarOperatorName(a.sqlServerOperation));
    out << '}';
  }
  out << ']';
}

void rows(std::ostream &out, const std::vector<std::vector<ExprId>> &values) {
  out << '[';
  bool comma = false;
  for (const auto &row : values) {
    if (comma)
      out << ',';
    comma = true;
    numbers(out, row);
  }
  out << ']';
}

void ksqlDurationJson(std::ostream &out, const char *field, const KsqlDuration &value) {
  constexpr const char *units[]{"millisecond", "second", "minute", "hour", "day"};
  out << ',' << json(field) << ":{\"value\":" << value.value << ",\"unit\":"
      << json(units[static_cast<std::size_t>(value.unit)]) << ",\"range\":";
  range(out, value.origin);
  out << '}';
}

void ksqlJoinJson(std::ostream &out, const std::shared_ptr<const KsqlJoinWindow> &window) {
  if (!window) return;
  out << ",\"ksqlWithin\":{\"asymmetric\":" << (window->asymmetric ? "true" : "false");
  ksqlDurationJson(out, "before", window->before);
  ksqlDurationJson(out, "after", window->after);
  if (window->grace) ksqlDurationJson(out, "grace", *window->grace);
  out << ",\"range\":";
  range(out, window->origin);
  out << '}';
}

void sqlServerAssignmentJson(std::ostream &out, const SqlServerScalarAssignment &assignment, ExprId value) {
  out << ",\"sqlServerScalarAssignment\":{\"name\":" << json(assignment.variable.name)
      << ",\"operator\":" << json(sqlServerScalarOperatorName(assignment.operation)) << ",\"range\":";
  range(out, assignment.variable.origin);
  out << ",\"value\":" << value << '}';
}

void tiDbAdvisorJson(std::ostream &out, const std::shared_ptr<const TiDbIndexAdvisor> &advisor) {
  if (!advisor) return;
  out << ",\"indexAdvisor\":{\"action\":" << json(tiDbAdvisorActionName(advisor->action));
  if (advisor->queryText) out << ",\"queryText\":" << advisor->queryText;
  out << ",\"options\":[";
  bool comma = false;
  for (const auto &option : advisor->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(tiDbAdvisorOptionName(option.kind)) << ",\"value\":";
    if (const auto *duration = std::get_if<std::string>(&option.value)) out << json(*duration);
    else out << json(std::to_string(std::get<std::uint64_t>(option.value)));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}

void fabricWarehouseSnapshotJson(std::ostream &out, const std::shared_ptr<const FabricWarehouseSnapshot> &snapshot) {
  if (!snapshot) return;
  out << ",\"fabricWarehouseSnapshot\":{\"utcTimestamp\":" << json(snapshot->utcTimestamp)
      << ",\"range\":";
  range(out, snapshot->origin);
  out << ",\"timestampRange\":";
  range(out, snapshot->timestampOrigin);
  out << '}';
}

void explainJson(std::ostream &out, const std::shared_ptr<const PostgresExplain> &explain, QueryId query) {
  if (!explain) return;
  out << ",\"explain\":{\"query\":" << query << ",\"analyze\":" << (explain->analyze() ? "true" : "false")
      << ",\"options\":[";
  bool comma = false;
  for (const auto &option : explain->options) {
    if (comma) out << ',';
    comma = true;
    out << "{\"name\":" << json(std::string(pgExplainOptionName(option.kind))) << ",\"value\":";
    if (const auto *value = std::get_if<bool>(&option.value))
      out << (*value ? "true" : "false");
    else if (const auto *format = std::get_if<PgExplainFormat>(&option.value))
      out << json(std::string(pgExplainFormatName(*format)));
    else
      out << json(std::string(pgExplainSerializeName(std::get<PgExplainSerialize>(option.value))));
    out << ",\"range\":";
    range(out, option.origin);
    out << '}';
  }
  out << "]}";
}

void pinotOptionsJson(std::ostream &out, std::string_view name,
                      const std::shared_ptr<const PinotQueryOptions> &options) {
  if (!options) return;
  out << ',' << json(name) << ":[";
  bool comma = false;
  for (const auto &option : *options) {
    if (comma) out << ',';
    comma = true;
    const auto *kind = option.kind == PinotOptionValue::Boolean ? "boolean" :
        option.kind == PinotOptionValue::Number ? "number" :
        option.kind == PinotOptionValue::Legacy ? "legacy" : "string";
    out << "{\"name\":" << json(option.name) << ",\"value\":" << json(option.value)
        << ",\"kind\":" << json(kind) << ",\"range\":";
    range(out, option.origin);
    out << ",\"valueRange\":";
    range(out, option.valueOrigin);
    out << '}';
  }
  out << ']';
}

} // namespace quesail::sql::compiler::dump_detail
