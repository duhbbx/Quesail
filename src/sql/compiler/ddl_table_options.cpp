// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_columns.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_syntax.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <unordered_set>

namespace quesail::sql::compiler {
std::uint64_t Parser::ddlUnsignedInteger() {
  const auto &token = current();
  std::uint64_t value = 0;
  const auto *end = token.value.data() + token.value.size();
  const auto parsed = std::from_chars(token.value.data(), end, value);
  if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end)
    fail("expected an unsigned integer");
  take();
  return value;
}

bool Parser::distributionOption(ModelDdl &d, bool alter) {
  const auto grammar = ddlGrammar();
  const auto begin = current().range.begin;
  const bool setGroup = alter && at("SET") && at("TABLEGROUP", 1);
  const bool oceanBaseOracle = context_.options.extension == SqlExtension::OceanBaseOracle;
  using Option = DistributionOptionKind;
  const auto kind = [&]() -> std::optional<Option> {
    if (at("TABLEGROUP") || setGroup) return Option::TableGroup;
    if (at("PLACEMENT")) return Option::PlacementPolicy;
    if (at("SHARD_ROW_ID_BITS")) return Option::ShardRowIdBits;
    if (at("PRE_SPLIT_REGIONS")) return Option::PreSplitRegions;
    if (at("AUTO_RANDOM_BASE")) return Option::AutoRandomBase;
    return {};
  }();
  if (!kind) return false;
  if (d.object != ObjectKind::Table ||
      (*kind == Option::TableGroup ?
       (!hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseTableGroup) ||
        (alter && !grammar.oceanbase && !(oceanBaseOracle && setGroup))) : !grammar.tidb))
    fail("distribution option is unavailable for this object or dialect",
         DiagnosticCode::UnsupportedSyntax);
  if (alter && *kind == Option::PreSplitRegions)
    fail("PRE_SPLIT_REGIONS applies at table creation", DiagnosticCode::UnsupportedSyntax);
  syntaxNode();
  if (setGroup) expect("SET");
  take();
  if (*kind == Option::PlacementPolicy) expect("POLICY");
  DistributionOption option{*kind, {}, {begin, 0}};
  if (*kind == Option::PlacementPolicy && eat("SET")) {
    expect("DEFAULT");
  } else {
    eat("=");
    if (*kind == Option::TableGroup && current().kind == TokenKind::String &&
        current().value.empty()) {
      take();
    } else if (*kind == Option::PlacementPolicy && eat("DEFAULT")) {
      // DEFAULT refers to the effective inherited placement policy.
    } else if (*kind == Option::TableGroup || *kind == Option::PlacementPolicy) {
      if (*kind == Option::TableGroup) noteReferencedName(NameCompletionKind::OceanBaseTableGroup);
      const auto name = namePart();
      option.value = canonicalIdentifier(context_.dialect,
          name.text, name.quoted);
    } else {
      option.value = ddlUnsignedInteger();
    }
  }
  option.origin.end = previous().range.end;
  if (cstRecorder_ && option.origin.end > option.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, option.origin);
  d.distribution.push_back(std::move(option));
  return true;
}

void Parser::tableGroupSharding(ModelDdl &d) {
  if (!at("SHARDING")) return;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::OceanBaseTableGroupSharding) ==
      FeatureStatus::RequiresNewerVersion)
    fail("TABLEGROUP SHARDING requires OceanBase 4.2 or later", DiagnosticCode::UnsupportedVersion);
  const auto begin = take().range.begin;
  expect("=");
  if (current().kind != TokenKind::String)
    fail("SHARDING requires a quoted mode");
  const auto mode = take().value;
  const SourceRange optRange{begin, previous().range.end};
  if (cstRecorder_ && optRange.end > optRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, optRange);
  d.distribution.push_back({DistributionOptionKind::Sharding, mode, optRange});
}

