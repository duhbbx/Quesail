// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_capability_traits.hpp"
#include "dialect_ext.hpp"
#include "dialect_spec.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler {

struct DialectDescriptor {
  DialectProfile profile{Dialect::PostgreSQL, SqlExtension::None};
  std::string_view canonicalName;
  DialectFamily family = DialectFamily::Other;
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  std::string_view defaultSchema;
  bool supportsQualify = false;
  bool supportsReturning = false;
  bool supportsOnConflict = false;
  bool supportsOnDuplicateKey = false;
  bool caseInsensitiveIdentifiers = false;
  bool usesCoreSqlGrammar = false;
  bool analysisOnly = false;
};

struct DialectSyntaxTraits {
  char preferredStringLiteralQuote = '\'';
  bool supportsIlike = false;
  bool supportsRegexp = false;
  bool supportsRlike = false;
  bool supportsSimilarTo = false;
  bool supportsHierarchyClauses = false;
  bool supportsPrewhere = false;
  bool supportsSqlJsonValueQuery = false;
};

DialectDescriptor dialectDescriptor(DialectProfile profile);
DialectDescriptor dialectDescriptor(Dialect dialect);
DialectSyntaxTraits dialectSyntaxTraits(DialectProfile profile) noexcept;
bool isUniversalClauseBoundary(std::string_view upperWord) noexcept;
bool isPredicateClauseHead(DialectProfile profile, std::string_view upperWord) noexcept;
DialectFamily dialectFamily(DialectProfile profile) noexcept;
DialectFamily dialectFamily(Dialect dialect) noexcept;
bool isDialectFamily(DialectProfile profile, DialectFamily family) noexcept;
bool isDialectFamily(Dialect dialect, DialectFamily family) noexcept;

class DialectRegistry;

enum class DialectCompletionKind : std::uint8_t {
  Keyword,
  Function,
  Type,
  Snippet
};

enum class DialectCompletionSite : std::uint32_t {
  None = 0,
  Statement = 1u << 0,
  Expression = 1u << 1,
  Type = 1u << 2,
  CreateObject = 1u << 3,
  QueryStart = 1u << 4,
  Any = 0xFFFFFFFFu
};

