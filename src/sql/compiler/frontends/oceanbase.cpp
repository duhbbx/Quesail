#include "frontends_mysql.hpp"
#include "frontends_oracle.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
OceanBaseParser::OceanBaseParser(Compilation &c) : MySQLParser(c) {
  hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement { return static_cast<OceanBaseParser &>(p).inspectionStatement(); };
  hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const OceanBaseParser &>(p).dialectExplainAhead(); };
  hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<OceanBaseParser &>(p).dialectExplain(); };
}

Parser::DdlGrammar OceanBaseParser::ddlGrammar() const {
  auto grammar = MySQLParser::ddlGrammar();
  grammar.oceanbase = true;
  return grammar;
}

std::optional<ModelStatement> OceanBaseParser::dialectStatement() {
  if (at("ALTER") && at("SYSTEM", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TENANT", 1) || at("OUTLINE", 1) ||
       (at("RESOURCE", 1) && (at("UNIT", 2) || at("POOL", 2))))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  }
  if ((at("FLASHBACK") && (at("TABLE", 1) || at("TENANT", 1) || at("DATABASE", 1))) ||
      (at("PURGE") && (at("RECYCLEBIN", 1) || at("TABLE", 1) || at("TENANT", 1) || at("INDEX", 1)))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("CREATE") && at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE") && at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      ((at("EXTERNAL", 1) && at("TABLE", 2)) || at("LOCATION", 1) || at("CATALOG", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("DROP")) && at("RESTORE", 1) && at("POINT", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("BACKUP") && (at("DATABASE", 1) || at("TENANT", 1) || at("ARCHIVELOG", 1))) ||
      (at("CANCEL") && at("BACKUP", 1)))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("SHOW") && (at("PARAMETERS", 1) || at("TENANT", 1) ||
                     (at("RESOURCE", 1) && (at("UNITS", 2) || at("POOLS", 2)))))
    return DialectAstParser::parseSession(*this);
  if (at("CREATE") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("LOCALITY", i) || at("PRIMARY_ZONE", i) ||
          at("DUPLICATE_SCOPE", i) || at("PROGRESSIVE_MERGE_NUM", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("EXCHANGE", i) && at("PARTITION", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  return MySQLParser::dialectStatement();
}

std::optional<ModelStatement> OceanBaseOracleParser::dialectStatement() {
  if (at("ALTER") && at("SYSTEM", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TENANT", 1) || at("OUTLINE", 1) ||
       (at("RESOURCE", 1) && (at("UNIT", 2) || at("POOL", 2))))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  }
  if ((at("FLASHBACK") && (at("TABLE", 1) || at("TENANT", 1) || at("DATABASE", 1))) ||
      (at("PURGE") && (at("RECYCLEBIN", 1) || at("TABLE", 1) || at("TENANT", 1) || at("INDEX", 1)))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("CREATE") && at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      ((at("EXTERNAL", 1) && at("TABLE", 2)) || at("LOCATION", 1) || at("CATALOG", 1) ||
       (at("DATABASE", 1) && at("LINK", 2)) ||
       (at("PUBLIC", 1) && at("DATABASE", 2) && at("LINK", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("DROP")) && at("RESTORE", 1) && at("POINT", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("BACKUP") && (at("DATABASE", 1) || at("TENANT", 1) || at("ARCHIVELOG", 1))) ||
      (at("CANCEL") && at("BACKUP", 1)))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("EXCHANGE", i) && at("PARTITION", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  return OracleParser::dialectStatement();
}

ModelStatement OceanBaseParser::inspectionStatement() {
  if (at("SHOW") && at("RECYCLEBIN", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
    take(); take();
    ModelStatement statement;
    statement.kind = StatementKind::Inspect;
    statement.inspection.emplace().kind = InspectionKind::OceanBaseRecycleBin;
    return statement;
  }
  const bool list = at("SHOW") && at("TABLEGROUPS", 1);
  const bool definition = at("SHOW") && at("CREATE", 1) && at("TABLEGROUP", 2);
  if ((!list && !definition) ||
      !hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseShowTableGroups))
    return MySQLParser::inspectionStatement();
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  expect("SHOW");
  if (list) {
    expect("TABLEGROUPS");
    inspection.kind = InspectionKind::TableGroups;
  } else {
    expect("CREATE");
    expect("TABLEGROUP");
    inspection.kind = InspectionKind::CreateDefinition;
    inspection.object = InspectionObject::TableGroup;
    noteReferencedName(NameCompletionKind::OceanBaseTableGroup);
    const auto raw = namePart();
    inspection.targetOrigin = raw.range;
    inspection.target = {canon(raw)};
  }
  return statement;
}

std::string_view oceanBaseExplainModeName(OceanBaseExplainMode mode) {
  using Mode = OceanBaseExplainMode;
  switch (mode) {
  case Mode::Default: return "";
  case Mode::Basic: return "BASIC";
  case Mode::Extended: return "EXTENDED";
  case Mode::ExtendedNoAddress: return "EXTENDED_NOADDR";
  case Mode::Outline: return "OUTLINE";
  case Mode::Partitions: return "PARTITIONS";
  case Mode::Traditional: return "FORMAT = TRADITIONAL";
  case Mode::Json: return "FORMAT = JSON";
  }
  return {};
}

std::string_view oceanBaseExplainPrettyName(OceanBaseExplainPretty pretty) {
  using Style = OceanBaseExplainPretty;
  switch (pretty) {
  case Style::Default: return "";
  case Style::Pretty: return "PRETTY";
  case Style::Color: return "PRETTY_COLOR";
  }
  return {};
}

bool OceanBaseParser::dialectExplainAhead() const { return oceanBaseExplainAhead(); }
bool OceanBaseOracleParser::dialectExplainAhead() const { return oceanBaseExplainAhead(); }

bool Parser::oceanBaseExplainAhead() const {
  if (!at("EXPLAIN") && !at("DESCRIBE") && !at("DESC")) return false;
  if (context_.options.extension == SqlExtension::OceanBaseOracle && at("EXPLAIN")) return true;
  for (const auto *word : {"SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "REPLACE", "MERGE", "(",
                           "INTO", "SET", "BASIC", "EXTENDED", "EXTENDED_NOADDR", "OUTLINE",
                           "PARTITIONS", "FORMAT", "PRETTY", "PRETTY_COLOR"})
    if (at(word, 1)) return true;
  return cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::End;
}

Parser::DmlGrammar OceanBaseOracleParser::dmlGrammar() const {
  auto grammar = OracleParser::dmlGrammar();
  grammar.updateFrom = false;
  return grammar;
}

bool OceanBaseOracleParser::alterDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object == ObjectKind::TableGroup && eat("ADD")) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::AlterAction, previous().range.begin);
    if (ddl.name.size() != 1) fail("TABLEGROUP names are unqualified");
    eat("TABLE");
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      auto table = referencedName(NameCompletionKind::Table);
      if (table.size() > 2) fail("a table group member allows at most one schema qualifier");
      ddl.oceanBaseTableGroupMembers.push_back({canon(table), {begin, previous().range.end}});
    } while (eat(","));
    return true;
  }
  if (ddl.object == ObjectKind::Table && at("DROP") &&
      (at("(", 1) || (at("COLUMN", 1) && at("(", 2)))) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::AlterAction, current().range.begin);
    expect("DROP");
    eat("COLUMN");
    expect("(");
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      noteTableColumn(ddl.name);
      BasicAlterAction<std::string, std::vector<std::string>> column;
      column.kind = AlterKind::DropColumn;
      column.name = canon(namePart());
      column.origin = {begin, previous().range.end};
      ddl.actions.push_back(std::move(column));
    } while (eat(","));
    expect(")");
    return true;
  }
  return false;
}