void Parser::yugabytePrimaryKey(BasicConstraint<std::string, std::vector<std::string>> &key) {
  using Order = YugabyteIndexOrder;
  bool explicitLayout = false;
  const auto add = [&]() -> YugabytePrimaryKeyPart & {
    syntaxNode();
    if (key.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("primary key column budget exceeded", DiagnosticCode::ResourceLimit);
    const auto col = namePart();
    key.columns.push_back(canon(col));
    key.columnOrigins.push_back(col.range);
    auto &part = key.yugabyteKeyOrder.emplace_back();
    part.origin = col.range;
    return part;
  };
  expect("(");
  do {
    if (at("(")) {
      const auto start = take().range.begin;
      const auto first = key.columns.size();
      do {
        add().order = Order::Hash;
      } while (eat(","));
      expect(")");
      eat("HASH");
      auto &group = key.yugabyteKeyOrder[first];
      group.hashGroupSize = key.columns.size() - first;
      group.origin = {start, previous().range.end};
      if (cstRecorder_ && group.origin.end > group.origin.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, group.origin);
      explicitLayout = true;
    } else {
      auto &part = add();
      if (eat("HASH")) part.order = Order::Hash;
      else if (eat("ASC")) part.order = Order::Ascending;
      else if (eat("DESC")) part.order = Order::Descending;
      if (part.order != Order::Hash && eat("NULLS")) {
        if (eat("FIRST")) part.nulls = "FIRST";
        else {
          expect("LAST");
          part.nulls = "LAST";
        }
      }
      explicitLayout |= part.order != Order::Implicit || !part.nulls.empty();
      part.origin.end = previous().range.end;
    }
  } while (eat(","));
  expect(")");
  if (!explicitLayout) key.yugabyteKeyOrder.clear();
}

bool Parser::yugabyteTabletOption(ModelDdl &d) {
  if (context_.options.extension != SqlExtension::YugabyteDb || !eat("SPLIT")) return false;
  const auto begin = previous().range.begin;
  if (d.tabletCount || !d.yugabyteSplitPoints.empty()) fail("duplicate SPLIT clause");
  const bool wrapped = eat("(");
  if (eat("INTO")) {
    const auto count = ddlUnsignedInteger();
    if (count > 2147483647)
      fail("tablet count exceeds the YugabyteDB integer limit");
    expect("TABLETS");
    d.tabletCount = static_cast<std::uint32_t>(count);
  } else {
    expect("AT");
    expect("VALUES");
    expect("(");
    do {
      const auto rowStart = current().range.begin;
      expect("(");
      auto &point = d.yugabyteSplitPoints.emplace_back();
      do {
        syntaxNode();
        const auto valueStart = current().range.begin;
        YugabyteSplitBound bound;
        if (eat("MINVALUE")) bound.kind = YugabyteSplitBoundKind::Minimum;
        else if (eat("MAXVALUE")) bound.kind = YugabyteSplitBoundKind::Maximum;
        else {
          bound.expression = expression();
          requireScalar(bound.expression);
        }
        bound.origin = {valueStart, previous().range.end};
        point.bounds.push_back(bound);
      } while (eat(","));
      expect(")");
      point.origin = {rowStart, previous().range.end};
    } while (eat(","));
    expect(")");
  }
  if (wrapped) expect(")");
  d.yugabyteSplitOrigin = {begin, previous().range.end};
  if (cstRecorder_ && d.yugabyteSplitOrigin.end > d.yugabyteSplitOrigin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, d.yugabyteSplitOrigin);
  return true;
}
bool Parser::yugabyteHashIndexGroup(ModelDdl &d) {
  if (!at("(")) return false;
  std::size_t nested = 0;
  bool group = false;
  for (auto i = cursor_ + 1; i < tokens_.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(" || token.value == "[") ++nested;
    else if (token.value == ")" || token.value == "]") {
      if (!nested) break;
      --nested;
    } else if (!nested && token.value == ",") {
      group = true;
      break;
    } else if (token.value == ";") {
      break;
    }
  }
  if (!group) return false;
  const auto begin = take().range.begin;
  const auto first = d.keys.size();
  do {
    syntaxNode();
    StandaloneIndexElement<std::vector<std::string>> key;
    key.expression = expression();
    requireScalar(key.expression);
    key.yugabyteOrder = YugabyteIndexOrder::Hash;
    d.keys.push_back(std::move(key));
  } while (eat(","));
  expect(")");
  eat("HASH");
  d.keys[first].yugabyteHashGroupSize = d.keys.size() - first;
  d.keys[first].yugabyteOrderOrigin = {begin, previous().range.end};
  return true;
}
void Parser::olapProperties(std::vector<std::pair<std::string, std::string>> &properties,
                            std::vector<SourceRange> *ranges, std::optional<DorisIndexType> method,
                            std::optional<InspectionKind> policy) {
  if (!properties.empty()) fail("duplicate PROPERTIES clause");
  std::unordered_set<std::string> names;
  const auto capture = [&](std::string_view key) {
    if (!ranges || !completionNameAhead()) return;
    auto &site = *nameCompletionProbe_;
    site.dorisPropertyMethod = method;
    site.dorisPropertyPolicy = policy;
    site.dorisPropertyKeys.assign(names.begin(), names.end());
    site.dorisPropertyValueFor = asciiUpper(key);
    if (policy) for (const auto &entry : properties)
      if (entry.first == "type") site.dorisComponentType = asciiUpper(entry.second);
  };
  // Doris index properties are a map of textual atoms. An identifier
  // is a setting here, not a column reference or an arbitrary expression.
  const auto atom = [&](bool key) -> std::string {
    if (current().kind == TokenKind::String) return take().value;
    if (ranges && isDorisGrammar(context_.options.extension)) {
      if (current().kind == TokenKind::Number || at("TRUE") || at("FALSE")) return take().value;
      if ((at("-") || at("+")) && cursor_ + 1 < tokens_.size() &&
          tokens_[cursor_ + 1].kind == TokenKind::Number) {
        const auto sign = take().value;
        return sign + take().value;
      }
      if (nameToken()) return take().value;
      fail("索引属性需要标识符、字符串、数值或布尔值");
    }
    fail(key ? "property name must be quoted" : "property value must be quoted");
  };
  expect("(");
  do {
    syntaxNode();
    if (ranges && properties.size() >= context_.options.limits.columnsPerQuery)
      fail("索引属性过多", DiagnosticCode::ResourceLimit);
    capture({});
    const auto start = current().range.begin;
    auto name = atom(true);
    if (name.empty() || !names.insert(asciiUpper(name)).second) fail("empty or duplicate table property");
    expect("=");
    capture(name);
    properties.emplace_back(std::move(name), atom(false));
    if (ranges) ranges->push_back({start, previous().range.end});
  } while (eat(","));
  expect(")");
}

void Parser::dorisColumnRole(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  const bool completing = completionNameAhead();
  const auto type = completing && col.type.name.size() == 1
      ? asciiUpper(col.type.name.front()) : std::string{};
  for (const auto &[role, keyword] : dorisColumnRoles) {
    if (completing && !dorisColumnRoleError(role, type, col.type.structured || col.type.arrayDimensions))
      nameCompletionProbe_->keywords.emplace_back(keyword);
    if (eat(keyword)) {
      col.dorisRole = DorisColumnAttribute{role, previous().range};
      break;
    }
  }
}

void Parser::dorisColumnChange(const QualifiedName &table, BasicAlterAction<std::string, std::vector<std::string>> &action,
                               std::optional<SourceRange> group) {
  const bool add = action.kind == AlterKind::AddColumn;
  const bool drop = action.kind == AlterKind::DropColumn;
  const bool reorder = action.kind == AlterKind::DorisColumnOrder;
  if (!drop && !reorder && ((!add && action.kind != AlterKind::ModifyColumn) || !action.column)) return;

  auto offer = [&](const char *keyword) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.emplace_back(keyword);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  BasicDorisColumnChange<std::string> change;
  change.group = group;
  change.origin.begin = group ? group->begin : current().range.begin;
  if (reorder) {
    expect("ORDER");
    offer("BY");
    expect("BY");
    expect("(");
    std::unordered_set<std::string> seen;
    do {
      syntaxNode();
      if (change.order.size() >= context_.options.limits.columnsPerQuery)
        fail("too many Doris ORDER BY columns", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) {
        noteTableColumn(table);
        nameCompletionProbe_->dorisExcludedColumns.assign(seen.begin(), seen.end());
      }
      const auto column = namePart();
      if (!seen.insert(asciiUpper(column.text)).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, column.range, "duplicate column in Doris ALTER TABLE ORDER BY");
        throw ParseFailure{};
      }
      change.order.push_back(canon(column));
    } while (eat(","));
    expect(")");
  } else if (!drop && !group) {
    offer("FIRST");
    offer("AFTER");
    if (eat("FIRST")) change.first = true;
    else if (eat("AFTER")) {
      noteTableColumn(table);
      if (completionNameAhead())
        nameCompletionProbe_->dorisExcludedColumns.emplace_back(action.column->name);
      const auto after = namePart();
      change.after = canon(after);
      if (asciiUpper(after.text) ==
          asciiUpper(action.column->name)) {
        context_.report(DiagnosticCode::InvalidQueryShape, after.range, "a column cannot follow itself");
        throw ParseFailure{};
      }
    }
  }
  const auto rollupClause = add ? "TO" : "FROM";
  offer(rollupClause);
  if (eat(rollupClause)) change.rollup = canon(namePart());
  if (!drop) {
    offer("PROPERTIES");
    if (eat("PROPERTIES")) olapProperties(change.properties);
  }
  if (!group && !reorder && !change.first && !change.after && !change.rollup && change.properties.empty()) return;
  change.origin.end = previous().range.end;
  if (cstRecorder_ && change.origin.end > change.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, change.origin);
  action.dorisChange = std::make_shared<const BasicDorisColumnChange<std::string>>(std::move(change));
}

bool Parser::vendorTableOption(ModelDdl &d) {
  const bool view = d.object == ObjectKind::MaterializedView &&
                    context_.options.extension == SqlExtension::StarRocks;
  if (!view && d.object != ObjectKind::Table) return false;
  if (!view && yugabyteTabletOption(d)) return true;
  if (view && !at("DISTRIBUTED") && !at("ORDER") && !at("PROPERTIES")) return false;
  const auto extension = context_.options.extension;
  auto positiveCount = [&]() {
    const auto token = current();
    std::uint32_t count = 0;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, count);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || !count)
      fail("expected a positive integer count");
    take();
    return count;
  };
  if (!isOlapExtension(extension)) return false;
  auto layout = [&]() -> BasicOlapLayout<std::string> & {
    if (!d.olap) d.olap.emplace();
    return *d.olap;
  };
  const auto begin = current().range.begin;
  OlapKeyKind key = OlapKeyKind::Unspecified;
  if (eat("DUPLICATE")) key = OlapKeyKind::Duplicate;
  else if (eat("AGGREGATE")) key = OlapKeyKind::Aggregate;
  else if (eat("UNIQUE")) key = OlapKeyKind::Unique;
  else if (extension == SqlExtension::StarRocks && eat("PRIMARY")) key = OlapKeyKind::Primary;
  if (key != OlapKeyKind::Unspecified) {
    auto &value = layout();
    if (value.key != OlapKeyKind::Unspecified) fail("duplicate OLAP key clause");
    value.key = key;
    expect("KEY");
    std::vector<NamePart> kcols;
    columnList(kcols);
    value.keyColumns = canon(kcols);
    value.keyOrigin = {begin, previous().range.end};
    if (cstRecorder_ && value.keyOrigin.end > value.keyOrigin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, value.keyOrigin);
    return true;
  }
  if (eat("DISTRIBUTED")) {
    auto &value = layout();
    if (value.distribution != OlapDistribution::Unspecified) fail("duplicate DISTRIBUTED BY clause");
    if (view && completionNameAhead()) nameCompletionProbe_->keywords = {"BY"};
    expect("BY");
    if (view && completionNameAhead()) nameCompletionProbe_->keywords = {"HASH", "RANDOM"};
    if (eat("HASH")) {
      value.distribution = OlapDistribution::Hash;
      layoutKeyColumns(d, value.distributionColumns);
    } else {
      expect("RANDOM");
      value.distribution = OlapDistribution::Random;
    }
    if (eat("BUCKETS")) {
      value.automaticBuckets = isDorisGrammar(extension) && eat("AUTO");
      if (!value.automaticBuckets) value.buckets = positiveCount();
    }
    value.distributionOrigin = {begin, previous().range.end};
    if (cstRecorder_ && value.distributionOrigin.end > value.distributionOrigin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, value.distributionOrigin);
    return true;
  }
  if (eat("ORDER")) {
    auto &value = layout();
    if (!value.sortColumns.empty()) fail("duplicate table ORDER BY clause");
    expect("BY");
    layoutKeyColumns(d, value.sortColumns);
    value.sortOrigin = {begin, previous().range.end};
    if (cstRecorder_ && value.sortOrigin.end > value.sortOrigin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, value.sortOrigin);
    return true;
  }
  if (eat("PROPERTIES")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    olapProperties(layout().properties);
    return true;
  }
  return false;
}

