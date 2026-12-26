#include "../mysql_array_index.hpp"
#include "../doris_signature.hpp"
#include "frontends.hpp"
#include "quesail/sql/compiler/mysql_numeric.hpp"
#include <algorithm>
#include "quesail/sql/compiler/dialect_features.hpp"
#include <limits>
#include <unordered_set>
#include "../mysql_variables.hpp"
#include "mysql_corpus_extensions.hpp"
namespace quesail::sql::compiler {
void MySQLParser::columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  // Only apply to native column definitions, not CAST, routines, or expressions.
  if (context_.dialect != Dialect::MariaDB &&
      !(context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None)) return;
  const auto &type = column.type;
  if (type.name.size() != 1 || type.isQuoted(0) || type.arrayDimensions) return;
  const auto name = asciiUpper(type.name.front());
  const auto has = [&](const char *modifier) {
    return std::find(type.modifiers.begin(), type.modifiers.end(), modifier) != type.modifiers.end();
  };
  const bool unsignedType = has("UNSIGNED"), zerofill = has("ZEROFILL");
  if (!mysqlNumericColumn(name)) {
    if ((unsignedType || zerofill) &&
        (name == "ENUM" || name == "SET" || name == "CHAR" || name == "VARCHAR" ||
         name == "BINARY" || name == "VARBINARY" || name == "TEXT" || name == "BLOB" ||
         name == "DATE" || name == "DATETIME" || name == "TIMESTAMP" || name == "TIME" || name == "JSON")) {
      context_.report(DiagnosticCode::InvalidQueryShape, type.origin,
                      "UNSIGNED and ZEROFILL require a numeric column type");
      throw ParseFailure{};
    }
    return;
  }
  if ((unsignedType || zerofill) && at("("))
    fail("place the width or precision before UNSIGNED and ZEROFILL, for example INT(11) UNSIGNED",
         DiagnosticCode::InvalidQueryShape);
  if (!completionNameAhead() || zerofill || at("(", 1) || at("UNSIGNED", 1)) return;
  nameCompletionProbe_->mysqlUnsignedOption = !unsignedType;
  nameCompletionProbe_->mysqlZerofillOption = !at("ZEROFILL", 1);
}

void Parser::mysqlArraySuffix(std::size_t begin, const BasicTypeSpec<std::vector<std::string>> &type,
                             std::string_view charset, bool explicitInteger) {
  if (!mysqlIndexCast_ || mysqlIndexCast_->begin != begin) {
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None && at("ARRAY"))
      fail("ARRAY 只能用于多值索引最外层的 CAST，不能用于普通查询、嵌套转换或 CONVERT",
           DiagnosticCode::InvalidQueryShape);
    return;
  }
  const bool completing = completionNameAhead();
  if (!completing && !at("ARRAY")) return;
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlMultiValuedIndex);
  const bool stored = context_.names.localScope || context_.names.mySqlTriggerRows ||
      context_.names.environment != SemanticEnvironment::Sql;
  const auto name = type.name.size() == 1 && !type.isQuoted(0)
      ? asciiUpper(type.name.front()) : std::string{};
  const auto *error = mysql_array_index::elementError(name, type, charset, explicitInteger);
  if (completing && !stored && !mysqlIndexCast_->alreadyMultiValued && !error &&
      status == FeatureStatus::Available && !at("ARRAY", 1)) {
    nameCompletionProbe_->keywords.emplace_back("ARRAY");
    nameCompletionProbe_->keywordPunctuation = true;
  }
  if (!at("ARRAY")) return;
  if (status != FeatureStatus::Available)
    fail("多值索引需要 MySQL 8.0.17 或更高版本", status == FeatureStatus::RequiresNewerVersion
         ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
  if (stored)
    fail("MySQL 存储程序内不能使用多值索引的 ARRAY 转换", DiagnosticCode::UnsupportedSyntax);
  if (mysqlIndexCast_->alreadyMultiValued)
    fail("同一索引只能包含一个多值键", DiagnosticCode::InvalidQueryShape);
  if (error) {
    context_.report(DiagnosticCode::InvalidQueryShape, type.origin, error);
    throw ParseFailure{};
  }
  const auto keyword = take().range;
  context_.ddlOptionKeywords.push_back(keyword);
  mysqlIndexCast_->key.mysqlArray =
      std::make_shared<const MySqlArrayIndexPart>(MySqlArrayIndexPart{keyword, explicitInteger});
}

