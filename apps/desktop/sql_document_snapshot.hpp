#pragma once

#include "quesail/database_types.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/outline.hpp"

namespace quesail::sql::compiler {
struct Compilation;
}

#include <QByteArray>
#include <QString>
#include <QVector>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

class SqlDocumentSnapshot final {
public:
  SqlDocumentSnapshot(quint64 revision,
                      quesail::DatabaseKind kind,
                      quesail::sql::compiler::Dialect dialect,
                      quesail::sql::compiler::SqlExtension extension,
                      quesail::sql::compiler::ServerVersionOptions versions,
                      QString text);

  quint64 revision() const noexcept { return revision_; }
  quesail::DatabaseKind kind() const noexcept { return kind_; }
  quesail::sql::compiler::Dialect dialect() const noexcept { return dialect_; }
  quesail::sql::compiler::SqlExtension extension() const noexcept { return extension_; }
  const quesail::sql::compiler::ServerVersionOptions &versions() const noexcept { return versions_; }
  const QString &text() const noexcept { return text_; }
  const QByteArray &utf8() const noexcept { return utf8_; }

  std::shared_ptr<const QVector<int>> utf16Offsets() const;
  std::shared_ptr<const std::vector<quesail::sql::StatementSpan>> statementSpans() const;
  std::shared_ptr<const quesail::sql::compiler::SqlOutline> outline(
      const quesail::sql::compiler::LanguageOptions &options) const;
  std::shared_ptr<const quesail::sql::compiler::Compilation> syntaxCompilation(
      const quesail::sql::compiler::LanguageOptions &options,
      const quesail::sql::compiler::NameResolutionContext &names) const;
  int utf16OffsetForByte(std::size_t byteOffset) const;

  std::uint64_t outlineComputations() const noexcept;
  std::uint64_t syntaxComputations() const noexcept;

private:
  struct OutlineEntry {
    quesail::sql::compiler::SqlExtension extension = quesail::sql::compiler::SqlExtension::None;
    quesail::sql::compiler::ServerVersionOptions versions;
    bool calciteExtensions = false;
    std::size_t maxBytes = 0;
    std::size_t maxNodes = 0;
    std::size_t maxTokens = 0;
    std::size_t maxNesting = 0;
    std::shared_ptr<const quesail::sql::compiler::SqlOutline> outline;
  };

  struct SyntaxEntry {
    quesail::sql::compiler::SqlExtension extension = quesail::sql::compiler::SqlExtension::None;
    quesail::sql::compiler::ServerVersionOptions versions;
    bool calciteExtensions = false;
    bool checkEmbeddedSql = false;
    bool describeSelectArity = false;
    bool describeQueryOutput = false;
    std::size_t unreferencedOutputLimit = 0;
    quesail::sql::compiler::Dialect nameDialect = quesail::sql::compiler::Dialect::PostgreSQL;
    std::string database;
    std::string schema;
    std::shared_ptr<const quesail::sql::compiler::Compilation> compilation;
  };

  quint64 revision_ = 0;
  quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
  quesail::sql::compiler::Dialect dialect_ = quesail::sql::compiler::Dialect::PostgreSQL;
  quesail::sql::compiler::SqlExtension extension_ = quesail::sql::compiler::SqlExtension::None;
  quesail::sql::compiler::ServerVersionOptions versions_;
  QString text_;
  QByteArray utf8_;

  mutable std::mutex mutex_;
  mutable std::shared_ptr<const QVector<int>> utf16Offsets_;
  mutable std::shared_ptr<const std::vector<quesail::sql::StatementSpan>> statementSpans_;
  mutable std::vector<OutlineEntry> outlines_;
  mutable std::vector<SyntaxEntry> syntaxCompilations_;
  mutable std::atomic<std::uint64_t> outlineComputations_{0};
  mutable std::atomic<std::uint64_t> syntaxComputations_{0};
};

using SqlDocumentSnapshotPtr = std::shared_ptr<const SqlDocumentSnapshot>;