bool Parser::damengAutoIncrementOption(ModelDdl &ddl) {
  if (!eat("AUTO_INCREMENT")) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"="};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  eat("=");
  const auto boundary = ddlUnsignedInteger();
  if (boundary > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    fail("Dameng AUTO_INCREMENT boundary exceeds the signed BIGINT range");
  ddl.damengAutoIncrementStart = boundary;
  return true;
}
bool Parser::mysqlEngineOrCommentOption(ModelDdl &d) {
  if (eat("ENGINE")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    eat("=");
    const auto name = namePart();
    d.engine = name.text;
    return true;
  }
  if (!eat("COMMENT")) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  eat("=");
  if (current().kind != TokenKind::String &&
      !(context_.options.extension == SqlExtension::ClickHouse && current().kind == TokenKind::Identifier))
    fail("table COMMENT requires a string literal");
  d.tableCommentOrigin = current().range;
  d.tableComment = take().value;
  return true;
}

bool Parser::mysqlStorageOption(ModelDdl &d) {
  const auto option = asciiUpper(current().value);
  if (current().kind != TokenKind::Word) return false;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oceanBase = syn.isOceanBase;
  const bool numeric =
      (oceanBase && (option == "REPLICA_NUM" || option == "BLOCK_SIZE" ||
                     option == "TABLET_SIZE" || option == "PCTFREE")) ||
      (syn.isMySqlOrMariaDb &&
       (option == "KEY_BLOCK_SIZE" || option == "PACK_KEYS" || option == "CHECKSUM" ||
        option == "DELAY_KEY_WRITE" || option == "STATS_PERSISTENT" ||
        option == "STATS_AUTO_RECALC" || option == "STATS_SAMPLE_PAGES" ||
        option == "MAX_ROWS" || option == "MIN_ROWS" || option == "AVG_ROW_LENGTH" ||
        option == "AUTOEXTEND_SIZE" || option == "AUTO_INCREMENT"));
  const bool boolean = oceanBase && (option == "USE_BLOOM_FILTER" ||
      option == "ENABLE_MACRO_BLOCK_BLOOM_FILTER");
  const bool organization = oceanBase && option == "ORGANIZATION";
  const bool stringOption = syn.isMySqlOrMariaDb &&
      (option == "ENGINE_ATTRIBUTE" || option == "SECONDARY_ENGINE_ATTRIBUTE" || option == "ENCRYPTION");
  const bool secondaryEngine = syn.isExactMySql && option == "SECONDARY_ENGINE";
  if (!numeric && !boolean && !organization && !stringOption && !secondaryEngine && option != "ROW_FORMAT" && option != "COMPRESSION" && option != "INSERT_METHOD")
    return false;
  const auto optBegin = take().range.begin;
  if (!organization) eat("=");
  const auto token = current();
  const auto value = asciiUpper(token.value);
  bool valid = false;
  if (numeric)
    valid = token.kind == TokenKind::Number && token.value.find_first_not_of("0123456789") == std::string::npos;
  else if (stringOption)
    valid = token.kind == TokenKind::String;
  else if (secondaryEngine)
    valid = token.kind == TokenKind::Word || token.kind == TokenKind::String || token.kind == TokenKind::Identifier;
  else if (option == "COMPRESSION")
    valid = token.kind == TokenKind::String || (oceanBase && token.kind == TokenKind::Word);
  else if (boolean)
    valid = token.kind == TokenKind::Word && (value == "TRUE" || value == "FALSE");
  else if (organization)
    valid = token.kind == TokenKind::Word && (value == "INDEX" || value == "HEAP");
  else if (option == "INSERT_METHOD")
    valid = token.kind == TokenKind::Word && (value == "NO" || value == "FIRST" || value == "LAST");
  else
    valid = token.kind == TokenKind::Word && (value == "DEFAULT" || value == "DYNAMIC" ||
      value == "COMPRESSED" || value == "REDUNDANT" || value == "COMPACT" ||
      value == "FIXED" || value == "PAGED" || (syn.isMariaDb && value == "PAGE"));
  if (!valid) fail("invalid value for table option " + option);
  take();
  if (token.kind == TokenKind::Word && option != "COMPRESSION")
    context_.ddlOptionKeywords.push_back(token.range);
  const bool duplicate = std::any_of(d.mysqlStorageOptions.begin(), d.mysqlStorageOptions.end(),
      [&](const auto &entry) { return entry.name == option; });
  if (duplicate) fail("duplicate table option " + option);
  d.mysqlStorageOptions.push_back({option, token.kind,
      token.kind == TokenKind::Word && option != "COMPRESSION" ? value : token.value});
  if (cstRecorder_ && previous().range.end > optBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {optBegin, previous().range.end});
  return true;
}

