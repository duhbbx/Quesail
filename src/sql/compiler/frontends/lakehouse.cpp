#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include <limits>

namespace quesail::sql::compiler {
namespace {
BasicLakehouseLayout<std::string> &layoutFor(ModelDdl &ddl, std::size_t start) {
  if (!ddl.lakehouseLayout) {
    ddl.lakehouseLayout.emplace();
    ddl.lakehouseLayout->origin.begin = start;
  }
  return *ddl.lakehouseLayout;
}
}

std::optional<ModelStatement> ImpalaParser::dialectStatement() {
  const auto adminDdl = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  };
  const auto sessionStmt = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  };
  const auto extInsert = [&]() {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
    return DialectAstParser::parseExtendedInsert(*this);
  };
  if (at("SHOW") || at("DESCRIBE") || at("DESC") || at("EXPLAIN") || at("USE") || at("SET"))
    return sessionStmt();
  if (at("SELECT") || at("WITH")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("TABLESAMPLE", i) && (at("SYSTEM", i + 1) || at("BERNOULLI", i + 1)) && at("(", i + 2)) ||
          (at("NOT", i) && (at("ILIKE", i + 1) || at("IREGEXP", i + 1))) ||
          (at("UNION", i) && (at("VALUES", i + 1) || (at("ALL", i + 1) && at("VALUES", i + 2)))) ||
          (at("LIMIT", i) && cursor_ + i + 2 < tokens_.size() && at("(", i + 2)) ||
          (at("VALUES", i) && [&] {
            for (std::size_t j = i + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j)
              if (at("AS", j)) return true;
            return false;
          }()))
        return sessionStmt();
    }
  }
  if (at("GRANT") || at("REVOKE")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectGrantStatement, current().range.begin);
    return DialectAstParser::parseGrantRevoke(*this);
  }
  if ((at("COMPUTE") && (at("STATS", 1) || (at("INCREMENTAL", 1) && at("STATS", 2)))) ||
      (at("DROP") && (at("STATS", 1) || (at("INCREMENTAL", 1) && at("STATS", 2)))) ||
      (at("INVALIDATE") && at("METADATA", 1)) ||
      at("REFRESH") || at("TRUNCATE")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("LOAD") && at("DATA", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDataTransferStatement, current().range.begin);
    return DialectAstParser::parseDataTransfer(*this);
  }
  if (at("INSERT") && at("OVERWRITE", 1)) return extInsert();
  if (at("UPDATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("FROM", i)) {
        CstSpanGuard g(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
        return DialectAstParser::parseExtendedUpdate(*this);
      }
  }
  if (at("DELETE") && !at("FROM", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDmlStatement, current().range.begin);
    return DialectAstParser::parseDialectDelete(*this);
  }
  if (at("INSERT") && at("INTO", 1)) {
    if (at("TABLE", 2)) return extInsert();
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("PARTITION", i)) return extInsert();
      if (at("SELECT", i) || at("VALUES", i) || at("WITH", i)) {
        if (at("VALUES", i)) {
          for (std::size_t j = i + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j)
            if (at("AS", j)) return extInsert();
        }
        break;
      }
    }
  }
  if (at("COMMENT") && at("ON", 1)) return adminDdl();
  if (at("CREATE") || at("DROP")) {
    std::size_t off = 1;
    if (at("AGGREGATE", off) || at("ANALYTIC", off)) ++off;
    if (at("ROLE", off) || at("FUNCTION", off)) return adminDdl();
  }
  if (at("CREATE") && at("EXTERNAL", 1) && at("TABLE", 2)) return adminDdl();
  if (at("CREATE") && (at("TABLE", 1) || (at("EXTERNAL", 1) && at("TABLE", 2)))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) break;
      if (at("LIKE", i)) return adminDdl();
    }
  }
  if (at("CREATE") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("PARTITION", i) && at("BY", i + 1) && (at("HASH", i + 2) || at("RANGE", i + 2))) ||
          (at("STORED", i) && at("AS", i + 1) && at("KUDU", i + 2)))
        return adminDdl();
    }
  }
  if (at("CREATE") && (at("SCHEMA", 1) || at("DATABASE", 1))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("COMMENT", i) || at("LOCATION", i)) return adminDdl();
  }
  if (at("CREATE") && at("VIEW", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
      if (at("COMMENT", i) || at("TBLPROPERTIES", i)) return adminDdl();
  }
  if (at("ALTER") && (at("VIEW", 1) || at("TABLE", 1))) {
    if (at("VIEW", 1)) return adminDdl();
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("PARTITION", i) || at("FILEFORMAT", i) ||
          (at("RECOVER", i) && at("PARTITIONS", i + 1)) ||
          (at("RENAME", i) && at("TO", i + 1)) ||
          (at("ROW", i) && at("FORMAT", i + 1)) ||
          at("OWNER", i) ||
          (at("SET", i) && (at("TBLPROPERTIES", i + 1) || at("SERDEPROPERTIES", i + 1) ||
                            at("LOCATION", i + 1) || at("UNCACHED", i + 1) || at("CACHED", i + 1) ||
                            (at("COLUMN", i + 1) && at("STATS", i + 2)))) ||
          (at("ADD", i) && (at("COLUMNS", i + 1) || (at("IF", i + 1) && at("NOT", i + 2)) ||
                              (at("COLUMN", i + 1) && at("IF", i + 2) && at("NOT", i + 3)))) ||
          (at("REPLACE", i) && at("COLUMNS", i + 1)) ||
          at("CHANGE", i) ||
          (at("ALTER", i) && [&]{
            for (std::size_t j = i + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j)
              if (at("SET", j)) return true;
            return false;
          }()))
        return adminDdl();
    }
  }
  return {};
}

