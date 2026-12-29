#include "quesail/sql/compiler/mysql_numeric.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "printer_internal.hpp"

namespace quesail::sql::compiler::printer_detail {

void Printer::postgresIndexOptions(
    const std::vector<ConflictTarget<std::vector<std::string>>::Option> &options, bool storage,
    const CockroachIndexSyntax *shards) {
  put(" (");
  separated(options, [&](const auto &option) {
    if (option.name.size() > 2) fail("invalid PostgreSQL index option name", DiagnosticCode::InvalidQueryShape);
    name(option.name);
    if (storage && option.argument.kind == TokenKind::End) return;
    put(" = ");
    const auto value = std::string_view(option.argument.value);
    switch (option.argument.kind) {
    case TokenKind::Number: {
      const auto absolute = !value.empty() && (value.front() == '+' || value.front() == '-') ? value.substr(1) : value;
      if (!numeric(absolute)) fail("invalid PostgreSQL index option number", DiagnosticCode::InvalidQueryShape);
      put(value);
      break;
    }
    case TokenKind::String: literal(option.argument.value); break;
    case TokenKind::Word: identifier(canonicalIdentifier(dialect, option.argument.value, false)); break;
    case TokenKind::Identifier: identifier(option.argument.value); break;
    default: fail("invalid PostgreSQL index option", DiagnosticCode::InvalidQueryShape);
    }
  });
  if (shards && shards->hashSharded) {
    bool separator = !options.empty();
    if (shards->bucketCount && !shards->legacyBucketCount) {
      if (separator) put(", ");
      put("bucket_count = " + std::to_string(*shards->bucketCount));
      separator = true;
    }
    if (!shards->shardColumns.empty()) {
      if (separator) put(", ");
      put("shard_columns = (");
      separated(shards->shardColumns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  }
  put(")");
}
void Printer::type(const BasicTypeSpec<std::vector<std::string>> &t, std::size_t depth) {
  if (t.arrayDimensions < 0 || t.arrayDimensions > 128)
    fail("invalid array dimensions", DiagnosticCode::ResourceLimit);
  if ((!t.firebirdArrayBounds.empty() && !dialectPrinterTraits(dialect).isFirebirdEngine) ||
      (t.arrayDimensions && dialectPrinterTraits(dialect).isFirebirdEngine && t.firebirdArrayBounds.empty()))
    fail("Firebird array declarations require native lower and upper bounds");
  const bool starRocks = dialect == referenceEngineDialect(CoreReferenceEngine::MySql) && targetExtension == SqlExtension::StarRocks &&
      program.sourceDialect == dialect && program.sourceExtension == targetExtension;
  const bool doris = dialect == referenceEngineDialect(CoreReferenceEngine::MySql) && isDorisGrammar(targetExtension) &&
      program.sourceDialect == dialect && program.sourceExtension == targetExtension;
  const std::size_t levels = std::size_t(t.arrayDimensions) + (t.structured ? 1u : 0u);
  if (doris && depth + levels > std::min<std::size_t>(detail::dorisCollectionLimit, options.maxNesting))
    fail("Doris 集合类型嵌套超过限制", DiagnosticCode::ResourceLimit);
  if (starRocks || doris)
    for (int i = 0; i < t.arrayDimensions; ++i) put("ARRAY<");
  if (trino())
    for (int i = 0; i < t.arrayDimensions; ++i) put("ARRAY(");
  if (t.name.empty()) {
    if (sqlite())
      return;
    fail("column type is missing", DiagnosticCode::InvalidQueryShape);
  }
  if (t.structured) {
    if (isOlapExtension(t.structured->olapDialect)) {
      if (!(starRocks || doris) || t.structured->olapDialect != targetExtension)
        fail("集合类型要求保留原数据库方言");
      if (depth >= std::min<std::size_t>(32, options.maxNesting))
        fail("collection type generation nesting limit exceeded", DiagnosticCode::ResourceLimit);
      const auto &shape = *t.structured;
      const bool map = shape.kind == StructuredTypeKind::Map;
      if (map ? shape.fields.size() != 2 || !shape.names.empty() :
          shape.kind != StructuredTypeKind::Row || shape.fields.empty() || shape.names.size() != shape.fields.size())
        fail("集合类型成员结构无效", DiagnosticCode::InvalidQueryShape);
      if (!shape.fieldComments.empty() && (!doris || map || shape.fieldComments.size() > shape.fields.size()))
        fail("集合类型字段注释位置无效", DiagnosticCode::InvalidQueryShape);
      put(map ? "MAP<" : "STRUCT<");
      for (std::size_t i = 0; i < shape.fields.size(); ++i) {
        tick();
        if (i) put(", ");
        if (!map) {
          if (shape.names[i].size() != 1) fail("STRUCT 需要字段名称");
          name(shape.names[i]);
          put(doris ? ": " : " ");
        }
        type(shape.fields[i], depth + levels);
        if (i < shape.fieldComments.size() && shape.fieldComments[i]) {
          put(" COMMENT ");
          literal(*shape.fieldComments[i]);
        }
      }
      for (int i = 0; i <= t.arrayDimensions; ++i) put(">");
      return;
    }
    if (isCubridCollection(t.structured->kind)) {
      if (!dialectPrinterTraits(dialect).isCubridEngine || program.sourceDialect != dialect)
        fail("CUBRID collection types require native emission");
      if (depth >= std::min<std::size_t>(32, options.maxNesting))
        fail("collection type generation nesting limit exceeded", DiagnosticCode::ResourceLimit);
      put(asciiUpper(structuredTypeKindName(t.structured->kind)));
      if (!t.structured->fields.empty()) {
        put("(");
        for (std::size_t index = 0; index < t.structured->fields.size(); ++index) {
          tick();
          if (index) put(", ");
          type(t.structured->fields[index], depth + 1);
        }
        put(")");
      }
      return;
    }
    if (!trino() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Trino))
      fail("structured MAP and ROW types require Trino emission");
    if (depth >= std::min<std::size_t>(32, options.maxNesting))
      fail("structured type generation nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto &shape = *t.structured;
    const bool map = shape.kind == StructuredTypeKind::Map;
    if ((map && (shape.fields.size() != 2 || !shape.names.empty())) ||
        (!map && (shape.fields.empty() || shape.fields.size() != shape.names.size())))
      fail("invalid Trino structured type", DiagnosticCode::InvalidQueryShape);
    put(map ? "MAP(" : "ROW(");
    for (std::size_t index = 0; index < shape.fields.size(); ++index) {
      tick();
      if (index) put(", ");
      if (!map && !shape.names[index].empty()) {
        identifier(shape.names[index].front());
        put(" ");
      }
      type(shape.fields[index], depth + 1);
    }
    put(")");
    for (int i = 0; i < t.arrayDimensions; ++i) put(")");
    return;
  }
  static const std::unordered_set<std::string> builtins = {"INT",
                                                           "INTEGER",
                                                           "SMALLINT",
                                                           "BIGINT",
                                                           "TINYINT",
                                                           "MEDIUMINT",
                                                           "DECIMAL",
                                                           "NUMERIC",
                                                           "NUMBER",
                                                           "FLOAT",
                                                           "REAL",
                                                           "DOUBLE",
                                                           "BOOLEAN",
                                                           "BOOL",
                                                           "BIT",
                                                           "CHAR",
                                                           "CHARACTER",
                                                           "VARCHAR",
                                                           "VARCHAR2",
                                                           "NVARCHAR",
                                                           "NVARCHAR2",
                                                           "NCHAR",
                                                           "TEXT",
                                                           "TINYTEXT",
                                                           "MEDIUMTEXT",
                                                           "LONGTEXT",
                                                           "BINARY",
                                                           "VARBINARY",
                                                           "BLOB",
                                                           "TINYBLOB",
                                                           "MEDIUMBLOB",
                                                           "LONGBLOB",
                                                           "BYTEA",
                                                           "DATE",
                                                           "TIME",
                                                           "TIMESTAMP",
                                                           "TIMESTAMPTZ",
                                                           "DATETIME",
                                                           "DATETIME2",
                                                           "SMALLDATETIME",
                                                           "DATETIMEOFFSET",
                                                           "INTERVAL",
                                                           "JSON",
                                                           "JSONB",
                                                           "UUID",
                                                           "UNIQUEIDENTIFIER",
                                                           "XML",
                                                           "MONEY",
                                                           "SMALLMONEY",
                                                           "SERIAL",
                                                           "BIGSERIAL",
                                                           "SMALLSERIAL",
                                                           "ENUM",
                                                           "SET",
                                                           "CLOB",
                                                           "NCLOB",
                                                           "RAW",
                                                           "LONG",
                                                           "YEAR", "POINT", "LINESTRING", "POLYGON", "MULTIPOINT", "MULTILINESTRING", "MULTIPOLYGON", "GEOMETRYCOLLECTION", "INTERVAL", "ROWVERSION", "SIGNED", "UNSIGNED", "INT2", "INT4", "INT8", "DEC", "TIMETZ", "BINARY_FLOAT", "BINARY_DOUBLE", "PLS_INTEGER", "BINARY_INTEGER", "SIMPLE_INTEGER"};
  auto upper = [](std::string value) {
    for (auto &ch : value)
      if (ch >= 'a' && ch <= 'z')
        ch -= 32;
    return value;
  };
  static const std::unordered_set<std::string> tidbNames{
      "VARCHARACTER","VECTOR","SQL_TSI_YEAR"};
  const auto spelling=t.name.size()==1?upper(t.name.front()):std::string{};
  const bool plainName = t.name.size() == 1 && (t.nameQuoted.empty() || !t.nameQuoted.front());
  const bool nativeFloatPrecision = firebird() && plainName && spelling == "FLOAT" && !t.arguments.empty();
  if (nativeFloatPrecision) {
    const auto resolved = resolveDeclaredType(t, dialect);
    if (!resolved.error.empty() || !resolved.type.bits) fail("invalid Firebird FLOAT precision", DiagnosticCode::InvalidQueryShape);
    put(resolved.type.bits == 32 ? "FLOAT" : "DOUBLE PRECISION");
  } else if (plainName &&
      (builtins.count(spelling) || (dialect==referenceEngineDialect(CoreReferenceEngine::Postgres) && (spelling=="FLOAT4" || spelling=="FLOAT8")) ||
       (targetExtension == SqlExtension::CockroachDb && (spelling == "STRING" || spelling == "BYTES" || spelling == "INT64" || spelling == "VECTOR")) ||
       (firebird() && (spelling == "INT128" || spelling == "DECFLOAT")) ||
       (starRocks && (spelling == "STRING" || spelling == "LARGEINT" || spelling == "HLL" ||
                      spelling == "BITMAP" || spelling == "PERCENTILE" || spelling == "VARBINARY")) ||
       (doris && detail::dorisSignatureType(spelling)) ||
       (mysql() && mysqlNumericBase(spelling) != spelling) ||
       (dialectPrinterTraits(dialect).isTiDbEngine && tidbNames.count(spelling))))
    put(spelling);
  else {
    auto resolved=t.name;
    for(std::size_t i=0;i<resolved.size();++i)resolved[i]=canonicalIdentifier(dialect,resolved[i],i<t.nameQuoted.size() && t.nameQuoted[i]);
    name(resolved);
  }
  if (t.sqlServerXml) {
    const auto &xml = *t.sqlServerXml;
    if (!mssql() || program.sourceDialect != dialect)
      fail("typed XML schema collections require native SQL Server emission");
    put("(");
    if (xml.mode == SqlServerXmlMode::Document) put("DOCUMENT ");
    else if (xml.mode == SqlServerXmlMode::Content) put("CONTENT ");
    name(xml.collection);
    put(")");
  }
  if(t.intervalType) {
    const auto &s=*t.intervalType;
    if(upper(t.name.back())!="INTERVAL" || t.name.size()!=1 || (!t.nameQuoted.empty() && t.nameQuoted[0]) || !t.arguments.empty())fail("invalid structured interval type");
    if (const auto error = dameng() ? validateDamengInterval(s) : validateIntervalSpec(s, dialect); !error.empty()) fail(error, DiagnosticCode::InvalidQueryShape);
    if ((trino() || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino)) && program.sourceDialect != dialect)
      fail("Trino interval types require native field range and precision semantics");
    if (trino() && (s.leadingPrecision || s.fractionalPrecision) &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoIntervalPrecision))
      fail("Trino interval precision requires release 484 or newer", DiagnosticCode::UnsupportedVersion);
    if(oracle() && !dameng() && !((s.leading==IntervalField::Year && s.trailing==IntervalField::Month) || (s.leading==IntervalField::Day && s.trailing==IntervalField::Second)))fail("invalid Oracle interval type range");
    if(s.prefixPrecision)put("("+std::to_string(*s.fractionalPrecision)+")");
    if(s.leading!=IntervalField::None) {
      put(std::string(" ")+intervalFieldName(s.leading));
      const bool combined = (h2() || trino() || dameng()) && s.leading == IntervalField::Second && s.leadingPrecision && s.fractionalPrecision;
      if(s.leadingPrecision) {
        put("("+std::to_string(*s.leadingPrecision));
        if(combined)put(","+std::to_string(*s.fractionalPrecision));
        put(")");
      }
      if(s.trailing!=IntervalField::None)put(std::string(" TO ")+intervalFieldName(s.trailing));
      if(s.fractionalPrecision && !s.prefixPrecision && !combined)put("("+std::to_string(*s.fractionalPrecision)+")");
    }
  }
  for (const auto &modifier : t.modifiers)
    if (modifier == "PRECISION" || modifier == "VARYING") {
      put(" ");
      put(modifier);
    }
  if (!nativeFloatPrecision && !t.arguments.empty()) {
    put("(");
    separated(t.arguments, [&](const auto &a) {
      if (a.kind == TokenKind::String)
        literal(a.value);
      else if (a.kind == TokenKind::Number && (numeric(a.value) ||
               (!a.value.empty() && (a.value.front()=='-' || a.value.front()=='+') && numeric(std::string_view(a.value).substr(1)))))
        put(a.value);
      else if ((upper(a.value) == "MAX" && mssql()) ||
               (a.value == "*" && oracle()))
        put(upper(a.value));
      else
        fail("unsupported type argument");
    });
    if (t.lengthSemantics) {
      if (!oracle() ||
          (*t.lengthSemantics != "CHAR" && *t.lengthSemantics != "BYTE"))
        fail("invalid Oracle length semantics");
      put(" ");
      put(*t.lengthSemantics);
    }
    put(")");
  }
  for (const auto &modifier : t.modifiers)
    if (modifier != "PRECISION" && modifier != "VARYING") {
      static const std::unordered_set<std::string> allowed = {
          "UNSIGNED", "ZEROFILL", "WITH TIME ZONE", "WITHOUT TIME ZONE",
          "WITH LOCAL TIME ZONE"};
      if (!allowed.count(modifier) && !(dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && modifier == "SIGNED"))
        fail("unsupported type modifier");
      put(" ");
      put(modifier);
    }
  if (!t.h2ArrayCardinalities.empty() && dialect != referenceEngineDialect(CoreReferenceEngine::H2))
    fail("H2 array declarations require native cardinality and element semantics");
  if (!t.firebirdArrayBounds.empty()) {
    const char *separator = "[";
    for (const auto &bounds : t.firebirdArrayBounds) {
      put(separator);
      put(std::to_string(bounds.first) + ":" + std::to_string(bounds.second));
      separator = ", ";
    }
    put("]");
    return;
  }
  for (int i = 0; i < t.arrayDimensions; ++i) {
    if (starRocks || doris) {
      put(">");
    } else if (trino()) {
      put(")");
    } else if (dialect == referenceEngineDialect(CoreReferenceEngine::H2)) {
      put(" ARRAY");
      if (std::size_t(i) < t.h2ArrayCardinalities.size() && t.h2ArrayCardinalities[i]) {
        put("[" + std::to_string(*t.h2ArrayCardinalities[i]) + "]");
      }
    } else {
      put("[]");
    }
  }
}
void Printer::constraint(
    const ModelStatement &q,
    const BasicConstraint<std::string, std::vector<std::string>> &k,
    bool inlineColumn) {
  if (!k.yugabyteKeyOrder.empty())
    fail("target has no proven mapping for YugabyteDB primary key sharding");
  const auto &postgres = k.postgres;
  if (postgres && (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension)))
    fail("constraint options require native PostgreSQL semantics");
  const auto keyColumns = [&](const auto &columns, bool withoutOverlaps, bool period) {
    put(" (");
    for (std::size_t i = 0; i < columns.size(); ++i) {
      if (i) put(", ");
      const bool last = i + 1 == columns.size();
      if (last && period) put("PERIOD ");
      identifier(columns[i]);
      if (last && withoutOverlaps) put(" WITHOUT OVERLAPS");
    }
    put(")");
  };
  if (k.name) {
    put("CONSTRAINT ");
    identifier(*k.name);
    put(" ");
  }
  switch (k.kind) {
  case ConstraintKind::PrimaryKey:
    if (dameng() && k.clustering != PrimaryKeyClustering::Unspecified) {
      if (program.sourceExtension != SqlExtension::Dameng)
        fail("target cannot preserve source primary key clustering");
      put(k.clustering == PrimaryKeyClustering::Clustered ? "CLUSTER " : "NOT CLUSTER ");
    }
    put("PRIMARY KEY");
    break;
  case ConstraintKind::Unique:
    put("UNIQUE");
    if (postgres && postgres->nullsNotDistinct)
      put(*postgres->nullsNotDistinct ? " NULLS NOT DISTINCT" : " NULLS DISTINCT");
    break;
  case ConstraintKind::ForeignKey:
    if (!inlineColumn)
      put("FOREIGN KEY");
    break;
  case ConstraintKind::Check:
    put("CHECK ("); expr(q, k.check); put(")");
    if (postgres && postgres->noInherit) put(" NO INHERIT");
    if (dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile && k.notEnforced) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
        fail("target cannot preserve MySQL CHECK NOT ENFORCED");
      put(" NOT ENFORCED");
    } break;
  case ConstraintKind::Exclude: put("EXCLUDE"); if (postgres && postgres->excludeClause) { put(" "); put(*postgres->excludeClause); } if (k.check) { put(" WHERE ("); expr(q, k.check); put(")"); } break;
  }
  if (mssql() && k.clustering != PrimaryKeyClustering::Unspecified) {
    if (program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer))
      fail("target cannot preserve the source primary key clustering");
    put(k.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
  }
  if (k.sqlServerHashBuckets) {
    if (!mssql() || program.sourceDialect != dialect) fail("hash constraints require native Transact-SQL");
    put(" HASH");
  }
  if (!k.sqlServerKeyDescending.empty()) {
    if (!mssql() || inlineColumn || k.columns.size() != k.sqlServerKeyDescending.size())
      fail("ordered constraint keys require native Transact-SQL");
    put(" (");
    for (std::size_t i = 0; i < k.columns.size(); ++i) {
      if (i) put(", ");
      identifier(k.columns[i]);
      if (const auto order = k.sqlServerKeyDescending[i]) put(*order ? " DESC" : " ASC");
    }
    put(")");
  } else if (k.kind != ConstraintKind::Check && k.kind != ConstraintKind::Exclude && !inlineColumn) {
    if (k.columns.empty())
      fail("constraint has no columns", DiagnosticCode::InvalidQueryShape);
    keyColumns(k.columns, postgres && postgres->withoutOverlaps, postgres && postgres->period);
  }
  if (k.sqlServerHashBuckets) put(" WITH (BUCKET_COUNT = " + std::to_string(k.sqlServerHashBuckets->count) + ")");
  if (k.sqlServerIgnoreDuplicateKeys) {
    if (!mssql() || program.sourceDialect != dialect) fail("IGNORE_DUP_KEY requires native Transact-SQL");
    put(*k.sqlServerIgnoreDuplicateKeys ? " WITH (IGNORE_DUP_KEY = ON)" : " WITH (IGNORE_DUP_KEY = OFF)");
  }
  if (!mssql() && !dameng() && k.clustering != PrimaryKeyClustering::Unspecified) {
    if (!dialectPrinterTraits(dialect).isTiDbEngine || k.kind != ConstraintKind::PrimaryKey || program.sourceExtension == SqlExtension::Dameng)
      fail("target cannot preserve source primary key clustering");
    put(k.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
  }
  if (k.kind == ConstraintKind::ForeignKey) {
    if (!inlineColumn)
      put(" ");
    put("REFERENCES ");
    name(k.referencedTable);
    if (!k.referencedColumns.empty()) keyColumns(k.referencedColumns, false, postgres && postgres->referencedPeriod);
    if (postgres && postgres->match != PgForeignKeyMatch::Default)
      put(postgres->match == PgForeignKeyMatch::Full ? " MATCH FULL" : " MATCH SIMPLE");
    auto action = [&](ReferenceAction a, const char *event) {
      if (a == ReferenceAction::None)
        return;
      put(" ON ");
      put(event);
      put(" ");
      switch (a) {
      case ReferenceAction::NoAction:
        put("NO ACTION");
        break;
      case ReferenceAction::Restrict:
        put("RESTRICT");
        break;
      case ReferenceAction::Cascade:
        put("CASCADE");
        break;
      case ReferenceAction::SetNull:
        put("SET NULL");
        break;
      case ReferenceAction::SetDefault:
        put("SET DEFAULT");
        break;
      default:
        fail("invalid reference action", DiagnosticCode::InvalidQueryShape);
      }
    };
    action(k.onDelete, "DELETE");
    action(k.onUpdate, "UPDATE");
  }
  if (postgres && !postgres->includedColumns.empty()) {
    put(" INCLUDE");
    keyColumns(postgres->includedColumns, false, false);
  }
  if (k.deferrable) {
    put(*k.deferrable ? " DEFERRABLE" : " NOT DEFERRABLE");
  }
  if (k.initiallyDeferred)
    put(*k.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
}
void Printer::column(
    const ModelStatement &q,
    const BasicColumnSpec<std::string, std::vector<std::string>> &col,
    bool allowMissingType) {
  identifier(col.name);
  if (mssql() && col.generated) {
    put(" AS ");
    expr(q, col.generated);
    if (col.stored)
      put(" PERSISTED");
    return;
  }
  if (!col.type.name.empty()) {
    put(" ");
    type(col.type);
  } else if (!sqlite() && !allowMissingType)
    fail("missing column type", DiagnosticCode::InvalidQueryShape);
  if (col.dorisRole) {
    if (!isDorisGrammar(targetExtension) || targetExtension != program.sourceExtension || dialect != program.sourceDialect)
      fail("Doris column roles require the original storage model");
    put(" ");
    put(dorisColumnRoleName(col.dorisRole->role));
  }
  if (isDorisGrammar(targetExtension) && col.nullable) put(*col.nullable ? " NULL" : " NOT NULL");
  if (col.visibility && (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::InvisibleColumns) ||
      program.sourceDialect != dialect || program.sourceExtension != targetExtension))
    fail("column visibility requires its native wildcard and write semantics");
  if (col.visibility && oracle()) put(col.visibility->visible ? " VISIBLE" : " INVISIBLE");
  postgresForeignOptions(col.postgresForeignOptions);
  if (!col.characterSet.empty()) {
    if (!mysql())
      fail("column charset is MySQL-specific");
    put(" CHARACTER SET ");
    name(col.characterSet);
  }
  if (!col.collation.empty()) {
    put(" COLLATE ");
    put(collationName(col.collation));
  }
  // Preserve PostgreSQL's ordered constraint nodes without changing the bound column.
  if (pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) &&
      col.nullabilityOrigin.end>col.nullabilityOrigin.begin && col.nullable &&
      col.identity==IdentityKind::None && !col.generated && !col.autoRandom && !col.comment &&
      std::all_of(col.constraints.begin(),col.constraints.end(),[](const auto &k) { return k.origin.end>k.origin.begin; })) {
    struct Clause { std::size_t position; unsigned kind; std::size_t index; };
    std::vector<Clause> clauses{{col.nullabilityOrigin.begin,0,0}};
    if (col.defaultValue) clauses.push_back({expression(q,col.defaultValue).origin.begin,1,0});
    for (std::size_t i=0;i<col.constraints.size();++i)
      clauses.push_back({col.constraints[i].origin.begin,2,i});
    std::stable_sort(clauses.begin(),clauses.end(),[](const auto &a,const auto &b) { return a.position<b.position; });
    for (const auto &clause:clauses) {
      tick();
      if (clause.kind==0) put(*col.nullable ? " NULL" : " NOT NULL");
      else if (clause.kind==1) {
        put(" DEFAULT ");
        if (col.defaultParenthesized) put("(");
        expr(q,col.defaultValue);
        if (col.defaultParenthesized) put(")");
      } else { put(" "); constraint(q,col.constraints[clause.index],true); }
    }
    return;
  }
  if (col.defaultValue) {
    put(" DEFAULT ");
    if (col.defaultParenthesized) put("(");
    expr(q, col.defaultValue);
    if (col.defaultParenthesized) put(")");
  }
  if (col.autoRandom) {
    if (!dialectPrinterTraits(dialect).isTiDbEngine) fail("target cannot preserve TiDB AUTO_RANDOM");
    put(" AUTO_RANDOM");
    if (col.autoRandom->shardBits) {
      put("(" + std::to_string(*col.autoRandom->shardBits));
      if (col.autoRandom->rangeBits) put(", " + std::to_string(*col.autoRandom->rangeBits));
      put(")");
    }
  }
  if (col.identity == IdentityKind::AutoIncrement) {
    if (dameng() != (program.sourceExtension == SqlExtension::Dameng))
      fail("the target cannot preserve source AUTO_INCREMENT semantics");
    put(" AUTO_INCREMENT");
  } else if (col.identity == IdentityKind::Identity) {
    const bool sourceDameng = program.sourceExtension == SqlExtension::Dameng;
    if ((!dameng() && !mssql()) || sourceDameng != dameng())
      fail("the target cannot preserve source IDENTITY semantics");
    put(" IDENTITY");
    if (col.identityStart || col.identityIncrement) {
      if (!col.identityStart || !col.identityIncrement)
        fail("incomplete IDENTITY options", DiagnosticCode::InvalidQueryShape);
      put("(");
      integerLiteral(q, col.identityStart);
      put(", ");
      integerLiteral(q, col.identityIncrement);
      put(")");
    }
  } else if (col.identity == IdentityKind::GeneratedAlways ||
             col.identity == IdentityKind::GeneratedByDefault) {
    if (!pg() && !oracle() && !h2())
      fail("generated identity unsupported in this dialect");
    put(col.identity == IdentityKind::GeneratedAlways
            ? " GENERATED ALWAYS AS IDENTITY"
            : " GENERATED BY DEFAULT AS IDENTITY");
    if (col.identityStart || col.identityIncrement) {
      put("(");
      if (col.identityStart) {
        put("START WITH ");
        integerLiteral(q, col.identityStart);
      }
      if (col.identityIncrement) {
        if (col.identityStart)
          put(" ");
        put("INCREMENT BY ");
        integerLiteral(q, col.identityIncrement);
      }
      put(")");
    }
  }
  if (col.generated) {
    if (pg() && !col.stored &&
        (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresVirtualGenerated)))
      fail("virtual generated columns require the native PostgreSQL storage semantics");
    put(" GENERATED ALWAYS AS (");
    expr(q, col.generated);
    put(")");
    if (col.stored)
      put(col.mariaDbPersistent && dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) ? " PERSISTENT" : " STORED");
    else
      put(" VIRTUAL");
  }
  if (col.visibility && !oracle()) put(col.visibility->visible ? " VISIBLE" : " INVISIBLE");
  if (col.nullable && !isDorisGrammar(targetExtension))
    put(*col.nullable ? " NULL" : " NOT NULL");
  for (const auto &k : col.constraints) {
    put(" ");
    constraint(q, k, true);
  }
  if (col.comment) {
    if (!mysql())
      fail("inline column comment is MySQL-specific");
    put(" COMMENT ");
    literal(*col.comment);
  }
}
void Printer::sequence(const ModelStatement &q, const ModelDdl &d) {
  const bool maria = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb);
  if ((maria || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) && dialect != program.sourceDialect)
    fail("MariaDB sequences require native storage and allocation semantics");
  const bool oceanBase = dialectPrinterTraits(dialect).isOceanBaseEngine;
  if ((oceanBase || dialectPrinterTraits(program.sourceDialect).isOceanBaseEngine) && dialect != program.sourceDialect)
    fail("OceanBase sequences require native storage and allocation semantics");
  if (!d.postgresSequenceType.empty()) {
    if (!pg() || !usesCoreSqlGrammar(targetExtension))
      fail("PostgreSQL typed sequences require a compatible target");
    put(" AS ");
    put(d.postgresSequenceType);
  }
  if (d.mariaDbSequenceType) {
    if (!maria) fail("MariaDB typed sequences require native integer bounds");
    put(" AS ");
    type(*d.mariaDbSequenceType);
  }
  if (mssql() && q.kind==StatementKind::Alter)
    for (const auto &option:d.sequenceOptions)
      if (option.first==SequenceOptionKind::Start)
        fail("SQL Server ALTER SEQUENCE requires RESTART rather than START");
  for (const auto &opt : d.sequenceOptions) {
    put(" ");
    switch (opt.first) {
    case SequenceOptionKind::Start:
      put("START WITH ");
      break;
    case SequenceOptionKind::Increment:
      put("INCREMENT BY ");
      break;
    case SequenceOptionKind::Minimum:
      put("MINVALUE ");
      break;
    case SequenceOptionKind::Maximum:
      put("MAXVALUE ");
      break;
    case SequenceOptionKind::Cache:
      if (!opt.second && !mssql()) fail("target requires an explicit sequence CACHE size");
      put(opt.second?"CACHE ":"CACHE");
      break;
    case SequenceOptionKind::Cycle:
      put("CYCLE");
      break;
    case SequenceOptionKind::NoMinimum:
      put(oracle() || maria || oceanBase ? "NOMINVALUE" : "NO MINVALUE");
      break;
    case SequenceOptionKind::NoMaximum:
      put(oracle() || maria || oceanBase ? "NOMAXVALUE" : "NO MAXVALUE");
      break;
    case SequenceOptionKind::NoCache:
      if (!oracle() && !mssql() && !maria && !oceanBase)
        fail("target cannot preserve sequence NO CACHE");
      put(oracle() || maria || oceanBase ? "NOCACHE" : "NO CACHE");
      break;
    case SequenceOptionKind::NoCycle:
      put(oracle() || maria || oceanBase ? "NOCYCLE" : "NO CYCLE");
      break;
    case SequenceOptionKind::Restart:
      if (targetExtension == SqlExtension::OceanBaseOracle && q.kind == StatementKind::Alter && !opt.second) {
        put("RESTART");
        break;
      }
      if (!maria || q.kind != StatementKind::Alter) fail("target cannot preserve sequence RESTART semantics");
      put(opt.second ? "RESTART WITH " : "RESTART");
      break;
    case SequenceOptionKind::Order:
    case SequenceOptionKind::NoOrder:
      if (targetExtension != SqlExtension::OceanBaseOracle)
        fail("target cannot preserve OceanBase sequence ordering semantics");
      put(opt.first == SequenceOptionKind::Order ? "ORDER" : "NOORDER");
      break;
    }
    if (opt.second)
      integerLiteral(q, opt.second);
  }
  if (maria && q.kind == StatementKind::Create) tableOptions(q, d);
}
void Printer::distributionOptions(const ModelDdl &d, bool alter) {
  using Option = DistributionOptionKind;
  for (const auto &option : d.distribution) {
    const bool oceanbase = option.kind == Option::TableGroup || option.kind == Option::Sharding;
    if (oceanbase ?
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseTableGroup) :
          !dialectPrinterTraits(dialect).isTiDbEngine)
      fail("target cannot preserve " + std::string(distributionOptionName(option.kind)));
    put(alter && option.kind == Option::TableGroup ? " SET " : " ");
    put(distributionOptionName(option.kind));
    put(" = ");
    if (const auto *number = std::get_if<std::uint64_t>(&option.value)) {
      put(std::to_string(*number));
    } else if (const auto *value = std::get_if<std::string>(&option.value)) {
      if (option.kind == Option::Sharding) literal(*value);
      else identifier(*value);
    } else if (option.kind == Option::PlacementPolicy) {
      put("DEFAULT");
    } else {
      literal("");
    }
  }
}
void Printer::tiDbTtlOptions(const ModelStatement &q, const BasicTiDbTtl<std::string> &ttl) {
  if (!dialectPrinterTraits(dialect).isTiDbEngine || !dialectPrinterTraits(program.sourceDialect).isTiDbEngine)
    fail("table TTL requires native TiDB deletion semantics");
  if (ttl.remove) {
    put(" REMOVE TTL");
    return;
  }
  if (ttl.rule) {
    put(" TTL = ");
    identifier(ttl.rule->column);
    put(" + INTERVAL ");
    expr(q, ttl.rule->amount);
    put(" ");
    put(intervalUnitName(ttl.rule->unit));
  }
  if (ttl.enabled) {
    put(" TTL_ENABLE = ");
    literal(*ttl.enabled ? "ON" : "OFF");
  }
  if (ttl.jobInterval) {
    put(" TTL_JOB_INTERVAL = ");
    expr(q, ttl.jobInterval);
  }
}
void Printer::dorisProperties(const std::vector<std::pair<std::string, std::string>> &properties,
                              bool includeKeyword) {
  if (properties.empty()) return;
  put(includeKeyword ? " PROPERTIES (" : " (");
  separated(properties, [&](const auto &property) {
    literal(property.first);
    put(" = ");
    literal(property.second);
  });
  put(")");
}

