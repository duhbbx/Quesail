#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

std::string normalizeRegistryKey(std::string_view name) {
  std::string out(name);
  for (char &ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

} // namespace

DialectFamily dialectFamily(Dialect dialect) noexcept {
  return dialectSpecFor(dialect).family;
}

DialectFamily dialectFamily(DialectProfile profile) noexcept {
  return dialectSpecFor(profile).family;
}

bool isDialectFamily(DialectProfile profile, DialectFamily family) noexcept {
  return dialectFamily(profile) == family;
}

bool isDialectFamily(Dialect dialect, DialectFamily family) noexcept {
  return dialectFamily(dialect) == family;
}

DialectDescriptor dialectDescriptor(DialectProfile profile) {
  const DialectSpec &spec = dialectSpecFor(profile);
  DialectDescriptor desc;
  desc.profile = profile;
  desc.canonicalName = spec.canonicalName;
  desc.family = spec.family;
  desc.quoteStyle = spec.quoteStyle;
  desc.defaultSchema = spec.defaultSchema;
  desc.supportsQualify = spec.supportsQualify;
  desc.supportsReturning = spec.supportsReturning;
  desc.supportsOnConflict = spec.supportsOnConflict;
  desc.supportsOnDuplicateKey = spec.supportsOnDuplicateKey;
  desc.caseInsensitiveIdentifiers = spec.caseInsensitiveIdentifiers;
  desc.usesCoreSqlGrammar = spec.usesCoreSqlGrammar;
  desc.analysisOnly = spec.analysisOnly;
  return desc;
}

DialectDescriptor dialectDescriptor(Dialect dialect) {
  return dialectDescriptor(DialectProfile{dialect, SqlExtension::None});
}

DialectSyntaxTraits dialectSyntaxTraits(DialectProfile profile) noexcept {
  const DialectSpec &spec = dialectSpecFor(profile);
  DialectSyntaxTraits traits;
  traits.preferredStringLiteralQuote = spec.preferredStringLiteralQuote;
  traits.supportsIlike = spec.supportsIlike;
  traits.supportsRegexp = spec.supportsRegexp;
  traits.supportsRlike = spec.supportsRlike;
  traits.supportsSimilarTo = spec.supportsSimilarTo;
  traits.supportsHierarchyClauses = spec.supportsHierarchyClauses;
  traits.supportsPrewhere = spec.supportsPrewhere;
  traits.supportsSqlJsonValueQuery = spec.supportsSqlJsonValueQuery;
  return traits;
}

bool isUniversalClauseBoundary(std::string_view upperWord) noexcept {
  static constexpr std::string_view kBoundaries[] = {
      "SELECT", "FROM", "JOIN", "APPLY", "WHERE", "PREWHERE", "ON",
      "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "FETCH", "WINDOW",
      "UNION", "EXCEPT", "INTERSECT", "MINUS", "INTO", "FOR", "RETURNING",
      "OUTPUT", "QUALIFY", "CONNECT", "START", "USING", "SET", "VALUES",
      "UPDATE", "DELETE", "MERGE", "WHEN", "THEN", "ELSE", "END", "LOCK"};
  for (const auto kw : kBoundaries) {
    if (kw == upperWord) return true;
  }
  return false;
}

bool isPredicateClauseHead(DialectProfile profile, std::string_view upperWord) noexcept {
  if (upperWord == "WHERE" || upperWord == "HAVING" || upperWord == "QUALIFY") return true;
  const auto traits = dialectSyntaxTraits(profile);
  if (traits.supportsHierarchyClauses && (upperWord == "CONNECT" || upperWord == "START")) {
    return true;
  }
  if (traits.supportsPrewhere && upperWord == "PREWHERE") {
    return true;
  }
  return DialectRegistry::instance().isRegisteredClauseBoundary(profile, upperWord);
}

DialectRegistry &DialectRegistry::instance() {
  static DialectRegistry registry;
  return registry;
}

DialectDescriptor DialectRegistry::describe(DialectProfile profile) const {
  return dialectDescriptor(profile);
}

DialectDescriptor DialectRegistry::describe(Dialect dialect) const {
  return dialectDescriptor(dialect);
}

void DialectRegistry::registerExtensionDescriptor(std::string name, DialectDescriptor descriptor) {
  std::lock_guard<std::mutex> lock(mutex_);
  customDescriptors_[normalizeRegistryKey(name)] = descriptor;
}

std::optional<DialectDescriptor> DialectRegistry::findExtensionDescriptor(std::string_view name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = customDescriptors_.find(normalizeRegistryKey(name));
  if (it == customDescriptors_.end()) return std::nullopt;
  return it->second;
}

void DialectRegistry::registerExtPayloadDumper(std::string_view key, ExtDumper dumper) {
  std::lock_guard<std::mutex> lock(mutex_);
  extDumpers_[std::string(key)] = std::move(dumper);
}

bool DialectRegistry::dumpRegisteredExtSlot(const DialectExtSlot &slot, std::ostream &out) const {
  if (slot.empty()) return false;
  ExtDumper dumper;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = extDumpers_.find(std::string(slot.key()));
    if (it == extDumpers_.end()) return false;
    dumper = it->second;
  }
  if (!dumper) return false;
  dumper(slot, out);
  return true;
}

