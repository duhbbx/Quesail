// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_capability_traits.hpp"
#include "dialect_kind.hpp"
#include "dialect_manifest.hpp"
#include "dialect_printer_traits.hpp"
#include "dialect_routine_traits.hpp"
#include "dialect_script_traits.hpp"
#include "dialect_semantic_traits.hpp"
#include "dialect_spec.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

/**
 * Coarse architectural inheritance family used to seed built-in and derived
 * dialect manifests with sensible lexical, quoting, and trait defaults.
 */
enum class DialectFamilyBase : std::uint8_t {
  AnsiSql,
  MySqlFamily,
  PostgresFamily,
  OracleFamily,
  TsqlFamily,
  SqliteFamily,
  OlapFamily,
  StreamingCqlFamily,
  LegacyEnterpriseFamily,
};

const char *dialectFamilyBaseName(DialectFamilyBase family) noexcept;

/**
 * Unified snapshot of the orthogonal frontend/backend capability trait structs
 * exposed for a dialect profile.
 */
struct DialectCapabilityTraits {
  DialectTypeTraits type{};
  DialectConversionTraits conversion{};
  DialectParserTraits parser{};
  DialectLexerTraits lexer{};
  DialectParserSyntaxTraits syntax{};
  DialectRoutineTraits routine{};
  DialectTransactionTraits transaction{};
  DialectTemporalTraits temporal{};
};

/**
 * Single declarative manifest describing a built-in (or family-derived) SQL
 * dialect across identity, lexical rules, orthogonal trait snapshots, and
 * extension hooks.
 */
struct BuiltinDialectManifest {
  // Identity
  Dialect dialect = Dialect::PostgreSQL;
  std::string_view id;
  std::string_view displayName;
  DialectFamilyBase family = DialectFamilyBase::AnsiSql;
  std::string_view completionPackKey;

  // Lexical / quote profile
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  bool dollarQuoting = false;
  bool nestedComments = false;
  bool hashComments = false;
  bool backslashEscapes = false;

  // Unified trait snapshots
  DialectCapabilityTraits capabilities{};
  DialectPrinterTraits printer{};
  DialectScriptTraits script{};
  DialectSemanticTraits semantic{};

  // Optional explicit capability overrides forwarded to DialectManifest
  DialectManifestCapabilityOverrides capabilityOverrides{};

  // Extension points
  std::vector<std::string> extraKeywords;
  std::vector<std::pair<std::string, std::string>> typeAliases;
  std::vector<std::pair<std::string, std::string>> scalarFunctionRewrites;
};

/**
 * Sparse override delta layered on top of a base BuiltinDialectManifest via
 * applyManifestDelta(...).
 */
struct BuiltinDialectDelta {
  std::optional<Dialect> dialect;
  std::optional<std::string_view> id;
  std::optional<std::string_view> displayName;
  std::optional<DialectFamilyBase> family;
  std::optional<std::string_view> completionPackKey;

  std::optional<IdentifierQuoteStyle> quoteStyle;
  std::optional<bool> dollarQuoting;
  std::optional<bool> nestedComments;
  std::optional<bool> hashComments;
  std::optional<bool> backslashEscapes;

  std::optional<DialectCapabilityTraits> capabilities;
  std::optional<DialectPrinterTraits> printer;
  std::optional<DialectScriptTraits> script;
  std::optional<DialectSemanticTraits> semantic;

  std::optional<bool> supportsCtes;
  std::optional<bool> supportsWindowFunctions;
  std::optional<bool> supportsReturning;
  std::optional<bool> supportsGroupingSets;
  std::optional<bool> supportsLateral;

  std::optional<std::vector<std::string>> extraKeywords;
  std::optional<std::vector<std::pair<std::string, std::string>>> typeAliases;
  std::optional<std::vector<std::pair<std::string, std::string>>> scalarFunctionRewrites;
};

/**
 * Returns the baseline BuiltinDialectManifest for a given inheritance family.
 */
BuiltinDialectManifest familyBaseDefaults(DialectFamilyBase family);

/**
 * Applies a sparse delta onto a copy of base and returns the resulting manifest.
 */
BuiltinDialectManifest applyManifestDelta(BuiltinDialectManifest base,
                                          const BuiltinDialectDelta &delta);

/**
 * Returns the canonical built-in manifest for any Dialect enum value.
 */
const BuiltinDialectManifest &builtinDialectManifest(Dialect dialect);

/**
 * Returns the canonical manifest for a (Dialect, SqlExtension) profile.
 * When profile.extension == SqlExtension::None and no runtime plugin overrides
 * the profile, returns an O(1) reference into the immutable built-in table.
 * Otherwise returns a stable reference into a lazily materialized, thread-safe
 * overlay cache.
 */
const BuiltinDialectManifest &builtinDialectManifest(DialectProfile profile);

/**
 * Returns all canonical built-in manifests in Dialect enum order
 * (size == static_cast<std::size_t>(Dialect::Count)).
 */
const std::vector<BuiltinDialectManifest> &allBuiltinDialectManifests();

/**
 * Case-insensitive lookup across both built-in manifests and derived manifests
 * registered via registerDerivedDialectManifest(...).
 */
const BuiltinDialectManifest *findBuiltinDialectManifest(std::string_view id);

/**
 * Converts a BuiltinDialectManifest into the external DialectManifest format
 * suitable for dialectManifestToPlugin(...).
 */
DialectManifest toExternalDialectManifest(const BuiltinDialectManifest &manifest);

/**
 * One-step registration of a derived dialect manifest into both the manifest
 * registry and DialectRegistry::instance() via dialectManifestToPlugin(...).
 * String views for id/displayName/completionPackKey are interned internally
 * so callers may pass temporary strings safely.
 */
bool registerDerivedDialectManifest(BuiltinDialectManifest manifest,
                                    std::string *errorOut = nullptr);

/**
 * Removes a previously registered derived dialect manifest and its plugin.
 */
bool unregisterDerivedDialectManifest(std::string_view id);

struct ManifestAuditMismatch {
  Dialect dialect = Dialect::PostgreSQL;
  std::string dimension;
  std::string expected;
  std::string actual;
};

/**
 * Audits every built-in Dialect manifest against the authoritative spec,
 * lexical flags, and orthogonal trait functions. Returns an empty vector when
 * all built-in manifests are 100% consistent with zero drift.
 */
std::vector<ManifestAuditMismatch> auditBuiltinManifestConsistency();

} // namespace quesail::sql::compiler
