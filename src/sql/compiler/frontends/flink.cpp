#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::compiler {

bool FlinkParser::nameToken() const {
  return at("TYPE") || at("IDENTIFIER") || at("VALUE") || at("KEY") || at("ZONE") || WarehouseSqlParser::nameToken();
}

bool FlinkParser::dialectRowSourceAhead() const {
  return (at("TABLE") && at("(", 1)) ||
         (at("LATERAL") && at("TABLE", 1) && at("(", 2)) ||
         (at("UNNEST") && at("(", 1)) ||
         (cursor_ + 1 < tokens_.size() &&
          (tokens_[cursor_].kind == TokenKind::Word || tokens_[cursor_].kind == TokenKind::Identifier) &&
          !at("SELECT") && !at("VALUES") && !at("WITH") && !at("LATERAL") && at("(", 1));
}
ModelTable FlinkParser::dialectRowSource() {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  ModelTable source;
  const auto begin = current().range.begin;
  const bool lat = eat("LATERAL");
  if (lat) source.sourceLateralKeyword = true;
  const auto head = take();
  setTableName(source, context_.dialect, {{asciiUpper(head.value), false, head.range}});
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) { if (--depth == 0) break; }
    take();
  }
  expect(")");
  if (asciiUpper(head.value) == "UNNEST" && at("WITH") && at("ORDINALITY", 1)) { take(); take(); }
  if (const auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  if (!source.alias.empty() && eat("(")) {
    do { const auto c = namePart(true); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, c.text, c.quoted)); source.columnAliasOrigins.push_back(c.range); } while (eat(","));
    expect(")");
  }
  source.sourceRange = {begin, previous().range.end};
  return source;
}
void FlinkParser::pagination(ModelStatement &query) {
  limitOffset(query, false, false);
}

void FlinkParser::tableRevision(ModelTable &, bool rowSource) {
  if (!at("FOR") || !at("SYSTEM_TIME", 1)) return;
  if (!rowSource) fail("FOR SYSTEM_TIME requires a query row source");
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  take();
  take();
  expect("AS");
  expect("OF");
  (void)expression(70);
}

std::pair<std::string, int> FlinkParser::binaryOperator() const {
  if (at("%")) return {"%", 90};
  return WarehouseSqlParser::binaryOperator();
}

ExprId FlinkParser::dialectPredicate(ExprId left, int minPrec) {
  if (minPrec > 60) return 0;
  const auto begin = astExpr(left).origin.begin;
  if (at("IS") && (at("JSON", 1) || (at("NOT", 1) && at("JSON", 2)))) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, begin);
    take();
    const bool negated = eat("NOT");
    expect("JSON");
    (void)(eat("VALUE") || eat("SCALAR") || eat("ARRAY") || eat("OBJECT"));
    return node(ExprKind::Unary, {begin, previous().range.end}, negated ? "IS NOT JSON" : "IS JSON", {}, {left});
  }
  if ((at("SIMILAR") && at("TO", 1)) || (at("NOT") && at("SIMILAR", 1) && at("TO", 2))) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, begin);
    const bool negated = eat("NOT");
    expect("SIMILAR");
    expect("TO");
    std::vector<ExprId> operands{left, expression(61)};
    if (eat("ESCAPE")) operands.push_back(expression(61));
    return node(ExprKind::Binary, {begin, previous().range.end},
                 negated ? "NOT SIMILAR TO" : "SIMILAR TO", {}, std::move(operands));
  }
  return 0;
}

ExprId FlinkParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("Flink subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = astExpr(base).origin.begin;
    take();
    const auto key = expression();
    requireScalar(key);
    expect("]");
    base = node(ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, key});
  }
  return base;
}