std::optional<ModelStatement> MySQLParser::dialectStatement() {
  if (isOlapExtension(context_.options.extension)) {
    if (at("REFRESH")) return olapMetadataRefresh();
    return olapNamespaceStatement();
  }
  if (context_.options.extension != SqlExtension::None || (context_.dialect != Dialect::MySQL && !(context_.dialect == Dialect::MariaDB && at("BACKUP")))) return {};
  if (auto ext = extendedMySqlStatement()) return ext;
  if (auto clone = parseMySqlCloneStatement(context_, tokens_, cursor_)) {
    if (clone->error) {
      context_.report(clone->error->code, clone->error->range, clone->error->message);
      throw ParseFailure{};
    }
    advanceCursorTo(clone->next);
    return std::move(clone->statement);
  }
  if (!eat("USE")) return {}; CstSpanGuard cstGuard(*this, cst::SyntaxKind::UseSchemaStatement, previous().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::UseSchema;
  const auto database = referencedName(NameCompletionKind::Database);
  if (database.size() != 1) fail("MySQL USE requires one database name");
  statement.useSchema = canon(database.front());
  return statement;
}

  // Preserve catalog vs database changes separately.
std::optional<ModelStatement> MySQLParser::olapNamespaceStatement() {
  const bool star = context_.options.extension == SqlExtension::StarRocks;
  const bool set = star && at("SET") && at("CATALOG", 1);
  const bool change = !star && at("SWITCH");
  if (!set && !change && !at("USE")) return {}; CstSpanGuard cstGuard(*this, cst::SyntaxKind::UseSchemaStatement, current().range.begin);

  ModelStatement statement;
  statement.kind = StatementKind::UseSchema;
  auto command = std::make_shared<OlapNamespace>();
  command->origin.begin = current().range.begin;
  const auto keyword = [&] { context_.ddlOptionKeywords.push_back(take().range); };
  keyword();
  if (set) keyword();
  const auto catalogIdentifier = [&] {
    const auto part = namePart();
    command->catalog = part.text;
    command->catalogRange = part.range;
  };
  if (set || change) {
    command->kind = set ? OlapNamespaceKind::SetCatalog : OlapNamespaceKind::SwitchCatalog;
    if (set && current().kind == TokenKind::String) {
      command->catalogRange = current().range;
      command->catalog = take().value;
      command->catalogLiteral = true;
    } else catalogIdentifier();
  } else if (star && current().kind == TokenKind::String) {
    // Historical StarRocks syntax: USE 'CATALOG <name>'.
    command->kind = OlapNamespaceKind::UseCatalog;
    command->catalogRange = current().range;
    const auto text = take().value;
    constexpr auto whitespace = " \t\n\r\f\v";
    const auto separator = text.find_first_of(whitespace);
    const auto name = text.find_first_not_of(whitespace, separator);
    if (name == std::string::npos || asciiUpper(text.substr(0, separator)) != "CATALOG" ||
        text.find_first_of(whitespace, name) != std::string::npos)
      fail("StarRocks 需要 USE 'CATALOG 目录名'");
    command->catalog = text.substr(name);
    command->catalogLiteral = true;
  } else {
    if (at(".", 1)) {
      catalogIdentifier();
      expect(".");
      statement.useSchema = canon(namePart(true));
    } else {
      statement.useSchema = canon(namePart());
    }
  }
  if (command->catalog && (command->catalog->find_first_not_of(" \t\n\r\f\v") == std::string::npos ||
                           command->catalog->find('\0') != std::string::npos))
    fail("目录名称无效", DiagnosticCode::InvalidQueryShape);
  if (at(".")) fail("USE 只支持数据库名或目录名.数据库名");
  command->origin.end = previous().range.end;
  statement.olapNamespace = std::move(command);
  return statement;
}

  // External metadata refresh does not populate or rebuild a materialized view.
ModelStatement MySQLParser::olapMetadataRefresh() { CstSpanGuard cstGuard(*this, cst::SyntaxKind::OlapMetadataRefreshStatement, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::OlapMetadataRefresh;
  auto refresh = std::make_shared<BasicOlapRefresh<std::vector<std::string>>>();
  refresh->origin.begin = current().range.begin;
  const auto keyword = [&](std::string_view word) {
    expect(word);
    context_.ddlOptionKeywords.push_back(previous().range);
  };
  const bool star = context_.options.extension == SqlExtension::StarRocks;
  keyword("REFRESH");
  if (star) {
    keyword("EXTERNAL");
    keyword("TABLE");
  } else if (at("CATALOG")) {
    keyword("CATALOG");
    refresh->kind = OlapRefreshKind::Catalog;
  } else if (at("DATABASE")) {
    keyword("DATABASE");
    refresh->kind = OlapRefreshKind::Database;
  } else keyword("TABLE");

  const bool table = refresh->kind == OlapRefreshKind::Table;
  const bool database = refresh->kind == OlapRefreshKind::Database;
  if (table || database)
    refresh->target = canon(referencedName(table ? NameCompletionKind::Table : NameCompletionKind::Database));
  else refresh->target.push_back(canon(namePart()));
  if (refresh->target.size() > (table ? 3u : database ? 2u : 1u) || at("."))
    fail("刷新目标的名称层级过多");
  if (star && at("PARTITION")) {
    keyword("PARTITION");
    expect("(");
    do {
      syntaxNode();
      if (current().kind != TokenKind::String ||
          current().value.find_first_not_of(" \t\r\n") == std::string::npos ||
          current().value.find('\0') != std::string::npos)
        fail("PARTITION 需要带引号的非空分区名");
      auto partition = take();
      refresh->partitions.push_back({std::move(partition.value), partition.range});
    } while (eat(","));
    expect(")");
  } else if (!table && at("PROPERTIES")) {
    refresh->policyRange.begin = current().range.begin;
    keyword("PROPERTIES");
    std::vector<std::pair<std::string, std::string>> properties;
    olapProperties(properties);
    refresh->policyRange.end = previous().range.end;
    if (properties.size() != 1 || asciiUpper(properties.front().first) != "INVALID_CACHE")
      fail("REFRESH 仅支持 invalid_cache 属性", DiagnosticCode::UnsupportedSyntax);
    const auto value = asciiUpper(properties.front().second);
    if (value != "TRUE" && value != "FALSE")
      fail("invalid_cache 需要 true 或 false", DiagnosticCode::InvalidQueryShape);
    refresh->invalidCache = value == "TRUE";
  }
  refresh->origin.end = previous().range.end;
  result.olapRefresh = std::move(refresh);
  return result;
}

  // Contextual OLAP keywords avoid reserving identifiers in MySQL expressions.
void OlapParser::viewWords(std::initializer_list<std::string_view> words) {
  if (!completionNameAhead()) return;
  for (auto word : words) nameCompletionProbe_->keywords.emplace_back(word);
  nameCompletionProbe_->keywordPunctuation = true;
}

bool OlapParser::viewKeyword(std::string_view word) {
  if (!eat(word)) return false;
  context_.ddlOptionKeywords.push_back(previous().range);
  return true;
}

void OlapParser::requireViewKeyword(std::string_view word) {
  viewWords({word});
  expect(word);
  context_.ddlOptionKeywords.push_back(previous().range);
}

std::string StarRocksParser::viewString(SourceRange &range) {
  if (current().kind != TokenKind::String) fail("expected a quoted materialized view option");
  range = current().range;
  return take().value;
}

QualifiedName StarRocksParser::viewName() {
  auto name = referencedName(NameCompletionKind::MaterializedView);
  if (name.size() > 2) fail("expected [database.]materialized_view");
  return name;
}

void StarRocksParser::refreshScheme(OlapViewOptions<std::string> &view) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  if (view.refresh != OlapRefreshMode::Unspecified) fail("duplicate materialized view refresh clause");
  view.refreshOrigin.begin = current().range.begin;
  requireViewKeyword("REFRESH");
  viewWords({"DEFERRED", "IMMEDIATE"});
  if (viewKeyword("DEFERRED")) view.start = OlapRefreshStart::Deferred;
  else if (viewKeyword("IMMEDIATE")) view.start = OlapRefreshStart::Immediate;
  viewWords({"ASYNC", "MANUAL", "SCHEDULE", "ON_CHANGE"});
  if (viewKeyword("ASYNC")) view.refresh = OlapRefreshMode::Async;
  else if (viewKeyword("MANUAL")) view.refresh = OlapRefreshMode::Manual;
  else if (viewKeyword("ON_CHANGE")) view.refresh = OlapRefreshMode::OnChange;
  else if (viewKeyword("SCHEDULE")) view.refresh = OlapRefreshMode::Schedule;
  else fail("expected ASYNC, SCHEDULE, ON_CHANGE or MANUAL");

  const bool legacy = view.refresh == OlapRefreshMode::Async;
  if (legacy) viewWords({"START", "EVERY"});
  if (view.refresh == OlapRefreshMode::Schedule || (legacy && (at("START") || at("EVERY")))) {
    auto &schedule = view.schedule.emplace();
    if (!legacy) viewWords({"START"});
    if (viewKeyword("START")) {
      expect("(");
      schedule.startTime = viewString(schedule.startRange);
      expect(")");
    }
    requireViewKeyword("EVERY");
    expect("(");
    requireViewKeyword("INTERVAL");
    schedule.intervalRange = current().range;
    schedule.interval = ddlUnsignedInteger();
    viewWords({"DAY", "HOUR", "MINUTE", "SECOND"});
    if (!viewKeyword("DAY") && !viewKeyword("HOUR") && !viewKeyword("MINUTE") && !viewKeyword("SECOND"))
      fail("expected DAY, HOUR, MINUTE or SECOND in a materialized view refresh interval");
    schedule.unit = asciiUpper(previous().value);
    schedule.unitRange = previous().range;
    expect(")");
  } else if (at("START") || at("EVERY")) {
    fail("a refresh interval requires SCHEDULE or ASYNC");
  }
  view.refreshOrigin.end = previous().range.end;
}

void StarRocksParser::noteViewKey(const ModelDdl &ddl, const std::vector<std::string> &previousKeys) {
  if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
  nameCompletionProbe_->starRocksViewKey = true;
  if (ddl.columns.empty()) return;
  for (const auto &column : ddl.columns) nameCompletionProbe_->olapOutputs.push_back(column);
  for (const auto &column : previousKeys) nameCompletionProbe_->starRocksEarlierKeys.push_back(column);
}

void StarRocksParser::layoutKeyColumns(const ModelDdl &ddl, std::vector<std::string> &columns) {
  if (ddl.object != ObjectKind::MaterializedView) { columnList(columns); return; }
  expect("(");
  do {
    syntaxNode();
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("too many materialized view layout columns", DiagnosticCode::ResourceLimit);
    noteViewKey(ddl, columns);
    columns.push_back(canon(namePart()));
  } while (eat(","));
  expect(")");
}

void StarRocksParser::partitionScheme(const ModelDdl &ddl, OlapViewOptions<std::string> &view) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
  if (view.partitionColumn) fail("duplicate materialized view partition clause");
  view.partitionOrigin.begin = current().range.begin;
  requireViewKeyword("PARTITION");
  requireViewKeyword("BY");
  const bool grouped = eat("(");
  const auto column = [&] {
    syntaxNode();
    if (view.partitionColumnRanges.size() >= context_.options.limits.columnsPerQuery)
      fail("too many materialized view partition columns", DiagnosticCode::ResourceLimit);
    noteViewKey(ddl, view.additionalPartitionColumns);
    if (view.partitionColumn && nameCompletionProbe_ && !nameCompletionProbe_->olapOutputs.empty() &&
        nameCompletionProbe_->offset == current().range.begin)
      nameCompletionProbe_->starRocksEarlierKeys.push_back(*view.partitionColumn);
    const auto part = namePart();
    view.partitionColumnRanges.push_back(part.range);
    if (!view.partitionColumn) view.partitionColumn = canon(part);
    else view.additionalPartitionColumns.push_back(canon(part));
  };
  viewWords({"DATE_TRUNC", "STR2DATE"});
  if (at("DATE_TRUNC") && at("(", 1)) {
    requireViewKeyword("DATE_TRUNC");
    expect("(");
    if (current().kind != TokenKind::String) fail("expected a quoted DATE_TRUNC unit");
    const auto unit = asciiUpper(current().value);
    if (unit != "HOUR" && unit != "DAY" && unit != "WEEK" && unit != "MONTH" &&
        unit != "QUARTER" && unit != "YEAR")
      fail("unsupported materialized view DATE_TRUNC unit", DiagnosticCode::UnsupportedSyntax);
    view.dateTruncUnit = take().value;
    expect(",");
    column();
    expect(")");
  } else if (at("STR2DATE") && at("(", 1)) {
    requireViewKeyword("STR2DATE");
    expect("(");
    column();
    expect(",");
    if (current().kind != TokenKind::String || current().value.empty()) fail("expected a quoted STR2DATE format");
    view.str2dateFormat = take().value;
    expect(")");
  } else {
    column();
    if (grouped) while (eat(",")) column();
  }
  if (grouped) expect(")");
  view.partitionOrigin.end = previous().range.end;
}

std::optional<ModelStatement> DorisParser::dialectStatement() {
  if ((at("CREATE") || at("DROP")) && at("INVERTED", 1)) return indexPolicy(at("DROP"));
  if (at("BUILD")) return indexBuild(false);
  if (at("CANCEL") && at("BUILD", 1)) return indexBuild(true);
  if (auto ext = dorisExtendedStatement()) return ext; return MySQLParser::dialectStatement();
}

