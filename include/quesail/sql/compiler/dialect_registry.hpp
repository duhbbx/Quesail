#pragma once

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
};

class DialectRegistry {
public:
  using ExtDumper = std::function<void(const DialectExtSlot &, std::ostream &)>;
  using ExtPrinter = std::function<void(const DialectExtSlot &, std::ostream &)>;

  static DialectRegistry &instance();

  DialectDescriptor describe(DialectProfile profile) const;
  DialectDescriptor describe(Dialect dialect) const;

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
    Dialect dialect;
    SqlExtension extension;
    bool operator==(const ProfileKey &o) const noexcept {
      return dialect == o.dialect && extension == o.extension;
    }
  };
  struct ProfileKeyHash {
    std::size_t operator()(const ProfileKey &k) const noexcept {
      return (static_cast<std::size_t>(k.dialect) * 1315423911u) ^
             static_cast<std::size_t>(k.extension);
    }
  };

  struct PluginEntry {
    DialectPlugin plugin;
    std::shared_ptr<const DialectSpec> stableSpec;
  };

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
