#include "doris_columns.hpp"
#include "frontends/oracle_corpus_extensions.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_syntax.hpp"
#include "tidb_index.hpp"
#include <limits>
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
std::optional<BasicRoutineIdentity<std::string, std::vector<std::string>>> toModelRoutineId(Dialect d, const std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> &sig) {
  if (!sig) return std::nullopt;
  BasicRoutineIdentity<std::string, std::vector<std::string>> out;
  for (const auto &a : sig->arguments) out.arguments.push_back({a.mode, a.name ? std::optional<std::string>(canonicalIdentifier(d, a.name->text, a.name->quoted)) : std::nullopt, a.type});
  return out;
}
} // namespace
NameCompletionKind ddlNameCompletionKind(ObjectKind kind) {
  switch (kind) {
  case ObjectKind::Table: return NameCompletionKind::Table;
  case ObjectKind::View: return NameCompletionKind::View;
  case ObjectKind::Sequence: return NameCompletionKind::Sequence;
  case ObjectKind::MaterializedView: return NameCompletionKind::MaterializedView;
  case ObjectKind::Function: return NameCompletionKind::FunctionObject;
  case ObjectKind::Procedure: return NameCompletionKind::ProcedureObject;
  case ObjectKind::Routine: return NameCompletionKind::RoutineObject;
  case ObjectKind::TableGroup: return NameCompletionKind::OceanBaseTableGroup;
  case ObjectKind::Type: return NameCompletionKind::TypeObject;
  default: return NameCompletionKind::None;
  }
}