inline constexpr DialectCompletionSite operator|(DialectCompletionSite a,
                                                 DialectCompletionSite b) noexcept {
  return static_cast<DialectCompletionSite>(
      static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

inline constexpr DialectCompletionSite operator&(DialectCompletionSite a,
                                                 DialectCompletionSite b) noexcept {
  return static_cast<DialectCompletionSite>(
      static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

inline constexpr bool hasCompletionSite(DialectCompletionSite mask,
                                        DialectCompletionSite flag) noexcept {
  return (static_cast<std::uint32_t>(mask) & static_cast<std::uint32_t>(flag)) != 0;
}

struct DialectCompletionEntry {
  std::string label;
  std::string insertText;
  std::string detail;
  DialectCompletionKind kind = DialectCompletionKind::Keyword;
  DialectCompletionSite sites = DialectCompletionSite::Any;
  int priority = 120;
  std::size_t cursorOffset = std::string::npos;
  std::size_t selectionLength = 0;
  std::string filterText;
};

enum class DialectCompletionTag : std::uint8_t {
  MySql,
  MariaDb,
  TiDb,
  OceanBase,
  PostgreSql,
  Oracle,
  SqlServer,
  SqlAnywhere,
  Sqlite,
  Db2,
  Firebird,
  H2,
  HsqlDb,
  Trino,
  Snowflake,
  SapHana,
  Teradata,
  Exasol,
  Informix,
  Kylin,
  Ydb,
  Drill,
  Cubrid,
  GoogleSql,
  KsqlDb,
  CouchbaseSql,
  AnyMySqlFamily,
};

struct DialectCompletionTraits {
  std::uint64_t tagMask = 0;
  bool supportsBracketQuotes = false;
  bool supportsBacktickQuotes = false;
  bool supportsHashTempTables = false;
  bool supportsAtVariables = false;
  bool supportsBatchGo = false;
  bool supportsApplyOperator = false;
  bool supportsArraySubquery = false;
  bool supportsCallStatement = false;
  bool supportsWindowExclude = false;
  bool supportsWindowNullPlacement = false;
  bool supportsOffsetRowsKeyword = false;
  bool supportsOnTrueJoin = false;
  bool supportsRoutineVarDeclarations = false;
  bool supportsRoutinePackageObjects = false;
  bool supportsSpecializedCastTypes = false;
  bool supportsMySqlEventDdl = false;
  bool supportsOracleMacroOperand = false;
  bool supportsJsonTableWalk = false;
  bool supportsSpecialIdentChars = false;
  bool supportsDynamicIdentifierQuotes = false;
  bool supportsIlike = false;
  bool supportsHierarchyClauses = false;
  bool supportsDualTable = false;

  constexpr bool hasTag(DialectCompletionTag tag) const noexcept {
    return (tagMask & (std::uint64_t{1} << static_cast<std::uint8_t>(tag))) != 0;
  }
};

struct DialectCompletionPack {
  DialectCompletionTraits traits{};
  std::vector<std::string> generalKeywords;
  std::vector<std::string> statementKeywords;
  std::vector<std::string> createObjectKeywords;
  std::vector<std::string> dataTypes;
  std::vector<DialectCompletionEntry> entries;
  bool replaceBuiltInTypes = false;
};

DialectCompletionTraits completionDialectTraits(DialectProfile profile) noexcept;
DialectCompletionTraits completionDialectTraits(Dialect dialect) noexcept;
bool dialectMatches(DialectProfile profile, DialectCompletionTag tag) noexcept;
bool dialectMatches(Dialect dialect, DialectCompletionTag tag) noexcept;

const DialectCompletionPack &builtinDialectCompletionPack(DialectProfile profile);
DialectCompletionPack effectiveDialectCompletionPack(DialectProfile profile);

struct DialectPlugin {
  std::string id;
  DialectProfile profile{Dialect::PostgreSQL, SqlExtension::None};
  DialectSpec spec{};
  std::function<std::optional<std::string>(std::string_view)> mapCastType;
  std::function<std::optional<std::string>(std::string_view)> mapScalarFunction;
  std::function<std::optional<std::string>(std::string_view)> quoteIdentifier;
  std::function<std::optional<bool>(std::string_view)> isClauseBoundary;
  std::string extPayloadKey;
  std::function<void(const DialectExtSlot &, std::ostream &)> extDumper;
  std::function<void(const DialectExtSlot &, std::ostream &)> extPrinter;
  DialectCompletionPack completionPack{};
};

class DialectRegistry {
public:
  using ExtDumper = std::function<void(const DialectExtSlot &, std::ostream &)>;
  using ExtPrinter = std::function<void(const DialectExtSlot &, std::ostream &)>;

  static DialectRegistry &instance();

  DialectDescriptor describe(DialectProfile profile) const;
  DialectDescriptor describe(Dialect dialect) const;
  DialectTypeTraits typeTraits(DialectProfile profile) const noexcept { return dialectTypeTraits(profile); }
  DialectTypeTraits typeTraits(Dialect dialect) const noexcept { return dialectTypeTraits(dialect); }
  DialectConversionTraits conversionTraits(DialectProfile profile) const noexcept { return dialectConversionTraits(profile); }
  DialectConversionTraits conversionTraits(Dialect dialect) const noexcept { return dialectConversionTraits(dialect); }
  DialectParserTraits parserTraits(DialectProfile profile) const noexcept { return dialectParserTraits(profile); }
  DialectParserTraits parserTraits(Dialect dialect) const noexcept { return dialectParserTraits(dialect); }

  void registerExtensionDescriptor(std::string name, DialectDescriptor descriptor);
  std::optional<DialectDescriptor> findExtensionDescriptor(std::string_view name) const;

  void registerExtPayloadDumper(std::string_view key, ExtDumper dumper);
  bool dumpRegisteredExtSlot(const DialectExtSlot &slot, std::ostream &out) const;

  void registerExtPayloadPrinter(std::string_view key, ExtPrinter printer);
  bool printRegisteredExtSlot(const DialectExtSlot &slot, std::ostream &out) const;

  bool registerPlugin(DialectPlugin plugin);
  bool unregisterPlugin(std::string_view id);
  const DialectSpec *findRegisteredSpec(DialectProfile profile) const;
  std::optional<DialectPlugin> findPlugin(DialectProfile profile) const;
  std::optional<DialectCompletionPack> findCompletionPack(DialectProfile profile) const;
  std::optional<DialectPlugin> findPluginById(std::string_view id) const;
  std::vector<std::string> registeredPluginIds() const;
  std::uint64_t pluginEpoch() const noexcept { return pluginEpoch_.load(std::memory_order_acquire); }

  std::optional<std::string> mapCastTypeHook(DialectProfile profile, std::string_view rawType) const;
  std::optional<std::string> mapScalarFunctionHook(DialectProfile profile, std::string_view rawFn) const;
  std::optional<std::string> quoteIdentifierHook(DialectProfile profile, std::string_view ident) const;
  bool isRegisteredClauseBoundary(DialectProfile profile, std::string_view upperWord) const;

private:
  DialectRegistry() = default;

  struct ProfileKey {
    Dialect dialect; SqlExtension extension;
    bool operator==(const ProfileKey &o) const noexcept { return dialect == o.dialect && extension == o.extension; }
  };
  struct ProfileKeyHash {
    std::size_t operator()(const ProfileKey &k) const noexcept {
      return (static_cast<std::size_t>(k.dialect) * 1315423911u) ^ static_cast<std::size_t>(k.extension);
    }
  };
  struct PluginEntry { DialectPlugin plugin; std::shared_ptr<const DialectSpec> stableSpec; };

  mutable std::mutex mutex_;
  std::atomic<std::size_t> pluginCount_{0};
  std::atomic<std::uint64_t> pluginEpoch_{0};
  std::unordered_map<std::string, DialectDescriptor> customDescriptors_;
  std::unordered_map<std::string, ExtDumper> extDumpers_;
  std::unordered_map<std::string, ExtPrinter> extPrinters_;
  std::unordered_map<std::string, std::shared_ptr<PluginEntry>> pluginsById_;
  std::unordered_map<ProfileKey, std::shared_ptr<PluginEntry>, ProfileKeyHash> pluginsByProfile_;
  std::vector<std::shared_ptr<const DialectSpec>> retiredSpecs_;
};

} // namespace quesail::sql::compiler
