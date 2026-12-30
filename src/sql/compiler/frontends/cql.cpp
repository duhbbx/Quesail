#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "frontends_postgres.hpp"
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {

Parser::DmlGrammar CqlParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.multiValues = false;
  grammar.leadingWith = false;
  grammar.defaultExpression = false;
  return grammar;
}

bool CqlParser::customAliasBoundary() const {
  return (at("PER") && at("PARTITION", 1)) || (at("ALLOW") && at("FILTERING", 1)) ||
         (at("BYPASS") && at("CACHE", 1));
}

ExprId CqlParser::specializedValue() {
  if (current().kind == TokenKind::CqlUuid) {
    const auto token = take();
    ModelExpression value;
    value.kind = ExprKind::TypedLiteral;
    value.origin = token.range;
    value.value = token.value;
    BasicTypeSpec<std::vector<std::string>> type;
    pushTypeName(type, context_.dialect, "uuid", false);
    type.origin = token.range;
    value.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    return node(std::move(value));
  }
  if (current().kind == TokenKind::BinaryLiteral) {
    const auto token = take();
    return node(ExprKind::BinaryLiteral, token.range, asciiUpper(token.value.substr(2)), {}, {});
  }
  if (current().kind == TokenKind::Duration) {
    const auto token = take();
    ModelExpression value;
    value.kind = ExprKind::TypedLiteral;
    value.origin = token.range;
    value.value = token.value;
    BasicTypeSpec<std::vector<std::string>> type;
    pushTypeName(type, context_.dialect, "duration", false);
    type.origin = token.range;
    value.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypedLiteralExpr, token.range);
    return node(std::move(value));
  }
  if (at("[")) {
    const auto begin = take().range.begin;
    std::vector<ExprId> elements;
    if (!at("]")) {
      do { elements.push_back(expression()); } while (eat(","));
    }
    expect("]");
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::ArrayConstructorExpr, {begin, previous().range.end});
    return node(ExprKind::ArrayConstructor, {begin, previous().range.end}, "[]", {}, std::move(elements));
  }
  if (at("{")) {
    const auto begin = take().range.begin;
    std::vector<ExprId> elements;
    bool isMapOrUdt = false;
    if (!at("}")) {
      // Distinguish UDT literal {field: expr, ...} from map {'k': v} and set {'a', 'b'}.
      if (nameToken() && at(":", 1)) {
        isMapOrUdt = true;
        do {
          const auto field = namePart();
          expect(":");
          elements.push_back(node(ExprKind::String, field.range, field.text, {}, {}));
          elements.push_back(expression());
        } while (eat(","));
      } else {
        const auto first = expression();
        elements.push_back(first);
        if (eat(":")) {
          isMapOrUdt = true;
          elements.push_back(expression());
          while (eat(",")) {
            elements.push_back(expression());
            expect(":");
            elements.push_back(expression());
          }
        } else {
          while (eat(",")) elements.push_back(expression());
        }
      }
    }
    expect("}");
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::ArrayConstructorExpr, {begin, previous().range.end});
    return node(ExprKind::ArrayConstructor, {begin, previous().range.end},
                isMapOrUdt ? "{:}" : "{}", {}, std::move(elements));
  }
  if (eat(":")) {
    const auto begin = previous().range.begin;
    const auto marker = namePart();
    return node(ExprKind::Parameter, {begin, marker.range.end},
                 ":" + canonicalIdentifier(context_.dialect, marker.text, marker.quoted), {}, {});
  }
  return 0;
}

ExprId CqlParser::postfix(ExprId base) {
  const auto begin = astExpr(base).origin.begin;
  while (eat("[")) {
    const auto key = expression();
    expect("]");
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::SubscriptExpr, {begin, previous().range.end});
    base = node(ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, key});
  }
  return base;
}

