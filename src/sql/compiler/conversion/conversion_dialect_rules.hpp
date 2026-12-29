#pragma once

#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler::conversion_detail {

bool rewriteJoinedDeleteViaSpec(ModelStatement &query, Dialect source, Dialect target,
                                const LanguageOptions &targetLanguage,
                                const ConversionChanges &change);

std::optional<std::string> convertSequenceViaSpec(ModelProgram &model, ModelStatement &query,
                                                  ModelDdl &ddl, Dialect source, Dialect target,
                                                  const LanguageOptions &targetLanguage,
                                                  const ConversionChanges &change,
                                                  bool portable = false);

void mapTypeViaSpec(BasicTypeSpec<std::vector<std::string>> &type, Dialect source, Dialect target,
                    std::vector<Diagnostic> &errors);

void convertCastViaSpec(ModelProgram &program, ModelStatement &q, ModelExpression &e,
                        Dialect source, Dialect target, std::vector<Diagnostic> &errors);

bool defaultNullsFirst(Dialect dialect, bool descending) noexcept;
bool targetSupportsExplicitNullOrdering(Dialect target) noexcept;
bool targetSupportsGroupingSetsForConversion(Dialect target) noexcept;
bool targetSupportsWindowExclusion(Dialect target) noexcept;
bool castHasNoProvedCrossProductMapping(Dialect source, Dialect target) noexcept;
bool supportsSequenceConversion(Dialect dialect) noexcept;
std::string_view sequenceNoCacheLabel(Dialect dialect) noexcept;

} // namespace quesail::sql::compiler::conversion_detail
