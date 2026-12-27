// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/conversion_verifier.hpp"
#include <string>

namespace quesail::sql::optimizer {

VerifiedConversionResult convertAndVerifySql(
    compiler::Dialect source,
    compiler::Dialect target,
    std::string text,
    compiler::ConversionOptions convOptions,
    EquivalenceOptions eqOptions) {
  VerifiedConversionResult out;
  out.conversion = compiler::convertSql(source, target, text, convOptions);
  if (eqOptions.sourceOptions.extension == compiler::SqlExtension::None) {
    eqOptions.sourceOptions = convOptions.language;
  }
  if (eqOptions.targetOptions.extension == compiler::SqlExtension::None) {
    eqOptions.targetOptions = convOptions.targetLanguage.value_or(convOptions.language);
  }
  if (eqOptions.names.schema.empty() && !convOptions.names.schema.empty()) {
    eqOptions.names = convOptions.names;
  }

  for (auto &outcome : out.conversion.statementOutcomes) {
    if (outcome.sql.empty() || outcome.origin.end <= outcome.origin.begin ||
        outcome.origin.end > text.size()) {
      EquivalenceVerdict skipped;
      skipped.status = EquivalenceStatus::Unsupported;
      out.statementVerdicts.push_back(std::move(skipped));
      ++out.verifiedSkipped;
      continue;
    }
    const std::string_view srcSlice(text.data() + outcome.origin.begin,
                                    outcome.origin.end - outcome.origin.begin);
    auto verdict = verifySqlEquivalence(
        source, srcSlice, target, outcome.sql, convOptions.catalog, eqOptions);
    if (verdict.status == EquivalenceStatus::Equivalent) {
      ++out.verifiedEquivalent;
    } else if (verdict.status == EquivalenceStatus::NotEquivalent) {
      ++out.verifiedNotEquivalent;
      if (outcome.disposition == compiler::ConversionDisposition::Equivalent) {
        outcome.disposition = compiler::ConversionDisposition::Degraded;
        if (out.conversion.equivalentStatements > 0) --out.conversion.equivalentStatements;
        ++out.conversion.degradedStatements;
      }
      std::string reason = verdict.counterexample ? verdict.counterexample->reason
                                                  : std::string("witness mismatch");
      out.conversion.notes.push_back(
          "Statement " + std::to_string(outcome.statement) +
          " equivalence check detected difference: " + reason);
    } else {
      ++out.verifiedSkipped;
    }
    out.statementVerdicts.push_back(std::move(verdict));
  }
  return out;
}

} // namespace quesail::sql::optimizer