void Parser::tableOptions(ModelDdl &d) {
  CstSpanGuard storageGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto g = ddlGrammar();
  bool afterComma = false;
  std::vector<SourceRange> options;
  while (true) {
    const auto begin = current().range.begin;
    if (customTableOption(d) || vendorTableOption(d) || distributionOption(d) || tiDbTtlOption(d)) {
      // The option was recorded with its source range.
    } else if (g.mysql && (mysqlEngineOrCommentOption(d) || mysqlStorageOption(d))) {
      // The storage engine or comment was recorded.
    } else if (g.mysql && (at("DATA") || at("INDEX")) && at("DIRECTORY", 1)) {
      take(); take(); eat("=");
      if (current().kind != TokenKind::String) fail("DIRECTORY option requires a string literal");
      take();
    } else if (g.mysql && eat("UNION")) {
      eat("=");
      expect("(");
      if (!at(")")) {
        do { (void)qualifiedName(); } while (eat(","));
      }
      expect(")");
    } else if (g.mysql && (at("DEFAULT") || at("CHARACTER") || at("CHARSET") ||
                           (at("CHAR") && at("SET", 1)) || at("COLLATE"))) {
      eat("DEFAULT");
      if (eat("COLLATE")) {
        eat("=");
        auto n = ((syn.isMariaDb || g.mysql) && (at("DEFAULT") || current().kind == TokenKind::String))
                     ? NamePart{take().value, false, previous().range}
                     : namePart();
        d.collation = n.text;
      } else {
        if (!eat("CHARSET")) {
          if (!eat("CHAR")) expect("CHARACTER");
          expect("SET");
        }
        eat("=");
        auto n = ((syn.isMariaDb || g.mysql) && (at("DEFAULT") || at("BINARY") || current().kind == TokenKind::String))
                     ? NamePart{take().value, false, previous().range}
                     : namePart();
        d.characterSet = n.text;
      }
    } else if ((g.oracle || g.postgres ||
                (syn.isNativeMySql &&
                 d.object == ObjectKind::Table)) && eat("TABLESPACE")) {
      CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
      if (syn.isExactMySql) {
        eat("=");
        if (completionNameAhead()) nameCompletionProbe_->mySqlTablespace = true;
      }
      auto n = namePart();
      d.tablespace = n.text;
      if (syn.isExactMySql && eat("STORAGE") && (at("DISK") || at("MEMORY") || at("DEFAULT"))) take();
    } else if (g.oracle && context_.options.extension == SqlExtension::None &&
               (at("LOGGING") || at("NOLOGGING") || at("CACHE") || at("NOCACHE") ||
                at("COMPRESS") || at("NOCOMPRESS") || at("NOPARALLEL") ||
                at("PARALLEL") || at("PCTFREE") || at("PCTUSED") ||
                at("INITRANS") || at("MAXTRANS") || (at("STORAGE") && at("(", 1)) ||
                at("RESULT_CACHE") || at("ORGANIZATION") ||
                at("MEMOPTIMIZE") || (at("NO") && at("MEMOPTIMIZE", 1)))) {
      if (eat("LOGGING") || eat("NOLOGGING") || eat("CACHE") || eat("NOCACHE") ||
          eat("NOCOMPRESS") || eat("NOPARALLEL")) {
      } else if (eat("MEMOPTIMIZE") || (eat("NO") && (expect("MEMOPTIMIZE"), true))) {
        expect("FOR");
        if (!eat("READ")) expect("WRITE");
      } else if (eat("COMPRESS")) {
        if (eat("FOR")) { (void)eat("QUERY"); (void)eat("ARCHIVE"); (void)eat("HIGH"); (void)eat("LOW"); (void)eat("OLTP"); }
      } else if (eat("PARALLEL")) {
        if (current().kind == TokenKind::Number) (void)take();
      } else if (eat("PCTFREE") || eat("PCTUSED") || eat("INITRANS") || eat("MAXTRANS")) {
        if (current().kind == TokenKind::Number) (void)take();
      } else if (eat("STORAGE") || eat("RESULT_CACHE")) {
        CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
        expect("(");
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
        expect(")");
      } else if (eat("ORGANIZATION")) {
        if (eat("EXTERNAL")) {
          if (eat("(")) {
            int depth = 1;
            while (depth > 0 && current().kind != TokenKind::End) {
              if (at("(")) ++depth;
              else if (at(")")) { if (--depth == 0) break; }
              take();
            }
            expect(")");
          }
        } else if (!eat("HEAP")) {
          expect("INDEX");
        }
      }
    } else if (g.postgres && eat("USING")) {
      (void)namePart();
    } else if ((g.oracle || g.postgres || syntaxDialectTraits(context_.dialect).isFirebird) && eat("ON")) {
      expect("COMMIT");
      if (eat("PRESERVE")) {
        expect("ROWS");
        d.onCommit = "PRESERVE ROWS";
      } else if (eat("DELETE")) {
        expect("ROWS");
        d.onCommit = "DELETE ROWS";
      } else {
        expect("DROP");
        if (!g.postgres)
          fail("ON COMMIT DROP is PostgreSQL-specific");
        d.onCommit = "DROP";
      }
    } else {
      noteTiDbTtlOptions(d);
      if (afterComma) fail("expected table option after ','");
      break;
    }
    afterComma = (g.tidb || syn.isMySqlOrMariaDb || g.sqlite) && eat(",");
    const SourceRange optRange{begin, previous().range.end};
    if (cstRecorder_ && optRange.end > optRange.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, optRange);
    options.push_back(optRange);
  }
  if (!options.empty()) context_.ddlOptionLists.push_back(std::move(options));
}
bool Parser::postgresCtasColumnListAhead() const {
  if (!at("(")) return false;
  std::size_t i = 1;
  bool any = false;
  while (cursor_ + i < tokens_.size()) {
    const auto &tok = tokens_[cursor_ + i];
    if (tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier) {
      any = true;
      ++i;
      if (at(",", i)) { ++i; continue; }
      if (at(")", i)) { ++i; break; }
      return false;
    }
    return false;
  }
  if (!any || cursor_ + i >= tokens_.size()) return false;
  return at("AS", i) || (at("ON", i) && at("COMMIT", i + 1)) ||
         at("WITH", i) || at("TABLESPACE", i) || at("USING", i);
}
ExprId Parser::sequenceIntegerLiteral(bool allowSign) {
  std::optional<Token> sign;
  if (allowSign && (at("+") || at("-"))) sign = take();
  if (current().kind != TokenKind::Number || current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("sequence option requires an integer literal");
  const auto token = take();
  const auto value = node(ExprKind::Number, token.range, token.value, {}, {});
  return sign ? node(ExprKind::Unary, {sign->range.begin, token.range.end}, sign->value, {}, {value}) : value;
}

void Parser::defaultSequenceOptions(ModelDdl &d, bool alter) {
  const auto g = ddlGrammar();
  const bool oceanBaseOracle = context_.options.extension == SqlExtension::OceanBaseOracle;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oceanBaseMySql = syn.isOceanBase;
  const bool db2 = syn.isDb2;
  const bool compactOptions = g.oracle || oceanBaseMySql;
  if ((oceanBaseOracle || oceanBaseMySql) && d.name.size() > 2)
    fail("OceanBase sequence names allow at most one namespace qualifier");
  if (g.sqlite || (g.mysql && !oceanBaseMySql && !syn.isMariaDb && !syn.isTiDb))
    fail("sequences are unavailable in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  if (g.sqlserver && featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
    fail("sequences require SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
  if (g.h2 && !alter && eat("AS"))
    d.h2SequenceType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(typeSpec());
  const bool nativePostgresSequence = g.postgres && usesCoreSqlGrammar(context_.options.extension);
  const bool legacyHighGo = context_.options.extension == SqlExtension::HighGo &&
      !context_.options.postgresAtLeast(10);
  using Option = SequenceOptionKind;
  const auto group = [](Option option) {
    if (option == Option::NoMinimum) return Option::Minimum;
    if (option == Option::NoMaximum) return Option::Maximum;
    if (option == Option::NoCache) return Option::Cache;
    if (option == Option::NoCycle) return Option::Cycle;
    if (option == Option::NoOrder) return Option::Order;
    return option;
  };
  const auto used = [&](Option kind) {
    return std::any_of(d.sequenceOptions.begin(), d.sequenceOptions.end(), [&](const auto &option) {
      return group(option.first) == group(kind);
    });
  };
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  std::vector<SourceRange> ranges;
  while (true) {
    const auto begin = current().range.begin;
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      if (nativePostgresSequence && !alter && !legacyHighGo && d.postgresSequenceType.empty())
        choices.emplace_back("AS");
      if (!used(Option::Start) && !(g.sqlserver && alter)) choices.emplace_back("START WITH");
      if (!used(Option::Increment)) choices.emplace_back("INCREMENT BY");
      if (!used(Option::Minimum))
        choices.insert(choices.end(), {"MINVALUE", compactOptions ? "NOMINVALUE" : "NO MINVALUE"});
      if (!used(Option::Maximum))
        choices.insert(choices.end(), {"MAXVALUE", compactOptions ? "NOMAXVALUE" : "NO MAXVALUE"});
      if (!used(Option::Cycle))
        choices.insert(choices.end(), {"CYCLE", compactOptions ? "NOCYCLE" : "NO CYCLE"});
      if (!used(Option::Cache)) {
        choices.emplace_back("CACHE");
        if (compactOptions || g.sqlserver) choices.emplace_back(compactOptions ? "NOCACHE" : "NO CACHE");
      }
      if ((g.h2 || g.postgres || g.sqlserver) && alter && !used(Option::Restart)) choices.emplace_back("RESTART");
      if (oceanBaseOracle) {
        if (!used(Option::Order)) choices.insert(choices.end(), {"ORDER", "NOORDER"});
        if (alter && !used(Option::Restart)) choices.emplace_back("RESTART");
      }
    }
    if (nativePostgresSequence && !alter && at("AS")) {
      if (legacyHighGo)
        fail("this HighGo compatibility version uses BIGINT sequences without an AS type clause",
             DiagnosticCode::UnsupportedVersion);
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, take().range.begin);
      if (!d.postgresSequenceType.empty()) fail("duplicate PostgreSQL sequence type");
      offer({"SMALLINT", "INTEGER", "BIGINT"});
      if (eat("SMALLINT") || eat("INT2")) d.postgresSequenceType = "SMALLINT";
      else if (eat("INTEGER") || eat("INT") || eat("INT4")) d.postgresSequenceType = "INTEGER";
      else if (eat("BIGINT") || eat("INT8")) d.postgresSequenceType = "BIGINT";
      else fail("PostgreSQL sequence type must be SMALLINT, INTEGER, or BIGINT");
      continue;
    }
    if ((g.sqlserver || db2) && !alter && eat("AS")) {
      (void)typeSpec();
      continue;
    }
    SequenceOptionKind kind;
    bool value = true;
    if (eat("START")) {
      if (g.sqlserver && alter) fail("ALTER SEQUENCE uses RESTART, not START");
      offer({"WITH"});
      if (g.sqlserver || g.h2 || oceanBaseOracle) expect("WITH"); else eat("WITH");
      kind = SequenceOptionKind::Start;
    } else if (eat("INCREMENT")) {
      offer({"BY"});
      if (g.sqlserver || g.h2 || oceanBaseOracle) expect("BY"); else eat("BY");
      kind = SequenceOptionKind::Increment;
    } else if (eat("MINVALUE"))
      kind = SequenceOptionKind::Minimum;
    else if (eat("MAXVALUE"))
      kind = SequenceOptionKind::Maximum;
    else if (eat("CACHE"))
      kind = SequenceOptionKind::Cache;
    else if (eat("CYCLE")) {
      kind = SequenceOptionKind::Cycle;
      value = false;
    } else if (eat("NO")) {
      if (compactOptions) fail("This sequence syntax uses the single-word NOMINVALUE, NOMAXVALUE, NOCYCLE and NOCACHE options");
      if (g.sqlserver) offer({"MINVALUE", "MAXVALUE", "CYCLE", "CACHE"});
      else offer({"MINVALUE", "MAXVALUE", "CYCLE"});
      value = false;
      if (eat("MINVALUE"))
        kind = SequenceOptionKind::NoMinimum;
      else if (eat("MAXVALUE"))
        kind = SequenceOptionKind::NoMaximum;
      else if ((g.sqlserver || g.h2 || db2 || syn.isTiDb) && eat("CACHE"))
        kind = SequenceOptionKind::NoCache;
      else if (db2 && eat("ORDER"))
        kind = SequenceOptionKind::NoOrder;
      else {
        expect("CYCLE");
        kind = SequenceOptionKind::NoCycle;
      }
    } else if ((compactOptions || g.h2 || db2 || syn.isTiDb) && eat("NOCACHE")) {
      kind = SequenceOptionKind::NoCache;
      value = false;
    } else if ((compactOptions || g.h2 || db2 || syn.isTiDb) && eat("NOCYCLE")) {
      kind = SequenceOptionKind::NoCycle;
      value = false;
    } else if ((compactOptions || g.h2 || db2 || syn.isTiDb) && eat("NOMINVALUE")) {
      kind = SequenceOptionKind::NoMinimum;
      value = false;
    } else if ((compactOptions || g.h2 || db2 || syn.isTiDb) && eat("NOMAXVALUE")) {
      kind = SequenceOptionKind::NoMaximum;
      value = false;
    } else if ((oceanBaseOracle || g.oracle || db2) && (at("ORDER") || at("NOORDER"))) {
      if (eat("ORDER")) kind = Option::Order;
      else { expect("NOORDER"); kind = Option::NoOrder; }
      value = false;
    } else if (g.oracle && context_.options.extension == SqlExtension::None &&
               (at("SCALE") || at("NOSCALE") || at("SHARD") || at("NOSHARD") ||
                at("KEEP") || at("NOKEEP") || at("SESSION") || at("GLOBAL"))) {
      if (eat("SCALE") || eat("SHARD")) (void)(eat("EXTEND") || eat("NOEXTEND"));
      else take();
      continue;
    } else if (g.oracle && context_.options.extension == SqlExtension::Dameng &&
               (eat("GLOBAL") || eat("LOCAL"))) {
      continue;
    } else if ((g.h2 || g.postgres || g.sqlserver || db2) && eat("RESTART")) {
      if (!alter) fail("RESTART requires ALTER SEQUENCE");
      kind = SequenceOptionKind::Restart;
      value = eat("WITH") || (g.postgres && (current().kind == TokenKind::Number || at("+") || at("-")));
    } else if (oceanBaseOracle && at("RESTART")) {
      if (!alter) fail("RESTART is only available in ALTER SEQUENCE");
      take();
      if (at("WITH")) fail("OceanBase Oracle uses RESTART START WITH to set a value");
      kind = Option::Restart;
      value = false;
    } else if (g.postgres && eat("OWNED")) {
      expect("BY");
      if (!eat("NONE")) (void)qualifiedName();
      continue;
    } else
      break;
    if ((g.sqlserver || g.postgres || compactOptions || g.h2 || db2 || syn.isTiDb) ? used(kind) :
        std::any_of(d.sequenceOptions.begin(), d.sequenceOptions.end(), [&](const auto &option) { return option.first == kind; }))
      fail("duplicate sequence option");
    if (g.sqlserver && kind==SequenceOptionKind::Cache &&
        current().kind!=TokenKind::Number && !at("+") && !at("-")) value=false;
    if (syn.isTiDb && value) eat("=");
    d.sequenceOptions.push_back({kind, value ? ((oceanBaseOracle || oceanBaseMySql) ? sequenceIntegerLiteral(true) : expression()) : 0});
    const SourceRange optRange{begin, previous().range.end};
    if (cstRecorder_ && optRange.end > optRange.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, optRange);
    ranges.push_back(optRange);
  }
  if (!ranges.empty()) context_.ddlOptionLists.push_back(std::move(ranges));
  if ((oceanBaseOracle || oceanBaseMySql) && alter && !completionNameAhead()) {
    if (d.sequenceOptions.empty()) fail("ALTER SEQUENCE requires an option");
    if (used(Option::Start) && !used(Option::Restart)) fail("ALTER SEQUENCE START WITH requires RESTART");
  }
}
const char *mysqlViewAlgorithmName(MySqlViewAlgorithm algorithm) {
  switch (algorithm) {
  case MySqlViewAlgorithm::Undefined: return "UNDEFINED";
  case MySqlViewAlgorithm::Merge: return "MERGE";
  case MySqlViewAlgorithm::TempTable: return "TEMPTABLE";
  case MySqlViewAlgorithm::Unspecified: return "";
  }
  return "";
}
const char *mysqlViewSecurityName(MySqlViewSecurity security) {
  switch (security) {
  case MySqlViewSecurity::Definer: return "DEFINER";
  case MySqlViewSecurity::Invoker: return "INVOKER";
  case MySqlViewSecurity::Unspecified: return "";
  }
  return "";
}
const char *mysqlLoadableResultName(MySqlLoadableResult result) {
  switch (result) {
  case MySqlLoadableResult::String: return "STRING";
  case MySqlLoadableResult::Integer: return "INTEGER";
  case MySqlLoadableResult::Real: return "REAL";
  case MySqlLoadableResult::Decimal: return "DECIMAL";
  }
  return "";
}
bool mysqlLoadableFunctionAhead(const std::vector<Token> &tokens,std::size_t at) {
  const auto keyword=[&](std::size_t position,std::string_view value) {
    return position<tokens.size() && tokens[position].kind==TokenKind::Word &&
           asciiUpper(tokens[position].value)==value;
  };
  if (keyword(at,"AGGREGATE")) return true;
  if (!keyword(at++,"FUNCTION")) return false;
  if (keyword(at,"IF") && keyword(at+1,"NOT") && keyword(at+2,"EXISTS")) at+=3;
  return at<tokens.size() && (tokens[at].kind==TokenKind::Word || tokens[at].kind==TokenKind::Identifier) &&
         keyword(at+1,"RETURNS");
}
TriggerDefiner Parser::storedObjectDefiner() {
  expect("=");
  TriggerDefiner definer;
  if (eat("CURRENT_USER")) {
    definer.currentUser = true;
    if (eat("(")) expect(")");
  } else {
    const auto accountPart = [&] {
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier &&
          current().kind != TokenKind::String)
        fail("expected a MySQL account name or host");
      auto value = take().value;
      if (value.size() > 512)
        fail("account component is too long", DiagnosticCode::ResourceLimit);
      return value;
    };
    const auto hostPart = [&] {
      if (current().kind == TokenKind::String || current().kind == TokenKind::Identifier) {
        auto value = take().value;
        if (value.size() > 512)
          fail("account component is too long", DiagnosticCode::ResourceLimit);
        return value;
      }
      const auto isHostSegment = [&](const Token &tok) {
        return tok.kind == TokenKind::Word || tok.kind == TokenKind::Number ||
               (tok.kind == TokenKind::Symbol && tok.value == "%");
      };
      if (!isHostSegment(current()))
        fail("expected a MySQL account name or host");
      std::string value = take().value;
      while (current().range.begin == previous().range.end) {
        if (current().kind == TokenKind::Number && !current().value.empty() && current().value.front() == '.') {
          value += take().value;
        } else if (at(".") || at("-")) {
          value += take().value;
          if (current().range.begin != previous().range.end || !isHostSegment(current()))
            fail("expected a MySQL account name or host");
          value += take().value;
        } else {
          break;
        }
        if (value.size() > 512)
          fail("account component is too long", DiagnosticCode::ResourceLimit);
      }
      if (value.size() > 512)
        fail("account component is too long", DiagnosticCode::ResourceLimit);
      return value;
    };
    definer.user = accountPart();
    definer.host = eat("@") ? hostPart() : "%";
  }
  return definer;
}
ExprId Parser::postgresIndexExpression() {
  // Only simple names and windowless calls can omit the outer parentheses.
  if (eat("(")) {
    const auto id = expression();
    expect(")");
    return id;
  }
  const auto id = primary();
  const auto &value = astExpr(id);
  if ((value.kind == ExprKind::Name && value.name.size() == 1) ||
      value.kind == ExprKind::Call || value.kind == ExprKind::Cast || value.kind == ExprKind::Extract ||
      (context_.options.extension == SqlExtension::CockroachDb && value.kind == ExprKind::TypeAnnotation))
    return id;
  fail("PostgreSQL index expressions require parentheses");
}