ModelStatement DorisParser::indexPolicy(bool drop) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::DorisIndexStatement, current().range.begin);
  ModelStatement result;
  result.kind = drop ? StatementKind::DorisDropIndexPolicy : StatementKind::DorisCreateIndexPolicy;
  auto change = std::make_shared<ModelDorisIndexPolicy>();
  change->origin.begin = current().range.begin;
  expect(drop ? "DROP" : "CREATE");
  requireViewKeyword("INVERTED");
  requireViewKeyword("INDEX");
  for (const auto &entry : detail::dorisIndexPolicies) {
    const bool available = detail::dorisPolicyAvailable(context_.options, entry.listing);
    if (available) viewWords({entry.keyword});
    if (!at(entry.keyword)) continue;
    if (!available) fail("当前版本不支持该倒排索引组件", DiagnosticCode::UnsupportedVersion);
    change->listing = entry.listing;
    change->kindRange = current().range;
    viewKeyword(entry.keyword);
    break;
  }
  if (!dorisIndexPolicyListing(change->listing)) fail("需要倒排索引组件类型");
  viewWords({drop ? "IF EXISTS" : "IF NOT EXISTS"});
  if (eat("IF")) {
    if (!drop) expect("NOT");
    expect("EXISTS");
    change->guarded = true;
  }
  const auto rawName = namePart(); change->name = canon(rawName); change->nameRange = rawName.range;
  if (!drop) {
    requireViewKeyword("PROPERTIES");
    change->propertiesRange.begin = previous().range.begin;
    olapProperties(change->properties, &change->propertyRanges, {}, change->listing);
    change->propertiesRange.end = previous().range.end;
  }
  change->origin.end = previous().range.end;
  result.dorisIndexPolicy = std::move(change);
  return result;
}

    // Backfilling or cancelling an index job preserves missing selectors.
ModelStatement DorisParser::indexBuild(bool cancel) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::DorisIndexStatement, current().range.begin);
  ModelStatement result;
  result.kind = cancel ? StatementKind::DorisCancelBuildIndex : StatementKind::DorisBuildIndex;
  auto build = std::make_shared<ModelDorisIndexBuild>();
  build->origin.begin = current().range.begin;
  if (cancel) requireViewKeyword("CANCEL");
  requireViewKeyword("BUILD");
  requireViewKeyword("INDEX");
  if (!cancel && !at("ON")) {
    const auto rawIndex = namePart(); build->index = canon(rawIndex); build->indexRange = rawIndex.range;
  }
  requireViewKeyword("ON");
  const auto rawTable = referencedName(NameCompletionKind::Table);
  if (rawTable.size() > 3 || at(".")) fail("索引构建目标最多包含目录、数据库和表名");
  build->tableRange = {rawTable.front().range.begin, rawTable.back().range.end}; build->table = canon(rawTable);
  if (cancel && eat("(")) {
    build->selectorRange.begin = previous().range.begin;
    std::unordered_set<std::uint64_t> seen;
    do {
      syntaxNode();
      const auto range = current().range;
      const auto job = ddlUnsignedInteger();
      if (job > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
          !seen.insert(job).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, range, "索引构建任务编号重复或超出范围");
        throw ParseFailure{};
      }
      build->jobs.push_back({job, range});
    } while (eat(","));
    expect(")");
    build->selectorRange.end = previous().range.end;
  } else if (!cancel && (at("PARTITION") || at("PARTITIONS") || at("TEMPORARY"))) {
    build->selectorRange.begin = current().range.begin;
    build->temporary = viewKeyword("TEMPORARY");
    const bool plural = viewKeyword("PARTITIONS");
    if (!plural) requireViewKeyword("PARTITION");
    const bool list = eat("(");
    if (!list && plural) fail("PARTITIONS 需要带括号的分区名列表");
    std::unordered_set<std::string> seen;
    do {
      syntaxNode();
      const auto part = namePart();
      const auto &name = part.text;
      if (!seen.insert(asciiUpper(name)).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, part.range, "索引构建分区名重复");
        throw ParseFailure{};
      }
      build->partitions.push_back({name, part.range});
    } while (list && eat(","));
    if (list) expect(")");
    build->selectorRange.end = previous().range.end;
  }
  build->origin.end = previous().range.end;
  result.dorisIndexBuild = std::move(build);
  return result;
}

ExprId DorisParser::specializedValue() {
  const bool safe = at("TRY_CAST");
  if (clickHouseLambdaAhead()) return lambdaExpression(); if (auto ext = dorisExtendedValue()) return ext; if ((!safe && !at("CAST")) || !at("(", 1)) return 0;
  if (safe && detail::dorisBefore4(context_.options))
    fail("Doris 4.0 起支持 TRY_CAST", DiagnosticCode::UnsupportedVersion);
  const auto start = take().range.begin; CstSpanGuard cstGuard(*this, cst::SyntaxKind::CastExpression, start);
  expect("(");
  const auto value = expression();
  requireScalar(value);
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"AS"};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  expect("AS");
  if (!safe) return castType(value, start, true);

    // Keep failure-to-NULL semantics distinct from a normal Cast node.
  auto target = typeSpec();
  if (!target.structured && !target.arrayDimensions) {
    if (target.name.size() != 1 || target.isQuoted(0) ||
        !detail::dorisSignatureType(asciiUpper(target.name.front())))
      fail("暂不支持此 Doris TRY_CAST 目标类型", DiagnosticCode::UnsupportedSyntax);
  }
  expect(")");
  auto converted = makeExpr(ExprKind::Convert, {start, previous().range.end}, "TRY_CAST", typeNameAsQualified(target), {value});
  converted.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(target));
  return node(std::move(converted));
}

ExprId DorisParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("Doris 下标访问路径过深", DiagnosticCode::ResourceLimit);
    requireScalar(base);
    const auto begin = astExpr(base).origin.begin;
    expect("[");
    const auto key = expression();
    requireScalar(key);
    expect("]");
    // Keep each lookup separate for nested heterogeneous collections.
    base = node(ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, key});
  }
  return base;
}

bool DorisParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("<")) return false;
  if (collectionDepth_ >= detail::dorisCollectionLimit)
    fail("Doris 集合类型嵌套超过限制", DiagnosticCode::ResourceLimit);
  // Count collection levels independently of surrounding query nesting.
  struct Depth {
    std::size_t &value;
    ~Depth() { --value; }
  } guard{collectionDepth_};
  ++collectionDepth_;
  return warehouseAngleTypeArguments(type);
}

void DorisParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  // ARRAY is represented by the element and its rank. The element was
  // already checked by the nested typeSpec() before increasing the rank.
  if (type.arrayDimensions || type.structured) {
    if (!type.modifiers.empty()) fail("集合类型不能使用数值修饰符");
    return;
  }
  if (type.name.empty()) return;
  const auto token = asciiUpper(type.name.front());
  if (type.name.size() == 1 && !type.isQuoted(0) &&
      (token == "ARRAY" || token == "MAP" || token == "STRUCT"))
    fail("Doris 的 ARRAY、MAP 和 STRUCT 需要用尖括号指定成员类型");
  if (token == "TIMESTAMPTZ" && !type.isQuoted(0) && type.name.size() == 1 &&
      detail::dorisBefore4(context_.options))
    fail("此 Doris 版本不支持 TIMESTAMPTZ", DiagnosticCode::UnsupportedVersion);
  if (!collectionDepth_) return;
  if (type.name.size() != 1 || type.isQuoted(0) || !detail::dorisSignatureType(token))
    fail("不支持此 Doris 集合成员类型", DiagnosticCode::UnsupportedSyntax);
  if (!detail::validDorisSignatureType(token, type))
    fail("集合成员类型的长度、精度或修饰符不正确", DiagnosticCode::InvalidQueryShape);
}

void StarRocksParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0) || type.structured) return;
  const auto base = asciiUpper(type.name.front());
  // A successfully parsed ARRAY is already normalized to its element
  // type plus rank. Do not accept an unparameterized collection as a UDT.
  if (base == "ARRAY" || base == "MAP" || base == "STRUCT")
    fail("StarRocks ARRAY, MAP and STRUCT require angle-bracket type parameters");
}

template<class Options>
std::shared_ptr<Options> OlapParser::readIndexOptions(SourceRange name, SourceRange column) {
  auto options = std::make_shared<Options>();
  options->nameRange = name;
  options->columnRange = column;
  indexOptions(*options);
  return options;
}

void OlapParser::indexOptions(DorisIndexOptions &index) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  const auto &language = context_.options;
  const bool legacy = detail::dorisBefore4(language);
  viewWords({"USING"});
  if (viewKeyword("USING")) {
    viewWords({"INVERTED", "NGRAM_BF"});
    if (!legacy) viewWords({"ANN"});
    if (legacy) viewWords({"BITMAP"});
    index.typeRange = current().range;
    if (viewKeyword("INVERTED")) index.type = DorisIndexType::Inverted;
    else if (viewKeyword("NGRAM_BF")) index.type = DorisIndexType::NgramBf;
    else if (at("ANN")) {
      if (detail::dorisIndexUnavailable(language, DorisIndexType::Ann))
        fail("Doris 4.0 起支持 ANN 索引", DiagnosticCode::UnsupportedVersion);
      viewKeyword("ANN");
      index.type = DorisIndexType::Ann;
    } else if (at("BITMAP")) {
      if (detail::dorisIndexUnavailable(language, DorisIndexType::Bitmap))
        fail("Doris 4.0 起不再支持 BITMAP 索引", DiagnosticCode::UnsupportedVersion);
      viewKeyword("BITMAP");
      index.type = DorisIndexType::Bitmap;
    } else fail("需要 Doris 索引类型");
  }
  viewWords({"PROPERTIES"});
  if (viewKeyword("PROPERTIES")) {
    index.propertiesRange.begin = previous().range.begin;
    olapProperties(index.properties, &index.propertyRanges, index.type);
    index.propertiesRange.end = previous().range.end;
  }
  viewWords({"COMMENT"});
  if (viewKeyword("COMMENT")) {
    if (current().kind != TokenKind::String) fail("索引注释需要字符串");
    index.commentRange = current().range;
    index.comment = take().value;
  }
}

