#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/mysql_numeric.hpp"

#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

BasicTypeSpec<std::vector<std::string>> lowerTypeSpec(
    const Compilation &c, const BasicTypeSpec<QualifiedName> &t) {
  BasicTypeSpec<std::vector<std::string>> out;
  for (const auto &part : t.name) {
    out.name.push_back(
        canonicalIdentifier(c.dialect, compilationIdent(c, part.identifier), part.quoted));
    out.nameQuoted.push_back(part.quoted);
  }
  out.arguments = t.arguments;
  out.modifiers = t.modifiers;
  out.lengthSemantics = t.lengthSemantics;
  out.intervalType = t.intervalType;
  out.arrayDimensions = t.arrayDimensions;
  out.h2ArrayCardinalities = t.h2ArrayCardinalities;
  out.origin = t.origin;
  out.anchor = t.anchor;
  out.firebirdArrayBounds = t.firebirdArrayBounds;
  out.firebirdLegacyFloatPrecision = t.firebirdLegacyFloatPrecision;
  if (t.sqlServerXml) {
    auto xml = std::make_shared<BasicSqlServerXmlType<std::vector<std::string>>>();
    xml->mode = t.sqlServerXml->mode;
    for (const auto &part : t.sqlServerXml->collection)
      xml->collection.push_back(
          canonicalIdentifier(c.dialect, compilationIdent(c, part.identifier), part.quoted));
    out.sqlServerXml = std::move(xml);
  }
  if (t.structured) {
    using Structured = BasicTypeSpec<std::vector<std::string>>::Structured;
    auto structure = std::make_shared<Structured>();
    structure->olapDialect = t.structured->olapDialect;
    structure->fieldComments = t.structured->fieldComments;
    structure->kind = t.structured->kind;
    for (const auto &field : t.structured->fields)
      structure->fields.push_back(lowerTypeSpec(c, field));
    for (const auto &name : t.structured->names) {
      auto &parts = structure->names.emplace_back();
      for (const auto &part : name)
        parts.push_back(
            canonicalIdentifier(c.dialect, compilationIdent(c, part.identifier), part.quoted));
    }
    out.structured = std::move(structure);
  }
  return out;
}

std::vector<std::size_t> relationLeaves(const ModelStatement &query, RelationId root,
                                        const std::function<void()> &checkCancellation) {
  std::vector<std::size_t> result;
  std::vector<RelationId> work{root};
  while (!work.empty()) {
    checkCancellation();
    const auto id = work.back();
    work.pop_back();
    const auto &relation = query.relations.at(id - 1);
    if (!relation.left) {
      result.push_back(relation.table);
    } else {
      work.push_back(relation.right);
      work.push_back(relation.left);
    }
  }
  return result;
}

ValueType typeCategory(const std::vector<std::string> &name, Dialect dialect) {
  if (name.size() != 1)
    return ValueType::Unknown;
  const auto spelling = asciiUpper(name[0]);
  const auto n = isMySqlDialect(dialect) ? mysqlNumericBase(spelling) : std::string_view(spelling);
  if (isMySqlDialect(dialect) && n == "DEC")
    return ValueType::Decimal;
  for (auto word : {"INT", "INTEGER", "SMALLINT", "BIGINT", "TINYINT", "MEDIUMINT",
                    "PLS_INTEGER", "BINARY_INTEGER", "INT2", "INT4", "INT8"})
    if (n == word)
      return ValueType::Integer;
  for (auto word : {"DECIMAL", "NUMERIC", "NUMBER", "FLOAT", "DOUBLE", "REAL",
                    "DOUBLE PRECISION", "BINARY_FLOAT", "BINARY_DOUBLE",
                    "MONEY", "SMALLMONEY"})
    if (n == word)
      return ValueType::Decimal;
  for (auto word : {"CHAR", "VARCHAR", "VARCHAR2", "NVARCHAR", "NVARCHAR2", "NCHAR", "TEXT",
                    "NTEXT", "CLOB", "NCLOB", "CHARACTER", "CHARACTER VARYING"})
    if (n == word)
      return ValueType::String;
  if (n == "BIT" && dialect == Dialect::SQLServer)
    return ValueType::Integer;
  if (n == "BOOL" || n == "BOOLEAN")
    return ValueType::Boolean;
  for (auto word : {"BINARY", "VARBINARY", "BLOB", "BYTEA", "RAW", "IMAGE", "BIT"})
    if (n == word)
      return ValueType::Binary;
  return ValueType::Unknown;
}

ColumnDefinition declaredColumn(
    const BasicColumnSpec<std::string, std::vector<std::string>> &syntax, Dialect dialect) {
  return declaredColumn(syntax, DialectProfile{dialect});
}

