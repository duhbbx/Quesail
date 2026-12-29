#include "dump_internal.hpp"

namespace quesail::sql::compiler::dump_detail {
namespace {
template <class Opt>
void db2BusinessPortionJsonImpl(std::ostream &out, const Opt &portion) {
  if (!portion) return;
  out << ",\"db2BusinessPortion\":{\"from\":" << portion->from << ",\"to\":" << portion->to
      << ",\"range\":";
  range(out, portion->origin);
  out << '}';
}
} // namespace
void db2BusinessPortionJson(std::ostream &out, const Db2BusinessPortion *portion) {
  db2BusinessPortionJsonImpl(out, portion);
}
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
  if (statement.ext().sqlAnywhereStartAt) out << ",\"sqlAnywhereStartAt\":" << statement.ext().sqlAnywhereStartAt;
  if (statement.ext().sqlAnywhereSetting) {
    const auto &setting = *statement.ext().sqlAnywhereSetting;
    constexpr const char *kinds[]{"quoted-identifier", "reserved-keywords", "non-keywords"};
    out << ",\"sqlAnywhereSetting\":{\"kind\":" << json(kinds[static_cast<std::size_t>(setting.kind)])
        << ",\"temporary\":" << (setting.temporary ? "true" : "false")
        << ",\"public\":" << (setting.publicScope ? "true" : "false");
    if (setting.value) out << ",\"value\":" << json(*setting.value);
    out << ",\"range\":";
    range(out, setting.origin);
    out << '}';
  }
  if (statement.ext().sqlAnywhereVariable) {
    const auto &variable = *statement.ext().sqlAnywhereVariable;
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
  if (statement.ext().sqlAnywhereCursor) {
    const auto &cursor = *statement.ext().sqlAnywhereCursor;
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
  if (query.ext().cqlRead) {
    const auto &read = *query.ext().cqlRead;
    out << ",\"cqlRead\":{\"perPartitionLimit\":" << read.perPartitionLimit
        << ",\"allowFiltering\":" << (read.allowFiltering ? "true" : "false")
        << ",\"bypassCache\":" << (read.bypassCache ? "true" : "false") << '}';
  }
  if (query.ext().cqlWrite) {
    const auto &write = *query.ext().cqlWrite;
    out << ",\"cqlWrite\":{\"ttl\":" << write.ttl << ",\"timestamp\":" << write.timestamp << ",\"ifCondition\":" << write.ifCondition
        << ",\"ifNotExists\":" << (write.ifNotExists ? "true" : "false") << ",\"ifExists\":" << (write.ifExists ? "true" : "false") << '}';
  }
}


} // namespace
std::string dumpAST(const Compilation &orig) {
  return dumpModel(orig);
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
    tiDbRecoveryJson(out, m.ext().tiDbRecovery, [&](const auto &n) { strings(out, n); },
                    [&](const auto &n) { out << json(n); });
    currentOfJson(out, m.ext().currentOf, [&](const auto &n) { out << json(n); });
    pinotOptionsJson(out, "pinotOptions", m.ext<PinotQueryOptions>());
    clickHouseSettingsJson(out, m.ext().clickHouseSettings);
    clickHouseOutputJson(out, m.ext().clickHouseOutput);
    pinotOptionsJson(out, "pinotEffectiveOptions", m.ext().pinotEffectiveOptions.get());
    if (m.ext().pinotMultiStage) out << ",\"pinotMultiStage\":" << (*m.ext().pinotMultiStage ? "true" : "false");
    netezzaMaintenanceJson(out, m.ext<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>(), [&](const auto &n) { strings(out, n); },
                           [&](const auto &n) { strings(out, n); });
    ksqlQueryJson(out, m.ext().ksqlQuery);
    sqlAnywhereJson(out, c, m, [&](const auto &name) { strings(out, name); },
                    [&](const auto &column) { out << json(column); });
    cubridIndexHintsJson(out, m.ext().cubridIndexHints, [&](const auto &name) { strings(out, name); });
    if (m.ext().cubridOrderFilter) out << ",\"cubridOrderFilter\":" << m.ext().cubridOrderFilter;
    druidIngestionJson(out, m.ext().druidIngestion);
    multiInsertJson(out, m.ext().oracleMultiInsert, m.source,
        [&](const auto &n) { strings(out, n); }, [&](const auto &columns) { strings(out, columns); });
    h2ExplainJson(out, m.ext().h2Explain, m.source);
    h2ModeJson(out, m.ext().h2ActiveMode, m.ext().h2SetMode, c.model.sourceExtension);
    mysqlNdbDiskJson(out, m.ext().mysqlNdbDisk, [&](const std::string &name) { out << json(name); });
    db2ExplainJson(out, m.ext().db2Explain, m.source);
    mySqlExplainJson(out, m.ext().mysqlExplain, m.source);
    tiDbExplainJson(out, m.ext().tiDbExplain, m.source);
    oceanBaseExplainJson(out, m.ext().oceanBaseExplain, m.source, [&](const auto &name) { strings(out, name); });
    trinoExplainJson(out, m.ext().trinoExplain, m.source);
    damengExplainJson(out, m.ext().damengExplain, m.source, [&](const auto &name) { out << json(name); });
    if (m.ext().damengReadOnly) {
      out << ",\"damengReadOnly\":";
      range(out, *m.ext().damengReadOnly);
    }
    cockroachExplainJson(out, m.ext().cockroachExplain, m.source);
    tiDbAdvisorJson(out, m.ext().tiDbIndexAdvisor);
    if (m.ext().h2TableCall) out << ",\"h2TableCall\":true";
    dumpModelStatementExtras(out, c, m);
    if (m.prepared && m.prepared->parameterCount)
      out << ",\"preparedParameterCount\":" << *m.prepared->parameterCount;
    setJson(out, m.setOperation);
    if (m.ext().mySqlQueryGroup) {
      out << ",\"mySqlQueryGroup\":" << m.tables.front().query;
      if (m.ext().mySqlQueryGroup->trailingRowLocks)
        out << ",\"mySqlGroupedTrailingRowLocks\":" << m.ext().mySqlQueryGroup->trailingRowLocks;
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
        << ",\"fixedJoinOrder\":" << (m.fixedJoinOrder ? "true" : "false");
    dumpModelExpressionsJson(out, c, m);
    clickHouseScalarsJson(out, m.ext().clickHouseScalars, [&](const auto &name) { out << json(name); });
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
    out << ']';
    dumpModelTablesJson(out, c, m);
    out << ",\"scope\":{\"parent\":";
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
    fabricWarehouseSnapshotJson(out, m.ext().fabricWarehouseSnapshot);
    if (m.ext().fabricWarehouseFromFirst) out << ",\"fromFirst\":true";
    if (m.ext().fabricWarehouseOrderAll)
      out << ",\"orderByAll\":\"" << (m.ext().fabricWarehouseOrderAll->descending == true ? "DESC" : "ASC") << '"';
    if (m.groupByAll) out << ",\"groupByAll\":true";
    if (m.ext().oracleGroupingKeysResolved) out << ",\"oracleGroupingKeysResolved\":true";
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
    if (m.ext().verticaProjectionSegmentation) out << ",\"verticaProjectionSegmentation\":" << m.ext().verticaProjectionSegmentation;
    cqlOptionsJson(out, m);
    if (m.ext().accessDistinctRow) out << ",\"accessDistinctRow\":true";
    if (m.ext().irisDistinctBy) { out << ",\"irisDistinctBy\":"; range(out, *m.ext().irisDistinctBy); }
    if (m.ext().irisNoLock) { out << ",\"irisNoLock\":"; range(out, *m.ext().irisNoLock); }
    questDbQueryJson(out, m.ext().questDbLatest, m.ext().questDbSample);
    tdengineWindowJson(out, m.ext().tdengineWindow);
    manticoreOptionsJson(out, m.ext().manticoreOptions, [&](const auto &name) { out << json(name); });
    iotDbTreeJson(out, m.ext().iotDbRead, m.ext().iotDbAlignedWrite, m.ext().iotDbCommand,
                  [&](const auto &path) { strings(out, path); });
    rowLocksJson(out, m.rowLocks, [&](const auto &target) { strings(out, target); });
    if (m.ext().spannerViewReferences) {
      out << ",\"spannerViewReferences\":[";
      bool comma = false;
      for (const auto &ref : *m.ext().spannerViewReferences) {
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
    db2ReadJson(out, m.ext().db2Read);
    db2BusinessPortionJson(out, m.ext().db2BusinessPortion ? &*m.ext().db2BusinessPortion : nullptr);
    derbyCursorJson(out, m.ext().derbyCursor, [&](const auto &columns) { strings(out, columns); });
    sapAseIsolationJson(out, m.ext().sapAseIsolation);
    db2IsolationJson(out, "db2SetIsolation", m.ext().db2SetIsolation);
    db2LockTimeoutJson(out, m.ext().db2SetLockTimeout);
    firebirdSessionJson(out, m.ext().firebirdSession);
    if (m.context.firebirdDecFloat.rounding)
      out << ",\"firebirdDecFloatRounding\":" << json(firebirdDecFloatRoundingName(*m.context.firebirdDecFloat.rounding));
    if (m.context.firebirdDecFloat.traps) {
      out << ",\"firebirdDecFloatTraps\":";
      firebirdTrapsJson(out, *m.context.firebirdDecFloat.traps);
    }
    if (m.context.firebirdTimeZone)
      out << ",\"firebirdTimeZone\":" << json(*m.context.firebirdTimeZone);
    db2IsolationJson(out, "db2WriteIsolation", m.ext().db2WriteIsolation);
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
    queryHintsJson(out, m.ext().sqlServerQueryHints);
    sqlServerOutputJson(out, m.ext().sqlServerOutput);
    hierarchyJson(out, m.hierarchy);
    exasolSkylineJson(out, m.ext().exasolSkyline);
    teradataSampleJson(out, m.ext().teradataSample);
    if (!m.distinctOn.empty()) {
      out << ",\"distinctOn\":";
      numbers(out, m.distinctOn);
    }
    out << ",\"groupBy\":";
    numbers(out, m.groupBy);
    out<<",\"groupingSets\":[";for(std::size_t i=0;i<m.groupingSets.size();++i){if(i)out<<',';numbers(out,m.groupingSets[i]);}out<<']';
    out << ",\"having\":" << m.having << ",\"orderBy\":";
    order(out, m.orderBy);
    sparkPartitioning(out, m.ext().sparkPartitioning);
    if (m.ext().googleSqlValueTable) {
      const auto &value = *m.ext().googleSqlValueTable;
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
    interpolationJson(out, m.ext().clickHouseInterpolation);
    out << ",\"namedWindows\":[";
    bool namedComma = false;
    for (const auto &w : m.namedWindows) {
      if (namedComma)
        out << ',';
      namedComma = true;
      out << "{\"name\":" << json(w.name) << ",\"keys\":";
      numbers(out, w.keys);
      windowSpecJson(out, w.specification);windowSourceJson(out, w.source ? &*w.source : nullptr);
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