ExprId FlinkParser::specializedValue() {
  if (at("ARRAY") && at("[", 1)) return arrayConstructor(true);
  if (at("MULTISET") && at("[", 1)) {
    const auto tok = take();
    expect("[");
    std::vector<ExprId> args;
    if (!at("]")) do { args.push_back(expression()); } while (eat(","));
    expect("]");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"MULTISET", false, tok.range}}, std::move(args));
  }
  if ((at("JSON_VALUE") || at("JSON_QUERY") || at("JSON_EXISTS") || at("JSON_ARRAYAGG") || at("JSON_OBJECTAGG") || at("JSON_OBJECT") || at("JSON_ARRAY")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, {});
  }
  if (at("ROW") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Row, {tok.range.begin, previous().range.end}, "ROW", {}, std::move(args));
  }
  if (at("MAP") && at("[", 1)) {
    const auto tok = take();
    expect("[");
    std::vector<ExprId> args;
    if (!at("]")) do { args.push_back(expression()); } while (eat(","));
    expect("]");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"MAP", false, tok.range}}, std::move(args));
  }
  if ((at("FLOOR") || at("CEIL") || at("CEILING")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    args.push_back(expression());
    if (eat("TO")) {
      if (current().kind == TokenKind::Word) take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  return WarehouseSqlParser::specializedValue();
}

std::optional<ModelStatement> FlinkParser::dialectStatement() {
  const auto adminDdl = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  };
  const auto extInsert = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
    return DialectAstParser::parseExtendedInsert(*this);
  };
  if ((at("BEGIN") && at("STATEMENT", 1) && at("SET", 2)) ||
      (at("EXECUTE") && at("STATEMENT", 1) && at("SET", 2)) ||
      (at("EXPLAIN") && [&]{ for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) if (at("EXECUTE", i) && at("STATEMENT", i + 1) && at("SET", i + 2)) return true; return false; }())) {
    CstSpanGuard g(*this, cst::SyntaxKind::RoutineBlockStatement, current().range.begin);
    return DialectAstParser::parseRoutineBlock(*this, false);
  }
  if (at("EXECUTE") && at("INSERT", 1)) return extInsert();
  if (at("INSERT")) {
    if (at("OVERWRITE", 1)) return extInsert();
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if ((at("PARTITION", i) && at("(", i + 1)) || (at("ON", i) && at("CONFLICT", i + 1)))
        return extInsert();
  }
  if (at("REPLACE") && at("TABLE", 1)) return adminDdl();
  if (at("ANALYZE") && at("TABLE", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("SHOW") || at("DESCRIBE") || at("DESC") || at("EXPLAIN") ||
      at("USE") || at("SET") || at("RESET") ||
      (at("EXECUTE") && at("PLAN", 1)) ||
      ((at("LOAD") || at("UNLOAD")) && at("MODULE", 1)) ||
      ((at("ADD") || at("REMOVE")) && at("JAR", 1)) ||
      (at("STOP") && at("JOB", 1))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (!create && !alter && !drop) return {};
  std::size_t off = (create && at("OR", 1) && (at("REPLACE", 2) || at("ALTER", 2))) ? 3 : 1;
  const bool isTemp = at("TEMPORARY", off) || at("TEMP", off);
  if (isTemp) ++off;
  if (at("SYSTEM", off)) ++off;
  if (at("CATALOG", off) || at("DATABASE", off) || at("MODEL", off) ||
      at("CONNECTION", off) || at("FUNCTION", off) ||
      (at("MATERIALIZED", off) && at("TABLE", off + 1)) ||
      (isTemp && (at("TABLE", off) || at("VIEW", off))))
    return adminDdl();
  if (create && at("VIEW", off)) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
      if (at("COMMENT", i)) return adminDdl();
  }
  if (alter && at("VIEW", off)) return adminDdl();
  if (alter && at("TABLE", off)) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (((at("ADD", i) || at("MODIFY", i) || at("DROP", i)) && at("(", i + 1)) ||
          (at("ADD", i) && (at("UNIQUE", i + 1) || (at("CONSTRAINT", i + 1) && cursor_ + i + 3 < tokens_.size() && at("PRIMARY", i + 3)))) ||
          (at("DROP", i) && ((at("IF", i + 1) && at("EXISTS", i + 2) && at("PARTITION", i + 3)) || (at("PRIMARY", i + 1) && at("KEY", i + 2)))) ||
          (at("ADD", i) && at("IF", i + 1) && at("NOT", i + 2) && at("EXISTS", i + 3) && at("PARTITION", i + 4)) ||
          (at("MODIFY", i) && at("DISTRIBUTION", i + 1)) ||
          ((at("SET", i) || at("RESET", i)) && at("(", i + 1)) ||
          (at("ADD", i) && at("DISTRIBUTION", i + 1)) ||
          at("WATERMARK", i) || at("METADATA", i) || at("FIRST", i) || at("AFTER", i))
        return adminDdl();
    }
  }
  if (create && at("TABLE", off)) {
    for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("DISTRIBUTED", i) && (at("BY", i + 1) || at("INTO", i + 1)))
        return adminDdl();
    }
    std::size_t p = off + 1;
    while (cursor_ + p < tokens_.size() && !at("(", p) && !at(";", p)) ++p;
    if (at("(", p) && cursor_ + p + 2 < tokens_.size() &&
        (tokens_[cursor_ + p + 1].kind == TokenKind::Word || tokens_[cursor_ + p + 1].kind == TokenKind::Identifier) &&
        (at(",", p + 2) || at(")", p + 2))) {
      for (std::size_t i = p + 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
        if (at("AS", i) && at("SELECT", i + 1)) return adminDdl();
    }
    if (cursor_ + off + 2 < tokens_.size() && at("WITH", off + 2) && at("(", off + 3)) {
      for (std::size_t i = off + 3; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
        if (at("AS", i) && at("SELECT", i + 1)) return adminDdl();
    }
  }
  return {};
}

