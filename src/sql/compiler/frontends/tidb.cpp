#include "frontends.hpp"
#include "../dialect_ast_parser.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
Statement Parser::tiDbRecovery() {
  using Action = TiDbRecoveryAction;
  Statement statement;
  statement.kind = StatementKind::TiDbRecovery;
  auto &command = statement.tiDbRecovery.emplace();
  command.origin.begin = current().range.begin;
  const auto probe = [&]() -> NameCompletionProbe * {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset
        ? nameCompletionProbe_ : nullptr;
  };
  const auto offer = [&](std::initializer_list<std::string_view> choices) {
    if (auto *site = probe())
      for (const auto choice : choices) site->keywords.emplace_back(choice);
  };
  const auto jobNumber = [&]() {
    const auto origin = current().range;
    const auto job = ddlUnsignedInteger();
    if (job > static_cast<std::uint64_t>(INT64_MAX)) {
      context_.report(DiagnosticCode::ExpectedToken, origin, "TiDB recovery job number exceeds the signed 64-bit range");
      throw ParseFailure{};
    }
    return job;
  };
  const auto historicalName = [&](bool database) -> QualifiedName {
    if (auto *site = probe()) site->tiDbHistoricalName = command.action;
    QualifiedName name{namePart()};
    if (!database && eat(".")) {
      if (auto *site = probe()) site->tiDbHistoricalName = command.action;
      name.push_back(namePart());
    }
    return name;
  };
  if (eat("RECOVER")) {
    offer({"TABLE"});
    expect("TABLE");
    offer({"BY JOB"});
    if (eat("BY")) {
      command.action = Action::RecoverJob;
      offer({"JOB"});
      expect("JOB");
      if (auto *site = probe()) site->tiDbRecoveryDestination = true;
      command.job = jobNumber();
    } else {
      command.historicalName = historicalName(false);
      if (current().kind == TokenKind::Number) command.job = jobNumber();
      if (at("TO")) fail("RECOVER TABLE keeps the original name. Use FLASHBACK TABLE to set a new name");
    }
  } else {
    expect("FLASHBACK");
    offer({"TABLE", "DATABASE", "SCHEMA"});
    if (at("CLUSTER"))
      fail("TiDB cluster point-in-time flashback requires server-side planning", DiagnosticCode::UnsupportedSyntax);
    if (eat("DATABASE") || eat("SCHEMA"))
      command.action = Action::FlashbackDatabase;
    else {
      expect("TABLE");
      command.action = Action::FlashbackTable;
    }
    command.historicalName = historicalName(command.action == Action::FlashbackDatabase);
    offer({"TO"});
    if (at(",") || (at("TO") && (at("TSO", 1) || at("TIMESTAMP", 1)) &&
        (tokens_[cursor_ + 2].kind == TokenKind::String || tokens_[cursor_ + 2].kind == TokenKind::Number)))
      fail("TiDB point-in-time flashback requires server-side planning", DiagnosticCode::UnsupportedSyntax);
    if (eat("TO")) {
      if (auto *site = probe()) site->tiDbRecoveryDestination = true;
      command.newName = namePart();
      if (at(".")) fail("a TiDB recovery destination is an unqualified name");
    }
  }
  command.origin.end = previous().range.end;
  return statement;
}

