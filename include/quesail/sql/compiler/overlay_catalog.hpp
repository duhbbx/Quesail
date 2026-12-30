// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct OverlayMutationRecord {
  enum class Kind {
    CreateTable,
    AlterAddColumn,
    AlterDropColumn,
    AlterRenameColumn,
    DropTable,
    CreateView,
    DropView
  };
  Kind kind = Kind::CreateTable;
  std::string tableName;
  std::string detail;
  std::size_t statementIndex = 0;
};

/**
 * In-memory virtual CatalogSnapshot layered over an optional base catalog.
 * Applies uncommitted DDL statements (CREATE/ALTER/DROP TABLE, CREATE/DROP VIEW)
 * from a SQL script up to an optional byte offset so subsequent statements in
 * the same script bind cleanly against newly defined or altered schema objects.
 */
class OverlayCatalog final : public CatalogSnapshot {
public:
  explicit OverlayCatalog(const CatalogSnapshot *base = nullptr,
                          DialectProfile profile = {});

  std::vector<OverlayMutationRecord> applyScript(
      std::string_view sql,
      std::size_t upToByteOffset = std::string_view::npos);

  const std::vector<OverlayMutationRecord> &mutations() const noexcept {
    return mutations_;
  }
  bool isDropped(std::string_view tableName) const;
  std::size_t overlayTableCount() const noexcept { return overlayTables_.size(); }

  std::optional<TableDefinition>
  findTable(const NameResolutionContext &ctx,
            const std::vector<std::string> &name) const override;

  std::vector<TableDefinition>
  listRelations(const NameResolutionContext &ctx,
                std::size_t limit) const override;

  std::vector<TableDefinition>
  matchingRelations(const NameResolutionContext &ctx,
                    std::size_t limit,
                    const RelationNameFilter &filter) const override;

  bool tableLookupComplete(const NameResolutionContext &ctx,
                           const std::vector<std::string> &name) const override;

  bool relationNameEquals(std::string_view a,
                          std::string_view b) const override;

  bool columnNameEquals(std::string_view a,
                        std::string_view b) const override;

private:
  std::string normalizeKey(std::string_view name) const;
  std::optional<TableDefinition> lookupBase(const NameResolutionContext &ctx,
                                            std::string_view tableName) const;
  TableDefinition &ensureMutableOverlayTable(const std::string &key,
                                             const std::string &rawName,
                                             const std::string &schemaName,
                                             const std::string &dbName);

  const CatalogSnapshot *base_ = nullptr;
  DialectProfile profile_{};
  std::map<std::string, TableDefinition, std::less<>> overlayTables_;
  std::set<std::string, std::less<>> tombstones_;
  std::vector<OverlayMutationRecord> mutations_;
};

} // namespace quesail::sql::compiler
