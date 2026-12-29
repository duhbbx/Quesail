// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_render_spec.hpp"
#include <array>

namespace quesail::sql::compiler {
namespace {

std::string quoteWithStyle(std::string_view ident, IdentifierQuoteStyle style) {
  std::string out;
  out.reserve(ident.size() + 4);
  char open = '"';
  char close = '"';
  switch (style) {
  case IdentifierQuoteStyle::DoubleQuote:
    open = '"';
    close = '"';
    break;
  case IdentifierQuoteStyle::Backtick:
    open = '`';
    close = '`';
    break;
  case IdentifierQuoteStyle::Bracket:
    open = '[';
    close = ']';
    break;
  }
  out.push_back(open);
  for (const char ch : ident) {
    if (ch == close) out.push_back(close);
    out.push_back(ch);
  }
  out.push_back(close);
  return out;
}

DialectRenderSpec makeDefaultSpec() noexcept {
  return DialectRenderSpec{};
}

void applyMySqlFamily(DialectRenderSpec &s) noexcept {
  s.quoteStyle = IdentifierQuoteStyle::Backtick;
  s.pagination = PaginationStyle::LimitOffset;
  s.offsetOnlyLimitToken = "18446744073709551615";
  s.concatUsesFunction = true;
  s.concatOperator = "";
  s.boolLiteralTrue = "TRUE";
  s.boolLiteralFalse = "FALSE";
  s.supportsNullsFirstLast = false;
  s.currentTimestampExpr = "CURRENT_TIMESTAMP";
  s.coalesceFunction = "COALESCE";
  s.castTypeInt64 = "SIGNED";
  s.castTypeFloat64 = "DOUBLE";
  s.castTypeDecimal = "DECIMAL";
  s.castTypeString = "CHAR";
  s.castTypeBoolean = "UNSIGNED";
  s.castTypeDate = "DATE";
  s.castTypeTimestamp = "DATETIME";
  s.castTypeBinary = "BINARY";
  s.castTypeJson = "JSON";
}

void applyPostgresFamily(DialectRenderSpec &s) noexcept {
  s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  s.pagination = PaginationStyle::LimitOffset;
  s.concatUsesFunction = false;
  s.concatOperator = "||";
  s.boolLiteralTrue = "TRUE";
  s.boolLiteralFalse = "FALSE";
  s.supportsNullsFirstLast = true;
  s.currentTimestampExpr = "CURRENT_TIMESTAMP";
  s.coalesceFunction = "COALESCE";
  s.castTypeInt64 = "BIGINT";
  s.castTypeFloat64 = "DOUBLE PRECISION";
  s.castTypeDecimal = "NUMERIC";
  s.castTypeString = "VARCHAR";
  s.castTypeBoolean = "BOOLEAN";
  s.castTypeDate = "DATE";
  s.castTypeTimestamp = "TIMESTAMP";
  s.castTypeBinary = "BYTEA";
  s.castTypeJson = "JSONB";
}

void applyOracleFamily(DialectRenderSpec &s) noexcept {
  s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  s.pagination = PaginationStyle::OffsetFetch;
  s.concatUsesFunction = false;
  s.concatOperator = "||";
  s.boolLiteralTrue = "1";
  s.boolLiteralFalse = "0";
  s.supportsNullsFirstLast = true;
  s.currentTimestampExpr = "SYSTIMESTAMP";
  s.coalesceFunction = "COALESCE";
  s.castTypeInt64 = "NUMBER(19)";
  s.castTypeFloat64 = "BINARY_DOUBLE";
  s.castTypeDecimal = "NUMBER";
  s.castTypeString = "VARCHAR2(4000)";
  s.castTypeBoolean = "NUMBER(1)";
  s.castTypeDate = "DATE";
  s.castTypeTimestamp = "TIMESTAMP";
  s.castTypeBinary = "RAW(2000)";
  s.castTypeJson = "CLOB";
}

void applySqlServerFamily(DialectRenderSpec &s) noexcept {
  s.quoteStyle = IdentifierQuoteStyle::Bracket;
  s.pagination = PaginationStyle::TopN;
  s.concatUsesFunction = true;
  s.concatOperator = "+";
  s.boolLiteralTrue = "1";
  s.boolLiteralFalse = "0";
  s.supportsNullsFirstLast = false;
  s.currentTimestampExpr = "SYSDATETIME()";
  s.coalesceFunction = "COALESCE";
  s.castTypeInt64 = "BIGINT";
  s.castTypeFloat64 = "FLOAT";
  s.castTypeDecimal = "DECIMAL";
  s.castTypeString = "NVARCHAR(MAX)";
  s.castTypeBoolean = "BIT";
  s.castTypeDate = "DATE";
  s.castTypeTimestamp = "DATETIME2";
  s.castTypeBinary = "VARBINARY(MAX)";
  s.castTypeJson = "NVARCHAR(MAX)";
}

void applySqliteFamily(DialectRenderSpec &s) noexcept {
  s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  s.pagination = PaginationStyle::LimitOffset;
  s.offsetOnlyLimitToken = "-1";
  s.concatUsesFunction = false;
  s.concatOperator = "||";
  s.boolLiteralTrue = "1";
  s.boolLiteralFalse = "0";
  s.supportsNullsFirstLast = true;
  s.currentTimestampExpr = "CURRENT_TIMESTAMP";
  s.coalesceFunction = "COALESCE";
  s.castTypeInt64 = "INTEGER";
  s.castTypeFloat64 = "REAL";
  s.castTypeDecimal = "NUMERIC";
  s.castTypeString = "TEXT";
  s.castTypeBoolean = "INTEGER";
  s.castTypeDate = "TEXT";
  s.castTypeTimestamp = "TEXT";
  s.castTypeBinary = "BLOB";
  s.castTypeJson = "TEXT";
}

DialectRenderSpec buildRenderSpec(Dialect dialect) noexcept {
  DialectRenderSpec s = makeDefaultSpec();
  switch (dialect) {
  case Dialect::MySQL:
  case Dialect::MariaDB:
  case Dialect::OceanBase:
  case Dialect::TiDB:
    applyMySqlFamily(s);
    break;
  case Dialect::PostgreSQL:
    applyPostgresFamily(s);
    break;
  case Dialect::Oracle:
    applyOracleFamily(s);
    break;
  case Dialect::SQLite:
    applySqliteFamily(s);
    break;
  case Dialect::SQLServer:
    applySqlServerFamily(s);
    break;
  case Dialect::H2:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "JSON";
    break;
  case Dialect::Db2:
    s.pagination = PaginationStyle::FetchFirst;
    s.currentTimestampExpr = "CURRENT TIMESTAMP";
    s.castTypeString = "VARCHAR";
    s.castTypeBinary = "BLOB";
    s.castTypeJson = "CLOB";
    break;
  case Dialect::Firebird:
    s.pagination = PaginationStyle::FetchFirst;
    s.castTypeBinary = "BLOB";
    s.castTypeJson = "BLOB SUB_TYPE TEXT";
    break;
  case Dialect::Trino:
    s.pagination = PaginationStyle::OffsetFetch;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "JSON";
    break;
  case Dialect::SparkSql:
  case Dialect::Flink:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "STRING";
    s.castTypeBinary = "BINARY";
    s.castTypeJson = "STRING";
    break;
  case Dialect::GoogleSql:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "INT64";
    s.castTypeFloat64 = "FLOAT64";
    s.castTypeDecimal = "NUMERIC";
    s.castTypeString = "STRING";
    s.castTypeBoolean = "BOOL";
    s.castTypeBinary = "BYTES";
    s.castTypeJson = "JSON";
    break;
  case Dialect::Snowflake:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "NUMBER(19,0)";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeDecimal = "NUMBER";
    s.castTypeBinary = "BINARY";
    s.castTypeJson = "VARIANT";
    break;
  case Dialect::Impala:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "STRING";
    s.castTypeBinary = "BINARY";
    s.castTypeJson = "STRING";
    break;
  case Dialect::Dremio:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::Databend:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBinary = "BINARY";
    s.castTypeJson = "VARIANT";
    break;
  case Dialect::Kylin:
    s.pagination = PaginationStyle::LimitOffset;
    break;
  case Dialect::SapHana:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeString = "NVARCHAR";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "NCLOB";
    break;
  case Dialect::Phoenix:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::Informix:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "INT8";
    s.castTypeFloat64 = "FLOAT";
    s.castTypeBinary = "BYTE";
    s.castTypeJson = "JSON";
    break;
  case Dialect::Vertica:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "INT";
    s.castTypeFloat64 = "FLOAT";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::Teradata:
    s.pagination = PaginationStyle::TopN;
    s.boolLiteralTrue = "1";
    s.boolLiteralFalse = "0";
    s.castTypeFloat64 = "FLOAT";
    s.castTypeBoolean = "BYTEINT";
    s.castTypeBinary = "VARBYTE";
    s.castTypeJson = "JSON";
    break;
  case Dialect::Exasol:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::QuestDb:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "LONG";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::InfluxDb3:
  case Dialect::CnosDb:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::Tdengine:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "NCHAR";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "NCHAR";
    break;
  case Dialect::IoTDbTable:
  case Dialect::IoTDbTree:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "TEXT";
    s.castTypeBinary = "BLOB";
    s.castTypeJson = "TEXT";
    break;
  case Dialect::Ignite2:
  case Dialect::Ignite3:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    break;
  case Dialect::Access:
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    s.pagination = PaginationStyle::TopN;
    s.concatUsesFunction = false;
    s.concatOperator = "&";
    s.boolLiteralTrue = "TRUE";
    s.boolLiteralFalse = "FALSE";
    s.supportsNullsFirstLast = false;
    s.currentTimestampExpr = "NOW()";
    s.coalesceFunction = "IIF";
    s.castTypeInt64 = "LONG";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "TEXT";
    s.castTypeBoolean = "YESNO";
    s.castTypeDate = "DATETIME";
    s.castTypeTimestamp = "DATETIME";
    s.castTypeBinary = "LONGBINARY";
    s.castTypeJson = "MEMO";
    break;
  case Dialect::Iris:
  case Dialect::Cache:
    s.pagination = PaginationStyle::TopN;
    s.boolLiteralTrue = "1";
    s.boolLiteralFalse = "0";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBoolean = "BIT";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::HsqlDb:
    s.pagination = PaginationStyle::OffsetFetch;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::Derby:
    s.pagination = PaginationStyle::OffsetFetch;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBinary = "VARCHAR FOR BIT DATA";
    s.castTypeJson = "CLOB";
    break;
  case Dialect::Cassandra:
    s.pagination = PaginationStyle::LimitOffset;
    s.supportsNullsFirstLast = false;
    s.currentTimestampExpr = "toTimestamp(now())";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "TEXT";
    s.castTypeBinary = "BLOB";
    s.castTypeJson = "TEXT";
    break;
  case Dialect::MonetDb:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBinary = "BLOB";
    s.castTypeJson = "JSON";
    break;
  case Dialect::Ydb:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "Int64";
    s.castTypeFloat64 = "Double";
    s.castTypeDecimal = "Decimal";
    s.castTypeString = "Utf8";
    s.castTypeBoolean = "Bool";
    s.castTypeDate = "Date";
    s.castTypeTimestamp = "Timestamp";
    s.castTypeBinary = "String";
    s.castTypeJson = "Json";
    break;
  case Dialect::Drill:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    break;
  case Dialect::Druid:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeJson = "COMPLEX<json>";
    break;
  case Dialect::Pinot:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "LONG";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "STRING";
    s.castTypeBinary = "BYTES";
    s.castTypeJson = "STRING";
    break;
  case Dialect::Cubrid:
    s.pagination = PaginationStyle::LimitOffset;
    s.boolLiteralTrue = "1";
    s.boolLiteralFalse = "0";
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBoolean = "SMALLINT";
    s.castTypeBinary = "BIT VARYING";
    s.castTypeJson = "JSON";
    break;
  case Dialect::SqlAnywhere:
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    s.pagination = PaginationStyle::TopN;
    s.supportsNullsFirstLast = false;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeBoolean = "BIT";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "LONG VARCHAR";
    break;
  case Dialect::KsqlDb:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE";
    s.castTypeString = "STRING";
    s.castTypeBinary = "BYTES";
    s.castTypeJson = "STRING";
    break;
  case Dialect::Netezza:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "DOUBLE PRECISION";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::VoltDb:
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeFloat64 = "FLOAT";
    s.castTypeBinary = "VARBINARY";
    s.castTypeJson = "VARCHAR";
    break;
  case Dialect::CouchbaseSql:
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PaginationStyle::LimitOffset;
    s.castTypeInt64 = "NUMBER";
    s.castTypeFloat64 = "NUMBER";
    s.castTypeDecimal = "NUMBER";
    s.castTypeString = "STRING";
    s.castTypeBoolean = "BOOLEAN";
    s.castTypeJson = "OBJECT";
    break;
  case Dialect::Count:
    break;
  }
  return s;
}

const std::array<DialectRenderSpec, static_cast<std::size_t>(Dialect::Count) + 1> &
renderSpecTable() noexcept {
  static const auto table = [] {
    std::array<DialectRenderSpec, static_cast<std::size_t>(Dialect::Count) + 1> arr{};
    for (std::size_t i = 0; i <= static_cast<std::size_t>(Dialect::Count); ++i) {
      arr[i] = buildRenderSpec(static_cast<Dialect>(i));
    }
    return arr;
  }();
  return table;
}

} // namespace

std::string DialectRenderSpec::quoteIdent(std::string_view ident) const {
  return quoteWithStyle(ident, quoteStyle);
}

std::string DialectRenderSpec::quoteQualified(const std::vector<std::string_view> &parts) const {
  if (parts.empty()) return {};
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += quoteIdent(parts[i]);
  }
  return out;
}