bool TiDBParser::nameToken() const {
  if (current().kind==TokenKind::Word && (at("SSL") || at("REQUIRE"))) return false;
  return MySQLParser::nameToken();
}
void TiDBParser::validateColumnType(const BasicTypeSpec<QualifiedName> &type) {
  // TiDB Type is a closed union of NumericType, StringType and DateAndTimeType;
  // PostgreSQL-style user-defined/qualified/quoted type names are not allowed.
  static const std::unordered_set<std::string> names{
      "TINYINT","SMALLINT","MEDIUMINT","MIDDLEINT","INT","INT1","INT2","INT3","INT4","INT8","INTEGER","BIGINT",
      "BOOL","BOOLEAN","DECIMAL","NUMERIC","FIXED","FLOAT","REAL","DOUBLE","FLOAT4","FLOAT8","BIT",
      "CHARACTER","CHAR","NCHAR","NATIONAL","VARCHAR","VARCHARACTER","NVARCHAR","BINARY","VARBINARY",
      "TINYBLOB","BLOB","MEDIUMBLOB","LONGBLOB","TINYTEXT","TEXT","MEDIUMTEXT","LONGTEXT","ENUM","SET","JSON","LONG","VECTOR",
      "DATE","DATETIME","TIMESTAMP","TIME","YEAR","SQL_TSI_YEAR"};
  if (type.name.size()!=1 || type.name.front().quoted ||
      !names.count(asciiUpper(context_.ast.identifier(type.name.front().identifier))))
    fail("expected a built-in TiDB column type");
  const auto base=asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (base=="NATIONAL")
    fail("multiword TiDB NATIONAL character types require a dedicated prefix model",DiagnosticCode::UnsupportedSyntax);
  const bool varying=std::find(type.modifiers.begin(),type.modifiers.end(),"VARYING")!=type.modifiers.end();
  if (type.arguments.empty() && (base=="VARCHAR" || base=="VARCHARACTER" || base=="NVARCHAR" ||
      base=="VARBINARY" || ((base=="CHAR" || base=="CHARACTER") && varying)))
    fail("this TiDB character/binary column type requires a length");
  if ((base=="ENUM" || base=="SET") && (type.arguments.empty() ||
      std::any_of(type.arguments.begin(),type.arguments.end(),[](const auto &argument){return argument.kind!=TokenKind::String;})))
    fail("TiDB ENUM/SET require a nonempty list of string literals");
  if (base=="ENUM" || base=="SET") return;
  static const std::unordered_set<std::string> noArguments{
      "BOOL","BOOLEAN","TINYBLOB","MEDIUMBLOB","LONGBLOB","TINYTEXT","MEDIUMTEXT","LONGTEXT","JSON","LONG","DATE"};
  static const std::unordered_set<std::string> precisionScale{
      "DECIMAL","NUMERIC","FIXED","FLOAT","REAL","DOUBLE","FLOAT4","FLOAT8"};
  const auto maximum=noArguments.count(base)?0u:precisionScale.count(base)?2u:1u;
  if (type.arguments.size()>maximum)
    fail("too many TiDB column type arguments");
  for (const auto &argument:type.arguments)
    if (argument.kind!=TokenKind::Number || argument.value.empty() ||
        argument.value.find_first_not_of("0123456789")!=std::string::npos)
      fail("TiDB column lengths/precision require unsigned integer tokens");
  if ((base=="DOUBLE" || base=="REAL" || base=="FLOAT8") && type.arguments.size()==1)
    fail("TiDB double-precision column types require either zero or two arguments in the default parser profile");
}
Parser::DdlGrammar TiDBParser::ddlGrammar() const {
  auto grammar = MySQLParser::ddlGrammar();
  grammar.tidb = true;
  return grammar;
}

bool TiDBParser::contextualIdentifier(std::string_view word) const {
  return MySQLParser::contextualIdentifier(word) || asciiUpper(word) == "FIRST";
}

bool TiDBParser::customAliasBoundary() const {
  return at("TABLESAMPLE");
}

void TiDBParser::customIndexTail(DdlSyntax &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  while (eat("PRE_SPLIT_REGIONS")) {
    eat("=");
    if (eat("AUTO")) continue;
    if (at("(")) {
      skipBalancedParens();
    } else if (current().kind == TokenKind::Number) {
      take();
    } else {
      fail("expected AUTO, numeric count, or parenthesized split range after PRE_SPLIT_REGIONS");
    }
  }
}

bool TiDBParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || !at("<")) return false;
  if (asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "VECTOR") return false;
  take();
  (void)namePart();
  expect(">");
  if (eat("(")) {
    if (current().kind == TokenKind::Number) {
      const auto tok = take();
      type.arguments.push_back({tok.kind, tok.value});
    }
    expect(")");
  }
  return true;
}

