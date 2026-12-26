// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_kind.hpp"
#include "dialect_registry.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

inline constexpr std::size_t kDialectManifestMaxBytes = 256u * 1024u;
inline constexpr int kDialectManifestMaxNestingDepth = 32;

struct DialectManifestFunction {
  std::string name;
  std::string signature;
  std::string returnType;
  std::string doc;
};

struct DialectManifestCapabilityOverrides {
  std::optional<bool> supportsCtes;
  std::optional<bool> supportsWindowFunctions;
  std::optional<bool> supportsReturning;
  std::optional<bool> supportsGroupingSets;
  std::optional<bool> supportsLateral;
};

struct DialectManifest {
  std::string id;
  std::string displayName;
  std::string baseDialect;
  std::string extension;
  DialectProfile baseProfile{Dialect::PostgreSQL, SqlExtension::None};
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  bool dollarQuoting = false;
  bool nestedComments = false;
  bool hashComments = false;
  std::vector<std::string> keywords;
  std::vector<DialectManifestFunction> builtinFunctions;
  std::vector<std::pair<std::string, std::string>> typeAliases;
  std::vector<std::pair<std::string, std::string>> scalarFunctionRewrites;
  DialectManifestCapabilityOverrides capabilityOverrides;
};

/**
 * Strictly parses a JSON dialect manifest (max 256 KB, max nesting depth 32).
 * Returns true on success; otherwise populates errorOut if non-null.
 */
bool parseDialectManifestJson(std::string_view json,
                              DialectManifest &out,
                              std::string *errorOut = nullptr);

/**
 * Converts a validated DialectManifest into a DialectPlugin with populated
 * DialectSpec, type/function rewrite hooks, identifier quoting hook, and
 * completion pack. String views inside the returned spec remain valid for the
 * lifetime of the process via an internal stable string pool.
 */
DialectPlugin dialectManifestToPlugin(const DialectManifest &manifest);

/**
 * Parses a JSON dialect manifest and registers the resulting DialectPlugin
 * into DialectRegistry::instance().
 */
bool registerDialectManifestJson(std::string_view json,
                                 std::string *registeredIdOut = nullptr,
                                 std::string *errorOut = nullptr);

} // namespace quesail::sql::compiler
