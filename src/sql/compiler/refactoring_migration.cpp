#include "quesail/sql/compiler/refactoring_migration.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_set>

namespace quesail::sql::compiler {

namespace {

bool iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

enum class MigrationQuoteStyle { DoubleQuote, Backtick, Bracket };

MigrationQuoteStyle quoteStyleForDialect(Dialect dialect) {
  if (isMySqlDialect(dialect) || dialect == Dialect::SparkSql ||
      dialect == Dialect::GoogleSql || dialect == Dialect::Flink ||
      dialect == Dialect::Impala) {
    return MigrationQuoteStyle::Backtick;
  }
  if (dialect == Dialect::SQLServer || dialect == Dialect::Access ||
      dialect == Dialect::SqlAnywhere) {
    return MigrationQuoteStyle::Bracket;
  }
  return MigrationQuoteStyle::DoubleQuote;
}

std::string quoteIdentifier(std::string_view ident, MigrationQuoteStyle style) {
  std::string out;
  switch (style) {
  case MigrationQuoteStyle::Backtick:
    out.push_back('`');
    for (char c : ident) {
      if (c == '`')
        out.push_back('`');
      out.push_back(c);
    }
    out.push_back('`');
    return out;
  case MigrationQuoteStyle::Bracket:
    out.push_back('[');
    for (char c : ident) {
      if (c == ']')
        out.push_back(']');
      out.push_back(c);
    }
    out.push_back(']');
    return out;
  case MigrationQuoteStyle::DoubleQuote:
  default:
    out.push_back('"');
    for (char c : ident) {
      if (c == '"')
        out.push_back('"');
      out.push_back(c);
    }
    out.push_back('"');
    return out;
  }
}

std::string qualifyTable(std::string_view schema,
                         std::string_view table,
                         MigrationQuoteStyle style) {
  if (schema.empty())
    return quoteIdentifier(table, style);
  return quoteIdentifier(schema, style) + "." + quoteIdentifier(table, style);
}

std::string escapeSingleQuoted(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '\'')
      out.push_back('\'');
    out.push_back(c);
  }
  return out;
}

void pushUnique(std::vector<std::string> &vec, const std::string &val) {
  if (val.empty())
    return;
  if (std::find(vec.begin(), vec.end(), val) == vec.end())
    vec.push_back(val);
}

bool containsColumn(const std::vector<std::string> &cols, std::string_view target) {
  for (const auto &c : cols) {
    if (iequals(c, target))
      return true;
  }
  return false;
}

struct FkCascadeEntry {
  std::string childSchema;
  std::string childTable;
  ForeignKeyDefinition fk;
  bool isOutgoingFromTarget = false;
};

std::string joinQuotedColumns(const std::vector<std::string> &cols,
                              std::string_view renameFrom,
                              std::string_view renameTo,
                              MigrationQuoteStyle style) {
  std::string out;
  for (std::size_t i = 0; i < cols.size(); ++i) {
    if (i > 0)
      out += ", ";
    const std::string_view name =
        (!renameFrom.empty() && !renameTo.empty() && iequals(cols[i], renameFrom))
            ? renameTo
            : std::string_view(cols[i]);
    out += quoteIdentifier(name, style);
  }
  return out;
}

} // namespace

