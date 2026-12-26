#include "frontends.hpp"

#include <charconv>

namespace quesail::sql::compiler {

bool SapAseParser::nameToken() const {
  if ((at("AT") && at("ISOLATION", 1)) || (at("ROWS") && (at("LIMIT", 1) || at("OFFSET", 1))))
    return false;
  return SQLServerParser::nameToken();
}

ExprId SapAseParser::unsignedCount(std::string_view clause) {
  if (current().kind != TokenKind::Number)
    fail("SAP ASE " + std::string(clause) + " requires an unsigned integer");
  const auto &text = current().value;
  std::uint32_t count = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, count);
  if (result.ec != std::errc{} || result.ptr != end)
    fail("SAP ASE " + std::string(clause) + " requires an unsigned 32-bit integer");
  return primary();
}

void SapAseParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  query.limit.count = unsignedCount("TOP");
  query.limit.syntax = LimitSyntax::Top;
  if (at("PERCENT") || (at("WITH") && at("TIES", 1)))
    fail("SAP ASE TOP accepts only a row count");
}

void SapAseParser::selectAfterProjections(SelectStatement &query, bool embedded) {
  if (!eat("INTO")) return;
  if (embedded) fail("SAP ASE SELECT INTO belongs to the first SELECT of the outer statement");
  const auto begin = previous().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::IntoClause, begin);
  if (at("EXISTING") && at("TABLE", 1))
    fail("SELECT INTO EXISTING TABLE requires a SAP ASE proxy table", DiagnosticCode::UnsupportedSyntax);
  auto &ddl = query.ddl.emplace();
  ddl.object = ObjectKind::Table;
  const auto targetName = referencedName(NameCompletionKind::Table);
  if (targetName.size() > 3) fail("SAP ASE SELECT INTO allows database and owner qualifiers");
  const auto &target = targetName.back();
  ddl.temporary = !target.quoted && !target.text.empty() && target.text.front() == '#';
  setDdlName(ddl, context_.dialect, targetName);
  auto &into = ddl.sapAseSelectInto.emplace();
  if (eat("ON")) into.segment = canon(namePart());
  customTableOption(ddl);
  if (eat("WITH")) {
    expect("DML_LOGGING");
    expect("=");
    if (eat("MINIMAL")) into.logging = SapAseDmlLogging::Minimal;
    else {
      expect("FULL");
      into.logging = SapAseDmlLogging::Full;
    }
  }
  into.origin = {begin, previous().range.end};
}

void SapAseParser::typePrefix(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!eat("UNSIGNED")) return;
  if (!at("BIGINT") && !at("INT") && !at("INTEGER") && !at("SMALLINT"))
    fail("SAP ASE UNSIGNED requires SMALLINT, INT, INTEGER or BIGINT");
  type.modifiers.emplace_back("UNSIGNED");
}

void SapAseParser::dmlTop(Statement &statement) {
  if (!eat("TOP")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  if (statement.kind != StatementKind::Update && statement.kind != StatementKind::Delete)
    fail("SAP ASE allows TOP on SELECT, UPDATE and DELETE");
  statement.limit.count = unsignedCount("TOP");
  statement.limit.syntax = LimitSyntax::Top;
}

ExprId SapAseParser::pageCount() {
  if (current().kind == TokenKind::Parameter) return primary();
  return unsignedCount("ROWS pagination");
}

void SapAseParser::pagination(SelectStatement &query) {
  if (!at("ROWS") || (!at("LIMIT", 1) && !at("OFFSET", 1))) return;
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(16, 0, 2, 5))
    fail("SAP ASE ROWS pagination requires version 16.0 SP02 PL05 or later", DiagnosticCode::UnsupportedVersion);
  if (query.limit.count || query.limit.offset)
    fail("SAP ASE ROWS pagination requires a separate query level from an existing row bound");
  expect("ROWS");
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  if (eat("LIMIT")) {
    query.limit.count = pageCount();
    if (eat("OFFSET")) query.limit.offset = pageCount();
  } else {
    expect("OFFSET");
    query.limit.offset = pageCount();
    if (eat("LIMIT")) query.limit.count = pageCount();
  }
  query.limit.syntax = LimitSyntax::SapAseRows;
}

void SapAseParser::queryTail(SelectStatement &query) {
  pagination(query);
  if (eat("AT")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::TransactionClause, previous().range.begin);
    auto &isolation = query.sapAseIsolation.emplace();
    isolation.origin.begin = previous().range.begin;
    expect("ISOLATION");
    if (current().kind == TokenKind::Number) {
      const auto level = current().value;
      if (level.size() != 1 || level.front() < '0' || level.front() > '3')
        fail("SAP ASE AT ISOLATION level must be between 0 and 3");
      isolation.level = static_cast<std::uint8_t>(level.front() - '0');
      isolation.numeric = true;
      take();
    } else if (eat("READ")) {
      if (eat("COMMITTED")) isolation.level = 1;
      else expect("UNCOMMITTED");
    } else if (eat("REPEATABLE")) {
      expect("READ");
      isolation.level = 2;
    } else {
      expect("SERIALIZABLE");
      isolation.level = 3;
    }
    isolation.origin.end = previous().range.end;
    if (at("UNION") || at("INTERSECT") || at("EXCEPT"))
      fail("SAP ASE AT ISOLATION must follow the final SELECT in a set query");
  }
  if (eat("FOR")) {
    const auto begin = previous().range.begin;
    CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, begin);
    expect("BROWSE");
    auto &output = query.sqlServerOutput.emplace();
    output.mode = SqlServerOutputMode::Browse;
    output.origin = {begin, previous().range.end};
  }
}

bool SapAseParser::customTableOption(ModelDdl &ddl) {
  if (!eat("LOCK")) return false;
  if (ddl.hasExt<SapAseTableLock>()) fail("duplicate SAP ASE table locking scheme");
  const auto begin = previous().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, begin);
  auto scheme = SapAseLockScheme::AllPages;
  if (eat("DATAPAGES")) scheme = SapAseLockScheme::DataPages;
  else if (eat("DATAROWS")) scheme = SapAseLockScheme::DataRows;
  else expect("ALLPAGES");
  ddl.setExt(SapAseTableLock{scheme, {begin, previous().range.end}});
  return true;
}

bool SapAseParser::alterDialectDdl(Statement &, ModelDdl &ddl) {
  return ddl.object == ObjectKind::Table && customTableOption(ddl);
}

void SapAseParser::validateDialectStatement(const Statement &statement) {
  if (!statement.returning.empty() || statement.outputInto)
    fail("SAP ASE write statements do not take an OUTPUT clause");
  if (statement.ddl && statement.ddl->sapAseSelectInto && (statement.sapAseIsolation || statement.sqlServerOutput))
    fail("SAP ASE SELECT INTO does not take AT ISOLATION or FOR BROWSE");
}

} // namespace quesail::sql::compiler
