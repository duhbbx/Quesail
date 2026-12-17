#pragma once

#include "dialect.hpp"
#include "dialect_ext.hpp"
#include <functional>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace quesail::sql::compiler {

enum class DialectFamily {
  Postgres,
  MySql,
  Oracle,
  SqlServer,
  Sqlite,
  Db2,
  Firebird,
  Warehouse,
  Lakehouse,
  Mpp,
  TimeSeries,
  EmbeddedJava,
  InterSystems,
  Other,
};

enum class IdentifierQuoteStyle {
  DoubleQuote,
  Backtick,
  Bracket,
};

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

private:
  DialectRegistry() = default;

  mutable std::mutex mutex_;
  std::unordered_map<std::string, DialectDescriptor> customDescriptors_;
  std::unordered_map<std::string, ExtDumper> extDumpers_;
  std::unordered_map<std::string, ExtPrinter> extPrinters_;
};

} // namespace quesail::sql::compiler
