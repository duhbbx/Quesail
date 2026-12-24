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
  const auto &ast = comp.ast;
  const ExprId total = ast.size();

  for (ExprId id = 1; id <= total; ++id) {
    const auto &expr = ast.expression(id);

    if (flags.sqlServerJson && expr.sqlServerJsonClause) {
      hints.sqlServerJsonClauseOrigins.push_back(expr.sqlServerJsonClause->origin);
    }

    if (flags.oracleReturning && expr.kind == ExprKind::OracleReturningColumn) {
      hints.oracleReturningKeywordRanges.push_back(
          {expr.range.begin, expr.range.begin + expr.value.size()});
    }

    if (expr.kind == ExprKind::TypedLiteral && expr.castType &&
        expr.castType->name.size() == 1) {
      const auto &part = expr.castType->name[0];
      const auto spelling = upperCopy(ast.identifier(part.identifier));
      if (!part.quoted &&
          (spelling == "DATE" || spelling == "TIME" || spelling == "TIMESTAMP" ||
           spelling == "INTERVAL" ||
           (flags.damengDatetimeTypedLiteral && spelling == "DATETIME"))) {
        hints.typedLiteralEraseOffsets.push_back(part.range.begin);
      }
    }

    if (flags.isDorisGrammar) {
      if (expr.castType &&
          (expr.kind == ExprKind::Cast || expr.kind == ExprKind::Convert)) {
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
        hints.dorisCastHeadOffsets.push_back(expr.range.begin);
      }
      if (expr.kind == ExprKind::ArrayConstructor && expr.value == "[]") {
        hints.dorisArrayLiteralOffsets.push_back(expr.range.begin);
      }
    }

    if (flags.isDuckDb && expr.duckDbColumns && expr.duckDbColumns->wildcard) {
      const auto &projection = *expr.duckDbColumns->wildcard;
      for (const auto origin : {projection.exclusionKeyword,
                                projection.replacementKeyword,
                                projection.renameKeyword}) {
        if (origin.end) {
          hints.duckDbWildcardModifierOffsets.push_back(origin.begin);
        }
      }
    }

    if (flags.isMySqlFamily) {
      if (expr.mySqlLiteralIntroducer == "N") {
        hints.mysqlLiteralIntroducerOffsets.push_back(expr.range.begin);
      }
      if (expr.mysqlGroupConcat && expr.mysqlGroupConcat->separatorKeyword.end) {
        hints.mysqlGroupConcatSepOffsets.push_back(
            expr.mysqlGroupConcat->separatorKeyword.begin);
      }
    }

    if (flags.isMySqlPlain && expr.mySqlJsonValue &&
        upperCopy(expr.mySqlJsonValue->pathIntroducer) == "N" &&
        expr.operands.size() > 1) {
      hints.mysqlJsonPathIntroducerOffsets.push_back(
          ast.expression(expr.operands[1]).range.begin);
    }

    if (flags.isJsonMembership && expr.kind == ExprKind::Binary &&
        expr.value == "MEMBER OF" && expr.operands.size() >= 2) {
      hints.memberOfKeywordSpans.push_back(
          {ast.expression(expr.operands.front()).range.end,
           ast.expression(expr.operands.back()).range.begin});
    }

    if (flags.isOracle && expr.oracleListAgg &&
        expr.oracleListAgg->overflow != ListAggOverflow::Default) {
      hints.oracleListAggOverflowRanges.push_back(expr.oracleListAgg->overflowRange);
    }

    if (flags.checkWindowDb2Trim) {
      if (expr.kind == ExprKind::Window && expr.windowValuePosition) {
        hints.windowPositionFromOffsets.push_back(
            expr.windowValuePosition->origin.begin);
      }
      if (expr.kind == ExprKind::Db2SpecialRegister &&
          expr.value == "CURRENT LOCK TIMEOUT") {
        hints.db2CurrentLockTimeoutRanges.push_back(expr.range);
      }
      if (expr.kind == ExprKind::SqlTrim) {
        hints.sqlTrimRanges.push_back(expr.range);
      }
    }
  }

  return hints;
}

void forEachAstQuery(const Compilation &comp,
                     const std::function<void(const SelectStatement &)> &fn) {
  for (QueryId id = 1; id <= comp.ast.queryCount(); ++id) {
    fn(comp.ast.query(id));
  }
}

std::optional<SourceRange> astQueryRange(const Compilation &comp, QueryId id) {
  if (id == 0 || id > comp.ast.queryCount()) return std::nullopt;
  return comp.ast.query(id).range;
}

} // namespace quesail::sql::compiler