void DialectRegistry::registerExtPayloadPrinter(std::string_view key, ExtPrinter printer) {
  std::lock_guard<std::mutex> lock(mutex_);
  extPrinters_[std::string(key)] = std::move(printer);
}

bool DialectRegistry::printRegisteredExtSlot(const DialectExtSlot &slot, std::ostream &out) const {
  if (slot.empty()) return false;
  ExtPrinter printer;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = extPrinters_.find(std::string(slot.key()));
    if (it == extPrinters_.end()) return false;
    printer = it->second;
  }
  if (!printer) return false;
  printer(slot, out);
  return true;
}

bool DialectRegistry::registerPlugin(DialectPlugin plugin) {
  if (plugin.id.empty()) return false;
  plugin.spec.profile = plugin.profile;
  auto entry = std::make_shared<PluginEntry>();
  entry->plugin = std::move(plugin);
  entry->stableSpec = std::make_shared<const DialectSpec>(entry->plugin.spec);

  const std::string keyId = normalizeRegistryKey(entry->plugin.id);
  const ProfileKey pkey{entry->plugin.profile.dialect, entry->plugin.profile.extension};
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto prevIt = pluginsById_.find(keyId); prevIt != pluginsById_.end()) {
      const ProfileKey oldKey{prevIt->second->plugin.profile.dialect,
                              prevIt->second->plugin.profile.extension};
      retiredSpecs_.push_back(prevIt->second->stableSpec);
      if (auto pit = pluginsByProfile_.find(oldKey);
          pit != pluginsByProfile_.end() && pit->second == prevIt->second) {
        pluginsByProfile_.erase(pit);
      }
    }
    if (auto pit = pluginsByProfile_.find(pkey); pit != pluginsByProfile_.end()) {
      retiredSpecs_.push_back(pit->second->stableSpec);
    }
    if (!entry->plugin.extPayloadKey.empty()) {
      if (entry->plugin.extDumper) extDumpers_[entry->plugin.extPayloadKey] = entry->plugin.extDumper;
      if (entry->plugin.extPrinter) extPrinters_[entry->plugin.extPayloadKey] = entry->plugin.extPrinter;
    }
    pluginsById_[keyId] = entry;
    pluginsByProfile_[pkey] = entry;
    pluginCount_.store(pluginsByProfile_.size(), std::memory_order_release);
    pluginEpoch_.fetch_add(1, std::memory_order_release);
  }
  return true;
}

bool DialectRegistry::unregisterPlugin(std::string_view id) {
  const std::string keyId = normalizeRegistryKey(id);
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pluginsById_.find(keyId);
  if (it == pluginsById_.end()) return false;
  const auto entry = it->second;
  retiredSpecs_.push_back(entry->stableSpec);
  const ProfileKey pkey{entry->plugin.profile.dialect, entry->plugin.profile.extension};
  if (auto pit = pluginsByProfile_.find(pkey); pit != pluginsByProfile_.end() && pit->second == entry) {
    pluginsByProfile_.erase(pit);
  }
  if (!entry->plugin.extPayloadKey.empty()) {
    extDumpers_.erase(entry->plugin.extPayloadKey);
    extPrinters_.erase(entry->plugin.extPayloadKey);
  }
  pluginsById_.erase(it);
  pluginCount_.store(pluginsByProfile_.size(), std::memory_order_release);
  pluginEpoch_.fetch_add(1, std::memory_order_release);
  return true;
}