std::string DialectRenderSpec::renderPagination(std::optional<std::int64_t> limit,
                                                std::optional<std::int64_t> offset) const {
  const bool hasLimit = limit.has_value();
  const bool hasOffset = offset.has_value() && *offset > 0;
  if (!hasLimit && !hasOffset) return {};

  switch (pagination) {
  case PaginationStyle::LimitOffset: {
    std::string out;
    if (hasLimit) {
      out += "LIMIT " + std::to_string(*limit);
      if (hasOffset) out += " OFFSET " + std::to_string(*offset);
    } else if (!offsetOnlyLimitToken.empty()) {
      out += "LIMIT ";
      out.append(offsetOnlyLimitToken.data(), offsetOnlyLimitToken.size());
      out += " OFFSET " + std::to_string(*offset);
    } else {
      out += "OFFSET " + std::to_string(*offset);
    }
    return out;
  }
  case PaginationStyle::FetchFirst: {
    std::string out;
    if (hasOffset) {
      out += "OFFSET " + std::to_string(*offset) + " ROWS";
      if (hasLimit) out.push_back(' ');
    }
    if (hasLimit) out += "FETCH FIRST " + std::to_string(*limit) + " ROWS ONLY";
    return out;
  }
  case PaginationStyle::TopN: {
    if (hasOffset) {
      std::string out = "OFFSET " + std::to_string(*offset) + " ROWS";
      if (hasLimit) out += " FETCH NEXT " + std::to_string(*limit) + " ROWS ONLY";
      return out;
    }
    return "TOP (" + std::to_string(*limit) + ")";
  }
  case PaginationStyle::OffsetFetch: {
    std::string out;
    if (hasOffset) {
      out += "OFFSET " + std::to_string(*offset) + " ROWS";
      if (hasLimit) out.push_back(' ');
    }
    if (hasLimit) out += "FETCH NEXT " + std::to_string(*limit) + " ROWS ONLY";
    return out;
  }
  }
  return {};
}

