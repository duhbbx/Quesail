#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/mysql_numeric.hpp"

#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

void pushTypeName(BasicTypeSpec<std::vector<std::string>> &t, Dialect d, const std::string &raw, bool quoted) {
  t.name.push_back(canonicalIdentifier(d, raw, quoted));
  t.nameQuoted.push_back(quoted);
}

void setTypeName(BasicTypeSpec<std::vector<std::string>> &t, Dialect d, const QualifiedName &parts) {
  t.name.clear();
  t.nameQuoted.clear();
  t.name.reserve(parts.size());
  t.nameQuoted.reserve(parts.size());
  for (const auto &part : parts)
    pushTypeName(t, d, part.text, part.quoted);
}

QualifiedName typeNameAsQualified(const BasicTypeSpec<std::vector<std::string>> &t) {
  QualifiedName out;
  out.reserve(t.name.size());
  for (std::size_t i = 0; i < t.name.size(); ++i)
    out.push_back({t.name[i], t.isQuoted(i), t.origin});
  return out;
}

ModelExpression makeExpr(ExprKind kind, SourceRange origin, std::string value,
                         QualifiedName name, std::vector<ExprId> operands) {
  ModelExpression e;
  e.kind = kind;
  e.origin = origin;
  e.value = std::move(value);
  e.operands = std::move(operands);
  if (!name.empty()) {
    e.name.reserve(name.size());
    e.nameQuoted.reserve(name.size());
    auto ranges = std::make_shared<std::vector<SourceRange>>();
    ranges->reserve(name.size());
    for (auto &part : name) {
      e.name.push_back(std::move(part.text));
      e.nameQuoted.push_back(part.quoted);
      ranges->push_back(part.range);
    }
    e.extraMut().parseNameRanges = std::move(ranges);
  }
  return e;
}

QualifiedName exprNameAsQualified(const ModelExpression &e) {
  QualifiedName out;
  out.reserve(e.name.size());
  for (std::size_t i = 0; i < e.name.size(); ++i)
    out.push_back({e.name[i], i < e.nameQuoted.size() && e.nameQuoted[i], e.nameRange(i)});
  return out;
}

std::vector<std::string> canonicalNames(Dialect d, const std::vector<NamePart> &parts) {
  std::vector<std::string> out;
  out.reserve(parts.size());
  for (const auto &p : parts) out.push_back(canonicalIdentifier(d, p.text, p.quoted));
  return out;
}

void setTableName(ModelTable &t, Dialect d, const QualifiedName &parts) {
  t.name = canonicalNames(d, parts);
  t.nameFrontQuoted = !parts.empty() && parts.front().quoted;
  t.sourceNameOrigin = parts.empty() ? SourceRange{} : SourceRange{parts.front().range.begin, parts.back().range.end};
}

void setTableAlias(ModelTable &t, Dialect d, const NamePart &a) {
  t.alias = canonicalIdentifier(d, a.text, a.quoted);
  t.aliasOrigin = a.range;
}

void setDdlName(ModelDdl &d, Dialect dialect, const QualifiedName &parts) {
  d.name = canonicalNames(dialect, parts);
  d.nameOrigin = parts.empty() ? SourceRange{} : SourceRange{parts.front().range.begin, parts.back().range.end};
}

void setDdlIndexedTable(ModelDdl &d, Dialect dialect, const QualifiedName &parts) {
  d.indexedTable = canonicalNames(dialect, parts);
  if (!parts.empty())
    d.parseOrigins.ensure().indexedTable = {parts.front().range.begin, parts.back().range.end};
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
  const auto st = syntaxDialectTraits(dialect);
  const auto n = st.isMySql ? mysqlNumericBase(spelling) : std::string_view(spelling);
  if (st.isMySql && n == "DEC")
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
  if (n == "BIT" && st.isSqlServer)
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
  const auto st = syntaxDialectTraits(profile);
  ColumnDefinition column;
  column.name = syntax.name;
  column.sqlServerComputed = st.isSqlServer && syntax.generated != 0;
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
  if (st.isFlink)
    column.writable =
        !syntax.generated && !(syntax.flinkMetadata && syntax.flinkMetadata->virtualColumn);
  if (st.isH2)
    column.writable = !syntax.generated;
  if (st.isDerby) {
    column.derbyGeneratedExpression = syntax.generated != 0;
    column.derbyIdentityAlways = syntax.identity == IdentityKind::GeneratedAlways;
  }
  if (st.isPostgres) {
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
      profile.extension == SqlExtension::Dameng || st.isH2)
    column.type = valueCategory(type);
  if (profile.extension == SqlExtension::Babelfish && type.flavor == "rowversion")
    column.writable = false;
  if (type.flavor == "spanner-commit-timestamp")
    column.type = valueCategory(type);
  type.nullability = syntax.nullable ? (*syntax.nullable ? Nullability::Nullable
                                                         : Nullability::NotNull)
                     : st.isSqlServer ? Nullability::Unknown
                                      : Nullability::Nullable;
  column.nonNullKnown = syntax.nullable && !*syntax.nullable;
  if (syntax.auroraDsqlIdentity) {
    column.nonNullKnown = true;
    type.nullability = Nullability::NotNull;
  }
  for (const auto &key : syntax.constraints) {
    if (key.kind == ConstraintKind::PrimaryKey && !st.isNetezza &&
        profile.extension != SqlExtension::Spanner) {
      const bool sqliteInteger = st.isSqlite && syntax.type.name.size() == 1 &&
                                 asciiUpper(syntax.type.name[0]) == "INTEGER" &&
                                 syntax.type.arguments.empty() &&
                                 (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
      if (key.deferrable != true && (!st.isSqlite || sqliteInteger))
        type.nullability = Nullability::NotNull;
      else if (!st.isSqlite && !column.nonNullKnown)
        type.nullability = Nullability::Unknown;
    }
  }
  type.collation = syntax.collation;
  type.characterSet = syntax.characterSet;
  column.sqlType = std::make_shared<const SqlType>(std::move(type));
  return column;
}

} // namespace quesail::sql::compiler
