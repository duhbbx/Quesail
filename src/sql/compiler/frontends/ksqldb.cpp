#include "frontends_mysql.hpp"
#include "frontends_timeseries.hpp"
#include "frontends_postgres.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace quesail::sql::compiler {

Parser::DmlGrammar KsqlDbParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.leadingWith = false;
  grammar.defaultValues = false;
  grammar.defaultExpression = false;
  grammar.multiValues = false;
  grammar.naturalUsing = false;
  return grammar;
}

std::optional<ModelStatement> KsqlDbParser::dialectStatement() {
  if (at("CREATE") || at("DROP")) return sourceStatement(at("DROP"));
  if (at("ALTER") && (at("TABLE", 1) || at("STREAM", 1))) return alterSource();
  return {};
}

ModelStatement KsqlDbParser::sourceStatement(bool drop) {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
  ModelStatement statement;
  const auto begin = take().range.begin;
  statement.kind = drop ? StatementKind::Drop : StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  auto &source = ddl.ksqlSource.emplace();
  if (!drop && eat("OR")) {
    expect("REPLACE");
    ddl.orReplace = true;
  }
  source.readOnly = !drop && eat("SOURCE");
  if (eat("STREAM")) source.kind = KsqlSourceKind::Stream;
  else {
    expect("TABLE");
    source.kind = KsqlSourceKind::Table;
  }
  if (drop) ifExists(ddl);
  else ifNotExists(ddl);
  const auto sourceName = namePart();
  ddl.name.push_back(canon(sourceName));
  ddl.nameOrigin = sourceName.range;
  if (drop) {
    if (eat("DELETE")) {
      expect("TOPIC");
      source.deleteTopic = true;
    }
  } else {
    if (eat("(")) {
      do {
        if (ddl.definitions.size() >= context_.options.limits.columnsPerQuery)
          fail("ksqlDB source column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
        ddl.definitions.push_back(sourceColumn());
      } while (eat(","));
      expect(")");
      BasicConstraint<std::string, std::vector<std::string>> primary;
      primary.kind = ConstraintKind::PrimaryKey;
      for (const auto &column : ddl.definitions) {
        if (column.ksqlColumn->role != KsqlColumnRole::PrimaryKey) continue;
        if (primary.columns.empty()) primary.origin.begin = column.ksqlColumn->origin.begin;
        primary.origin.end = column.ksqlColumn->origin.end;
        primary.columns.push_back(column.name);
        primary.columnOrigins.push_back(column.origin);
      }
      if (!primary.columns.empty()) ddl.constraints.push_back(std::move(primary));
    }
    if (eat("WITH")) source.properties = sourceProperties();
    if (eat("AS")) {
      if (!ddl.definitions.empty() || source.readOnly)
        fail("ksqlDB AS SELECT cannot be combined with a column declaration or SOURCE");
      if (!at("SELECT")) fail("ksqlDB AS requires SELECT");
      statement.source = storeQuery(select(false, true));
    }
  }
  source.origin = {begin, previous().range.end};
  return statement;
}

ModelStatement KsqlDbParser::alterSource() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Alter;
  const auto begin = take().range.begin;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  auto &source = ddl.ksqlSource.emplace();
  if (!eat("STREAM")) {
    expect("TABLE");
    source.kind = KsqlSourceKind::Table;
  }
  const auto sourceName = namePart();
  ddl.name.push_back(canon(sourceName));
  ddl.nameOrigin = sourceName.range;
  do {
    const auto start = current().range.begin;
    expect("ADD");
    eat("COLUMN");
    if (ddl.actions.size() >= context_.options.limits.columnsPerQuery)
      fail("ksqlDB ALTER column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    auto &add = ddl.actions.emplace_back();
    add.kind = AlterKind::AddColumn;
    auto &column = add.column.emplace();
    const auto colName = namePart();
    column.name = canon(colName);
    column.type = typeSpec();
    column.origin = {colName.range.begin, previous().range.end};
    add.origin = {start, previous().range.end};
  } while (eat(","));
  source.origin = {begin, previous().range.end};
  return statement;
}

BasicColumnSpec<std::string, std::vector<std::string>> KsqlDbParser::sourceColumn() {
  BasicColumnSpec<std::string, std::vector<std::string>> column;
  const auto colName = namePart();
  column.name = canon(colName);
  column.origin.begin = colName.range.begin;
  column.type = typeSpec();
  auto &role = column.ksqlColumn.emplace();
  role.origin.begin = current().range.begin;
  if (eat("PRIMARY")) {
    expect("KEY");
    role.role = KsqlColumnRole::PrimaryKey;
    column.nullable = false;
  } else if (eat("KEY")) {
    role.role = KsqlColumnRole::Key;
  } else if (eat("HEADERS")) {
    role.role = KsqlColumnRole::Headers;
  } else if (eat("HEADER")) {
    role.role = KsqlColumnRole::Header;
    expect("(");
    if (current().kind != TokenKind::String) fail("ksqlDB HEADER requires a Kafka header name");
    role.header = take().value;
    expect(")");
  }
  column.origin.end = previous().range.end;
  role.origin.end = column.origin.end;
  if (role.role == KsqlColumnRole::Value) role.origin = column.origin;
  return column;
}

std::vector<KsqlProperty> KsqlDbParser::sourceProperties() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  std::vector<KsqlProperty> properties;
  std::set<std::string> names;
  expect("(");
  do {
    if (properties.size() >= context_.options.limits.columnsPerQuery)
      fail("ksqlDB source property count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    const auto begin = current().range.begin;
    const auto property = current().kind == TokenKind::String ? take().value : namePart().text;
    const auto name = asciiUpper(property);
    if (!names.insert(name).second) fail("duplicate ksqlDB source property");
    expect("=");
    const auto &token = current();
    if (token.kind != TokenKind::String && token.kind != TokenKind::Number &&
        !at("TRUE") && !at("FALSE") && !at("NULL"))
      fail("ksqlDB source properties require literal values");
    auto value = take();
    properties.push_back({name, value.kind, std::move(value.value), {begin, value.range.end}, value.range});
  } while (eat(","));
  expect(")");
  return properties;
}

bool KsqlDbParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("<") || type.name.size() != 1 || type.isQuoted(0)) return false;
  const auto name = asciiUpper(type.name.front());
  if (name != "ARRAY" && name != "MAP" && name != "STRUCT") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("ksqlDB type nesting exceeds the analysis limit", DiagnosticCode::ResourceLimit);
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
  ++depth_;
  struct LeaveDepth {
    std::size_t &depth;
    ~LeaveDepth() { --depth; }
  } leave{depth_};
  expect("<");
  if (name == "ARRAY") {
    const auto begin = type.origin.begin;
    type = typeSpec();
    expect(">");
    type.origin.begin = begin;
    ++type.arrayDimensions;
    return true;
  }
  auto fields = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
  fields->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  if (name == "MAP") {
    fields->fields.push_back(typeSpec());
    expect(",");
    fields->fields.push_back(typeSpec());
  } else if (!at(">")) {
    std::set<std::string> names;
    do {
      if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("ksqlDB STRUCT field count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      const auto field = namePart();
      const auto key = canonicalIdentifier(context_.dialect, field.text, field.quoted);
      if (!names.insert(key).second) fail("duplicate ksqlDB STRUCT field");
      fields->names.push_back({key});
      fields->fields.push_back(typeSpec());
    } while (eat(","));
  }
  expect(">");
  type.structured = std::move(fields);
  return true;
}

void KsqlDbParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  while (eat("ARRAY")) {
    if (++type.arrayDimensions > 32)
      fail("ksqlDB ARRAY dimensions exceed the analysis limit", DiagnosticCode::ResourceLimit);
    type.origin.end = previous().range.end;
  }
}

void KsqlDbParser::selectBeforeQuantifier(ModelStatement &) {
  if (at("DISTINCT") || at("ALL")) fail("ksqlDB SELECT does not accept a projection quantifier");
}

bool KsqlDbParser::contextualIdentifier(std::string_view word) const {
  constexpr std::string_view names[]{"KEY", "VALUE", "IF", "TIME", "INTERVAL", "ESCAPE",
      "PARTITION", "SET", "ADD", "ALTER", "COLUMN", "FUNCTION", "TYPE", "SCHEMA", "REPLACE"};
  const auto name = asciiUpper(word);
  return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool KsqlDbParser::customAliasBoundary() const {
  return at("WITHIN") || at("PARTITION") || (at("EMIT") && (at("CHANGES", 1) || at("FINAL", 1)));
}

KsqlDuration KsqlDbParser::duration() {
  const auto begin = current().range.begin;
  const auto amount = ddlUnsignedInteger();
  KsqlTimeUnit unit;
  if (eat("MILLISECOND") || eat("MILLISECONDS")) unit = KsqlTimeUnit::Millisecond;
  else if (eat("SECOND") || eat("SECONDS")) unit = KsqlTimeUnit::Second;
  else if (eat("MINUTE") || eat("MINUTES")) unit = KsqlTimeUnit::Minute;
  else if (eat("HOUR") || eat("HOURS")) unit = KsqlTimeUnit::Hour;
  else if (eat("DAY") || eat("DAYS")) unit = KsqlTimeUnit::Day;
  else fail("ksqlDB window requires a duration unit");
  return {amount, unit, {begin, previous().range.end}};
}

void KsqlDbParser::afterSelectFrom(ModelStatement &query) {
  if (!eat("WINDOW")) return;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::KsqlQueryClause, previous().range.begin);
  query.mutExt().ksqlQuery.emplace();
  auto &window = query.mutExt().ksqlQuery->window.emplace();
  window.origin.begin = previous().range.begin;
  if (!at("TUMBLING") && !at("HOPPING") && !at("SESSION")) {
    const auto name = namePart();
    window.name = canonicalIdentifier(context_.dialect, name.text, name.quoted);
  }
  if (eat("TUMBLING")) window.kind = KsqlWindowKind::Tumbling;
  else if (eat("HOPPING")) window.kind = KsqlWindowKind::Hopping;
  else {
    expect("SESSION");
    window.kind = KsqlWindowKind::Session;
  }
  expect("(");
  if (window.kind != KsqlWindowKind::Session) expect("SIZE");
  window.size = duration();
  if (window.kind == KsqlWindowKind::Hopping) {
    expect(",");
    expect("ADVANCE");
    expect("BY");
    window.advance = duration();
  }
  if (eat(",")) {
    if (eat("RETENTION")) {
      window.retention = duration();
      if (eat(",")) {
        expect("GRACE");
        expect("PERIOD");
        window.grace = duration();
      }
    } else {
      expect("GRACE");
      expect("PERIOD");
      window.grace = duration();
    }
  }
  expect(")");
  window.origin.end = previous().range.end;
}