std::string DialectRenderSpec::renderBooleanLiteral(bool value) const {
  return std::string(value ? boolLiteralTrue : boolLiteralFalse);
}

std::string DialectRenderSpec::renderStringConcat(const std::vector<std::string> &parts) const {
  if (parts.empty()) return "''";
  if (parts.size() == 1) return parts.front();
  if (concatUsesFunction) {
    std::string out = "CONCAT(";
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) out += ", ";
      out += parts[i];
    }
    out.push_back(')');
    return out;
  }
  std::string out;
  const std::string_view op = concatOperator.empty() ? std::string_view("||") : concatOperator;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) {
      out.push_back(' ');
      out.append(op.data(), op.size());
      out.push_back(' ');
    }
    out += parts[i];
  }
  return out;
}

std::string_view DialectRenderSpec::canonicalTypeName(CanonicalRenderType type) const noexcept {
  switch (type) {
  case CanonicalRenderType::Int64:
    return castTypeInt64;
  case CanonicalRenderType::Float64:
    return castTypeFloat64;
  case CanonicalRenderType::Decimal:
    return castTypeDecimal;
  case CanonicalRenderType::String:
    return castTypeString;
  case CanonicalRenderType::Boolean:
    return castTypeBoolean;
  case CanonicalRenderType::Date:
    return castTypeDate;
  case CanonicalRenderType::Timestamp:
    return castTypeTimestamp;
  case CanonicalRenderType::Binary:
    return castTypeBinary;
  case CanonicalRenderType::Json:
    return castTypeJson;
  }
  return castTypeString;
}