bool FlinkParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (at("<") && type.name.size() == 1 && !type.isQuoted(0) &&
      asciiUpper(type.name.front()) == "STRUCTURED") {
    CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
    expect("<");
    int d = 1;
    while (d > 0 && current().kind != TokenKind::End) {
      if (at("<")) ++d;
      else if (at(">")) --d;
      take();
    }
    type.origin.end = previous().range.end;
    return true;
  }
  if ((!at("<") && !at("(")) || type.name.size() != 1 || type.isQuoted(0) ||
      asciiUpper(type.name.front()) != "ROW")
    return WarehouseSqlParser::specializedTypeArguments(type);
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Flink row type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  const bool parens = at("(");
  const char *open = parens ? "(" : "<";
  const char *close = parens ? ")" : ">";
  auto row = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
  row->kind = StructuredTypeKind::Row;
  expect(open);
  do {
    if (row->names.size() >= context_.options.limits.columnsPerQuery)
      fail("Flink row type field count exceeds the limit", DiagnosticCode::ResourceLimit);
    const auto part = namePart(true); row->names.push_back({canonicalIdentifier(context_.dialect, part.text, part.quoted)});
    row->fields.push_back(typeSpec());
    if (eat("COMMENT") && current().kind == TokenKind::String) take();
    else if (current().kind == TokenKind::String) take();
  } while (eat(","));
  expect(close);
  type.origin.end = previous().range.end;
  type.structured = std::move(row);
  return true;
}

bool FlinkParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (eat("COMMENT")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (column.comment || current().kind != TokenKind::String) fail("expected one Flink column comment string");
    column.comment = take().value;
    return true;
  }
  if (!eat("METADATA")) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
  if (column.flinkMetadata) fail("duplicate Flink METADATA declaration");
  auto &metadata = column.flinkMetadata.emplace();
  if (eat("FROM")) {
    if (current().kind != TokenKind::String) fail("Flink metadata key must be a string literal");
    metadata.key = take().value;
  }
  metadata.virtualColumn = eat("VIRTUAL");
  return true;
}

void FlinkParser::customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey)
    fail("Flink table constraints support PRIMARY KEY NOT ENFORCED");
  expect("NOT");
  expect("ENFORCED");
  constraint.notEnforced = true;
}

