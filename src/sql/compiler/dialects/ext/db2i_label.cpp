#include "db2i.hpp"
#include "frontends/frontends_other.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace quesail::sql::compiler {

ModelStatement Db2iParser::labelStatement() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::CommentStatement, current().range.begin);
  auto label = std::make_shared<ModelDb2iLabel>();
  label->origin.begin = current().range.begin;
  expect("LABEL");
  expect("ON");
  const auto text = [&](BasicDb2iLabelEntry<std::string> &entry, bool column) {
    entry.style = column ? (eat("TEXT") ? Db2iLabelStyle::ColumnText : Db2iLabelStyle::ColumnHeading)
                         : Db2iLabelStyle::ObjectText;
    expect("IS");
    if (current().kind != TokenKind::String) fail("Db2 for i LABEL requires a character string literal");
    auto literal = take();
    entry.text = std::move(literal.value);
    entry.textOrigin = literal.range;
  };
  QualifiedName rawTable;
  if (eat("TABLE")) {
    rawTable = referencedName(NameCompletionKind::Relation);
    text(label->entries.emplace_back(), false);
  } else if (eat("COLUMN")) {
    rawTable = referencedName(NameCompletionKind::Relation);
    if (rawTable.size() < 2) fail("LABEL ON COLUMN requires a table-qualified column name");
    auto &entry = label->entries.emplace_back();
    entry.column = canon(rawTable.back());
    entry.columnOrigin = rawTable.back().range;
    rawTable.pop_back();
    text(entry, true);
  } else {
    rawTable = referencedName(NameCompletionKind::Relation);
    expect("(");
    do {
      syntaxNode();
      auto &entry = label->entries.emplace_back();
      const auto col = namePart();
      entry.column = canon(col);
      entry.columnOrigin = col.range;
      text(entry, true);
    } while (eat(","));
    expect(")");
  }
  if (rawTable.size() > 3) fail("Db2 for i LABEL table names accept at most server.library.table");
  if (current().kind != TokenKind::End && !at(";")) fail("unexpected clause in Db2 for i LABEL");
  label->origin.end = previous().range.end;
  label->tableOrigin = {rawTable.front().range.begin, rawTable.back().range.end};
  label->table = canon(rawTable);
  ModelStatement statement;
  statement.kind = StatementKind::Comment;
  statement.mutExt().db2iLabel = std::move(label);
  return statement;
}

std::shared_ptr<const ModelDb2iLabel> lowerDb2iLabel(Compilation &c, const ModelDb2iLabel &syntax,
    const NameResolutionContext &names, const CatalogSnapshot *catalog) {
  auto label = std::make_shared<ModelDb2iLabel>(syntax);

  std::optional<TableDefinition> table;
  if (catalog) {
    table = catalog->findTable(names, label->table);
    if (!table && catalog->tableLookupComplete(names, label->table))
      c.report(DiagnosticCode::UnknownTable, label->tableOrigin, "Db2 for i LABEL target table or view was not found");
    else if (table && table->sessionTemporary)
      c.report(DiagnosticCode::InvalidQueryShape, label->tableOrigin,
               "Db2 for i LABEL cannot target a declared temporary table");
  }
  std::unordered_map<std::string_view, std::string_view> columnNames;
  if (table) {
    columnNames.reserve(table->columns.size());
    for (const auto &column : table->columns) {
      columnNames.emplace(column.name, column.name);
      if (column.db2iSystemColumn) columnNames.emplace(column.db2iSystemColumn->name, column.name);
    }
  }
  std::set<std::pair<std::string, Db2iLabelStyle>> used;
  for (auto &entry : label->entries) {
    checkStop(c);
    const auto maxBytes = entry.style == Db2iLabelStyle::ColumnHeading ? 60 : 50;
    const auto characters = std::count_if(entry.text.begin(), entry.text.end(), [](unsigned char ch) {
      return (ch & 0xc0) != 0x80;
    });
    if (characters > maxBytes)
      c.report(DiagnosticCode::InvalidQueryShape, entry.textOrigin,
               "Db2 for i label exceeds the " + std::to_string(maxBytes) + "-byte limit");
    if (!entry.column) continue;
    if (table) {
      const auto field = columnNames.find(*entry.column);
      if (field != columnNames.end())
        entry.resolvedColumn = std::string(field->second);
      else if (table->complete)
        c.report(DiagnosticCode::UnknownColumn, entry.columnOrigin, "Db2 for i LABEL column was not found: " + *entry.column);
    }
    if (!used.emplace(entry.resolvedColumn.value_or(*entry.column), entry.style).second)
      c.report(DiagnosticCode::DuplicateAlias, entry.columnOrigin,
               "Db2 for i column label is repeated: " + *entry.column);
  }
  return label;
}

} // namespace quesail::sql::compiler