std::string DialectRenderSpec::renderCast(std::string_view expr, CanonicalRenderType type) const {
  const std::string_view typeName = canonicalTypeName(type);
  std::string out;
  out.reserve(expr.size() + typeName.size() + 10);
  out += "CAST(";
  out.append(expr.data(), expr.size());
  out += " AS ";
  out.append(typeName.data(), typeName.size());
  out.push_back(')');
  return out;
}

std::string DialectRenderSpec::renderNullsOrder(bool nullsFirst) const {
  if (!supportsNullsFirstLast) return {};
  return nullsFirst ? "NULLS FIRST" : "NULLS LAST";
}

std::string DialectRenderSpec::renderCoalesce(std::string_view lhs, std::string_view rhs) const {
  std::string out;
  out.reserve(coalesceFunction.size() + lhs.size() + rhs.size() + 4);
  out.append(coalesceFunction.data(), coalesceFunction.size());
  out.push_back('(');
  out.append(lhs.data(), lhs.size());
  out += ", ";
  out.append(rhs.data(), rhs.size());
  out.push_back(')');
  return out;
}

const DialectRenderSpec &dialectRenderSpec(Dialect dialect) noexcept {
  const auto idx = static_cast<std::size_t>(dialect);
  const auto maxIdx = static_cast<std::size_t>(Dialect::Count);
  return renderSpecTable()[idx <= maxIdx ? idx : maxIdx];
}

