#include "memo_internal.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer {
namespace detail {

const RelProperties *Memo::properties(RelId id) {
  if(!metadata)metadata=std::make_unique<RelMetadataQuery>(logical,MetadataLimits{c.options.maxNodes,c.options.maxDepth,std::min<std::size_t>(4*1024*1024,c.options.maxBytes),[this]{c.stop();return false;}});
  const auto *props=metadata->properties(id);const auto bytes=metadata->accountedBytes();
  if(bytes>metadataBytes){c.charge(bytes-metadataBytes);metadataBytes=bytes;}
  return props;
}

bool Memo::uniqueRows(RelId id) {
  const auto *props=properties(id);if(!props)return false;
  if(props->rows.maximum && *props->rows.maximum<=1)return true;
  const auto &out=logical.nodes.at(id).outputs;
  for(const auto &key:props->uniqueKeys)
    if(!key.empty() && std::all_of(key.begin(),key.end(),[&](const auto& col){return std::any_of(out.begin(),out.end(),[&](const auto& v){return sameColumn(v,col);});}))return true;
  return false;
}

const TableStatistics &Memo::table(QueryId id, std::size_t index) {
  auto key = std::make_pair(id, index);
  auto found = statistics.find(key);
  if (found != statistics.end())
    return found->second;
  const auto &q = query(id);
  if (index >= q.tables.size())
    c.fail(q.origin, "invalid table statistics reference");
  const auto &t = q.tables[index];
  const auto &definition=sourceDefinition(t);
  std::vector<std::string> name = t.name;
  auto context = q.context;
  if (definition) {
    context.database=definition->database;
    context.schema=definition->schema;
    name={definition->name};
  }
  std::optional<TableStatistics> value;
  if (c.statistics && !t.workingTableOf)
    value = c.statistics->table(context, name);
  TableStatistics out;
  if (value)
    out = *value;
  else {
    out.database = context.database;
    out.schema = context.schema;
    out.name = name.empty() ? "unknown" : name.back();
    out.rows = c.options.assumedRows;
    out.averageRowBytes = c.options.assumedRowBytes;
    out.source = StatisticsSource::Assumed;
    out.provenance = "no local statistics; configured assumptions";
  }
  if (c.options.explainFeedback && !t.workingTableOf)
    calibrateTableStatsFromFeedback(*c.options.explainFeedback, out);
  if (!std::isfinite(out.rows) || out.rows < 0 || out.rows > 1e15 ||
      !std::isfinite(out.averageRowBytes) || out.averageRowBytes <= 0 ||
      out.averageRowBytes > 1e9)
    c.fail(q.origin, "invalid table statistics: row count/width must be "
                     "finite and within limits");
  for (const auto &col : out.columns)
    if ((col.distinct &&
         (!std::isfinite(*col.distinct) || *col.distinct < 0 ||
          *col.distinct > out.rows + 1)) ||
        (col.nullFraction &&
         (!std::isfinite(*col.nullFraction) || *col.nullFraction < 0 ||
          *col.nullFraction > 1)) ||
        (col.averageBytes &&
         (!std::isfinite(*col.averageBytes) || *col.averageBytes < 0 ||
          *col.averageBytes > 1e9)))
      c.fail(q.origin, "invalid column distinct/null statistics");
  if (out.columns.size() > 4096 || out.indexes.size() > 4096)
    c.fail(q.origin, "table statistics exceed column/index limits");
  if (out.partitioning) {
    if (out.partitioning->totalPartitions > 65536 ||
        out.partitioning->partitions.size() > 4096)
      c.fail(q.origin, "table partitioning statistics exceed limits");
  }
  std::size_t bytes = sizeof(out) + out.provenance.size() + out.name.size() +
                      out.schema.size() + out.database.size();
  for (const auto &col : out.columns) {
    if (col.mcv.size() > 256 || col.histogram.size() > 256)
      c.fail(q.origin, "column MCV or histogram exceeds limit");
    double mcvSum = 0.0;
    for (const auto &m : col.mcv) {
      if (!std::isfinite(m.frequency) || m.frequency < 0.0 || m.frequency > 1.0)
        c.fail(q.origin, "invalid MCV frequency");
      mcvSum += m.frequency;
      bytes += sizeof(m) + m.value.size();
    }
    if (mcvSum > 1.0001)
      c.fail(q.origin, "MCV frequency sum exceeds 1");
    for (const auto &h : col.histogram) {
      if (!std::isfinite(h.lower) || !std::isfinite(h.upper) ||
          h.lower > h.upper || !std::isfinite(h.frequency) ||
          h.frequency < 0.0 || h.frequency > 1.0)
        c.fail(q.origin, "invalid histogram bucket");
      bytes += sizeof(h);
    }
    bytes += sizeof(col) + col.name.size();
  }
  if (out.partitioning) {
    bytes += sizeof(*out.partitioning) + out.partitioning->column.size() +
             out.partitioning->partitions.size() * sizeof(PartitionRangeBound);
  }
  for (const auto &index : out.indexes) {
    if (index.columns.size() > 4096 ||
        (index.pages && (!std::isfinite(*index.pages) || *index.pages < 0)))
      c.fail(q.origin, "invalid or excessive index statistics");
    bytes += sizeof(index) + index.name.size();
    for (const auto &col : index.columns)
      bytes += sizeof(col) + col.size();
  }
  c.charge(bytes * 2);
  if (!t.workingTableOf) c.result.statistics.push_back(out);
  return statistics.emplace(key, std::move(out)).first->second;
}

bool Memo::hasSourceStatistics(const ColumnRef &column) const {
  const auto &owner=query(column.query);
  if (column.table>=owner.tables.size()) return false;
  const auto &source=owner.tables[column.table];
  if (source.pivot)
    return source.pivotInput && std::any_of(source.pivot->groupingOrdinals.begin(),source.pivot->groupingOrdinals.end(),
        [&](auto field) { return source.pivotInput->columns.at(field).name==column.name; });
  if (!source.unpivot) return true;
  const auto contains=[&](const auto &names) { return std::find(names.begin(),names.end(),column.name)!=names.end(); };
  return !contains(source.unpivot->measures) && !contains(source.unpivot->descriptors);
}

std::pair<double, bool> Memo::ndv(const ColumnRef &col) {
  if (!hasSourceStatistics(col))
    return {std::max(1.0, std::sqrt(c.options.assumedRows)), true};
  const auto &t = table(col.query, col.table);
  for (const auto &value : t.columns)
    if (value.name == col.name && value.distinct)
      return {std::max(1.0, *value.distinct),
              t.source == StatisticsSource::Assumed};
  for (const auto &index : t.indexes)
    if (index.unique && index.columns.size() == 1 &&
        index.columns[0] == col.name)
      return {std::max(1.0, t.rows), t.source == StatisticsSource::Assumed};
  return {std::max(1.0, std::sqrt(t.rows)), true};
}

bool Memo::knownNullFraction(const ColumnRef &col) {
  if (!hasSourceStatistics(col))
    return false;
  const auto &t = table(col.query, col.table);
  return std::any_of(t.columns.begin(), t.columns.end(), [&](const auto &v) {
    return v.name == col.name && v.nullFraction.has_value();
  });
}

double Memo::nullFraction(const ColumnRef &col) {
  if (!hasSourceStatistics(col))
    return .1;
  const auto &t = table(col.query, col.table);
  for (const auto &value : t.columns)
    if (value.name == col.name && value.nullFraction)
      return *value.nullFraction;
  return 0.1;
}

const ColumnStatistics *Memo::findColumnStats(const ColumnRef &col) {
  if (!hasSourceStatistics(col))
    return nullptr;
  const auto &t = table(col.query, col.table);
  for (const auto &cs : t.columns)
    if (cs.name == col.name)
      return &cs;
  return nullptr;
}

std::optional<double> Memo::numericLiteral(RexId ref) const {
  if (!ref || ref >= logical.rex.nodes.size()) return {};
  const auto &rn = logical.rex.get(ref);
  if (rn.kind == RexKind::Int64) return double(rn.intValue);
  if (rn.kind == RexKind::Double && std::isfinite(rn.doubleValue)) return rn.doubleValue;
  if (!rexExprFlags(logical, ref).hasModel) return {};
  const auto [qid, eid] = rexProvenance(logical, ref); const auto &ep = exprAt(logical, qid, eid);
  std::string text;
  if (ep.kind == ModelExprKind::Number) text = ep.value;
  else if (ep.kind == ModelExprKind::Unary && ep.value == "-" && ep.operands.size() == 1) {
    const auto &inner = exprAt(logical, qid, ep.operands.front());
    if (inner.kind == ModelExprKind::Number) text = "-" + inner.value;
  }
  if (text.empty()) return {};
  try {
    std::size_t pos = 0;
    const double v = std::stod(text, &pos);
    if (pos == text.size() && std::isfinite(v)) return v;
  } catch (...) {}
  return {};
}

std::optional<std::string> Memo::literalKey(RexId ref) const {
  if (!ref || ref >= logical.rex.nodes.size()) return {};
  const auto &rn = logical.rex.get(ref);
  if (rn.kind == RexKind::String || rn.kind == RexKind::Double) return rn.text;
  if (rn.kind == RexKind::Boolean) return rn.boolValue ? "true" : "false";
  if (rn.kind == RexKind::Int64) return std::to_string(rn.intValue);
  if (!rexExprFlags(logical, ref).hasModel) return {};
  const auto [qid, eid] = rexProvenance(logical, ref); const auto &ep = exprAt(logical, qid, eid);
  if (ep.kind == ModelExprKind::String || ep.kind == ModelExprKind::Number) return ep.value;
  if (ep.kind == ModelExprKind::Boolean) return uppercase(ep.value) == "TRUE" ? "true" : "false";
  if (ep.kind == ModelExprKind::Unary && ep.value == "-" && ep.operands.size() == 1) {
    const auto &inner = exprAt(logical, qid, ep.operands.front());
    if (inner.kind == ModelExprKind::Number) return "-" + inner.value;
  }
  return {};
}

double Memo::histogramCdf(const ColumnStatistics &cs, double value, bool inclusive) {
  double mass = 0.0;
  for (const auto &b : cs.histogram) {
    if (value < b.lower)
      continue;
    if (value > b.upper) {
      mass += b.frequency;
    } else if (b.upper <= b.lower) {
      if (inclusive || value > b.lower)
        mass += b.frequency;
    } else {
      const double frac = std::clamp((value - b.lower) / (b.upper - b.lower), 0.0, 1.0);
      mass += b.frequency * frac;
    }
  }
  return std::clamp(mass, 0.0, 1.0);
}

std::optional<double> Memo::mcvEqualitySelectivity(const ColumnRef &col,
                                               const std::string &key,
                                               double nonNull,
                                               bool &assumed) {
  const auto *cs = findColumnStats(col);
  if (!cs || cs->mcv.empty())
    return {};
  const auto &t = table(col.query, col.table);
  double mcvSum = 0.0;
  for (const auto &entry : cs->mcv)
    mcvSum += entry.frequency;
  for (const auto &entry : cs->mcv) {
    if (entry.value == key) {
      assumed = (t.source == StatisticsSource::Assumed);
      return std::clamp(entry.frequency, 0.0, nonNull);
    }
  }
  const double residual = std::max(0.0, nonNull - mcvSum);
  const double remNdv = std::max(1.0, ndv(col).first - double(cs->mcv.size()));
  assumed = true;
  return std::clamp(residual / remNdv, 0.0, nonNull);
}

std::optional<double> Memo::histogramRangeSelectivity(const ColumnRef &col,
                                                  std::string_view op,
                                                  double value,
                                                  double nonNull,
                                                  bool &assumed) {
  const auto *cs = findColumnStats(col);
  if (!cs || cs->histogram.empty())
    return {};
  const auto &t = table(col.query, col.table);
  assumed = (t.source == StatisticsSource::Assumed);
  if (op == "<")
    return std::clamp(histogramCdf(*cs, value, false), 0.0, nonNull);
  if (op == "<=")
    return std::clamp(histogramCdf(*cs, value, true), 0.0, nonNull);
  if (op == ">")
    return std::clamp(nonNull - histogramCdf(*cs, value, true), 0.0, nonNull);
  if (op == ">=")
    return std::clamp(nonNull - histogramCdf(*cs, value, false), 0.0, nonNull);
  return {};
}

std::optional<double> Memo::advancedColumnPredicateSelectivity(
      const ColumnRef &col, const std::string &op, RexId litRef, bool &assumed) {
  const double nonNull = 1.0 - nullFraction(col);
  if (op == "=" || op == "<=>" || op == "IS NOT DISTINCT FROM") {
    if (const auto key = literalKey(litRef))
      return mcvEqualitySelectivity(col, *key, nonNull, assumed);
    return {};
  }
  if (op == "<" || op == "<=" || op == ">" || op == ">=") {
    if (const auto num = numericLiteral(litRef))
      return histogramRangeSelectivity(col, op, *num, nonNull, assumed);
    return {};
  }
  return {};
}

bool Memo::nullConstant(const ModelExpression &e) const {
  return e.kind == ModelExprKind::Null ||
         (e.kind == ModelExprKind::String && e.value.empty() &&
          logical.program.types.get(e.sqlType).family == TypeFamily::Null);
}

std::optional<bool> Memo::standardNullEquality(QueryId id) const {
  if (optimizerDialectPolicy(logical.program.sourceProfile()).usesSqlServerAnsiNullsContext) return query(id).context.sqlServerAnsiNulls;
  return true;
}
// Exact, deliberately small constant domain. Never invokes user code, folds
// a subquery/cast, compares collation-sensitive strings or approximates a
// decimal through floating point. -1 denotes SQL UNKNOWN.
std::optional<int> Memo::constantPredicate(QueryId qid, ExprId eid, std::size_t depth,
                                           std::size_t &visits) {
  c.stop();
  if (depth >= std::min<std::size_t>(c.options.maxDepth, 64) ||
      ++visits > c.options.maxNodes * 4)
    return {};
  const auto &e = exprAt(logical, qid, eid);
  if (e.extraOrEmpty().unresolvedBooleanName) return {};
  if (e.kind == ModelExprKind::Boolean)
    return uppercase(e.value) == "TRUE" ? 1 : 0;
  if (nullConstant(e))
    return -1;
  auto scalar = [&](const ModelExpression &value)
      -> std::optional<std::pair<int, std::string>> {
    if (value.extraOrEmpty().unresolvedBooleanName) return {};
    if (nullConstant(value))
      return std::pair<int, std::string>{-1, {}};
    if (value.kind == ModelExprKind::Boolean)
      return std::pair<int, std::string>{
          0, uppercase(value.value) == "TRUE" ? "1" : "0"};
    if (value.kind == ModelExprKind::String) {
      // A product can change empty-string semantics with the selected database mode.
      // Only a proven non-null literal can be folded through IS NULL here.
      if (value.value.empty() &&
          logical.program.types.get(value.sqlType).nullability != Nullability::NotNull)
        return {};
      return std::pair<int, std::string>{2, {}};
    }
    if (value.kind != ModelExprKind::Number || value.value.empty() ||
        value.value.size() > 18 ||
        value.value.find_first_not_of("0123456789") != std::string::npos)
      return {};
    auto first = value.value.find_first_not_of('0');
    return std::pair<int, std::string>{
        1, first == std::string::npos ? "0" : value.value.substr(first)};
  };
  const auto dialect = logical.program.sourceDialect;
  if (e.kind == ModelExprKind::Number &&
      optimizerDialectPolicy(logical.program.sourceProfile()).usesZeroOneBooleanComparison)
    if (auto value = scalar(e))
      return value->second == "0" ? 0 : 1;
  if (compiler::oracleLnnvl(logical.program.sourceProfile(), e) ||
      (optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql && e.kind == ModelExprKind::TruthTest &&
       e.value == "IS NOT TRUE" && e.operands.size() == 1)) {
    const auto state = constantPredicate(qid, e.operands.front(), depth + 1, visits);
    if (!state) return {};
    return *state == 1 ? 0 : 1;
  }
  if (optimizerDialectPolicy(logical.program.sourceProfile()).isExactOracle &&
      e.kind == ModelExprKind::In && !e.query && e.operands.size() >= 2 &&
      (e.value == "IN" || e.value == "NOT IN")) {
    // A matching item wins over NULL. Validate the entire list before
    // folding, including terms after the first match that could throw.
    const auto &q = query(qid);
    std::optional<std::int64_t> key;
    bool matched = false, unknown = false;
    for (std::size_t i = 0; i < e.operands.size(); ++i) {
      if (++visits > c.options.maxNodes * 4) return {};
      if ((i & 63u) == 0) c.stop();
      const auto id = e.operands[i];
      if (nullConstant(q.expressions.at(id))) { unknown = true; continue; }
      const auto value = compiler::exactSignedIntegerLiteral(q, id);
      if (!value) return {};
      if (!i) key = value;
      else if (key == value) matched = true;
    }
    if (!matched && unknown) return -1;
    return matched == (e.value == "IN") ? 1 : 0;
  }
  if (e.kind == ModelExprKind::Unary && e.value == "NOT" &&
      e.operands.size() == 1) {
    auto value = constantPredicate(qid, e.operands[0], depth + 1, visits);
    return value ? std::optional<int>{*value < 0 ? -1 : 1 - *value}
                 : std::nullopt;
  }
  if (e.kind == ModelExprKind::IsNull && e.operands.size() == 1 &&
      (e.value == "IS NULL" || e.value == "IS NOT NULL")) {
    const auto &input = exprAt(logical, qid, e.operands[0]);
    if (input.kind == ModelExprKind::Interval && compiler::exactQualifiedInterval(logical.program.sourceProfile(), input))
      return e.value == "IS NOT NULL" ? 1 : 0;
    if (input.kind == ModelExprKind::TypedLiteral && compiler::portableDamengTemporalLiteral(logical.program, input))
      return e.value == "IS NOT NULL" ? 1 : 0;
    if (input.kind == ModelExprKind::Call) {
      const auto policy = compiler::extremumNulls(logical.program.sourceProfile());
      if (policy != compiler::ExtremumNulls::Unspecified &&
          (!optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql || postgresOperatorsUnshadowed(logical, qid))) {
        if (const auto facts = compiler::integerExtremum(logical.program.sourceProfile(), query(qid), input))
          return facts->resultIsNull == (e.value == "IS NULL") ? 1 : 0;
      }
      if (optimizerDialectPolicy(logical.program.sourceProfile()).isExactSqlServer &&
          input.name.size() == 1 && (input.nameQuoted.empty() || !input.nameQuoted.front()) &&
          !input.routineResolved && !input.extraOrEmpty().window && !input.distinct && uppercase(input.name.front()) == "CHOOSE") {
        const auto &q = query(qid);
        const auto position = compiler::sqlServerChoicePosition(q, input);
        if (!position || !compiler::sqlServerIntegerChoices(q, input)) return {};
        const bool isNull = !*position || nullConstant(q.expressions.at(input.operands[*position]));
        return isNull == (e.value == "IS NULL") ? 1 : 0;
      }
      if (const auto parts = compiler::sqlServerConstructedValue(logical.program, query(qid), input))
        return parts->isNull == (e.value == "IS NULL") ? 1 : 0;
      if (compiler::oracleCalendarDate(logical.program, query(qid), input) ||
          compiler::oracleRoundedNumber(logical.program, query(qid), input) ||
          compiler::postgresCalendarInteger(logical.program, query(qid), input) ||
          compiler::mySqlCalendarInteger(logical.program, query(qid), input) ||
          compiler::mySqlCalendarDate(logical.program, query(qid), input) ||
          compiler::damengTemporalValue(logical.program, query(qid), input) ||
          compiler::damengCalendarInteger(logical.program, query(qid), input) ||
          compiler::sqlServerCalendarInteger(logical.program, query(qid), input))
        return e.value == "IS NOT NULL" ? 1 : 0;
      if (const auto proof = compiler::oracleLiteralNullResult(logical.program.sourceProfile(), query(qid), input))
        return proof->value.has_value() == (e.value == "IS NOT NULL") ? 1 : 0;
      if (const auto decoded = compiler::literalDecode(logical.program.sourceProfile(), query(qid), input))
        return decoded->resultIsNull == (e.value == "IS NULL") ? 1 : 0;
      const auto chosen = compiler::literalNullChoice(logical.program.sourceProfile(), query(qid), input);
      if (!chosen) return {};
      const bool isNull = nullConstant(exprAt(logical, qid, *chosen));
      return (e.value == "IS NOT NULL" ? !isNull : isNull) ? 1 : 0;
    }
    auto value = scalar(input);
    if (!value)
      return {};
    const bool isNull = value->first == -1;
    return (e.value == "IS NOT NULL" ? !isNull : isNull) ? 1 : 0;
  }
  if (e.kind != ModelExprKind::Binary || e.operands.size() != 2)
    return {};
  if (e.value == "AND" || e.value == "OR") {
    auto a = constantPredicate(qid, e.operands[0], depth + 1, visits);
    if (!a) return {};
    auto b = constantPredicate(qid, e.operands[1], depth + 1, visits);
    if (!b) return {};
    if (e.value == "AND") return *a == 0 || *b == 0 ? 0 : *a < 0 || *b < 0 ? -1 : 1;
    return *a == 1 || *b == 1 ? 1 : *a < 0 || *b < 0 ? -1 : 0;
  }
  if (optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql && !postgresOperatorsUnshadowed(logical, qid)) return {};
  const bool nullSafe = compiler::nullComparison(e.value) != compiler::NullComparison::None;
  if (!nullSafe && e.value != "=" && e.value != "<>" && e.value != "<" &&
      e.value != ">" && e.value != "<=" && e.value != ">=") return {};
  const auto compare = [&](int comparison) {
    if (e.value == "=" || e.value == "NULL_SAFE_EQUAL" || e.value == "IS NOT DISTINCT FROM")
      return comparison == 0 ? 1 : 0;
    if (e.value == "<>" || e.value == "IS DISTINCT FROM") return comparison != 0 ? 1 : 0;
    if (e.value == "<") return comparison < 0 ? 1 : 0;
    if (e.value == ">") return comparison > 0 ? 1 : 0;
    if (e.value == "<=") return comparison <= 0 ? 1 : 0;
    return comparison >= 0 ? 1 : 0;
  };
  const auto &q = query(qid);
  const auto &left = q.expressions.at(e.operands[0]), &right = q.expressions.at(e.operands[1]);
  if (left.kind == ModelExprKind::Interval && right.kind == ModelExprKind::Interval && !nullSafe) {
    const auto profile = logical.program.sourceProfile();
    const auto a = compiler::exactQualifiedInterval(profile, left);
    const auto b = compiler::exactQualifiedInterval(profile, right);
    if (!a || !b || a->leading != b->leading || a->trailing != b->trailing) return {};
    // For matching ranges, every subfield is bounded and has the same
    // sign as the leading field. Signed tuple order is interval order.
    return compare(a->components < b->components ? -1 : a->components > b->components ? 1 : 0);
  }
  if (optimizerDialectPolicy(logical.program.sourceProfile()).usesSqlServerAnsiNullsContext && !nullSafe &&
      left.kind == ModelExprKind::Call && right.kind == ModelExprKind::Call) {
    const auto a = compiler::sqlServerConstructedValue(logical.program, q, left);
    const auto b = compiler::sqlServerConstructedValue(logical.program, q, right);
    if (a && b && !a->isNull && !b->isNull && a->result == b->result)
      return compare(a->fields < b->fields ? -1 : a->fields > b->fields ? 1 : 0);
  }
  if (optimizerDialectPolicy(logical.program.sourceProfile()).isExactOracle && !nullSafe &&
      (left.kind == ModelExprKind::Call || right.kind == ModelExprKind::Call)) {
    const auto a = compiler::oracleCalendarDate(logical.program, q, left);
    const auto b = compiler::oracleCalendarDate(logical.program, q, right);
    if (a && b) return compare(a->compare(*b));
    if (const auto order = compiler::compareOracleRounding(logical.program, q, left, right))
      return compare(*order);
  }
  if (optimizerDialectPolicy(logical.program.sourceProfile()).isExactMySql &&
      logical.program.types.get(left.sqlType).family == TypeFamily::Date &&
      logical.program.types.get(right.sqlType).family == TypeFamily::Date) {
    visits += left.operands.size() + right.operands.size();
    if (visits > c.options.maxNodes * 4) return {};
    const auto a = compiler::mySqlCalendarDate(logical.program, q, left);
    const auto b = compiler::mySqlCalendarDate(logical.program, q, right);
    if (!a || !b) return {};
    // Both are non-null DATE values validated as fixed-width YYYY-MM-DD.
    // Lexicographic order is calendar order, with no string coercions.
    return compare(a->compare(*b));
  }
  if (logical.program.sourceExtension == SqlExtension::Dameng && !nullSafe &&
      (left.kind == ModelExprKind::TypedLiteral || left.kind == ModelExprKind::Call) &&
      (right.kind == ModelExprKind::TypedLiteral || right.kind == ModelExprKind::Call) &&
      logical.program.types.get(left.sqlType).family == logical.program.types.get(right.sqlType).family &&
      (logical.program.types.get(left.sqlType).family == compiler::TypeFamily::Date ||
       logical.program.types.get(left.sqlType).family == compiler::TypeFamily::Timestamp ||
       logical.program.types.get(left.sqlType).family == compiler::TypeFamily::Time)) {
    const auto a = compiler::damengTemporalValue(logical.program, q, left);
    const auto b = compiler::damengTemporalValue(logical.program, q, right);
    if (!a || !b) return {};
    // The tuple comparison uses normalized fractional seconds, not the
    // text spelling. No string collation or date-to-timestamp cast.
    return compare(a->fields < b->fields ? -1 : a->fields > b->fields ? 1 : 0);
  }
  if (left.kind == ModelExprKind::Call || right.kind == ModelExprKind::Call) {
    // Do not compare a propagated NULL or a collation-sensitive value.
    // Keep the comparison in the signed, cross-engine integer range.
    const auto constant = [&](ExprId id) -> std::optional<std::int64_t> {
      const auto &arg = q.expressions.at(id);
      if (arg.kind == ModelExprKind::Call) {
        visits += arg.operands.size();
        if (visits > c.options.maxNodes * 4) return {};
        if (const auto date = compiler::postgresCalendarInteger(logical.program, q, arg)) return date;
        if (const auto date = compiler::mySqlCalendarInteger(logical.program, q, arg)) return date;
        if (const auto date = compiler::damengCalendarInteger(logical.program, q, arg)) return date;
        if (const auto date = compiler::sqlServerCalendarInteger(logical.program, q, arg)) return date;
        if (const auto proof = compiler::oracleLiteralNullResult(logical.program.sourceProfile(), q, arg))
          return proof->value;
        const auto facts = compiler::integerExtremum(logical.program.sourceProfile(), q, arg);
        return facts ? facts->constant : std::nullopt;
      }
      return compiler::portableIntegerLiteral(q, id);
    };
    const auto a = constant(e.operands.front()), b = constant(e.operands.back());
    if (!a || !b) return {};
    return compare(*a < *b ? -1 : *a > *b ? 1 : 0);
  }
  const auto a = scalar(left), b = scalar(right);
  if (!a || !b)
    return {};
  if (optimizerDialectPolicy(logical.program.sourceProfile()).supportsNullSafeEqualityOnNullLiteral && nullSafe && b->first == 0) {
    if (a->first == 2) return {};
    const bool equal = a->first >= 0 && (a->second != "0") == (b->second != "0");
    return (e.value == "IS DISTINCT FROM" ? !equal : equal) ? 1 : 0;
  }
  if (a->first < 0 || b->first < 0) {
    const bool equal = a->first == b->first;
    if (e.value == "=" || e.value == "<>") {
      const auto ansiNulls = standardNullEquality(qid);
      if (!ansiNulls) return {};
      if (!*ansiNulls) return (e.value == "=" ? equal : !equal) ? 1 : 0;
    }
    if (!nullSafe)
      return -1;
    return (e.value == "IS DISTINCT FROM" ? !equal : equal) ? 1 : 0;
  }
  if (a->first != b->first || a->first == 2)
    return {};
  const int comparison = a->second.size() != b->second.size()
                             ? (a->second.size() < b->second.size() ? -1 : 1)
                         : a->second == b->second ? 0
                         : a->second < b->second  ? -1
                                                  : 1;
  return compare(comparison);
}

std::optional<int> Memo::constantPredicate(RexId ref) {
  if (!rexExprFlags(logical, ref).hasModel) return evaluateConstantTruth(c, ref);
  const auto key = rexProvenance(logical, ref);
  if (const auto found = constantTruths.find(key); found != constantTruths.end())
    return found->second;
  std::size_t visits = 0;
  auto value = constantPredicate(key.first, key.second, 0, visits);
  if (!value) value = evaluateConstantTruth(c, ref);
  c.charge(96);
  constantTruths.emplace(key, value);
  return value;
}

Truth Memo::truth(RexId ref, std::size_t depth) {
  c.stop();
  if (depth >= c.options.maxDepth) return {};
  if (!rexExprFlags(logical, ref).hasModel) return rexTruth(ref, {}, depth);
  const auto [qid, eid] = rexProvenance(logical, ref);
  const auto &e = exprAt(logical, qid, eid);
  if (e.extraOrEmpty().unresolvedBooleanName) return {};
  if (auto value = constantPredicate(ref))
    return {*value == 1 ? 1. : 0., *value == 0 ? 1. : 0., false};
  auto toRex = [&](ExprId id) { return rexForModelExpr(logical, qid, id); };
  auto child = [&](ExprId id) { return truth(toRex(id), depth + 1); };
  if (e.kind == ModelExprKind::Boolean)
    return uppercase(e.value) == "TRUE" ? Truth{1, 0, false}
                                        : Truth{0, 1, false};
  if (e.kind == ModelExprKind::Null)
    return {0, 0, false};
  if (e.kind == ModelExprKind::Number) {
    try {
      const auto n = std::stold(e.value);
      if (std::isfinite(n))
        return n == 0 ? Truth{0, 1, false} : Truth{1, 0, false};
    } catch (const std::exception &) {
    }
  }
  if (e.kind == ModelExprKind::In && !e.query && !e.operands.empty()) {
    bool null = false, known = true;
    std::set<std::string> values;
    for (std::size_t i = 1; i < e.operands.size(); ++i) {
      const auto &value = exprAt(logical, qid, e.operands[i]);
      null |= nullConstant(value);
      if (!nullConstant(value) &&
          (value.kind == ModelExprKind::Number || value.kind == ModelExprKind::String ||
           value.kind == ModelExprKind::Boolean))
        values.insert(std::to_string(int(value.kind)) + ":" + value.value);
      else if (!nullConstant(value))
        known = false;
    }
    if (null && standardNullEquality(qid) != true) return {};
    if (known)
      if (auto col = resolveColumn(logical, toRex(e.operands[0]))) {
        const auto nonNull = 1 - nullFraction(*col);
        const auto *cs = findColumnStats(*col);
        if (cs && !cs->mcv.empty()) {
          double totalProb = 0.0;
          bool mcvAssumed = false;
          for (std::size_t i = 1; i < e.operands.size(); ++i) {
            if (const auto key = literalKey(toRex(e.operands[i]))) {
              bool itemAssumed = false;
              if (const auto p = mcvEqualitySelectivity(*col, *key, nonNull, itemAssumed)) {
                totalProb += *p;
                mcvAssumed |= itemAssumed;
              }
            }
          }
          totalProb = std::clamp(totalProb, 0.0, nonNull);
          Truth out{totalProb, null ? 0 : nonNull - totalProb, mcvAssumed};
          if (e.value == "NOT IN")
            std::swap(out.yes, out.no);
          return out;
        }
        const auto equal =
            nonNull * std::min(1., double(values.size()) / ndv(*col).first);
        Truth out{equal, null ? 0 : nonNull - equal, true};
        if (e.value == "NOT IN")
          std::swap(out.yes, out.no);
        return out;
      }
  }
  if (e.kind == ModelExprKind::Between && !e.query && e.operands.size() == 3) {
    auto col = resolveColumn(logical, toRex(e.operands[0]));
    auto low = numericLiteral(toRex(e.operands[1]));
    auto high = numericLiteral(toRex(e.operands[2]));
    if (col && low && high) {
      const double nonNull = 1.0 - nullFraction(*col);
      if (*low > *high) {
        Truth emptyRange{0.0, nonNull, !knownNullFraction(*col)};
        if (e.value == "NOT BETWEEN")
          std::swap(emptyRange.yes, emptyRange.no);
        return emptyRange;
      }
      const auto *cs = findColumnStats(*col);
      if (cs && !cs->histogram.empty()) {
        const double hi = histogramCdf(*cs, *high, true);
        const double lo = histogramCdf(*cs, *low, false);
        const double inRange = std::clamp(hi - lo, 0.0, nonNull);
        const auto &t = table(col->query, col->table);
        Truth out{inRange, std::max(0.0, nonNull - inRange),
                  t.source == StatisticsSource::Assumed};
        if (e.value == "NOT BETWEEN")
          std::swap(out.yes, out.no);
        return out;
      }
    }
  }
  if (e.kind == ModelExprKind::Binary && e.operands.size() == 2) {
    if (e.value == "AND" || e.value == "OR") {
      auto a = child(e.operands[0]), b = child(e.operands[1]);
      if (e.value == "AND")
        return {a.yes * b.yes, a.no + b.no - a.no * b.no, true};
      return {a.yes + b.yes - a.yes * b.yes, a.no * b.no, true};
    }
    const auto &left = exprAt(logical, qid, e.operands[0]),
               &right = exprAt(logical, qid, e.operands[1]);
    const auto a = resolveColumn(logical, toRex(e.operands[0])),
               b = resolveColumn(logical, toRex(e.operands[1]));
    const bool hasNullLiteral = nullConstant(left) || nullConstant(right);
    const bool plainEquality = e.value == "=" || e.value == "<>" || e.value == "!=";
    const auto ansiNulls = hasNullLiteral && plainEquality ? standardNullEquality(qid) : std::optional<bool>{true};
    if (!ansiNulls) return {};
    const auto comparison = compiler::nullComparison(e.value);
    const bool distinct = comparison == compiler::NullComparison::Different || (!*ansiNulls && e.value != "=");
    const bool nullSafe = comparison != compiler::NullComparison::None || !*ansiNulls;
    auto polarity = [&](Truth value) {
      if (distinct)
        std::swap(value.yes, value.no);
      return value;
    };
    if (optimizerDialectPolicy(logical.program.sourceProfile()).supportsNullSafeEqualityOnNullLiteral && nullSafe &&
        right.kind == ModelExprKind::Boolean && !right.extraOrEmpty().unresolvedBooleanName && a) {
      const auto estimate = (1 - nullFraction(*a)) * .5;
      return polarity({estimate, 1 - estimate, true});
    }
    if (hasNullLiteral) {
      if (!nullSafe)
        return {0, 0, false};
      if (nullConstant(left) && nullConstant(right))
        return polarity({1, 0, false});
      const auto col = a ? a : b;
      if (col) {
        auto n = nullFraction(*col);
        return polarity({n, 1 - n, !knownNullFraction(*col)});
      }
      auto &other = nullConstant(left) ? right : left;
      if (other.kind == ModelExprKind::Number || other.kind == ModelExprKind::String ||
          other.kind == ModelExprKind::Boolean)
        return polarity({0, 1, false});
      return polarity({.1, .9, true});
    }
    if (e.value == "=" || e.value == "<>" || e.value == "!=" || nullSafe) {
      Truth out{.1, nullSafe ? .9 : .8, true};
      if (a || b) {
        const auto col = a ? *a : *b;
        auto d = ndv(col);
        auto n = nullFraction(col);
        auto nonNull = 1 - n;
        out = {nonNull / d.first, nonNull - nonNull / d.first,
               d.second || !knownNullFraction(col)};
        if (a && b && sameColumn(*a, *b))
          out = nullSafe ? Truth{1, 0, false}
                         : Truth{nonNull, 0, !knownNullFraction(col)};
        else if (a && b) {
          const auto bd = ndv(*b);
          auto bn = nullFraction(*b);
          nonNull = (1 - n) * (1 - bn);
          const auto equal = nonNull / std::max(d.first, bd.first);
          out = {equal, nonNull - equal,
                 true}; // Independence remains a hypothesis.
          if (nullSafe) {
            out.yes += n * bn;
            out.no = 1 - out.yes;
          }
        } else {
          const ExprId litExpr = a ? e.operands[1] : e.operands[0];
          bool mcvAssumed = false;
          if (const auto mcvProb = advancedColumnPredicateSelectivity(
                  col, "=", toRex(litExpr), mcvAssumed)) {
            out = {*mcvProb, std::max(0.0, nonNull - *mcvProb), mcvAssumed};
            if (nullSafe) {
              out.no = 1 - out.yes;
            }
          } else if (nullSafe) {
            out.no = 1 - out.yes;
          }
        }
      } else if (left.kind == ModelExprKind::Number &&
                 right.kind == ModelExprKind::Number && left.value == right.value)
        out = {1, 0, false};
      if (e.value == "<>" || e.value == "!=" || distinct)
        std::swap(out.yes, out.no);
      return out;
    }
    if (e.value == "<" || e.value == ">" || e.value == "<=" ||
        e.value == ">=") {
      double nonNull = 1;
      if (a)
        nonNull *= 1 - nullFraction(*a);
      if (b && (!a || !sameColumn(*a, *b)))
        nonNull *= 1 - nullFraction(*b);
      if (a && b && sameColumn(*a, *b))
        return (e.value == "<=" || e.value == ">=")
                   ? Truth{nonNull, 0, !knownNullFraction(*a)}
                   : Truth{0, nonNull, !knownNullFraction(*a)};
      if (a && !b) {
        bool histAssumed = false;
        if (const auto p = advancedColumnPredicateSelectivity(
                *a, e.value, toRex(e.operands[1]), histAssumed))
          return {*p, std::max(0.0, nonNull - *p), histAssumed};
      } else if (b && !a) {
        const std::string flipped = e.value == "<" ? ">"
                                  : e.value == "<=" ? ">="
                                  : e.value == ">" ? "<" : "<=";
        bool histAssumed = false;
        if (const auto p = advancedColumnPredicateSelectivity(
                *b, flipped, toRex(e.operands[0]), histAssumed))
          return {*p, std::max(0.0, nonNull - *p), histAssumed};
      }
      return {nonNull / 3, nonNull * 2 / 3, true};
    }
    if (e.value == "LIKE" || e.value == "NOT LIKE" || e.value == "ILIKE" ||
        e.value == "NOT ILIKE") {
      const auto nonNull = a ? 1 - nullFraction(*a) : .9;
      return (e.value == "LIKE" || e.value == "ILIKE")
                 ? Truth{nonNull * .1, nonNull * .9, true}
                 : Truth{nonNull * .9, nonNull * .1, true};
    }
  }
  if ((e.kind == ModelExprKind::Unary || e.kind == ModelExprKind::IsNull) &&
      e.operands.size() == 1) {
    if (e.value == "NOT") {
      auto v = child(e.operands[0]);
      std::swap(v.yes, v.no);
      return v;
    }
    if (e.value == "IS NULL" || e.value == "IS NOT NULL") {
      double fraction = .1;
      bool assumed = true;
      if (auto col = resolveColumn(logical, toRex(e.operands[0]))) {
        fraction = nullFraction(*col);
        assumed = !knownNullFraction(*col);
      } else {
        const auto &operand = exprAt(logical, qid, e.operands[0]);
        if (nullConstant(operand)) {
          fraction = 1;
          assumed = false;
        } else if (operand.kind == ModelExprKind::Number ||
                   operand.kind == ModelExprKind::String ||
                   (operand.kind == ModelExprKind::Boolean && !operand.extraOrEmpty().unresolvedBooleanName)) {
          fraction = 0;
          assumed = false;
        }
      }
      return e.value == "IS NULL" ? Truth{fraction, 1 - fraction, assumed}
                                  : Truth{1 - fraction, fraction, assumed};
    }
  }
  return {};
}

std::pair<double, bool> Memo::selectivity(RexId ref) {
  auto value = truth(ref);
  return {std::clamp(value.yes, 0., 1.), value.assumed};
}

Truth Memo::rexTruth(RexId id, const std::vector<ColumnRef> &inputOutputs, std::size_t depth) {
  c.stop();
  if (id == 0 || id >= logical.rex.nodes.size() || depth >= c.options.maxDepth)
    return {};
  const auto &rn = logical.rex.get(id);
  const auto resolveRexCol = [&](RexId rid) -> std::optional<ColumnRef> {
    const auto &node = logical.rex.get(rid);
    if (node.kind == RexKind::InputRef) { if (node.column && !node.column->name.empty()) return *node.column; if (node.inputOrdinal < inputOutputs.size()) return inputOutputs[node.inputOrdinal]; }
    if (node.kind == RexKind::ModelRef && node.modelRef.query && node.modelRef.expression)
      return resolveColumn(logical, rid);
    return std::nullopt;
  };
  switch (rn.kind) {
  case RexKind::Boolean:
    return rn.boolValue ? Truth{1.0, 0.0, false} : Truth{0.0, 1.0, false};
  case RexKind::Null:
    return {0.0, 0.0, false};
  case RexKind::Not: {
    if (rn.args.size() != 1) return {};
    auto v = rexTruth(rn.args.front(), inputOutputs, depth + 1);
    std::swap(v.yes, v.no);
    return v;
  }
  case RexKind::And: {
    std::vector<RexId> flatTerms;
    logical.rex.collectConjuncts(id, flatTerms);
    return rexAndTruth(flatTerms, inputOutputs, depth);
  }
  case RexKind::Or: {
    double notYes = 1.0, no = 1.0;
    bool assumed = false;
    for (const RexId arg : rn.args) {
      const auto sub = rexTruth(arg, inputOutputs, depth + 1);
      notYes *= (1.0 - sub.yes);
      no *= sub.no;
      assumed |= sub.assumed;
    }
    return {1.0 - notYes, no, assumed};
  }
  case RexKind::IsNull:
  case RexKind::IsNotNull: {
    if (rn.args.size() != 1) return {};
    const auto &arg = logical.rex.get(rn.args.front());
    double frac = 0.1;
    bool assumed = true;
    if (arg.kind == RexKind::InputRef &&
        ((arg.column && !arg.column->name.empty()) || arg.inputOrdinal < inputOutputs.size())) {
      const auto &col = (arg.column && !arg.column->name.empty()) ? *arg.column : inputOutputs[arg.inputOrdinal];
      frac = nullFraction(col);
      assumed = !knownNullFraction(col);
    } else if (arg.kind == RexKind::Null) {
      frac = 1.0;
      assumed = false;
    } else if (arg.kind == RexKind::Int64 || arg.kind == RexKind::Double ||
               arg.kind == RexKind::String || arg.kind == RexKind::Boolean) {
      frac = 0.0;
      assumed = false;
    } else if (arg.kind == RexKind::ModelRef && arg.modelRef.query && arg.modelRef.expression) {
      const auto &operand = exprAt(logical, arg.modelRef.query, arg.modelRef.expression);
      if (nullConstant(operand)) {
        frac = 1.0;
        assumed = false;
      } else if (const auto col = resolveColumn(logical, rn.args.front())) {
        frac = nullFraction(*col);
        assumed = !knownNullFraction(*col);
      } else if (operand.kind == ModelExprKind::Number || operand.kind == ModelExprKind::String ||
                 (operand.kind == ModelExprKind::Boolean && !operand.extraOrEmpty().unresolvedBooleanName)) {
        frac = 0.0;
        assumed = false;
      }
    }
    return rn.kind == RexKind::IsNull ? Truth{frac, 1.0 - frac, assumed}
                                      : Truth{1.0 - frac, frac, assumed};
  }
  case RexKind::InList: {
    if (rn.args.size() < 2) return {};
    const auto colOpt = resolveRexCol(rn.args.front());
    if (!colOpt) return {};
    const auto &col = *colOpt;
    const double nonNull = 1.0 - nullFraction(col);
    bool hasNull = false;
    std::size_t nonNullCount = 0;
    for (std::size_t i = 1; i < rn.args.size(); ++i) {
      const auto &cand = logical.rex.get(rn.args[i]);
      if (cand.kind == RexKind::Null ||
          (cand.kind == RexKind::ModelRef && cand.modelRef.query && cand.modelRef.expression &&
           nullConstant(exprAt(logical, cand.modelRef.query, cand.modelRef.expression)))) {
        hasNull = true;
      } else {
        ++nonNullCount;
      }
    }
    const auto *cs = findColumnStats(col);
    if (cs && !cs->mcv.empty() && !hasNull) {
      double totalProb = 0.0;
      bool mcvAssumed = false;
      bool allKeys = true;
      for (std::size_t i = 1; i < rn.args.size(); ++i) {
        const auto &cand = logical.rex.get(rn.args[i]);
        std::optional<std::string> k;
        if (cand.kind == RexKind::String) k = cand.text;
        else if (cand.kind == RexKind::Boolean) k = cand.boolValue ? "true" : "false";
        else if (cand.kind == RexKind::Int64) k = std::to_string(cand.intValue);
        else if (cand.kind == RexKind::Double) k = cand.text;
        if (!k) { allKeys = false; break; }
        bool itemAssumed = false;
        if (const auto p = mcvEqualitySelectivity(col, *k, nonNull, itemAssumed)) {
          totalProb += *p;
          mcvAssumed |= itemAssumed;
        } else {
          allKeys = false;
          break;
        }
      }
      if (allKeys) {
        const double yes = std::clamp(totalProb, 0.0, nonNull);
        return {yes, std::max(0.0, nonNull - yes), mcvAssumed};
      }
    }
    const auto d = ndv(col);
    const double yes = nonNullCount == 0
        ? 0.0
        : std::clamp(nonNull * double(nonNullCount) / d.first, 0.0, nonNull);
    return {yes, hasNull ? 0.0 : std::max(0.0, nonNull - yes),
            d.second || !knownNullFraction(col)};
  }
  case RexKind::Binary: {
    if (rn.args.size() != 2) return {};
    const auto &ln = logical.rex.get(rn.args[0]);
    const auto &rn2 = logical.rex.get(rn.args[1]);
    const auto isRexNull = [&](RexId rid) {
      const auto &node = logical.rex.get(rid);
      return node.kind == RexKind::Null ||
             (node.kind == RexKind::ModelRef && node.modelRef.query && node.modelRef.expression &&
              nullConstant(exprAt(logical, node.modelRef.query, node.modelRef.expression)));
    };
    const auto &op = rn.text;
    const bool isEq = (op == "=");
    const bool isNeq = (op == "<>" || op == "!=");
    const bool isCmp = (op == "<" || op == "<=" || op == ">" || op == ">=");
    if ((isEq || isNeq || isCmp) && (isRexNull(rn.args[0]) || isRexNull(rn.args[1])))
      return {0.0, 0.0, false};
    if ((isEq || isNeq || isCmp) &&
        ln.kind == RexKind::Int64 && rn2.kind == RexKind::Int64) {
      bool res = false;
      if (op == "=") res = ln.intValue == rn2.intValue;
      else if (op == "<>" || op == "!=") res = ln.intValue != rn2.intValue;
      else if (op == "<") res = ln.intValue < rn2.intValue;
      else if (op == "<=") res = ln.intValue <= rn2.intValue;
      else if (op == ">") res = ln.intValue > rn2.intValue;
      else if (op == ">=") res = ln.intValue >= rn2.intValue;
      return res ? Truth{1.0, 0.0, false} : Truth{0.0, 1.0, false};
    }
    if (isEq || isNeq) {
      const auto ca = resolveRexCol(rn.args[0]);
      const auto cb = resolveRexCol(rn.args[1]);
      if (ca && cb) {
        const double nonNull = (1.0 - nullFraction(*ca)) * (1.0 - nullFraction(*cb));
        const double yes = sameColumn(*ca, *cb)
            ? (1.0 - nullFraction(*ca))
            : nonNull / std::max(ndv(*ca).first, ndv(*cb).first);
        Truth out{yes, std::max(0.0, nonNull - yes), !sameColumn(*ca, *cb) || !knownNullFraction(*ca)};
        if (isNeq) std::swap(out.yes, out.no);
        return out;
      }
      const auto isLit = [](const RexNode &n) {
        return n.kind == RexKind::Int64 || n.kind == RexKind::Double ||
               n.kind == RexKind::String || n.kind == RexKind::Boolean;
      };
      std::optional<ColumnRef> colOpt;
      const RexNode *valNode = nullptr;
      if (ca && isLit(rn2)) {
        colOpt = ca;
        valNode = &rn2;
      } else if (cb && isLit(ln)) {
        colOpt = cb;
        valNode = &ln;
      }
      if (colOpt && valNode) {
        const auto &col = *colOpt;
        const double nonNull = 1.0 - nullFraction(col);
        std::optional<std::string> k;
        if (valNode->kind == RexKind::String) k = valNode->text;
        else if (valNode->kind == RexKind::Boolean) k = valNode->boolValue ? "true" : "false";
        else if (valNode->kind == RexKind::Int64) k = std::to_string(valNode->intValue);
        else if (valNode->kind == RexKind::Double) k = valNode->text;
        Truth out;
        bool foundMcv = false;
        if (k) {
          bool mcvAssumed = false;
          if (const auto mp = mcvEqualitySelectivity(col, *k, nonNull, mcvAssumed)) {
            out = {*mp, std::max(0.0, nonNull - *mp), mcvAssumed};
            foundMcv = true;
          }
        }
        if (!foundMcv) {
          const auto d = ndv(col);
          out = {nonNull / d.first, nonNull - nonNull / d.first,
                 d.second || !knownNullFraction(col)};
        }
        if (isNeq) std::swap(out.yes, out.no);
        return out;
      }
      return {};
    }
    if (isCmp) {
      const auto ca = resolveRexCol(rn.args[0]);
      const auto cb = resolveRexCol(rn.args[1]);
      const auto isNumLit = [](const RexNode &n) {
        return n.kind == RexKind::Int64 || n.kind == RexKind::Double;
      };
      std::optional<ColumnRef> colOpt;
      const RexNode *valNode = nullptr;
      std::string effOp = op;
      if (ca && isNumLit(rn2)) {
        colOpt = ca;
        valNode = &rn2;
      } else if (cb && isNumLit(ln)) {
        colOpt = cb;
        valNode = &ln;
        effOp = (op == "<") ? ">" : (op == "<=") ? ">=" : (op == ">") ? "<" : "<=";
      }
      if (colOpt && valNode) {
        const auto &col = *colOpt;
        const double nonNull = 1.0 - nullFraction(col);
        const double num = valNode->kind == RexKind::Int64 ? double(valNode->intValue) : valNode->doubleValue;
        bool histAssumed = false;
        if (const auto hp = histogramRangeSelectivity(col, effOp, num, nonNull, histAssumed))
          return {*hp, std::max(0.0, nonNull - *hp), histAssumed};
        return {nonNull / 3.0, nonNull * 2.0 / 3.0, true};
      }
      return {};
    }
    return {};
  }
  case RexKind::ModelRef:
    return truth(id, depth + 1);
  default:
    return {};
  }
}

Truth Memo::rexAndTruth(const std::vector<RexId> &flatTerms,
                       const std::vector<ColumnRef> &inputOutputs,
                       std::size_t depth) {
  c.stop();
  if (depth >= c.options.maxDepth) return {};
  const auto resolveRexCol = [&](RexId rid) -> std::optional<ColumnRef> {
    const auto &node = logical.rex.get(rid);
    if (node.kind == RexKind::InputRef) { if (node.column && !node.column->name.empty()) return *node.column; if (node.inputOrdinal < inputOutputs.size()) return inputOutputs[node.inputOrdinal]; }
    if (node.kind == RexKind::ModelRef && node.modelRef.query && node.modelRef.expression)
      return resolveColumn(logical, rid);
    return std::nullopt;
  };
  struct BoundPair {
    ColumnRef col;
    std::optional<std::pair<double, bool>> low;
    std::optional<std::pair<double, bool>> high;
    std::vector<std::size_t> termIndices;
  };
  std::vector<BoundPair> ranges;
  auto findOrAddRange = [&](const ColumnRef &col) -> BoundPair & {
    for (auto &bp : ranges) {
      if (sameColumn(bp.col, col)) return bp;
    }
    ranges.push_back({col, {}, {}, {}});
    return ranges.back();
  };
  for (std::size_t ti = 0; ti < flatTerms.size(); ++ti) {
    const auto &tn = logical.rex.get(flatTerms[ti]);
    if (tn.kind != RexKind::Binary || tn.args.size() != 2) continue;
    const auto &op = tn.text;
    if (op != ">" && op != ">=" && op != "<" && op != "<=") continue;
    const auto &lhs = logical.rex.get(tn.args[0]);
    const auto &rhs = logical.rex.get(tn.args[1]);
    const auto ca = resolveRexCol(tn.args[0]), cb = resolveRexCol(tn.args[1]);
    auto numVal = [](const RexNode &n) -> std::optional<double> {
      if (n.kind == RexKind::Int64) return double(n.intValue);
      if (n.kind == RexKind::Double) return n.doubleValue;
      return std::nullopt;
    };
    std::optional<ColumnRef> col;
    std::optional<double> val;
    std::string effOp = op;
    if (ca && (val = numVal(rhs))) {
      col = ca;
    } else if (cb && (val = numVal(lhs))) {
      col = cb;
      effOp = (op == "<") ? ">" : (op == "<=") ? ">=" : (op == ">") ? "<" : "<=";
    }
    if (!col || !val) continue;
    auto &bp = findOrAddRange(*col);
    bp.termIndices.push_back(ti);
    if (effOp == ">" || effOp == ">=") {
      const bool inc = (effOp == ">=");
      if (!bp.low || *val > bp.low->first || (*val == bp.low->first && !inc))
        bp.low = std::pair{*val, inc};
    } else {
      const bool inc = (effOp == "<=");
      if (!bp.high || *val < bp.high->first || (*val == bp.high->first && !inc))
        bp.high = std::pair{*val, inc};
    }
  }
  std::vector<bool> consumed(flatTerms.size(), false);
  double yes = 1.0, notNo = 1.0;
  bool assumed = false;
  for (const auto &bp : ranges) {
    if (!bp.low || !bp.high) continue;
    const double nonNull = 1.0 - nullFraction(bp.col);
    if (bp.low->first > bp.high->first ||
        (bp.low->first == bp.high->first && (!bp.low->second || !bp.high->second))) {
      for (const auto ti : bp.termIndices) consumed[ti] = true;
      yes = 0.0;
      notNo *= (1.0 - nonNull);
      assumed |= !knownNullFraction(bp.col);
      continue;
    }
    const auto *cs = findColumnStats(bp.col);
    if (cs && !cs->histogram.empty()) {
      for (const auto ti : bp.termIndices) consumed[ti] = true;
      const double hi = histogramCdf(*cs, bp.high->first, bp.high->second);
      const double lo = histogramCdf(*cs, bp.low->first, !bp.low->second);
      const double inRange = std::clamp(hi - lo, 0.0, nonNull);
      const auto &t = table(bp.col.query, bp.col.table);
      yes *= inRange;
      notNo *= (1.0 - std::max(0.0, nonNull - inRange));
      assumed |= (t.source == StatisticsSource::Assumed);
    }
  }
  for (std::size_t ti = 0; ti < flatTerms.size(); ++ti) {
    if (consumed[ti]) continue;
    const auto sub = rexTruth(flatTerms[ti], inputOutputs, depth + 1);
    yes *= sub.yes;
    notNo *= (1.0 - sub.no);
    assumed |= sub.assumed;
  }
  return {yes, 1.0 - notNo, assumed};
}

std::pair<double, bool> Memo::rexSelectivity(RexId id, const std::vector<ColumnRef> &inputOutputs) {
  auto value = rexTruth(id, inputOutputs);
  return {std::clamp(value.yes, 0.0, 1.0), value.assumed};
}

double Memo::unpivotFactor(const RelNode &n,bool &assumed) {
  const auto &shape=*query(n.query).tables.at(*n.table).unpivot;
  if (shape.includeNulls.value_or(false)) return double(shape.inputOrdinals.size());
  const auto childId=n.inputs.front();
  const auto &child=node(childId);
  const auto *facts=properties(childId);
  std::set<std::string_view> knownNonNull;
  if (facts)
    for (const auto &column:facts->nonNullColumns)
      if (column.query==child.query && column.table==*n.table) knownNonNull.insert(column.name);
  std::map<std::string_view,double> nullFractions;
  if (child.kind==RelKind::Scan)
    for (const auto &column:table(child.query,*child.table).columns)
      if (column.nullFraction) nullFractions.emplace(column.name,*column.nullFraction);
  double factor=0;
  for (const auto &branch:shape.inputOrdinals) {
    c.stop();
    double allNull=1.;
    bool unknown=false;
    std::size_t uncertain=0;
    std::set<std::size_t> considered;
    for (auto ordinal:branch) {
      if (!considered.insert(ordinal).second) continue;
      const auto &field=child.outputs.at(ordinal);
      if (knownNonNull.count(field.name)) { allNull=0.; break; }
      if (const auto known=nullFractions.find(field.name);known!=nullFractions.end()) {
        allNull*=known->second;
        uncertain+=known->second>0 && known->second<1;
      } else {
        allNull*=.1;
        unknown=true;
      }
    }
    factor+=1.-allNull;
    assumed|=allNull>0 && (unknown || uncertain>1);
  }
  return factor;
}

double Memo::pivotRows(const RelNode &n,double inputRows,bool &assumed) {
  const auto &shape=*query(n.query).tables.at(*n.table).pivot;
  if (shape.groupingOrdinals.empty()) {
    const auto dialect=logical.program.sourceDialect;
    if (optimizerDialectPolicy(logical.program.sourceProfile()).singleRowEmptyAggregate || inputRows>0) return 1.;
    assumed=true;
    return 0.;
  }
  if (inputRows==0) return 0.;
  const auto childId=n.inputs.front();
  const auto &child=node(childId);
  const auto *facts=properties(childId);
  const auto grouped=[&](const auto &column) {
    return std::any_of(shape.groupingOrdinals.begin(),shape.groupingOrdinals.end(),
                       [&](auto index) { return sameColumn(child.outputs.at(index),column); });
  };
  if (facts && std::any_of(facts->uniqueKeys.begin(),facts->uniqueKeys.end(),[&](const auto &key) {
        return !key.empty() && std::all_of(key.begin(),key.end(),grouped);
      })) return inputRows;
  assumed|=shape.groupingOrdinals.size()>1;
  double rows=1.;
  for (auto index:shape.groupingOrdinals) {
    c.stop();
    const auto &field=child.outputs.at(index);
    const auto [values,estimated]=child.kind==RelKind::Scan?ndv(field):
        std::make_pair(std::max(1.,std::sqrt(inputRows)),true);
    const bool nonNull=facts && std::any_of(facts->nonNullColumns.begin(),facts->nonNullColumns.end(),
                                           [&](const auto &other) { return sameColumn(field,other); });
    assumed|=estimated || (!nonNull && (child.kind!=RelKind::Scan || !knownNullFraction(field)));
    const bool nullGroup=!nonNull && (child.kind!=RelKind::Scan || nullFraction(field)>0);
    rows=std::min(inputRows,rows*(values+nullGroup));
  }
  return rows;
}

Estimate Memo::estimate(const RelNode &n) {
  std::vector<Estimate> in;
  for (auto id : n.inputs)
    in.push_back(groups.at(intern(id)).estimate);
  Estimate out = in.empty() ? Estimate{} : in.front();
  for (const auto &input : in)
    out.assumed |= input.assumed;
  switch (n.kind) {
  case RelKind::Scan: {
    const auto &t = table(n.query, *n.table);
    return {t.rows, t.averageRowBytes, t.source == StatisticsSource::Assumed || t.rowBytesAssumed};
  }
  case RelKind::Values:
    return {double(n.valueCount), std::max(8.0, 16.0 * n.outputs.size()),
            false};
  case RelKind::TableFunction:
    return {8.0, std::max(8.0,16.0*n.outputs.size()), true};
  case RelKind::Sample:
    out.rows=bounded(out.rows*n.sampling->milliPercent/TableSampling::full);
    break;
  case RelKind::Unnest: {
    const auto literal=postgresIntegerArrayLiteral(logical,n.rexKeys.front(),4096);
    const auto query=postgresIntegerArrayQuery(logical,n);
    const bool direct=literal.status==IntegerArrayStatus::Ready;
    const double elements=direct?literal.elements.size():query?in.back().rows:8;
    return {bounded(out.rows*elements),std::max(8.,out.bytes+(n.withOrdinality?16:8)),
            out.assumed || (!direct && (!query || query->correlated))};
  }
  case RelKind::Series: {
    const auto rows=postgresIntegerSeriesRows(logical,n);
    return {bounded(out.rows*rows.value_or(1000)),std::max(8.,out.bytes+(n.withOrdinality?16:8)),
            out.assumed || !rows};
  }
  case RelKind::Match:
    return {bounded(out.rows*.1),std::max(8.,16.*n.outputs.size()),true};
  case RelKind::Unpivot:
    out.rows=bounded(out.rows*unpivotFactor(n,out.assumed));
    out.bytes=std::max(8.,16.*n.outputs.size());
    break;
  case RelKind::Pivot:
    out.rows=pivotRows(n,out.rows,out.assumed);
    out.bytes=std::max(8.,16.*n.outputs.size());
    break;
  case RelKind::WorkingTableScan: {
    const auto seed = groups.at(intern(n.workingSeed)).estimate;
    return {seed.rows, seed.bytes, true};
  }
  case RelKind::Calc:
    if (!n.rexKeys.empty()) out.bytes=std::max(8.,16.*n.outputs.size());
    [[fallthrough]];
  case RelKind::Filter:
    if (c.options.explainFeedback && !n.inputs.empty() && node(n.inputs.front()).kind == RelKind::Scan && node(n.inputs.front()).table) {
      const auto &sc = node(n.inputs.front());
      if (const auto r = matchFilterFeedbackRows(*c.options.explainFeedback, table(sc.query, *sc.table).name, out.rows)) {
        out.rows = bounded(*r); out.assumed = false; break;
      }
    }
    if (!n.rexPredicates.empty() && !n.inputs.empty()) {
      const auto &inputOutputs = node(n.inputs.front()).outputs;
      const QueryId pq = rexProvenance(logical, n.rexPredicates.front()).first;
      const bool groupingHavingSpecial = pq && !modelQuery(logical, pq).groupingSets.empty() &&
                                         modelQuery(logical, pq).having && node(n.inputs.front()).kind == RelKind::Aggregate;
      if (groupingHavingSpecial) { out.rows = bounded(out.rows * 0.33); out.assumed = true; }
      else {
        std::vector<RexId> allTerms;
        for (const RexId rid : n.rexPredicates) logical.rex.collectConjuncts(rid, allTerms);
        const auto t = rexAndTruth(allTerms, inputOutputs, 0);
        out.rows = bounded(out.rows * std::clamp(t.yes, 0.0, 1.0)); out.assumed |= t.assumed;
      }
    } else {
      for (auto p : n.rexPredicates) {
        const QueryId pq = rexProvenance(logical, p).first;
        const auto s = pq && !modelQuery(logical, pq).groupingSets.empty() && modelQuery(logical, pq).having &&
                       !n.inputs.empty() && node(n.inputs.front()).kind == RelKind::Aggregate
                           ? std::make_pair(.33, true) : selectivity(p);
        out.rows = bounded(out.rows * s.first); out.assumed |= s.second;
      }
    }
    break;
  case RelKind::SemiJoin: case RelKind::AntiJoin: case RelKind::MarkJoin: {
    if (in.size() != 2 || n.rexPredicates.size() != 1)
      c.fail(n.origin, "membership join requires two inputs and an equality key");
    if (n.kind == RelKind::MarkJoin) { out.rows = in[0].rows; out.bytes = in[0].bytes + 1; out.assumed = true; break; }
    const auto keys = membershipColumns(logical, n);
    if (!keys) c.fail(n.origin, "membership join has an invalid equality key");
    const auto inputNullFraction = [&](std::size_t side, const ColumnRef &key) {
      const auto *facts = properties(n.inputs[side]);
      if (facts && std::any_of(facts->nonNullColumns.begin(), facts->nonNullColumns.end(),
                               [&](const auto &column) { return sameColumn(column, key); })) return 0.0;
      return nullFraction(key);
    };
    const auto leftDistinct = ndv(keys->first).first;
    const auto leftNonNull = in[0].rows * (1.0 - inputNullFraction(0, keys->first));
    const auto rightNullFraction = inputNullFraction(1, keys->second);
    const auto rightNonNull = in[1].rows * (1.0 - rightNullFraction);
    const auto rightDistinct = std::min(ndv(keys->second).first, rightNonNull);
    // Marginal NDVs do not determine the overlap of the two key domains.
    // This rough coverage estimate is always marked as assumed.
    const auto matching = leftNonNull * std::min(1.0, rightDistinct / leftDistinct);
    if (n.kind == RelKind::SemiJoin) out.rows = matching;
    else if (in[1].rows > 0 && nullAwareAntiJoin(logical, n)) {
      // Assume independent right-key nulls for the estimate. At execution,
      // a single NULL rejects every unmatched left key and an empty right
      // input keeps all left rows, including those with NULL keys.
      out.rows = (leftNonNull - matching) * std::pow(1.0 - rightNullFraction, in[1].rows);
    } else out.rows = in[0].rows - matching;
    out.assumed = true;
    break;
  }
  case RelKind::Correlate:
  case RelKind::Join: {
    if (in.size() < 2) c.fail(n.origin, "join has fewer than two inputs");
    out.rows = bounded(in[0].rows * in[1].rows); out.bytes = in[0].bytes + in[1].bytes;
    bool calibratedJoin = false;
    if (c.options.explainFeedback && n.inputs.size() == 2) {
      std::vector<std::string> names;
      for (const auto id : tables(n.inputs[0])) names.push_back(table(id.first, id.second).name);
      for (const auto id : tables(n.inputs[1])) names.push_back(table(id.first, id.second).name);
      if (const auto r = matchJoinFeedbackRows(*c.options.explainFeedback, names)) {
        out.rows = bounded(*r); out.assumed = false; calibratedJoin = true;
      }
    }
    if (!calibratedJoin && !n.rexPredicates.empty() && n.inputs.size() == 2) {
      auto combined = node(n.inputs[0]).outputs; const auto &rOut = node(n.inputs[1]).outputs;
      combined.insert(combined.end(), rOut.begin(), rOut.end());
      std::vector<RexId> terms; for (const RexId rid : n.rexPredicates) logical.rex.collectConjuncts(rid, terms);
      const auto t = rexAndTruth(terms, combined, 0);
      out.rows = bounded(out.rows * std::clamp(t.yes, 0.0, 1.0)); out.assumed |= t.assumed;
    } else if (!calibratedJoin) {
      for (auto p : n.rexPredicates) { auto s = selectivity(p); out.rows = bounded(out.rows * s.first); out.assumed |= s.second; }
    }
    if (n.distinct || n.kind == RelKind::Correlate) out.assumed = true;
    if (n.join == JoinKind::Left) out.rows = std::max(out.rows, in[0].rows);
    else if (n.join == JoinKind::Right) out.rows = std::max(out.rows, in[1].rows);
    else if (n.join == JoinKind::Full) out.rows = std::max(out.rows, std::max(in[0].rows, in[1].rows));
    break;
  }
  case RelKind::SetOperation:
    if (in.size() < 2) c.fail(n.origin, "invalid set estimate input arity");
    out.bytes = in.front().bytes;
    for (const auto &input : in) out.bytes = std::max(out.bytes, input.bytes);
    if (n.setKind == SetKind::Union) {
      out.rows = 0; for (const auto &input : in) out.rows = bounded(out.rows + input.rows);
    } else if (n.setKind == SetKind::Intersect) {
      out.rows = in[0].rows; for (std::size_t i=1; i<in.size(); ++i) out.rows = std::min(out.rows, in[i].rows) * .5;
    } else out.rows = std::ldexp(in[0].rows,-static_cast<int>(in.size()-1));
    if (n.distinct) out.rows = std::min(out.rows, std::max(1.0, std::sqrt(std::max(0.0, out.rows)) * 4));
    out.assumed |= n.distinct || n.setKind != SetKind::Union;
    break;
  case RelKind::RepeatUnion:
    if (in.size() != 2) c.fail(n.origin, "repeat union requires two inputs");
    out.bytes = std::max(in[0].bytes, in[1].bytes);
    out.rows = bounded(in[0].rows + assumedRecursiveIterations * in[1].rows);
    out.assumed = true;
    break;
  case RelKind::Aggregate:
    if (!n.rexGroupingSets.empty()) {
      const auto inputRows=out.rows;
      out.rows=0;
      for (const auto &set:n.rexGroupingSets) {
        c.stop();
        double rows=1;
        for (auto key:set) {
          if (auto col=resolveColumn(logical,key)) {
            const auto distinct=ndv(*col);
            rows=bounded(rows*(distinct.first+(nullFraction(*col)>0?1:0)));
            out.assumed |= distinct.second;
          } else {
            rows=bounded(rows*std::max(1.,std::sqrt(inputRows)));out.assumed=true;
          }
        }
        // Each empty set contributes exactly one row, even on empty input.
        out.rows=bounded(out.rows+(set.empty()?1:std::min(inputRows,rows)));
      }
      // Marginal NDVs do not prove cross-column correlation/equivalence.
      out.assumed |= n.rexGroupingSets.size()>1;
      break;
    }
    if(n.distinct && !n.inputs.empty() && uniqueRows(n.inputs[0]))break;
    if (!n.distinct && !n.inputs.empty() && !n.rexKeys.empty() && n.rexKeys.size() <= 64 &&
        optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql) {
      std::vector<ColumnRef> groups;
      for (auto ref : n.rexKeys) {
        auto group = boundScalarColumn(logical, ref);
        if (!group || !signedIntegerBits(logical.program.types.get(rexExprSqlType(logical, ref)))) break;
        groups.push_back(std::move(*group));
      }
      if (const auto *facts = groups.size() == n.rexKeys.size() ? properties(n.inputs.front()) : nullptr)
        if (coversNonNullUniqueKey(*facts, groups)) break;
    }
    if (n.rexKeys.empty() && !n.distinct)
      out.rows = 1;
    else {
      double distinct = 1;
      for (auto k : n.rexKeys) {
        if (auto col = resolveColumn(logical, k)) {
          auto value = ndv(*col);
          distinct = bounded(
              distinct * (value.first + (nullFraction(*col) > 0 ? 1 : 0)));
          out.assumed |= value.second;
        } else {
          distinct = bounded(distinct * std::max(1.0, std::sqrt(out.rows)));
          out.assumed = true;
        }
      }
      out.rows = std::min(out.rows, distinct);
    }
    break;
  case RelKind::Coerce:
    for (const auto &cast : n.integerWidenings)
      out.bytes += (*logical.program.types.get(cast.target).bits -
                    *logical.program.types.get(cast.source).bits) / 8.;
    break;
  case RelKind::Project:
    if (!n.outputs.empty() &&
        std::none_of(n.outputs.begin(), n.outputs.end(),
                     [](const auto &col) { return col.name == "*"; }))
      out.bytes = std::max(8.0, 16.0 * n.outputs.size());
    break;
  case RelKind::Limit:
    if (n.rowOffset)
      out.rows = std::max(0.0, out.rows - *n.rowOffset);
    else
      out.assumed = true;
    if (n.rowLimit && (!n.withTies || *n.rowLimit == 0))
      out.rows = std::min(out.rows, *n.rowLimit);
    else if (!n.rexKeys.empty())
      out.assumed = true;
    break;
  default:
    break;
  }
  return out;
}

RelDigest Memo::digest(const RelNode &n) {
  RelDigest d;
  d.kind = n.kind;
  d.query = n.query;
  d.table = n.table;
  d.scanSource = n.scanSource;
  d.join = n.join;
  d.setKind = n.setKind;
  d.setAlgorithm = n.setAlgorithm;
  d.distinct = n.distinct;
  d.scalar = n.scalar;
  d.correlated = n.correlated;
  d.fixedOrder = n.fixedOrder;
  d.materialized = n.materialized;
  d.withTies = n.withTies;
  d.withOrdinality = n.withOrdinality;
  d.valueCount = n.valueCount;
  d.workingTableOf = n.workingTableOf;
  d.workingSeed = n.workingSeed;
  d.rowLimit = n.rowLimit;
  d.rowOffset = n.rowOffset;
  d.sampling = n.sampling;
  d.inputGroups.reserve(n.inputs.size());
  for (const auto input : n.inputs)
    d.inputGroups.push_back(intern(input));
  d.rexPredicates = n.rexPredicates;
  d.membershipKeys = n.membershipKeys;
  d.correlationKeys = n.correlationKeys;
  d.rexKeys = n.rexKeys;
  d.integerWidenings = n.integerWidenings;
  d.valueTypes = n.valueTypes;
  d.rexGroupingSets = n.rexGroupingSets;
  d.windowGroups = n.windowGroups;
  d.nonNullWindowSums = n.nonNullWindowSums;
  d.outputs = n.outputs;
  d.descending = n.descending;
  d.nullOrdering = n.nullOrdering;
  d.computeHash();
  if (d.approxBytes() > 256 * 1024)
    throw MemoLimit{};
  return d;
}

GroupId Memo::intern(RelId id) {
  c.stop();
  if (!id || id >= logical.nodes.size())
    c.fail({}, "invalid logical node reference");
  if (auto it = owner.find(id); it != owner.end())
    return it->second;
  const auto n = node(id);
  auto key = digest(n);
  if (auto found = interned.find(key); found != interned.end()) {
    owner[id] = found->second;
    return found->second;
  }
  if (groups.size() > c.options.maxGroups ||
      expressionCount >= c.options.maxExpressions)
    throw MemoLimit{};
  auto value = estimate(n);
  auto group = GroupId(groups.size());
  c.charge(sizeof(Group) + key.approxBytes() * 2 + 256);
  RowBounds bounds;if(const auto *proof=properties(id))bounds=proof->rows;
  value.rows=std::max(value.rows,double(bounds.minimum));
  if(bounds.maximum)value.rows=std::min(value.rows,double(*bounds.maximum));
  groups.push_back({id, {id}, {key}, value,bounds});
  owner[id] = group;
  interned.emplace(std::move(key), group);
  ++expressionCount;
  return group;
}

RelId Memo::make(RelNode n) {
  if (logical.nodes.size() >= c.options.maxNodes)
    throw MemoLimit{};
  c.chargeNode(n);
  logical.nodes.push_back(std::move(n));
  return RelId(logical.nodes.size() - 1);
}

bool Memo::equivalent(GroupId group, RelNode n, const std::string &rule,
                  RelId before, const std::string &reason) {
  c.stop();
  // Logical transformations may change operator shape, but the Memo
  // group represents a stable row contract. Physical traits are compared
  // only when implementing that contract.
  const auto &original=node(groups.at(group).original);
  if (n.outputs.size()!=original.outputs.size() ||
      !std::equal(n.outputs.begin(),n.outputs.end(),original.outputs.begin(),sameColumn))
    return false;
  auto key = digest(n);
  if (groups[group].digests.count(key))
    return false;
  if (expressionCount >= c.options.maxExpressions)
    throw MemoLimit{};
  auto id = make(std::move(n));
  c.charge(key.approxBytes() + reason.size() + rule.size() + sizeof(RuleEvent) +
           128);
  groups[group].alternatives.push_back(id);
  groups[group].digests.insert(std::move(key));
  owner[id] = group;
  ++expressionCount;
  if(const auto *proof=properties(id)) {
    auto &bounds=groups[group].bounds;
    bounds.minimum=std::max(bounds.minimum,proof->rows.minimum);
    if(proof->rows.maximum)bounds.maximum=bounds.maximum?std::min(*bounds.maximum,*proof->rows.maximum):proof->rows.maximum;
    if(bounds.maximum && bounds.minimum>*bounds.maximum)c.fail(node(id).origin,"equivalence rule conflicts with proved cardinality bounds");
    auto &estimate=groups[group].estimate;
    estimate.rows=std::max(estimate.rows,double(bounds.minimum));
    if(bounds.maximum)estimate.rows=std::min(estimate.rows,double(*bounds.maximum));
  }
  c.result.rules.push_back({rule, reason, group, before, id});
  return true;
}

void Memo::run() {
  GroupId root = 0;
  try {
    root = intern(logical.root);
    build(c.result.baseline, root, true);
    c.result.best = c.result.baseline;
  } catch (const PlannerBudget &) {
    c.fail(node(logical.root).origin,
           "memo budget too small to represent the original query");
  }
  std::set<std::pair<GroupId, RelId>> visited;
  try {
    c.result.heuristicRoot=runHep(c);
    if(c.result.heuristicRoot!=logical.root)
      equivalent(root,node(c.result.heuristicRoot),"HepProgram",logical.root,
                 "按配置顺序运行启发式规则，将已完成的等价结果交给 Volcano 成本选择");
    bool changed = true;
    while (changed) {
      changed = false;
      const auto before = expressionCount;
      for (GroupId group = 1; group < groups.size(); ++group) {
        for (std::size_t i = 0; i < groups[group].alternatives.size(); ++i) {
          auto rel = groups[group].alternatives[i];
          if (!visited.insert({group, rel}).second)
            continue;
          if (++c.result.memo.ruleMatches > c.options.maxRuleMatches)
            throw MemoLimit{};
          c.stop();
          rules(group, rel);
        }
      }
      changed = expressionCount != before;
    }
  } catch (const PlannerBudget &) {
    c.result.searchComplete = false;
    c.result.advice.push_back(
        {AdviceKind::SearchLimit, node(logical.root).origin,
         "本地搜索达到限额",
         "展示已纳入 Memo 的候选中找到的方案，不宣称全局最优。"});
  }
  try {
    build(c.result.best, root, false);
  } catch (const PlannerBudget &) {
    c.result.best = c.result.baseline;
    c.result.searchComplete = false;
    c.result.advice.push_back(
        {AdviceKind::SearchLimit,
         {},
         "物理候选达到限额",
         "回退到完整的基线计划；可缩小查询或提高分析预算。"});
  }
  if (c.options.explainFeedback)
    c.result.feedbackCalibratedNodes = markCalibratedPlanNodes(*c.options.explainFeedback, logical, c.result.best);
  c.result.memo.groups = groups.size() - 1;
  c.result.memo.logicalExpressions = expressionCount;
  c.result.memo.physicalExpressions = physicalCount;
}

} // namespace detail

using detail::Memo;

void searchMemo(PlannerContext &context) { Memo(context).run(); }
} // namespace quesail::sql::optimizer
