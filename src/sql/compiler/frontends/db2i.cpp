#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "../dialects/ext/db2i.hpp"

#include <algorithm>
#include <map>

namespace quesail::sql::compiler {
namespace {

bool ordinaryInitial(unsigned char ch) {
  return (ch >= 'A' && ch <= 'Z') || ch == '@' || ch == '#' || ch == '$';
}

bool ordinaryName(std::string_view name) {
  return !name.empty() && ordinaryInitial(name.front()) &&
         std::all_of(name.begin() + 1, name.end(), [](unsigned char ch) {
           return ordinaryInitial(ch) || (ch >= '0' && ch <= '9') || ch == '_';
         });
}

bool hasNonAscii(std::string_view name) {
  return std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch >= 128; });
}

bool physicalNameValid(const Db2iPhysicalName &name, bool column) {
  const auto &value = name.name;
  const auto codePoints = std::count_if(value.begin(), value.end(), [](unsigned char ch) {
    return (ch & 0xc0) != 0x80;
  });
  if (value.empty() || codePoints > 10) return false;
  if (ordinaryName(value)) return true;
  // Server CCSID determines which non-ASCII letters and byte lengths are legal.
  if (hasNonAscii(value)) return true;
  if (column || !name.delimited || value.size() > 8) return false;
  return std::none_of(value.begin(), value.end(), [](unsigned char ch) {
    return ch <= 0x20 || ch == 0x7f || ch == '*' || ch == '\'' || ch == '"' || ch == '?';
  });
}

bool supportsSystemName(ObjectKind kind) {
  return kind == ObjectKind::Table || kind == ObjectKind::View || kind == ObjectKind::Index;
}

} // namespace

std::optional<ModelStatement> Db2iParser::dialectStatement() {
  if (at("LABEL")) return labelStatement();
  return {};
}

ExprId Db2iParser::specializedValue() {
  if (!at("RRN") || !at("(", 1)) return 0;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::Db2iRelativeRecordNumberExpr, current().range.begin);
  const auto begin = take().range.begin;
  expect("(");
  auto number = makeExpr(ExprKind::Db2iRelativeRecordNumber, {begin, begin}, {}, referencedName(NameCompletionKind::Relation), {});
  expect(")");
  number.origin.end = previous().range.end;
  return node(std::move(number));
}

Db2iPhysicalName Db2iParser::physicalName() {
  const auto part = namePart();
  return {canonicalIdentifier(context_.dialect, part.text, part.quoted),
          part.range, part.quoted};
}

bool Db2iParser::createDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (!supportsSystemName(ddl.object) || !at("FOR") || !at("SYSTEM", 1)) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  expect("FOR");
  expect("SYSTEM");
  expect("NAME");
  auto options = std::make_shared<Db2iObjectOptions>();
  for (std::size_t i = cursor_; i > 0; --i) {
    const auto &tok = tokens_[i - 1];
    if (tok.range.end <= ddl.nameOrigin.end && tok.range.begin >= ddl.nameOrigin.begin) {
      options->logicalNameOrigin = tok.range;
      options->logicalNameQuoted = tok.kind == TokenKind::Identifier;
      break;
    }
  }
  options->systemName = physicalName();
  ddl.db2iObject = std::move(options);
  return false;
}

bool Db2iParser::customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (!at("FOR") || !at("COLUMN", 1)) return false;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  expect("FOR");
  expect("COLUMN");
  column.db2iSystemColumn = std::make_shared<const Db2iPhysicalName>(physicalName());
  column.type = typeSpec();
  return true;
}

bool Db2iParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const bool record = at("RCDFMT");
  if (!record && !at("VOLATILE") && !(at("NOT") && at("VOLATILE", 1))) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  auto options = ddl.db2iObject ? std::make_shared<Db2iObjectOptions>(*ddl.db2iObject)
                              : std::make_shared<Db2iObjectOptions>();
  if (record) {
    if (options->recordFormat) fail("Db2 for i RCDFMT can be specified only once");
    expect("RCDFMT");
    options->recordFormat = physicalName();
  } else {
    if (options->volatileTable) fail("Db2 for i VOLATILE can be specified only once");
    const bool stable = eat("NOT");
    expect("VOLATILE");
    options->volatileTable = !stable;
  }
  ddl.db2iObject = std::move(options);
  return true;
}

bool Db2iParser::allowsCreateOrReplace(ObjectKind kind) const {
  return kind == ObjectKind::Table || kind == ObjectKind::View;
}

void validateDb2iNames(Compilation &c, const ModelDdl &ddl) {
  const auto check = [&](const Db2iPhysicalName &name, const char *role, bool column = false) {
    if (!physicalNameValid(name, column))
      c.report(DiagnosticCode::InvalidQueryShape, name.origin,
               std::string(role) + " must be a valid Db2 for i system identifier of at most 10 bytes");
  };
  if (ddl.db2iObject) {
    const auto &options = *ddl.db2iObject;
    if (options.recordFormat) check(*options.recordFormat, "record format");
    if (options.systemName) {
      check(*options.systemName, "system object name");
      const auto &logical = ddl.name.back();
      const auto origin = options.logicalNameOrigin.end > options.logicalNameOrigin.begin
          ? options.logicalNameOrigin : ddl.nameOrigin;
      if (!hasNonAscii(logical) && physicalNameValid({logical, origin, options.logicalNameQuoted}, false))
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "FOR SYSTEM NAME requires a SQL object name that is not a valid system name");
    }
  }
  std::map<std::string_view, std::size_t, std::less<>> sqlNames;
  for (std::size_t i = 0; i < ddl.definitions.size(); ++i) sqlNames.try_emplace(ddl.definitions[i].name, i);
  std::map<std::string_view, std::size_t, std::less<>> physicalNames;
  const auto columnCount = ddl.definitions.size();
  for (std::size_t i = 0; i < columnCount; ++i) {
    const auto &column = ddl.definitions[i];
    if (!column.db2iSystemColumn) continue;
    check(*column.db2iSystemColumn, "system column name", true);
    const auto &systemName = *column.db2iSystemColumn;
    const auto logicalCollision = sqlNames.find(systemName.name);
    if ((logicalCollision != sqlNames.end() && logicalCollision->second != i) ||
        !physicalNames.try_emplace(systemName.name, i).second)
      c.report(DiagnosticCode::DuplicateAlias, systemName.origin,
               "Db2 for i system column name is already in use: " + systemName.name);
  }
  for (const auto &action : ddl.actions)
    if (action.column && action.column->db2iSystemColumn)
      check(*action.column->db2iSystemColumn, "system column name", true);
}

} // namespace quesail::sql::compiler
