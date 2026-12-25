#include "sql_document_snapshot.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <algorithm>

namespace sc = quesail::sql::compiler;

namespace {

QByteArray toNormalizedUtf8(const QString &text) {
  QString normalized = text;
  const int n = normalized.size();
  for (int i = 0; i < n; ++i) {
    if (normalized.at(i).isHighSurrogate()) {
      if (i + 1 < n && normalized.at(i + 1).isLowSurrogate())
        ++i;
      else
        normalized[i] = QChar(0xfffd);
    } else if (normalized.at(i).isLowSurrogate()) {
      normalized[i] = QChar(0xfffd);
    }
  }
  return normalized.toUtf8();
}

bool wasInterruptedOrLimited(const sc::Compilation &comp) {
  return std::any_of(comp.diagnostics.begin(), comp.diagnostics.end(),
                     [](const sc::Diagnostic &d) {
                       return d.code == sc::DiagnosticCode::Stopped ||
                              d.code == sc::DiagnosticCode::ResourceLimit;
                     });
}

} // namespace

SqlDocumentSnapshot::SqlDocumentSnapshot(quint64 revision,
                                         quesail::DatabaseKind kind,
                                         sc::Dialect dialect,
                                         sc::SqlExtension extension,
                                         sc::ServerVersionOptions versions,
                                         QString text)
    : revision_(revision),
      kind_(kind),
      dialect_(dialect),
      extension_(extension),
      versions_(versions),
      text_(std::move(text)),
      utf8_(toNormalizedUtf8(text_)) {}

std::shared_ptr<const QVector<int>> SqlDocumentSnapshot::utf16Offsets() const {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (utf16Offsets_)
      return utf16Offsets_;
  }
  auto computed = std::make_shared<QVector<int>>();
  computed->resize(utf8_.size() + 1);
  int utf16 = 0;
  for (int i = 0; i < utf8_.size(); ++i) {
    const auto lead = static_cast<unsigned char>(utf8_.at(i));
    (*computed)[i] = utf16;
    if ((lead & 0xc0) != 0x80)
      utf16 += lead >= 0xf0 ? 2 : 1;
  }
  (*computed)[utf8_.size()] = utf16;

  std::lock_guard<std::mutex> lock(mutex_);
  if (!utf16Offsets_)
    utf16Offsets_ = computed;
  return utf16Offsets_;
}

std::shared_ptr<const std::vector<quesail::sql::StatementSpan>> SqlDocumentSnapshot::statementSpans() const {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (statementSpans_)
      return statementSpans_;
  }
  const auto lexicalKind = quesail::scriptDialect(kind_, versions_);
  auto computed = std::make_shared<std::vector<quesail::sql::StatementSpan>>(
      quesail::sql::splitStatements(std::string_view(utf8_.constData(), std::size_t(utf8_.size())), lexicalKind));

  std::lock_guard<std::mutex> lock(mutex_);
  if (!statementSpans_)
    statementSpans_ = computed;
  return statementSpans_;
}

std::shared_ptr<const sc::SqlOutline> SqlDocumentSnapshot::outline(
    const sc::LanguageOptions &options) const {
  const auto matches = [&](const OutlineEntry &entry) {
    return entry.extension == options.extension &&
           entry.versions == static_cast<const sc::ServerVersionOptions &>(options) &&
           entry.calciteExtensions == options.calciteExtensions &&
           entry.maxBytes == options.limits.sourceBytes &&
           entry.maxNodes == options.limits.nodes &&
           entry.maxTokens == options.limits.tokens &&
           entry.maxNesting == options.limits.nesting;
  };
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : outlines_) {
      if (matches(entry))
        return entry.outline;
    }
  }

  outlineComputations_.fetch_add(1, std::memory_order_relaxed);
  sc::SqlOutline parsed =
      sc::outlineSql(dialect_, std::string(utf8_.constData(), std::size_t(utf8_.size())), options);
  auto shared = std::make_shared<const sc::SqlOutline>(std::move(parsed));

  const bool aborted = options.shouldStop && options.shouldStop();
  if (!shared->truncated && !aborted) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : outlines_) {
      if (matches(entry))
        return entry.outline;
    }
    if (outlines_.size() >= 8)
      outlines_.erase(outlines_.begin());
    outlines_.push_back(OutlineEntry{
        options.extension,
        static_cast<const sc::ServerVersionOptions &>(options),
        options.calciteExtensions,
        options.limits.sourceBytes,
        options.limits.nodes,
        options.limits.tokens,
        options.limits.nesting,
        shared});
  }
  return shared;
}

std::shared_ptr<const sc::Compilation> SqlDocumentSnapshot::syntaxCompilation(
    const sc::LanguageOptions &options,
    const sc::NameResolutionContext &names) const {
  const auto matches = [&](const SyntaxEntry &entry) {
    return entry.extension == options.extension &&
           entry.versions == static_cast<const sc::ServerVersionOptions &>(options) &&
           entry.calciteExtensions == options.calciteExtensions &&
           entry.checkEmbeddedSql == options.checkEmbeddedSql &&
           entry.describeSelectArity == options.describeSelectArity &&
           entry.describeQueryOutput == options.describeQueryOutput &&
           entry.unreferencedOutputLimit == options.unreferencedOutputLimit &&
           entry.nameDialect == names.dialect &&
           entry.database == names.database &&
           entry.schema == names.schema;
  };
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : syntaxCompilations_) {
      if (matches(entry))
        return entry.compilation;
    }
  }

  syntaxComputations_.fetch_add(1, std::memory_order_relaxed);
  sc::LanguageOptions syntaxOpts = options;
  if (!syntaxOpts.describeSelectArity && !syntaxOpts.describeQueryOutput &&
      syntaxOpts.unreferencedOutputLimit == 0) {
    syntaxOpts.cstDirectModelLowering = true;
  }
  auto compiled = sc::compile(dialect_,
                              std::string(utf8_.constData(), std::size_t(utf8_.size())),
                              syntaxOpts, nullptr, names);
  std::shared_ptr<const sc::Compilation> shared(std::move(compiled));

  const bool aborted = options.shouldStop && options.shouldStop();
  if (shared && !aborted && !wasInterruptedOrLimited(*shared)) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : syntaxCompilations_) {
      if (matches(entry))
        return entry.compilation;
    }
    if (syntaxCompilations_.size() >= 8)
      syntaxCompilations_.erase(syntaxCompilations_.begin());
    syntaxCompilations_.push_back(SyntaxEntry{
        options.extension,
        static_cast<const sc::ServerVersionOptions &>(options),
        options.calciteExtensions,
        options.checkEmbeddedSql,
        options.describeSelectArity,
        options.describeQueryOutput,
        options.unreferencedOutputLimit,
        names.dialect,
        names.database,
        names.schema,
        shared});
  }
  return shared;
}

int SqlDocumentSnapshot::utf16OffsetForByte(std::size_t byteOffset) const {
  const auto offsets = utf16Offsets();
  if (!offsets || offsets->isEmpty())
    return 0;
  if (byteOffset >= std::size_t(offsets->size()))
    return offsets->last();
  return offsets->at(int(byteOffset));
}

std::uint64_t SqlDocumentSnapshot::outlineComputations() const noexcept {
  return outlineComputations_.load(std::memory_order_relaxed);
}

std::uint64_t SqlDocumentSnapshot::syntaxComputations() const noexcept {
  return syntaxComputations_.load(std::memory_order_relaxed);
}