ObjectKind Parser::objectKind() {
  if (at("TYPE") && (ddlGrammar().sqlserver ||
                    hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::PostgresUserTypes))) {
    take();
    return ObjectKind::Type;
  }
  if (at("TABLEGROUP") || (at("TABLE") && at("GROUP", 1))) {
    if (!hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseTableGroup))
      fail("TABLEGROUP is specific to OceanBase", DiagnosticCode::UnsupportedSyntax);
    if (!eat("TABLEGROUP")) {
      expect("TABLE");
      expect("GROUP");
    }
    return ObjectKind::TableGroup;
  }
  if (eat("TABLE") || (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isTdengine && eat("STABLE"))) return ObjectKind::Table;
  if (eat("VIEW")) return ObjectKind::View;
  if (eat("MATERIALIZED")) {
    expect("VIEW");
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
        !hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::TrinoMaterializedViews) && !isOlapExtension(context_.options.extension) && !dialectParserTraits(context_.dialect).hasGoogleSqlParserRules)
      fail("materialized views are unavailable in this dialect",DiagnosticCode::UnsupportedSyntax);
    return ObjectKind::MaterializedView;
  }
  if (eat("INDEX")) return ObjectKind::Index;
  if (eat("SCHEMA")) return ObjectKind::Schema;
  if (eat("DATABASE")) return ObjectKind::Database;
  if (eat("SEQUENCE")) return ObjectKind::Sequence;
  fail("unsupported DDL object kind", DiagnosticCode::UnsupportedSyntax);
}
void Parser::requireOracleExistenceGuard(ObjectKind object) {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard);
  if (status == FeatureStatus::Unavailable || !oracleExistenceGuardObject(object))
    fail("existence guards are unavailable for this object in this Oracle compatibility profile",
         DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail("Oracle existence guards require Oracle 19.28 or 23 and later", DiagnosticCode::UnsupportedVersion);
}
void Parser::ifNotExists(ModelDdl &d) {
  const bool oracleGuard = ddlGrammar().oracle && !d.orReplace && oracleExistenceGuardObject(d.object) &&
      featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard) == FeatureStatus::Available;
  const bool offerGuard = oracleGuard ||
      (isDorisGrammar(context_.options.extension) && d.object == ObjectKind::Index);
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"IF NOT EXISTS"};
  if (!at("IF"))
    return;
  const bool xuguTableGuard = context_.options.extension == SqlExtension::XuguDb && d.object == ObjectKind::Table;
  const bool damengGuard = context_.options.extension == SqlExtension::Dameng && oracleExistenceGuardObject(d.object);
  if (ddlGrammar().oracle && !xuguTableGuard && !damengGuard) requireOracleExistenceGuard(d.object);
  if (ddlGrammar().sqlserver)
    fail("IF NOT EXISTS is unavailable in this DDL grammar baseline",
         DiagnosticCode::UnsupportedSyntax);
  if (d.orReplace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
  take();
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"NOT EXISTS"};
  expect("NOT");
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
  expect("EXISTS");
  d.ifNotExists = true;
}
void Parser::ifExists(ModelDdl &d) {
  const bool oracleGuard = ddlGrammar().oracle && oracleExistenceGuardObject(d.object) &&
      featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard) == FeatureStatus::Available;
  const bool offerGuard = oracleGuard ||
      (isOlapExtension(context_.options.extension) && d.object == ObjectKind::MaterializedView) ||
      (isDorisGrammar(context_.options.extension) && d.object == ObjectKind::Index);
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"IF EXISTS"};
  if (!at("IF"))
    return;
  if (ddlGrammar().oracle && !(context_.options.extension == SqlExtension::Dameng && oracleExistenceGuardObject(d.object))) requireOracleExistenceGuard(d.object);
  take();
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
  expect("EXISTS");
  d.ifExists = true;
}
void Parser::columnList(std::vector<NamePart> &columns, bool declareAliases) {
  expect("(");
  do {
    syntaxNode();
    columns.push_back(declareAliases ? declaredAlias() : namePart()); if (!declareAliases && ddlGrammar().mysql) { if (at("(") && cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number && at(")", 2)) { take(); take(); take(); } (void)(eat("ASC") || eat("DESC")); }
  } while (eat(","));
  expect(")");
}
void Parser::postgresKeyColumns(std::vector<NamePart> &columns,
                               std::optional<SourceRange> &temporal, bool foreign) {
  const auto status = [&] {
    return featureStatus(context_.dialect, context_.options, SqlFeature::PostgresTemporalConstraints);
  };
  const auto requireTemporalVersion = [&] {
    if (status() != FeatureStatus::Available)
      fail("PostgreSQL temporal constraints require PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
  };
  expect("(");
  do {
    syntaxNode();
    if (foreign && !columns.empty() && completionNameAhead() && status() == FeatureStatus::Available)
      nameCompletionProbe_->postgresPeriodAvailable = true;
    if (foreign && at("PERIOD") && !at(",", 1) && !at(")", 1)) {
      requireTemporalVersion();
      temporal = take().range; if (cstRecorder_ && temporal->end > temporal->begin) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, *temporal);
      if (completionNameAhead()) nameCompletionProbe_->postgresPeriodColumn = true;
    }
    columns.push_back(namePart());
    if (!foreign && columns.size() >= 2 && completionNameAhead() && status() == FeatureStatus::Available)
      nameCompletionProbe_->keywords = {"WITHOUT OVERLAPS"};
    if (!foreign && at("WITHOUT")) {
      requireTemporalVersion();
      const auto begin = take().range.begin;
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"OVERLAPS"};
      expect("OVERLAPS");
      temporal = SourceRange{begin, previous().range.end}; if (cstRecorder_ && temporal->end > temporal->begin) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, *temporal);
    }
    if (temporal) break;
  } while (eat(","));
  expect(")");
}
bool Parser::wrappedArrayType(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("(") || type.name.size() != 1 || type.isQuoted(0) ||
      asciiUpper(type.name.front()) != "ARRAY") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("array type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  const auto begin = type.origin.begin;
  expect("(");
  type = typeSpec();
  expect(")");
  type.origin.begin = begin;
  if (++type.arrayDimensions > 32) fail("array type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  if (cstRecorder_ && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
  return true;
}
BasicTypeSpec<std::vector<std::string>> Parser::typeSpec(bool literalName) {
  syntaxNode();
  // Record the type position before parsing its arguments. An unfinished
  // CONVERT can fail at the comma while the target type is still known.
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (syn.isSqlServer && completionNameAhead())
    nameCompletionProbe_->typeName = true;
  BasicTypeSpec<std::vector<std::string>> type;
  type.origin.begin = current().range.begin;
  typePrefix(type);
  if (ddlGrammar().sqlserver && at("NATIONAL"))
    fail("SQL Server NATIONAL character type prefixes require a dedicated model",DiagnosticCode::UnsupportedSyntax);
  if (ddlGrammar().postgres) {
    if (at("SETOF") || at("NATIONAL"))
      fail("this PostgreSQL type prefix requires a specialized type production",DiagnosticCode::UnsupportedSyntax);
    const bool literalQualifier=literalName && nameToken() && at(".",1);
    if (!typeNameToken() && !literalQualifier) fail("expected a PostgreSQL type name");
    if (literalName && at(".",1) && !nameToken())
      fail("a qualified PostgreSQL type literal requires a column-identifier prefix");
    const bool qualifiedType=functionNameToken() || literalQualifier;
    { auto p = namePart(true); pushTypeName(type, context_.dialect, p.text, p.quoted); }
    while (eat(".")) {
      if (!qualifiedType) fail("this PostgreSQL system type keyword cannot qualify a type name");
      if (type.name.size()>=4) fail("at most four type name components are supported",DiagnosticCode::UnsupportedSyntax);
      { auto p = namePart(true); pushTypeName(type, context_.dialect, p.text, p.quoted); }
    }
  } else if (at("TIME") || (ddlGrammar().h2 && at("IDENTITY")) || (ddlGrammar().mysql && at("SET")) ||
             (syn.isCubrid && (at("SET") || at("SEQUENCE"))) || (ddlGrammar().sqlserver && at("DOUBLE")) ||
             (syn.isTrino && at("ROW") && at("(", 1)) ||
             (syn.isFlink && at("ROW") && (at("<", 1) || at("(", 1))) ||
             ((isOlapExtension(context_.options.extension) || lexerDialectTraits(context_.dialect).isSparkSql) && at("<", 1) &&
              (at("ARRAY") || at("MAP") || at("STRUCT"))) ||
             (syn.isCassandra && at("SET") && at("<", 1))) {
    auto token = take();
    pushTypeName(type, context_.dialect, token.value, false);
  } else
    setTypeName(type, context_.dialect, qualifiedName());
  auto base = asciiUpper(type.name.back());
  const bool mysqlChoices = syn.isNativeMySql &&
      type.name.size() == 1 && !type.isQuoted(0) && (base == "ENUM" || base == "SET");
  if (ddlGrammar().sqlserver && base=="DOUBLE") {
    expect("PRECISION");type.modifiers.push_back("PRECISION");
  } else if ((base == "DOUBLE" && eat("PRECISION")) ||
      ((base == "CHARACTER" || base == "CHAR" || base == "BIT" ||
        (base == "BINARY" && context_.options.extension == SqlExtension::Redshift)) &&
       eat("VARYING")))
    type.modifiers.push_back(asciiUpper(previous().value));
  if (ddlGrammar().h2 && base == "LONG" && eat("RAW")) type.modifiers.push_back("RAW"); else if (ddlGrammar().h2 && (base == "CHARACTER" || base == "CHAR") && at("LARGE") && at("OBJECT", 1)) { take(); take(); type.modifiers.push_back("LARGE OBJECT"); }
  if (mysqlChoices) {
    expect("(");
    do {
      syntaxNode();
      const auto &token = current();
      if (token.kind != TokenKind::String && token.kind != TokenKind::BinaryLiteral) fail("MySQL ENUM and SET members must be string literals");
      if (base == "SET" && token.value.find(',') != std::string::npos)
        fail("MySQL SET members cannot contain a comma", DiagnosticCode::InvalidQueryShape);
      if (context_.options.mySqlAtLeast(8, 0, 2)) {
        // The server trims trailing spaces before measuring the member. The
        // lexer has already checked UTF-8, so each leading byte is one character.
        auto value = std::string_view(token.value);
        while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
        const auto characters = std::count_if(value.begin(), value.end(), [](unsigned char ch) {
          return (ch & 0xc0) != 0x80;
        });
        if (characters > 255 || value.size() > 1020)
          fail("MySQL ENUM or SET member exceeds 255 characters or 1020 bytes", DiagnosticCode::InvalidQueryShape);
      }
      type.arguments.push_back({TokenKind::String, take().value});
    } while (eat(","));
    expect(")");
  } else if(base=="INTERVAL" && type.name.size()==1 && !type.isQuoted(0))intervalTypeTail(type);
  else if ((at("(") || at("<") || (syn.isGoogleSql && at("<>"))) &&
           specializedTypeArguments(type)) {
    base = asciiUpper(type.name.back());
  } else if (at("(")) {
    expect("(");
    do {
      std::string sign;
      if(eat("-")) sign="-"; else if(eat("+")) sign="+";
      if(!sign.empty() && current().kind!=TokenKind::Number)fail("type argument sign requires a number");
      if (current().kind != TokenKind::Number && current().kind != TokenKind::String &&
          !(ddlGrammar().mysql && current().kind == TokenKind::BinaryLiteral) && !at("MAX") && !at("*"))
        fail("expected type length, precision, MAX or enum literal");
      syntaxNode();
      auto token = take();
      type.arguments.push_back({token.kind, sign+token.value});
      if ((ddlGrammar().oracle || context_.options.extension == SqlExtension::H2Oracle || context_.options.extension == SqlExtension::OpenGauss) && (at("CHAR") || at("BYTE")))
        type.lengthSemantics = asciiUpper(take().value);
    } while (eat(","));
    expect(")");
  }
  const bool damengDateTime = context_.options.extension == SqlExtension::Dameng && base == "DATETIME" &&
      type.name.size() == 1 && !type.isQuoted(0);
  if ((base == "TIME" || base == "TIMESTAMP" || damengDateTime) && (at("WITH") || at("WITHOUT"))) {
    std::string modifier = asciiUpper(take().value);
    if (eat("LOCAL"))
      modifier += " LOCAL";
    expect("TIME");
    expect("ZONE");
    if((ddlGrammar().postgres && modifier.find("LOCAL")!=std::string::npos) ||
       (ddlGrammar().oracle && (modifier.rfind("WITHOUT", 0) == 0 ||
          (base == "TIME" && (context_.options.extension != SqlExtension::Dameng || modifier != "WITH")))))
      fail("time zone type modifier is invalid in this dialect");
    type.modifiers.push_back(modifier + " TIME ZONE");
    if (syn.isTrino && modifier != "WITH" && modifier != "WITHOUT")
      fail("Trino time zone types use WITH TIME ZONE");
    if (syn.isFirebird && modifier != "WITH" && modifier != "WITHOUT")
      fail("Firebird time zone types use WITH or WITHOUT TIME ZONE");
    if (syn.isHsqlDb && modifier != "WITH" && modifier != "WITHOUT")
      fail("HyperSQL time zone types use WITH or WITHOUT TIME ZONE");
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !ddlGrammar().h2 &&
        !syn.supportsTimeZoneTypeModifier)
      fail("time zone type modifier is unavailable in this dialect",
           DiagnosticCode::UnsupportedSyntax);
  }
  if (mysqlChoices && (at("UNSIGNED") || at("ZEROFILL")))
    fail("MySQL ENUM and SET do not accept numeric type modifiers");
  for (auto word : {"UNSIGNED", "ZEROFILL", "SIGNED"})
    if ((std::string_view(word) != "SIGNED" || ddlGrammar().mysql) && eat(word)) {
      if (!ddlGrammar().mysql && !(syn.isCnosDb && std::string_view(word) == "UNSIGNED") &&
          !allowsNumericTypeModifier(type, word))
        fail("numeric type modifier is unavailable in this dialect");
      type.modifiers.push_back(word);
    }
  if (syn.isFirebird && eat("[")) {
    const auto bound = [&]() -> std::int32_t {
      const bool negative = eat("-");
      if (!negative) eat("+");
      const auto magnitude = ddlUnsignedInteger();
      if (magnitude > (negative ? 2147483648ULL : 2147483647ULL))
        fail("Firebird array bound exceeds the signed 32-bit range", DiagnosticCode::InvalidQueryShape);
      return static_cast<std::int32_t>(negative ? -std::int64_t(magnitude) : std::int64_t(magnitude));
    };
    do {
      if (type.firebirdArrayBounds.size() == 16)
        fail("Firebird arrays support at most 16 dimensions", DiagnosticCode::InvalidQueryShape);
      const auto first = bound();
      const bool explicitRange = eat(":");
      const auto lower = explicitRange ? first : std::min(first, std::int32_t{1});
      const auto upper = explicitRange ? bound() : std::max(first, std::int32_t{1});
      type.firebirdArrayBounds.emplace_back(lower, upper);
    } while (eat(","));
    expect("]");
    type.arrayDimensions = static_cast<int>(type.firebirdArrayBounds.size());
    if (at("[")) fail("Firebird array dimensions use one comma-separated bracket list");
  }
  // PostgreSQL does not enforce declared sizes. Keep rank in the syntax.
  // The standard ARRAY spelling allows only one optional, non-empty bound.
  const bool nativePg = syn.isNativePostgres;
  const bool arrayKeyword = (nativePg || context_.options.extension == SqlExtension::CockroachDb || context_.options.extension == SqlExtension::OpenGauss) && eat("ARRAY");
  while (!syn.isGoogleSql && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules && eat("[")) {
    if (!ddlGrammar().postgres)
      fail("array types are PostgreSQL-specific in this frontend");
    if (arrayKeyword && type.arrayDimensions)
      fail("ARRAY accepts only one explicit bound");
    if ((nativePg || context_.options.extension == SqlExtension::OpenGauss || context_.options.extension == SqlExtension::DuckDb) && (arrayKeyword || !at("]"))) {
      if (ddlUnsignedInteger() > std::numeric_limits<std::int32_t>::max())
        fail("array bound exceeds the PostgreSQL integer range");
    }
    expect("]");
    ++type.arrayDimensions;
  }
  if (arrayKeyword) type.arrayDimensions = 1;
  if (ddlGrammar().h2) {
    while (eat("ARRAY")) {
      if (++type.arrayDimensions > 32) fail("H2 array type nesting limit exceeded", DiagnosticCode::ResourceLimit);
      std::optional<std::uint64_t> cardinality;
      if (eat("[")) {
        cardinality = ddlUnsignedInteger();
        expect("]");
      }
      type.h2ArrayCardinalities.push_back(cardinality);
    }
  }
  type.origin.end = previous().range.end;
  if (cstRecorder_ && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
  applyDialectTypeRules(type);
  return type;
}
bool Parser::constraintStart() const {
  const bool damengCluster = context_.options.extension == SqlExtension::Dameng &&
      ((at("CLUSTER") && at("PRIMARY", 1)) ||
       (at("NOT") && at("CLUSTER", 1) && at("PRIMARY", 2)));
  return damengCluster || at("CONSTRAINT") || at("PRIMARY") || at("UNIQUE") || at("FOREIGN") ||
         at("CHECK") || at("REFERENCES") || (ddlGrammar().postgres && at("EXCLUDE") && (at("USING", 1) || at("(", 1)));
}
void Parser::referenceTail(
    BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  auto action = [&] {
    if (eat("CASCADE"))
      return ReferenceAction::Cascade;
    if (eat("RESTRICT"))
      return ReferenceAction::Restrict;
    if (eat("NO")) {
      expect("ACTION");
      return ReferenceAction::NoAction;
    }
    expect("SET");
    if (eat("NULL"))
      return ReferenceAction::SetNull;
    expect("DEFAULT");
    return ReferenceAction::SetDefault;
  };
  while (eat("ON")) { CstSpanGuard onGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (eat("DELETE")) {
      if (constraint.onDelete != ReferenceAction::None)
        fail("duplicate ON DELETE");
      constraint.onDelete = action();
      if (context_.options.extension == SqlExtension::AuroraDsql && at("(") &&
          (constraint.onDelete == ReferenceAction::SetNull || constraint.onDelete == ReferenceAction::SetDefault)) {
        auto options = std::make_shared<BasicAuroraDsqlConstraint<std::string>>();
        std::vector<NamePart> dcols; columnList(dcols); options->deleteActionColumns = canon(dcols);
        constraint.auroraDsql = std::move(options);
      }
    } else {
      expect("UPDATE");
      if (ddlGrammar().oracle && context_.options.extension != SqlExtension::Dameng)
        fail("Oracle foreign keys do not support ON UPDATE");
      if (constraint.onUpdate != ReferenceAction::None)
        fail("duplicate ON UPDATE");
      constraint.onUpdate = action();
    }
  }
}
BasicConstraint<std::string, std::vector<std::string>>
Parser::constraintSpec(std::optional<NamePart> column) {
  syntaxNode();
  BasicConstraint<std::string, std::vector<std::string>> constraint;
  BasicPgConstraintDetails<std::string> postgres;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool nativePostgres = ddlGrammar().postgres && usesCoreSqlGrammar(context_.options.extension);
  constraint.origin.begin = current().range.begin;
  if (eat("CONSTRAINT")) {
    const bool unnamedMySql = syn.isMySqlOrMariaDb && (at("PRIMARY") || at("UNIQUE") || at("FOREIGN") || at("CHECK"));
    if (!unnamedMySql && !(ddlGrammar().tidb && (at("PRIMARY") || at("UNIQUE") || at("FOREIGN") || at("CHECK"))))
      constraint.name = canon(namePart());
    if (column && ddlGrammar().tidb && !at("CHECK"))
      fail("TiDB inline CONSTRAINT names apply only to CHECK constraints");
  }
  if (context_.options.extension == SqlExtension::Dameng && (at("CLUSTER") || (at("NOT") && at("CLUSTER", 1)))) {
    const bool nonclustered = eat("NOT");
    expect("CLUSTER");
    if (!at("PRIMARY")) fail("CLUSTER requires a Dameng PRIMARY KEY");
    constraint.clustering = nonclustered ? PrimaryKeyClustering::Nonclustered : PrimaryKeyClustering::Clustered;
  }
  if (eat("PRIMARY")) {
    expect("KEY");
    constraint.kind = ConstraintKind::PrimaryKey;
  } else if (eat("UNIQUE")) {
    constraint.kind = ConstraintKind::Unique;
    if (ddlGrammar().mysql)
      eat("KEY");
    if (nativePostgres && eat("NULLS")) {
      if (!context_.options.postgresAtLeast(15))
        fail("UNIQUE NULLS DISTINCT options require PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      postgres.nullsNotDistinct = eat("NOT");
      expect("DISTINCT");
    }
  } else if (eat("CHECK")) {
    constraint.kind = ConstraintKind::Check;
    expect("("); constraint.check = OracleCorpusExtensions::parseCheckExpression(*this);
    requireScalar(constraint.check);
    expect(")");
    if (ddlGrammar().postgres && at("NO") && at("INHERIT", 1)) { const auto b = take().range.begin; expect("INHERIT"); postgres.noInherit = SourceRange{b, previous().range.end}; }
  } else if (eat("FOREIGN")) { expect("KEY"); constraint.kind = ConstraintKind::ForeignKey;
  } else if (!column && ddlGrammar().postgres && eat("EXCLUDE")) { constraint.kind = ConstraintKind::Exclude; postgresExcludeConstraint(constraint, postgres);
  } else if (at("REFERENCES") && column) constraint.kind = ConstraintKind::ForeignKey;
  else
    fail("expected PRIMARY KEY, UNIQUE, FOREIGN KEY or CHECK constraint");
  const bool sqlServerKey = ddlGrammar().sqlserver &&
      (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique);
  if (sqlServerKey) {
    if (eat("CLUSTERED")) constraint.clustering = PrimaryKeyClustering::Clustered;
    else if (eat("NONCLUSTERED")) constraint.clustering = PrimaryKeyClustering::Nonclustered;
  }
  const bool localKey = sqlServerKey && sqlServerLocalTableDefinition_;
  if (localKey && constraint.clustering == PrimaryKeyClustering::Nonclustered &&
      context_.options.sqlServerAtLeast(12) && completionNameAhead())
    nameCompletionProbe_->keywords.push_back("HASH");
  const bool hash = sqlServerKey && eat("HASH");
  if (hash && constraint.clustering != PrimaryKeyClustering::Nonclustered)
    fail("a SQL Server hash constraint requires NONCLUSTERED", DiagnosticCode::InvalidQueryShape);
  if (constraint.kind != ConstraintKind::Check && constraint.kind != ConstraintKind::Exclude) {
    const auto pushCols = [&](const std::vector<NamePart> &cols) { for (const auto &p : cols) { constraint.columns.push_back(canon(p)); constraint.columnOrigins.push_back(p.range); } };
    if (column) { constraint.columns.push_back(canon(*column)); constraint.columnOrigins.push_back(column->range); }
    else if (sqlServerKey) {
      expect("(");
      do {
        syntaxNode();
        const auto c = namePart(); constraint.columns.push_back(canon(c)); constraint.columnOrigins.push_back(c.range);
        auto &order = constraint.sqlServerKeyDescending.emplace_back();
        if (eat("ASC")) order = false;
        else if (eat("DESC")) order = true;
      } while (eat(","));
      expect(")");
      if (std::none_of(constraint.sqlServerKeyDescending.begin(), constraint.sqlServerKeyDescending.end(),
                       [](const auto &direction) { return direction.has_value(); }))
        constraint.sqlServerKeyDescending.clear();
    }
    else if (constraint.kind == ConstraintKind::PrimaryKey &&
             context_.options.extension == SqlExtension::YugabyteDb)
      yugabytePrimaryKey(constraint);
    else if (customConstraintColumns(constraint)) {
      // The dedicated parser retained the key method and column order.
    } else if (nativePostgres) {
      const bool foreign = constraint.kind == ConstraintKind::ForeignKey;
      std::vector<NamePart> cols; postgresKeyColumns(cols, foreign ? postgres.period : postgres.withoutOverlaps, foreign); pushCols(cols);
    } else { if (ddlGrammar().mysql && (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::ForeignKey || constraint.kind == ConstraintKind::Unique) && !at("(") && (nameToken() || current().kind == TokenKind::Identifier || current().kind == TokenKind::String)) take(); if (ddlGrammar().mysql && at("USING") && (at("BTREE", 1) || at("HASH", 1))) { take(); take(); } std::vector<NamePart> cols; columnList(cols); pushCols(cols); }
  }
  if (hash) {
    constraint.sqlServerHashBuckets = sqlServerHashBuckets();
  } else if (localKey && at("WITH") && at("(", 1)) {
    expect("WITH");
    expect("(");
    if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("IGNORE_DUP_KEY");
    expect("IGNORE_DUP_KEY");
    expect("=");
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"ON", "OFF"};
      nameCompletionProbe_->keywordPunctuation = true;
    }
    constraint.sqlServerIgnoreDuplicateKeys = eat("ON");
    if (!*constraint.sqlServerIgnoreDuplicateKeys) expect("OFF");
    expect(")");
  }
  if (at("CLUSTERED") || at("NONCLUSTERED")) {
    if (!ddlGrammar().tidb || constraint.kind != ConstraintKind::PrimaryKey)
      fail("CLUSTERED/NONCLUSTERED here requires a TiDB PRIMARY KEY",
           DiagnosticCode::UnsupportedSyntax);
    constraint.clustering = eat("CLUSTERED") ? PrimaryKeyClustering::Clustered
                                            : PrimaryKeyClustering::Nonclustered;
    if (constraint.clustering == PrimaryKeyClustering::Nonclustered) expect("NONCLUSTERED");
  }
  if (constraint.kind == ConstraintKind::ForeignKey) {
    expect("REFERENCES");
    constraint.referencedTable = canon(referencedName(NameCompletionKind::Table));
    if (at("(")) {
      std::vector<NamePart> rcols;
      if (nativePostgres && !column) postgresKeyColumns(rcols, postgres.referencedPeriod, true);
      else columnList(rcols);
      constraint.referencedColumns = canon(rcols);
    }
    if (!constraint.referencedColumns.empty() &&
        constraint.columns.size() != constraint.referencedColumns.size())
      fail("foreign key local/referenced column counts differ");
    if ((nativePostgres || syn.isMySqlOrMariaDb) && eat("MATCH")) {
      if (eat("FULL")) { if (nativePostgres) postgres.match = PgForeignKeyMatch::Full; }
      else if (at("PARTIAL")) {
        if (nativePostgres) fail("PostgreSQL does not implement MATCH PARTIAL", DiagnosticCode::UnsupportedSyntax);
        take();
      } else { expect("SIMPLE"); if (nativePostgres) postgres.match = PgForeignKeyMatch::Simple; }
    }
    referenceTail(constraint);
  }
  if (nativePostgres && !column && (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) &&
      eat("INCLUDE")) {
    if (!context_.options.postgresAtLeast(11))
      fail("constraint INCLUDE requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    std::vector<NamePart> icols; columnList(icols); postgres.includedColumns = canon(icols);
  }
  if (at("DEFERRABLE") || (at("NOT") && at("DEFERRABLE", 1))) { CstSpanGuard defGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !ddlGrammar().sqlite)
      fail("deferrable constraints are unavailable in this dialect");
    const bool negated = eat("NOT");
    expect("DEFERRABLE");
    constraint.deferrable = !negated;
  }
  if (eat("INITIALLY")) { CstSpanGuard initGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !ddlGrammar().sqlite)
      fail("INITIALLY is unavailable in this dialect");
    if (eat("DEFERRED"))
      constraint.initiallyDeferred = true;
    else {
      expect("IMMEDIATE");
      constraint.initiallyDeferred = false;
    }
    if (constraint.deferrable == false && *constraint.initiallyDeferred)
      fail("NOT DEFERRABLE cannot be INITIALLY DEFERRED");
  }
  if (postgres.temporal() || postgres.noInherit || postgres.excludeClause || postgres.nullsNotDistinct || !postgres.includedColumns.empty() ||
      postgres.match != PgForeignKeyMatch::Default)
    constraint.postgres = std::make_shared<const BasicPgConstraintDetails<std::string>>(std::move(postgres));
  const bool mysqlCheck = (syn.isNativeMySql && constraint.kind == ConstraintKind::Check) ||
      (nativePostgres && (constraint.kind == ConstraintKind::Check || constraint.kind == ConstraintKind::ForeignKey));
  if (mysqlCheck) {
    if (syn.isNativeMySql && context_.options.mySqlAtLeast(8, 0, 16) && completionNameAhead())
      nameCompletionProbe_->keywords = {"ENFORCED", "NOT ENFORCED"};
    if (at("ENFORCED") || (at("NOT") && at("ENFORCED", 1))) {
      if (syn.isNativeMySql && !context_.options.mySqlAtLeast(8, 0, 16))
        fail("CHECK enforcement requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
      constraint.notEnforced = eat("NOT");
      expect("ENFORCED");
    }
  }
  if (!OracleCorpusExtensions::constraintTail(*this, constraint)) { if (!column && syn.isMySqlOrMariaDb && (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique)) { BasicTableIndex<std::string> opts; mysqlKeyOptions(opts); } customConstraintTail(constraint); }
  constraint.origin.end = previous().range.end;
  if (cstRecorder_ && constraint.origin.end > constraint.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ConstraintDef, constraint.origin);
  return constraint;
}
ColumnVisibility Parser::columnVisibility() {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::InvisibleColumns);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool mariaDb = syn.isMariaDb;
  if (status == FeatureStatus::Unavailable)
    fail("column visibility is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail(syn.isOracle ? "invisible columns require Oracle 12c or later" :
         mariaDb ? "invisible columns require MariaDB 10.3 or later" : "invisible columns require MySQL 8.0.23 or later",
         DiagnosticCode::UnsupportedVersion);
  if (mariaDb && at("VISIBLE"))
    fail("MariaDB makes a column visible by omitting INVISIBLE from its definition");
  const auto &written = take();
  return {asciiUpper(written.value) == "VISIBLE", written.range};
}

