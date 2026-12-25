#pragma once

#include "quesail/sql/compiler/ir_statement_types.hpp"
#include "quesail/sql/compiler/dialect.hpp"
#include <string_view>

namespace quesail::sql::compiler {

enum class MySqlDiagnosticUse { SignalAndCondition, Condition, MariaDbCondition, Statement };

struct MySqlDiagnosticFieldInfo {
  MySqlDiagnosticField id;
  const char *spelling;
  MySqlDiagnosticUse use;
  constexpr MySqlDiagnosticFieldInfo(MySqlDiagnosticField id, const char *spelling,
                                     MySqlDiagnosticUse use = MySqlDiagnosticUse::SignalAndCondition)
      : id(id), spelling(spelling), use(use) {}
  bool readable(Dialect dialect, bool condition) const {
    if (!condition) return use == MySqlDiagnosticUse::Statement;
    switch (use) {
    case MySqlDiagnosticUse::Statement: return false;
    case MySqlDiagnosticUse::MariaDbCondition: return dialect == Dialect::MariaDB;
    case MySqlDiagnosticUse::Condition: return true;
    case MySqlDiagnosticUse::SignalAndCondition:
      return dialect != Dialect::OceanBase || id == MySqlDiagnosticField::MessageText ||
             id == MySqlDiagnosticField::ErrorNumber;
    }
    return false;
  }
};

inline constexpr MySqlDiagnosticFieldInfo mysqlDiagnosticFields[] = {
    {MySqlDiagnosticField::ClassOrigin, "CLASS_ORIGIN"},
    {MySqlDiagnosticField::SubclassOrigin, "SUBCLASS_ORIGIN"},
    {MySqlDiagnosticField::MessageText, "MESSAGE_TEXT"},
    {MySqlDiagnosticField::ErrorNumber, "MYSQL_ERRNO"},
    {MySqlDiagnosticField::ConstraintCatalog, "CONSTRAINT_CATALOG"},
    {MySqlDiagnosticField::ConstraintSchema, "CONSTRAINT_SCHEMA"},
    {MySqlDiagnosticField::ConstraintName, "CONSTRAINT_NAME"},
    {MySqlDiagnosticField::CatalogName, "CATALOG_NAME"},
    {MySqlDiagnosticField::SchemaName, "SCHEMA_NAME"},
    {MySqlDiagnosticField::TableName, "TABLE_NAME"},
    {MySqlDiagnosticField::ColumnName, "COLUMN_NAME"},
    {MySqlDiagnosticField::CursorName, "CURSOR_NAME"},
    {MySqlDiagnosticField::ReturnedSqlstate, "RETURNED_SQLSTATE", MySqlDiagnosticUse::Condition},
    {MySqlDiagnosticField::RowNumber, "ROW_NUMBER", MySqlDiagnosticUse::MariaDbCondition},
    {MySqlDiagnosticField::Number, "NUMBER", MySqlDiagnosticUse::Statement},
    {MySqlDiagnosticField::RowCount, "ROW_COUNT", MySqlDiagnosticUse::Statement},
};

inline bool validMySqlSignalState(std::string_view state) {
  return state.size() == 5 && state.substr(0, 2) != "00" &&
         state.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") == state.npos;
}

inline const MySqlDiagnosticFieldInfo *mysqlDiagnosticInfo(MySqlDiagnosticField id) {
  for (const auto &field : mysqlDiagnosticFields)
    if (field.id == id) return &field;
  return nullptr;
}

} // namespace quesail::sql::compiler