Parser::DmlGrammar ImpalaParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.updateFrom = true;
  return grammar;
}

std::pair<std::string, int> ImpalaParser::binaryOperator() const {
  if (at("REGEXP") || at("RLIKE") || at("IREGEXP")) return {"REGEXP", Parser::precedence("LIKE")};
  if (at("ILIKE")) return {"ILIKE", Parser::precedence("LIKE")};
  if (at("%")) return {"%", 90};
  return WarehouseSqlParser::binaryOperator();
}

void ImpalaParser::pagination(ModelStatement &query) {
  limitOffset(query, false, false);
  if (query.offset && query.orderBy.empty())
    fail("Impala OFFSET requires ORDER BY", DiagnosticCode::InvalidQueryShape);
}

bool ImpalaParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("PARTITIONED") || at("SORT") || at("STORED") || at("LOCATION") || at("COMMENT")))
    return false;
  auto &layout = layoutFor(ddl, current().range.begin);
  if (eat("PARTITIONED")) {
    CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, previous().range.begin);
    if (!layout.partitions.empty()) fail("duplicate Impala PARTITIONED BY");
    expect("BY");
    expect("(");
    const bool typed = !ddl.definitions.empty();
    do {
      if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("partition column limit exceeded", DiagnosticCode::ResourceLimit);
      const auto begin = current().range.begin;
      std::string column;
      if (typed) {
        auto definition = columnSpec();
        column = definition.name;
        ddl.definitions.push_back(std::move(definition));
      } else {
        column = canon(namePart());
      }
      layout.partitions.push_back({std::move(column), LakehouseTransform::Identity, {}, {begin, previous().range.end}});
    } while (eat(","));
    expect(")");
  } else if (eat("SORT")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!layout.localSort.empty()) fail("duplicate Impala SORT BY");
    expect("BY");
    columnList(layout.localSort);
  } else if (eat("STORED")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
    if (!layout.fileFormat.empty()) fail("duplicate Impala storage format");
    expect("AS");
    if (!at("PARQUET") && !at("TEXTFILE") && !at("ORC") && !at("AVRO") &&
        !at("SEQUENCEFILE") && !at("RCFILE"))
      fail("Impala storage format is outside this frontend's supported subset", DiagnosticCode::UnsupportedSyntax);
    layout.fileFormat = asciiUpper(take().value);
  } else {
    const bool location = eat("LOCATION");
    if (!location) expect("COMMENT");
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    auto &target = location ? layout.location : ddl.tableComment;
    if (target) fail("duplicate Impala table option");
    if (current().kind != TokenKind::String) fail("Impala table option requires a string");
    target = take().value;
  }
  layout.origin.end = previous().range.end;
  return true;
}