const DialectSpec *DialectRegistry::findRegisteredSpec(DialectProfile profile) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return nullptr;
  const ProfileKey pkey{profile.dialect, profile.extension};
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pluginsByProfile_.find(pkey);
  if (it == pluginsByProfile_.end()) return nullptr;
  return it->second->stableSpec.get();
}

std::optional<DialectPlugin> DialectRegistry::findPlugin(DialectProfile profile) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return std::nullopt;
  const ProfileKey pkey{profile.dialect, profile.extension};
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pluginsByProfile_.find(pkey);
  if (it == pluginsByProfile_.end()) return std::nullopt;
  return it->second->plugin;
}

std::optional<DialectCompletionPack> DialectRegistry::findCompletionPack(DialectProfile profile) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return std::nullopt;
  const ProfileKey pkey{profile.dialect, profile.extension};
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pluginsByProfile_.find(pkey);
  if (it == pluginsByProfile_.end()) return std::nullopt;
  return it->second->plugin.completionPack;
}

std::optional<DialectPlugin> DialectRegistry::findPluginById(std::string_view id) const {
  const std::string keyId = normalizeRegistryKey(id);
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pluginsById_.find(keyId);
  if (it == pluginsById_.end()) return std::nullopt;
  return it->second->plugin;
}

std::vector<std::string> DialectRegistry::registeredPluginIds() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> ids;
  ids.reserve(pluginsById_.size());
  for (const auto &[k, v] : pluginsById_) ids.push_back(v->plugin.id);
  std::sort(ids.begin(), ids.end());
  return ids;
}

std::optional<std::string> DialectRegistry::mapCastTypeHook(DialectProfile profile,
                                                            std::string_view rawType) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return std::nullopt;
  std::function<std::optional<std::string>(std::string_view)> fn;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = pluginsByProfile_.find(ProfileKey{profile.dialect, profile.extension});
    if (it == pluginsByProfile_.end() || !it->second->plugin.mapCastType) return std::nullopt;
    fn = it->second->plugin.mapCastType;
  }
  return fn(rawType);
}

std::optional<std::string> DialectRegistry::mapScalarFunctionHook(DialectProfile profile,
                                                                  std::string_view rawFn) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return std::nullopt;
  std::function<std::optional<std::string>(std::string_view)> fn;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = pluginsByProfile_.find(ProfileKey{profile.dialect, profile.extension});
    if (it == pluginsByProfile_.end() || !it->second->plugin.mapScalarFunction) return std::nullopt;
    fn = it->second->plugin.mapScalarFunction;
  }
  return fn(rawFn);
}

std::optional<std::string> DialectRegistry::quoteIdentifierHook(DialectProfile profile,
                                                                std::string_view ident) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return std::nullopt;
  std::function<std::optional<std::string>(std::string_view)> fn;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = pluginsByProfile_.find(ProfileKey{profile.dialect, profile.extension});
    if (it == pluginsByProfile_.end() || !it->second->plugin.quoteIdentifier) return std::nullopt;
    fn = it->second->plugin.quoteIdentifier;
  }
  return fn(ident);
}

bool DialectRegistry::isRegisteredClauseBoundary(DialectProfile profile,
                                                 std::string_view upperWord) const {
  if (pluginCount_.load(std::memory_order_acquire) == 0) return false;
  std::function<std::optional<bool>(std::string_view)> fn;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = pluginsByProfile_.find(ProfileKey{profile.dialect, profile.extension});
    if (it == pluginsByProfile_.end() || !it->second->plugin.isClauseBoundary) return false;
    fn = it->second->plugin.isClauseBoundary;
  }
  return fn(upperWord).value_or(false);
}

} // namespace quesail::sql::compiler