void OlapParser::indexOptions(StarRocksIndexOptions &index) { CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  viewWords({"USING"});
  if (viewKeyword("USING")) {
    viewWords({"BITMAP", "GIN", "NGRAMBF", "VECTOR"});
    index.typeRange = current().range;
    if (viewKeyword("BITMAP")) index.type = StarRocksIndexType::Bitmap;
    else if (viewKeyword("GIN")) index.type = StarRocksIndexType::Gin;
    else if (viewKeyword("NGRAMBF")) index.type = StarRocksIndexType::NgramBf;
    else if (viewKeyword("VECTOR")) index.type = StarRocksIndexType::Vector;
    else fail("expected BITMAP, GIN, NGRAMBF or VECTOR as the StarRocks index type");
    if (at("(")) olapProperties(index.properties);
  }
  viewWords({"COMMENT"});
  if (viewKeyword("COMMENT")) {
    if (current().kind != TokenKind::String) fail("expected a quoted StarRocks index comment");
    index.commentRange = current().range;
    index.comment = take().value;
  }
}

bool OlapParser::customInlineIndexAhead(std::size_t offset) const {
  // KEY and UNIQUE INDEX must not fall through to the MySQL index grammar.
  return at("INDEX", offset) || at("KEY", offset) || at("FULLTEXT", offset) || at("SPATIAL", offset) ||
         (at("UNIQUE", offset) && (at("INDEX", offset + 1) || at("KEY", offset + 1)));
}

bool OlapParser::customTableElement(ModelDdl &ddl) {
  if (!ddl.definitions.empty()) viewWords({"INDEX"});
  if (!ddl.tableIndexes.empty())
    fail(isDorisGrammar(context_.options.extension) ? "索引声明需要放在所有列之后" :
         "StarRocks index declarations must follow all columns");
  return false;
}

BasicTableIndex<std::string> OlapParser::customInlineIndex(const ModelDdl &ddl) {
  syntaxNode();
  const bool alter = previous().kind == TokenKind::Word && asciiUpper(previous().value) == "ADD";
  const bool doris = isDorisGrammar(context_.options.extension);
  if (!alter && ddl.definitions.empty())
    fail(doris ? "首个索引前需要字段定义" : "expected a table column before the first StarRocks index");
  if (ddl.tableIndexes.size() >= context_.options.limits.columnsPerQuery)
    fail(doris ? "表索引数量超出限制" : "too many StarRocks table indexes", DiagnosticCode::ResourceLimit);
  BasicTableIndex<std::string> index;
  index.origin.begin = current().range.begin;
  requireViewKeyword("INDEX");
  if (doris) viewWords({"IF NOT EXISTS"});
  const bool guarded = doris && viewKeyword("IF");
  if (guarded) {
    requireViewKeyword("NOT");
    requireViewKeyword("EXISTS");
  }
  const auto indexName = namePart(); index.name = canon(indexName);
  expect("(");
  if (completionNameAhead()) {
    if (alter) noteTableColumn(ddl.name);
    else {
      // An older catalog entry with this name must not shadow the columns
      // being declared in the current CREATE TABLE.
      auto &probe = *nameCompletionProbe_;
      probe.olapTableIndexKey = true;
      for (const auto &column : ddl.definitions) {
        checkStop(context_);
        probe.olapOutputs.push_back(column.name);
      }
      if (!doris) for (const auto &prior : ddl.tableIndexes) {
        if (prior.keys.size() != 1) continue;
        const auto &key = astExpr(prior.keys.front().expression);
        if (key.kind == ExprKind::Name && key.name.size() == 1)
          probe.starRocksEarlierKeys.push_back(key.name.front());
      }
    }
  }
  const auto column = namePart();
  index.keys.emplace_back().expression = node(ExprKind::Name, column.range, "", {column}, {});
  if (at(",")) fail(doris ? "Doris 索引只允许指定一列" : "StarRocks indexes require exactly one column",
                    DiagnosticCode::InvalidQueryShape);
  expect(")");
  if (doris) {
    auto options = readIndexOptions<DorisIndexOptions>(indexName.range, column.range);
    options->ifNotExists = guarded;
    index.doris = std::move(options);
  } else index.starRocks = readIndexOptions<StarRocksIndexOptions>(indexName.range, column.range);
  index.origin.end = previous().range.end;
  return index;
}

IndexElement OlapParser::mysqlIndexKey(const ModelDdl &ddl, bool special, bool alter, bool) {
  if (special || alter || ddl.object != ObjectKind::Index || ddl.unique ||
      (ddl.ifNotExists && !isDorisGrammar(context_.options.extension)) ||
      ddl.name.size() != 1 || ddl.indexedTable.size() > 3)
    fail("expected CREATE INDEX index_name ON [catalog.][database.]table_name (column)");
  if (!ddl.keys.empty())
    fail(isDorisGrammar(context_.options.extension) ? "Doris 索引只允许指定一列" :
         "StarRocks indexes require exactly one column", DiagnosticCode::InvalidQueryShape);
  noteTableColumn(ddl.indexedTable);
  const auto column = namePart();
  IndexElement key;
  key.expression = node(ExprKind::Name, column.range, "", {column}, {});
  return key;
}

void OlapParser::customIndexTail(ModelDdl &ddl) {
  if (ddl.keys.size() != 1 || ddl.name.size() != 1 || ddl.mysqlIndexVisibility)
    fail(isDorisGrammar(context_.options.extension) ? "需要单列 Doris 索引" : "expected a single-column StarRocks index");
  const auto column = astExpr(ddl.keys.front().expression).origin;
  if (isDorisGrammar(context_.options.extension))
    ddl.dorisIndex = readIndexOptions<DorisIndexOptions>(ddl.nameOrigin, column);
  else ddl.starRocksIndex = readIndexOptions<StarRocksIndexOptions>(ddl.nameOrigin, column);
  if (at("WHERE"))
    fail(isDorisGrammar(context_.options.extension) ? "Doris 索引不支持 WHERE 条件" :
         "StarRocks indexes do not support partial predicates");
}

void StarRocksParser::viewIndex(const ModelDdl &ddl, OlapViewOptions<std::string> &view) {
  if (ddl.columns.empty()) fail("expected an output column before the first materialized view index");
  if (view.indexes.size() >= context_.options.limits.columnsPerQuery)
    fail("too many materialized view indexes", DiagnosticCode::ResourceLimit);
  auto &index = view.indexes.emplace_back();
  index.origin.begin = current().range.begin;
  requireViewKeyword("INDEX");
  const auto indexName = namePart(); index.name = canon(indexName); index.nameRange = indexName.range;
  expect("(");
  noteViewKey(ddl, {});
  if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin) {
    for (const auto &prior : view.indexes) {
      if (&prior == &index) break;
      nameCompletionProbe_->starRocksEarlierKeys.push_back(prior.column);
    }
  }
  const auto colPart = namePart(); index.column = canon(colPart); index.columnRange = colPart.range;
  if (at(",")) fail("StarRocks indexes require exactly one column", DiagnosticCode::InvalidQueryShape);
  expect(")");
  indexOptions(index);
  index.origin.end = previous().range.end;
}

void StarRocksParser::materializedViewOptions(ModelDdl &d) {
  if (d.name.size() > 2) fail("expected [database.]view");
  auto view = std::make_shared<OlapViewOptions<std::string>>();
  auto &layout = d.olap.emplace();
  if (eat("(")) {
    do {
      syntaxNode();
      if (!d.columns.empty()) viewWords({"INDEX"});
      if (at("INDEX")) {
        viewIndex(d, *view);
        continue;
      }
      if (!view->indexes.empty()) fail("all output columns must precede materialized view indexes");
      if (d.columns.size() >= context_.options.limits.columnsPerQuery)
        fail("too many materialized view columns", DiagnosticCode::ResourceLimit);
      const auto col = declaredAlias(); d.columns.push_back(canon(col)); d.parseOrigins.ensure().columns.push_back(col.range);
      viewWords({"COMMENT"});
      if (viewKeyword("COMMENT")) {
        auto &comment = view->columnComments.emplace_back();
        comment.index = d.columns.size() - 1;
        comment.text = viewString(comment.origin);
      }
    } while (eat(","));
    expect(")");
  }
  std::vector<SourceRange> options;
  viewWords({"COMMENT"});
  if (viewKeyword("COMMENT")) {
    const auto begin = previous().range.begin;
    d.tableComment = viewString(d.tableCommentOrigin);
    options.push_back({begin, previous().range.end});
  }
  while (!at("AS")) {
    viewWords({"AS"});
    if (!view->partitionColumn) viewWords({"PARTITION BY"});
    if (layout.distribution == OlapDistribution::Unspecified) viewWords({"DISTRIBUTED BY"});
    else if (!layout.buckets && previous().range.end == layout.distributionOrigin.end) viewWords({"BUCKETS"});
    if (layout.sortColumns.empty()) viewWords({"ORDER BY"});
    if (layout.properties.empty()) viewWords({"PROPERTIES"});
    if (view->refresh == OlapRefreshMode::Unspecified) viewWords({"REFRESH"});
    const auto begin = current().range.begin;
    if (at("PARTITION")) partitionScheme(d, *view);
    else if (at("REFRESH")) refreshScheme(*view);
    else if (!vendorTableOption(d)) break;
    options.push_back({begin, previous().range.end});
  }
  if (!options.empty()) context_.ddlOptionLists.push_back(std::move(options));
  layout.view = std::move(view);
}