ExprId CqlParser::dialectPredicate(ExprId left, int minimum) {
  const auto prec = precedence("IN");
  if (minimum <= prec && eat("CONTAINS")) {
    const auto begin = astExpr(left).origin.begin;
    const bool key = eat("KEY");
    const auto rhs = expression(prec + 1);
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end});
    return node(ExprKind::Binary, {begin, previous().range.end},
                key ? "CONTAINS KEY" : "CONTAINS", {}, {left, rhs});
  }
  return 0;
}

bool CqlParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("<") || type.name.size() != 1 || type.isQuoted(0)) return false;
  const auto name = asciiUpper(type.name.front());
  if (name != "LIST" && name != "SET" && name != "FROZEN" && name != "MAP" && name != "TUPLE" &&
      name != "VECTOR") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("CQL collection type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  expect("<");
  auto child = typeSpec();
  if (name == "VECTOR") {
    CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
    expect(",");
    if (current().kind != TokenKind::Number)
      fail("CQL VECTOR dimension must be a positive integer");
    const auto dimToken = take();
    std::uint32_t dim = 0;
    const auto parsed = std::from_chars(dimToken.value.data(), dimToken.value.data() + dimToken.value.size(), dim);
    if (parsed.ec != std::errc{} || parsed.ptr != dimToken.value.data() + dimToken.value.size() ||
        dim == 0 || dim > 65535)
      fail("CQL VECTOR dimension must be between 1 and 65535");
    child.modifiers.push_back("VECTOR");
    child.origin.begin = type.origin.begin;
    type = std::move(child);
    expect(">");
    return true;
  }
  if (name == "MAP" || name == "TUPLE") {
    auto fields = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
    fields->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
    fields->fields.push_back(std::move(child));
    if (name == "MAP") {
      expect(",");
      fields->fields.push_back(typeSpec());
    } else {
      while (eat(",")) {
        if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
          fail("CQL tuple width exceeds the column count limit", DiagnosticCode::ResourceLimit);
        fields->fields.push_back(typeSpec());
      }
      fields->names.resize(fields->fields.size());
    }
    type.structured = std::move(fields);
  } else {
    if (name != "FROZEN") ++child.arrayDimensions;
    child.modifiers.push_back(name);
    child.origin.begin = type.origin.begin;
    type = std::move(child);
  }
  expect(">");
  if (cstRecorder_ && previous().range.end > type.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {type.origin.begin, previous().range.end});
  return true;
}

bool CqlParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (!eat("STATIC")) return false;
  if (column.cqlStatic) fail("duplicate CQL STATIC column modifier");
  column.cqlStatic = true;
  return true;
}

bool CqlParser::customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey) return false;
  expect("(");
  if (at("(")) {
    std::vector<NamePart> cols;
    columnList(cols);
    constraint.columns = canon(cols);
    for (const auto &col : cols) constraint.columnOrigins.push_back(col.range);
  } else {
    const auto col = namePart();
    constraint.columns.push_back(canon(col));
    constraint.columnOrigins.push_back(col.range);
  }
  constraint.cqlPartitionCount = constraint.columns.size();
  while (eat(",")) {
    if (constraint.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("CQL primary key column limit exceeded", DiagnosticCode::ResourceLimit);
    const auto col = namePart();
    constraint.columns.push_back(canon(col));
    constraint.columnOrigins.push_back(col.range);
  }
  expect(")");
  return true;
}

void CqlParser::customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey)
    fail("CQL table key constraints use PRIMARY KEY");
  if (!constraint.cqlPartitionCount) constraint.cqlPartitionCount = 1;
}