SchemaMigrationPlan planSchemaMigration(const SchemaMigrationRequest &request,
                                        const CatalogSnapshot *catalog,
                                        const SqlWorkspaceStubIndex *workspaceIndex,
                                        const NameResolutionContext &nameContext) {
  SchemaMigrationPlan plan;

  if (request.tableName.empty()) {
    plan.blockingErrors.push_back("Target table name must not be empty.");
  }
  if (request.kind != SchemaMigrationKind::RenameTable && request.columnName.empty()) {
    plan.blockingErrors.push_back("Target column name must not be empty.");
  }
  if (request.kind != SchemaMigrationKind::DropColumn) {
    if (request.newName.empty()) {
      plan.blockingErrors.push_back("New identifier name must not be empty.");
    } else {
      const std::string_view currentName =
          request.kind == SchemaMigrationKind::RenameTable ? std::string_view(request.tableName)
                                                           : std::string_view(request.columnName);
      if (!currentName.empty() && iequals(currentName, request.newName)) {
        plan.blockingErrors.push_back("New name matches the existing name.");
      }
    }
  }

  std::vector<FkCascadeEntry> fkCascades;
  auto pushCascade = [&](const FkCascadeEntry &entry) {
    if (entry.fk.name.empty())
      return;
    for (const auto &existing : fkCascades) {
      if (iequals(existing.childSchema, entry.childSchema) &&
          iequals(existing.childTable, entry.childTable) &&
          iequals(existing.fk.name, entry.fk.name)) {
        return;
      }
    }
    fkCascades.push_back(entry);
  };

  // 1. Catalog collision, primary-key, and foreign-key dependency inspection
  if (catalog != nullptr && !request.tableName.empty()) {
    const auto relations = catalog->listRelations(nameContext, 2048);
    const TableDefinition *targetTable = nullptr;
    for (const auto &rel : relations) {
      if (!iequals(rel.name, request.tableName))
        continue;
      if (!request.schemaName.empty() && !rel.schema.empty() &&
          !iequals(rel.schema, request.schemaName))
        continue;
      targetTable = &rel;
      break;
    }

    if (request.kind == SchemaMigrationKind::RenameTable && !request.newName.empty()) {
      for (const auto &rel : relations) {
        if (!iequals(rel.name, request.newName))
          continue;
        if (!request.schemaName.empty() && !rel.schema.empty() &&
            !iequals(rel.schema, request.schemaName))
          continue;
        plan.blockingErrors.push_back(
            "Target table '" + request.newName + "' already exists in catalog.");
        break;
      }
    }

    if (targetTable != nullptr && request.kind != SchemaMigrationKind::RenameTable &&
        !request.columnName.empty()) {
      bool foundOldCol = false;
      bool foundNewCol = false;
      for (const auto &col : targetTable->columns) {
        if (iequals(col.name, request.columnName))
          foundOldCol = true;
        if (request.kind == SchemaMigrationKind::RenameColumn && !request.newName.empty() &&
            iequals(col.name, request.newName))
          foundNewCol = true;
      }
      if (!targetTable->columns.empty() && !foundOldCol) {
        plan.warnings.push_back("Column '" + request.columnName +
                                "' was not found in cached metadata for table '" +
                                request.tableName + "'.");
      }
      if (foundNewCol) {
        plan.blockingErrors.push_back("Column '" + request.newName +
                                      "' already exists on table '" + request.tableName + "'.");
      }
      if (containsColumn(targetTable->primaryKey, request.columnName)) {
        plan.warnings.push_back("Column '" + request.columnName +
                                "' participates in the PRIMARY KEY of '" + request.tableName + "'.");
      }
      for (const auto &fk : targetTable->foreignKeys) {
        if (containsColumn(fk.columns, request.columnName)) {
          const std::string fkLabel =
              targetTable->name + "." + (fk.name.empty() ? std::string("<unnamed_fk>") : fk.name);
          pushUnique(plan.dependentForeignKeys, fkLabel);
          plan.warnings.push_back("Local foreign key constraint '" + fkLabel +
                                  "' uses column '" + request.columnName + "'.");
          pushCascade({targetTable->schema.empty() ? request.schemaName : targetTable->schema,
                       targetTable->name,
                       fk,
                       true});
        }
      }
    }

    // Incoming foreign keys from all catalog tables referencing target table/column
    for (const auto &rel : relations) {
      for (const auto &fk : rel.foreignKeys) {
        if (!iequals(fk.refTable, request.tableName))
          continue;
        if (!request.schemaName.empty() && !fk.refSchema.empty() &&
            !iequals(fk.refSchema, request.schemaName))
          continue;
        bool relevant = (request.kind == SchemaMigrationKind::RenameTable);
        if (!relevant && !request.columnName.empty()) {
          relevant = containsColumn(fk.refColumns, request.columnName);
        }
        if (relevant) {
          const std::string fkLabel =
              rel.name + "." + (fk.name.empty() ? std::string("<unnamed_fk>") : fk.name);
          pushUnique(plan.dependentForeignKeys, fkLabel);
          plan.warnings.push_back("Foreign key constraint '" + fkLabel + "' references '" +
                                  request.tableName + "'.");
          pushCascade({rel.schema, rel.name, fk, false});
        }
      }
    }
  }

  // 2. Workspace index impact analysis
  if (workspaceIndex != nullptr && !request.tableName.empty()) {
    const WorkspaceImpactReport report =
        request.kind == SchemaMigrationKind::RenameTable
            ? workspaceIndex->analyzeImpact(request.tableName)
            : workspaceIndex->analyzeImpact(request.tableName, request.columnName);
    plan.affectedUris = report.affectedUris;
    for (const auto &hit : report.hits) {
      if (hit.role == WorkspaceRefRole::ViewDependency ||
          hit.docKind == WorkspaceDocKind::DatabaseView) {
        pushUnique(plan.dependentViews, hit.uri);
      }
    }
    if (report.viewDependencyCount > 0 || !plan.dependentViews.empty()) {
      plan.warnings.push_back("Found " + std::to_string(plan.dependentViews.size()) +
                              " dependent view(s) referencing target object.");
    }
    if (report.readCount + report.writeCount > 0) {
      plan.warnings.push_back("Found " + std::to_string(report.readCount + report.writeCount) +
                              " active query/DML reference(s) across " +
                              std::to_string(report.affectedUris.size()) +
                              " workspace document(s).");
    }
  }

  plan.safeToApply = plan.blockingErrors.empty();

  // 3. Emit dialect-specific DDL script when minimum structural inputs exist
  if (!request.tableName.empty() &&
      (request.kind == SchemaMigrationKind::RenameTable || !request.columnName.empty()) &&
      (request.kind == SchemaMigrationKind::DropColumn || !request.newName.empty())) {
    const auto style = quoteStyleForDialect(request.dialect);
    const std::string qualifiedTable = qualifyTable(request.schemaName, request.tableName, style);
    const std::string quotedTableNew = quoteIdentifier(request.newName, style);
    const std::string qualifiedTableNew = qualifyTable(request.schemaName, request.newName, style);
    const std::string quotedColumn = quoteIdentifier(request.columnName, style);
    const std::string quotedColumnNew = quoteIdentifier(request.newName, style);

    std::ostringstream sql;
    sql << "-- Quesail Schema Migration Plan\n";
    if (!plan.blockingErrors.empty()) {
      sql << "-- BLOCKED (" << plan.blockingErrors.size() << " error(s)):\n";
      for (const auto &err : plan.blockingErrors)
        sql << "--   * " << err << "\n";
    }
    if (!plan.warnings.empty()) {
      sql << "-- WARNINGS (" << plan.warnings.size() << "):\n";
      for (const auto &w : plan.warnings)
        sql << "--   * " << w << "\n";
    }

    const bool transactionalDdl =
        request.wrapInTransaction &&
        (request.dialect == Dialect::PostgreSQL || request.dialect == Dialect::SQLite ||
         request.extension == SqlExtension::DuckDb || request.dialect == Dialect::SQLServer);
    if (request.wrapInTransaction && !transactionalDdl) {
      sql << "-- Note: DDL executes with implicit commit in target dialect.\n";
    }
    if (transactionalDdl) {
      sql << (request.dialect == Dialect::SQLServer ? "BEGIN TRANSACTION;\n" : "BEGIN;\n");
    }

    if (request.emitExecutableCascadeDdl && !fkCascades.empty() &&
        request.dialect != Dialect::SQLite) {
      const bool mysqlDropFk =
          (request.dialect == Dialect::MySQL || request.dialect == Dialect::MariaDB);
      for (const auto &entry : fkCascades) {
        const std::string effSchema =
            entry.isOutgoingFromTarget
                ? (entry.childSchema.empty() ? request.schemaName : entry.childSchema)
                : entry.childSchema;
        const std::string effTable =
            (entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameTable)
                ? request.newName
                : entry.childTable;
        const std::string dropChildQual = qualifyTable(effSchema, entry.childTable, style);
        const std::string addChildQual = qualifyTable(effSchema, effTable, style);
        const std::string fkIdent = quoteIdentifier(entry.fk.name, style);
        const std::string dropStmt =
            "ALTER TABLE " + dropChildQual +
            (mysqlDropFk ? " DROP FOREIGN KEY " : " DROP CONSTRAINT ") + fkIdent + ";";
        plan.cascadeDropStatements.push_back(dropStmt);
        sql << dropStmt << "\n";

        if (request.kind != SchemaMigrationKind::DropColumn && !entry.fk.columns.empty() &&
            !entry.fk.refColumns.empty()) {
          const std::string childCols = joinQuotedColumns(
              entry.fk.columns,
              (entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameColumn)
                  ? std::string_view(request.columnName)
                  : std::string_view{},
              request.newName,
              style);
          const std::string refSchemaEff =
              entry.fk.refSchema.empty() ? request.schemaName : entry.fk.refSchema;
          const std::string refTableEff =
              (!entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameTable)
                  ? request.newName
                  : entry.fk.refTable;
          const std::string refCols = joinQuotedColumns(
              entry.fk.refColumns,
              (!entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameColumn)
                  ? std::string_view(request.columnName)
                  : std::string_view{},
              request.newName,
              style);
          const std::string addStmt =
              "ALTER TABLE " + addChildQual + " ADD CONSTRAINT " + fkIdent +
              " FOREIGN KEY (" + childCols + ") REFERENCES " +
              qualifyTable(refSchemaEff, refTableEff, style) + " (" + refCols + ");";
          plan.cascadeRecreateStatements.push_back(addStmt);
        }
      }
    }

    switch (request.kind) {
    case SchemaMigrationKind::RenameTable:
      if (request.dialect == Dialect::MySQL || request.dialect == Dialect::MariaDB) {
        sql << "RENAME TABLE " << qualifiedTable << " TO " << qualifiedTableNew << ";\n";
      } else if (request.dialect == Dialect::SQLServer) {
        const std::string oldTarget =
            request.schemaName.empty() ? request.tableName
                                       : (request.schemaName + "." + request.tableName);
        sql << "EXEC sp_rename N'" << escapeSingleQuoted(oldTarget) << "', N'"
            << escapeSingleQuoted(request.newName) << "';\n";
      } else {
        sql << "ALTER TABLE " << qualifiedTable << " RENAME TO " << quotedTableNew << ";\n";
      }
      break;

    case SchemaMigrationKind::RenameColumn:
      if (request.dialect == Dialect::SQLServer) {
        const std::string oldTarget =
            (request.schemaName.empty() ? request.tableName
                                        : (request.schemaName + "." + request.tableName)) +
            "." + request.columnName;
        sql << "EXEC sp_rename N'" << escapeSingleQuoted(oldTarget) << "', N'"
            << escapeSingleQuoted(request.newName) << "', N'COLUMN';\n";
      } else {
        sql << "ALTER TABLE " << qualifiedTable << " RENAME COLUMN " << quotedColumn << " TO "
            << quotedColumnNew << ";\n";
      }
      break;

    case SchemaMigrationKind::DropColumn:
      sql << "ALTER TABLE " << qualifiedTable << " DROP COLUMN " << quotedColumn << ";\n";
      break;
    }

    for (const auto &recreateStmt : plan.cascadeRecreateStatements) {
      sql << recreateStmt << "\n";
    }

    if (request.includeDependentViewDrafts &&
        (!plan.dependentForeignKeys.empty() || !plan.dependentViews.empty())) {
      sql << "\n-- Follow-up checklist:\n";
      for (const auto &fk : plan.dependentForeignKeys) {
        sql << "--   [FK] Verify constraint " << fk << "\n";
      }
      for (const auto &v : plan.dependentViews) {
        sql << "--   [VIEW] Refresh or recreate dependent view " << v << "\n";
      }
    }

    if (transactionalDdl) {
      sql << (request.dialect == Dialect::SQLServer ? "COMMIT TRANSACTION;\n" : "COMMIT;\n");
    }

    plan.migrationSql = sql.str();
  }

  return plan;
}

} // namespace quesail::sql::compiler