void Printer::dorisLayout(const BasicOlapLayout<std::string> &layout) {
  const auto fields = [&](const auto &columns) {
    if (columns.empty()) fail("missing Doris table layout columns", DiagnosticCode::InvalidQueryShape);
    put(" (");
    separated(columns, [&](const auto &column) { identifier(column); });
    put(")");
  };
  if (layout.key != OlapKeyKind::Unspecified) {
    if (layout.key == OlapKeyKind::Aggregate) put(" AGGREGATE KEY");
    else if (layout.key == OlapKeyKind::Duplicate) put(" DUPLICATE KEY");
    else if (layout.key == OlapKeyKind::Unique) put(" UNIQUE KEY");
    else if (layout.key == OlapKeyKind::Primary && targetExtension == SqlExtension::StarRocks) put(" PRIMARY KEY");
    else fail("unsupported OLAP key model");
    fields(layout.keyColumns);
  }
  if (!layout.sortColumns.empty() && isDorisGrammar(targetExtension)) {
    put(" ORDER BY");
    fields(layout.sortColumns);
  }
}

void Printer::tableOptions(const ModelStatement &q, const ModelDdl &d) {
  if (!d.engine.empty()) {
    if (!mysql())
      fail("ENGINE is MySQL-specific");
    put(" ENGINE=");
    if (isOlapExtension(targetExtension) && asciiUpper(d.engine) == "OLAP") put("OLAP");
    else identifier(d.engine);
  }
  if (d.olap && isDorisGrammar(targetExtension)) dorisLayout(*d.olap);
  if (!d.characterSet.empty()) {
    if (!mysql())
      fail("table charset is MySQL-specific");
    put(targetExtension == SqlExtension::StarRocks ? " CHARSET=" : " DEFAULT CHARACTER SET=");
    identifier(d.characterSet);
  }
  if (d.olap && targetExtension == SqlExtension::StarRocks) dorisLayout(*d.olap);
  if (!d.collation.empty()) {
    put(" COLLATE=");
    identifier(d.collation);
  }
  if (d.tableComment) {
    if (!mysql())
      fail("table comment option is MySQL-specific");
    put(isOlapExtension(targetExtension) ? " COMMENT " : " COMMENT=");
    literal(*d.tableComment);
  }
  for (const auto &[name, kind, value] : d.mysqlStorageOptions) {
    if (!mysql() || (!dialectPrinterTraits(dialect).isOceanBaseEngine && name != "ROW_FORMAT" && name != "COMPRESSION"))
      fail("the target cannot preserve the table storage option " + name);
    put(" ");
    put(name);
    put(name == "ORGANIZATION" ? " " : "=");
    if (kind == TokenKind::String) literal(value);
    else if (kind == TokenKind::Word || kind == TokenKind::Number) put(value);
    else fail("invalid table storage option", DiagnosticCode::InvalidQueryShape);
  }
  if (!d.tablespace.empty()) {
    if (dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile &&
        (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None))
      fail("InnoDB table placement requires the native MySQL storage model");
    put(" TABLESPACE ");
    identifier(d.tablespace);
  }
  if (!d.onCommit.empty()) {
    if (d.onCommit != "PRESERVE ROWS" && d.onCommit != "DELETE ROWS" &&
        d.onCommit != "DROP")
      fail("invalid ON COMMIT action", DiagnosticCode::InvalidQueryShape);
    put(" ON COMMIT ");
    put(d.onCommit);
  }
  distributionOptions(d);
  if (d.tiDbTtl) tiDbTtlOptions(q, *d.tiDbTtl);
  if (d.partition) tablePartition(q, *d.partition);
  if (d.oraclePartition) oraclePartition(q, *d.oraclePartition);
  if (const auto &layout = d.olap) {
    if (layout->distribution == OlapDistribution::Hash) {
      if (layout->distributionColumns.empty()) fail("missing Doris HASH columns");
      put(" DISTRIBUTED BY HASH (");
      separated(layout->distributionColumns, [&](const auto &field) { identifier(field); });
      put(")");
    } else if (layout->distribution == OlapDistribution::Random) put(" DISTRIBUTED BY RANDOM");
    if (layout->automaticBuckets) put(" BUCKETS AUTO");
    else if (layout->buckets) put(" BUCKETS " + std::to_string(*layout->buckets));
    if (targetExtension == SqlExtension::StarRocks && !layout->sortColumns.empty()) {
      put(" ORDER BY (");
      separated(layout->sortColumns, [&](const auto &field) { identifier(field); });
      put(")");
    }
    dorisProperties(layout->properties);
  }
  if (d.damengAutoIncrementStart) {
    if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
      fail("the target cannot preserve the Dameng AUTO_INCREMENT boundary");
    put(" AUTO_INCREMENT=" + std::to_string(*d.damengAutoIncrementStart));
  }
  if (d.damengStorage) damengStorage(*d.damengStorage);
}
void Printer::damengStorage(const BasicDamengStorage<std::string> &storage) {
  if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
    fail("the target cannot preserve the Dameng STORAGE clause");
  put(" STORAGE(");
  bool first = true;
  const auto sep = [&] {
    if (!first) put(", ");
    first = false;
  };
  if (storage.initial) {
    sep();
    put("INITIAL " + std::to_string(*storage.initial));
  }
  if (storage.next) {
    sep();
    put("NEXT " + std::to_string(*storage.next));
  }
  if (storage.minExtents) {
    sep();
    put("MINEXTENTS " + std::to_string(*storage.minExtents));
  }
  if (storage.tablespace) {
    sep();
    put("ON ");
    identifier(*storage.tablespace);
  }
  if (storage.fillFactor) {
    sep();
    put("FILLFACTOR " + std::to_string(*storage.fillFactor));
  }
  if (storage.branch) {
    sep();
    put("BRANCH(" + std::to_string(storage.branch->first) + ", " +
        std::to_string(storage.branch->second) + ")");
  } else if (storage.noBranch) {
    sep();
    put("NOBRANCH");
  }
  if (storage.clusterBtr) {
    sep();
    put("CLUSTERBTR");
  }
  if (storage.withCounter) {
    sep();
    put(*storage.withCounter ? "WITH COUNTER" : "WITHOUT COUNTER");
  }
  if (storage.usingLongRow) {
    sep();
    put(*storage.usingLongRow ? "USING LONG ROW" : "WITHOUT LONG ROW");
  }
  if (storage.section) {
    sep();
    put("SECTION(" + std::to_string(*storage.section) + ")");
  }
  if (storage.fileSize) {
    sep();
    put("FILESIZE(" + std::to_string(*storage.fileSize) + ")");
  }
  if (storage.hashPartMap) {
    sep();
    put("HASHPARTMAP(" + std::to_string(*storage.hashPartMap) + ")");
  }
  if (storage.cache) {
    sep();
    put("CACHE " + std::to_string(*storage.cache));
  }
  if (storage.statNone) {
    sep();
    put("STAT NONE");
  }
  put(")");
}
void Printer::oraclePartitionValues(const ModelStatement &q, const std::vector<std::vector<OraclePartitionBound>> &bounds,
                                    bool grouped) {
  put("(");
  separated(bounds, [&](const auto &tuple) {
    if (grouped) put("(");
    separated(tuple, [&](const auto &datum) {
      if (datum.maximum) put("MAXVALUE");
      else expr(q, datum.expression, ExpressionRoot::Delimited);
    });
    if (grouped) put(")");
  });
  put(")");
}
void Printer::oraclePartitionDescriptor(const ModelStatement &q, const OraclePartitionDescriptor<std::string> &part,
                                        bool subpartition, bool grouped) {
  put(subpartition ? "SUBPARTITION" : "PARTITION");
  if (part.name) {
    put(" ");
    identifier(*part.name);
  }
  if (part.defaultPartition) put(" VALUES (DEFAULT)");
  else if (!part.bounds.empty()) {
    put(part.rangeUpperInclusive ? " VALUES EQU OR LESS THAN " : part.rangeUpperBound ? " VALUES LESS THAN " : " VALUES ");
    oraclePartitionValues(q, part.bounds, grouped);
  }
  if (part.tablespace) {
    put(" TABLESPACE ");
    identifier(*part.tablespace);
  }
}
void Printer::oraclePartition(const ModelStatement &q, const BasicOraclePartitionSpec<std::string> &partition) {
  if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle))
    fail("Oracle partition layout requires an explicit target deployment policy");
  const auto key = [&](const auto &value) {
    put(oraclePartitionMethodName(value.method));
    if (!value.columns.empty()) {
      put(" (");
      separated(value.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  };
  const auto tablespaces = [&](const auto &names) {
    if (names.empty()) return;
    put(" STORE IN (");
    separated(names, [&](const auto &space) { identifier(space); });
    put(")");
  };
  const auto quantity = [&](const auto &value) {
    put(std::to_string(value.count));
    tablespaces(value.tablespaces);
  };
  const auto children = [&](const auto &definitions) {
    put("(");
    const auto &layout = *partition.subpartitionKey;
    separated(definitions, [&](const auto &child) {
      oraclePartitionDescriptor(q, child, true, layout.method == OraclePartitionMethod::List && layout.columns.size() > 1);
    });
    put(")");
  };
  put(" PARTITION BY ");
  key(partition.key);
  if (partition.interval) {
    put(" INTERVAL (");
    expr(q, partition.interval, ExpressionRoot::Delimited);
    put(")");
  }
  if (partition.automaticList) put(" AUTOMATIC");
  tablespaces(partition.tablespaces);
  if (partition.subpartitionKey) {
    put(" SUBPARTITION BY ");
    key(*partition.subpartitionKey);
    if (partition.subpartitionQuantity) {
      put(partition.subpartitionQuantityIsTemplate ? " SUBPARTITION TEMPLATE " : " SUBPARTITIONS ");
      quantity(*partition.subpartitionQuantity);
    }
    if (!partition.subpartitionTemplate.empty()) {
      put(" SUBPARTITION TEMPLATE ");
      children(partition.subpartitionTemplate);
    }
  }
  if (partition.quantity) {
    put(" PARTITIONS ");
    quantity(*partition.quantity);
  } else if (!partition.partitions.empty()) {
    put(" (");
    separated(partition.partitions, [&](const auto &part) {
      const auto &layout = partition.key;
      oraclePartitionDescriptor(q, part, false, layout.method == OraclePartitionMethod::List && layout.columns.size() > 1);
      if (part.subpartitionQuantity) {
        put(" SUBPARTITIONS ");
        quantity(*part.subpartitionQuantity);
      }
      if (!part.subpartitions.empty()) {
        put(" ");
        children(part.subpartitions);
      }
    });
    put(")");
  }
  if (partition.rowMovement) put(*partition.rowMovement ? " ENABLE ROW MOVEMENT" : " DISABLE ROW MOVEMENT");
}
void Printer::oraclePartitionOperation(const ModelStatement &q,
    const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) {
  if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle))
    fail("Oracle partition maintenance requires the native deployment policy");
  using Action = OraclePartitionOperationKind;
  const auto kind = operation.kind;
  const auto target = [&](const auto &entry) {
    if (entry.name) identifier(*entry.name);
    else {
      put("FOR (");
      separated(entry.keyValues, [&](const auto &value) { expr(q, value.expression, ExpressionRoot::Delimited); });
      put(")");
    }
  };
  const auto definition = [&](const auto &part) {
    oraclePartitionDescriptor(q, part, operation.subpartition, part.groupedValues);
  };
  put(" ");
  put(oraclePartitionOperationName(kind));
  put(" ");
  if (kind == Action::Add) separated(operation.definitions, definition);
  else {
    put(operation.subpartition ? "SUBPARTITION" : "PARTITION");
    if (operation.plural) put("S");
    if (!operation.targets.empty()) {
      put(" ");
      if (operation.mergeThrough) {
        target(operation.targets.front());
        put(" TO ");
        target(operation.targets.back());
      } else separated(operation.targets, target);
    }
  }
  switch (kind) {
  case Action::Add:
  case Action::Drop:
  case Action::Coalesce:
    break;
  case Action::Truncate:
    switch (operation.storage) {
    case OraclePartitionStorage::Default: break;
    case OraclePartitionStorage::Drop: put(" DROP STORAGE"); break;
    case OraclePartitionStorage::DropAll: put(" DROP ALL STORAGE"); break;
    case OraclePartitionStorage::Reuse: put(" REUSE STORAGE"); break;
    }
    break;
  case Action::Exchange:
    put(" WITH TABLE ");
    name(operation.exchangeTable);
    if (operation.includeIndexes) put(*operation.includeIndexes ? " INCLUDING INDEXES" : " EXCLUDING INDEXES");
    if (operation.validate) put(*operation.validate ? " WITH VALIDATION" : " WITHOUT VALIDATION");
    break;
  case Action::Rename:
    if (!operation.renamed) fail("missing Oracle partition rename destination", DiagnosticCode::InvalidQueryShape);
    put(" TO ");
    identifier(*operation.renamed);
    break;
  case Action::Move:
    if (operation.tablespace) {
      put(" TABLESPACE ");
      identifier(*operation.tablespace);
    }
    break;
  case Action::Split:
    if (!operation.splitValues.empty()) {
      put(operation.splitKind == OraclePartitionSplitKind::At ? " AT " : " VALUES ");
      oraclePartitionValues(q, operation.splitValues, operation.splitGroupedValues);
    }
    if (!operation.definitions.empty()) {
      put(" INTO (");
      separated(operation.definitions, definition);
      put(")");
    }
    break;
  case Action::Merge:
    if (!operation.definitions.empty()) {
      put(" INTO ");
      definition(operation.definitions.front());
    }
    break;
  }
  if (operation.indexes == OraclePartitionIndexes::Global) put(" UPDATE GLOBAL INDEXES");
  else if (operation.indexes == OraclePartitionIndexes::All) put(" UPDATE INDEXES");
  if (operation.parallel) {
    put(" PARALLEL");
    if (*operation.parallel) {
      put(" ");
      put(std::to_string(*operation.parallel));
    }
  }
  if (operation.online) put(" ONLINE");
  if (operation.cascade) put(" CASCADE");
}
void Printer::tablePartition(const ModelStatement &q, const BasicTablePartition<std::string> &partition) {
  if (!mysql() || program.sourceDialect != dialect)
    fail("native partition layout requires an explicit target mapping");
  const bool hash = partition.method == PartitionMethod::Hash;
  const bool key = partition.method == PartitionMethod::Key;
  const bool range = partition.method == PartitionMethod::Range;
  const bool list = partition.method == PartitionMethod::List;
  if ((!hash && !key && !range && !list) ||
      (partition.algorithm && !key) ||
      ((range || list) && (partition.linear || partition.definitions.empty())) ||
      (partition.columnList && (!(range || list) || partition.columns.empty())) ||
      (partition.keyExpression && (key || partition.columnList || !partition.columns.empty())) ||
      (!key && !partition.keyExpression && !partition.columnList && partition.columns.size() != 1) ||
      (partition.algorithm && *partition.algorithm != 1 && *partition.algorithm != 2) ||
      partition.definitions.size() > 8192 ||
      (partition.count && (!*partition.count || *partition.count > 8192 ||
        (!partition.definitions.empty() && *partition.count != partition.definitions.size()))))
    fail("invalid partition specification", DiagnosticCode::InvalidQueryShape);
  put(" PARTITION BY ");
  if (partition.linear) put("LINEAR ");
  put(hash ? "HASH" : key ? "KEY" : range ? "RANGE" : "LIST");
  if (partition.columnList) put(" COLUMNS");
  if (partition.algorithm) put(" ALGORITHM=" + std::to_string(*partition.algorithm));
  put(" (");
  if (partition.keyExpression) expr(q, partition.keyExpression);
  else separated(partition.columns, [&](const auto &column) { identifier(column); });
  put(")");
  if (partition.count) put(" PARTITIONS " + std::to_string(*partition.count));
  if (partition.subpartition) {
    const auto &sub = *partition.subpartition;
    const bool subKey = sub.method == PartitionMethod::Key;
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || (!range && !list) ||
        (!subKey && sub.method != PartitionMethod::Hash) ||
        (subKey ? sub.keyExpression || sub.columns.empty()
                : sub.keyExpression ? !sub.columns.empty() : sub.columns.size() != 1) ||
        (sub.algorithm && (!subKey || (*sub.algorithm != 1 && *sub.algorithm != 2))) ||
        (sub.count && (!*sub.count || partition.definitions.size() > 8192 / *sub.count)))
      fail("invalid subpartition specification", DiagnosticCode::InvalidQueryShape);
    put(" SUBPARTITION BY ");
    if (sub.linear) put("LINEAR ");
    put(subKey ? "KEY" : "HASH");
    if (sub.algorithm) put(" ALGORITHM=" + std::to_string(*sub.algorithm));
    put(" (");
    if (sub.keyExpression) expr(q, sub.keyExpression);
    else separated(sub.columns, [&](const auto &column) { identifier(column); });
    put(")");
    if (sub.count) put(" SUBPARTITIONS " + std::to_string(*sub.count));
  }
  if (!partition.definitions.empty())
    partitionDefinitions(q, partition.definitions, partition.method, partition.columnList ? partition.columns.size() : 1,
                         bool(partition.subpartition));
}
void Printer::partitionDefinitions(const ModelStatement &q,
                                   const std::vector<PartitionDefinition<std::string>> &definitions,
                                   PartitionMethod method, std::size_t width, bool allowSubpartitions) {
  const bool range = method == PartitionMethod::Range;
  const bool list = method == PartitionMethod::List;
  const auto putStorage = [&](const auto &definition) {
    if (definition.engine) { put(" ENGINE="); identifier(*definition.engine); }
    if (definition.comment) { put(" COMMENT="); literal(*definition.comment); }
  };
  put(" (");
  separated(definitions, [&](const auto &definition) {
    tick();
    put("PARTITION ");
    identifier(definition.name);
    if ((range && definition.values.size() != 1) || (list && definition.values.empty()) ||
        (!range && !list && !definition.values.empty()))
      fail("invalid partition definition bounds", DiagnosticCode::InvalidQueryShape);
    if (range || list) {
      put(range ? " VALUES LESS THAN (" : " VALUES IN (");
      separated(definition.values, [&](const auto &tuple) {
        if (tuple.size() != width) fail("partition bound width differs from its key", DiagnosticCode::InvalidQueryShape);
        if (list && width > 1) put("(");
        separated(tuple, [&](const auto &value) {
          if (value.maximum && range && !value.expression) put("MAXVALUE");
          else if (!value.maximum && value.expression)
            expr(q, value.expression, list && width == 1 ? ExpressionRoot::MySqlListBound : ExpressionRoot::Default);
          else fail("invalid partition bound value", DiagnosticCode::InvalidQueryShape);
        });
        if (list && width > 1) put(")");
      });
      put(")");
    }
    putStorage(definition);
    if (!definition.subpartitions.empty()) {
      if (!allowSubpartitions)
        fail("subpartition definitions require SUBPARTITION BY", DiagnosticCode::InvalidQueryShape);
      put(" (");
      separated(definition.subpartitions, [&](const auto &sub) {
        tick();
        put("SUBPARTITION ");
        identifier(sub.name);
        putStorage(sub);
      });
      put(")");
    }
  });
  put(")");
}
} // namespace quesail::sql::compiler::printer_detail