ModelStatement Parser::oceanBaseExplain() {
  const bool explainKeyword = eat("EXPLAIN");
  if (!explainKeyword && !eat("DESC")) expect("DESCRIBE");
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::ExplainStatement, previous().range.begin);
  ModelStatement result;
  result.kind = StatementKind::Explain;
  auto &command = result.mutExt().oceanBaseExplain.emplace();
  const auto oracleMode = context_.options.extension == SqlExtension::OceanBaseOracle;
  command.origin.begin = previous().range.begin;
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };

  offer({"BASIC", "EXTENDED", "EXTENDED_NOADDR", "OUTLINE", "PARTITIONS", "FORMAT", "PRETTY",
         "PRETTY_COLOR", "SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"});
  if (explainKeyword && completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    words.insert(words.begin(), {"INTO", "SET STATEMENT_ID"});
  }
  if (explainKeyword && eat("INTO")) {
    command.into = canon(referencedName(NameCompletionKind::Relation));
    if (command.into.size() > 2) fail("OceanBase EXPLAIN INTO expects a table in the session database");
  }
  if (explainKeyword && eat("SET")) {
    offer({"STATEMENT_ID"});
    expect("STATEMENT_ID");
    expect("=");
    if (current().kind != TokenKind::String) fail("EXPLAIN STATEMENT_ID requires a string literal");
    command.statementId = take().value;
  }
  using Mode = OceanBaseExplainMode;
  if (eat("FORMAT")) {
    expect("=");
    offer({"TRADITIONAL", "JSON"});
    if (eat("TRADITIONAL")) command.mode = Mode::Traditional;
    else {
      expect("JSON");
      command.mode = Mode::Json;
    }
  } else {
    for (const auto mode : {Mode::Basic, Mode::Extended, Mode::ExtendedNoAddress, Mode::Outline, Mode::Partitions})
      if (eat(oceanBaseExplainModeName(mode))) {
        command.mode = mode;
        break;
      }
  }
  if (eat("PRETTY")) command.pretty = OceanBaseExplainPretty::Pretty;
  else if (eat("PRETTY_COLOR")) command.pretty = OceanBaseExplainPretty::Color;
  command.origin.end = previous().range.end;

  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    words.insert(words.end(), {"SELECT", "WITH", "INSERT INTO", "UPDATE", "DELETE FROM"});
    words.emplace_back(oracleMode ? "MERGE INTO" : "REPLACE INTO");
  }
  const bool replacement = !oracleMode && at("REPLACE");
  if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE") &&
      !(oracleMode && at("MERGE")) && !replacement)
    fail("OceanBase EXPLAIN expects a query or DML supported by the selected tenant mode");
  auto source = statement();
  if (source.kind != StatementKind::Select && source.kind != StatementKind::Insert &&
      source.kind != StatementKind::Update && source.kind != StatementKind::Delete &&
      !(oracleMode && source.kind == StatementKind::Merge))
    fail("OceanBase EXPLAIN cannot plan this statement");
  result.source = storeQuery(std::move(source));
  return result;
}

} // namespace quesail::sql::compiler