std::optional<Statement> TiDBParser::dialectStatement() {
  if (at("EXPLAIN") && at("EXPLORE", 1))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("CREATE") || at("DROP")) && at("STATISTICS", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ANALYZE") && (at("TABLE", 1) || ((at("LOCAL", 1) || at("NO_WRITE_TO_BINLOG", 1)) && at("TABLE", 2))))
    return DialectAstParser::parseMaintenance(*this);
  if (at("BACKUP") || at("RESTORE"))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("KILL"))
    return DialectAstParser::parseSession(*this);
  if (at("SET") && at("BINDING", 1))
    return DialectAstParser::parseSession(*this);
  if ((at("CREATE") || at("DROP")) &&
      (at("BINDING", 1) || ((at("GLOBAL", 1) || at("SESSION", 1)) && at("BINDING", 2))))
    return DialectAstParser::parseSession(*this);
  if (at("SPLIT") && (at("TABLE", 1) || (at("REGION", 1) && at("FOR", 2) && at("TABLE", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      ((at("PLACEMENT", 1) && at("POLICY", 2)) || (at("RESOURCE", 1) && at("GROUP", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("DATABASE", 1) || at("SCHEMA", 1))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("TIFLASH", i) || at("PLACEMENT", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("AFFINITY_POLICY", i) || at("PLACEMENT", i) || at("TIFLASH", i) || at("COMPACT", i) ||
          (at("SPLIT", i) && (at("BETWEEN", i + 1) || at("INDEX", i + 1))))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("SHOW")) {
    const std::size_t off = (at("GLOBAL", 1) || at("SESSION", 1)) ? 2 : 1;
    const bool tiDbShow =
        (at("TRAFFIC", 1) && at("JOBS", 2)) ||
        at("PLACEMENT", 1) || at("AFFINITY", 1) ||
        at("STATS_META", 1) || at("STATS_HEALTHY", 1) || at("STATS_HISTOGRAMS", 1) ||
        at("STATS_BUCKETS", 1) || at("STATS_TOPN", 1) || at("STATS_LOCKED", 1) ||
        at("BINDINGS", off) || at("CONFIG", 1) ||
        ((at("DRAINER", 1) || at("PUMP", 1)) && at("STATUS", 2)) ||
        at("BACKUPS", 1) || at("RESTORES", 1) ||
        (at("IMPORT", 1) && at("JOBS", 2)) ||
        (at("ANALYZE", 1) && at("STATUS", 2)) ||
        at("BR", 1) ||
        at("REGIONS", 1);
    if (tiDbShow) return DialectAstParser::parseSession(*this);
    if (at("TABLE", 1)) {
      std::size_t i = 2;
      while (cursor_ + i + 1 < tokens_.size() && at(".", i + 1)) i += 2;
      ++i;
      if (cursor_ + i < tokens_.size() && (at("REGIONS", i) || at("NEXT_ROW_ID", i)))
        return DialectAstParser::parseSession(*this);
    }
  }
  return MySQLParser::dialectStatement();
}

bool TiDBParser::customTableOption(DdlSyntax &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if (eat("SPLIT")) {
    if (eat("INDEX")) (void)namePart();
    expect("BETWEEN");
    skipBalancedParens();
    expect("AND");
    skipBalancedParens();
    expect("REGIONS");
    if (current().kind != TokenKind::Number) fail("expected region count");
    take();
    return true;
  }
  if (eat("AFFINITY_POLICY") || eat("AFFINITY")) {
    eat("=");
    if (current().kind == TokenKind::String) take();
    else (void)namePart();
    return true;
  }
  if (eat("PLACEMENT")) {
    expect("POLICY");
    eat("=");
    (void)namePart();
    return true;
  }
  if (eat("TIFLASH")) {
    expect("REPLICA");
    if (current().kind != TokenKind::Number) fail("expected TiFlash replica count");
    take();
    if (eat("LOCATION")) {
      expect("LABELS");
      while (current().kind == TokenKind::String) {
        take();
        if (!eat(",")) break;
      }
    }
    return true;
  }
  return false;
}

Statement TiDBParser::inspectionStatement() {
  if (!eat("ADMIN")) {
    auto result = MySQLParser::inspectionStatement();
    if (result.inspection && result.inspection->kind == InspectionKind::Describe && result.inspection->pattern)
      fail("TiDB table inspection expects a column identifier");
    return result;
  }
  if (!eat("SHOW") || !eat("DDL"))
    fail("only ADMIN SHOW DDL and ADMIN SHOW DDL JOBS are covered",
         DiagnosticCode::UnsupportedSyntax);
  Statement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  inspection.kind = InspectionKind::DdlStatus;
  if (eat("JOBS")) {
    inspection.kind = InspectionKind::DdlJobs;
    if (current().kind == TokenKind::Number) {
      inspection.jobCount = ddlUnsignedInteger();
      if (*inspection.jobCount > static_cast<std::uint64_t>(INT64_MAX))
        fail("DDL JOBS count exceeds the signed 64-bit range",
             DiagnosticCode::InvalidQueryShape);
    }
    if (eat("WHERE")) {
      statement.where = expression();
      requireScalar(statement.where);
    }
  } else if (at("JOB")) {
    fail("ADMIN SHOW DDL JOB QUERIES is not covered", DiagnosticCode::UnsupportedSyntax);
  }
  return statement;
}

Statement TiDBParser::triggerStatement() {
  fail("TiDB does not support triggers", DiagnosticCode::UnsupportedSyntax);
}
} // namespace quesail::sql::compiler