std::vector<ConflictTarget<QualifiedName>::Option> Parser::postgresIndexOptions(bool storage, std::string_view vectorMethod) {
  std::optional<CstSpanGuard> storageGuard;
  storageGuard.emplace(*this, storage ? cst::SyntaxKind::StorageClause : cst::SyntaxKind::OptionClause,
                       current().range.begin);
  std::vector<ConflictTarget<QualifiedName>::Option> options;
  expect("(");
  do {
    syntaxNode();
    if (!vectorMethod.empty() && completionNameAhead()) {
      const auto suggest = [&](const char *option) {
        const auto used = std::any_of(options.begin(), options.end(), [&](const auto &previous) {
          if (previous.name.size() != 1) return false;
          const auto &part = previous.name.front();
          return canonicalIdentifier(context_.dialect, part.text, part.quoted) == option;
        });
        if (!used) nameCompletionProbe_->postgresIndexChoices.emplace_back(option);
      };
      if (vectorMethod == "hnsw") {
        suggest("m");
        suggest("ef_construction");
      } else if (vectorMethod == "ivfflat") suggest("lists");
    }
    options.push_back(postgresIndexOption(storage));
  } while (eat(","));
  expect(")");
  return options;
}
ConflictTarget<QualifiedName>::Option Parser::postgresIndexOption(bool storage) {
    // PostgreSQL reloptions use ColLabel, including reserved identifiers.
    QualifiedName name;
    if (storage) {
      name.push_back(namePart(true));
      if (eat(".")) name.push_back(namePart(true));
    } else {
      name = qualifiedName();
      if (name.size() > 2) fail("operator class option names allow one qualifier");
    }
    Token argument{TokenKind::End, previous().range, {}};
    if (!storage || at("=")) {
      expect("=");
      const auto sign = at("-") || at("+") ? take().value : std::string{};
      const auto kind = current().kind;
      if ((!sign.empty() && kind != TokenKind::Number) ||
          (kind != TokenKind::Number && kind != TokenKind::String &&
           kind != TokenKind::Word && kind != TokenKind::Identifier))
        fail("index option requires a numeric value, string, or name");
      argument = take();
      if (kind == TokenKind::Word || kind == TokenKind::Identifier)
        context_.identifierRanges.push_back(argument.range);
      argument.value = sign + argument.value;
    }
    return {std::move(name), std::move(argument)};
}
const char *sqlServerViewAttributeName(SqlServerViewAttribute attribute) {
  switch (attribute) {
  case SqlServerViewAttribute::Encryption: return "ENCRYPTION";
  case SqlServerViewAttribute::SchemaBinding: return "SCHEMABINDING";
  case SqlServerViewAttribute::ViewMetadata: return "VIEW_METADATA";
  }
  return "";
}