void KsqlDbParser::beforeJoinCondition(ModelRelation &relation) {
  if (relation.join == JoinKind::Cross || relation.natural || relation.comma || relation.lateral)
    fail("ksqlDB requires an INNER or OUTER join with ON");
  if (eat("WITHIN")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::KsqlQueryClause, previous().range.begin);
    KsqlJoinWindow window;
    window.origin.begin = previous().range.begin;
    if (eat("(")) {
      window.asymmetric = true;
      window.before = duration();
      expect(",");
      window.after = duration();
      expect(")");
    } else {
      window.before = duration();
      window.after = window.before;
    }
    if (eat("GRACE")) {
      expect("PERIOD");
      window.grace = duration();
    }
    window.origin.end = previous().range.end;
    relation.ksqlJoinWindow = std::make_shared<const KsqlJoinWindow>(std::move(window));
  }
  if (!at("ON")) fail("ksqlDB JOIN requires ON");
}

void KsqlDbParser::beforeSelectHaving(ModelStatement &query) {
  if (!eat("PARTITION")) return;
  const auto begin = previous().range.begin;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::PartitionClause, begin);
  expect("BY");
  if (!query.ext().ksqlQuery) query.mutExt().ksqlQuery.emplace();
  auto &partition = query.mutExt().ksqlQuery->partition.emplace();
  const bool wrapped = at("(") && (at(")", 1) || !at("SELECT", 1));
  bool list = false;
  if (wrapped) {
    // Only a pair enclosing a complete key list owns the commas. Parentheses
    // on the first input can instead belong to its own scalar expression.
    std::size_t nesting = 0;
    for (auto i = std::size_t{0}; cursor_ + i < tokens_.size(); ++i) {
      if ((i & 255u) == 0) checkStop(context_);
      if (at("(", i)) ++nesting;
      else if (at(")", i) && --nesting == 0) {
        list = at("HAVING", i + 1) || at("EMIT", i + 1) || at("LIMIT", i + 1) ||
               at(";", i + 1) || at(")", i + 1) || cursor_ + i + 1 == tokens_.size() - 1;
        break;
      }
    }
  }
  if (list) expect("(");
  if (!list || !at(")")) {
    do {
      if (partition.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("ksqlDB partition key count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      const auto key = expression();
      requireScalar(key);
      partition.keys.push_back(key);
    } while (eat(","));
  }
  if (list) expect(")");
  partition.origin = {begin, previous().range.end};
}

void KsqlDbParser::queryTail(ModelStatement &query) {
  if (query.setOperation || !query.orderBy.empty()) fail("ksqlDB does not accept set queries or ORDER BY");
  if (eat("EMIT")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::KsqlQueryClause, previous().range.begin);
    if (!query.ext().ksqlQuery) query.mutExt().ksqlQuery.emplace();
    auto &output = *query.mutExt().ksqlQuery;
    output.emitOrigin.begin = previous().range.begin;
    if (eat("CHANGES")) output.emission = KsqlEmitMode::Changes;
    else {
      expect("FINAL");
      output.emission = KsqlEmitMode::Final;
    }
    output.emitOrigin.end = previous().range.end;
  }
  if (eat("LIMIT")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
    query.limitSyntax = LimitSyntax::LimitOffset;
    query.limit = Parser::limitValue();
  }
}

void KsqlDbParser::validateDialectStatement(const ModelStatement &statement) {
  if (statement.kind != StatementKind::Select && statement.kind != StatementKind::Insert &&
      !(statement.ddl && statement.ddl->ksqlSource))
    fail("this statement is outside the ksqlDB streaming SQL grammar", DiagnosticCode::UnsupportedSyntax);
}

} // namespace quesail::sql::compiler