BasicColumnSpec<std::string, std::vector<std::string>>
Parser::columnSpec(bool allowMissingType, bool postgresForeign) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  syntaxNode();
  if (ddlGrammar().sqlserver && at("INDEX"))
    fail("SQL Server inline INDEX definitions require a dedicated index model",DiagnosticCode::UnsupportedSyntax);
  BasicColumnSpec<std::string, std::vector<std::string>> col;
  col.origin.begin = current().range.begin;
  const auto colName = namePart(); col.name = canon(colName);
  if (ddlGrammar().sqlserver && eat("AS")) {
    col.generated = expression();
    col.stored = eat("PERSISTED");
    col.origin.end = previous().range.end; if (cstRecorder_ && col.origin.end > col.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ColumnDef, col.origin);
    return col;
  }
  const auto visibilityAhead = [&] {
    return at("VISIBLE") || at("INVISIBLE");
  };
  const auto noteVisibility = [&] {
    if (!col.visibility && completionNameAhead() &&
        featureStatus(context_.dialect, context_.options, SqlFeature::InvisibleColumns) == FeatureStatus::Available)
      nameCompletionProbe_->columnVisibility = true;
  };
  if (allowMissingType && ddlGrammar().oracle) noteVisibility();
  if (!customColumnType(col) &&
      ((!ddlGrammar().sqlite && !allowMissingType) || (nameToken() && !(allowMissingType && visibilityAhead()))))
    col.type = typeSpec();
  validateColumnType(col.type);
  columnTypeOptions(col);
  if (isDorisGrammar(context_.options.extension)) dorisColumnRole(col);
  if (postgresForeign) col.postgresForeignOptions = postgresForeignOptions(false);
  if (syn.isExactMySql && context_.options.extension != SqlExtension::StarRocks && !isDorisGrammar(context_.options.extension) &&
      col.type.name.size()==1 && !col.type.arrayDimensions &&
      !col.type.isQuoted(0) && col.type.arguments.empty() &&
      asciiUpper(col.type.name.front())=="VARCHAR") {
    context_.report(DiagnosticCode::ExpectedToken,col.type.origin,"MySQL VARCHAR columns require a length");
    throw ParseFailure{};
  }
  const auto mysqlGeneration = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlGeneratedColumns);
  const bool mysqlComputed = mysqlGeneration == FeatureStatus::Available;
  const bool damengIdentity = featureStatus(context_.dialect, context_.options,
      SqlFeature::DamengIdentity) == FeatureStatus::Available;
  auto identityOptions = [&](bool positional) {
    if (!eat("("))
      return;
    if (positional) {
      col.identityStart = expression();
      expect(",");
      col.identityIncrement = expression();
    } else {
      if (eat("START")) {
        eat("WITH");
        col.identityStart = expression(); eat(",");
      }
      if (eat("INCREMENT")) {
        eat("BY");
        col.identityIncrement = expression();
      }
    }
    expect(")");
  };
  while (true) {
    noteVisibility();
    if (isDorisGrammar(context_.options.extension) && completionNameAhead()) {
      auto &site = *nameCompletionProbe_;
      if (!col.nullable && !col.defaultValue && !col.comment)
        site.keywords.insert(site.keywords.end(), {"NULL", "NOT NULL"});
      if (!col.defaultValue && !col.generated && !col.comment) site.keywords.emplace_back("DEFAULT");
      if (!col.comment) site.keywords.emplace_back("COMMENT");
      site.keywordPunctuation = true;
    }
    if (mysqlComputed && completionNameAhead() && !col.generated && !col.defaultValue &&
        !col.visibility && !col.nullable && !col.comment && col.constraints.empty() &&
        col.identity == IdentityKind::None && !col.autoRandom) {
      auto &words = nameCompletionProbe_->keywords;
      words.insert(words.end(), {"GENERATED ALWAYS AS", "AS", "DEFAULT", "NULL", "NOT NULL", "COMMENT",
                                 "PRIMARY KEY", "UNIQUE"});
      if (ddlGrammar().tidb && col.type.name.size() == 1 && !col.type.isQuoted(0)) {
        const auto typeName = asciiUpper(col.type.name.front());
        if (typeName == "BIGINT" || typeName == "INT8") words.emplace_back("AUTO_RANDOM");
      }
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (damengIdentity && !col.generated && col.identity == IdentityKind::None && completionNameAhead()) {
      nameCompletionProbe_->keywords.push_back("IDENTITY");
      nameCompletionProbe_->keywords.push_back("AUTO_INCREMENT");
    }
    if (visibilityAhead()) {
      if (col.visibility)
        fail("duplicate column visibility");
      if (ddlGrammar().oracle && col.generated)
        fail("Oracle column visibility precedes the virtual column expression");
      col.visibility = columnVisibility();
    } else if (at("NOT") && !(context_.options.extension == SqlExtension::CockroachDb && at("VISIBLE", 1)) && !constraintStart()) {
      expect("NOT");
      const auto start=previous().range.begin;
      expect("NULL");
      if (col.nullable)
        fail("duplicate nullability");
      col.nullable = false;
      col.nullabilityOrigin={start,previous().range.end};
    } else if (eat("NULL")) {
      if (col.nullable)
        fail("duplicate nullability");
      col.nullable = true;
      col.nullabilityOrigin=previous().range;
    } else if (customColumnGeneration(col)) {
      // The frontend recorded its native computed or automatically numbered column.
    } else if (eat("DEFAULT")) {
      if (col.defaultValue)
        fail("duplicate DEFAULT");
      col.defaultParenthesized = syn.isExactMySql && eat("(");
      col.defaultValue = expression(0, false, !col.defaultParenthesized && !syn.isSqlServer);
      if (col.defaultParenthesized) expect(")");
      requireScalar(col.defaultValue);
    } else if (at("AUTO_RANDOM")) {
      if (!ddlGrammar().tidb)
        fail("AUTO_RANDOM is TiDB-specific", DiagnosticCode::UnsupportedSyntax);
      if (col.autoRandom)
        fail("duplicate AUTO_RANDOM", DiagnosticCode::InvalidQueryShape);
      auto &random = col.autoRandom.emplace();
      random.origin.begin = take().range.begin;
      if (eat("(")) {
        random.shardBits = ddlUnsignedInteger();
        if (eat(",")) random.rangeBits = ddlUnsignedInteger();
        expect(")");
      }
      random.origin.end = previous().range.end;
    } else if (eat("AUTO_INCREMENT")) {
      if (ddlGrammar().h2 && !supportsH2ModeFeature(context_.options.extension, H2ModeFeature::AutoIncrement))
        fail("AUTO_INCREMENT is unavailable in this H2 mode; use GENERATED AS IDENTITY", DiagnosticCode::UnsupportedSyntax);
      if (!ddlGrammar().mysql && !ddlGrammar().h2 && !damengIdentity && context_.options.extension != SqlExtension::OpenGauss)
        fail("AUTO_INCREMENT requires a dialect with automatic increment support");
      if (damengIdentity && (col.identity != IdentityKind::None || col.generated))
        fail("duplicate generated column or identity clause");
      col.identity = IdentityKind::AutoIncrement;
    } else if (eat("IDENTITY")) {
      if (!ddlGrammar().sqlserver && !damengIdentity && !(ddlGrammar().h2 && supportsH2ModeFeature(context_.options.extension, H2ModeFeature::IdentityClause)) && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules)
        fail("IDENTITY keyword requires a dialect that supports positional identity");
      if (col.identity != IdentityKind::None || (damengIdentity && col.generated))
        fail("duplicate generated column or identity clause");
      col.identity = IdentityKind::Identity;
      if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && !at("(")) { while (eat("START") || eat("INCREMENT") || eat("ORDER") || eat("NOORDER")) { if (asciiUpper(previous().value) == "START" || asciiUpper(previous().value) == "INCREMENT") { if (!at("START") && !at("INCREMENT") && !at("ORDER") && !at("NOORDER") && !at(",") && !at(")")) (void)expression(); } } } else identityOptions(true);
    } else if (at("GENERATED") || (ddlGrammar().mysql && at("AS"))) {
      if (mysqlGeneration == FeatureStatus::RequiresNewerVersion)
        fail("此服务器版本不支持生成列", DiagnosticCode::UnsupportedVersion);
      if (ddlGrammar().mysql && col.visibility)
        fail("MySQL places column visibility after the generated column clause");
      if (col.generated || col.identity != IdentityKind::None || col.hsqlDbBoundary)
        fail("duplicate generated column or identity clause");
      const bool postgres = ddlGrammar().postgres;
      const auto virtualStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresVirtualGenerated);
      const auto storedStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresStoredGenerated);
      const auto offer = [&](std::initializer_list<const char *> words) {
        if ((postgres || mysqlComputed) && completionNameAhead()) {
          nameCompletionProbe_->keywords.assign(words.begin(), words.end());
          nameCompletionProbe_->keywordPunctuation = true;
        }
      };
      bool generated = eat("GENERATED");
      IdentityKind mode = IdentityKind::GeneratedAlways;
      if (generated) {
        if (mysqlComputed) offer({"ALWAYS"});
        else offer({"ALWAYS", "BY DEFAULT"});
        if (mysqlComputed && at("BY")) fail("生成列表达式需要 GENERATED ALWAYS AS 或 AS");
        if (eat("BY")) {
          offer({"DEFAULT"});
          expect("DEFAULT");
          mode = IdentityKind::GeneratedByDefault; if (ddlGrammar().oracle && eat("ON")) expect("NULL");
        } else
          expect("ALWAYS");
      }
      offer({"AS"});
      expect("AS");
      if (mysqlComputed)
        offer({"("});
      else if (postgres && mode == IdentityKind::GeneratedAlways && storedStatus != FeatureStatus::RequiresNewerVersion)
        offer({"IDENTITY", "("});
      else
        offer({"IDENTITY"});
      if (generated && customGeneratedAs(col, mode)) {
        // The native frontend recorded its alternative to a computed expression.
      } else if (at("IDENTITY")) {
        if (damengIdentity)
          fail("Dameng identity columns use IDENTITY or IDENTITY(seed, increment)");
        if (postgres && context_.options.extension == SqlExtension::HighGo &&
            !context_.options.postgresAtLeast(10))
          fail("this HighGo compatibility version does not support IDENTITY; use SMALLSERIAL, SERIAL or BIGSERIAL for a sequence-backed default",
               DiagnosticCode::UnsupportedVersion);
        if (!supportsGeneratedIdentity()) fail("generated identity is unavailable in this dialect");
        take();
        col.identity = mode;
        if (!customIdentityOptions(col)) identityOptions(false);
      } else if ((ddlGrammar().sqlserver || syn.isMariaDb) && (eat("ROW") || eat("TRANSACTION_ID") || eat("SEQUENCE_NUMBER"))) { (void)(eat("START") || eat("END")); eat("HIDDEN"); }
      else {
        if (postgres && mode != IdentityKind::GeneratedAlways)
          fail("PostgreSQL generated expressions require GENERATED ALWAYS");
        if (storedStatus == FeatureStatus::RequiresNewerVersion)
          fail("PostgreSQL generated columns require server version 12 or later", DiagnosticCode::UnsupportedVersion);
        expect("(");
        col.generated = expression();
        requireScalar(col.generated);
        expect(")");
        if (mysqlComputed && syn.isMariaDb)
          offer({"PERSISTENT", "STORED", "VIRTUAL", "COMMENT", "UNIQUE"});
        else if (mysqlComputed)
          offer({"STORED", "VIRTUAL", "COMMENT", "UNIQUE", "NOT NULL"});
        else if (virtualStatus == FeatureStatus::Available)
          offer({"STORED", "VIRTUAL"});
        else
          offer({"STORED"});
        if (mysqlComputed && syn.isMariaDb && eat("PERSISTENT")) {
          col.stored = true;
          col.mariaDbPersistent = previous().range;
        } else if (eat("STORED"))
          col.stored = true;
        else if (at("VIRTUAL")) {
          if (postgres && context_.options.extension != SqlExtension::DuckDb && virtualStatus != FeatureStatus::Available)
            fail("VIRTUAL generated columns require native PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
          take();
          col.stored = false;
        } else if (context_.options.extension == SqlExtension::SpannerPostgres)
          fail("Spanner generated columns require STORED or VIRTUAL");
        else if (postgres && context_.options.extension != SqlExtension::DuckDb && virtualStatus != FeatureStatus::Available)
          fail("this PostgreSQL version requires STORED for a generated expression", DiagnosticCode::UnsupportedVersion);
      }
    } else if (eat("COLLATE"))
      col.collation = canon(((ddlGrammar().mysql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) && (current().kind == TokenKind::String || at("DEFAULT") || (syn.isMariaDb && at("BINARY")))) ? QualifiedName{{take().value, true, previous().range}} : (collationPrecedence() >= 0 ? collationName() : qualifiedName()));
    else if (ddlGrammar().mysql && (eat("CHARACTER") ? (expect("SET"), true) : eat("CHARSET"))) {
      col.characterSet = canon(current().kind == TokenKind::String ? QualifiedName{{take().value, true, previous().range}} : qualifiedName());
    } else if ((ddlGrammar().mysql || syn.isImpala || syn.isDatabend || lexerDialectTraits(context_.dialect).isSparkSql || context_.options.extension == SqlExtension::OpenGauss || context_.options.extension == SqlExtension::Dameng) && eat("COMMENT")) {
      if (current().kind != TokenKind::String)
        fail("column COMMENT requires a string literal");
      if (col.comment && isDorisGrammar(context_.options.extension)) fail("duplicate Doris column comment");
      col.commentOrigin = current().range;
      col.comment = take().value;
    } else if (customColumnOption(col) || OracleCorpusExtensions::columnOption(*this, col)) {
    } else if (constraintStart())
      col.constraints.push_back(constraintSpec(colName));
    else
      break;
  }
  if (mysqlComputed && !ddlGrammar().tidb && col.generated && (col.identity != IdentityKind::None || col.autoRandom))
    fail("generated column cannot also use AUTO_INCREMENT or AUTO_RANDOM");
  if (col.defaultValue && (col.generated || col.hsqlDbBoundary))
    fail("generated column cannot also have DEFAULT");
  if (ddlGrammar().postgres && col.defaultValue && col.identity != IdentityKind::None)
    fail("PostgreSQL identity columns cannot also have DEFAULT");
  if (syn.isExactMySql && col.defaultValue && col.type.name.size() == 1) {
    const auto &value = astExpr(col.defaultValue);
    const auto type = asciiUpper(col.type.name.front());
    static const std::unordered_set<std::string> expressionTypes{
        "TINYBLOB", "BLOB", "MEDIUMBLOB", "LONGBLOB", "TINYTEXT", "TEXT",
        "MEDIUMTEXT", "LONGTEXT", "JSON", "GEOMETRY", "POINT", "LINESTRING",
        "POLYGON", "MULTIPOINT", "MULTILINESTRING", "MULTIPOLYGON", "GEOMETRYCOLLECTION"};
    if (!col.defaultParenthesized && value.kind != ExprKind::Null && expressionTypes.count(type)) {
      context_.report(DiagnosticCode::ExpectedToken, value.origin,
                      type + " DEFAULT requires a parenthesized expression or NULL in MySQL");
      throw ParseFailure{};
    }
    if (!col.defaultParenthesized && value.kind == ExprKind::Null && col.nullable == false) {
      context_.report(DiagnosticCode::ExpectedToken, value.origin,
                      "NOT NULL MySQL column cannot have a literal NULL default");
      throw ParseFailure{};
    }
  }
  col.origin.end = previous().range.end;
  if (cstRecorder_ && col.origin.end > col.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::ColumnDef, col.origin);
  return col;
}
void Parser::viewDefinition(ModelStatement &s, ModelDdl &d) {
  if (d.object == ObjectKind::View && (context_.options.extension == SqlExtension::SpannerPostgres ||
                                        context_.options.extension == SqlExtension::Spanner)) {
    spannerViewDefinition(s, d);
    return;
  }
  const auto g = ddlGrammar();
  if (g.oracle && (context_.options.extension == SqlExtension::None || context_.options.extension == SqlExtension::Dameng)) {
    OracleCorpusExtensions::trailingViewEditioning(*this, d); oracleViewDefinition(s, d);
    return;
  }
  if (d.postgresRecursiveView && !at("(")) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"("};
      nameCompletionProbe_->keywordPunctuation = true;
    }
    fail("CREATE RECURSIVE VIEW 需要显式列名列表");
  }
  const bool materialized = d.object == ObjectKind::MaterializedView && s.kind == StatementKind::Create;
  // StarRocks has inline comments in the output column list, parsed along
  // with the other extension options.
  if (at("(") && !(materialized && context_.options.extension == SqlExtension::StarRocks)) { std::vector<NamePart> cols; columnList(cols); for (const auto &p : cols) { d.columns.push_back(canon(p)); d.parseOrigins.ensure().columns.push_back(p.range); } }
  if (materialized) materializedViewOptions(d);
  const auto words = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  if (d.object == ObjectKind::View && syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativePostgres) postgresViewOptions(d); if (d.object == ObjectKind::View && context_.options.extension == SqlExtension::Hive && eat("PARTITIONED")) { expect("ON"); std::vector<NamePart> pCols; columnList(pCols); }
  if (g.sqlserver) {
    words({"WITH", "AS"});
    if (eat("WITH")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      do {
        std::optional<SqlServerViewAttribute> attribute;
        for (const auto candidate : {SqlServerViewAttribute::Encryption, SqlServerViewAttribute::SchemaBinding,
                                     SqlServerViewAttribute::ViewMetadata}) {
          const auto seen = std::find(d.sqlServerViewAttributes.begin(), d.sqlServerViewAttributes.end(), candidate);
          const auto name = sqlServerViewAttributeName(candidate);
          if (seen == d.sqlServerViewAttributes.end()) words({name});
          if (!at(name)) continue;
          if (seen != d.sqlServerViewAttributes.end())
            fail("duplicate SQL Server view attribute", DiagnosticCode::InvalidQueryShape);
          attribute = candidate;
        }
        if (!attribute) fail("expected a SQL Server view attribute");
        take();
        d.sqlServerViewAttributes.push_back(*attribute);
      } while (eat(","));
    }
  }
  words({"AS"});
  expect("AS");
  words({"SELECT", "WITH"});
  if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativePostgres)
    words({"VALUES", "TABLE"});
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= current().range.begin &&
      std::find(d.sqlServerViewAttributes.begin(), d.sqlServerViewAttributes.end(),
                SqlServerViewAttribute::SchemaBinding) != d.sqlServerViewAttributes.end())
    nameCompletionProbe_->sqlServerSchemaBoundModule = true;
  auto source = select(false, true);
  if (g.sqlserver && !source.orderBy.empty() && source.limitSyntax==LimitSyntax::None)
    fail("ORDER BY in a SQL Server view requires TOP or OFFSET");
  s.source = storeQuery(std::move(source));
  if (d.object == ObjectKind::MaterializedView) {
    materializedViewQueryTail(d);
    return;
  }
  const bool checked = d.postgresViewOptions && d.postgresViewOptions->check;
  if (!checked && !d.postgresRecursiveView && !g.sqlite && (!g.oceanbase || s.kind != StatementKind::Alter))
    words({"WITH"});
  if (eat("WITH")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (d.postgresRecursiveView) fail("递归视图不能指定 WITH CHECK OPTION", DiagnosticCode::InvalidQueryShape);
    if (checked) fail("check_option 与 WITH CHECK OPTION 不能重复指定", DiagnosticCode::InvalidQueryShape);
    if (g.oceanbase && s.kind == StatementKind::Alter)
      fail("OceanBase ALTER VIEW has no CHECK OPTION in this grammar");
    if (g.sqlite)
      fail("SQLite views have no CHECK OPTION");
    if (g.postgres || g.mysql) words({"LOCAL CHECK OPTION", "CASCADED CHECK OPTION"});
    words({"CHECK OPTION"});
    if (eat("LOCAL")) {
      if (!g.postgres && !g.mysql)
        fail("LOCAL view check is unavailable in this dialect");
      d.viewCheck = "LOCAL";
    } else if (eat("CASCADED")) {
      if (!g.postgres && !g.mysql)
        fail("CASCADED view check is unavailable in this dialect");
      d.viewCheck = "CASCADED";
    } else
      d.viewCheck = "DEFAULT";
    words({"CHECK OPTION"});
    expect("CHECK");
    words({"OPTION"});
    expect("OPTION");
  }
}

