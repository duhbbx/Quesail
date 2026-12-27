#include "parser.hpp"

namespace quesail::sql::compiler {
ModelStatement Parser::oracleMultiInsert() {
  CstSpanGuard multiGuard(*this, cst::SyntaxKind::MultiInsertStatement, previous().range.begin);
  ModelStatement result;
  result.kind = StatementKind::MultiInsert;
  auto insert = std::make_shared<ModelOracleMultiInsert>();
  insert->first = eat("FIRST");
  const bool all = !insert->first && eat("ALL");
  std::size_t targets = 0;
  const auto completion = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  const auto destinations = [&](auto &branch) {
    do {
      checkStop(context_);
      if (++targets > context_.options.limits.columnsPerQuery)
        fail("multi-table INSERT target count exceeds the table limit", DiagnosticCode::ResourceLimit);
      auto &target = branch.targets.emplace_back();
      target.origin.begin = current().range.begin;
      expect("INTO");
      const auto rawTable = referencedName(NameCompletionKind::Relation);
      target.table = canon(rawTable);
      target.tableOrigin = {rawTable.front().range.begin, rawTable.back().range.end};
      if (cstRecorder_ && target.tableOrigin.end > target.tableOrigin.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.tableOrigin);
      if (target.table.size() > 2)
        fail("Oracle multi-table INSERT targets accept one schema qualifier");
      if (eat("(")) {
        CstSpanGuard colListGuard(*this, cst::SyntaxKind::InsertColumnList, previous().range.begin);
        do {
          if (target.columns.size() >= context_.options.limits.columnsPerQuery)
            fail("multi-table INSERT column count exceeds the column limit", DiagnosticCode::ResourceLimit);
          if (completion()) {
            nameCompletionProbe_->kind = NameCompletionKind::TableColumn;
            for (const auto &part : target.table)
              nameCompletionProbe_->columnTable.push_back(part);
          }
          const auto column = namePart();
          target.columns.push_back(canon(column));
          target.columnOrigins.push_back(column.range);
        } while (eat(","));
        expect(")");
      }
      if (eat("VALUES")) {
        CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, previous().range.begin);
        {
          CstSpanGuard rowGuard(*this, cst::SyntaxKind::ParenthesizedGroup, current().range.begin);
          expect("(");
          do {
            if (target.values.size() >= context_.options.limits.columnsPerQuery)
              fail("multi-table INSERT value count exceeds the column limit", DiagnosticCode::ResourceLimit);
            const auto value = expression();
            requireScalar(value);
            if (astExpr(value).kind == ExprKind::Default)
              fail("multi-table INSERT VALUES cannot contain DEFAULT");
            target.values.push_back(value);
          } while (eat(","));
          expect(")");
        }
        if (!target.columns.empty() && target.columns.size() != target.values.size())
          fail("multi-table INSERT column count must match its VALUES list",
               DiagnosticCode::InvalidQueryShape);
      }
      if (at("LOG"))
        fail("Oracle INSERT error logging needs a dedicated destination model",
             DiagnosticCode::UnsupportedSyntax);
      target.origin.end = previous().range.end;
      if (cstRecorder_ && target.origin.end > target.origin.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::InsertClause, target.origin);
    } while (at("INTO"));
  };
  if (at("WHEN")) {
    do {
      if (insert->branches.size() >= 127)
        fail("Oracle multi-table INSERT accepts at most 127 WHEN clauses", DiagnosticCode::InvalidQueryShape);
      auto &branch = insert->branches.emplace_back();
      branch.origin.begin = take().range.begin;
      CstSpanGuard whenGuard(*this, cst::SyntaxKind::WhenClause, branch.origin.begin);
      branch.condition = expression();
      requireScalar(branch.condition);
      expect("THEN");
      destinations(branch);
      branch.origin.end = previous().range.end;
    } while (at("WHEN"));
    if (eat("ELSE")) {
      auto &branch = insert->branches.emplace_back();
      branch.origin.begin = previous().range.begin;
      CstSpanGuard elseGuard(*this, cst::SyntaxKind::ElseClause, branch.origin.begin);
      branch.fallback = true;
      destinations(branch);
      branch.origin.end = previous().range.end;
    }
  } else {
    if (!all) fail("INSERT FIRST requires a WHEN branch");
    auto &branch = insert->branches.emplace_back();
    branch.origin.begin = current().range.begin;
    destinations(branch);
    branch.origin.end = previous().range.end;
  }
  if (completion()) {
    nameCompletionProbe_->keywords = {"SELECT", "WITH", "INTO"};
    if (insert->branches.front().condition && !insert->branches.back().fallback)
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"WHEN", "ELSE"});
  }
  if (!queryAhead() && !at("WITH"))
    fail("multi-table INSERT requires a source SELECT");
  auto query = statement();
  if (query.kind != StatementKind::Select || query.target)
    fail("multi-table INSERT requires a row-producing SELECT", DiagnosticCode::InvalidQueryShape);
  result.source = astAddQuery(std::move(query));
  result.mutExt().oracleMultiInsert = std::move(insert);
  return result;
}
}
