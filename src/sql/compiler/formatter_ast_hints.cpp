// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/formatter_ast_hints.hpp"
#include <algorithm>
#include <cctype>
#include <string>

namespace quesail::sql::compiler {
namespace {

std::string upperCopy(std::string_view text) {
  std::string out(text);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

} // namespace

FormatterAstHints collectFormatterAstHints(const Compilation &comp,
                                           const FormatterHintFlags &flags) {
  FormatterAstHints hints;

  for (const auto &query : comp.model.queries) {
    for (std::size_t id = 1; id < query.expressions.size(); ++id) {
      const auto &expr = query.expressions[id];

      if (flags.sqlServerJson) {
        if (const auto *ss = expr.sqlServer(); ss && ss->jsonClause) {
          hints.sqlServerJsonClauseOrigins.push_back(ss->jsonClause->origin);
        }
      }

      if (flags.oracleReturning && expr.kind == ModelExprKind::OracleReturningColumn) {
        hints.oracleReturningKeywordRanges.push_back(
            {expr.origin.begin, expr.origin.begin + expr.value.size()});
      }

      if (expr.kind == ModelExprKind::TypedLiteral && expr.castType &&
          expr.castType->name.size() == 1) {
        const auto spelling = upperCopy(expr.castType->name[0]);
        const bool quoted = !expr.castType->nameQuoted.empty() && expr.castType->nameQuoted[0];
        if (!quoted &&
            (spelling == "DATE" || spelling == "TIME" || spelling == "TIMESTAMP" ||
             spelling == "INTERVAL" ||
             (flags.damengDatetimeTypedLiteral && spelling == "DATETIME"))) {
          const auto off = expr.castType->origin.end ? expr.castType->origin.begin : expr.origin.begin;
          hints.typedLiteralEraseOffsets.push_back(off);
        }
      }

      if (flags.isDorisGrammar) {
        if (expr.castType &&
            (expr.kind == ModelExprKind::Cast || expr.kind == ModelExprKind::Convert)) {
          const auto &type = *expr.castType;
          if (flags.isOlapExtension && (type.structured || type.arrayDimensions)) {
            hints.dorisCollectionTypeRanges.push_back(type.origin);
          } else if (!type.arguments.empty() && type.arguments.size() <= 2 &&
                     std::none_of(type.arguments.begin(), type.arguments.end(),
                                  [](const TypeArgument &argument) {
                                    return argument.kind == TokenKind::String;
                                  })) {
            hints.dorisInlineTypeRanges.push_back(type.origin);
          }
          hints.dorisCastHeadOffsets.push_back(expr.origin.begin);
        }
        if (expr.kind == ModelExprKind::ArrayConstructor && expr.value == "[]") {
          hints.dorisArrayLiteralOffsets.push_back(expr.origin.begin);
        }
      }

      if (flags.isDuckDb) {
        if (const auto *dd = expr.duckDb(); dd && dd->columns && dd->columns->wildcard) {
          const auto &projection = *dd->columns->wildcard;
          for (const auto origin : {projection.exclusionKeyword,
                                    projection.replacementKeyword,
                                    projection.renameKeyword}) {
            if (origin.end) {
              hints.duckDbWildcardModifierOffsets.push_back(origin.begin);
            }
          }
        }
      }

      if (flags.isMySqlFamily) {
        if (const auto *ms = expr.mysql()) {
          if (ms->literalIntroducer == "N") {
            hints.mysqlLiteralIntroducerOffsets.push_back(expr.origin.begin);
          }
          if (ms->groupConcat && ms->groupConcat->separatorKeyword.end) {
            hints.mysqlGroupConcatSepOffsets.push_back(
                ms->groupConcat->separatorKeyword.begin);
          }
        }
      }

      if (flags.isMySqlPlain) {
        if (const auto *ms = expr.mysql(); ms && ms->jsonValue &&
            upperCopy(ms->jsonValue->pathIntroducer) == "N" &&
            expr.operands.size() > 1 && expr.operands[1] < query.expressions.size()) {
          hints.mysqlJsonPathIntroducerOffsets.push_back(
              query.expressions[expr.operands[1]].origin.begin);
        }
      }

      if (flags.isJsonMembership && expr.kind == ModelExprKind::Binary &&
          expr.value == "MEMBER OF" && expr.operands.size() >= 2 &&
          expr.operands.front() < query.expressions.size() &&
          expr.operands.back() < query.expressions.size()) {
        hints.memberOfKeywordSpans.push_back(
            {query.expressions[expr.operands.front()].origin.end,
             query.expressions[expr.operands.back()].origin.begin});
      }

      if (flags.isOracle) {
        if (const auto *orac = expr.oracle(); orac && orac->listAgg &&
            orac->listAgg->overflow != ListAggOverflow::Default) {
          hints.oracleListAggOverflowRanges.push_back(orac->listAgg->overflowRange);
        }
      }

      if (flags.checkWindowDb2Trim) {
        if (expr.kind == ModelExprKind::Window && expr.extra() &&
            expr.extra()->windowValuePosition) {
          hints.windowPositionFromOffsets.push_back(
              expr.extra()->windowValuePosition->origin.begin);
        }
        if (expr.kind == ModelExprKind::Db2SpecialRegister &&
            expr.value == "CURRENT LOCK TIMEOUT") {
          hints.db2CurrentLockTimeoutRanges.push_back(expr.origin);
        }
        if (expr.kind == ModelExprKind::SqlTrim) {
          hints.sqlTrimRanges.push_back(expr.origin);
        }
      }
    }
  }

  return hints;
}

void forEachModelQuery(const Compilation &comp,
                       const std::function<void(const ModelStatement &)> &fn) {
  for (const auto &query : comp.model.queries) {
    fn(query);
  }
}

std::optional<SourceRange> modelQueryRange(const Compilation &comp, QueryId id) {
  if (id == 0 || id > comp.model.queries.size()) return std::nullopt;
  return comp.model.queries[id - 1].origin;
}

} // namespace quesail::sql::compiler