void StarRocksParser::manualRefresh(OlapViewOptions<std::string> &view) {
  view.action = StarRocksViewAction::Refresh;
  auto &request = view.request.emplace();
  viewWords({"PARTITION"});
  if (viewKeyword("PARTITION")) {
    viewWords({"START"});
    if (viewKeyword("START")) {
      expect("(");
      request.lower = viewString(request.lowerRange);
      expect(")");
      requireViewKeyword("END");
      expect("(");
      request.upper = viewString(request.upperRange);
      expect(")");
    } else {
      // A single list contains scalar partition keys. A list of lists
      // contains tuples; preserve this distinction even for one element.
      expect("(");
      request.compositeKeys = at("(");
      do {
        auto &key = request.keys.emplace_back();
        if (request.compositeKeys) expect("(");
        do {
          syntaxNode();
          if (key.size() >= context_.options.limits.columnsPerQuery)
            fail("materialized view partition key too wide", DiagnosticCode::ResourceLimit);
          auto &field = key.emplace_back();
          field.origin = current().range;
          if (!eat("NULL")) field.value = viewString(field.origin);
        } while (request.compositeKeys && eat(","));
        if (request.compositeKeys) expect(")");
        if (key.size() != request.keys.front().size())
          fail("materialized view partition keys must have the same number of fields",
               DiagnosticCode::InvalidQueryShape);
      } while (eat(","));
      expect(")");
    }
  }
  viewWords({"FORCE"});
  request.force = viewKeyword("FORCE");
  viewWords({"WITH ASYNC MODE", "WITH SYNC MODE", "WITH PRIORITY"});
  if (viewKeyword("WITH")) {
    viewWords({"ASYNC MODE", "SYNC MODE", "PRIORITY"});
    const bool priorityOnly = at("PRIORITY");
    if (!priorityOnly) {
      if (viewKeyword("SYNC")) request.wait = StarRocksRefreshWait::Sync;
      else if (viewKeyword("ASYNC")) request.wait = StarRocksRefreshWait::Async;
      else fail("expected SYNC, ASYNC or PRIORITY after WITH");
      requireViewKeyword("MODE");
      viewWords({"WITH PRIORITY"});
    }
    if (priorityOnly || viewKeyword("WITH")) {
      requireViewKeyword("PRIORITY");
      request.priorityRange = current().range;
      const auto number = ddlUnsignedInteger();
      if (number > 2147483647u) fail("materialized view refresh priority is out of range");
      request.priority = static_cast<std::uint32_t>(number);
    }
  }
}

ModelStatement StarRocksParser::inspectionStatement() {
  const bool jobs = at("ALTER", 1) && at("MATERIALIZED", 2);
  if (!at("SHOW") || (!jobs && !at("MATERIALIZED", 1)))
    return MySQLParser::inspectionStatement();

  ModelStatement statement; CstSpanGuard cstGuard(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
  statement.kind = StatementKind::Inspect;
  auto &show = statement.inspection.emplace();
  show.kind = jobs ? InspectionKind::StarRocksMaterializedViewJobs : InspectionKind::StarRocksMaterializedViews;
  show.object = InspectionObject::MaterializedView;
  expect("SHOW");
  if (jobs) requireViewKeyword("ALTER");
  requireViewKeyword("MATERIALIZED");
  requireViewKeyword(jobs ? "VIEW" : "VIEWS");
  if (eat("FROM") || eat("IN")) {
    auto database = referencedName(NameCompletionKind::Database);
    if (database.size() > 2) fail("expected [catalog.]database after SHOW");
    if (database.size() == 1) show.database = canon(database.front());
    else { show.targetOrigin = {database.front().range.begin, database.back().range.end}; show.target = canon(database); }
  }
  if (!jobs && eat("LIKE")) {
    if (current().kind != TokenKind::String) fail("SHOW MATERIALIZED VIEWS LIKE requires a string pattern");
    auto pattern = take();
    show.pattern = node(ExprKind::String, pattern.range, std::move(pattern.value), {}, {});
  }
  // Unlike MySQL SHOW TABLES, LIKE and a predicate can both be present.
  if (eat("WHERE")) statement.where = expression();
  orderBy(statement);
  limitOffset(statement, true, false);
  return statement;
}

std::optional<ModelStatement> StarRocksParser::dialectStatement() {
  const bool alter = at("ALTER") && at("MATERIALIZED", 1);
  const bool cancel = at("CANCEL") && at("REFRESH", 1);
  if (!alter && !cancel && (!at("REFRESH") || at("EXTERNAL", 1) || at("CONNECTIONS", 1) || at("DICTIONARY", 1))) { if (auto ext = starRocksExtendedStatement()) return ext; return MySQLParser::dialectStatement(); }
  ModelStatement statement; CstSpanGuard cstGuard(*this, alter ? cst::SyntaxKind::AlterClause : cst::SyntaxKind::RefreshMaterializedViewStatement, current().range.begin);
  statement.kind = alter ? StatementKind::Alter : StatementKind::RefreshMaterializedView;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::MaterializedView;
  auto &layout = ddl.olap.emplace();
  auto view = std::make_shared<OlapViewOptions<std::string>>();
  view->actionOrigin.begin = current().range.begin;
  if (cancel) requireViewKeyword("CANCEL");
  if (alter) requireViewKeyword("ALTER");
  else requireViewKeyword("REFRESH");
  if (!at("MATERIALIZED")) viewWords({"MATERIALIZED VIEW"});
  requireViewKeyword("MATERIALIZED");
  requireViewKeyword("VIEW");
  setDdlName(ddl, context_.dialect, viewName());

  if (alter) {
    view->actionOrigin.begin = current().range.begin;
    viewWords({"REFRESH", "ACTIVE", "INACTIVE", "SET", "RENAME", "SWAP WITH"});
    if (at("REFRESH")) {
      view->action = StarRocksViewAction::ChangeRefresh;
      refreshScheme(*view);
    } else if (viewKeyword("ACTIVE")) {
      view->action = StarRocksViewAction::Activate;
    } else if (viewKeyword("INACTIVE")) {
      view->action = StarRocksViewAction::Deactivate;
    } else if (viewKeyword("SET")) {
      view->action = StarRocksViewAction::SetProperties;
      olapProperties(layout.properties);
    } else if (viewKeyword("RENAME")) {
      view->action = StarRocksViewAction::Rename;
      auto target = qualifiedName();
      if (target.size() > 2) fail("expected [database.]new_view_name");
      ddl.renames.emplace_back(ddl.name, canon(target));
    } else if (viewKeyword("SWAP")) {
      requireViewKeyword("WITH");
      view->action = StarRocksViewAction::Swap;
      view->swapTarget = canon(viewName());
    } else if (at("ADD") || at("DROP") || at("ORDER")) {
      fail("materialized view column changes require native aggregate definitions", DiagnosticCode::UnsupportedSyntax);
    } else {
      fail("expected a StarRocks materialized view action");
    }
  } else if (cancel) {
    view->action = StarRocksViewAction::CancelRefresh;
    viewWords({"FORCE"});
    view->request.emplace().force = viewKeyword("FORCE");
  } else {
    manualRefresh(*view);
  }
  view->actionOrigin.end = previous().range.end;
  layout.view = std::move(view);
  return statement;
}

bool Parser::mysqlTableMaintenance(BasicAlterAction<std::string, std::vector<std::string>> &action) {
  if (eat("TABLESPACE")) {
    eat("=");
    if (completionNameAhead()) nameCompletionProbe_->mySqlTablespace = true;
    action.kind = AlterKind::MySqlSetTablespace;
    action.name = canon(namePart());
    if (at(".")) fail("tablespace names are not qualified");
    return true;
  }
  if (eat("FORCE")) {
    action.kind = AlterKind::MySqlTableRebuild;
    return true;
  }
  const bool convert = at("CONVERT");
  const auto option = at("DEFAULT") ? 1u : 0u;
  if (!convert && !at("CHARACTER", option) && !(at("CHAR", option) && at("SET", option + 1)) && !at("CHARSET", option) &&
      !at("COLLATE", option)) return false;
  action.kind = AlterKind::MySqlTableCharacterSet;
  auto &change = action.mysqlTableCharacterSet.emplace();
  change.convertsColumns = convert;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto characterSetName = [&]() {
    if (current().kind == TokenKind::String) { const auto t = take(); return NamePart{t.value, true, t.range}; }
    if (!at("BINARY") && !(context_.dialect == Dialect::MariaDB && at("DEFAULT"))) return namePart();
    const auto token = take();
    context_.identifierRanges.push_back(token.range);
    return NamePart{token.value, false, token.range};
  };
  const auto collationName = [&]() {
    return (current().kind == TokenKind::String || (context_.dialect == Dialect::MariaDB && at("DEFAULT"))) ? (take(), NamePart{previous().value, true, previous().range}) : namePart();
  };
  if (convert) {
    expect("CONVERT"); suggest({"TO CHARACTER SET"}); expect("TO"); suggest({"CHARACTER SET"});
    if (!eat("CHARSET")) { if (!eat("CHAR")) expect("CHARACTER"); expect("SET"); }
    suggest({"DEFAULT", "BINARY"});
    change.databaseDefault = eat("DEFAULT");
    if (!change.databaseDefault) change.characterSet = canon(characterSetName());
    suggest({"COLLATE"});
    if (eat("COLLATE")) change.collation = canon(collationName());
  } else {
    eat("DEFAULT");
    if (!at("COLLATE")) {
      if (!eat("CHARSET")) { if (!eat("CHAR")) expect("CHARACTER"); expect("SET"); }
      eat("="); suggest({"BINARY"});
      change.characterSet = canon(characterSetName());
    }
    suggest({"COLLATE"});
    if (eat("COLLATE")) { eat("="); change.collation = canon(collationName()); }
  }
  return true;
}

namespace {
MySqlSetScope mySqlSetScope(std::string_view value) {
  const auto word = asciiUpper(std::string(value));
  if (word == "SESSION" || word == "LOCAL") return MySqlSetScope::Session;
  if (word == "GLOBAL") return MySqlSetScope::Global;
  if (word == "PERSIST") return MySqlSetScope::Persist;
  if (word == "PERSIST_ONLY") return MySqlSetScope::PersistOnly;
  return MySqlSetScope::Implicit;
}
}

bool Parser::mysqlSetVariablesAhead() const {
  if (!at("SET") || cursor_ + 1 >= tokens_.size()) return false;
  const auto &first = tokens_[cursor_ + 1];
  if (first.kind == TokenKind::Variable) return true;
  const auto assignmentAt = [&](std::size_t offset) { return at("=", offset) || at(":=", offset); };
  if (assignmentAt(2) || (at(".", 2) && assignmentAt(4))) return true;
  return first.kind == TokenKind::Word && mySqlSetScope(first.value) != MySqlSetScope::Implicit &&
      cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::Identifier || tokens_[cursor_ + 2].kind == TokenKind::Word ||
       tokens_[cursor_ + 2].kind == TokenKind::Variable);
}