bool CqlParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !at("WITH") ||
      (!at("CLUSTERING", 1) && !at("DEFAULT_TIME_TO_LIVE", 1))) return false;
  if (ddl.cqlLayout) fail("duplicate CQL table property list");
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  auto &layout = ddl.cqlLayout.emplace();
  layout.origin.begin = take().range.begin;
  do {
    if (eat("CLUSTERING")) {
      if (!layout.clusteringOrder.empty()) fail("duplicate CQL CLUSTERING ORDER");
      expect("ORDER");
      expect("BY");
      expect("(");
      do {
        if (layout.clusteringOrder.size() >= context_.options.limits.columnsPerQuery)
          fail("CQL clustering order exceeds the column count limit", DiagnosticCode::ResourceLimit);
        const auto field = namePart();
        const bool descending = eat("DESC");
        if (!descending) eat("ASC");
        layout.clusteringOrder.push_back({canon(field), descending, field.range});
      } while (eat(","));
      expect(")");
    } else {
      expect("DEFAULT_TIME_TO_LIVE");
      if (layout.defaultTtl) fail("duplicate CQL default_time_to_live");
      expect("=");
      layout.defaultTtl = ddlUnsignedInteger();
    }
  } while (eat("AND"));
  layout.origin.end = previous().range.end;
  return true;
}

ExprId CqlParser::integerOperand(bool signedValue) {
  if (current().kind == TokenKind::Parameter || at(":")) return primary();
  return sequenceIntegerLiteral(signedValue);
}

void CqlParser::pagination(ModelStatement &query) {
  const auto cstBegin = current().range.begin;
  CqlReadOptions options;
  if (eat("PER")) {
    expect("PARTITION");
    expect("LIMIT");
    options.perPartitionLimit = integerOperand(true);
  }
  if (eat("LIMIT")) {
    query.limitSyntax = LimitSyntax::LimitOffset;
    query.limit = integerOperand(true);
  }
  if (eat("ALLOW")) {
    expect("FILTERING");
    options.allowFiltering = true;
  }
  if (at("BYPASS") && context_.options.extension == SqlExtension::ScyllaDb) {
    take();
    expect("CACHE");
    options.bypassCache = true;
  }
  if (options.perPartitionLimit || options.allowFiltering || options.bypassCache) query.mutExt().cqlRead = options;
  if (cstRecorder_ && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::CqlOptionClause, {cstBegin, previous().range.end});
}

void CqlParser::parseCqlUsingOptions(CqlWriteOptions &options) {
  expect("USING");
  do {
    if (eat("TTL")) {
      if (options.ttl) fail("duplicate CQL USING TTL");
      options.ttl = integerOperand(true);
    } else {
      expect("TIMESTAMP");
      if (options.timestamp) fail("duplicate CQL USING TIMESTAMP");
      options.timestamp = integerOperand(true);
    }
  } while (eat("AND"));
}

void CqlParser::writeStatementTail(ModelStatement &statement) {
  if (statement.kind != StatementKind::Insert &&
      statement.kind != StatementKind::Update &&
      statement.kind != StatementKind::Delete) return;
  const auto cstBegin = current().range.begin;
  CqlWriteOptions options;
  if (statement.ext().cqlWrite) options = *statement.ext().cqlWrite;
  bool changed = false;
  if (statement.kind == StatementKind::Insert) {
    if (eat("IF")) {
      expect("NOT");
      expect("EXISTS");
      options.ifNotExists = true;
      changed = true;
    }
    if (at("USING")) {
      parseCqlUsingOptions(options);
      changed = true;
    }
    if (!options.ifNotExists && eat("IF")) {
      expect("NOT");
      expect("EXISTS");
      options.ifNotExists = true;
      changed = true;
    }
  } else if (eat("IF")) {
    if (eat("EXISTS")) {
      options.ifExists = true;
    } else {
      options.ifCondition = expression();
      requireScalar(options.ifCondition);
    }
    changed = true;
  }
  if (changed) statement.mutExt().cqlWrite = options;
  if (cstRecorder_ && changed && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::CqlOptionClause, {cstBegin, previous().range.end});
}

