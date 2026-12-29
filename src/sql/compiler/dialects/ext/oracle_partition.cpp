#include "oracle_partition.hpp"
#include "parser.hpp"
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
using Method = OraclePartitionMethod;
constexpr std::uint32_t maxPartitions = 1048575;
constexpr std::size_t maxPartitionColumns = 16;
} // namespace

std::string_view oraclePartitionMethodName(Method method) {
  switch (method) {
  case Method::Range: return "RANGE";
  case Method::List: return "LIST";
  case Method::Hash: return "HASH";
  case Method::System: return "SYSTEM";
  case Method::Reference: return "REFERENCE";
  case Method::Unpartitioned: return {};
  }
  return {};
}

OraclePartitionKey<NamePart> Parser::oraclePartitionKey(const ModelDdl &ddl, bool subpartition) {
  OraclePartitionKey<NamePart> key;
  key.origin.begin = current().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BY"};
  expect("BY");
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"RANGE", "LIST", "HASH"};
    if (!subpartition && context_.options.oracleAtLeast(11)) {
      nameCompletionProbe_->keywords.emplace_back("SYSTEM");
      nameCompletionProbe_->keywords.emplace_back("REFERENCE");
    }
  }
  if (eat("RANGE")) key.method = Method::Range;
  else if (eat("LIST")) key.method = Method::List;
  else if (eat("HASH")) key.method = Method::Hash;
  else if (!subpartition && eat("SYSTEM")) {
    if (!context_.options.oracleAtLeast(11))
      fail("system partitioning requires Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    key.method = Method::System;
  } else if (!subpartition && eat("REFERENCE")) {
    if (!context_.options.oracleAtLeast(11))
      fail("reference partitioning requires Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    key.method = Method::Reference;
    expect("(");
    key.columns.push_back(namePart());
    expect(")");
  } else fail("expected an Oracle partition method");
  if (key.method != Method::System && key.method != Method::Reference) {
    expect("(");
    do {
      syntaxNode();
      if (key.columns.size() >= maxPartitionColumns)
        fail("an Oracle partition key permits at most 16 columns", DiagnosticCode::InvalidQueryShape);
      if (key.columns.size() >= context_.options.limits.columnsPerQuery)
        fail("partition key exceeds the local column limit", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) {
        auto &columns = nameCompletionProbe_->partitionKeyColumns.emplace();
        for (const auto &definition : ddl.definitions)
          columns.push_back(definition.name);
      }
      key.columns.push_back(namePart());
    } while (eat(","));
    expect(")");
    if (key.method == Method::List && key.columns.size() > 1 && !supportsOracleMultiColumnList(context_.options))
      fail("multicolumn list partitioning requires Oracle 12.2 or later", DiagnosticCode::UnsupportedVersion);
  }
  key.origin.end = previous().range.end;
  return key;
}

std::vector<NamePart> Parser::oraclePartitionTablespaces() {
  CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  expect("IN");
  expect("(");
  std::vector<NamePart> names;
  do {
    syntaxNode();
    if (names.size() >= context_.options.limits.columnsPerQuery)
      fail("partition tablespace list exceeds the local limit", DiagnosticCode::ResourceLimit);
    names.push_back(namePart());
  } while (eat(","));
  expect(")");
  return names;
}

void Parser::consumeDamengPartitionStorage() {
  if (context_.options.extension != SqlExtension::Dameng || !at("STORAGE") || !at("(", 1)) return;
  CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  take();
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) { if (--depth == 0) break; }
    take();
  }
  expect(")");
}