ModelStatement Parser::mysqlSetVariables() { CstSpanGuard cstGuard(*this, cst::SyntaxKind::MySqlSetVariablesStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::MySqlSetVariables;
  auto targets = std::make_shared<std::vector<MySqlSetTarget>>();
  expect("SET");
  do {
    if (targets->size() >= context_.options.limits.columnsPerQuery)
      fail("variable assignment count exceeds budget", DiagnosticCode::ResourceLimit);
    MySqlSetTarget target;
    target.origin.begin = current().range.begin;
    if (current().kind == TokenKind::Word) target.scope = mySqlSetScope(current().value);
    if (target.scope != MySqlSetScope::Implicit) {
      if ((target.scope == MySqlSetScope::Persist || target.scope == MySqlSetScope::PersistOnly) &&
          (context_.dialect != Dialect::MySQL || !context_.options.mySqlAtLeast(8, 0, 11)))
        fail("PERSIST and PERSIST_ONLY require MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
      take();
    }
    if (current().kind == TokenKind::Variable) {
      if (target.scope != MySqlSetScope::Implicit)
        fail("a scope prefix requires an unqualified system variable name");
      const auto token = take();
      if (isCanonicalMySqlUserVariable(token.value)) {
        target.kind = MySqlSetTargetKind::UserVariable;
        target.name.push_back(token.value);
      } else {
        target.kind = MySqlSetTargetKind::DoubleAtSystemVariable;
        auto spelling = std::string_view(token.value).substr(2);
        const auto delimiter = spelling.find('.');
        if (delimiter != std::string_view::npos) {
          const auto prefix = spelling.substr(0, delimiter);
          const auto scope = mySqlSetScope(prefix);
          if (scope == MySqlSetScope::Session || scope == MySqlSetScope::Global)
            target.scope = scope;
          else
            target.name.emplace_back(prefix);
          spelling.remove_prefix(delimiter + 1);
        }
        target.name.emplace_back(spelling);
      }
    } else {
      target.name.emplace_back(namePart().text);
      if (eat(".")) target.name.emplace_back(namePart().text);
    }
    target.origin.end = previous().range.end;
    if (!eat(":=")) expect("=");
    ExprId value = 0;
    const bool user = target.kind == MySqlSetTargetKind::UserVariable;
    if (eat("DEFAULT")) {
      if (user) fail("MySQL user variables require an expression instead of DEFAULT");
    } else {
      const bool valueEndsHere = cursor_ + 1 < tokens_.size() &&
          (tokens_[cursor_ + 1].kind == TokenKind::End || at(";", 1) || at(",", 1));
      if (!user && valueEndsHere && (at("ON") || at("OFF") || at("BINARY") || at("ALL") || (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isMySqlOrMariaDb && current().kind == TokenKind::Word && !at("TRUE") && !at("FALSE") && !at("NULL")))) {
        const auto token = take();
        value = node(ExprKind::String, token.range, token.value, {}, {});
      } else {
        value = expression();
        requireScalar(value);
      }
    }
    targets->push_back(std::move(target));
    statement.arguments.push_back(value);
  } while (eat(","));
  statement.mysqlSetTargets = std::move(targets);
  return statement;
}

std::string_view mySqlFullTextModeName(MySqlFullTextMode mode) {
  switch (mode) {
  case MySqlFullTextMode::Default: return {};
  case MySqlFullTextMode::NaturalLanguage: return "IN NATURAL LANGUAGE MODE";
  case MySqlFullTextMode::Boolean: return "IN BOOLEAN MODE";
  case MySqlFullTextMode::QueryExpansion: return "WITH QUERY EXPANSION";
  case MySqlFullTextMode::NaturalLanguageExpansion: return "IN NATURAL LANGUAGE MODE WITH QUERY EXPANSION";
  }
  return {};
}

ExprId Parser::mySqlFullTextSearch() {
  using Site = MySqlFullTextCompletion;
  const auto note = [&](Site site, std::initializer_list<const char *> keywords = {}) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->mySqlFullText = site;
    nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  const auto match = take(); CstSpanGuard cstGuard(*this, cst::SyntaxKind::MySqlFullTextExpr, match.range.begin);
  expect("(");
  std::vector<ExprId> operands;
  do {
    if (operands.size() >= context_.options.limits.columnsPerQuery)
      fail("MATCH column count exceeds budget", DiagnosticCode::ResourceLimit);
    note(Site::Column);
    if (!operands.empty() && completionNameAhead()) {
      const auto &first = astExpr(operands.front());
      for (std::size_t i = 0; i < first.name.size(); ++i)
        nameCompletionProbe_->mySqlFullTextFirstColumn.push_back(canonicalIdentifier(context_.dialect, first.name[i], i < first.nameQuoted.size() && first.nameQuoted[i]));
    }
    auto column = qualifiedName();
    if (column.size() > 3)
      fail("MATCH columns allow at most database and table qualifiers");
    const SourceRange range{column.front().range.begin, column.back().range.end};
    operands.push_back(node(ExprKind::Name, range, {}, std::move(column), {}));
  } while (eat(","));
  expect(")");
  note(Site::Against, {"AGAINST"});
  expect("AGAINST");
  expect("(");
  note(Site::Term);
  // AGAINST takes a bit_expr. Predicates require their own parentheses,
  // and IN here belongs to the search modifier.
  const auto term = expression(Parser::precedence("IN") + 1);
  requireScalar(term);
  operands.push_back(term);
  auto mode = MySqlFullTextMode::Default;
  note(Site::Modifier, {"IN NATURAL LANGUAGE MODE", "IN BOOLEAN MODE", "WITH QUERY EXPANSION"});
  if (eat("IN")) {
    note(Site::Modifier, {"NATURAL LANGUAGE MODE", "BOOLEAN MODE"});
    if (eat("BOOLEAN")) {
      note(Site::Modifier, {"MODE"});
      expect("MODE");
      mode = MySqlFullTextMode::Boolean;
    } else {
      expect("NATURAL");
      note(Site::Modifier, {"LANGUAGE MODE"});
      expect("LANGUAGE");
      note(Site::Modifier, {"MODE"});
      expect("MODE");
      mode = MySqlFullTextMode::NaturalLanguage;
      note(Site::Modifier, {"WITH QUERY EXPANSION"});
    }
  }
  if (mode != MySqlFullTextMode::Boolean && eat("WITH")) {
    note(Site::Modifier, {"QUERY EXPANSION"});
    expect("QUERY");
    note(Site::Modifier, {"EXPANSION"});
    expect("EXPANSION");
    mode = mode == MySqlFullTextMode::NaturalLanguage ? MySqlFullTextMode::NaturalLanguageExpansion :
                                                       MySqlFullTextMode::QueryExpansion;
  }
  expect(")");
  auto result = makeExpr(ExprKind::Call, {match.range.begin, previous().range.end}, {},
              {{"MATCH", false, match.range}}, std::move(operands));
  result.mysqlMut().fullText = mode;
  return node(std::move(result));
}

ExprId Parser::mysqlOrderedAggregate(QualifiedName name, std::size_t begin, bool jsonArray) {
  auto syntax = std::make_shared<MySqlGroupConcat>(); CstSpanGuard cstGuard(*this, cst::SyntaxKind::MySqlGroupConcatClause, begin);
  syntax->jsonArray = jsonArray;
  const std::string label = jsonArray ? "JSON_ARRAYAGG" : "GROUP_CONCAT";
  const bool distinct = eat("DISTINCT") || eat("DISTINCTROW");
  if (at("ALL")) {
    if (context_.dialect != Dialect::TiDB)
      fail(label + " has no ALL quantifier production in this dialect");
    take();
  }
  const auto value = [&] {
    const auto id = expression();
    if (jsonArray && astExpr(id).kind == ExprKind::Row)
      fail("JSON_ARRAYAGG requires a scalar expression");
    if (astExpr(id).kind == ExprKind::Star)
      fail(label + " requires a value instead of a wildcard");
    requireScalar(id);
    return id;
  };
  std::vector<ExprId> operands;
  do {
    if (syntax->arguments >= context_.options.limits.columnsPerQuery)
      fail(label + " argument count exceeds budget", DiagnosticCode::ResourceLimit);
    operands.push_back(value());
    ++syntax->arguments;
  } while (eat(","));
  if (eat("ORDER")) {
    expect("BY");
    do {
      if (syntax->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail(label + " ordering key count exceeds budget", DiagnosticCode::ResourceLimit);
      syntaxNode();
      const bool grouped = at("(");
      const auto order = value();
      operands.push_back(order);
      GroupConcatOrdering key;
      key.parenthesizedLiteral = context_.dialect == Dialect::TiDB && grouped &&
          astExpr(order).kind == ExprKind::Number;
      key.descending = eat("DESC");
      if (!key.descending) key.explicitAscending = eat("ASC");
      syntax->ordering.push_back(std::move(key));
    } while (eat(","));
  }
  if (jsonArray && at("SEPARATOR"))
    fail("JSON_ARRAYAGG does not accept SEPARATOR");
  if (eat("SEPARATOR")) {
    syntax->separatorKeyword = previous().range;
    if (current().kind == TokenKind::String) {
      syntax->separator = GroupConcatSeparator::Text;
      operands.push_back(primary());
    } else if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
               current().kind == TokenKind::BinaryLiteral) {
      syntax->separator = GroupConcatSeparator::Hexadecimal;
      const auto &raw = current().value;
      const bool prefixed = raw.front() == '0';
      const auto base = prefixed ? raw[1] : raw[0];
      const auto digits = std::string_view(raw).substr(2, raw.size() - (prefixed ? 2 : 3));
      if ((prefixed && digits.empty()) ||
          ((base == 'x' || base == 'X') && !prefixed && (digits.size() % 2)))
        fail("invalid binary GROUP_CONCAT separator");
      if (base == 'x' || base == 'X') {
        if (digits.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
          fail("invalid hexadecimal GROUP_CONCAT separator");
        syntax->hexSeparator = (digits.size() % 2 ? "0" : "") + asciiUpper(std::string(digits));
      } else {
        if (digits.find_first_not_of("01") != std::string_view::npos)
          fail("invalid bit literal as a GROUP_CONCAT separator");
        const auto padded = (8 - digits.size() % 8) % 8;
        std::size_t bitCount = padded;
        unsigned nibble = 0;
        if (bitCount >= 4) {
          syntax->hexSeparator.push_back('0');
          bitCount -= 4;
        }
        for (std::size_t i = 0; i < digits.size(); ++i) {
          if ((i & 4095u) == 0) checkStop(context_);
          const auto digit = digits[i];
          nibble = (nibble << 1) | unsigned(digit - '0');
          if (++bitCount == 4) {
            syntax->hexSeparator.push_back("0123456789ABCDEF"[nibble]);
            bitCount = nibble = 0;
          }
        }
      }
      take();
    } else {
      fail("GROUP_CONCAT SEPARATOR requires a literal supported by this dialect");
    }
  }
  if (eat("LIMIT")) {
    if (context_.dialect != Dialect::MariaDB)
      fail("GROUP_CONCAT LIMIT is MariaDB-specific");
    syntax->limit = GroupConcatLimit::Count;
    operands.push_back(Parser::limitValue());
    if (eat("OFFSET")) {
      syntax->limit = GroupConcatLimit::CountOffset;
      operands.push_back(Parser::limitValue());
    } else if (eat(",")) {
      syntax->limit = GroupConcatLimit::OffsetCount;
      operands.push_back(Parser::limitValue());
    }
  }
  expect(")");
  auto result = makeExpr(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  result.distinct = distinct;
  result.mysqlMut().groupConcat = std::move(syntax);
  return node(std::move(result));
}

Parser::DdlGrammar MySQLParser::ddlGrammar() const {
  DdlGrammar g;
  g.mysql = true;
  return g;
}
Parser::DmlGrammar MySQLParser::dmlGrammar() const {
  DmlGrammar g;
  g.mysql = true;
  g.defaultValues = false;
  g.qualifiedAssignment = true;
  return g;
}
void MySQLParser::pagination(ModelStatement &s) {
  limitOffset(s, true, false);
}
ModelRowLock MySQLParser::rowLockPrefix(bool forShare, bool tableTargets) {
  syntaxNode();
  ModelRowLock lock;
  lock.origin.begin = current().range.begin;
  if (eat("FOR")) {
    if (forShare && eat("SHARE")) lock.strength = RowLockStrength::Share;
    else expect("UPDATE");
    if (tableTargets && eat("OF")) {
      do {
        syntaxNode();
        auto target = qualifiedName(false, NameCompletionKind::LockRelation);
        if (target.size() > 2) fail("lock targets allow only a database qualifier");
        lock.targets.push_back(canon(target));
      } while (eat(","));
    } else if (at("OF")) {
      fail("this dialect does not accept an OF list for locking reads");
    }
  } else {
    expect("LOCK");
    expect("IN");
    expect("SHARE");
    expect("MODE");
    lock.strength = RowLockStrength::Share;
    lock.legacyShare = true;
  }
  return lock;
}
void DoltParser::lockingRead(ModelStatement &select) {
  if (!at("FOR") && !at("LOCK")) return; CstSpanGuard cstGuard(*this, cst::SyntaxKind::RowLockClause, current().range.begin);
  auto clause = rowLockPrefix(false, false);
  if (!clause.legacyShare && eat("NOWAIT")) clause.wait = RowLockWait::NoWait;
  else if (!clause.legacyShare && eat("SKIP")) {
    expect("LOCKED");
    clause.wait = RowLockWait::SkipLocked;
  }
  clause.origin.end = previous().range.end;
  select.rowLocks.push_back(std::move(clause));
}

void DoltParser::tableRevision(ModelTable &source, bool readable) {
  if (!at("AS") || !at("OF", 1)) return; CstSpanGuard cstGuard(*this, cst::SyntaxKind::DoltRevisionClause, current().range.begin);
  if (!readable)
    fail("Dolt history is read-only", DiagnosticCode::InvalidQueryShape);
  const auto begin = take().range.begin;
  expect("OF");
  const auto revision = expression();
  requireScalar(revision);
  source.doltRevision = DoltTableRevision{revision, {begin, previous().range.end}};
}

void MySQLParser::lockingRead(ModelStatement &s) {
  using Wait = RowLockWaitGrammar;
  const auto grammar = rowLockGrammar(context_.dialect, context_.options);
  if (grammar.update == Wait::Unavailable || (!at("FOR") && !at("LOCK"))) return; CstSpanGuard cstGuard(*this, cst::SyntaxKind::RowLockClause, current().range.begin);
  const bool nativeMySql = context_.dialect == Dialect::MySQL;
  const bool oldMySql = nativeMySql && grammar.share == Wait::Unavailable;
  const auto requireEnhancedLock = [&] {
    fail("FOR SHARE, OF, NOWAIT and SKIP LOCKED require MySQL 8.0.1 or later",
         DiagnosticCode::UnsupportedVersion);
  };
  do {
    if (nativeMySql && s.setOperation)
      fail("MySQL requires parentheses around a SELECT with row locks in a set operation");
    if (oldMySql && at("FOR") && at("SHARE", 1)) requireEnhancedLock();
    if (oldMySql && at("FOR") && at("UPDATE", 1) && at("OF", 2)) requireEnhancedLock();
    auto lock = rowLockPrefix(grammar.share != Wait::Unavailable,
                              grammar.targets == RowLockTargets::Relations);
    const auto wait = lock.legacyShare ? grammar.legacyShare :
                      lock.strength == RowLockStrength::Share ? grammar.share : grammar.update;
    if (oldMySql && !lock.legacyShare && (at("NOWAIT") || at("SKIP"))) requireEnhancedLock();
    if (wait >= Wait::Immediate) {
      if (eat("NOWAIT") || (grammar.noWaitAlias && eat("NO_WAIT"))) {
        lock.wait = RowLockWait::NoWait;
      } else if (eat("SKIP")) {
        expect("LOCKED");
        lock.wait = RowLockWait::SkipLocked;
      } else if (wait >= Wait::Integer && eat("WAIT")) {
        if (wait == Wait::Integer) {
          lock.waitSeconds = std::to_string(ddlUnsignedInteger());
        } else {
          if (wait == Wait::NumericWithPlus) eat("+");
          if (current().kind != TokenKind::Number)
            fail("WAIT requires an unsigned numeric literal");
          lock.waitSeconds = take().value;
        }
      }
    }
    if ((!grammar.multiple && (at("FOR") || at("LOCK"))) ||
        at("WAIT") || at("NOWAIT") || at("SKIP") || (grammar.noWaitAlias && at("NO_WAIT")))
      fail("unsupported wait option or additional locking clause");
    lock.origin.end = previous().range.end;
    if (!s.rowLocks.empty() && (lock.targets.empty() || s.rowLocks.front().targets.empty()))
      fail("a MySQL lock without OF cannot be combined with another locking clause");
    s.rowLocks.push_back(std::move(lock));
  } while (at("FOR") || at("LOCK"));
}
ModelTrigger Parser::mySqlTriggerHeader(bool drop) {
  ModelTrigger trigger;
  trigger.drop = drop;
  expect("TRIGGER");
  if (!drop && (context_.dialect == Dialect::MariaDB ||
                (context_.dialect == Dialect::MySQL && context_.options.mySqlAtLeast(8, 0, 29))) &&
      completionNameAhead())
    nameCompletionProbe_->keywords.emplace_back("IF NOT EXISTS");
  if (eat("IF")) {
    const auto guard = previous().range;
    if (!drop) {
      if (context_.dialect == Dialect::MySQL && !context_.options.mySqlAtLeast(8, 0, 29)) {
        context_.report(DiagnosticCode::UnsupportedVersion, guard, "CREATE TRIGGER IF NOT EXISTS requires MySQL 8.0.29");
        throw ParseFailure{};
      }
      expect("NOT");
    }
    expect("EXISTS");
    trigger.ifGuard = true;
  }
  trigger.name = canon(qualifiedName());
  if (trigger.name.size() > 2) fail("MySQL trigger names allow only a database qualifier");
  if (drop) return trigger;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BEFORE", "AFTER"};
  if (eat("BEFORE")) {
    trigger.timing = TriggerTiming::Before;
  } else {
    expect("AFTER");
    trigger.timing = TriggerTiming::After;
  }
  const auto event = [&] {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"INSERT", "UPDATE", "DELETE"};
    if (eat("INSERT")) return TriggerEvent::Insert;
    if (eat("UPDATE")) return TriggerEvent::Update;
    expect("DELETE");
    return TriggerEvent::Delete;
  };
  trigger.event = event();
  const bool maria = context_.dialect == Dialect::MariaDB;
  const bool multiple = featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTriggerEvents) ==
      FeatureStatus::Available;
  const bool updateColumns = featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTriggerUpdateColumns) ==
      FeatureStatus::Available;
  while (maria && at("OR")) {
    if (!multiple) fail("multiple trigger events require MariaDB 12.0", DiagnosticCode::UnsupportedVersion);
    if (trigger.additionalEvents.size() >= context_.options.limits.columnsPerQuery)
      fail("trigger event count exceeds budget", DiagnosticCode::ResourceLimit);
    take();
    trigger.additionalEvents.push_back(event());
  }
  const bool updates = trigger.eventMask() & triggerEventBit(TriggerEvent::Update);
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"ON"};
    if (multiple) nameCompletionProbe_->keywords.emplace_back("OR");
    if (updates && updateColumns) nameCompletionProbe_->keywords.emplace_back("OF");
  }
  if (maria && updates && at("OF")) {
    if (!updateColumns) fail("trigger update columns require MariaDB 11.8", DiagnosticCode::UnsupportedVersion);
    take();
    do {
      if (trigger.updateColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("trigger update column count exceeds budget", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) nameCompletionProbe_->mariaDbTriggerUpdateColumn = true;
      const auto col = namePart(); trigger.updateColumns.push_back(canon(col)); trigger.updateColumnOrigins.push_back(col.range);
    } while (eat(","));
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
  }
  expect("ON");
  const auto rawTarget = referencedName(NameCompletionKind::Table);
  if (rawTarget.size() > 2) fail("MySQL trigger targets allow only a database qualifier");
  trigger.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end}; trigger.target = canon(rawTarget);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR EACH ROW"};
  expect("FOR");
  expect("EACH");
  expect("ROW");
  trigger.explicitRow = true;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOLLOWS", "PRECEDES", "BEGIN"};
  if (eat("FOLLOWS")) trigger.order = TriggerOrder::Follows;
  else if (eat("PRECEDES")) trigger.order = TriggerOrder::Precedes;
  if (trigger.order != TriggerOrder::None) trigger.relativeTrigger = canon(namePart());
  return trigger;
}
ModelStatement MySQLParser::triggerStatement() { CstSpanGuard cstGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin);
  ModelStatement result;
  result.kind=StatementKind::Trigger;
  const bool drop = eat("DROP");
  std::optional<TriggerDefiner> definer;
  if (!drop) {
    expect("CREATE");
    if (eat("DEFINER")) definer = storedObjectDefiner();
  }
  auto trigger = std::make_shared<ModelTrigger>(mySqlTriggerHeader(drop));
  trigger->definer = std::move(definer);
  if (!trigger->additionalEvents.empty() || !trigger->updateColumns.empty())
    fail("MariaDB event lists and update column filters require procedural compilation", DiagnosticCode::UnsupportedSyntax);
  if (!drop) {
    trigger->compound=eat("BEGIN");
    do {
      if(trigger->body.size()>=context_.options.limits.statements)
        fail("MySQL trigger step limit exceeded",DiagnosticCode::ResourceLimit);
      ModelStatement step;
      const auto begin=current().range.begin;
      if(eat("SET")) { CstSpanGuard setGuard(*this, cst::SyntaxKind::TriggerSetStatement, begin);
        step.kind=StatementKind::TriggerSet;
        do {
          syntaxNode();
          const auto target=primary();
          const auto &name=astExpr(target);
          const bool row=name.kind==ExprKind::Name && name.name.size()==2 &&
              asciiUpper(name.name.front())=="NEW";
          const bool session=name.kind==ExprKind::Variable && name.value.size()>1 &&
                             name.value[0]=='@' && name.value[1]!='@';
          if(!row && !session)
            fail("trigger SET requires NEW.column or a user session variable",DiagnosticCode::UnsupportedSyntax);
          expect("=");
          const auto value=expression();
          requireScalar(value);
          step.assignments.push_back({{target},value});
        } while(eat(","));
        step.origin={begin,previous().range.end};
      } else if(at("INSERT") || at("UPDATE") || at("DELETE") ||
                (at("DO") && hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::MySqlDo))) {
        step=statement();
      } else fail("unsupported statement in a MySQL trigger body",
                  DiagnosticCode::UnsupportedSyntax);
      if(trigger->compound)expect(";");
      trigger->body.push_back(astAddQuery(std::move(step)));
    } while(trigger->compound && !eat("END"));
  }
  result.trigger=std::move(trigger);
  return result;
}
std::pair<std::string, int> MySQLParser::binaryOperator() const {
  if (at("REGEXP") || at("RLIKE")) return {"REGEXP", Parser::precedence("LIKE")};
  if (at("SOUNDS") && at("LIKE", 1)) return {"SOUNDS LIKE", 50};
  if (at("XOR")) return {"XOR", 15};
  if (at("&&")) return {"AND", 20};
  if (at("||")) return context_.options.mysqlPipesAsConcat ? std::make_pair(std::string("CONCAT"), 100) : std::make_pair(std::string("OR"), 10);
  if (at("<=>")) return {"NULL_SAFE_EQUAL", 50};
  if (at("%") || at("MOD")) return {"%", 90};
  if (at("DIV")) return {"DIV", 90};
  if (at("|")) return {"|", 55};
  if (at("&")) return {"&", 65};
  if (at("^")) return {"^", 60};
  if (at("<<")) return {"<<", 75};
  if (at(">>")) return {">>", 75};
  return Parser::binaryOperator();
}
int MySQLParser::precedence(std::string_view op) const {
  // Comparisons consume predicates on their right; predicates in turn consume
  // bit_expr/simple_expr. These production boundaries outrank the Bison token
  // precedence table (e.g. a=b IN(c) means a=(b IN(c))).
  if (op == "IS") return 50;
  if (op == "BETWEEN") return 57;
  if (op == "IN" || op == "LIKE") return 60;
  return Parser::defaultPrecedence(op);
}
} // namespace quesail::sql::compiler