void Parser::mysqlViewHeader(ModelDdl &d, bool altering) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (!(syn.isMySqlOrMariaDb || syn.isTiDb) ||
      !(at("ALGORITHM") || at("DEFINER") || at("SQL"))) return;
  CstSpanGuard headerGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  const auto words = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  auto &header = d.mysqlViewOptions.emplace();
  if (eat("ALGORITHM")) {
    expect("=");
    words({"UNDEFINED", "MERGE", "TEMPTABLE"});
    if (eat("UNDEFINED")) header.algorithm = MySqlViewAlgorithm::Undefined;
    else if (eat("MERGE")) header.algorithm = MySqlViewAlgorithm::Merge;
    else {
      expect("TEMPTABLE");
      header.algorithm = MySqlViewAlgorithm::TempTable;
    }
  }
  words({"DEFINER", "SQL SECURITY", "VIEW"});
  if (eat("DEFINER")) {
    header.definer = storedObjectDefiner();
    words({"SQL SECURITY", "VIEW"});
  }
  if (eat("SQL")) {
    words({"SECURITY"});
    expect("SECURITY");
    words({"DEFINER", "INVOKER"});
    if (eat("DEFINER")) header.security = MySqlViewSecurity::Definer;
    else {
      expect("INVOKER");
      header.security = MySqlViewSecurity::Invoker;
    }
  }
  words({"VIEW"});
  if (header.definer && header.algorithm == MySqlViewAlgorithm::Unspecified &&
      header.security == MySqlViewSecurity::Unspecified) {
    words({"EVENT"});
    if (!altering) words({"FUNCTION", "PROCEDURE", "TRIGGER"});
  }
  if (!at("VIEW")) fail("MySQL view options must be followed by VIEW");
}