OraclePartitionQuantity<NamePart> Parser::oraclePartitionQuantity() {
  const auto &token = current();
  if (token.kind != TokenKind::Number) fail("expected a positive Oracle partition count");
  OraclePartitionQuantity<NamePart> quantity;
  const auto end = token.value.data() + token.value.size();
  const auto parsed = std::from_chars(token.value.data(), end, quantity.count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || !quantity.count || quantity.count > maxPartitions)
    fail("Oracle partition count must be an integer from 1 to 1048575", DiagnosticCode::InvalidQueryShape);
  take();
  if (eat("STORE")) quantity.tablespaces = oraclePartitionTablespaces();
  consumeDamengPartitionStorage();
  return quantity;
}

OraclePartitionBound Parser::oraclePartitionDatum(bool maximumAllowed) {
  syntaxNode();
  OraclePartitionBound bound;
  bound.origin.begin = current().range.begin;
  if (maximumAllowed && eat("MAXVALUE")) bound.maximum = true;
  else {
    if (completionNameAhead() && maximumAllowed) nameCompletionProbe_->keywords = {"MAXVALUE"};
    bound.expression = expression();
    requireScalar(bound.expression);
  }
  bound.origin.end = previous().range.end;
  return bound;
}

std::vector<OraclePartitionBound> Parser::oraclePartitionTuple(bool maximumAllowed) {
  std::vector<OraclePartitionBound> values;
  do {
    if (values.size() >= context_.options.limits.columnsPerQuery)
      fail("partition values exceed the local limit", DiagnosticCode::ResourceLimit);
    values.push_back(oraclePartitionDatum(maximumAllowed));
  } while (eat(","));
  return values;
}

std::vector<std::vector<OraclePartitionBound>> Parser::oraclePartitionListValues(bool grouped, std::size_t keyWidth) {
  std::vector<std::vector<OraclePartitionBound>> values;
  do {
    if (grouped) {
      expect("(");
      values.push_back(oraclePartitionTuple(false));
      expect(")");
    } else {
      if (values.empty() || values.back().size() >= keyWidth) values.emplace_back();
      values.back().push_back(oraclePartitionDatum(false));
    }
  } while (eat(","));
  return values;
}

OraclePartitionDescriptor<NamePart> Parser::oraclePartitionDescriptor(const OraclePartitionKey<NamePart> &key,
                                                                       bool subpartition, bool named) {
  syntaxNode();
  OraclePartitionDescriptor<NamePart> part;
  part.origin.begin = current().range.begin;
  expect(subpartition ? "SUBPARTITION" : "PARTITION");
  if (named || (!at("VALUES") && !at("TABLESPACE") && !at("STORAGE") && !at("SUBPARTITIONS") &&
                !at("(") && !at(")") && !at(",")))
    part.name = namePart();
  if (key.method == Method::Range || key.method == Method::List) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {key.method == Method::Range ? "VALUES LESS THAN" : "VALUES"};
      if (key.method == Method::Range && context_.options.extension == SqlExtension::Dameng)
        nameCompletionProbe_->keywords.emplace_back("VALUES EQU OR LESS THAN");
    }
    expect("VALUES");
    if (key.method == Method::Range) {
      if (context_.options.extension == SqlExtension::Dameng && eat("EQU")) {
        expect("OR");
        expect("LESS");
        expect("THAN");
        part.rangeUpperInclusive = true;
      } else {
        expect("LESS");
        expect("THAN");
      }
    }
    if (key.method == Method::List && context_.options.extension == SqlExtension::Dameng && eat("DEFAULT")) {
      part.defaultPartition = true;
    } else {
      expect("(");
      if (key.method == Method::Range) {
        part.rangeUpperBound = true;
        part.bounds.push_back(oraclePartitionTuple(true));
      }
      else if (eat("DEFAULT")) part.defaultPartition = true;
      else {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"DEFAULT", "NULL"};
        part.groupedValues = key.columns.size() > 1 && at("(");
        part.bounds = oraclePartitionListValues(part.groupedValues, key.columns.size());
      }
      expect(")");
    }
  }
  for (;;) {
    if (eat("TABLESPACE")) {
      CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
      part.tablespace = namePart();
    } else if (at("STORAGE") && at("(", 1) &&
               (context_.options.extension == SqlExtension::Dameng ||
                context_.options.extension == SqlExtension::None)) {
      if (context_.options.extension == SqlExtension::Dameng) {
        consumeDamengPartitionStorage();
      } else {
        CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
        take();
        expect("(");
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
        expect(")");
      }
    } else {
      break;
    }
  }
  part.origin.end = previous().range.end;
  if (cstRecorder_ && part.origin.end > part.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::PartitionClause, part.origin);
  return part;
}

