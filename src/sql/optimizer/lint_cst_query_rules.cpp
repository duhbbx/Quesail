// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/lint_cst_query_rules.hpp"
#include "quesail/sql/cst/cst_query.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <cctype>
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {
namespace {

bool hasChildOfKind(cst::SyntaxRef node, cst::SyntaxKind kind) {
  for (const auto ch : node.children()) {
    if (ch && ch.kind() == kind) return true;
  }
  return false;
}

bool containsWildcardStar(std::string_view text) {
  return text.find('*') != std::string_view::npos;
}

} // namespace

std::vector<compiler::Diagnostic> runCstQueryLintRules(
    const cst::GreenNode &root,
    std::string_view source) {
  std::vector<compiler::Diagnostic> out;
  const cst::SyntaxRef rootRef = cst::SyntaxRef::root(&root, source);
  if (!rootRef) return out;

  // 1. V16_CSTQ_SYNTAX_RECOVERY: parser-synthesized missing tokens.
  {
    cst::CstQuery q;
    if (cst::compileCstQuery("(Missing) @missing", q)) {
      const auto matches = cst::runCstQuery(q, rootRef, 64);
      for (const auto &m : matches) {
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::ExpectedToken;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_CSTQ_SYNTAX_RECOVERY";
        d.range = compiler::SourceRange{m.byteBegin, m.byteEnd};
        d.message = "Parser inserted a missing token during resilient syntax recovery.";
        out.push_back(std::move(d));
      }
    }
  }

  // 2. V16_CSTQ_SELECT_STAR: SELECT * detected declaratively on SelectClause.
  {
    cst::CstQuery q;
    if (cst::compileCstQuery("(SelectClause) @sel", q)) {
      const auto matches = cst::runCstQuery(q, rootRef, 128);
      for (const auto &m : matches) {
        const auto *cap = m.findCapture("sel");
        if (!cap || !(*cap)) continue;
        const std::string_view txt = source.substr(cap->offset(), cap->widthBytes());
        if (containsWildcardStar(txt)) {
          const std::size_t starPos = txt.find('*');
          bool insideCount = false;
          if (starPos != std::string_view::npos) {
            std::size_t b = starPos;
            while (b > 0 && std::isspace(static_cast<unsigned char>(txt[b - 1])) != 0) --b;
            if (b > 0 && txt[b - 1] == '(') insideCount = true;
          }
          if (!insideCount) {
            compiler::Diagnostic d;
            d.code = compiler::DiagnosticCode::InvalidQueryShape;
            d.severity = compiler::DiagnosticSeverity::Info;
            d.ruleId = "V16_CSTQ_SELECT_STAR";
            d.range = compiler::SourceRange{m.byteBegin, m.byteEnd};
            d.message = "Avoid SELECT * in production queries; enumerate explicit columns.";
            out.push_back(std::move(d));
          }
        }
      }
    }
  }

  // 3. V16_CSTQ_DELETE_NO_WHERE: Statement with DeleteClause lacking WhereClause.
  {
    cst::CstQuery q;
    if (cst::compileCstQuery("(Statement) @stmt", q)) {
      const auto matches = cst::runCstQuery(q, rootRef, 128);
      for (const auto &m : matches) {
        const auto *cap = m.findCapture("stmt");
        if (!cap || !(*cap)) continue;
        if (hasChildOfKind(*cap, cst::SyntaxKind::DeleteClause) &&
            !hasChildOfKind(*cap, cst::SyntaxKind::WhereClause)) {
          compiler::Diagnostic d;
          d.code = compiler::DiagnosticCode::InvalidQueryShape;
          d.severity = compiler::DiagnosticSeverity::Warning;
          d.ruleId = "V16_CSTQ_DELETE_NO_WHERE";
          d.range = compiler::SourceRange{m.byteBegin, m.byteEnd};
          d.message = "DELETE statement has no WHERE clause and will remove all rows.";
          out.push_back(std::move(d));
        }
      }
    }
  }

  return out;
}

} // namespace quesail::sql::optimizer
