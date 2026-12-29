// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler::detail {

/**
 * Internal non-recursive trait builders used exclusively to materialize
 * BuiltinDialectManifest entries and (Dialect, SqlExtension) / plugin overlays.
 *
 * INVARIANT: None of these functions may call builtinDialectManifest(...) or
 * any public dialect*Traits(...) / lexerDialectTraits(...) /
 * syntaxDialectTraits(...) accessor, nor dialectSpecFor(...).
 */

// Spec-parameterized builders (used for base entries, extension overlays, and
// runtime plugin overlays without recursion).
DialectTypeTraits computeTypeTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectConversionTraits computeConversionTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectParserTraits computeParserTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectLexerTraits computeLexerTraits(DialectProfile profile) noexcept;
DialectParserSyntaxTraits computeSyntaxTraits(DialectProfile profile) noexcept;
DialectRoutineTraits computeRoutineTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectTransactionTraits computeTransactionTraits(DialectProfile profile) noexcept;
DialectTemporalTraits computeTemporalTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectScriptTraits computeScriptTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectSemanticTraits computeSemanticTraitsFromSpec(const DialectSpec &spec) noexcept;
DialectPrinterTraits computePrinterTraits(DialectProfile profile) noexcept;

// Built-in base Dialect builders (SqlExtension::None, built-in DialectSpec).
inline DialectTypeTraits computeBaseTypeTraits(Dialect dialect) {
  return computeTypeTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectConversionTraits computeBaseConversionTraits(Dialect dialect) {
  return computeConversionTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectParserTraits computeBaseParserTraits(Dialect dialect) {
  return computeParserTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectLexerTraits computeBaseLexerTraits(Dialect dialect) noexcept {
  return computeLexerTraits(DialectProfile{dialect, SqlExtension::None});
}

inline DialectParserSyntaxTraits computeBaseSyntaxTraits(Dialect dialect) noexcept {
  return computeSyntaxTraits(DialectProfile{dialect, SqlExtension::None});
}

inline DialectRoutineTraits computeBaseRoutineTraits(Dialect dialect) {
  return computeRoutineTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectTransactionTraits computeBaseTransactionTraits(Dialect dialect) noexcept {
  return computeTransactionTraits(DialectProfile{dialect, SqlExtension::None});
}

inline DialectTemporalTraits computeBaseTemporalTraits(Dialect dialect) {
  return computeTemporalTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectScriptTraits computeBaseScriptTraits(Dialect dialect) {
  return computeScriptTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectSemanticTraits computeBaseSemanticTraits(Dialect dialect) {
  return computeSemanticTraitsFromSpec(
      buildBuiltinDialectSpec(DialectProfile{dialect, SqlExtension::None}));
}

inline DialectPrinterTraits computeBasePrinterTraits(Dialect dialect) noexcept {
  return computePrinterTraits(DialectProfile{dialect, SqlExtension::None});
}

} // namespace quesail::sql::compiler::detail