void Parser::oraclePartitionSpec(ModelDdl &ddl) {
  const auto canonList = [&](const std::vector<NamePart> &parts) {
    std::vector<std::string> out;
    out.reserve(parts.size());
    for (const auto &part : parts) out.push_back(canon(part));
    return out;
  };
  const auto canonKey = [&](const OraclePartitionKey<NamePart> &src) {
    OraclePartitionKey<std::string> dst;
    dst.method = src.method;
    dst.columns = canonList(src.columns);
    dst.origin = src.origin;
    return dst;
  };
  const auto canonQty = [&](const OraclePartitionQuantity<NamePart> &src) {
    OraclePartitionQuantity<std::string> dst;
    dst.count = src.count;
    dst.tablespaces = canonList(src.tablespaces);
    return dst;
  };
  const auto canonDesc = [&](const OraclePartitionDescriptor<NamePart> &src) {
    OraclePartitionDescriptor<std::string> dst;
    if (src.name) dst.name = canon(*src.name);
    dst.bounds = src.bounds;
    if (src.tablespace) dst.tablespace = canon(*src.tablespace);
    dst.defaultPartition = src.defaultPartition;
    dst.groupedValues = src.groupedValues;
    dst.rangeUpperBound = src.rangeUpperBound;
    dst.rangeUpperInclusive = src.rangeUpperInclusive;
    dst.origin = src.origin;
    return dst;
  };
  auto partition = std::make_shared<BasicOraclePartitionSpec<std::string>>();
  partition->origin.begin = current().range.begin;
  expect("PARTITION");
  partition->key = canonKey(oraclePartitionKey(ddl, false));
  const auto method = partition->key.method;
  if (completionNameAhead()) {
    auto &keywords = nameCompletionProbe_->keywords;
    keywords = {"("};
    nameCompletionProbe_->keywordPunctuation = true;
    if (method == Method::Hash || method == Method::System) keywords.emplace_back("PARTITIONS");
    if (method != Method::System) keywords.emplace_back("SUBPARTITION BY");
    if (method == Method::Range && context_.options.oracleAtLeast(11)) keywords.emplace_back("INTERVAL");
    if (method == Method::List && supportsOracleMultiColumnList(context_.options)) keywords.emplace_back("AUTOMATIC");
  }
  if (method == Method::Range && eat("INTERVAL")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!context_.options.oracleAtLeast(11))
      fail("interval partitioning requires Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    expect("(");
    partition->interval = expression();
    requireScalar(partition->interval);
    expect(")");
    if (eat("STORE")) partition->tablespaces = canonList(oraclePartitionTablespaces());
    consumeDamengPartitionStorage();
  } else if (method == Method::List && eat("AUTOMATIC")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!supportsOracleMultiColumnList(context_.options))
      fail("automatic list partitioning requires Oracle 12.2 or later", DiagnosticCode::UnsupportedVersion);
    partition->automaticList = true;
    if (eat("STORE")) partition->tablespaces = canonList(oraclePartitionTablespaces());
    consumeDamengPartitionStorage();
  }
  std::optional<OraclePartitionKey<NamePart>> rawSubKey;
  const auto subparts = [&](auto &output, bool named) {
    do {
      output.push_back(canonDesc(oraclePartitionDescriptor(*rawSubKey, true, named)));
    } while (eat(","));
    expect(")");
  };
  if (method != Method::System && eat("SUBPARTITION")) {
    rawSubKey = oraclePartitionKey(ddl, true);
    partition->subpartitionKey = canonKey(*rawSubKey);
    if (eat("SUBPARTITION")) {
      expect("TEMPLATE");
      if (eat("(")) subparts(partition->subpartitionTemplate, true);
      else {
        partition->subpartitionQuantity = canonQty(oraclePartitionQuantity());
        partition->subpartitionQuantityIsTemplate = true;
        if (!partition->subpartitionQuantity->tablespaces.empty())
          fail("STORE IN is unavailable in an Oracle subpartition quantity template");
      }
    } else if (eat("SUBPARTITIONS"))
      partition->subpartitionQuantity = canonQty(oraclePartitionQuantity());
  }
  OraclePartitionKey<NamePart> rawKey;
  rawKey.method = partition->key.method;
  rawKey.columns.resize(partition->key.columns.size());
  rawKey.origin = partition->key.origin;
  if ((method == Method::Hash || method == Method::System) && eat("PARTITIONS")) {
    partition->quantity = canonQty(oraclePartitionQuantity());
  } else if (eat("(")) {
    do {
      auto &part = partition->partitions.emplace_back();
      static_cast<OraclePartitionDescriptor<std::string> &>(part) = canonDesc(oraclePartitionDescriptor(rawKey, false, false));
      if (partition->subpartitionKey) {
        if (eat("(")) subparts(part.subpartitions, false);
        else if (eat("SUBPARTITIONS")) part.subpartitionQuantity = canonQty(oraclePartitionQuantity());
        part.origin.end = previous().range.end;
      }
    } while (eat(","));
    expect(")");
  } else if (method != Method::System && method != Method::Reference)
    fail("expected Oracle partition definitions or a partition count");
  if (at("ENABLE") || at("DISABLE")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    partition->rowMovement = eat("ENABLE");
    if (!*partition->rowMovement) expect("DISABLE");
    expect("ROW");
    expect("MOVEMENT");
  }
  partition->origin.end = previous().range.end;
  ddl.oraclePartition = std::move(partition);
}

