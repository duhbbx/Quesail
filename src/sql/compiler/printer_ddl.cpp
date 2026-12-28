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
void Printer::sqlServerPermission(const ModelStatement &q) {
  if (!mssql() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
    fail("SQL Server permission changes require the native authorization hierarchy");
  const auto &command = *q.ext().sqlServerPermission;
  if (command.permissions.empty() || command.principals.empty())
    fail("missing SQL Server permissions or principals", DiagnosticCode::InvalidQueryShape);
  const bool revoke = q.kind == StatementKind::Revoke;
  if (revoke) put(command.grantOptionFor ? "REVOKE GRANT OPTION FOR " : "REVOKE ");
  else put(q.kind == StatementKind::Grant ? "GRANT " : "DENY ");
  const auto writeColumns = [&](const auto &columns) {
    if (columns.empty()) return;
    put(" (");
    separated(columns, [&](const auto &column) { identifier(column); });
    put(")");
  };
  separated(command.permissions, [&](const auto &permission) {
    if (!sqlServerPermissionPhrase(permission.name))
      fail("invalid SQL Server permission name", DiagnosticCode::InvalidQueryShape);
    put(permission.name);
    if (permission.privilegesSpelling) put(" PRIVILEGES");
    writeColumns(permission.columns);
  });
  if (!command.target.empty()) {
    put(" ON ");
    if (command.explicitSecurable) {
      const auto scope = sqlServerSecurableName(command.securable);
      if (scope.empty()) fail("invalid SQL Server securable kind", DiagnosticCode::InvalidQueryShape);
      put(scope);
      put("::");
    }
    name(command.target);
    writeColumns(command.targetColumns);
  }
  put(revoke && !command.revokeTo ? " FROM " : " TO ");
  separated(command.principals, [&](const auto &principal) {
    switch (principal.kind) {
    case SqlServerPrincipalKind::Named:
      if (!principal.name) fail("missing SQL Server principal name", DiagnosticCode::InvalidQueryShape);
      identifier(*principal.name);
      break;
    case SqlServerPrincipalKind::Public: put("PUBLIC"); break;
    case SqlServerPrincipalKind::Null: put("NULL"); break;
    }
  });
  if (command.grantOption) put(" WITH GRANT OPTION");
  if (command.cascade) put(" CASCADE");
  if (command.asPrincipal) {
    put(" AS ");
    identifier(*command.asPrincipal);
  }
}
void Printer::ddl(const ModelStatement &q) {
  if (q.ddl && q.ddl->olap && q.ddl->olap->view) {
    starRocksView(q, *q.ddl);
    return;
  }
  if (q.ddl && q.ddl->sqlServerSelectInto) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || program.sourceExtension != SqlExtension::None)
      fail("SQL Server SELECT INTO requires native table creation semantics");
    if (q.kind != StatementKind::Create || q.ddl->object != ObjectKind::Table ||
        !q.source || query(q.source).kind != StatementKind::Select)
      fail("invalid SELECT INTO source or target", DiagnosticCode::InvalidQueryShape);
    statement(q.source, 0, &*q.ddl);
    return;
  }
  if (const auto &partition = q.ext().sqlServerPartitionDdl) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("partition functions and schemes require native SQL Server storage semantics");
    using Action = SqlServerPartitionAction;
    put(q.kind == StatementKind::Create ? "CREATE " : q.kind == StatementKind::Alter ? "ALTER " : "DROP ");
    put(sqlServerPartitionSchemeAction(partition->action) ? "PARTITION SCHEME " : "PARTITION FUNCTION ");
    identifier(partition->name);
    switch (partition->action) {
      case Action::CreateFunction:
        put(" (");
        type(*partition->parameterType);
        if (partition->collation) {
          put(" COLLATE ");
          identifier(*partition->collation);
        }
        put(") AS RANGE");
        if (partition->rangeRight) put(*partition->rangeRight ? " RIGHT" : " LEFT");
        put(" FOR VALUES (");
        separated(partition->boundaries, [&](auto boundary) { expr(q, boundary); });
        put(")");
        break;
      case Action::CreateScheme:
        put(" AS PARTITION ");
        identifier(*partition->function);
        put(partition->allFilegroups ? " ALL TO (" : " TO (");
        separated(partition->filegroups, [&](const auto &filegroup) { identifier(filegroup); });
        put(")");
        break;
      case Action::SplitFunction:
      case Action::MergeFunction:
        put(partition->action == Action::SplitFunction ? "() SPLIT RANGE (" : "() MERGE RANGE (");
        expr(q, partition->boundaries.front());
        put(")");
        break;
      case Action::NextUsed:
        put(" NEXT USED");
        if (!partition->filegroups.empty()) {
          put(" ");
          identifier(partition->filegroups.front());
        }
        break;
      case Action::DropFunction:
      case Action::DropScheme:
        break;
    }
    return;
  }
  if (q.ddl && q.ddl->teradataCtas)
    fail("Teradata CTAS requires native table-copy semantics");
  if (q.ddl && (q.ddl->trino ||
      (program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) && q.ddl->object == ObjectKind::MaterializedView))) {
    trinoDdl(q, *q.ddl);
    return;
  }
  if (q.ddl && q.ddl->duckDbMacro) {
    duckDbMacro(q, *q.ddl);
    return;
  }
  if (q.ext().sqlServerTriggerMode) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("trigger control requires native Transact-SQL");
    const auto &mode = *q.ext().sqlServerTriggerMode;
    put(mode.enabled ? "ENABLE TRIGGER " : "DISABLE TRIGGER ");
    if (mode.names.empty()) put("ALL");
    else separated(mode.names, [&](const auto &trigger) { name(trigger); });
    put(" ON ");
    switch (mode.scope) {
    case SqlServerTriggerScope::Database: put("DATABASE"); break;
    case SqlServerTriggerScope::Server: put("ALL SERVER"); break;
    case SqlServerTriggerScope::Relation: name(mode.relation); break;
    }
    return;
  }
  if (q.ext().oracleRoutineAlter) {
    const auto &alter = *q.ext().oracleRoutineAlter;
    const bool dmTrigger = program.sourceExtension == SqlExtension::Dameng && alter.object == OracleRoutineObject::Trigger;
    if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension ||
        (program.sourceExtension != SqlExtension::None && !dmTrigger))
      fail("Oracle routine compilation requires its native target");
    if (q.kind != StatementKind::Alter || alter.name.empty() || alter.name.size() > 2 ||
        (int(alter.compile) + int(alter.editionable.has_value()) + int(alter.triggerEnabled.has_value())) != 1 ||
        (alter.triggerEnabled && alter.object != OracleRoutineObject::Trigger) ||
        (alter.part != OraclePackageCompilePart::Default && alter.object != OracleRoutineObject::Package) ||
        (!alter.compile && (alter.debug || alter.reuseSettings || !alter.settings.empty())))
      fail("invalid Oracle routine ALTER model", DiagnosticCode::InvalidQueryShape);
    put("ALTER ");
    put(oracleRoutineObjectName(alter.object));
    put(alter.ifExists ? " IF EXISTS " : " ");
    name(alter.name);
    if (alter.triggerEnabled) {
      put(*alter.triggerEnabled ? " ENABLE" : " DISABLE");
      return;
    }
    if (alter.editionable) {
      put(*alter.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      return;
    }
    put(alter.debug ? " COMPILE DEBUG" : " COMPILE");
    if (const auto part = oraclePackageCompilePartName(alter.part); !part.empty()) {
      put(" ");
      put(part);
    }
    std::unordered_set<std::string> seen;
    for (const auto &setting : alter.settings) {
      tick();
      if (const auto error = validateOracleCompilerSetting(setting))
        fail(*error, DiagnosticCode::InvalidQueryShape);
      if (!seen.insert(setting.parameter).second)
        fail("duplicate Oracle PL/SQL compiler setting", DiagnosticCode::InvalidQueryShape);
      put(" ");
      put(setting.parameter);
      put(" = ");
      if (setting.kind == OracleSessionValueKind::String) literal(setting.value);
      else put(setting.value);
    }
    if (alter.reuseSettings) put(" REUSE SETTINGS");
    return;
  }
  if (!q.ddl)
    fail("DDL statement has no typed definition",
         DiagnosticCode::InvalidQueryShape);
  const auto &d = *q.ddl;
  if (const auto error = mysql_array_index::algorithmError(d)) fail(error->message, error->code);
  if (d.snowflakeClone) fail("Snowflake CLONE requires the original statement");
  if (d.hsqlDbTemporal) fail("HyperSQL system-versioned DDL requires the original statement");
  if (d.verticaProjection) fail("Vertica projection DDL requires the original statement");
  if (d.db2BusinessPeriod && (!db2() || targetExtension != SqlExtension::None))
    fail("Db2 BUSINESS_TIME period declarations require native application-time semantics");
  if ((!d.sqlServerLocalIndexes.empty() || d.sqlServerMemoryOptimization) && (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer)))
    fail("inline indexes on table types require native Transact-SQL");
  if (d.postgresNamespace) {
    postgresNamespace(q, d);
    return;
  }
  if (const auto &space = d.mySqlTablespace) {
    if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
      fail("InnoDB tablespace DDL requires the native MySQL storage model");
    put(q.kind == StatementKind::Create ? "CREATE " : q.kind == StatementKind::Alter ? "ALTER " : "DROP ");
    if (space->undo) put("UNDO ");
    put("TABLESPACE ");
    identifier(d.name.front());
    if (space->file) { put(" ADD DATAFILE "); literal(*space->file); }
    if (space->renamed) { put(" RENAME TO "); identifier(*space->renamed); }
    if (space->active) put(*space->active ? " SET ACTIVE" : " SET INACTIVE");
    if (space->autoextend) put(" AUTOEXTEND_SIZE=" + std::to_string(*space->autoextend));
    if (space->blockSize) put(" FILE_BLOCK_SIZE=" + std::to_string(*space->blockSize));
    if (space->encrypted) put(*space->encrypted ? " ENCRYPTION='Y'" : " ENCRYPTION='N'");
    if (space->comment) { put(" COMMENT="); literal(*space->comment); }
    if (space->engineAttribute) { put(" ENGINE_ATTRIBUTE="); literal(*space->engineAttribute); }
    if (space->waitWritten) put(" WAIT");
    if (space->engineWritten) put(" ENGINE=InnoDB");
    return;
  }
  if (const auto &move = d.postgresTablespaceMove) {
    if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
      fail("moving tables in a tablespace requires native PostgreSQL");
    put("ALTER TABLE ALL IN TABLESPACE ");
    identifier(move->from);
    if (!move->owners.empty()) {
      put(" OWNED BY ");
      separated(move->owners, [&](const auto &role) {
        if (role.name) identifier(*role.name);
        else put(postgresRoleReferenceName(role.kind));
      });
    }
    put(" SET TABLESPACE ");
    identifier(move->to);
    if (move->nowait) put(" NOWAIT");
    return;
  }
  if (oracle() && (d.ifExists || d.ifNotExists) && !oracleExistenceGuardObject(d.object))
    fail("Oracle has no existence guard for this object");
  if (d.oracleView && (!oracle() || (targetExtension != SqlExtension::None && !dameng()) ||
                       program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension))
    fail("Oracle view definition or maintenance requires its native target");
  if (d.oracleIndex) {
    if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != SqlExtension::None)
      fail("Oracle physical index clauses require their native target");
    if (q.kind == StatementKind::Alter) {
      const auto &index = *d.oracleIndex;
      put(d.ifExists ? "ALTER INDEX IF EXISTS " : "ALTER INDEX ");
      name(d.name);
      if (index.operation != OracleIndexOperation::Attributes) {
        put(" ");
        put(oracleIndexOperationName(index.operation));
      }
      if (index.partition) {
        put(index.subpartition ? " SUBPARTITION " : " PARTITION ");
        identifier(*index.partition);
      }
      if (index.rename) {
        put(" ");
        identifier(*index.rename);
      }
      oracleIndexOptions(index);
      return;
    }
  }
  const auto waitAtLowPriority = [&](const SqlServerIndexWait &value) {
    put("WAIT_AT_LOW_PRIORITY (MAX_DURATION = " + std::to_string(value.duration));
    if (value.minutes) put(" MINUTES");
    put(", ABORT_AFTER_WAIT = ");
    put(sqlServerIndexWaitAbortName(value.abort));
    put(")");
  };
  if (const auto &action = d.sqlServerTableSwitch) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("ALTER TABLE SWITCH requires native SQL Server partition semantics");
    put("ALTER TABLE ");
    name(d.name, true);
    if (action->sourcePartition) {
      put(" SWITCH PARTITION ");
      expr(q, action->sourcePartition);
      put(" TO ");
    } else put(" SWITCH TO ");
    name(action->target, true);
    if (action->targetPartition) {
      put(" PARTITION ");
      expr(q, action->targetPartition);
    }
    if (action->wait) {
      put(" WITH (");
      waitAtLowPriority(*action->wait);
      put(")");
    }
    return;
  }
  if (d.sqlServerAlterIndex) {
    if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer))
      fail("SQL Server index maintenance requires an explicit target deployment policy");
    if (q.kind != StatementKind::Alter || d.object != ObjectKind::Index ||
        d.name.size() > 1 || d.indexedTable.empty() || d.indexedTable.size() > 3)
      fail("invalid SQL Server ALTER INDEX model", DiagnosticCode::InvalidQueryShape);
    const auto &action = *d.sqlServerAlterIndex;
    put("ALTER INDEX ");
    if (d.name.empty()) put("ALL");
    else name(d.name);
    put(" ON ");
    name(d.indexedTable, true);
    put(" ");
    put(sqlServerIndexActionName(action.action));
    if (action.allPartitions) put(" PARTITION = ALL");
    else if (action.partition) {
      put(" PARTITION = ");
      expr(q, action.partition);
    }
    if (!action.options.empty()) {
      put(action.action == SqlServerIndexAction::Set ? " (" : " WITH (");
      separated(action.options, [&](const auto &option) {
        poll();
        if (option.kind == SqlServerIndexOptionKind::WaitAtLowPriority) {
          if (!option.wait) fail("missing index wait options", DiagnosticCode::InvalidQueryShape);
          waitAtLowPriority(*option.wait);
          return;
        }
        put(sqlServerIndexOptionName(option.kind));
        put(" = ");
        if (const auto *toggle = std::get_if<bool>(&option.value)) put(*toggle ? "ON" : "OFF");
        else if (const auto *number = std::get_if<unsigned>(&option.value)) put(std::to_string(*number));
        else put(sqlServerIndexCompressionName(std::get<SqlServerIndexCompression>(option.value)));
        if (option.minutes) put(" MINUTES");
        if (option.wait) {
          put(" (");
          waitAtLowPriority(*option.wait);
          put(")");
        }
        if (!option.partitions.empty()) {
          put(" ON PARTITIONS (");
          separated(option.partitions, [&](const auto &partition) {
            poll();
            put(std::to_string(partition.first));
            if (partition.second) put(" TO " + std::to_string(*partition.second));
          });
          put(")");
        }
      });
      put(")");
    }
    return;
  }
  if ((d.olap && (!isOlapExtension(targetExtension) || targetExtension != program.sourceExtension ||
                 program.sourceDialect != dialect || q.kind != StatementKind::Create ||
                 d.object != ObjectKind::Table || d.olap->view)) ||
      d.tabletCount || !d.yugabyteSplitPoints.empty())
    fail("target has no proven mapping for the distributed layout");
  const auto routine = d.object == ObjectKind::Function || d.object == ObjectKind::Procedure ||
                       d.object == ObjectKind::Routine;
  if (routine && (dialect != program.sourceDialect || (q.kind != StatementKind::Drop &&
                  (q.kind != StatementKind::Comment || !pg()))))
    fail("routine DDL requires an explicit target routine identity and dependency policy");
  const auto routineIdentity = [&](std::size_t index) {
    if (!routine) return;
    if (index >= d.routineIdentities.size())
      fail("missing routine target identity", DiagnosticCode::InvalidQueryShape);
    if (const auto &signature = d.routineIdentities[index]) postgresRoutineIdentity(*signature);
  };
  if (mssql() && d.object==ObjectKind::Sequence) {
    if (d.name.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
    for (const auto &target:d.names)
      if (target.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
  }
  if (d.object==ObjectKind::LoadableFunction) {
    if (dialect!=program.sourceDialect || (dialect!=referenceEngineDialect(CoreReferenceEngine::MySql) && dialect!=referenceEngineDialect(CoreReferenceEngine::MariaDb)))
      fail("loadable functions require a target library and deployment mapping");
    if (!d.hasExt<MySqlLoadableFunction>() || d.name.size()!=1 || q.kind!=StatementKind::Create ||
        (d.orReplace && (dialect!=referenceEngineDialect(CoreReferenceEngine::MariaDb) || d.ifNotExists)))
      fail("invalid loadable function DDL",DiagnosticCode::InvalidQueryShape);
    const auto &function=*d.getExt<MySqlLoadableFunction>();
    const std::string_view result=mysqlLoadableResultName(function.result);
    if (result.empty()) fail("invalid loadable function result",DiagnosticCode::InvalidQueryShape);
    put("CREATE ");
    if (d.orReplace) put("OR REPLACE ");
    if (function.aggregate) put("AGGREGATE ");
    put("FUNCTION ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" RETURNS ");
    put(result);
    put(" SONAME ");
    literal(function.library);
    return;
  }
  if (d.virtualTable) {
    if (!sqlite() || program.sourceDialect != dialect)
      fail("CREATE VIRTUAL TABLE requires the original SQLite dialect");
    const auto &module = *d.virtualTable;
    if (q.kind != StatementKind::Create || d.object != ObjectKind::Table || d.name.empty() ||
        d.name.size() > 2 || module.module.empty() || (!module.argumentList && !module.arguments.empty()) ||
        q.source || !d.definitions.empty() || !d.constraints.empty() || !d.likeTable.empty() || d.orReplace ||
        d.temporary || d.unlogged || d.unique || d.partition)
      fail("invalid SQLite virtual table definition", DiagnosticCode::InvalidQueryShape);
    put("CREATE VIRTUAL TABLE ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" USING ");
    identifier(module.module);
    if (module.argumentList) {
      put("(");
      separated(module.arguments, [&](const auto &argument) {
        poll();
        if (argument.payload.size() > options.maxBytes - sql.size())
          fail("generated SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
        if (const auto error = validateVirtualTableArgument(argument.payload, options.shouldStop))
          fail(error->message, error->code);
        put(argument.payload);
      });
      put(")");
    }
    return;
  }
  auto object = [&] {
    if (d.object == ObjectKind::TableGroup &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseTableGroup))
      fail("target does not support OceanBase TABLEGROUP");
    if (d.object == ObjectKind::Type &&
        ((!mssql() && !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PostgresUserTypes)) ||
         program.sourceDialect != dialect || program.sourceExtension != targetExtension))
      fail("user-defined types require a source-compatible target");
    if (d.postgresForeignTable) {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          d.object != ObjectKind::Table)
        fail("foreign tables require PostgreSQL remote table and constraint semantics");
      put("FOREIGN ");
    }
    put(objectKindName(d.object));
  };
  auto behavior = [&](DropBehavior b) {
    switch (b) {
    case DropBehavior::Default:
      break;
    case DropBehavior::Cascade:
      put(" CASCADE");
      break;
    case DropBehavior::Restrict:
      put(" RESTRICT");
      break;
    case DropBehavior::CascadeConstraints:
      put(" CASCADE CONSTRAINTS");
      break;
    }
  };
  const auto indexVisibility = [&](const CockroachIndexSyntax &index) {
    const auto phrase = cockroachVisibilityName(index.visibility);
    if (phrase.empty()) fail("无效的索引可见性", DiagnosticCode::InvalidQueryShape);
    put(" ");
    put(phrase);
    if (index.visibility == CockroachVisibility::Fraction) {
      if (!cockroachVisibilityFraction(index.fraction))
        fail("CockroachDB 索引可见比例无效", DiagnosticCode::InvalidQueryShape);
      put(" ");
      put(index.fraction);
    }
  };
  if (const auto &index = d.cockroachIndex; index && q.kind != StatementKind::Create) {
    const bool drop = q.kind == StatementKind::Drop;
    const bool comment = q.kind == StatementKind::Comment;
    const bool alter = q.kind == StatementKind::Alter;
    if (!pg() || targetExtension != SqlExtension::CockroachDb || program.sourceExtension != targetExtension ||
        program.sourceDialect != dialect || d.object != ObjectKind::Index || (!drop && !comment && !alter))
      fail("目标方言无法保留 CockroachDB 索引操作");
    if (index->targets.empty() || index->targets.size() != (drop ? d.names.size() : 1u) ||
        (!alter && (index->renameTo || index->visibility != CockroachVisibility::Default)) ||
        (drop && d.dropBehavior == DropBehavior::CascadeConstraints) ||
        (!drop && d.postgresIndexConcurrently) ||
        (comment && (d.ifExists || !d.commentValue)) ||
        (alter && bool(index->renameTo) == (index->visibility != CockroachVisibility::Default)))
      fail("CockroachDB 索引目标或操作不一致", DiagnosticCode::InvalidQueryShape);
    put(drop ? "DROP INDEX " : comment ? "COMMENT ON INDEX " : "ALTER INDEX ");
    if (d.postgresIndexConcurrently) put("CONCURRENTLY ");
    if (d.ifExists) put("IF EXISTS ");
    for (std::size_t i = 0; i < index->targets.size(); ++i) {
      tick();
      if (i) put(", ");
      const auto &owner = index->targets[i].owner;
      const auto &indexName = drop ? d.names[i] : d.name;
      if (indexName.empty() || indexName.size() > 3 || owner.size() > 3 ||
          (!owner.empty() && indexName.size() != 1))
        fail("无效的限定索引名", DiagnosticCode::InvalidQueryShape);
      if (!owner.empty()) {
        name(owner);
        put("@");
      }
      name(indexName);
    }
    if (drop) behavior(d.dropBehavior);
    else if (comment) {
      put(" IS ");
      expr(q, d.commentValue);
    } else if (index->renameTo) {
      put(" RENAME TO ");
      identifier(*index->renameTo);
    } else indexVisibility(*index);
    return;
  }
  const bool alterPgView = q.kind == StatementKind::Alter && d.object == ObjectKind::View &&
      dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile;
  if (alterPgView && (!pg() || targetExtension != SqlExtension::None))
    fail("ALTER VIEW 需要原生 PostgreSQL 目标");
  const auto emitPgViewOptions = [&](bool altering) {
    const auto &options = *d.postgresViewOptions;
    if (!pg() || targetExtension != SqlExtension::None || d.object != ObjectKind::View)
      fail("视图安全与检查选项需要 PostgreSQL 目标");
    if (!options.reset.empty()) {
      if (!altering || options.securityBarrier || options.securityInvoker || options.check)
        fail("RESET 不能与设置视图选项混用", DiagnosticCode::InvalidQueryShape);
      put(" RESET (");
      separated(options.reset, [&](auto key) { put(pgViewOptionName(key)); });
      put(")");
      return;
    }
    put(altering ? " SET (" : " WITH (");
    bool comma = false;
    const auto emitOption = [&](PgViewOptionKey key, std::string_view value) {
      if (comma) put(", ");
      put(pgViewOptionName(key));
      put(" = ");
      put(value);
      comma = true;
    };
    if (options.securityBarrier)
      emitOption(PgViewOptionKey::Barrier, *options.securityBarrier ? "true" : "false");
    if (options.securityInvoker)
      emitOption(PgViewOptionKey::Invoker, *options.securityInvoker ? "true" : "false");
    if (options.check)
      emitOption(PgViewOptionKey::Check, *options.check == PgViewCheck::Local ? "local" : "cascaded");
    if (!comma) fail("视图选项不能为空", DiagnosticCode::InvalidQueryShape);
    put(")");
  };
  const bool redefiningView = q.kind == StatementKind::Alter && d.object == ObjectKind::View && q.source;
  if (redefiningView || d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) {
    if (dialect != program.sourceDialect)
      fail("native view definition requires an explicit target deployment policy");
    if (d.object != ObjectKind::View || !q.source ||
        ((d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) && !mssql()) ||
        (d.sqlServerCreateOrAlter && q.kind != StatementKind::Create))
      fail("invalid native view definition", DiagnosticCode::InvalidQueryShape);
  }
  if (q.kind == StatementKind::Create || redefiningView) {
    put(redefiningView ? "ALTER " : d.sqlServerCreateOrAlter ? "CREATE OR ALTER " : "CREATE ");
    if (d.orReplace)
      put("OR REPLACE ");
    if (d.oracleView && d.object == ObjectKind::View) {
      const auto &view = *d.oracleView;
      if (view.force) put(*view.force ? "FORCE " : "NOFORCE ");
      if (view.editionable) put(*view.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (view.editioning) put("EDITIONING ");
    }
    if (d.mysqlViewOptions) {
      if (d.object != ObjectKind::View || dialect != program.sourceDialect ||
          (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
        fail("view algorithm, definer and security require an explicit target mapping");
      const auto &header = *d.mysqlViewOptions;
      if (header.algorithm != MySqlViewAlgorithm::Unspecified) {
        put("ALGORITHM = ");
        put(mysqlViewAlgorithmName(header.algorithm));
        put(" ");
      }
      if (header.definer) {
        put("DEFINER = ");
        if (header.definer->currentUser) put("CURRENT_USER");
        else {
          literal(header.definer->user);
          put("@");
          literal(header.definer->host);
        }
        put(" ");
      }
      if (header.security != MySqlViewSecurity::Unspecified) {
        put("SQL SECURITY ");
        put(mysqlViewSecurityName(header.security));
        put(" ");
      }
    }
    if (d.globalTemporary)
      put("GLOBAL TEMPORARY ");
    else if (d.temporary)
      put("TEMPORARY ");
    if (d.postgresRecursiveView) {
      if (!pg() || targetExtension != SqlExtension::None ||
          !dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile)
        fail("递归视图需要原生 PostgreSQL 目标");
      if (q.kind != StatementKind::Create || d.object != ObjectKind::View || !q.source ||
          d.columns.empty() || !d.viewCheck.empty() || (d.postgresViewOptions && d.postgresViewOptions->check))
        fail("递归视图的定义不完整或包含检查选项", DiagnosticCode::InvalidQueryShape);
      put("RECURSIVE ");
    }
    if (d.unlogged)
      put("UNLOGGED ");
    if (d.unique)
      put("UNIQUE ");
    if (const auto &index = d.cockroachIndex) {
      if (!pg() || targetExtension != SqlExtension::CockroachDb ||
          program.sourceExtension != SqlExtension::CockroachDb || d.object != ObjectKind::Index)
        fail("目标方言无法保留 CockroachDB 索引定义");
      if ((index->prefix != CockroachIndexPrefix::Ordinary && !d.indexMethod.empty()) ||
          (index->stored == CockroachStoredColumns::None) != d.includeColumns.empty() ||
          (index->bucketCount && (!index->hashSharded || *index->bucketCount < 2)) ||
          (index->legacyBucketCount && !index->bucketCount) ||
          (!index->shardColumns.empty() && !index->hashSharded))
        fail("CockroachDB 索引选项不一致", DiagnosticCode::InvalidQueryShape);
      if (index->prefix == CockroachIndexPrefix::Inverted) put("INVERTED ");
      if (index->prefix == CockroachIndexPrefix::Vector) put("VECTOR ");
    }
    if (d.damengIndexKind) {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
        fail("the target cannot preserve this Dameng index kind");
      put(*d.damengIndexKind == DamengIndexKind::Spatial ? "SPATIAL " : "BITMAP ");
    }
    if (d.oracleIndex && d.oracleIndex->bitmap) put("BITMAP ");
    if (d.mysqlSpecialIndex) mysqlSpecialIndexPrefix(*d.mysqlSpecialIndex);
    object();
    if (d.postgresIndexConcurrently) {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || d.object != ObjectKind::Index)
        fail("concurrent index creation requires native PostgreSQL");
      put(" CONCURRENTLY");
    }
    if (d.object==ObjectKind::Index && d.name.empty()) {
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || d.ifNotExists)
        fail("server-chosen index names require native PostgreSQL creation");
    } else {
      put(" ");
      if (d.ifNotExists) {
        if (trino() && d.object == ObjectKind::View && targetExtension == SqlExtension::PrestoSql)
          fail("CREATE VIEW IF NOT EXISTS is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
        put("IF NOT EXISTS ");
      }
      name(d.name);
    }
    switch (d.object) {
    case ObjectKind::Table: {
      if (!d.likeTable.empty()) {
        put(" LIKE ");
        name(d.likeTable);
        break;
      }
      const auto link = d.postgresPartitionLink;
      if (link) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("partition ancestry requires native PostgreSQL semantics");
        if (link->action != PgPartitionLinkAction::CreateChild || !link->bounds)
          fail("invalid PostgreSQL partition child", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION OF ");
        name(link->relation);
      }
      if (pg() && q.source && (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()))
        fail("typed CREATE TABLE AS needs a separate PostgreSQL deployment plan");
      if (!link && d.definitions.empty() && d.constraints.empty() && d.tableIndexes.empty() && !q.source) {
        if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("zero-column tables require native PostgreSQL semantics");
        put(" ()");
      }
      if (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()) {
        if (!d.tableIndexes.empty() && (!mysql() || dialect!=program.sourceDialect))
          fail("inline MySQL indexes need an explicit target deployment mapping");
        put(" (");
        bool comma=false;
        const auto separator=[&] {
          if (comma) put(", ");
          comma=true;
        };
        const auto positioned=[](const auto &item) { return item.origin.end>item.origin.begin; };
        const bool sourceOrder=pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) &&
            !d.constraints.empty() &&
            std::all_of(d.definitions.begin(),d.definitions.end(),positioned) &&
            std::all_of(d.constraints.begin(),d.constraints.end(),positioned);
        if (d.tableIndexes.empty() && !sourceOrder) {
          for (const auto &col:d.definitions) {
            separator();
            column(q,col);
          }
          for (const auto &key:d.constraints) {
            separator();
            constraint(q,key);
          }
        } else {
          // Source order can affect the server's names for unnamed indexes.
          std::size_t col=0,key=0,index=0;
          while (col<d.definitions.size() || key<d.constraints.size() || index<d.tableIndexes.size()) {
            separator();
            const auto columnAt=col<d.definitions.size()?d.definitions[col].origin.begin:std::string::npos;
            const auto constraintAt=key<d.constraints.size()?d.constraints[key].origin.begin:std::string::npos;
            const auto indexAt=index<d.tableIndexes.size()?d.tableIndexes[index].origin.begin:std::string::npos;
            if (columnAt<=constraintAt && columnAt<=indexAt)
              column(q,d.definitions[col++]);
            else if (constraintAt<=indexAt)
              constraint(q,d.constraints[key++]);
            else {
              tableIndex(q, d.tableIndexes[index++]);
            }
          }
        }
        if (d.db2BusinessPeriod) {
          separator();
          put("PERIOD BUSINESS_TIME (");
          identifier(d.db2BusinessPeriod->start);
          put(", ");
          identifier(d.db2BusinessPeriod->end);
          put(")");
        }
        put(")");
      }
      if (link) postgresPartitionBounds(q, *link->bounds);
      if (d.postgresForeignTable) {
        const auto &foreign = *d.postgresForeignTable;
        if (!foreign.server || q.source || d.postgresPartition)
          fail("invalid foreign table model", DiagnosticCode::InvalidQueryShape);
        if (!foreign.parents.empty()) {
          put(" INHERITS (");
          separated(foreign.parents, [&](const auto &parent) { name(parent); });
          put(")");
        }
        put(" SERVER ");
        identifier(*foreign.server);
        postgresForeignOptions(foreign.options);
      }
      if (d.postgresInheritance) {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
          fail("traditional table inheritance requires the native PostgreSQL target");
        put(" INHERITS (");
        separated(d.postgresInheritance->parents, [&](const auto &parent) { name(parent.name); });
        put(")");
      }
      if (d.postgresPartition) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("table partition keys require the native PostgreSQL partitioning strategy");
        const auto &partition = *d.postgresPartition;
        if (partition.keys.empty()) fail("missing PostgreSQL partition keys", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION BY ");
        put(pgPartitionStrategyName(partition.strategy));
        put(" (");
        separated(partition.keys, [&](const auto &key) {
          if (key.column) identifier(*key.column);
          else {
            const auto kind = expression(q, key.expression).kind;
            const bool parenthesized = kind != ExprKind::Call && kind != ExprKind::Extract && kind != ExprKind::Cast;
            if (parenthesized) put("(");
            expr(q, key.expression, ExpressionRoot::Delimited);
            if (parenthesized) put(")");
          }
          if (!key.collation.empty()) {
            put(" COLLATE ");
            name(key.collation);
          }
          if (!key.operatorClass.empty()) {
            put(" ");
            name(key.operatorClass);
          }
        });
        put(")");
      }
      if (const auto &placement = d.sqlServerTablePlacement) {
        if (!mssql() || targetExtension != SqlExtension::None ||
            !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
          fail("table filegroup or partition scheme placement requires native SQL Server");
        put(" ON ");
        identifier(placement->dataSpace);
        if (placement->partitionColumn) {
          put(" (");
          identifier(*placement->partitionColumn);
          put(")");
        }
      }
      tableOptions(q, d);
      if (q.source) {
        put(" AS ");
        statement(q.source);
        if (d.withNoData)
          put(" WITH NO DATA");
      }
      break;
    }
    case ObjectKind::View:
    case ObjectKind::MaterializedView:
      if (d.timescaleContinuousAggregate)
        fail("TimescaleDB continuous aggregates require native hypertable metadata");
      if (mssql()) {
        if (d.name.empty() || d.name.size()>2 || d.name.back().find('#')==0)
          fail("SQL Server view name requires a non-temporary name with at most a schema qualifier");
        const auto &source=query(q.source);
        if (!source.orderBy.empty() && !source.limit && !source.offset)
          fail("ORDER BY in a SQL Server view requires TOP or OFFSET");
      }
      if (d.object == ObjectKind::MaterializedView && !pg() && !oracle())
        fail("target has no equivalent native materialized view");
      if (!d.columns.empty()) {
        put(" (");
        std::size_t visibility = 0, nextKey = 0;
        for (std::size_t i = 0; i < d.columns.size(); ++i) {
          if (i) put(", ");
          identifier(d.columns[i]);
          if (!d.oracleView) continue;
          const auto &view = *d.oracleView;
          if (visibility < view.visibility.size() && view.visibility[visibility].first == i)
            put(view.visibility[visibility++].second.visible ? " VISIBLE" : " INVISIBLE");
          while (nextKey < view.keys.size() && view.keys[nextKey].aliasesBefore == i + 1) {
            const auto &key = view.keys[nextKey++];
            put(key.inlineColumn ? " " : ", ");
            oracleViewKey(key);
          }
        }
        if (d.oracleView && (visibility != d.oracleView->visibility.size() || nextKey != d.oracleView->keys.size()))
          fail("invalid Oracle view alias position");
        put(")");
      }
      if (d.object == ObjectKind::MaterializedView &&
          (!d.postgresAccessMethod.empty() || !d.postgresIndexStorage.empty() ||
           !d.tablespace.empty())) {
        if (!pg() || !usesCoreSqlGrammar(program.sourceExtension))
          fail("materialized-view storage options require native PostgreSQL");
        if (!d.postgresAccessMethod.empty()) {
          put(" USING ");
          identifier(d.postgresAccessMethod);
        }
        if (!d.postgresIndexStorage.empty()) {
          put(" WITH");
          postgresIndexOptions(d.postgresIndexStorage, true);
        }
        if (!d.tablespace.empty()) {
          put(" TABLESPACE ");
          identifier(d.tablespace);
        }
      }
      if (d.postgresViewOptions) emitPgViewOptions(false);
      if (!d.sqlServerViewAttributes.empty()) {
        put(" WITH ");
        separated(d.sqlServerViewAttributes, [&](auto attribute) { put(sqlServerViewAttributeName(attribute)); });
      }
      if (d.object == ObjectKind::MaterializedView && (d.damengStorage || d.oracleView)) {
        if (d.damengStorage) damengStorage(*d.damengStorage);
        if (d.oracleView) oracleMaterializedOptions(*d.oracleView);
      } else if (d.oracleView && d.oracleView->bequeathCurrentUser)
        put(*d.oracleView->bequeathCurrentUser ? " BEQUEATH CURRENT_USER" : " BEQUEATH DEFINER");
      put(" AS ");
      statement(q.source);
      if (d.object == ObjectKind::MaterializedView && d.withNoData) {
        if (!pg())
          fail("deferred materialized-view population has different semantics");
        put(" WITH NO DATA");
      }
      if (d.oracleView && d.oracleView->restriction) {
        const auto &view = *d.oracleView;
        put(*view.restriction == OracleViewRestriction::ReadOnly ? " WITH READ ONLY" : " WITH CHECK OPTION");
        if (view.constraint) {
          put(" CONSTRAINT ");
          identifier(*view.constraint);
        }
      } else if (!d.viewCheck.empty()) {
        if (d.viewCheck != "LOCAL" && d.viewCheck != "CASCADED" &&
            d.viewCheck != "DEFAULT")
          fail("invalid view check option");
        put(" WITH ");
        if (d.viewCheck != "DEFAULT") {
          put(d.viewCheck);
          put(" ");
        }
        put("CHECK OPTION");
      }
      break;
    case ObjectKind::Index: {
      if (d.yugabyteIndexNonconcurrently)
        fail("target syntax cannot preserve an explicit YugabyteDB index build mode");
      if (std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return key.yugabyteOrder != YugabyteIndexOrder::Implicit;
          }))
        fail("target has no proven mapping for YugabyteDB index key distribution");
      if (pg() && d.name.size()>1)
        fail("PostgreSQL CREATE INDEX names cannot have a schema qualifier");
      if (pg() && d.indexMethod.size()>1)
        fail("PostgreSQL index access methods cannot have a schema qualifier");
      const bool postgresOptions = d.postgresIndexOnly || d.postgresIndexDescendants ||
          d.postgresIndexNullsDistinct || !d.postgresIndexStorage.empty() ||
          std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return !key.collation.empty() || !key.operatorClass.empty() || !key.operatorClassOptions.empty();
          });
      if (postgresOptions && (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres)))
        fail("index options require preservation of native PostgreSQL behavior");
      if (d.postgresIndexOnly && d.postgresIndexDescendants)
        fail("ONLY and explicit descendants are mutually exclusive", DiagnosticCode::InvalidQueryShape);
      put(d.postgresIndexOnly ? " ON ONLY " : " ON ");
      name(d.indexedTable);
      if (d.postgresIndexDescendants) put("*");
      if (!d.indexMethod.empty()) {
        put(" USING ");
        name(d.indexMethod);
      }
      put(" (");
      if (d.keys.empty())
        fail("index has no keys", DiagnosticCode::InvalidQueryShape);
      if (const auto error = mysql_array_index::shapeError(d.keys)) fail(error->message, error->code);
      separated(d.keys, [&](const auto &key) {
        if (mssql()) {
          const auto &column=expression(q,key.expression);
          if (column.kind!=ExprKind::Name || column.name.size()!=1 || key.prefixLength || !key.nulls.empty())
            fail("SQL Server index keys require unqualified columns");
        }
        const auto &value = expression(q, key.expression);
        const bool postgresExpression=pg() &&
            !(value.kind == ExprKind::Name && value.name.size() == 1);
        indexExpression(q, key, postgresExpression);
        if (key.prefixLength) {
          put("(");
          expr(q, key.prefixLength);
          put(")");
        }
        if (!key.collation.empty()) {
          put(" COLLATE ");
          put(collationName(key.collation));
        }
        if (!key.operatorClass.empty()) {
          if (key.operatorClass.size() > 2)
            fail("invalid PostgreSQL index operator class", DiagnosticCode::InvalidQueryShape);
          put(" ");
          name(key.operatorClass);
          if (!key.operatorClassOptions.empty()) postgresIndexOptions(key.operatorClassOptions, false);
        } else if (!key.operatorClassOptions.empty())
          fail("operator class options require an operator class", DiagnosticCode::InvalidQueryShape);
        if (key.descending)
          put(" DESC");
        else if (key.mysqlExplicitAsc)
          put(" ASC");
        if (!key.nulls.empty()) {
          if (key.nulls != "FIRST" && key.nulls != "LAST")
            fail("invalid NULL ordering");
          put(" NULLS ");
          put(key.nulls);
        }
      });
      put(")");
      if (d.oracleDomainIndex) {
        oracleDomainIndex(q, *d.oracleDomainIndex);
        break;
      }
      if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
      if (d.mysqlIndexMethod != TableIndexMethod::Default) {
        if (!nativeKeyOptions()) fail("索引访问方法需要原数据库方言");
        put(d.mysqlIndexMethod == TableIndexMethod::Btree ? " USING BTREE" : " USING HASH");
      }
      if (d.dorisIndex) dorisIndexOptions(*d.dorisIndex);
      if (d.starRocksIndex) starRocksIndexOptions(*d.starRocksIndex);
      if (d.mysqlIndexComment) mysqlIndexComment(*d.mysqlIndexComment);
      if (d.mysqlSpecialIndex) mysqlIndexParser(*d.mysqlSpecialIndex);
      if (d.indexScope != IndexScope::Unspecified) {
        if (!dialectPrinterTraits(dialect).isOceanBaseEngine) fail("target cannot preserve OceanBase index scope");
        put(d.indexScope == IndexScope::Local ? " LOCAL" : " GLOBAL");
      }
      if (d.mysqlIndexVisibility) mysqlIndexVisibility(*d.mysqlIndexVisibility);
      if (d.cockroachIndex && d.cockroachIndex->hashSharded) {
        put(" USING HASH");
        if (d.cockroachIndex->legacyBucketCount)
          put(" WITH BUCKET_COUNT = " + std::to_string(*d.cockroachIndex->bucketCount));
      }
      if (!d.includeColumns.empty()) {
        put(" ");
        put(d.cockroachIndex ? cockroachStoredName(d.cockroachIndex->stored) : std::string_view("INCLUDE"));
        put(" (");
        separated(d.includeColumns, [&](const auto &n) { identifier(n); });
        put(")");
      }
      if (d.postgresIndexNullsDistinct)
        put(*d.postgresIndexNullsDistinct ? " NULLS DISTINCT" : " NULLS NOT DISTINCT");
      if (!d.postgresIndexStorage.empty() || (d.cockroachIndex &&
          ((d.cockroachIndex->bucketCount && !d.cockroachIndex->legacyBucketCount) ||
           !d.cockroachIndex->shardColumns.empty()))) {
        put(" WITH");
        postgresIndexOptions(d.postgresIndexStorage, true, d.cockroachIndex.get());
      }
      if (!d.tablespace.empty()) {
        if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("index TABLESPACE requires native PostgreSQL");
        put(" TABLESPACE ");
        identifier(d.tablespace);
      }
      if (d.damengStorage) damengStorage(*d.damengStorage);
      if (d.predicate && (dialectPrinterTraits(dialect).isTiDbEngine || dialectPrinterTraits(program.sourceDialect).isTiDbEngine)) {
        tiDbIndexPredicate(q, d.predicate);
      } else if (d.predicate) {
        if (mssql() && !validSqlServerIndexFilter(d.predicate,
            [&](ExprId id)->const ModelExpression & {return expression(q,id);}))
          fail("target SQL Server filtered index cannot preserve this predicate");
        put(" WHERE ");
        expr(q, d.predicate);
      }
      if (const auto &index = d.cockroachIndex; index && index->visibility != CockroachVisibility::Default)
        indexVisibility(*index);
      mysqlDdlDirectives(d);
      break;
    }
    case ObjectKind::Sequence:
      sequence(q, d);
      break;
    case ObjectKind::Type:
      if (mssql()) {
        if (d.definitions.empty())
          fail("Transact-SQL table types require column definitions", DiagnosticCode::InvalidQueryShape);
        put(" AS TABLE ");
        sqlServerLocalTableDefinition(q, d);
        break;
      }
      if (d.postgresEnumLabels) {
        put(" AS ENUM (");
        separated(*d.postgresEnumLabels, [&](const auto &label) { literal(label.value); });
      } else {
        put(" AS (");
        separated(d.definitions, [&](const auto &field) {
          identifier(field.name);
          put(" ");
          type(field.type);
          if (!field.collation.empty()) {
            put(" COLLATE ");
            name(field.collation);
          }
        });
      }
      put(")");
      break;
    case ObjectKind::TableGroup:
    case ObjectKind::Schema:
    case ObjectKind::Database:
      tableOptions(q, d);
      break;
    case ObjectKind::LoadableFunction:
    case ObjectKind::Column:
    case ObjectKind::Function:
    case ObjectKind::Procedure:
    case ObjectKind::Routine:
    case ObjectKind::Macro:
    case ObjectKind::Timeseries:
    case ObjectKind::Projection:
    case ObjectKind::Tablespace:
    case ObjectKind::IgniteZone:
      fail("invalid CREATE object dispatch", DiagnosticCode::InvalidQueryShape);
    }
  } else if (q.kind == StatementKind::Alter) {
    const bool maria = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb), tidb = dialectPrinterTraits(dialect).isTiDbEngine;
    put("ALTER ");
    object();
    put(" ");
    if (d.ifExists) {
      if (!pg() && !(oracle() && oracleExistenceGuardObject(d.object)) &&
          !(maria && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)))
        fail("target cannot preserve ALTER IF EXISTS for this object");
      put("IF EXISTS ");
    }
    if (d.postgresAlterScope != PgAlterTableScope::Implicit &&
        (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension)))
      fail("ALTER TABLE inheritance scope requires native PostgreSQL");
    if (d.postgresAlterScope == PgAlterTableScope::Only) put("ONLY ");
    name(d.name);
    if (d.damengAutoIncrementStart) {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng) fail("the target cannot preserve the Dameng AUTO_INCREMENT boundary");
      put(" AUTO_INCREMENT=" + std::to_string(*d.damengAutoIncrementStart));
      return;
    }
    if (d.damengStorage) { damengStorage(*d.damengStorage); return; }
    if (d.postgresTypeAlter) {
      put(" ");
      std::visit([&](const auto &change) {
        using Change = std::decay_t<decltype(change)>;
        if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) {
          put("RENAME TO ");
          identifier(change.newName);
        } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
          put("SET SCHEMA ");
          identifier(change.schema);
        } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
          put("OWNER TO ");
          if (change.name) identifier(*change.name);
          else put(postgresRoleReferenceName(change.kind));
        } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
          if (change.action == PgEnumValueAction::Rename) {
            if (!change.existing) fail("missing original enum label", DiagnosticCode::InvalidQueryShape);
            put("RENAME VALUE ");
            literal(change.existing->value);
            put(" TO ");
            literal(change.label.value);
          } else {
            put(change.ifNotExists ? "ADD VALUE IF NOT EXISTS " : "ADD VALUE ");
            literal(change.label.value);
            if (change.existing) {
              put(change.action == PgEnumValueAction::InsertBefore ? " BEFORE " : " AFTER ");
              literal(change.existing->value);
            }
          }
        } else {
          separated(change, [&](const auto &attribute) {
            using Action = PgTypeAttributeAction;
            switch (attribute.action) {
            case Action::Add: put("ADD ATTRIBUTE "); break;
            case Action::Drop: put(attribute.ifExists ? "DROP ATTRIBUTE IF EXISTS " : "DROP ATTRIBUTE "); break;
            case Action::Rename: put("RENAME ATTRIBUTE "); break;
            case Action::Retype: put("ALTER ATTRIBUTE "); break;
            }
            identifier(attribute.attribute);
            if (attribute.newName) {
              put(" TO ");
              identifier(*attribute.newName);
            }
            if (attribute.type) {
              put(attribute.action == Action::Retype ? " TYPE " : " ");
              type(*attribute.type);
              if (!attribute.collation.empty()) {
                put(" COLLATE ");
                name(attribute.collation);
              }
            }
            behavior(attribute.behavior);
          });
        }
      }, *d.postgresTypeAlter);
      return;
    }
    if (d.oracleView) {
      const auto &view = *d.oracleView;
      if (view.action == OracleViewAction::ModifyMaterialized) oracleMaterializedOptions(view);
      else {
        put(" ");
        put(oracleViewActionName(view.action));
        if (view.action == OracleViewAction::AddKey) {
          if (view.keys.size() != 1) fail("ALTER VIEW ADD requires a single constraint");
          put(" ");
          oracleViewKey(view.keys.front());
        } else if (view.action == OracleViewAction::ModifyReliance || view.action == OracleViewAction::DropNamed) {
          if (!view.constraint) fail("ALTER VIEW requires a constraint name");
          put(" ");
          identifier(*view.constraint);
          if (view.action == OracleViewAction::ModifyReliance) {
            if (!view.alteredReliance) fail("MODIFY CONSTRAINT requires RELY or NORELY");
            put(*view.alteredReliance ? " RELY" : " NORELY");
          }
        } else if (view.action == OracleViewAction::DropUnique) {
          put(" (");
          separated(view.uniqueColumns, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (alterPgView) {
      if (const auto &owner = d.postgresViewOwner) {
        put(" OWNER TO ");
        if (owner->name) identifier(*owner->name);
        else put(postgresRoleReferenceName(owner->kind));
        return;
      }
      if (d.postgresViewSchema) {
        put(" SET SCHEMA ");
        identifier(*d.postgresViewSchema);
        return;
      }
      if (d.postgresViewOptions) {
        emitPgViewOptions(true);
        return;
      }
      if (d.actions.size() != 1 ||
          (d.actions.front().kind != AlterKind::RenameTable && d.actions.front().kind != AlterKind::RenameColumn &&
           d.actions.front().kind != AlterKind::SetDefault && d.actions.front().kind != AlterKind::DropDefault))
        fail("不支持的 ALTER VIEW 操作", DiagnosticCode::InvalidQueryShape);
    }
    if (d.postgresAlterScope == PgAlterTableScope::Descendants) put(" *");
    if (d.oraclePartitionOperation) {
      oraclePartitionOperation(q, *d.oraclePartitionOperation);
      return;
    }
    if (const auto &link = d.postgresPartitionLink) {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
        fail("attach and detach require native PostgreSQL partition semantics");
      if (link->action == PgPartitionLinkAction::CreateChild)
        fail("invalid PostgreSQL partition action", DiagnosticCode::InvalidQueryShape);
      put(link->action == PgPartitionLinkAction::Attach ? " ATTACH PARTITION " : " DETACH PARTITION ");
      name(link->relation);
      if (link->bounds) postgresPartitionBounds(q, *link->bounds);
      if (link->polarSkipConstraintValidation) {
        if (link->action != PgPartitionLinkAction::Attach || !link->bounds ||
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
          fail("NOCHECK_CONSTRAINT requires PolarDB partition validation semantics");
        put(" NOCHECK_CONSTRAINT");
      }
      if (link->action == PgPartitionLinkAction::DetachConcurrently) put(" CONCURRENTLY");
      else if (link->action == PgPartitionLinkAction::FinalizeDetach) put(" FINALIZE");
      return;
    }
    if (d.object == ObjectKind::Sequence) {
      sequence(q, d);
      return;
    }
    if (d.object == ObjectKind::Table && d.tiDbTtl && d.actions.empty()) {
      tiDbTtlOptions(q, *d.tiDbTtl);
      return;
    }
    if (d.object == ObjectKind::TableGroup && !d.oceanBaseTableGroupMembers.empty()) {
      if (targetExtension != SqlExtension::OceanBaseOracle)
        fail("adding members to a table group requires the OceanBase Oracle target profile");
      put(" ADD TABLE ");
      separated(d.oceanBaseTableGroupMembers, [&](const auto &member) { name(member.table); });
      return;
    }
    if ((d.object == ObjectKind::Table || d.object == ObjectKind::TableGroup) &&
        !d.distribution.empty() && d.actions.empty()) {
      distributionOptions(d, true);
      return;
    }
    if ((d.object != ObjectKind::Table && !alterPgView) ||
        (d.actions.empty() && !d.partition && !d.partitionOperation && !d.tableComment && d.mysqlAlterDirectives.empty()))
      fail("unsupported ALTER shape");
    if (!d.actions.empty() && d.actions.front().tableConstraintMode &&
        d.actions.front().kind != AlterKind::TableConstraintMode) {
      if (!dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || targetExtension != SqlExtension::None)
        fail("ADD constraint validation controls require native SQL Server");
      const auto validate = d.actions.front().tableConstraintMode->validateExisting;
      if (!validate) fail("ADD requires an explicit validation option here", DiagnosticCode::InvalidQueryShape);
      put(*validate ? " WITH CHECK ADD " : " WITH NOCHECK ADD ");
      separated(d.actions, [&](const auto &action) {
        if (!action.tableConstraintMode || action.tableConstraintMode->validateExisting != validate)
          fail("inconsistent SQL Server ADD validation options", DiagnosticCode::InvalidQueryShape);
        if (action.kind == AlterKind::AddConstraint && action.constraint) constraint(q, *action.constraint);
        else if (action.kind == AlterKind::AddColumn && action.column) column(q, *action.column);
        else fail("invalid SQL Server guarded ADD action", DiagnosticCode::InvalidQueryShape);
      });
      return;
    }
    if (d.actions.size() > 1 && mssql() && targetExtension == SqlExtension::None &&
        std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
          return !action.tableConstraintMode && !action.ifNotExists &&
              ((action.kind == AlterKind::AddColumn && action.column) ||
               (action.kind == AlterKind::AddConstraint && action.constraint));
        })) {
      put(" ADD ");
      separated(d.actions, [&](const auto &action) {
        if (action.kind == AlterKind::AddColumn) column(q, *action.column);
        else constraint(q, *action.constraint);
      });
      return;
    }
    if (!d.actions.empty() && mssql() && targetExtension == SqlExtension::None &&
        std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
          return action.name && !action.constraint &&
                 (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint);
        })) {
      put(" DROP ");
      separated(d.actions, [&](const auto &action) {
        if (action.dropBehavior != DropBehavior::Default)
          fail("SQL Server cannot preserve this ALTER TABLE DROP behavior");
        put(action.kind == AlterKind::DropColumn ? "COLUMN " : "CONSTRAINT ");
        if (action.ifExists) put("IF EXISTS ");
        identifier(*action.name);
      });
      return;
    }
    if (!d.actions.empty()) put(" ");
    if (dameng() && program.sourceExtension == SqlExtension::Dameng && d.actions.size() > 1 &&
        std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AddColumn && action.column && action.ifNotExists;
        })) {
      put("ADD COLUMN IF NOT EXISTS (");
      separated(d.actions, [&](const auto &action) { column(q, *action.column); });
      put(")");
      return;
    }
    if (oracle() && d.actions.size() > 1 &&
        std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::ModifyColumn && action.column;
        })) {
      put("MODIFY (");
      separated(d.actions, [&](const auto &action) { column(q, *action.column, true); });
      put(")");
      return;
    }
    separated(d.actions, [&](const auto &a) {
      if (a.ifExists && (a.kind == AlterKind::ModifyColumn || a.kind == AlterKind::ChangeColumn) &&
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::MySqlGuardedColumnReplacement))
        fail("target cannot preserve guarded column replacement");
      switch (a.kind) {
      case AlterKind::ValidateConstraint:
      case AlterKind::RenameConstraint: {
        const bool rename = a.kind == AlterKind::RenameConstraint;
        const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
        const bool postgres = dialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && targetExtension == SqlExtension::None;
        const bool oracleStyle = rename && oracle() && (targetExtension == SqlExtension::None || dameng());
        if (!native || (!postgres && !oracleStyle))
          fail("constraint maintenance requires original dialect semantics");
        if (!a.name || (rename && (!a.newName || d.actions.size() != 1)))
          fail("invalid PostgreSQL constraint action", DiagnosticCode::InvalidQueryShape);
        put(rename ? "RENAME CONSTRAINT " : "VALIDATE CONSTRAINT ");
        identifier(*a.name);
        if (rename) {
          put(" TO ");
          identifier(*a.newName);
        }
        break;
      }
      case AlterKind::SetConstraintTiming:
      case AlterKind::SetColumnStorage:
        fail("Aurora DSQL ALTER TABLE action is available for local analysis");
      case AlterKind::PostgresForeignOptions:
        if (!d.postgresForeignTable || a.postgresForeignOptions.empty())
          fail("OPTIONS requires a foreign table", DiagnosticCode::InvalidQueryShape);
        if (a.name) {
          put("ALTER COLUMN ");
          identifier(*a.name);
        }
        postgresForeignOptions(a.postgresForeignOptions, a.name.has_value());
        break;
      case AlterKind::PostgresTriggerMode:
      case AlterKind::PostgresRuleMode:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("trigger and rule firing modes require native PostgreSQL");
        switch (a.fireMode) {
        case PgTableFireMode::Origin: put("ENABLE "); break;
        case PgTableFireMode::Disabled: put("DISABLE "); break;
        case PgTableFireMode::Replica: put("ENABLE REPLICA "); break;
        case PgTableFireMode::Always: put("ENABLE ALWAYS "); break;
        }
        put(a.kind == AlterKind::PostgresRuleMode ? "RULE " : "TRIGGER ");
        if (a.triggerSelector == PgTriggerSelector::All) put("ALL");
        else if (a.triggerSelector == PgTriggerSelector::User) put("USER");
        else {
          if (!a.name) fail("missing PostgreSQL trigger or rule name", DiagnosticCode::InvalidQueryShape);
          identifier(*a.name);
        }
        break;
      case AlterKind::PostgresSetLogged:
      case AlterKind::PostgresSetUnlogged:
        if (dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
            targetExtension != SqlExtension::None)
          fail("SET LOGGED and SET UNLOGGED require native PostgreSQL storage semantics");
        put(a.kind == AlterKind::PostgresSetLogged ? "SET LOGGED" : "SET UNLOGGED");
        break;
      case AlterKind::PostgresClusterIndex:
        if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
          fail("clustering index selection requires native PostgreSQL");
        if (a.name) {
          put("CLUSTER ON ");
          identifier(*a.name);
        } else put("SET WITHOUT CLUSTER");
        break;
      case AlterKind::PostgresReplicaIdentity:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("replica identity requires the PostgreSQL logical replication protocol");
        put("REPLICA IDENTITY ");
        switch (a.replicaIdentity) {
        case PgReplicaIdentity::Default: put("DEFAULT"); break;
        case PgReplicaIdentity::Full: put("FULL"); break;
        case PgReplicaIdentity::Nothing: put("NOTHING"); break;
        case PgReplicaIdentity::Index:
          if (!a.name) fail("missing replica identity index name", DiagnosticCode::InvalidQueryShape);
          put("USING INDEX ");
          identifier(*a.name);
          break;
        }
        break;
      case AlterKind::EnableRowSecurity:
      case AlterKind::DisableRowSecurity:
      case AlterKind::ForceRowSecurity:
      case AlterKind::NoForceRowSecurity:
        if (!pg() || program.sourceDialect != dialect)
          fail("row-level security settings require PostgreSQL table security semantics");
        put(a.kind == AlterKind::EnableRowSecurity ? "ENABLE " :
            a.kind == AlterKind::DisableRowSecurity ? "DISABLE " :
            a.kind == AlterKind::ForceRowSecurity ? "FORCE " : "NO FORCE ");
        put("ROW LEVEL SECURITY");
        break;
      case AlterKind::AddColumn:
        if (!a.column)
          fail("ADD missing column", DiagnosticCode::InvalidQueryShape);
        if (a.ifNotExists && !pg() && !maria && !tidb && !dameng())
          fail("target cannot preserve ADD COLUMN IF NOT EXISTS");
        if (a.dorisChange && a.dorisChange->group) {
          if (a.origin.begin == a.dorisChange->group->begin) put("ADD COLUMN (");
          column(q, *a.column);
          if (a.origin.end == a.dorisChange->group->end) put(")");
        } else {
          put(a.ifNotExists ? "ADD COLUMN IF NOT EXISTS " : isDorisGrammar(targetExtension) ? "ADD COLUMN " : "ADD ");
          column(q, *a.column);
        }
        break;
      case AlterKind::AddIndex:
        if (!a.index)
          fail("ADD INDEX missing its index definition", DiagnosticCode::InvalidQueryShape);
        if (program.sourceDialect != dialect || (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) &&
            !(targetExtension == SqlExtension::StarRocks && a.index->starRocks) &&
            !(isDorisGrammar(targetExtension) && a.index->doris)))
          fail("ADD INDEX requires a native MySQL-family target");
        if (a.ifNotExists && !a.index->doris && !mysqlAlterIndexGuard(dialect, a.kind, a.index->unique))
          fail("target cannot preserve ADD INDEX IF NOT EXISTS");
        put("ADD ");
        tableIndex(q, *a.index, a.ifNotExists);
        break;
      case AlterKind::DropIndex:
      case AlterKind::RenameIndex:
      case AlterKind::SetIndexVisibility: {
        if (program.sourceDialect != dialect || (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) &&
            !(isOlapExtension(targetExtension) && program.sourceExtension == targetExtension &&
              a.kind == AlterKind::DropIndex)))
          fail("index maintenance requires a native MySQL-family target");
        const bool rename = a.kind == AlterKind::RenameIndex;
        const bool visibility = a.kind == AlterKind::SetIndexVisibility;
        if (!a.name || (rename && !a.newName))
          fail("index maintenance needs an index name", DiagnosticCode::InvalidQueryShape);
        put(visibility ? "ALTER INDEX " : rename ? "RENAME INDEX " : "DROP INDEX ");
        if (a.ifExists) {
          if (!mysqlAlterIndexGuard(dialect, a.kind) && !isDorisGrammar(targetExtension))
            fail("target cannot preserve index IF EXISTS");
          put("IF EXISTS ");
        }
        identifier(*a.name);
        if (rename) {
          put(" TO ");
          identifier(*a.newName);
        }
        if (visibility) {
          if (!a.indexVisibility) fail("missing index visibility", DiagnosticCode::InvalidQueryShape);
          mysqlIndexVisibility(*a.indexVisibility);
        }
        break;
      }
      case AlterKind::DropColumn:
        if (!a.name)
          fail("DROP missing column");
        put("DROP COLUMN ");
        if (a.ifExists) {
          if (!pg() && !mssql() && !maria && !tidb && !dameng())
            fail("target cannot preserve DROP COLUMN IF EXISTS");
          put("IF EXISTS ");
        }
        identifier(*a.name);
        break;
      case AlterKind::MySqlTableRebuild:
      case AlterKind::MySqlTableCharacterSet: {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
          fail("table rebuild and character set changes require native MySQL storage semantics");
        if (a.kind == AlterKind::MySqlTableRebuild) {
          put("FORCE");
          break;
        }
        if (!a.mysqlTableCharacterSet)
          fail("missing MySQL character set action", DiagnosticCode::InvalidQueryShape);
        const auto &change = *a.mysqlTableCharacterSet;
        if (change.convertsColumns) put("CONVERT TO CHARACTER SET ");
        else if (change.characterSet) put("DEFAULT CHARACTER SET ");
        if (change.databaseDefault) put("DEFAULT");
        else if (change.characterSet) identifier(*change.characterSet);
        if (change.collation) {
          put(change.characterSet || change.databaseDefault ? " COLLATE " : "DEFAULT COLLATE ");
          identifier(*change.collation);
        }
        break;
      }
      case AlterKind::MySqlIndexKeysMode:
        if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None || !a.mysqlIndexKeysEnabled)
          fail("KEYS index control requires the native MySQL storage engine");
        put(*a.mysqlIndexKeysEnabled ? "ENABLE KEYS" : "DISABLE KEYS");
        break;
      case AlterKind::TableConstraintMode: {
        const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
        const bool oracleStyle = oracle() && (targetExtension == SqlExtension::None || dameng());
        const bool sqlServerStyle = mssql() && targetExtension == SqlExtension::None;
        if (!native || (!oracleStyle && !sqlServerStyle))
          fail("constraint state changes require the source dialect");
        if (!a.tableConstraintMode || d.actions.size() != 1 ||
            (oracleStyle && a.tableConstraintMode->names.size() != 1))
          fail("invalid ALTER TABLE constraint control", DiagnosticCode::InvalidQueryShape);
        const auto &mode = *a.tableConstraintMode;
        if (sqlServerStyle) {
          if (mode.validateExisting) put(*mode.validateExisting ? "WITH CHECK " : "WITH NOCHECK ");
          put(mode.enabled ? "CHECK CONSTRAINT " : "NOCHECK CONSTRAINT ");
        } else {
          put(mode.enabled ? "ENABLE " : "DISABLE ");
          if (!dameng() && mode.validateExisting) put(*mode.validateExisting ? "VALIDATE " : "NOVALIDATE ");
          put("CONSTRAINT ");
        }
        if (mode.names.empty()) put("ALL");
        else separated(mode.names, [&](const auto &constraint) { identifier(constraint); });
        if (dameng() && mode.validateExisting) put(*mode.validateExisting ? " VALIDATE" : " NOVALIDATE");
        break;
      }
      case AlterKind::TableTriggerMode: {
        const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
        const bool oracleStyle = oracle() && (targetExtension == SqlExtension::None || dameng());
        const bool sqlServerStyle = mssql() && targetExtension == SqlExtension::None;
        if (!native || (!oracleStyle && !sqlServerStyle))
          fail("table trigger control requires native trigger semantics");
        if (!a.tableTriggerMode || d.actions.size() != 1 ||
            (oracleStyle && !a.tableTriggerMode->names.empty()))
          fail("invalid ALTER TABLE trigger control", DiagnosticCode::InvalidQueryShape);
        put(a.tableTriggerMode->enabled ? "ENABLE " : "DISABLE ");
        if (oracleStyle) put("ALL TRIGGERS");
        else {
          put("TRIGGER ");
          if (a.tableTriggerMode->names.empty()) put("ALL");
          else separated(a.tableTriggerMode->names, [&](const auto &trigger) { identifier(trigger); });
        }
        break;
      }
      case AlterKind::MySqlSetCheckEnforcement:
      case AlterKind::MySqlSetConstraintEnforcement:
      case AlterKind::MySqlDropCheck:
        if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
          fail("CHECK maintenance requires native MySQL");
        if (!a.name || a.checkEnforced.has_value() != (a.kind != AlterKind::MySqlDropCheck))
          fail("invalid MySQL constraint maintenance action", DiagnosticCode::InvalidQueryShape);
        put(a.kind == AlterKind::MySqlSetConstraintEnforcement ? "ALTER CONSTRAINT " :
            a.checkEnforced ? "ALTER CHECK " : "DROP CHECK ");
        identifier(*a.name);
        if (a.checkEnforced) put(*a.checkEnforced ? " ENFORCED" : " NOT ENFORCED");
        break;
      case AlterKind::SetColumnVisibility:
        if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !dameng()) || program.sourceDialect != dialect ||
            (dameng() && program.sourceExtension != SqlExtension::Dameng) || !a.name || !a.columnVisibility)
          fail("column visibility alteration requires native MySQL or Dameng");
        put("ALTER COLUMN ");
        identifier(*a.name);
        put(a.columnVisibility->visible ? " SET VISIBLE" : dameng() ? " SET NOT VISIBLE" : " SET INVISIBLE");
        break;
      case AlterKind::RenameColumn:
        if (!a.name || !a.newName)
          fail("RENAME missing name");
        put("RENAME COLUMN ");
        identifier(*a.name);
        put(" TO ");
        identifier(*a.newName);
        break;
      case AlterKind::RenameTable:
        if (!a.newName)
          fail("RENAME missing new name");
        put("RENAME TO ");
        identifier(*a.newName);
        break;
      case AlterKind::AlterType:
        if (!a.name || !a.type)
          fail("ALTER TYPE missing fields");
        put("ALTER COLUMN ");
        identifier(*a.name);
        put(mssql() ? " " : " TYPE ");
        type(*a.type);
        if (a.value) {
          put(" USING ");
          expr(q, a.value);
        }
        if (a.nullable)
          put(*a.nullable ? " NULL" : " NOT NULL");
        break;
      case AlterKind::SetGenerationExpression:
      case AlterKind::DropGenerationExpression:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("ALTER generation expression requires native PostgreSQL semantics");
        if (!a.name) fail("ALTER generation expression is missing its column");
        put("ALTER COLUMN ");
        identifier(*a.name);
        if (a.kind == AlterKind::SetGenerationExpression) {
          put(" SET EXPRESSION AS (");
          expr(q, a.value);
          put(")");
        } else {
          put(" DROP EXPRESSION");
          if (a.ifExists) put(" IF EXISTS");
        }
        break;
      case AlterKind::SetDefault:
      case AlterKind::DropDefault:
      case AlterKind::SetNotNull:
      case AlterKind::DropNotNull:
        if (!a.name)
          fail("ALTER missing column");
        put("ALTER COLUMN ");
        identifier(*a.name);
        switch (a.kind) {
        case AlterKind::SetDefault:
          if (dialectPrinterTraits(dialect).isTiDbEngine && !a.defaultParenthesized) {
            const auto &value=expression(q,a.value);
            const bool literal=value.kind==ExprKind::Number || value.kind==ExprKind::String ||
              value.kind==ExprKind::Null || value.kind==ExprKind::Boolean;
            const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
              (value.value=="+" || value.value=="-") && expression(q,value.operands.front()).kind==ExprKind::Number;
            if (!literal && !signedNumber) fail("TiDB ALTER DEFAULT expressions require parentheses");
          }
          if (a.defaultOnNull && (!dameng() || program.sourceExtension != SqlExtension::Dameng))
            fail("ON NULL defaults require a proven native target mapping");
          put(a.defaultOnNull ? " SET DEFAULT ON NULL " : " SET DEFAULT ");
          if (a.defaultParenthesized) put("(");
          expr(q, a.value);
          if (a.defaultParenthesized) put(")");
          break;
        case AlterKind::DropDefault:
          put(" DROP DEFAULT");
          break;
        case AlterKind::SetNotNull:
          put(" SET NOT NULL");
          break;
        default:
          put(dameng() ? " SET NULL" : " DROP NOT NULL");
        }
        break;
      case AlterKind::AddConstraint:
        if (!a.constraint)
          fail("ADD missing constraint");
        put("ADD ");
        constraint(q, *a.constraint);
        if (a.postgresNotValid) {
          if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
              dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
            fail("deferred validation requires native PostgreSQL constraint semantics");
          put(" NOT VALID");
        }
        break;
      case AlterKind::DropConstraint:
        if (a.constraint && a.constraint->kind == ConstraintKind::PrimaryKey) {
          if (oracle() && (program.sourceDialect != dialect || program.sourceExtension != targetExtension))
            fail("DROP PRIMARY KEY requires original Oracle-style semantics");
          if (!mysql() && !oracle())
            fail("target requires a constraint name to drop a primary key");
          put("DROP PRIMARY KEY");
        } else if (a.constraint && a.constraint->kind == ConstraintKind::Unique) {
          if (!oracle() || !dialectPrinterTraits(program.sourceProfile()).isExactOracleProfile || targetExtension != SqlExtension::None)
            fail("DROP UNIQUE by column list requires Oracle");
          put("DROP UNIQUE ");
          put("(");
          separated(a.constraint->columns, [&](const auto &column) { identifier(column); });
          put(")");
        } else if (a.constraint && a.constraint->kind == ConstraintKind::ForeignKey) {
          if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
              dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None || !a.name)
            fail("DROP FOREIGN KEY requires native MySQL");
          put("DROP FOREIGN KEY ");
          identifier(*a.name);
        } else {
          if (!a.name)
            fail("DROP missing constraint");
          put("DROP CONSTRAINT ");
          if (a.ifExists) {
            if (!pg() && !mssql()) fail("target cannot preserve DROP CONSTRAINT IF EXISTS");
            put("IF EXISTS ");
          }
          identifier(*a.name);
        }
        if (a.oracleConstraintDropOnline &&
            (dialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || targetExtension != SqlExtension::None ||
             !dialectPrinterTraits(program.sourceProfile()).isExactOracleProfile))
          fail("online constraint drops require native Oracle semantics");
        if (a.constraintIndexDrop != ConstraintIndexDrop::Default) {
          if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
              (targetExtension != SqlExtension::None && !dameng()))
            fail("constraint index disposition requires native Oracle or Dameng");
          behavior(a.dropBehavior);
          put(a.constraintIndexDrop == ConstraintIndexDrop::Keep ? " KEEP INDEX" : " DROP INDEX");
        } else if (a.oracleConstraintDropOnline) {
          behavior(a.dropBehavior);
        } else break;
        if (a.oracleConstraintDropOnline) put(" ONLINE");
        return;
      case AlterKind::MySqlSetTablespace:
        if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile || !a.name ||
            dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
          fail("InnoDB table placement requires the native MySQL storage model");
        put("TABLESPACE ");
        identifier(*a.name);
        break;
      case AlterKind::PostgresSetAccessMethod:
      case AlterKind::PostgresSetTablespace: {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
          fail("table storage changes require native PostgreSQL");
        const bool accessMethod = a.kind == AlterKind::PostgresSetAccessMethod;
        put(accessMethod ? "SET ACCESS METHOD " : "SET TABLESPACE ");
        if (a.name) identifier(*a.name);
        else if (accessMethod) put("DEFAULT");
        else fail("missing TABLESPACE name", DiagnosticCode::InvalidQueryShape);
        break;
      }
      case AlterKind::ModifyConstraint: {
        const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
        if (!native || !oracle() || (targetExtension != SqlExtension::None && !dameng()))
          fail("constraint changes require original Oracle or Dameng semantics");
        if ((!a.name && (!a.constraint || dameng())) || !a.constraintModification)
          fail("missing constraint state to modify", DiagnosticCode::InvalidQueryShape);
        const auto &state = *a.constraintModification;
        put("MODIFY ");
        if (a.name) {
          put("CONSTRAINT ");
          identifier(*a.name);
        }
        if (a.constraint) {
          if (dameng()) put(" TO ");
          if (!dameng() && a.constraint->kind == ConstraintKind::PrimaryKey) put("PRIMARY KEY");
          else constraint(q, *a.constraint);
        }
        if (state.initiallyDeferred) put(*state.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
        if (state.rely) put(*state.rely ? " RELY" : " NORELY");
        if (state.enabled) put(*state.enabled ? " ENABLE" : " DISABLE");
        if (state.validateExisting) put(*state.validateExisting ? " VALIDATE" : " NOVALIDATE");
        break;
      }
      case AlterKind::DorisColumnOrder:
        if (!a.dorisChange || a.dorisChange->order.empty() || !isDorisGrammar(targetExtension))
          fail("missing Doris ORDER BY column sequence", DiagnosticCode::InvalidQueryShape);
        put("ORDER BY (");
        separated(a.dorisChange->order, [&](const auto &field) { identifier(field); });
        put(")");
        break;
      case AlterKind::ModifyColumn:
        if (!a.column)
          fail("MODIFY missing column");
        put(a.ifExists ? "MODIFY COLUMN IF EXISTS " : isDorisGrammar(targetExtension) ? "MODIFY COLUMN " : "MODIFY ");
        column(q, *a.column, oracle());
        break;
      case AlterKind::ChangeColumn:
        if (!a.column || !a.name)
          fail("CHANGE missing fields");
        put(a.ifExists ? "CHANGE COLUMN IF EXISTS " : "CHANGE COLUMN ");
        identifier(*a.name);
        put(" ");
        column(q, *a.column);
        break;
      }
      if (a.mysqlPlacement) {
        const auto &position = *a.mysqlPlacement;
        if (!mysqlPlacementSupported({dialect, targetExtension}, a.kind, position.kind))
          fail("target cannot preserve column placement");
        if (position.kind == MySqlColumnPosition::First) put(" FIRST");
        else {
          if (!position.anchor) fail("missing column position anchor");
          put(position.kind == MySqlColumnPosition::Before ? " BEFORE " : " AFTER ");
          identifier(*position.anchor);
        }
      }
      if (const auto &change = a.dorisChange) {
        if (change->group && change->group->end != a.origin.end) return;
        if (!isDorisGrammar(targetExtension) || targetExtension != program.sourceExtension || dialect != program.sourceDialect)
          fail("Doris schema changes require the original table model");
        if (change->first) put(" FIRST");
        if (change->after) { put(" AFTER "); identifier(*change->after); }
        if (change->rollup) {
          put(a.kind == AlterKind::AddColumn ? " TO " : " FROM ");
          identifier(*change->rollup);
        }
        dorisProperties(change->properties);
      }
      behavior(a.dropBehavior);
    });
    if (d.tableComment) {
      if (!mysql() || !d.engine.empty() || d.mysqlNdbStorage)
        fail("ALTER TABLE COMMENT requires a supported MySQL table option list");
      put(d.actions.empty() ? " COMMENT=" : ", COMMENT=");
      literal(*d.tableComment);
    }
    mysqlDdlDirectives(d);
    if (d.partition) tablePartition(q, *d.partition);
    if (d.partitionOperation) {
      using Kind = PartitionOperationKind;
      const auto &operation = *d.partitionOperation;
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::MySql))
        fail("partition operation requires explicit mapping for this target");
      put(!d.mysqlAlterDirectives.empty() && operation.kind != Kind::Remove ? ", " : " ");
      put(partitionOperationName(operation.kind));
      const auto emitDefinitions = [&] {
        if (!operation.partitionMethod || operation.definitions.empty())
          fail("partition operation requires definitions");
        const auto &first = operation.definitions.front();
        const auto width = first.values.empty() ? 1 : first.values.front().size();
        partitionDefinitions(q, operation.definitions, *operation.partitionMethod, width, true);
      };
      switch (operation.kind) {
      case Kind::Remove:
        break;
      case Kind::Add:
        if (!operation.definitions.empty()) {
          emitDefinitions();
          break;
        }
        put(" PARTITIONS");
        [[fallthrough]];
      case Kind::Coalesce:
        if (!operation.count || !*operation.count || *operation.count > 8192)
          fail("partition operation requires a valid count");
        put(" " + std::to_string(*operation.count));
        break;
      case Kind::Exchange:
        if (operation.targets.size() != 1 || operation.exchangeTable.empty())
          fail("EXCHANGE PARTITION requires a partition and table");
        put(" ");
        identifier(operation.targets.front());
        put(" WITH TABLE ");
        name(operation.exchangeTable);
        if (operation.validation)
          put(*operation.validation ? " WITH VALIDATION" : " WITHOUT VALIDATION");
        break;
      case Kind::Reorganize:
        if (!operation.targets.empty() || !operation.definitions.empty()) {
          if (operation.targets.empty()) fail("REORGANIZE PARTITION requires existing names");
          put(" ");
          separated(operation.targets, [&](const auto &target) { identifier(target); });
          put(" INTO");
          emitDefinitions();
        }
        break;
      default:
        if (operation.all) {
          if (operation.kind == Kind::Drop) fail("DROP PARTITION requires explicit partition names");
          put(" ALL");
        } else {
          if (operation.targets.empty()) fail("partition operation requires partition names");
          put(" ");
          separated(operation.targets, [&](const auto &target) { identifier(target); });
        }
        if (operation.kind == Kind::DiscardTablespace || operation.kind == Kind::ImportTablespace)
          put(" TABLESPACE");
        break;
      }
    }
  } else if (q.kind == StatementKind::Drop) {
    if (d.object == ObjectKind::MaterializedView &&
        (isOlapExtension(program.sourceExtension) || mysql()) && program.sourceProfile() != DialectProfile{dialect, targetExtension})
      fail("DROP MATERIALIZED VIEW requires the original analytical MySQL profile");
    put("DROP ");
    if (d.temporary)
      put("TEMPORARY ");
    object();
    if (d.postgresIndexConcurrently) {
      if (!pg() || targetExtension != SqlExtension::None || !dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          d.object != ObjectKind::Index || d.names.size() != 1 || d.dropBehavior == DropBehavior::Cascade)
        fail("concurrent index removal requires native PostgreSQL and a single non-cascading target");
      put(" CONCURRENTLY");
    }
    put(" ");
    if (d.ifExists)
      put("IF EXISTS ");
    if (d.names.empty())
      fail("DROP missing targets");
    std::size_t target = 0;
    separated(d.names, [&](const auto &n) {
      name(n);
      routineIdentity(target++);
    });
    if (!d.indexedTable.empty()) {
      put(" ON ");
      name(d.indexedTable);
      if (d.object == ObjectKind::Index) mysqlDdlDirectives(d);
    }
    behavior(d.dropBehavior);
    if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
    if (d.oracleView && d.oracleView->action == OracleViewAction::PreserveTable) put(" PRESERVE TABLE");
    if (d.purge)
      put(" PURGE");
  } else if (q.kind == StatementKind::Truncate) {
    put("TRUNCATE TABLE ");
    if (d.truncateTargets.empty())
      fail("TRUNCATE missing per-target semantics");
    separated(d.truncateTargets, [&](const auto &target) {
      if (target.only)
        put("ONLY ");
      name(target.name);
      if (target.descendants)
        put(" *");
    });
    if (d.restartIdentity)
      put(*d.restartIdentity ? " RESTART IDENTITY" : " CONTINUE IDENTITY");
    behavior(d.dropBehavior);
    if (d.reuseStorage)
      put(*d.reuseStorage ? " REUSE STORAGE" : " DROP STORAGE");
  } else if (q.kind == StatementKind::Rename) {
    put(mysql() ? "RENAME TABLE " : "RENAME ");
    if (d.renames.empty())
      fail("RENAME missing pairs");
    separated(d.renames, [&](const auto &pair) {
      name(pair.first);
      put(" TO ");
      name(pair.second);
    });
  } else if (q.kind == StatementKind::Comment) {
    if (!pg() && !oracle()) fail("COMMENT ON has no equivalent in the target dialect");
    put("COMMENT ON ");
    object();
    put(" ");
    name(d.name);
    if (d.commentColumn) {
      put(".");
      identifier(*d.commentColumn);
    }
    routineIdentity(0);
    put(" IS ");
    expr(q, d.commentValue);
  } else
    fail("unsupported statement kind");
}
} // namespace quesail::sql::compiler::printer_detail