bool FlinkParser::createDialectDdl(ModelStatement &statement, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  auto &layout = ddl.flinkLayout.emplace();
  if (eat("(")) {
    do {
      syntaxNode();
      if (at("WATERMARK") && at("FOR", 1)) {
        if (layout.watermark) fail("only one Flink watermark can be declared per table");
        take();
        expect("FOR");
        const auto column = namePart();
        while (eat(".")) (void)namePart(true);
        expect("AS");
        const auto value = expression();
        requireScalar(value);
        layout.watermark = BasicFlinkLayout<std::string>::Watermark{canon(column), value, column.range};
      } else if (constraintStart()) {
        ddl.constraints.push_back(constraintSpec());
      } else if (nameToken() && at("AS", 1)) {
        auto &column = ddl.definitions.emplace_back();
        const auto colName = namePart();
        column.name = canon(colName);
        expect("AS");
        column.generated = expression();
        requireScalar(column.generated);
        if (at("COMMENT")) customColumnOption(column);
        column.origin = {colName.range.begin, previous().range.end};
      } else {
        ddl.definitions.push_back(columnSpec());
      }
    } while (eat(","));
    expect(")");
  }
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("Flink table comment must be a string literal");
    ddl.tableComment = take().value;
  }
  if (eat("PARTITIONED")) {
    CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, previous().range.begin);
    expect("BY");
    if (at("(") && at("(", 1)) {
      take();
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    } else {
      std::vector<NamePart> parts;
      columnList(parts);
      layout.partitionColumns = canon(parts);
      for (const auto &name : parts) layout.partitionOrigins.push_back(name.range);
    }
  }
  if (eat("WITH")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    expect("(");
    do {
      if (layout.options.size() >= context_.options.limits.columnsPerQuery)
        fail("Flink table option count exceeds the limit", DiagnosticCode::ResourceLimit);
      if (current().kind != TokenKind::String) fail("Flink table option name must be a string literal");
      const auto name = take();
      expect("=");
      if (current().kind != TokenKind::String) fail("Flink table option value must be a string literal");
      const auto value = take();
      layout.options.push_back({name.value, value.value, {name.range.begin, value.range.end}});
    } while (eat(","));
    expect(")");
  }
  if (eat("LIKE")) {
    (void)referencedName(NameCompletionKind::Table);
    if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    return true;
  }
  if (eat("AS")) statement.source = storeQuery(select(false, true));
  else if (ddl.definitions.empty() && layout.options.empty()) fail("Flink CREATE TABLE requires columns or AS SELECT");
  return true;
}

void validateFlinkLayouts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->flinkLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.flinkLayout;
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::unordered_map<std::string_view, const Column *> columns;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (!columns.emplace(column.name, &column).second)
        c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Flink table column: " + column.name);
      if (column.generated) {
        const auto &value = query.expressions.at(column.generated);
        if (value.kind == ExprKind::Name && value.name.size() == 1 && value.name.front() == column.name)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Flink computed column references itself");
      }
    }
    const auto report = [&](SourceRange origin, const std::string &message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, message);
    };
    if (layout.watermark) {
      const auto &watermark = *layout.watermark;
      const auto column = columns.find(watermark.column);
      if (column == columns.end()) {
        if (!query.source) c.report(DiagnosticCode::UnknownColumn, watermark.columnOrigin,
                                    "unknown Flink watermark column: " + watermark.column);
      } else if (!column->second->generated) {
        const auto type = resolveDeclaredType(column->second->type, Dialect::Flink).type;
        if (type.family != TypeFamily::Unknown && (type.family != TypeFamily::Timestamp ||
            type.arrayDimensions || type.precision.value_or(6) > 3))
          report(watermark.columnOrigin, "Flink watermark column must be a timestamp with at most millisecond precision");
      }
      const auto &value = query.expressions.at(watermark.expression);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
          (type.family != TypeFamily::Timestamp || type.arrayDimensions))
        report(value.origin, "Flink watermark expression must produce a timestamp");
    }
    bool primarySeen = false;
    const auto checkPrimary = [&](const auto &constraint) {
      checkStop(c);
      if (constraint.kind != ConstraintKind::PrimaryKey) return;
      if (primarySeen) report(constraint.origin, "multiple Flink primary keys in one table");
      primarySeen = true;
      std::unordered_set<std::string_view> seen;
      for (const auto &key : constraint.columns) {
        if (!seen.insert(key).second) report(constraint.origin, "duplicate Flink primary key column: " + key);
        const auto found = columns.find(key);
        if (found == columns.end()) {
          if (!query.source) c.report(DiagnosticCode::UnknownColumn, constraint.origin, "unknown Flink primary key column: " + key);
        } else if (found->second->generated || found->second->flinkMetadata) {
          report(constraint.origin, "Flink primary key requires physical columns: " + key);
        }
      }
    };
    for (const auto &constraint : ddl.constraints) checkPrimary(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) checkPrimary(constraint);
    std::unordered_set<std::string_view> partitionColumns;
    for (std::size_t i = 0; i < layout.partitionColumns.size(); ++i) {
      const auto &name = layout.partitionColumns[i];
      const auto origin = layout.partitionOrigins[i];
      if (!partitionColumns.insert(name).second) report(origin, "duplicate Flink partition column: " + name);
      const auto found = columns.find(name);
      if (found == columns.end() && !query.source)
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown Flink partition column: " + name);
    }
  }
}
} // namespace quesail::sql::compiler