void validateOraclePartitionExpression(Compilation &c, const ModelStatement &statement, ExprId root, bool rejectNull) {
  if (!root) return;
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(c);
    const auto id = work.back();
    work.pop_back();
    const auto &value = statement.expressions.at(id);
    if (rejectNull && id == root && value.kind == ExprKind::Null)
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Oracle range partition bounds cannot be NULL");
    if (value.kind == ExprKind::Parameter || value.kind == ExprKind::Name || value.query) {
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Oracle partition bounds require constant expressions");
      return;
    }
    work.insert(work.end(), value.operands.begin(), value.operands.end());
  }
}

void validateOraclePartition(Compilation &c, const ModelStatement &statement) {
  const auto &ddl = *statement.ddl;
  const auto &partition = *ddl.oraclePartition;
  const auto report = [&](SourceRange range, std::string description) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(description));
  };
  if (ddl.temporary) report(partition.origin, "temporary Oracle tables cannot be partitioned");
  if (statement.source && (partition.key.method == Method::System || partition.key.method == Method::Reference))
    report(partition.origin, "Oracle system or reference partitioning cannot be used with CREATE TABLE AS SELECT");
  std::unordered_map<std::string_view, const decltype(ddl.definitions)::value_type *> columns;
  for (const auto &column : ddl.definitions) {
    columns.emplace(column.name, &column);
    if (!column.type.name.empty() && asciiUpper(column.type.name.back()) == "LONG")
      report(column.origin, "Oracle partitioned tables cannot contain LONG or LONG RAW columns");
  }
  const auto checkKey = [&](const auto &key, bool interval) {
    std::unordered_set<std::string_view> seen;
    if (interval && key.columns.size() != 1)
      report(key.origin, "Oracle interval partitioning requires exactly one key column");
    for (const auto &name : key.columns) {
      if (!seen.insert(name).second) report(key.origin, "duplicate Oracle partition key column: " + name);
      const auto found = columns.find(name);
      if (found == columns.end()) {
        if (!statement.source) c.report(DiagnosticCode::UnknownColumn, key.origin,
                                        "Oracle partition key column is not declared: " + name);
        continue;
      }
      const auto &type = found->second->type;
      if (type.name.empty() || type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front())) continue;
      const auto spelling = asciiUpper(type.name.front());
      if (spelling == "CLOB" || spelling == "NCLOB" || spelling == "BLOB" ||
          spelling == "BFILE" || spelling == "LONG")
        report(key.origin, "Oracle partition key column has an incompatible type: " + name);
      if (interval) {
        const auto resolved = resolveDeclaredType(type, Dialect::Oracle);
        const auto base = resolved.type.family;
        if (resolved.error.empty() &&
            (base == TypeFamily::String || base == TypeFamily::Character || base == TypeFamily::VarCharacter ||
             base == TypeFamily::Bytes || base == TypeFamily::Binary || base == TypeFamily::VarBinary ||
             base == TypeFamily::Boolean))
          report(key.origin, "Oracle interval partitioning requires a numeric or date/time key column");
      }
    }
  };
  if (partition.key.method != Method::Reference) checkKey(partition.key, partition.interval != 0);
  if (partition.subpartitionKey) checkKey(*partition.subpartitionKey, false);
  const auto checkBound = [&](const OraclePartitionBound &bound, bool range, bool interval) {
    if (bound.maximum) {
      if (interval) report(bound.origin, "Oracle interval partition bounds cannot be MAXVALUE");
      return;
    }
    validateOraclePartitionExpression(c, statement, bound.expression, range);
  };
  if (partition.interval) checkBound({partition.interval, false, partition.origin}, true, false);
  const auto checkDescriptors = [&](const auto &descriptors, const auto &key, bool interval, bool automatic) {
    std::unordered_set<std::string_view> names;
    bool sawDefault = false, sawMaximum = false;
    for (const auto &part : descriptors) {
      if (part.name && !names.insert(*part.name).second)
        report(part.origin, "duplicate Oracle partition name: " + *part.name);
      if (part.defaultPartition) {
        if (automatic || sawDefault) report(part.origin, "DEFAULT conflicts with automatic or duplicate Oracle list partitions");
        sawDefault = true;
      }
      if (sawMaximum) report(part.origin, "an Oracle all-MAXVALUE partition bound must be last");
      for (const auto &tuple : part.bounds) {
        if (tuple.size() != key.columns.size())
          report(part.origin, "Oracle partition bound width does not match its key columns");
        for (const auto &bound : tuple) checkBound(bound, key.method == Method::Range, interval);
      }
      sawMaximum = sawMaximum || oracleUnboundedRangeEnd(part);
    }
  };
  checkDescriptors(partition.partitions, partition.key, partition.interval != 0, partition.automaticList);
  if (partition.subpartitionKey) {
    const auto &key = *partition.subpartitionKey;
    if (partition.subpartitionQuantity && key.method != Method::Hash)
      report(key.origin, "an Oracle subpartition count requires HASH subpartitioning");
    checkDescriptors(partition.subpartitionTemplate, key, false, false);
    std::unordered_set<std::string_view> subpartitionNames;
    for (const auto &part : partition.partitions) {
      for (const auto &subpart : part.subpartitions)
        if (subpart.name && !subpartitionNames.insert(*subpart.name).second)
          report(subpart.origin, "duplicate Oracle subpartition name: " + *subpart.name);
      if (part.subpartitionQuantity && key.method != Method::Hash)
        report(part.origin, "an Oracle subpartition count requires HASH subpartitioning");
      checkDescriptors(part.subpartitions, key, false, false);
    }
  }
}
} // namespace quesail::sql::compiler