Parser::DmlGrammar DremioParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.updateFrom = true;
  return grammar;
}

void DremioParser::pagination(ModelStatement &query) {
  limitOffset(query, false, false);
}

bool DremioParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("PARTITION") && !at("LOCALSORT"))) return false;
  auto &layout = layoutFor(ddl, current().range.begin);
  if (eat("LOCALSORT")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!layout.localSort.empty()) fail("duplicate Dremio LOCALSORT BY");
    expect("BY");
    columnList(layout.localSort);
  } else {
    if (!layout.partitions.empty()) fail("duplicate Dremio PARTITION BY");
    CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
    expect("PARTITION");
    expect("BY");
    expect("(");
    do {
      if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("partition transform limit exceeded", DiagnosticCode::ResourceLimit);
      const auto begin = current().range.begin;
      using Transform = LakehouseTransform;
      auto transform = Transform::Identity;
      std::optional<std::uint32_t> size;
      if (at("(", 1) && current().kind == TokenKind::Word) {
        if (eat("YEAR")) transform = Transform::Year;
        else if (eat("MONTH")) transform = Transform::Month;
        else if (eat("DAY")) transform = Transform::Day;
        else if (eat("HOUR")) transform = Transform::Hour;
        else if (eat("BUCKET")) transform = Transform::Bucket;
        else if (eat("TRUNCATE")) transform = Transform::Truncate;
        else fail("unknown Dremio partition transform");
        expect("(");
        if (transform == Transform::Bucket || transform == Transform::Truncate) {
          const auto argument = ddlUnsignedInteger();
          if (argument == 0 || argument > std::numeric_limits<std::int32_t>::max())
            fail("Dremio partition transform size must be a positive INT", DiagnosticCode::InvalidQueryShape);
          size = static_cast<std::uint32_t>(argument);
          expect(",");
        }
      }
      const auto column = namePart();
      if (transform != Transform::Identity) expect(")");
      layout.partitions.push_back({canon(column), transform, size, {begin, previous().range.end}});
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

Parser::DmlGrammar DatabendParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  return grammar;
}

void DatabendParser::pagination(ModelStatement &query) {
  limitOffset(query, true, false);
}

bool DatabendParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("ENGINE") || (at("PARTITION") && at("BY", 1)) || (at("CLUSTER") && at("BY", 1)))) return false;
  if (eat("ENGINE")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
    if (!ddl.engine.empty()) fail("duplicate Databend ENGINE");
    expect("=");
    if (!at("FUSE") && !at("MEMORY") && !at("NULL"))
      fail("Databend table engine is outside this frontend's supported subset", DiagnosticCode::UnsupportedSyntax);
    ddl.engine = asciiUpper(take().value);
    return true;
  }
  auto &layout = layoutFor(ddl, current().range.begin);
  const bool clustering = eat("CLUSTER");
  if (!clustering) expect("PARTITION");
  CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, previous().range.begin);
  auto &keys = clustering ? layout.clustering : layout.partitionExpressions;
  if (!keys.empty()) fail("duplicate Databend table layout clause");
  expect("BY");
  if (clustering) {
    const bool hilbert = eat("HILBERT");
    if (!hilbert) eat("LINEAR");
    layout.clusteringMethod = hilbert ? LakehouseClustering::Hilbert : LakehouseClustering::Linear;
  }
  expect("(");
  do {
    if (keys.size() >= context_.options.limits.columnsPerQuery)
      fail("Databend table layout key limit exceeded", DiagnosticCode::ResourceLimit);
    const auto key = expression();
    requireScalar(key);
    keys.push_back(key);
  } while (eat(","));
  expect(")");
  layout.origin.end = previous().range.end;
  return true;
}

ExprId DatabendParser::postfix(ExprId base) {
  while (eat("::")) {
    const auto cstBegin = astExpr(base).origin.begin;
    CstSpanGuard castGuard(*this, cst::SyntaxKind::CastExpression, cstBegin);
    base = castType(base, cstBegin);
  }
  return base;
}

} // namespace quesail::sql::compiler