const DialectRenderSpec &dialectRenderSpec(DialectProfile profile) noexcept {
  if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::Dameng) {
    static const DialectRenderSpec damengSpec = [] {
      DialectRenderSpec s = buildRenderSpec(Dialect::Oracle);
      s.castTypeString = "VARCHAR";
      s.castTypeJson = "CLOB";
      return s;
    }();
    return damengSpec;
  }
  if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::DuckDb) {
    static const DialectRenderSpec duckDbSpec = [] {
      DialectRenderSpec s = buildRenderSpec(Dialect::PostgreSQL);
      s.castTypeFloat64 = "DOUBLE";
      s.castTypeBinary = "BLOB";
      s.castTypeJson = "JSON";
      return s;
    }();
    return duckDbSpec;
  }
  if (profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::ClickHouse) {
    static const DialectRenderSpec chSpec = [] {
      DialectRenderSpec s = buildRenderSpec(Dialect::MySQL);
      s.offsetOnlyLimitToken = "";
      s.supportsNullsFirstLast = true;
      s.castTypeInt64 = "Int64";
      s.castTypeFloat64 = "Float64";
      s.castTypeDecimal = "Decimal64(2)";
      s.castTypeString = "String";
      s.castTypeBoolean = "Bool";
      s.castTypeDate = "Date";
      s.castTypeTimestamp = "DateTime";
      s.castTypeBinary = "String";
      s.castTypeJson = "JSON";
      return s;
    }();
    return chSpec;
  }
  return dialectRenderSpec(profile.dialect);
}

} // namespace quesail::sql::compiler