void Parser::defaultMaterializedViewQueryTail(ModelDdl &ddl) {
  if (!eat("WITH")) return;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  if (!ddlGrammar().postgres) fail("materialized WITH DATA is PostgreSQL-specific");
  ddl.withNoData = eat("NO");
  expect("DATA");
}


void Parser::defaultCreateTableQueryTail(ModelDdl &ddl) {
  if (!ddlGrammar().postgres || !eat("WITH")) return;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  expect("NO");
  expect("DATA");
  ddl.withNoData = true;
}

void Parser::postgresViewOptions(ModelDdl &ddl, bool altering) {
  const auto suggest = [&](std::initializer_list<std::string_view> words) {
    if (!completionNameAhead()) return;
    for (const auto word : words) nameCompletionProbe_->keywords.emplace_back(word);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  if (!altering) {
    suggest({"WITH ("});
    if (!at("WITH")) return;
  }
  auto options = std::make_shared<PgViewOptions>();
  options->origin.begin = current().range.begin;
  const bool reset = altering && eat("RESET");
  if (!altering) take();
  else if (!reset) {
    expect("SET");
    suggest({"SCHEMA", "("});
  }
  expect("(");
  using Key = PgViewOptionKey;
  const auto used = [&](Key key) {
    if (reset) return std::find(options->reset.begin(), options->reset.end(), key) != options->reset.end();
    if (key == Key::Barrier) return options->securityBarrier.has_value();
    if (key == Key::Invoker) return options->securityInvoker.has_value();
    return options->check.has_value();
  };
  do {
    if (!used(Key::Barrier)) suggest({"security_barrier"});
    if (!used(Key::Invoker) && context_.options.postgresAtLeast(15)) suggest({"security_invoker"});
    if (!ddl.postgresRecursiveView && !used(Key::Check)) suggest({"check_option"});
    const auto part = namePart();
    const auto key = canonicalIdentifier(context_.dialect, part.text, part.quoted);
    if (key != "check_option" && key != "security_barrier" && key != "security_invoker")
      fail("不支持的 PostgreSQL 视图选项");
    const auto kind = key == "check_option" ? Key::Check : key == "security_barrier" ? Key::Barrier : Key::Invoker;
    if (kind == Key::Check && ddl.postgresRecursiveView)
      fail("递归视图不能指定 check_option", DiagnosticCode::InvalidQueryShape);
    if (kind == Key::Invoker && !context_.options.postgresAtLeast(15))
      fail("security_invoker 需要 PostgreSQL 15 或更高版本", DiagnosticCode::UnsupportedVersion);
    if (used(kind)) fail("重复的 PostgreSQL 视图选项", DiagnosticCode::InvalidQueryShape);
    if (reset) {
      options->reset.push_back(kind);
      if (at("=")) fail("RESET 视图选项只接受名称");
    } else if (kind == Key::Check) {
      suggest({"="});
      expect("=");
      suggest({"local", "cascaded"});
      if (current().kind != TokenKind::Word && current().kind != TokenKind::String &&
          current().kind != TokenKind::Identifier)
        fail("check_option 需要 local 或 cascaded");
      const auto mode = asciiUpper(current().value);
      if (mode == "LOCAL") options->check = PgViewCheck::Local;
      else if (mode == "CASCADED") options->check = PgViewCheck::Cascaded;
      else fail("check_option 需要 local 或 cascaded");
      take();
    } else {
      auto &option = kind == Key::Barrier ? options->securityBarrier : options->securityInvoker;
      suggest({"="});
      option = true;
      if (eat("=")) {
        suggest({"true", "false"});
        const auto &token = current();
        if (token.kind != TokenKind::Word && token.kind != TokenKind::String &&
            token.kind != TokenKind::Identifier && token.kind != TokenKind::Number)
          fail("视图安全选项需要布尔值");
        option = postgresBooleanOption(token.value);
        if (!option) fail("视图安全选项需要布尔值");
        take();
      }
    }
  } while (eat(","));
  expect(")");
  options->origin.end = previous().range.end;
  if (cstRecorder_ && options->origin.end > options->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, options->origin);
  ddl.postgresViewOptions = std::move(options);
}

void Parser::postgresAlterView(ModelDdl &ddl) {
  CstSpanGuard viewGuard(*this, cst::SyntaxKind::ViewClause, current().range.begin);
  if (ddl.name.size() > 3) fail("PostgreSQL 视图名最多允许数据库、模式和对象名三部分");
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto noteViewCol = [&] {
    if (!ddl.name.empty() && completionNameAhead()) { ModelTable t; t.name = ddl.name; noteTableColumn(t); }
  };
  const bool columnRename = context_.options.postgresAtLeast(13);
  suggest({"ALTER COLUMN", "RENAME TO", "OWNER TO", "SET SCHEMA", "SET (", "RESET ("});
  if (columnRename && completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("RENAME COLUMN");
  if (eat("OWNER")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
    suggest({"TO"});
    expect("TO");
    auto owner = postgresNamespaceOwner();
    if (owner.kind == PgRoleReferenceKind::CurrentRole && !context_.options.postgresAtLeast(14))
      fail("OWNER TO CURRENT_ROLE 需要 PostgreSQL 14 或更高版本", DiagnosticCode::UnsupportedVersion);
    BasicPgRoleReference<std::string> lowered{owner.kind, {}, owner.origin};
    if (owner.name) lowered.name = canon(*owner.name);
    ddl.postgresViewOwner = std::make_shared<const BasicPgRoleReference<std::string>>(std::move(lowered));
    return;
  }
  if (at("SET") && at("SCHEMA", 1)) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take();
    take();
    const auto schema = referencedName(NameCompletionKind::Schema);
    if (schema.size() != 1) fail("SET SCHEMA 需要未限定的模式名");
    ddl.postgresViewSchema = canon(schema.front());
    return;
  }
  if (at("SET") || at("RESET")) {
    postgresViewOptions(ddl, true);
    return;
  }
  auto &action = ddl.actions.emplace_back();
  action.origin.begin = current().range.begin;
  CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, action.origin.begin);
  if (eat("RENAME")) {
    if (columnRename) suggest({"TO", "COLUMN"});
    else suggest({"TO"});
    if (eat("TO")) {
      action.kind = AlterKind::RenameTable;
    } else {
      if (!columnRename)
        fail("ALTER VIEW RENAME COLUMN 需要 PostgreSQL 13 或更高版本", DiagnosticCode::UnsupportedVersion);
      eat("COLUMN");
      noteViewCol();
      action.kind = AlterKind::RenameColumn;
      action.name = canon(namePart());
      suggest({"TO"});
      expect("TO");
    }
    action.newName = canon(namePart());
  } else {
    expect("ALTER");
    suggest({"COLUMN"});
    eat("COLUMN");
    noteViewCol();
    action.name = canon(namePart());
    suggest({"SET DEFAULT", "DROP DEFAULT"});
    const bool set = eat("SET");
    if (!set) expect("DROP");
    suggest({"DEFAULT"});
    expect("DEFAULT");
    action.kind = set ? AlterKind::SetDefault : AlterKind::DropDefault;
    if (set) action.value = expression();
  }
  action.origin.end = previous().range.end;
}

} // namespace quesail::sql::compiler