void Parser::createDdl(ModelStatement &s, ModelDdl &d) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto createBegin = previous().range.begin;
  CstSpanGuard createGuard(*this, cst::SyntaxKind::CreateClause, createBegin);
  const auto g = ddlGrammar();
  if (eat("VIRTUAL")) {
    createVirtualTable(d);
    return;
  }
  if (eat("OR")) {
    if (g.sqlserver && context_.options.extension == SqlExtension::None) {
      if (at("ALTER") && featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerCreateOrAlter) ==
                             FeatureStatus::RequiresNewerVersion)
        fail("CREATE OR ALTER requires SQL Server 2016 SP1 or later", DiagnosticCode::UnsupportedVersion);
      expect("ALTER");
      d.sqlServerCreateOrAlter = true;
      // Routines and triggers are handled by RoutineParser. No other
      // CREATE modifiers are valid between ALTER and VIEW.
      if (!at("VIEW"))
        fail("expected VIEW, FUNCTION, PROC, PROCEDURE or TRIGGER after CREATE OR ALTER");
    } else if (g.sqlserver && eat("ALTER")) d.sqlServerCreateOrAlter = true;
    else {
      expect("REPLACE");
      d.orReplace = true;
    }
  }
  const auto macroOffset = at("TEMP") || at("TEMPORARY") ? 1u : 0u;
  if ((at("MACRO", macroOffset) || at("FUNCTION", macroOffset)) &&
      hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::DuckDbMacros)) {
    duckDbCreateMacro(s, d);
    return;
  }
  if (g.mysql && mysqlLoadableFunctionAhead(tokens_,cursor_)) {
    if (!syn.isMySqlOrMariaDb)
      fail("loadable functions require MySQL or MariaDB",DiagnosticCode::UnsupportedSyntax);
    if (d.orReplace && !syn.isMariaDb)
      fail("OR REPLACE for loadable functions is MariaDB-specific");
    d.object=ObjectKind::LoadableFunction;
    auto &function=d.emplaceExt<MySqlLoadableFunction>();
    function.aggregate=eat("AGGREGATE");
    expect("FUNCTION");
    ifNotExists(d);
    if (d.ifNotExists && d.orReplace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    setDdlName(d, context_.dialect, {namePart()});
    expect("RETURNS");
    if (eat("STRING")) function.result=MySqlLoadableResult::String;
    else if (eat("INTEGER") || eat("INT")) function.result=MySqlLoadableResult::Integer;
    else if (eat("REAL")) function.result=MySqlLoadableResult::Real;
    else if (eat("DECIMAL")) function.result=MySqlLoadableResult::Decimal;
    else fail("loadable functions return STRING, INTEGER, REAL, or DECIMAL");
    expect("SONAME");
    if (current().kind!=TokenKind::String) fail("SONAME requires a string literal");
    function.library=take().value;
    return;
  }
  mysqlViewHeader(d);
  if (g.oracle && context_.options.extension == SqlExtension::None) OracleCorpusExtensions::viewHeader(*this, d);
  if (!takeGlobalIndexPrefix(d) && eat("GLOBAL")) {
    expect("TEMPORARY");
    d.temporary = d.globalTemporary = true;
    if (!g.oracle && !g.postgres && !g.h2 && !allowsGlobalTemporaryTables() && !lexerDialectTraits(context_.dialect).isSparkSql)
      fail("GLOBAL TEMPORARY is unavailable in this dialect");
  } else if ((eat("TEMPORARY") || eat("TEMP")) || (g.postgres && eat("LOCAL") && (eat("TEMPORARY") || eat("TEMP")))) { d.temporary = true; if (g.sqlserver || g.oracle) fail("temporary object keyword is unavailable in this dialect baseline");
  } else if (eat("UNLOGGED")) {
    if (!g.postgres)
      fail("UNLOGGED is PostgreSQL-specific");
    d.unlogged = true;
  }
  d.unique = eat("UNIQUE") || d.unique;
  if (context_.options.extension == SqlExtension::CockroachDb && (at("INVERTED") || at("VECTOR"))) {
    auto index = std::make_shared<CockroachIndexSyntax>();
    index->prefix = at("INVERTED") ? CockroachIndexPrefix::Inverted : CockroachIndexPrefix::Vector;
    index->origin = take().range;
    if (!at("INDEX")) fail("INVERTED 或 VECTOR 后需要 INDEX");
    d.cockroachIndex = std::move(index);
  }
  const bool dameng = g.oracle && context_.options.extension == SqlExtension::Dameng;
  if (dameng && (at("BITMAP") || at("SPATIAL"))) {
    d.damengIndexKind = at("SPATIAL") ? DamengIndexKind::Spatial : DamengIndexKind::Bitmap;
    take();
    if (d.unique || !at("INDEX"))
      fail("Dameng SPATIAL and BITMAP require a non-UNIQUE INDEX", DiagnosticCode::InvalidQueryShape);
  }
  const bool bitmap = g.oracle && context_.options.extension == SqlExtension::None && eat("BITMAP");
  const auto bitmapOrigin = bitmap ? previous().range : SourceRange{};
  if (g.mysql && !d.unique) if (auto sp = mysqlSpecialIndex()) d.mysqlSpecialIndex.emplace(BasicMySqlSpecialIndex<std::string>{sp->kind, sp->parser ? std::optional<std::string>(canon(*sp->parser)) : std::nullopt, sp->origin});
  const bool nativePostgres = syn.isCorePostgres;
  if (nativePostgres && context_.options.extension == SqlExtension::None &&
      (d.orReplace || d.temporary) && !d.globalTemporary && !d.unlogged && !d.unique && completionNameAhead()) {
    auto &choices = nameCompletionProbe_->keywords;
    choices.emplace_back("RECURSIVE VIEW");
    choices.emplace_back("VIEW");
    if (d.temporary && !d.orReplace) choices.emplace_back("TABLE");
    if (!d.temporary) choices.emplace_back("TEMP VIEW");
  }
  if (nativePostgres && context_.options.extension == SqlExtension::None && eat("RECURSIVE")) {
    d.postgresRecursiveView = previous().range;
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"VIEW"};
    if (!at("VIEW") || d.unique || d.unlogged || d.globalTemporary)
      fail("RECURSIVE 只能用于普通视图或临时视图");
  }
  const bool foreignTable = nativePostgres && at("FOREIGN") && at("TABLE", 1);
  if (foreignTable) take();
  tableStorePrefix(d);
  if (OracleCorpusExtensions::createMaterializedViewLog(*this, s, d)) return;
  if (context_.options.extension == SqlExtension::StarRocks && eat("MATERIALIZED")) {
    expect("VIEW");
    d.object = ObjectKind::MaterializedView;
    if (d.mysqlViewOptions) fail("MySQL view options are not available on a StarRocks materialized view");
  } else {
    d.object = objectKind();
  }
  if (bitmap) {
    if (d.unique || d.object != ObjectKind::Index)
      fail("BITMAP requires a non-UNIQUE Oracle index", DiagnosticCode::InvalidQueryShape);
    auto index = std::make_shared<ModelOracleIndex>();
    index->bitmap = true;
    index->origin = bitmapOrigin;
    d.oracleIndex = std::move(index);
  }
  if (d.mysqlSpecialIndex && d.object != ObjectKind::Index)
    fail("FULLTEXT or SPATIAL must precede INDEX", DiagnosticCode::InvalidQueryShape);
  if (d.sqlServerCreateOrAlter && d.object != ObjectKind::View)
    fail("CREATE OR ALTER is supported here for SQL Server views", DiagnosticCode::UnsupportedSyntax);
  if (g.postgres && d.object == ObjectKind::Index) {
    d.postgresIndexConcurrently = eat("CONCURRENTLY");
    if (!d.postgresIndexConcurrently && context_.options.extension == SqlExtension::YugabyteDb)
      d.yugabyteIndexNonconcurrently = eat("NONCONCURRENTLY");
  }
  ifNotExists(d);
  if (createDialectNamespace(d)) return;
  if (syn.isPostgres &&
      ((usesCoreSqlGrammar(context_.options.extension) &&
        (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)) ||
       (context_.options.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database))) {
    postgresCreateNamespace(d);
    return;
  }
  if (g.postgres && d.object==ObjectKind::Index) {
    // IF NOT EXISTS requires a name; ordinary PostgreSQL indexes may let the
    // server choose it. CREATE INDEX names themselves are never qualified.
    if (d.ifNotExists || !at("ON")) setDdlName(d, context_.dialect, {namePart()});
  } else if (g.sqlserver && d.object == ObjectKind::Table && at(".", 1) && at(".", 2)) {
    ModelTable target; namedTableReference(target, false, NameCompletionKind::None); d.name = std::move(target.name); d.nameOrigin = target.sourceNameOrigin;
  } else setDdlName(d, context_.dialect, (d.sqlServerCreateOrAlter || (nativePostgres && context_.options.extension == SqlExtension::None &&
            d.object == ObjectKind::View && d.orReplace)) ? referencedName(NameCompletionKind::View) : qualifiedName());
  if (nativePostgres && context_.options.extension == SqlExtension::None &&
      (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView) && d.name.size() > 3)
    fail("PostgreSQL 视图名最多允许数据库、模式和对象名三部分");
  if (g.sqlserver && (d.object==ObjectKind::Sequence || d.object==ObjectKind::View) && d.name.size()>2)
    fail("SQL Server sequence/view names permit at most a schema qualifier");
  if (g.sqlserver && d.object==ObjectKind::View && d.name.back().find('#')==0)
    fail("SQL Server views cannot have temporary names");
  if (createDialectDdl(s, d)) return;
  if (d.ifNotExists && ((d.object == ObjectKind::View && !g.sqlite && !g.oracle && !syn.isMariaDb && !syn.isH2 && !isDorisGrammar(context_.options.extension) && !lexerDialectTraits(context_.dialect).isSparkSql) ||
                        (d.object == ObjectKind::Index && g.mysql && !isDorisGrammar(context_.options.extension) &&
                         !syn.isMariaDb) ||
                        (d.object == ObjectKind::Database && g.postgres)))
    fail("IF NOT EXISTS is unavailable for this object in this dialect");
  if (d.orReplace && !allowsCreateOrReplace(d.object) && !(dameng && d.object == ObjectKind::Index) &&
      (d.object != ObjectKind::View || (!g.mysql && !g.oracle && !g.postgres)) &&
      !(syn.isMariaDb && d.object == ObjectKind::Sequence) && !((context_.options.extension == SqlExtension::DuckDb || context_.options.extension == SqlExtension::ClickHouse || context_.options.extension == SqlExtension::BigQuery) && d.object == ObjectKind::Table))
    fail("OR REPLACE is unsupported for this DDL object");
  if (d.unique && d.object != ObjectKind::Index)
    fail("UNIQUE prefix requires INDEX");
  const bool pgTemporaryView = d.object == ObjectKind::View && d.temporary && !d.globalTemporary &&
      (syn.isNativePostgres || context_.options.extension == SqlExtension::YugabyteDb);
  if ((d.temporary || d.unlogged) && d.object != ObjectKind::Table && !pgTemporaryView &&
      !(g.sqlite && d.object == ObjectKind::View) && !(lexerDialectTraits(context_.dialect).isSparkSql && d.object == ObjectKind::View))
    fail("temporary/unlogged prefix is unsupported for this object");
  if (d.object == ObjectKind::Type) {
    if (d.ifNotExists) fail("CREATE TYPE does not support IF NOT EXISTS");
    if (g.sqlserver) {
      if (d.name.size() > 2) fail("CREATE TYPE accepts at most one schema qualifier");
      if (!context_.options.sqlServerAtLeast(10))
        fail("user-defined table types require SQL Server 2008 or later", DiagnosticCode::UnsupportedVersion);
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"AS TABLE"};
      if (!eat("AS") || (!at("TABLE") && !completionNameAhead()))
        fail("CREATE TYPE supports user-defined table types in this SQL Server grammar",
             DiagnosticCode::UnsupportedSyntax);
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE"};
      expect("TABLE");
      sqlServerTableDefinition(d, true);
    } else {
      postgresCreateType(d);
    }
    return;
  }
  if (d.object == ObjectKind::TableGroup) {
    if (d.name.size() != 1) fail("TABLEGROUP names are unqualified");
    tableGroupSharding(d);
    return;
  }
  if (foreignTable) {
    postgresCreateForeignTable(d);
    return;
  }
  if (d.object == ObjectKind::Table) {
    CstSpanGuard tableGuard(*this, cst::SyntaxKind::CreateTableClause, createBegin);
    const bool nativePg = syn.isCorePostgres;
    const bool partitionChild = nativePg && at("PARTITION") && at("OF", 1);
    if (partitionChild) postgresPartitionLink(d, true);
    bool definitionList = false;
    if (!partitionChild && eat("LIKE")) { CstSpanGuard likeGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      const bool sparkLike = lexerDialectTraits(context_.dialect).isSparkSql;
      if (!g.mysql && !sparkLike) fail("CREATE TABLE LIKE is MySQL-specific in this grammar");
      d.likeTable = canon(referencedName(NameCompletionKind::Table));
      if (sparkLike) while (customTableOption(d)) {}
      return; }
    if (nativePg && !partitionChild && postgresCtasColumnListAhead()) { std::vector<NamePart> cols; columnList(cols); for (const auto &p : cols) { d.columns.push_back(canon(p)); d.parseOrigins.ensure().columns.push_back(p.range); } }
    else if (!partitionChild && !(syn.isMySqlOrMariaDb && at("(") && queryAhead(1)) && eat("(")) {
      if ((g.mysql || context_.options.extension == SqlExtension::DatabricksSql) && queryAhead()) { s.source = storeQuery(select(true, true)); expect(")"); return; }
      CstSpanGuard colListGuard(*this, cst::SyntaxKind::ColumnDefList, previous().range.begin);
      definitionList=true;
      if (at(")") && !g.postgres && !syn.isIoTDbTable && !syn.isH2)
        fail("CREATE TABLE requires a column or constraint");
      if (!at(")")) do {
        const auto elemBegin = current().range.begin;
        bool elemIsConstraint = false;
        if (customInlineIndexAhead()) d.tableIndexes.push_back(customInlineIndex(d));
        else if (g.mysql && (at("INDEX") || at("KEY") || at("FULLTEXT") || at("SPATIAL") || mysqlUniqueIndexAhead() ||
                        (at("UNIQUE") && (at("INDEX",1) || at("KEY",1))))) { elemIsConstraint = true; d.tableIndexes.push_back(tableIndex(d)); }
        else if (!customTableElement(d)) {
          if (constraintStart()) { elemIsConstraint = true; d.constraints.push_back(constraintSpec()); }
          else if (g.sqlserver && at("PERIOD") && at("FOR", 1) && at("SYSTEM_TIME", 2)) { take(); take(); take(); expect("("); (void)namePart(); expect(","); (void)namePart(); expect(")"); }
          else d.definitions.push_back(columnSpec());
        }
        if (cstRecorder_ && previous().range.end > elemBegin)
          cstRecorder_->recordSpan(elemIsConstraint ? cst::SyntaxKind::ConstraintDef : cst::SyntaxKind::ColumnDef, {elemBegin, previous().range.end});
      } while (eat(","));
      expect(")");
    }
    if (nativePg) {
      if (completionNameAhead()) {
        auto &keywords = nameCompletionProbe_->keywords;
        keywords = {partitionChild || definitionList ? "PARTITION BY" : "PARTITION OF"};
        if (definitionList && context_.options.extension == SqlExtension::None) keywords.push_back("INHERITS");
      }
      if (definitionList && context_.options.extension == SqlExtension::None && at("INHERITS"))
        postgresInheritanceClause(d);
      if (at("PARTITION")) {
        if (d.postgresInheritance)
          fail("a PostgreSQL partitioned table cannot use traditional inheritance", DiagnosticCode::InvalidQueryShape);
        if (!definitionList && !partitionChild) fail("a PostgreSQL partitioned table needs a column definition list");
        { CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin); postgresPartitionSpec(d); }
      }
    }
    if (definitionList && syn.isNativeSqlServer) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
      if (at("ON")) sqlServerTablePlacement(d);
    }
    const auto optsBegin = cursor_; tableOptions(d);
    if (syn.isOracle && definitionList) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARTITION BY"};
      if (completionNameAhead() && context_.options.extension == SqlExtension::OceanBaseOracle &&
          d.distribution.empty())
        nameCompletionProbe_->keywords.push_back("TABLEGROUP");
      if (at("PARTITION")) { CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin); oraclePartitionSpec(d); }
      if (context_.options.extension == SqlExtension::Dameng) {
        if (at("STORAGE")) { CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin); customTableOption(d); }
        if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("AUTO_INCREMENT");
        damengAutoIncrementOption(d);
        if (at("STORAGE")) { CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin); customTableOption(d); }
        if (d.damengAutoIncrementStart && at("PARTITION"))
          fail("Dameng AUTO_INCREMENT follows the partition layout");
      }
    }
    const bool versionedPartition = syn.isExactMySql && eat("/*!50100");
    if (versionedPartition || ((syn.isMySqlOrMariaDb || g.tidb || g.oceanbase) && at("PARTITION"))) {
      if (d.definitions.empty())
        fail("partitioned CREATE TABLE needs declared columns", DiagnosticCode::UnsupportedSyntax);
      { CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin); mysqlPartition(d); }
      if (versionedPartition) expect("*/");
    }
    if (partitionChild) return;
    if (g.postgres && definitionList && (at("AS") || at("SELECT") || (at("WITH") && !at("(", 1))))
      fail("PostgreSQL CREATE TABLE AS uses an optional name list, not typed column definitions");
    if (eat("AS") || at("SELECT") || at("WITH") || (syn.isMySqlOrMariaDb && (at("IGNORE") || at("REPLACE")) && (at("AS", 1) || at("SELECT", 1) || at("WITH", 1) || at("(", 1))) || (syn.isMySqlOrMariaDb && at("(") && queryAhead())) { if (syn.isMySqlOrMariaDb && (at("IGNORE") || at("REPLACE"))) { take(); eat("AS"); }
      if (g.sqlserver) fail("CREATE TABLE AS SELECT is unavailable in this SQL Server grammar", DiagnosticCode::UnsupportedSyntax);
      s.source = storeQuery(select(false, true));
      createTableQueryTail(d);
    } else if (d.definitions.empty() && d.constraints.empty() && !((g.postgres || syn.isH2 || syn.isIoTDbTable || context_.options.extension == SqlExtension::Hive) && definitionList) && !(lexerDialectTraits(context_.dialect).isSparkSql && cursor_ > optsBegin))
      fail("CREATE TABLE requires a definition or SELECT");
    return;
  }
  if (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView) {
    CstSpanGuard viewGuard(*this, cst::SyntaxKind::ViewClause, createBegin);
    viewDefinition(s, d);
    return;
  }
  if (d.object == ObjectKind::Index) {
    CstSpanGuard idxGuard(*this, cst::SyntaxKind::IndexDef, createBegin);
    const bool yugabyte = context_.options.extension == SqlExtension::YugabyteDb;
    const bool nativeKey = syn.isNativeMySql &&
                           !d.mysqlSpecialIndex;
    const auto canonOpts = [&](auto &&opts) { std::vector<ConflictTarget<std::vector<std::string>>::Option> out; out.reserve(opts.size()); for (auto &o : opts) out.push_back({canon(o.name), std::move(o.argument)}); return out; };
    BasicTableIndex<std::string> keyOptions;
    if ((g.tidb || nativeKey) && eat("USING")) tableIndexMethod(keyOptions);
    if (d.polarDbXIndex && eat("USING")) {
      BasicTableIndex<std::string> method;
      tableIndexMethod(method);
      d.mysqlIndexMethod = method.method;
    }
    if (isDorisGrammar(context_.options.extension) && completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
    expect("ON");
    d.postgresIndexOnly = g.postgres && eat("ONLY");
    const bool wrapped = d.postgresIndexOnly && eat("(");
    setDdlIndexedTable(d, context_.dialect, referencedName(g.postgres ? NameCompletionKind::IndexRelation : NameCompletionKind::Table));
    if (wrapped) expect(")");
    d.postgresIndexDescendants = g.postgres && !d.postgresIndexOnly && eat("*");
    std::string vectorMethod;
    if (g.postgres && eat("USING")) { CstSpanGuard usingGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      const bool native = syntaxDialectTraits(context_.model.sourceProfile()).isNativePostgres;
      if (native && completionNameAhead())
        nameCompletionProbe_->postgresIndexChoices = {"btree", "hash", "gist", "spgist", "gin", "brin",
                                                       "hnsw", "ivfflat"};
      const auto method = canon(namePart());
      d.indexMethod.push_back(method);
      if (native && (method == "hnsw" || method == "ivfflat")) vectorMethod = method;
    }
    expect("(");
    bool hasArray = false;
    do {
      if (yugabyte && yugabyteHashIndexGroup(d)) continue;
      syntaxNode();
      StandaloneIndexElement<std::vector<std::string>> key;
      if (g.mysql) {
        static_cast<IndexElement &>(key) = mysqlIndexKey(d, d.mysqlSpecialIndex.has_value(), false, hasArray);
        hasArray = hasArray || bool(key.mysqlArray);
        d.keys.push_back(std::move(key));
        continue;
      }
      if (g.sqlserver) {
        const auto column=namePart();
        key.expression=node(ExprKind::Name,column.range,"",{column},{});
      } else if (g.postgres) {
        key.expression = postgresIndexExpression();
      } else
        key.expression = expression();
      requireScalar(key.expression);
      if (g.postgres) {
        if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
          nameCompletionProbe_->collationSuffix = true;
        if (eat("COLLATE")) {
          key.collationOrigin.begin = previous().range.begin;
          key.collation = canon(collationName());
          key.collationOrigin.end = previous().range.end;
        }
        if (!vectorMethod.empty() && completionNameAhead())
          for (const auto &candidate : postgresVectorClasses)
            if (vectorMethod == "hnsw" || candidate.ivfflat)
              nameCompletionProbe_->postgresIndexChoices.emplace_back(candidate.name);
        // These are ordering keywords even where they qualify as PG names.
        if (!at("ASC") && !at("DESC") && !at("NULLS") && !(yugabyte && at("HASH")) && nameToken()) {
          key.operatorClass = canon(qualifiedName());
          if (key.operatorClass.size() > 2) fail("operator class allows only a schema qualifier");
          if (at("(")) key.operatorClassOptions = canonOpts(postgresIndexOptions(false));
        }
      }
      if (yugabyte && eat("HASH")) {
        key.yugabyteOrder = YugabyteIndexOrder::Hash;
        key.yugabyteOrderOrigin = previous().range;
      } else {
        if (d.auroraDsqlAsync && (at("ASC") || at("DESC")))
          fail("Aurora DSQL CREATE INDEX ASYNC does not support explicit key direction", DiagnosticCode::UnsupportedSyntax);
        key.descending = eat("DESC");
        const bool ascending = !key.descending && eat("ASC");
        if (yugabyte && (ascending || key.descending))
          key.yugabyteOrder = ascending ? YugabyteIndexOrder::Ascending : YugabyteIndexOrder::Descending;
      }
      if (eat("NULLS")) { CstSpanGuard nullsGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
        if (!nullOrdering() || (g.oracle && context_.options.extension == SqlExtension::None))
          fail("NULLS ordering is unavailable for this index dialect");
        if (eat("FIRST"))
          key.nulls = "FIRST";
        else {
          expect("LAST");
          key.nulls = "LAST";
        }
      }
      d.keys.push_back(key);
    } while (eat(","));
    expect(")");
    if (g.oracle && context_.options.extension == SqlExtension::None) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"INDEXTYPE IS"};
      if (at("INDEXTYPE")) {
        if (bitmap) fail("a bitmap index cannot be a domain index", DiagnosticCode::InvalidQueryShape);
        oracleDomainIndex(d);
        return;
      }
      if (bitmap && at("FROM")) customIndexTail(d); else oracleIndexDdl(d, OracleIndexOperation::Create);
      return;
    }
    if (d.mysqlSpecialIndex) { BasicMySqlSpecialIndex<NamePart> sp{d.mysqlSpecialIndex->kind, {}, d.mysqlSpecialIndex->origin}; mysqlSpecialIndexOptions(sp); if (sp.parser) d.mysqlSpecialIndex->parser = canon(*sp.parser); }
    if ((g.oceanbase || context_.options.extension == SqlExtension::OpenGauss) && (at("LOCAL") || at("GLOBAL"))) {
      d.indexScope = eat("LOCAL") ? IndexScope::Local : IndexScope::Global;
      if (d.indexScope == IndexScope::Global) expect("GLOBAL");
    }
    if (g.mysql && !g.tidb && !nativeKey && !isOlapExtension(context_.options.extension))
      d.mysqlIndexVisibility = mysqlIndexVisibility(false, !d.mysqlSpecialIndex);
    if (g.oceanbase && !d.mysqlIndexVisibility && d.indexScope == IndexScope::Unspecified && completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      choices.insert(choices.end(), {"LOCAL", "GLOBAL"});
    }
    if ((g.sqlserver || g.postgres) && eat("INCLUDE")) { CstSpanGuard incGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      if (g.postgres && !context_.options.postgresAtLeast(11))
        fail("INCLUDE requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedSyntax);
      std::vector<NamePart> inc; columnList(inc); for (const auto &p : inc) { d.includeColumns.push_back(canon(p)); d.parseOrigins.ensure().includeColumns.push_back(p.range); }
    }
    if (g.postgres) {
      if (eat("NULLS")) { CstSpanGuard nullsGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
        if (!context_.options.postgresAtLeast(15))
          fail("NULLS DISTINCT/NOT DISTINCT requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedSyntax);
        d.postgresIndexNullsDistinct = !eat("NOT");
        expect("DISTINCT");
      }
      if (eat("WITH")) d.postgresIndexStorage = canonOpts(postgresIndexOptions(true, vectorMethod));
      if (eat("TABLESPACE")) { CstSpanGuard tsGuard(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
        auto tablespace = namePart();
        d.tablespace = canonicalIdentifier(context_.dialect, tablespace.text, tablespace.quoted);
      }
    }
    if (yugabyteTabletOption(d) && at("SPLIT"))
      fail("duplicate SPLIT clause");
    customIndexTail(d);
    if (g.tidb || nativeKey) {
      if (g.tidb) tiDbIndexOptions(d, keyOptions);
      else mysqlKeyOptions(keyOptions);
      d.predicate = keyOptions.predicate;
      d.mysqlIndexMethod = keyOptions.method;
      d.mysqlIndexVisibility = keyOptions.visibility;
      d.mysqlIndexComment = std::move(keyOptions.comment);
    } else if (eat("WHERE")) { CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
      if (!g.postgres && !g.sqlserver && !g.sqlite)
        fail("partial indexes are unavailable in this dialect");
      d.predicate = expression();
      requireScalar(d.predicate);
      if (g.sqlserver && !validSqlServerIndexFilter(d.predicate,
          [&](ExprId id)->const ModelExpression & {return astExpr(id);}))
        fail("SQL Server filtered indexes require column predicates joined by AND and literal comparison values with at most one CAST/CONVERT");
    }
    if (syn.isNativeMySql)
      mysqlIndexDirectives(d);
    if (g.postgres && (at("INCLUDE") || at("NULLS") || at("WITH") || at("TABLESPACE") || at("WHERE")))
      fail("PostgreSQL index clauses must appear once in order: INCLUDE, NULLS, WITH, TABLESPACE, WHERE");
    return;
  }
  if (d.object == ObjectKind::Sequence) {
    sequenceOptions(d);
    return;
  }
  if (g.h2 && d.object == ObjectKind::Schema && d.name.size() != 1)
    fail("H2 schema names are unqualified");
  if (g.oracle || g.sqlite)
    fail("administrative schema/database creation requires a separate grammar "
         "in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  if (g.mysql)
    tableOptions(d);
}
std::optional<ObjectKind> Parser::routineDdlObject() {
  const auto g = ddlGrammar();
  if (g.sqlite || g.tidb) return {};
  if (eat("FUNCTION")) return ObjectKind::Function;
  if (eat("PROCEDURE") || (g.sqlserver && eat("PROC"))) return ObjectKind::Procedure;
  if (g.postgres && eat("ROUTINE")) return ObjectKind::Routine;
  return {};
}
std::optional<BasicRoutineIdentity<NamePart, QualifiedName>>
Parser::routineIdentity(const QualifiedName &routine, ObjectKind kind) {
  if (!eat("(")) return {};
  BasicRoutineIdentity<NamePart, QualifiedName> result;
  const auto mode = [&] {
    if (eat("IN")) return eat("OUT") ? RoutineIdentityMode::InOut : RoutineIdentityMode::In;
    if (eat("OUT")) return RoutineIdentityMode::Out;
    if (eat("INOUT")) return RoutineIdentityMode::InOut;
    if (eat("VARIADIC")) return RoutineIdentityMode::Variadic;
    return RoutineIdentityMode::Implicit;
  };
  const auto spelling = [&](const auto &part) {
    return canonicalIdentifier(context_.dialect, part.text, part.quoted);
  };
  const auto noteType = [&](RoutineIdentityMode mode) {
    if (!completionNameAhead()) return;
    auto &site = nameCompletionProbe_->routineIdentity.emplace();
    for (const auto &part : routine) site.name.push_back(spelling(part));
    site.object = kind;
    site.index = result.arguments.size();
    site.outputOnly = mode == RoutineIdentityMode::Out;
  };
  if (eat(")")) return result;
  do {
    syntaxNode();
    BasicRoutineIdentity<NamePart, QualifiedName>::Argument argument;
    argument.mode = mode();
    auto cp = makeCheckpoint();
    const bool mayHaveName = nameToken();
    noteType(argument.mode);
    argument.type = typeSpec();
    if (mayHaveName && !at(",") && !at(")") && !at("%")) {
      cp.restore();
      argument.name = namePart();
      if (argument.mode == RoutineIdentityMode::Implicit) argument.mode = mode();
      noteType(argument.mode);
      argument.type = typeSpec();
    } cp.commit();
    if (eat("%")) {
      const auto &anchor = argument.type.name;
      if (nameCompletionProbe_ && anchor.size() > 1 &&
          cursor_ >= 2 && tokens_[cursor_ - 2].range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        nameCompletionProbe_->routineIdentity.reset();
        for (auto owner = anchor.begin(); owner != anchor.end() - 1; ++owner)
          nameCompletionProbe_->columnTable.push_back(*owner);
      }
      if (argument.type.name.size() < 2 || argument.type.arrayDimensions ||
          !argument.type.arguments.empty() || !argument.type.modifiers.empty() || argument.type.intervalType)
        fail("routine argument %TYPE requires a qualified column");
      expect("TYPE");
      argument.type.anchor = TypeAnchor::Type;
      argument.type.origin.end = previous().range.end;
    }
    result.arguments.push_back(std::move(argument));
  } while (eat(","));
  expect(")");
  return result;
}
void Parser::dropDdl(ModelDdl &d) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto g = ddlGrammar();
  if (isOlapExtension(context_.options.extension) && eat("MATERIALIZED")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"VIEW"};
    expect("VIEW");
    d.object = ObjectKind::MaterializedView;
    ifExists(d);
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::MaterializedView));
    if (d.name.size() > 2 || at(","))
      fail("DROP MATERIALIZED VIEW accepts a single [database.]view");
    if (context_.options.extension == SqlExtension::StarRocks) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"FORCE"};
      if (eat("FORCE")) {
        auto view = std::make_shared<OlapViewOptions<std::string>>();
        view->action = StarRocksViewAction::ForceDrop;
        view->actionOrigin = previous().range;
        context_.ddlOptionKeywords.push_back(view->actionOrigin);
        d.olap.emplace().view = std::move(view);
      }
    }
    if (at("ON") || at("FORCE"))
      fail("synchronous or forced materialized view drops are not implemented", DiagnosticCode::UnsupportedSyntax);
    if (at("CASCADE") || at("RESTRICT")) fail("DROP MATERIALIZED VIEW has no drop behavior clause");
    d.names = {d.name};
    return;
  }
  if ((at("MACRO") || at("FUNCTION")) &&
      hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::DuckDbMacros)) {
    duckDbDropMacro(d);
    return;
  }
  if (eat("TEMPORARY")) {
    if (!g.mysql)
      fail("DROP TEMPORARY is MySQL-specific");
    d.temporary = true;
  }
  if (const auto routine = routineDdlObject()) {
    d.object = *routine;
    if (d.temporary) fail("DROP TEMPORARY requires TABLE");
    if (g.oracle) ifExists(d);
    else if (eat("IF")) { expect("EXISTS"); d.ifExists = true; }
    QualifiedName firstName;
    do {
      syntaxNode();
      auto name = referencedName(ddlNameCompletionKind(d.object));
      if (name.size() > (g.postgres ? 3U : 2U))
        fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      if (firstName.empty()) firstName = name;
      d.names.push_back(canon(name));
      d.routineIdentities.push_back(g.postgres ? toModelRoutineId(context_.dialect, routineIdentity(name, d.object)) : std::nullopt);
      if (!g.postgres && !g.sqlserver && at(","))
        fail("this DROP statement accepts one routine");
    } while (eat(","));
    setDdlName(d, context_.dialect, firstName);
    if (g.postgres) {
      if (eat("CASCADE")) d.dropBehavior = DropBehavior::Cascade;
      else if (eat("RESTRICT")) d.dropBehavior = DropBehavior::Restrict;
    }
    return;
  }
  if (syn.isCorePostgres &&
      at("FOREIGN") && at("TABLE", 1)) {
    take();
    d.postgresForeignTable = std::make_shared<BasicPgForeignTable<std::string, std::vector<std::string>>>();
  }
  d.object = (g.mysql && eat("TABLES")) ? ObjectKind::Table : objectKind();
  if (dropDialectDdl(d)) return;
  if (syn.isNativePostgres &&
      d.object == ObjectKind::Index) {
    if (at("CONCURRENTLY") && !context_.options.postgresAtLeast(9))
      fail("concurrent index removal requires PostgreSQL 9.2 or later", DiagnosticCode::UnsupportedVersion);
    d.postgresIndexConcurrently = eat("CONCURRENTLY");
  }
  ifExists(d);
  if (g.sqlserver && d.object == ObjectKind::Type) {
    if (d.temporary) fail("DROP TEMPORARY requires TABLE");
    if (d.ifExists && !context_.options.sqlServerAtLeast(13))
      fail("DROP TYPE IF EXISTS requires SQL Server 2016 or later", DiagnosticCode::UnsupportedVersion);
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::TypeObject));
    if (d.name.size() > 2) fail("DROP TYPE accepts at most one schema qualifier");
    if (at(",")) fail("SQL Server DROP TYPE accepts one target");
    d.names = {d.name};
    return;
  }
  if (syn.isTrino && d.object == ObjectKind::MaterializedView) {
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::MaterializedView));
    if (d.temporary || d.name.size() > 3)
      fail("Trino DROP MATERIALIZED VIEW requires a single catalog.schema.view name");
    if (at("CASCADE") || at("RESTRICT")) fail("Trino DROP MATERIALIZED VIEW has no drop behavior clause");
    d.names = {d.name};
    return;
  }
  if (syn.supportsPostgresDropDatabase && d.object == ObjectKind::Database) {
    postgresDropDatabase(d);
    return;
  }
  if ((g.sqlite &&
       (d.object == ObjectKind::Schema || d.object == ObjectKind::Database ||
        d.object == ObjectKind::Sequence)) ||
      (g.oracle && d.object == ObjectKind::Schema) ||
      (g.mysql && d.object == ObjectKind::Sequence &&
       !syn.isMariaDb && !syn.isOceanBase))
    fail("object kind is unavailable for DROP in this dialect");
  if (d.object == ObjectKind::TableGroup) { if (d.temporary) fail("DROP TEMPORARY requires TABLE"); setDdlName(d, context_.dialect, referencedName(NameCompletionKind::OceanBaseTableGroup)); if (d.name.size() != 1) fail("TABLEGROUP names are unqualified"); d.names = {d.name}; return; }
  if (g.oracle && context_.options.extension == SqlExtension::None && d.object == ObjectKind::Index) { setDdlName(d, context_.dialect, referencedName(NameCompletionKind::OracleIndexName)); d.names = {d.name}; oracleIndexDdl(d, OracleIndexOperation::Drop); return; }
  QualifiedName firstName;
  do {
    syntaxNode();
    const bool postgresSchema = syn.isCorePostgres && d.object == ObjectKind::Schema;
    const auto target = referencedName(postgresSchema ? NameCompletionKind::Schema : ddlNameCompletionKind(d.object));
    if (firstName.empty()) firstName = target;
    d.names.push_back(canon(target));
    if (postgresSchema && d.names.back().size() != 1) fail("PostgreSQL schema names are unqualified");
    if (d.postgresForeignTable && d.names.back().size() > 2)
      fail("a foreign table allows at most one schema qualifier");
    if ((g.oracle || g.sqlite) && at(","))
      fail("multiple DROP targets are unavailable in this dialect");
    if (d.postgresIndexConcurrently && at(","))
      fail("DROP INDEX CONCURRENTLY accepts one index", DiagnosticCode::InvalidQueryShape);
  } while (eat(","));
  setDdlName(d, context_.dialect, firstName);
  if (d.object == ObjectKind::View && (context_.options.extension == SqlExtension::SpannerPostgres ||
                                        context_.options.extension == SqlExtension::Spanner)) {
    if (d.names.size() != 1 || d.name.size() > 2)
      fail("Spanner DROP VIEW requires a single view with at most one schema qualifier");
    if (at("CASCADE")) fail("Spanner DROP VIEW does not support CASCADE");
    if (context_.options.extension == SqlExtension::SpannerPostgres && eat("RESTRICT"))
      d.dropBehavior = DropBehavior::Restrict;
    else if (at("RESTRICT")) fail("Spanner GoogleSQL DROP VIEW does not accept a drop mode");
    return;
  }

  if (g.oracle && context_.options.extension == SqlExtension::None && d.object == ObjectKind::MaterializedView) {
    offerOracleViewKeywords({"PRESERVE TABLE"});
    if (eat("PRESERVE")) {
      auto view = std::make_shared<ModelOracleView>();
      view->origin.begin = previous().range.begin;
      offerOracleViewKeywords({"TABLE"});
      expect("TABLE");
      view->action = OracleViewAction::PreserveTable;
      view->origin.end = previous().range.end;
      d.oracleView = std::move(view);
      return;
    }
  }
  if (g.h2 && d.object == ObjectKind::Schema && (d.names.size() != 1 || d.name.size() != 1))
    fail("H2 DROP SCHEMA requires one unqualified schema name");
  if (g.sqlserver && d.object==ObjectKind::Sequence)
    for (const auto &name:d.names) if (name.size()>2)
      fail("SQL Server sequence names permit at most a schema qualifier");
  if (syn.isMariaDb && d.object == ObjectKind::Sequence) {
    if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
      fail("sequences require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    for (const auto &name : d.names)
      if (name.size() > 2) fail("MariaDB sequence names accept at most one database qualifier");
  }
  if (d.temporary && d.object != ObjectKind::Table && !(syn.isMariaDb && d.object == ObjectKind::Sequence))
    fail("DROP TEMPORARY requires TABLE");
  if (d.object == ObjectKind::Index && (g.mysql || g.sqlserver)) {
    if (d.names.size() != 1)
      fail("multiple DROP INDEX targets require separate ON clauses",
           DiagnosticCode::UnsupportedSyntax);
    if (context_.options.extension == SqlExtension::StarRocks &&
        (d.names.front().size() != 1 || d.ifExists))
      fail("StarRocks expects DROP INDEX index_name ON table_name");
    if (isDorisGrammar(context_.options.extension)) {
      if (d.name.size() != 1) fail("Doris 索引名称不能带库名前缀");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
    }
    expect("ON");
    setDdlIndexedTable(d, context_.dialect, referencedName(NameCompletionKind::Table));
    if (syn.isNativeMySql || syn.isMariaDb) {
      if (d.names.front().size() != 1 || (syn.isNativeMySql && d.ifExists) || d.indexedTable.size() > 2)
        fail("MySQL 删除索引需要 DROP INDEX 索引名 ON [库名.]表名");
      mysqlIndexDirectives(d);
      if (at("CASCADE") || at("RESTRICT")) fail("MySQL DROP INDEX 不支持 CASCADE 或 RESTRICT");
    }
    if (isDorisGrammar(context_.options.extension) &&
        (d.indexedTable.size() > 3 || at("CASCADE") || at("RESTRICT")))
      fail("Doris 删除索引需要 ON [catalog.][database.]table_name");
  }
  if (eat("CASCADE")) {
    if (d.postgresIndexConcurrently)
      fail("DROP INDEX CONCURRENTLY does not accept CASCADE", DiagnosticCode::InvalidQueryShape);
    if (g.oracle) {
      if (!eat("CONSTRAINTS")) expect("CONSTRAINT");
      d.dropBehavior = DropBehavior::CascadeConstraints;
    } else
      d.dropBehavior = DropBehavior::Cascade;
  } else if (eat("RESTRICT"))
    d.dropBehavior = DropBehavior::Restrict;
  if (eat("PURGE")) {
    if ((!g.oracle && !lexerDialectTraits(context_.dialect).isSparkSql) || d.object != ObjectKind::Table)
      fail("PURGE is Oracle DROP TABLE-specific");
    d.purge = true;
  }
}
void Parser::truncateDdl(ModelDdl &d) {
  const auto g = ddlGrammar();
  if (g.sqlite) fail("SQLite has no TRUNCATE statement", DiagnosticCode::UnsupportedSyntax);
  if (g.sqlserver) expect("TABLE"); else eat("TABLE");
  d.object = ObjectKind::Table;
  QualifiedName firstName;
  do {
    syntaxNode();
    BasicTruncateTarget<std::vector<std::string>> target;
    if (eat("ONLY")) { if (!g.postgres) fail("ONLY is PostgreSQL-specific"); target.only = true; }
    const auto tName = referencedName(NameCompletionKind::Table);
    if (firstName.empty()) firstName = tName;
    target.name = canon(tName);
    if (eat("*")) { if (!g.postgres || target.only) fail("inheritance * requires a non-ONLY PostgreSQL target"); target.descendants = true; }
    d.names.push_back(target.name);
    d.truncateTargets.push_back(std::move(target));
    if (!g.postgres && at(",")) fail("multiple TRUNCATE targets are PostgreSQL-specific");
  } while (eat(","));
  d.truncateOnly = d.truncateTargets.front().only;
  d.truncateDescendants = d.truncateTargets.front().descendants;
  setDdlName(d, context_.dialect, firstName);
  if (g.postgres) {
    if (eat("RESTART")) {
      expect("IDENTITY");
      d.restartIdentity = true;
    } else if (eat("CONTINUE")) {
      expect("IDENTITY");
      d.restartIdentity = false;
    }
    if (eat("CASCADE"))
      d.dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT"))
      d.dropBehavior = DropBehavior::Restrict;
  }
  if (dialectParserTraits(context_.dialect).hasMariaDbParserRules) { if (eat("NOWAIT")) {} else if (eat("WAIT") && current().kind == TokenKind::Number) { take(); } }
  if (g.oracle || context_.options.extension == SqlExtension::MariaDbOracle) {
    if (eat("REUSE")) {
      expect("STORAGE");
      d.reuseStorage = true;
    } else if (eat("DROP")) {
      expect("STORAGE");
      d.reuseStorage = false;
    }
  }
}
void Parser::renameDdl(ModelDdl &d) {
  const auto g = ddlGrammar();
  if (!g.mysql && !g.oracle)
    fail("this dialect uses ALTER ... RENAME or sp_rename",
         DiagnosticCode::UnsupportedSyntax);
  if (g.mysql && !eat("TABLES"))
    expect("TABLE");
  d.object = ObjectKind::Table;
  do {
    syntaxNode();
    auto oldName = referencedName(NameCompletionKind::Relation);
    expect("TO");
    auto newName = qualifiedName();
    if (d.renames.empty()) setDdlName(d, context_.dialect, oldName);
    d.renames.push_back({canon(oldName), canon(newName)});
    if (!g.mysql && at(","))
      fail("Oracle RENAME only accepts one object");
  } while (eat(","));
}
ModelStatement Parser::ddl() {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  syntaxNode();
  const auto grammar=ddlGrammar();
  if (syn.isNativeMySql &&
      (at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TABLESPACE", 1) || (at("UNDO", 1) && at("TABLESPACE", 2))))
    return mySqlInnoDbTablespace();
  if (syn.isNativeSqlServer &&
      (at("CREATE") || at("ALTER") || at("DROP")) && at("PARTITION", 1))
    return sqlServerPartitionDdl();
  if(grammar.oracle) {
    if (at("ALTER") && (at("FUNCTION", 1) || at("PROCEDURE", 1) || at("PACKAGE", 1) ||
        (at("TRIGGER", 1) && (context_.options.extension == SqlExtension::None ||
                              context_.options.extension == SqlExtension::Dameng))))
      return oracleRoutineAlter();
    if(at("DROP") && at("PACKAGE",1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return packageStatement(); }
    if(at("CREATE")) {
      std::size_t next=1;
      if(at("OR",next) && at("REPLACE",next+1))next+=2;
      if(at("EDITIONABLE",next) || at("NONEDITIONABLE",next))++next;
      if(at("PACKAGE",next)) { CstSpanGuard pkgGuard(*this, at("BODY", next + 1) ? cst::SyntaxKind::PackageBody : cst::SyntaxKind::PackageSpec, current().range.begin); return packageStatement(); }
    }
  }
  if (syn.isPostgres) {
    if (at("DROP") && at("TRIGGER", 1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return triggerStatement(); }
    if (at("CREATE")) {
      std::size_t next = at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
      if (at("CONSTRAINT", next)) ++next;
      if (at("TRIGGER", next)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
    }
  }
  if(grammar.mysql) {
    if(at("DROP") && at("TRIGGER",1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return triggerStatement(); }
    if(at("CREATE") && at("TRIGGER",1)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
    if(at("CREATE") && at("DEFINER",1))for(std::size_t look=4;look<=9;++look)
      if(at("TRIGGER",look)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
  }
  if (grammar.sqlite && ((at("DROP") && at("TRIGGER", 1)) ||
      (at("CREATE") && (at("TRIGGER", 1) ||
       ((at("TEMP", 1) || at("TEMPORARY", 1)) && at("TRIGGER", 2)))))) {
    CstSpanGuard trigGuard(*this, at("DROP") ? cst::SyntaxKind::DropClause : cst::SyntaxKind::TriggerClause, current().range.begin);
    return triggerStatement();
  }
  ModelStatement s;
  ModelDdl d;
  if (eat("CREATE")) { s.kind = StatementKind::Create; createDdl(s, d); }
  else if (eat("ALTER")) { CstSpanGuard alterGuard(*this, cst::SyntaxKind::AlterClause, previous().range.begin); s.kind = StatementKind::Alter; alterDdl(s, d); }
  else if (eat("DROP")) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, previous().range.begin); s.kind = StatementKind::Drop; dropDdl(d); }
  else if (eat("TRUNCATE")) { CstSpanGuard truncGuard(*this, cst::SyntaxKind::TruncateClause, previous().range.begin); s.kind = StatementKind::Truncate; truncateDdl(d); }
  else if (eat("RENAME")) { CstSpanGuard renameGuard(*this, cst::SyntaxKind::RenameStatement, previous().range.begin); s.kind = StatementKind::Rename; renameDdl(d); }
  else {
    CstSpanGuard commentGuard(*this, cst::SyntaxKind::CommentStatement, current().range.begin);
    expect("COMMENT");
    if (!ddlGrammar().oracle && !ddlGrammar().postgres)
      fail("COMMENT ON is unavailable in this dialect");
    s.kind = StatementKind::Comment;
    expect("ON");
    if (eat("COLUMN")) {
      d.object = ObjectKind::Column;
      auto qualified = referencedName(NameCompletionKind::Relation);
      const auto completing = nameCompletionProbe_ && qualified.back().range.begin == nameCompletionProbe_->offset;
      if (qualified.size() < 2)
        fail("COMMENT ON COLUMN requires a relation and column");
      d.commentColumn = canon(qualified.back()); d.parseOrigins.ensure().commentColumn = qualified.back().range;
      qualified.pop_back();
      if (completing) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        nameCompletionProbe_->columnTable = canon(qualified);
      }
      setDdlName(d, context_.dialect, qualified);
    } else if (ddlGrammar().postgres && (at("FUNCTION") || at("PROCEDURE") || at("ROUTINE"))) {
      d.object = *routineDdlObject();
      const auto rName = referencedName(ddlNameCompletionKind(d.object)); setDdlName(d, context_.dialect, rName);
      if (d.name.size() > 3) fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      d.routineIdentities.push_back(toModelRoutineId(context_.dialect, routineIdentity(rName, d.object)));
    } else {
      d.object = objectKind();
      setDdlName(d, context_.dialect, referencedName(ddlNameCompletionKind(d.object)));
    }
    commentDialectTarget(d);
    expect("IS");
    if (current().kind != TokenKind::String && !at("NULL"))
      fail("COMMENT requires a literal string or NULL");
    d.commentValue = primary();
  }
  if (s.kind != StatementKind::DialectAdminDdl) s.ddl = std::move(d);
  return s;
}
} // namespace quesail::sql::compiler