ColumnDefinition declaredColumn(
    const BasicColumnSpec<std::string, std::vector<std::string>> &syntax, DialectProfile profile) {
  const auto dialect = profile.dialect;
  ColumnDefinition column;
  column.name = syntax.name;
  column.sqlServerComputed = dialect == Dialect::SQLServer && syntax.generated != 0;
  column.cqlStatic = syntax.cqlStatic;
  column.cnosDbRole = syntax.cnosDbRole;
  column.db2iSystemColumn = syntax.db2iSystemColumn;
  if (profile.extension == SqlExtension::MySqlNdb) {
    column.mysqlNdbBit = !syntax.type.name.empty() && asciiUpper(syntax.type.name.back()) == "BIT";
    column.mysqlNdbVirtual = syntax.generated && !syntax.stored;
    column.mysqlNdbExplicitDisk =
        syntax.mysqlNdbStorage && syntax.mysqlNdbStorage->medium == MySqlNdbStorageMedium::Disk;
  }
  if (hasFeatureGrammar(profile, SqlFeature::MySqlGeneratedColumns)) {
    if (syntax.generated)
      column.mysqlGenerated =
          syntax.stored ? MySqlGeneratedStorage::Stored : MySqlGeneratedStorage::Virtual;
    column.mysqlAutoIncrement = syntax.identity == IdentityKind::AutoIncrement;
  }
  column.hidden = syntax.visibility && !syntax.visibility->visible;
  if (dialect == Dialect::Flink)
    column.writable =
        !syntax.generated && !(syntax.flinkMetadata && syntax.flinkMetadata->virtualColumn);
  if (dialect == Dialect::H2)
    column.writable = !syntax.generated;
  if (dialect == Dialect::Derby) {
    column.derbyGeneratedExpression = syntax.generated != 0;
    column.derbyIdentityAlways = syntax.identity == IdentityKind::GeneratedAlways;
  }
  if (dialect == Dialect::PostgreSQL) {
    column.postgresModifiersKnown = profile.extension == SqlExtension::None;
    column.postgresGenerated = PostgresGeneratedStorage::Ordinary;
    if (syntax.generated) {
      column.postgresGenerated =
          syntax.stored ? PostgresGeneratedStorage::Stored : PostgresGeneratedStorage::Virtual;
      if (profile.extension == SqlExtension::SpannerPostgres)
        column.writable = false;
    }
  }
  column.type = syntax.type.arrayDimensions ? ValueType::Unknown
                                             : typeCategory(syntax.type.name, dialect);
  auto type = resolveDeclaredType(syntax.type, profile).type;
  if (syntax.hsqlDbBoundary) {
    column.hsqlDbBoundary = syntax.hsqlDbBoundary->role;
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::With;
    type.precision = 6;
  }
  if (profile.extension == SqlExtension::AuroraDsql && type.family == TypeFamily::Decimal &&
      syntax.type.arguments.empty() && !type.arrayDimensions) {
    type.precision = 18;
    type.scale = 6;
  }
  if (profile.extension == SqlExtension::Vastbase || profile.extension == SqlExtension::SapAse ||
      profile.extension == SqlExtension::Yellowbrick ||
      profile.extension == SqlExtension::Babelfish || profile.extension == SqlExtension::SapIq ||
      profile.extension == SqlExtension::Dameng || dialect == Dialect::H2)
    column.type = valueCategory(type);
  if (profile.extension == SqlExtension::Babelfish && type.flavor == "rowversion")
    column.writable = false;
  if (type.flavor == "spanner-commit-timestamp")
    column.type = valueCategory(type);
  type.nullability = syntax.nullable ? (*syntax.nullable ? Nullability::Nullable
                                                         : Nullability::NotNull)
                     : dialect == Dialect::SQLServer ? Nullability::Unknown
                                                     : Nullability::Nullable;
  column.nonNullKnown = syntax.nullable && !*syntax.nullable;
  if (syntax.auroraDsqlIdentity) {
    column.nonNullKnown = true;
    type.nullability = Nullability::NotNull;
  }
  for (const auto &key : syntax.constraints) {
    if (key.kind == ConstraintKind::PrimaryKey && dialect != Dialect::Netezza &&
        profile.extension != SqlExtension::Spanner) {
      const bool sqliteInteger = dialect == Dialect::SQLite && syntax.type.name.size() == 1 &&
                                 asciiUpper(syntax.type.name[0]) == "INTEGER" &&
                                 syntax.type.arguments.empty() &&
                                 (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
      if (key.deferrable != true && (dialect != Dialect::SQLite || sqliteInteger))
        type.nullability = Nullability::NotNull;
      else if (dialect != Dialect::SQLite && !column.nonNullKnown)
        type.nullability = Nullability::Unknown;
    }
  }
  type.collation = syntax.collation;
  type.characterSet = syntax.characterSet;
  column.sqlType = std::make_shared<const SqlType>(std::move(type));
  return column;
}

} // namespace quesail::sql::compiler