namespace {
using ModelConstraint = BasicConstraint<std::string, std::vector<std::string>>;
void validateTable(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const ModelConstraint *primary = nullptr;
  const auto error = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const auto checkKey = [&](const auto &constraint) {
    if (constraint.kind != ConstraintKind::PrimaryKey) return;
    if (primary) error(constraint.origin, "multiple CQL primary keys in one table");
    else primary = &constraint;
  };
  for (const auto &key : ddl.constraints) checkKey(key);
  std::unordered_set<std::string_view> columns;
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    if (!columns.insert(column.name).second) error(column.origin, "duplicate CQL column: " + column.name);
    for (const auto &key : column.constraints) checkKey(key);
  }
  if (!primary || !primary->cqlPartitionCount) {
    error(query.origin, "CQL tables require a PRIMARY KEY");
    return;
  }
  const auto clusteringStart = *primary->cqlPartitionCount;
  std::unordered_set<std::string_view> keys;
  for (const auto &key : primary->columns) {
    checkStop(c);
    if (!columns.count(key)) c.report(DiagnosticCode::UnknownColumn, primary->origin, "unknown CQL primary key column: " + key);
    if (!keys.insert(key).second) error(primary->origin, "duplicate CQL primary key column: " + key);
  }
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    if (column.cqlStatic && (clusteringStart == primary->columns.size() || keys.count(column.name)))
      error(column.origin, "CQL STATIC requires a clustering key and cannot be part of the primary key");
  }
  if (ddl.cqlLayout)
    for (std::size_t i = 0; i < ddl.cqlLayout->clusteringOrder.size(); ++i) {
      const auto &order = ddl.cqlLayout->clusteringOrder[i];
      if (clusteringStart + i >= primary->columns.size() || order.name != primary->columns[clusteringStart + i])
        error(order.origin, "CQL CLUSTERING ORDER must follow the declared clustering key order");
    }
}

void validateNonnegative(Compilation &c, const ModelStatement &query, ExprId id,
                         bool positive, std::string_view clause, bool allowNegative = false) {
  if (!id) return;
  const auto &value = query.expressions.at(id);
  const auto *number = &value;
  bool negative = false;
  if (value.kind == ExprKind::Unary && value.operands.size() == 1) {
    number = &query.expressions.at(value.operands.front());
    negative = value.value == "-";
  }
  if (number->kind != ExprKind::Number) return;
  std::uint32_t parsed = 0;
  const auto &text = number->value;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
  const std::uint32_t maximum = negative && allowNegative ? 2147483648u : 2147483647u;
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || parsed > maximum ||
      (negative && parsed && !allowNegative) || (positive && !parsed))
    c.report(DiagnosticCode::InvalidQueryShape, value.origin,
             std::string(clause) + (positive ? " must be a positive 32-bit integer" :
                   allowNegative ? " must be a signed 32-bit integer" : " must be a nonnegative 32-bit integer"));
}
} // namespace

void validateCqlSemantics(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl && query.kind == StatementKind::Create && query.ddl->object == ObjectKind::Table)
      validateTable(c, query);
    if (query.kind == StatementKind::Select) {
      if (query.tables.size() != 1 || query.setOperation || query.tables.front().query ||
          !query.tables.front().alias.empty())
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "CQL SELECT requires one base table without aliases, joins or set operations");
      const bool scylla = c.options.extension == SqlExtension::ScyllaDb;
      if (query.ext().cqlRead)
        validateNonnegative(c, query, query.ext().cqlRead->perPartitionLimit, !scylla, "PER PARTITION LIMIT", scylla);
      validateNonnegative(c, query, query.limit, !scylla, "CQL LIMIT", scylla);
    }
    if (query.kind == StatementKind::Insert && query.insertSource != InsertSource::Values)
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "this CQL INSERT requires a single VALUES row");
    if (query.ext().cqlWrite) {
      const auto &w = *query.ext().cqlWrite;
      validateNonnegative(c, query, w.ttl, false, "CQL TTL");
      if ((w.ifNotExists || w.ifExists || w.ifCondition) && w.timestamp)
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 query.kind == StatementKind::Insert
                     ? "conditional CQL INSERT cannot supply a client timestamp"
                     : "conditional CQL write cannot supply a client timestamp");
    }
  }
}
} // namespace quesail::sql::compiler
