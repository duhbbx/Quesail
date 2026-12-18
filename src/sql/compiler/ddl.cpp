#include "doris_columns.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_syntax.hpp"
#include "tidb_index.hpp"
#include <limits>
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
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
  if (eat("TABLE") || (context_.dialect == Dialect::Tdengine && eat("STABLE")))
    return ObjectKind::Table;
  if (eat("VIEW"))
    return ObjectKind::View;
  if (eat("MATERIALIZED")) {
    expect("VIEW");
    if (!ddlGrammar().postgres && !ddlGrammar().oracle &&
        !hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::TrinoMaterializedViews))
      fail("materialized views are unavailable in this dialect",DiagnosticCode::UnsupportedSyntax);
    return ObjectKind::MaterializedView;
  }
  if (eat("INDEX"))
    return ObjectKind::Index;
  if (eat("SCHEMA"))
    return ObjectKind::Schema;
  if (eat("DATABASE"))
    return ObjectKind::Database;
  if (eat("SEQUENCE"))
    return ObjectKind::Sequence;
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
void Parser::ifNotExists(DdlSyntax &d) {
  const bool oracleGuard = ddlGrammar().oracle && !d.orReplace && oracleExistenceGuardObject(d.object) &&
      featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard) == FeatureStatus::Available;
  const bool offerGuard = oracleGuard ||
      (isDorisGrammar(context_.options.extension) && d.object == ObjectKind::Index);
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"IF NOT EXISTS"};
  if (!at("IF"))
    return;
  const bool xuguTableGuard = context_.options.extension == SqlExtension::XuguDb && d.object == ObjectKind::Table;
  const bool damengIndexGuard = context_.options.extension == SqlExtension::Dameng && d.object == ObjectKind::Index;
  if (ddlGrammar().oracle && !xuguTableGuard && !damengIndexGuard) requireOracleExistenceGuard(d.object);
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
void Parser::ifExists(DdlSyntax &d) {
  const bool oracleGuard = ddlGrammar().oracle && oracleExistenceGuardObject(d.object) &&
      featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard) == FeatureStatus::Available;
  const bool offerGuard = oracleGuard ||
      (isOlapExtension(context_.options.extension) && d.object == ObjectKind::MaterializedView) ||
      (isDorisGrammar(context_.options.extension) && d.object == ObjectKind::Index);
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"IF EXISTS"};
  if (!at("IF"))
    return;
  if (ddlGrammar().oracle) requireOracleExistenceGuard(d.object);
  take();
  if (offerGuard && completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
  expect("EXISTS");
  d.ifExists = true;
}
void Parser::columnList(std::vector<NamePart> &columns, bool declareAliases) {
  expect("(");
  do {
    syntaxNode();
    columns.push_back(declareAliases ? declaredAlias() : namePart());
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
      temporal = take().range;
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
      temporal = SourceRange{begin, previous().range.end};
    }
    if (temporal) break;
  } while (eat(","));
  expect(")");
}
bool Parser::wrappedArrayType(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "ARRAY") return false;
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
  return true;
}
BasicTypeSpec<QualifiedName> Parser::typeSpec(bool literalName) {
  syntaxNode();
  // Record the type position before parsing its arguments. An unfinished
  // CONVERT can fail at the comma while the target type is still known.
  if (context_.dialect == Dialect::SQLServer && completionNameAhead())
    nameCompletionProbe_->typeName = true;
  BasicTypeSpec<QualifiedName> type;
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
    type.name.push_back(namePart(true));
    while (eat(".")) {
      if (!qualifiedType) fail("this PostgreSQL system type keyword cannot qualify a type name");
      if (type.name.size()>=4) fail("at most four type name components are supported",DiagnosticCode::UnsupportedSyntax);
      type.name.push_back(namePart(true));
    }
  } else if (at("TIME") || (ddlGrammar().h2 && at("IDENTITY")) || (ddlGrammar().mysql && at("SET")) ||
             (context_.dialect == Dialect::Cubrid && (at("SET") || at("SEQUENCE"))) || (ddlGrammar().sqlserver && at("DOUBLE")) ||
             (context_.dialect == Dialect::Trino && at("ROW") && at("(", 1)) ||
             (context_.dialect == Dialect::Flink && at("ROW") && at("<", 1)) ||
             (isOlapExtension(context_.options.extension) && at("<", 1) &&
              (at("ARRAY") || at("MAP") || at("STRUCT"))) ||
             (context_.dialect == Dialect::Cassandra && at("SET") && at("<", 1))) {
    auto token = take();
    type.name.push_back({context_.ast.intern(token.value), false, token.range});
  } else
    type.name = qualifiedName();
  auto base = asciiUpper(context_.ast.identifier(type.name.back().identifier));
  const bool mysqlChoices = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
      type.name.size() == 1 && !type.name.front().quoted && (base == "ENUM" || base == "SET");
  if (ddlGrammar().sqlserver && base=="DOUBLE") {
    expect("PRECISION");type.modifiers.push_back("PRECISION");
  } else if ((base == "DOUBLE" && eat("PRECISION")) ||
      ((base == "CHARACTER" || base == "CHAR" || base == "BIT" ||
        (base == "BINARY" && context_.options.extension == SqlExtension::Redshift)) &&
       eat("VARYING")))
    type.modifiers.push_back(asciiUpper(previous().value));
  if (ddlGrammar().h2 && base == "LONG" && eat("RAW")) type.modifiers.push_back("RAW");
  if (mysqlChoices) {
    expect("(");
    do {
      syntaxNode();
      const auto &token = current();
      if (token.kind != TokenKind::String) fail("MySQL ENUM and SET members must be string literals");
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
  } else if(base=="INTERVAL" && type.name.size()==1 && !type.name[0].quoted)intervalTypeTail(type);
  else if ((at("(") || at("<") || (context_.dialect == Dialect::GoogleSql && at("<>"))) &&
           specializedTypeArguments(type)) {
    base = asciiUpper(context_.ast.identifier(type.name.back().identifier));
  } else if (at("(")) {
    expect("(");
    do {
      std::string sign;
      if(eat("-")) sign="-"; else if(eat("+")) sign="+";
      if(!sign.empty() && current().kind!=TokenKind::Number)fail("type argument sign requires a number");
      if (current().kind != TokenKind::Number &&
          current().kind != TokenKind::String && !at("MAX") && !at("*"))
        fail("expected type length, precision, MAX or enum literal");
      syntaxNode();
      auto token = take();
      type.arguments.push_back({token.kind, sign+token.value});
      if ((ddlGrammar().oracle || context_.options.extension == SqlExtension::H2Oracle) && (at("CHAR") || at("BYTE")))
        type.lengthSemantics = asciiUpper(take().value);
    } while (eat(","));
    expect(")");
  }
  const bool damengDateTime = context_.options.extension == SqlExtension::Dameng && base == "DATETIME" &&
      type.name.size() == 1 && !type.name.front().quoted;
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
    if (context_.dialect == Dialect::Trino && modifier != "WITH")
      fail("Trino time zone types use WITH TIME ZONE");
    if (context_.dialect == Dialect::Firebird && modifier != "WITH" && modifier != "WITHOUT")
      fail("Firebird time zone types use WITH or WITHOUT TIME ZONE");
    if (context_.dialect == Dialect::HsqlDb && modifier != "WITH" && modifier != "WITHOUT")
      fail("HyperSQL time zone types use WITH or WITHOUT TIME ZONE");
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !ddlGrammar().h2 &&
        context_.dialect != Dialect::Trino && context_.dialect != Dialect::Firebird &&
        context_.dialect != Dialect::HsqlDb)
      fail("time zone type modifier is unavailable in this dialect",
           DiagnosticCode::UnsupportedSyntax);
  }
  if (mysqlChoices && (at("UNSIGNED") || at("ZEROFILL")))
    fail("MySQL ENUM and SET do not accept numeric type modifiers");
  for (auto word : {"UNSIGNED", "ZEROFILL"})
    if (eat(word)) {
      if (!ddlGrammar().mysql && !(context_.dialect == Dialect::CnosDb && std::string_view(word) == "UNSIGNED") &&
          !allowsNumericTypeModifier(type, word))
        fail("numeric type modifier is unavailable in this dialect");
      type.modifiers.push_back(word);
    }
  if (context_.dialect == Dialect::Firebird && eat("[")) {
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
  const bool nativePg = context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None;
  const bool arrayKeyword = nativePg && eat("ARRAY");
  while (context_.dialect != Dialect::GoogleSql && eat("[")) {
    if (!ddlGrammar().postgres)
      fail("array types are PostgreSQL-specific in this frontend");
    if (arrayKeyword && type.arrayDimensions)
      fail("ARRAY accepts only one explicit bound");
    if (nativePg && (arrayKeyword || !at("]"))) {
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
  applyDialectTypeRules(type);
  return type;
}
std::optional<BasicMySqlSpecialIndex<NamePart>> Parser::mysqlSpecialIndex() {
  if (!at("FULLTEXT") && !at("SPATIAL")) return {};
  if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlSpecialIndex))
    fail("FULLTEXT or SPATIAL index syntax requires a verified MySQL-family profile", DiagnosticCode::UnsupportedSyntax);
  const auto kind = at("FULLTEXT") ? MySqlIndexKind::FullText : MySqlIndexKind::Spatial;
  return BasicMySqlSpecialIndex<NamePart>{kind, {}, take().range};
}
void Parser::mysqlSpecialIndexOptions(BasicMySqlSpecialIndex<NamePart> &index) {
  if (index.kind == MySqlIndexKind::FullText && completionNameAhead())
    nameCompletionProbe_->keywords.emplace_back("WITH PARSER");
  if (!at("WITH")) return;
  if (index.kind != MySqlIndexKind::FullText)
    fail("WITH PARSER requires a FULLTEXT index", DiagnosticCode::InvalidQueryShape);
  take();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARSER"};
  expect("PARSER");
  index.parser = namePart();
}
IndexElement Parser::defaultMysqlIndexKey(const DdlSyntax &owner, bool special, bool alter, bool alreadyMultiValued) {
  IndexElement key;
  const auto begin = current().range.begin;
  const bool suggestArray = nameCompletionProbe_ && !special && !alreadyMultiValued &&
      !context_.names.localScope && !context_.names.mySqlTriggerRows &&
      context_.names.environment == SemanticEnvironment::Sql &&
      featureStatus(context_.dialect, context_.options, SqlFeature::MySqlMultiValuedIndex) == FeatureStatus::Available;
  if (suggestArray && nameCompletionProbe_->offset == begin)
    nameCompletionProbe_->mysqlArraySlot = NameCompletionProbe::ArrayKeySlot::Key;
  if (at("(")) {
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlExpressionIndex);
    if (special || status != FeatureStatus::Available)
      fail(status == FeatureStatus::RequiresNewerVersion
               ? "functional index keys require MySQL 8.0.13 or later"
               : "expression keys are unavailable for this index type or dialect",
           status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                         : DiagnosticCode::UnsupportedSyntax);
    take();
    struct RestoreOwner {
      const DdlSyntax *&slot;
      const DdlSyntax *previous;
      bool &defining;
      bool previousDefining;
      MySqlIndexCastSite *&cast;
      MySqlIndexCastSite *previousCast;
      ~RestoreOwner() { slot = previous; defining = previousDefining; cast = previousCast; }
    } restore{mysqlExpressionIndex_, mysqlExpressionIndex_, mysqlIndexDefiningTable_, mysqlIndexDefiningTable_,
              mysqlIndexCast_, mysqlIndexCast_};
    mysqlExpressionIndex_ = &owner;
    mysqlIndexDefiningTable_ = !alter && owner.object == ObjectKind::Table &&
        context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None;
    // Only a root CAST may introduce ARRAY. Skip transparent grouping but
    // reject a CAST that turned out to be the left operand of another node.
    std::size_t depth = 0;
    while (at("(", depth)) {
      if (++depth > context_.options.limits.nesting)
        fail("函数索引表达式嵌套过深", DiagnosticCode::ResourceLimit);
    }
    MySqlIndexCastSite cast{tokens_[std::min(cursor_ + depth, tokens_.size() - 1)].range.begin, key, alreadyMultiValued};
    if (suggestArray && nameCompletionProbe_->offset == cast.begin)
      nameCompletionProbe_->mysqlArraySlot = NameCompletionProbe::ArrayKeySlot::Expression;
    mysqlIndexCast_ = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
        at("CAST", depth) ? &cast : nullptr;
    key.expression = expression();
    requireScalar(key.expression);
    if (key.mysqlArray) {
      const auto &root = context_.ast.expression(key.expression);
      if (root.range.begin != cast.begin || (root.kind != ExprKind::Cast &&
          !(root.kind == ExprKind::Convert && root.value == "CAST CHARACTER SET"))) {
        context_.report(DiagnosticCode::InvalidQueryShape, key.mysqlArray->keyword,
                        "多值索引的 CAST 必须是整个键表达式");
        throw ParseFailure{};
      }
    }
    expect(")");
    key.mysqlExpressionKey = true;
  } else {
    if (alter && !special && completionNameAhead()) {
      noteTableColumn(owner.name);
      nameCompletionProbe_->kind = NameCompletionKind::MySqlIndexColumn;
    }
    const auto column = namePart();
    key.expression = node({ExprKind::Name, column.range, "", {column}, {}});
    if (eat("(")) {
      const auto location = current().range;
      const auto length = ddlUnsignedInteger();
      if (!length || length > UINT32_MAX) {
        context_.report(DiagnosticCode::InvalidQueryShape, location, "index prefix length requires a positive integer");
        throw ParseFailure{};
      }
      key.prefixLength = node({ExprKind::Number, location, std::to_string(length), {}, {}});
      expect(")");
    }
  }
  if (context_.dialect == Dialect::MySQL && special && (at("ASC") || at("DESC")))
    fail("FULLTEXT and SPATIAL index keys cannot specify ordering", DiagnosticCode::InvalidQueryShape);
  if (!special && !alreadyMultiValued && !key.mysqlArray && context_.dialect == Dialect::MySQL &&
      context_.options.extension == SqlExtension::None && completionNameAhead() && !at("ASC", 1) && !at("DESC", 1)) {
    nameCompletionProbe_->keywords = {"ASC", "DESC"};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  key.descending = eat("DESC");
  const bool asc = !key.descending && eat("ASC");
  if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None) {
    key.mysqlExplicitAsc = asc;
    key.mysqlKeyRange = {begin, previous().range.end};
  }
  return key;
}
std::optional<MySqlIndexVisibility> Parser::mysqlIndexVisibility(bool required, bool suggest) {
  const bool maria = context_.dialect == Dialect::MariaDB;
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlIndexVisibility);
  if (suggest && status == FeatureStatus::Available && completionNameAhead())
    nameCompletionProbe_->keywords = maria ? std::vector<std::string>{"IGNORED", "NOT IGNORED"}
                                           : std::vector<std::string>{"VISIBLE", "INVISIBLE"};
  const bool written = at("VISIBLE") || at("INVISIBLE") || at("IGNORED") ||
      (at("NOT") && (required || at("IGNORED", 1)));
  if (!written && !required) return {};
  if (status != FeatureStatus::Available)
    fail(maria ? "ignored indexes require MariaDB 10.6 or later" :
                 "index visibility requires MySQL 8.0 or a supporting compatibility profile",
         status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                       : DiagnosticCode::UnsupportedSyntax);
  const auto start = current().range.begin;
  bool visible;
  if (maria) {
    visible = eat("NOT");
    if (visible && completionNameAhead()) nameCompletionProbe_->keywords = {"IGNORED"};
    expect("IGNORED");
  } else {
    visible = eat("VISIBLE");
    if (!visible) expect("INVISIBLE");
  }
  return MySqlIndexVisibility{visible, {start, previous().range.end}};
}
ExprId Parser::tiDbIndexPredicate(const DdlSyntax &owner) {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::TiDbPartialIndex);
  if (status != FeatureStatus::Available)
    fail("partial indexes require TiDB 8.5.7 or later",
         status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                       : DiagnosticCode::UnsupportedSyntax);
  take();
  const auto begin = current().range.begin;
  const auto operand = [&](bool offerColumn) {
    if (at("(")) fail("TiDB partial index predicates require unparenthesized operands");
    struct Restore {
      const DdlSyntax *&slot;
      const DdlSyntax *previous;
      ~Restore() { slot = previous; }
    } restore{tiDbPartialIndex_, tiDbPartialIndex_};
    tiDbPartialIndex_ = offerColumn ? &owner : nullptr;
    return primary();
  };
  const auto offer = [&](std::vector<std::string> choices) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = std::move(choices);
      nameCompletionProbe_->keywordPunctuation = true;
    }
  };
  const auto first = operand(true);
  const bool isColumn = context_.ast.expression(first).kind == ExprKind::Name;
  Expr value;
  if (isColumn)
    offer({"=", "<>", "<", "<=", ">", ">=", "IS NULL", "IS NOT NULL"});
  if (eat("IS")) {
    offer({"NULL", "NOT NULL"});
    const bool negated = eat("NOT");
    if (negated) offer({"NULL"});
    expect("NULL");
    value = {ExprKind::IsNull, {begin, previous().range.end}, negated ? "IS NOT NULL" : "IS NULL", {}, {first}};
  } else {
    if (current().kind != TokenKind::Symbol || !tiDbIndexComparison(current().value))
      fail("TiDB partial indexes require a comparison or IS [NOT] NULL");
    const auto comparison = take().value;
    const auto second = operand(!isColumn);
    value = {ExprKind::Binary, {begin, previous().range.end}, comparison, {}, {first, second}};
  }
  const auto predicate = node(std::move(value));
  if (!tiDbIndexPredicateParts(predicate, [&](ExprId id) -> const Expr & { return context_.ast.expression(id); }))
    fail("TiDB partial indexes compare one table column with a non-NULL literal", DiagnosticCode::InvalidQueryShape);
  if (at("AND") || at("OR") || at("IN") || at("BETWEEN"))
    fail("TiDB 8.5.7 supports a single comparison or NULL test as an index predicate", DiagnosticCode::UnsupportedSyntax);
  return predicate;
}
void Parser::tableIndexMethod(BasicTableIndex<NamePart> &index) {
  if (index.mysqlSpecialIndex)
    fail("USING is unavailable on FULLTEXT and SPATIAL indexes", DiagnosticCode::UnsupportedSyntax);
  if (index.method != TableIndexMethod::Default && context_.dialect != Dialect::TiDB)
    fail("duplicate index method", DiagnosticCode::InvalidQueryShape);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BTREE", "HASH"};
  if (eat("BTREE")) index.method = TableIndexMethod::Btree;
  else {
    expect("HASH");
    index.method = TableIndexMethod::Hash;
  }
}
// A plain UNIQUE (a, b) is still a column constraint. Only dispatch
// to the index grammar when the header or a key part requires it. This
// lookahead never parses an expression or scans past a simple column list.
bool Parser::mysqlUniqueIndexAhead(std::size_t i) const {
  if (context_.dialect != Dialect::MySQL || context_.options.extension != SqlExtension::None) return false;
  if (at("CONSTRAINT", i)) {
    ++i;
    if (!at("UNIQUE", i) && unreservedNameAhead(i)) ++i;
  }
  if (!at("UNIQUE", i)) return false;
  ++i;
  if (at("INDEX", i) || at("KEY", i) || at("USING", i) || unreservedNameAhead(i)) return true;
  if (!at("(", i)) return false;
  for (++i; i < tokens_.size() - cursor_; ++i) {
    if (at("(", i)) return true;
    if (!unreservedNameAhead(i)) return false;
    ++i;
    if (at("(", i) || at("ASC", i) || at("DESC", i)) return true;
    if (at(")", i))
      return at("USING", i + 1) || at("COMMENT", i + 1) || at("VISIBLE", i + 1) || at("INVISIBLE", i + 1);
    if (!at(",", i)) return false;
  }
  return false;
}

void Parser::mysqlKeyOptions(BasicTableIndex<NamePart> &index) {
  for (;;) {
    if (eat("USING")) {
      tableIndexMethod(index);
    } else if (eat("COMMENT")) {
      if (index.comment) fail("索引注释不能重复", DiagnosticCode::InvalidQueryShape);
      if (current().kind != TokenKind::String) fail("索引注释需要字符串");
      index.comment = take().value;
    } else {
      const auto visibility = mysqlIndexVisibility(false, !index.visibility);
      if (!visibility) break;
      if (index.visibility) fail("索引可见性不能重复", DiagnosticCode::InvalidQueryShape);
      index.visibility = visibility;
    }
  }
  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    if (index.method == TableIndexMethod::Default) words.emplace_back("USING");
    if (!index.comment) words.emplace_back("COMMENT");
  }
}

void Parser::tiDbIndexOptions(const DdlSyntax &owner, BasicTableIndex<NamePart> &index) {
  while (true) {
    if (eat("USING")) {
      tableIndexMethod(index);
    } else if (eat("COMMENT")) {
      if (current().kind != TokenKind::String) fail("index COMMENT requires a string literal");
      index.comment = take().value;
    } else if (at("WHERE")) {
      if (index.predicate) fail("duplicate partial index predicate", DiagnosticCode::InvalidQueryShape);
      index.predicate = tiDbIndexPredicate(owner);
    } else {
      const auto visibility = mysqlIndexVisibility(false, !index.visibility);
      if (!visibility) break;
      index.visibility = visibility;
    }
  }
  if (completionNameAhead()) {
    auto &choices = nameCompletionProbe_->keywords;
    if (index.method == TableIndexMethod::Default) choices.emplace_back("USING");
    if (!index.comment) choices.emplace_back("COMMENT");
    if (!index.predicate &&
        featureStatus(context_.dialect, context_.options, SqlFeature::TiDbPartialIndex) == FeatureStatus::Available)
      choices.emplace_back("WHERE");
  }
}
BasicTableIndex<NamePart> Parser::tableIndex(const DdlSyntax &owner, bool *ifNotExists) {
  syntaxNode();
  BasicTableIndex<NamePart> index;
  index.origin.begin=current().range.begin;
  const bool native = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None;
  if (native && eat("CONSTRAINT")) {
    index.mysqlConstraint = true;
    if (!at("UNIQUE")) index.mysqlConstraintName = namePart();
    if (!at("UNIQUE")) fail("此索引约束需要 UNIQUE");
  }
  index.unique = eat("UNIQUE");
  if (!index.unique) index.mysqlSpecialIndex = mysqlSpecialIndex();
  if (!eat("KEY")) {
    if (index.mysqlSpecialIndex || (native && index.unique)) eat("INDEX");
    else expect("INDEX");
  }
  if (ifNotExists) {
    const auto offer = [&](const char *word) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {word};
    };
    const bool guard = mysqlAlterIndexGuard(context_.dialect, AlterKind::AddIndex, index.unique);
    if (guard) offer("IF NOT EXISTS");
    if (at("IF")) {
      if (!guard) fail("ADD INDEX IF NOT EXISTS is unavailable for this dialect and index kind",
                       DiagnosticCode::UnsupportedSyntax);
      take();
      offer("NOT EXISTS");
      expect("NOT");
      offer("EXISTS");
      expect("EXISTS");
      *ifNotExists = true;
    }
  }
  if (!at("USING") && nameToken()) index.name = namePart();
  else if (index.mysqlConstraintName) {
    // Explicit index names win over the optional constraint symbol.
    index.name = index.mysqlConstraintName;
    index.mysqlNameFromConstraint = true;
  }
  if (eat("USING")) tableIndexMethod(index);
  expect("(");
  bool hasArray = false;
  do {
    if (index.keys.size()>=context_.options.limits.columnsPerQuery)
      fail("table index key count exceeds the column limit",DiagnosticCode::ResourceLimit);
    index.keys.push_back(mysqlIndexKey(owner, index.mysqlSpecialIndex.has_value(), ifNotExists != nullptr, hasArray));
    hasArray = hasArray || bool(index.keys.back().mysqlArray);
  } while (eat(","));
  expect(")");
  if (context_.dialect == Dialect::TiDB) tiDbIndexOptions(owner, index);
  else if (native && !index.mysqlSpecialIndex) mysqlKeyOptions(index);
  else {
    if (eat("USING")) tableIndexMethod(index);
    if (index.mysqlSpecialIndex) mysqlSpecialIndexOptions(*index.mysqlSpecialIndex);
    index.visibility = mysqlIndexVisibility(false, !index.mysqlSpecialIndex);
  }
  if (ifNotExists && context_.dialect == Dialect::OceanBase && index.visibility && !index.visibility->visible) {
    context_.report(DiagnosticCode::UnsupportedSyntax, index.visibility->origin,
                    "OceanBase ADD INDEX ignores INVISIBLE; set it with ALTER INDEX after creation");
    throw ParseFailure{};
  }
  index.origin.end=previous().range.end;
  return index;
}
bool Parser::constraintStart() const {
  const bool damengCluster = context_.options.extension == SqlExtension::Dameng &&
      ((at("CLUSTER") && at("PRIMARY", 1)) ||
       (at("NOT") && at("CLUSTER", 1) && at("PRIMARY", 2)));
  return damengCluster || at("CONSTRAINT") || at("PRIMARY") || at("UNIQUE") || at("FOREIGN") ||
         at("CHECK") || at("REFERENCES");
}
void Parser::referenceTail(
    BasicConstraint<NamePart, QualifiedName> &constraint) {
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
  while (eat("ON")) {
    if (eat("DELETE")) {
      if (constraint.onDelete != ReferenceAction::None)
        fail("duplicate ON DELETE");
      constraint.onDelete = action();
      if (context_.options.extension == SqlExtension::AuroraDsql && at("(") &&
          (constraint.onDelete == ReferenceAction::SetNull || constraint.onDelete == ReferenceAction::SetDefault)) {
        auto options = std::make_shared<BasicAuroraDsqlConstraint<NamePart>>();
        columnList(options->deleteActionColumns);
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
BasicConstraint<NamePart, QualifiedName>
Parser::constraintSpec(std::optional<NamePart> column) {
  syntaxNode();
  BasicConstraint<NamePart, QualifiedName> constraint;
  BasicPgConstraintDetails<NamePart> postgres;
  const bool nativePostgres = ddlGrammar().postgres && usesCoreSqlGrammar(context_.options.extension);
  constraint.origin.begin = current().range.begin;
  if (eat("CONSTRAINT")) {
    const bool unnamedUnique = !column && context_.dialect == Dialect::MySQL &&
        context_.options.extension == SqlExtension::None && at("UNIQUE");
    if (!unnamedUnique && !(ddlGrammar().tidb && (at("PRIMARY") || at("UNIQUE") || at("FOREIGN") || at("CHECK"))))
      constraint.name = namePart();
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
    expect("(");
    constraint.check = expression();
    requireScalar(constraint.check);
    expect(")");
  } else if (eat("FOREIGN")) {
    expect("KEY");
    constraint.kind = ConstraintKind::ForeignKey;
  } else if (at("REFERENCES") && column)
    constraint.kind = ConstraintKind::ForeignKey;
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
  const bool hash = localKey && eat("HASH");
  if (hash && constraint.clustering != PrimaryKeyClustering::Nonclustered)
    fail("a SQL Server hash constraint requires NONCLUSTERED", DiagnosticCode::InvalidQueryShape);
  if (constraint.kind != ConstraintKind::Check) {
    if (column)
      constraint.columns.push_back(*column);
    else if (sqlServerKey) {
      expect("(");
      do {
        syntaxNode();
        constraint.columns.push_back(namePart());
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
      postgresKeyColumns(constraint.columns, foreign ? postgres.period : postgres.withoutOverlaps, foreign);
    } else
      columnList(constraint.columns);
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
    constraint.referencedTable = referencedName(NameCompletionKind::Table);
    if (at("(")) {
      if (nativePostgres && !column) postgresKeyColumns(constraint.referencedColumns, postgres.referencedPeriod, true);
      else columnList(constraint.referencedColumns);
    }
    if (!constraint.referencedColumns.empty() &&
        constraint.columns.size() != constraint.referencedColumns.size())
      fail("foreign key local/referenced column counts differ");
    if (nativePostgres && eat("MATCH")) {
      if (eat("FULL")) postgres.match = PgForeignKeyMatch::Full;
      else if (at("PARTIAL")) fail("PostgreSQL does not implement MATCH PARTIAL", DiagnosticCode::UnsupportedSyntax);
      else {
        expect("SIMPLE");
        postgres.match = PgForeignKeyMatch::Simple;
      }
    }
    referenceTail(constraint);
  }
  if (nativePostgres && !column && (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) &&
      eat("INCLUDE")) {
    if (!context_.options.postgresAtLeast(11))
      fail("constraint INCLUDE requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    columnList(postgres.includedColumns);
  }
  if (at("DEFERRABLE") || (at("NOT") && at("DEFERRABLE", 1))) {
    if (!ddlGrammar().postgres && !ddlGrammar().oracle && !ddlGrammar().sqlite)
      fail("deferrable constraints are unavailable in this dialect");
    const bool negated = eat("NOT");
    expect("DEFERRABLE");
    constraint.deferrable = !negated;
  }
  if (eat("INITIALLY")) {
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
  if (postgres.temporal() || postgres.nullsNotDistinct || !postgres.includedColumns.empty() ||
      postgres.match != PgForeignKeyMatch::Default)
    constraint.postgres = std::make_shared<const BasicPgConstraintDetails<NamePart>>(std::move(postgres));
  const bool mysqlCheck = context_.dialect == Dialect::MySQL &&
      context_.options.extension == SqlExtension::None && constraint.kind == ConstraintKind::Check;
  if (mysqlCheck) {
    if (context_.options.mySqlAtLeast(8, 0, 16) && completionNameAhead())
      nameCompletionProbe_->keywords = {"ENFORCED", "NOT ENFORCED"};
    if (at("ENFORCED") || (at("NOT") && at("ENFORCED", 1))) {
      if (!context_.options.mySqlAtLeast(8, 0, 16))
        fail("CHECK enforcement requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
      constraint.notEnforced = eat("NOT");
      expect("ENFORCED");
    }
  }
  customConstraintTail(constraint);
  constraint.origin.end = previous().range.end;
  return constraint;
}
ColumnVisibility Parser::columnVisibility() {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::InvisibleColumns);
  const bool mariaDb = context_.dialect == Dialect::MariaDB;
  if (status == FeatureStatus::Unavailable)
    fail("column visibility is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail(context_.dialect == Dialect::Oracle ? "invisible columns require Oracle 12c or later" :
         mariaDb ? "invisible columns require MariaDB 10.3 or later" : "invisible columns require MySQL 8.0.23 or later",
         DiagnosticCode::UnsupportedVersion);
  if (mariaDb && at("VISIBLE"))
    fail("MariaDB makes a column visible by omitting INVISIBLE from its definition");
  const auto &written = take();
  return {asciiUpper(written.value) == "VISIBLE", written.range};
}

BasicColumnSpec<NamePart, QualifiedName>
Parser::columnSpec(bool allowMissingType, bool postgresForeign) {
  syntaxNode();
  if (ddlGrammar().sqlserver && at("INDEX"))
    fail("SQL Server inline INDEX definitions require a dedicated index model",DiagnosticCode::UnsupportedSyntax);
  BasicColumnSpec<NamePart, QualifiedName> col;
  col.origin.begin = current().range.begin;
  col.name = namePart();
  if (ddlGrammar().sqlserver && eat("AS")) {
    col.generated = expression();
    col.stored = eat("PERSISTED");
    col.origin.end = previous().range.end;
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
  if (context_.dialect==Dialect::MySQL && context_.options.extension != SqlExtension::StarRocks &&
      col.type.name.size()==1 && !col.type.arrayDimensions &&
      !col.type.name.front().quoted && col.type.arguments.empty() &&
      asciiUpper(context_.ast.identifier(col.type.name.front().identifier))=="VARCHAR") {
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
        col.identityStart = expression();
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
      if (ddlGrammar().tidb && col.type.name.size() == 1 && !col.type.name.front().quoted) {
        const auto typeName = asciiUpper(context_.ast.identifier(col.type.name.front().identifier));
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
    } else if (at("NOT") && !constraintStart()) {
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
      col.defaultParenthesized = context_.dialect == Dialect::MySQL && eat("(");
      col.defaultValue = expression(0, false, !col.defaultParenthesized &&
                                   context_.dialect != Dialect::SQLServer);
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
      if (!ddlGrammar().mysql && !ddlGrammar().h2 && !damengIdentity)
        fail("AUTO_INCREMENT requires a dialect with automatic increment support");
      if (damengIdentity && (col.identity != IdentityKind::None || col.generated))
        fail("duplicate generated column or identity clause");
      col.identity = IdentityKind::AutoIncrement;
    } else if (eat("IDENTITY")) {
      if (!ddlGrammar().sqlserver && !damengIdentity &&
          !(ddlGrammar().h2 && supportsH2ModeFeature(context_.options.extension, H2ModeFeature::IdentityClause)))
        fail("IDENTITY keyword requires a dialect that supports positional identity");
      if (col.identity != IdentityKind::None || (damengIdentity && col.generated))
        fail("duplicate generated column or identity clause");
      col.identity = IdentityKind::Identity;
      identityOptions(true);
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
          mode = IdentityKind::GeneratedByDefault;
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
      } else {
        if (postgres && mode != IdentityKind::GeneratedAlways)
          fail("PostgreSQL generated expressions require GENERATED ALWAYS");
        if (storedStatus == FeatureStatus::RequiresNewerVersion)
          fail("PostgreSQL generated columns require server version 12 or later", DiagnosticCode::UnsupportedVersion);
        expect("(");
        col.generated = expression();
        requireScalar(col.generated);
        expect(")");
        if (mysqlComputed && context_.dialect == Dialect::MariaDB)
          offer({"PERSISTENT", "STORED", "VIRTUAL", "COMMENT", "UNIQUE"});
        else if (mysqlComputed)
          offer({"STORED", "VIRTUAL", "COMMENT", "UNIQUE", "NOT NULL"});
        else if (virtualStatus == FeatureStatus::Available)
          offer({"STORED", "VIRTUAL"});
        else
          offer({"STORED"});
        if (mysqlComputed && context_.dialect == Dialect::MariaDB && eat("PERSISTENT")) {
          col.stored = true;
          col.mariaDbPersistent = previous().range;
        } else if (eat("STORED"))
          col.stored = true;
        else if (at("VIRTUAL")) {
          if (postgres && virtualStatus != FeatureStatus::Available)
            fail("VIRTUAL generated columns require native PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
          take();
          col.stored = false;
        } else if (context_.options.extension == SqlExtension::SpannerPostgres)
          fail("Spanner generated columns require STORED or VIRTUAL");
        else if (postgres && virtualStatus != FeatureStatus::Available)
          fail("this PostgreSQL version requires STORED for a generated expression", DiagnosticCode::UnsupportedVersion);
      }
    } else if (eat("COLLATE"))
      col.collation = collationPrecedence() >= 0 ? collationName() : qualifiedName();
    else if (ddlGrammar().mysql && eat("CHARACTER")) {
      expect("SET");
      col.characterSet = qualifiedName();
    } else if ((ddlGrammar().mysql || context_.dialect == Dialect::Impala ||
                context_.dialect == Dialect::Databend) && eat("COMMENT")) {
      if (current().kind != TokenKind::String)
        fail("column COMMENT requires a string literal");
      if (col.comment && isDorisGrammar(context_.options.extension)) fail("duplicate Doris column comment");
      col.commentOrigin = current().range;
      col.comment = take().value;
    } else if (customColumnOption(col)) {
      // The dialect stored the option on the column definition.
    } else if (constraintStart())
      col.constraints.push_back(constraintSpec(col.name));
    else
      break;
  }
  if (mysqlComputed && !ddlGrammar().tidb && col.generated && (col.identity != IdentityKind::None || col.autoRandom))
    fail("generated column cannot also use AUTO_INCREMENT or AUTO_RANDOM");
  if (col.defaultValue && (col.generated || col.hsqlDbBoundary))
    fail("generated column cannot also have DEFAULT");
  if (ddlGrammar().postgres && col.defaultValue && col.identity != IdentityKind::None)
    fail("PostgreSQL identity columns cannot also have DEFAULT");
  if (context_.dialect == Dialect::MySQL && col.defaultValue && col.type.name.size() == 1) {
    const auto &value = context_.ast.expression(col.defaultValue);
    const auto type = asciiUpper(context_.ast.identifier(col.type.name.front().identifier));
    static const std::unordered_set<std::string> expressionTypes{
        "TINYBLOB", "BLOB", "MEDIUMBLOB", "LONGBLOB", "TINYTEXT", "TEXT",
        "MEDIUMTEXT", "LONGTEXT", "JSON", "GEOMETRY", "POINT", "LINESTRING",
        "POLYGON", "MULTIPOINT", "MULTILINESTRING", "MULTIPOLYGON", "GEOMETRYCOLLECTION"};
    if (!col.defaultParenthesized && value.kind != ExprKind::Null && expressionTypes.count(type)) {
      context_.report(DiagnosticCode::ExpectedToken, value.range,
                      type + " DEFAULT requires a parenthesized expression or NULL in MySQL");
      throw ParseFailure{};
    }
    if (!col.defaultParenthesized && value.kind == ExprKind::Null && col.nullable == false) {
      context_.report(DiagnosticCode::ExpectedToken, value.range,
                      "NOT NULL MySQL column cannot have a literal NULL default");
      throw ParseFailure{};
    }
  }
  col.origin.end = previous().range.end;
  return col;
}
std::uint64_t Parser::ddlUnsignedInteger() {
  const auto &token = current();
  std::uint64_t value = 0;
  const auto *end = token.value.data() + token.value.size();
  const auto parsed = std::from_chars(token.value.data(), end, value);
  if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end)
    fail("expected an unsigned integer");
  take();
  return value;
}

bool Parser::distributionOption(DdlSyntax &d, bool alter) {
  const auto grammar = ddlGrammar();
  const auto begin = current().range.begin;
  const bool setGroup = alter && at("SET") && at("TABLEGROUP", 1);
  const bool oceanBaseOracle = context_.options.extension == SqlExtension::OceanBaseOracle;
  using Option = DistributionOptionKind;
  const auto kind = [&]() -> std::optional<Option> {
    if (at("TABLEGROUP") || setGroup) return Option::TableGroup;
    if (at("PLACEMENT")) return Option::PlacementPolicy;
    if (at("SHARD_ROW_ID_BITS")) return Option::ShardRowIdBits;
    if (at("PRE_SPLIT_REGIONS")) return Option::PreSplitRegions;
    if (at("AUTO_RANDOM_BASE")) return Option::AutoRandomBase;
    return {};
  }();
  if (!kind) return false;
  if (d.object != ObjectKind::Table ||
      (*kind == Option::TableGroup ?
       (!hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseTableGroup) ||
        (alter && !grammar.oceanbase && !(oceanBaseOracle && setGroup))) : !grammar.tidb))
    fail("distribution option is unavailable for this object or dialect",
         DiagnosticCode::UnsupportedSyntax);
  if (alter && *kind == Option::PreSplitRegions)
    fail("PRE_SPLIT_REGIONS applies at table creation", DiagnosticCode::UnsupportedSyntax);
  syntaxNode();
  if (setGroup) expect("SET");
  take();
  if (*kind == Option::PlacementPolicy) expect("POLICY");
  DistributionOption option{*kind, {}, {begin, 0}};
  if (*kind == Option::PlacementPolicy && eat("SET")) {
    expect("DEFAULT");
  } else {
    eat("=");
    if (*kind == Option::TableGroup && current().kind == TokenKind::String &&
        current().value.empty()) {
      take();
    } else if (*kind == Option::PlacementPolicy && eat("DEFAULT")) {
      // DEFAULT refers to the effective inherited placement policy.
    } else if (*kind == Option::TableGroup || *kind == Option::PlacementPolicy) {
      if (*kind == Option::TableGroup) noteReferencedName(NameCompletionKind::OceanBaseTableGroup);
      const auto name = namePart();
      option.value = canonicalIdentifier(context_.dialect,
          context_.ast.identifier(name.identifier), name.quoted);
    } else {
      option.value = ddlUnsignedInteger();
    }
  }
  option.origin.end = previous().range.end;
  d.distribution.push_back(std::move(option));
  return true;
}

void Parser::tableGroupSharding(DdlSyntax &d) {
  if (!at("SHARDING")) return;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::OceanBaseTableGroupSharding) ==
      FeatureStatus::RequiresNewerVersion)
    fail("TABLEGROUP SHARDING requires OceanBase 4.2 or later", DiagnosticCode::UnsupportedVersion);
  const auto begin = take().range.begin;
  expect("=");
  if (current().kind != TokenKind::String)
    fail("SHARDING requires a quoted mode");
  const auto mode = take().value;
  d.distribution.push_back({DistributionOptionKind::Sharding, mode,
                            {begin, previous().range.end}});
}

void Parser::yugabytePrimaryKey(BasicConstraint<NamePart, QualifiedName> &key) {
  using Order = YugabyteIndexOrder;
  bool explicitLayout = false;
  const auto add = [&]() -> YugabytePrimaryKeyPart & {
    syntaxNode();
    if (key.columns.size() >= context_.options.limits.columnsPerQuery)
      fail("primary key column budget exceeded", DiagnosticCode::ResourceLimit);
    key.columns.push_back(namePart());
    auto &part = key.yugabyteKeyOrder.emplace_back();
    part.origin = key.columns.back().range;
    return part;
  };
  expect("(");
  do {
    if (at("(")) {
      const auto start = take().range.begin;
      const auto first = key.columns.size();
      do {
        add().order = Order::Hash;
      } while (eat(","));
      expect(")");
      eat("HASH");
      auto &group = key.yugabyteKeyOrder[first];
      group.hashGroupSize = key.columns.size() - first;
      group.origin = {start, previous().range.end};
      explicitLayout = true;
    } else {
      auto &part = add();
      if (eat("HASH")) part.order = Order::Hash;
      else if (eat("ASC")) part.order = Order::Ascending;
      else if (eat("DESC")) part.order = Order::Descending;
      if (part.order != Order::Hash && eat("NULLS")) {
        if (eat("FIRST")) part.nulls = "FIRST";
        else {
          expect("LAST");
          part.nulls = "LAST";
        }
      }
      explicitLayout |= part.order != Order::Implicit || !part.nulls.empty();
      part.origin.end = previous().range.end;
    }
  } while (eat(","));
  expect(")");
  if (!explicitLayout) key.yugabyteKeyOrder.clear();
}

bool Parser::yugabyteTabletOption(DdlSyntax &d) {
  if (context_.options.extension != SqlExtension::YugabyteDb || !eat("SPLIT")) return false;
  const auto begin = previous().range.begin;
  if (d.tabletCount || !d.yugabyteSplitPoints.empty()) fail("duplicate SPLIT clause");
  const bool wrapped = eat("(");
  if (eat("INTO")) {
    const auto count = ddlUnsignedInteger();
    if (count > 2147483647)
      fail("tablet count exceeds the YugabyteDB integer limit");
    expect("TABLETS");
    d.tabletCount = static_cast<std::uint32_t>(count);
  } else {
    expect("AT");
    expect("VALUES");
    expect("(");
    do {
      const auto rowStart = current().range.begin;
      expect("(");
      auto &point = d.yugabyteSplitPoints.emplace_back();
      do {
        syntaxNode();
        const auto valueStart = current().range.begin;
        YugabyteSplitBound bound;
        if (eat("MINVALUE")) bound.kind = YugabyteSplitBoundKind::Minimum;
        else if (eat("MAXVALUE")) bound.kind = YugabyteSplitBoundKind::Maximum;
        else {
          bound.expression = expression();
          requireScalar(bound.expression);
        }
        bound.origin = {valueStart, previous().range.end};
        point.bounds.push_back(bound);
      } while (eat(","));
      expect(")");
      point.origin = {rowStart, previous().range.end};
    } while (eat(","));
    expect(")");
  }
  if (wrapped) expect(")");
  d.yugabyteSplitOrigin = {begin, previous().range.end};
  return true;
}
bool Parser::yugabyteHashIndexGroup(DdlSyntax &d) {
  if (!at("(")) return false;
  std::size_t nested = 0;
  bool group = false;
  for (auto i = cursor_ + 1; i < tokens_.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(" || token.value == "[") ++nested;
    else if (token.value == ")" || token.value == "]") {
      if (!nested) break;
      --nested;
    } else if (!nested && token.value == ",") {
      group = true;
      break;
    } else if (token.value == ";") {
      break;
    }
  }
  if (!group) return false;
  const auto begin = take().range.begin;
  const auto first = d.keys.size();
  do {
    syntaxNode();
    StandaloneIndexElement<QualifiedName> key;
    key.expression = expression();
    requireScalar(key.expression);
    key.yugabyteOrder = YugabyteIndexOrder::Hash;
    d.keys.push_back(std::move(key));
  } while (eat(","));
  expect(")");
  eat("HASH");
  d.keys[first].yugabyteHashGroupSize = d.keys.size() - first;
  d.keys[first].yugabyteOrderOrigin = {begin, previous().range.end};
  return true;
}
void Parser::olapProperties(std::vector<std::pair<std::string, std::string>> &properties,
                            std::vector<SourceRange> *ranges, std::optional<DorisIndexType> method,
                            std::optional<InspectionKind> policy) {
  if (!properties.empty()) fail("duplicate PROPERTIES clause");
  std::unordered_set<std::string> names;
  const auto capture = [&](std::string_view key) {
    if (!ranges || !completionNameAhead()) return;
    auto &site = *nameCompletionProbe_;
    site.dorisPropertyMethod = method;
    site.dorisPropertyPolicy = policy;
    site.dorisPropertyKeys.assign(names.begin(), names.end());
    site.dorisPropertyValueFor = asciiUpper(key);
    if (policy) for (const auto &entry : properties)
      if (entry.first == "type") site.dorisComponentType = asciiUpper(entry.second);
  };
  // Doris index properties are a map of textual atoms. An identifier
  // is a setting here, not a column reference or an arbitrary expression.
  const auto atom = [&](bool key) -> std::string {
    if (current().kind == TokenKind::String) return take().value;
    if (ranges && isDorisGrammar(context_.options.extension)) {
      if (current().kind == TokenKind::Number || at("TRUE") || at("FALSE")) return take().value;
      if ((at("-") || at("+")) && cursor_ + 1 < tokens_.size() &&
          tokens_[cursor_ + 1].kind == TokenKind::Number) {
        const auto sign = take().value;
        return sign + take().value;
      }
      if (nameToken()) return take().value;
      fail("索引属性需要标识符、字符串、数值或布尔值");
    }
    fail(key ? "property name must be quoted" : "property value must be quoted");
  };
  expect("(");
  do {
    syntaxNode();
    if (ranges && properties.size() >= context_.options.limits.columnsPerQuery)
      fail("索引属性过多", DiagnosticCode::ResourceLimit);
    capture({});
    const auto start = current().range.begin;
    auto name = atom(true);
    if (name.empty() || !names.insert(asciiUpper(name)).second) fail("empty or duplicate table property");
    expect("=");
    capture(name);
    properties.emplace_back(std::move(name), atom(false));
    if (ranges) ranges->push_back({start, previous().range.end});
  } while (eat(","));
  expect(")");
}

void Parser::dorisColumnRole(BasicColumnSpec<NamePart, QualifiedName> &col) {
  const bool completing = completionNameAhead();
  const auto type = completing && col.type.name.size() == 1
      ? asciiUpper(context_.ast.identifier(col.type.name.front().identifier)) : std::string{};
  for (const auto &[role, keyword] : dorisColumnRoles) {
    if (completing && !dorisColumnRoleError(role, type, col.type.structured || col.type.arrayDimensions))
      nameCompletionProbe_->keywords.emplace_back(keyword);
    if (eat(keyword)) {
      col.dorisRole = DorisColumnAttribute{role, previous().range};
      break;
    }
  }
}

void Parser::dorisColumnChange(const QualifiedName &table, BasicAlterAction<NamePart, QualifiedName> &action,
                               std::optional<SourceRange> group) {
  const bool add = action.kind == AlterKind::AddColumn;
  const bool drop = action.kind == AlterKind::DropColumn;
  const bool reorder = action.kind == AlterKind::DorisColumnOrder;
  if (!drop && !reorder && ((!add && action.kind != AlterKind::ModifyColumn) || !action.column)) return;

  auto offer = [&](const char *keyword) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.emplace_back(keyword);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  BasicDorisColumnChange<NamePart> change;
  change.group = group;
  change.origin.begin = group ? group->begin : current().range.begin;
  if (reorder) {
    expect("ORDER");
    offer("BY");
    expect("BY");
    expect("(");
    std::unordered_set<std::string> seen;
    do {
      syntaxNode();
      if (change.order.size() >= context_.options.limits.columnsPerQuery)
        fail("too many Doris ORDER BY columns", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) {
        noteTableColumn(table);
        nameCompletionProbe_->dorisExcludedColumns.assign(seen.begin(), seen.end());
      }
      const auto column = namePart();
      if (!seen.insert(asciiUpper(context_.ast.identifier(column.identifier))).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, column.range, "duplicate column in Doris ALTER TABLE ORDER BY");
        throw ParseFailure{};
      }
      change.order.push_back(column);
    } while (eat(","));
    expect(")");
  } else if (!drop && !group) {
    offer("FIRST");
    offer("AFTER");
    if (eat("FIRST")) change.first = true;
    else if (eat("AFTER")) {
      noteTableColumn(table);
      if (completionNameAhead())
        nameCompletionProbe_->dorisExcludedColumns.emplace_back(context_.ast.identifier(action.column->name.identifier));
      change.after = namePart();
      const auto &column = action.column->name;
      if (asciiUpper(context_.ast.identifier(change.after->identifier)) ==
          asciiUpper(context_.ast.identifier(column.identifier))) {
        context_.report(DiagnosticCode::InvalidQueryShape, change.after->range, "a column cannot follow itself");
        throw ParseFailure{};
      }
    }
  }
  const auto rollupClause = add ? "TO" : "FROM";
  offer(rollupClause);
  if (eat(rollupClause)) change.rollup = namePart();
  if (!drop) {
    offer("PROPERTIES");
    if (eat("PROPERTIES")) olapProperties(change.properties);
  }
  if (!group && !reorder && !change.first && !change.after && !change.rollup && change.properties.empty()) return;
  change.origin.end = previous().range.end;
  action.dorisChange = std::make_shared<const BasicDorisColumnChange<NamePart>>(std::move(change));
}

bool Parser::vendorTableOption(DdlSyntax &d) {
  const bool view = d.object == ObjectKind::MaterializedView &&
                    context_.options.extension == SqlExtension::StarRocks;
  if (!view && d.object != ObjectKind::Table) return false;
  if (!view && yugabyteTabletOption(d)) return true;
  if (view && !at("DISTRIBUTED") && !at("ORDER") && !at("PROPERTIES")) return false;
  const auto extension = context_.options.extension;
  auto positiveCount = [&]() {
    const auto token = current();
    std::uint32_t count = 0;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, count);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || !count)
      fail("expected a positive integer count");
    take();
    return count;
  };
  if (!isOlapExtension(extension)) return false;
  auto layout = [&]() -> BasicOlapLayout<NamePart> & {
    if (!d.olap) d.olap.emplace();
    return *d.olap;
  };
  const auto begin = current().range.begin;
  OlapKeyKind key = OlapKeyKind::Unspecified;
  if (eat("DUPLICATE")) key = OlapKeyKind::Duplicate;
  else if (eat("AGGREGATE")) key = OlapKeyKind::Aggregate;
  else if (eat("UNIQUE")) key = OlapKeyKind::Unique;
  else if (extension == SqlExtension::StarRocks && eat("PRIMARY")) key = OlapKeyKind::Primary;
  if (key != OlapKeyKind::Unspecified) {
    auto &value = layout();
    if (value.key != OlapKeyKind::Unspecified) fail("duplicate OLAP key clause");
    value.key = key;
    expect("KEY");
    columnList(value.keyColumns);
    value.keyOrigin = {begin, previous().range.end};
    return true;
  }
  if (eat("DISTRIBUTED")) {
    auto &value = layout();
    if (value.distribution != OlapDistribution::Unspecified) fail("duplicate DISTRIBUTED BY clause");
    if (view && completionNameAhead()) nameCompletionProbe_->keywords = {"BY"};
    expect("BY");
    if (view && completionNameAhead()) nameCompletionProbe_->keywords = {"HASH", "RANDOM"};
    if (eat("HASH")) {
      value.distribution = OlapDistribution::Hash;
      layoutKeyColumns(d, value.distributionColumns);
    } else {
      expect("RANDOM");
      value.distribution = OlapDistribution::Random;
    }
    if (eat("BUCKETS")) {
      value.automaticBuckets = isDorisGrammar(extension) && eat("AUTO");
      if (!value.automaticBuckets) value.buckets = positiveCount();
    }
    value.distributionOrigin = {begin, previous().range.end};
    return true;
  }
  if (eat("ORDER")) {
    auto &value = layout();
    if (!value.sortColumns.empty()) fail("duplicate table ORDER BY clause");
    expect("BY");
    layoutKeyColumns(d, value.sortColumns);
    value.sortOrigin = {begin, previous().range.end};
    return true;
  }
  if (eat("PROPERTIES")) {
    olapProperties(layout().properties);
    return true;
  }
  return false;
}

bool Parser::damengAutoIncrementOption(DdlSyntax &ddl) {
  if (!eat("AUTO_INCREMENT")) return false;
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"="};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  eat("=");
  const auto boundary = ddlUnsignedInteger();
  if (boundary > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    fail("Dameng AUTO_INCREMENT boundary exceeds the signed BIGINT range");
  ddl.damengAutoIncrementStart = boundary;
  return true;
}
bool Parser::mysqlEngineOrCommentOption(DdlSyntax &d) {
  if (eat("ENGINE")) {
    eat("=");
    const auto name = namePart();
    d.engine = context_.ast.identifier(name.identifier);
    return true;
  }
  if (!eat("COMMENT")) return false;
  eat("=");
  if (current().kind != TokenKind::String) fail("table COMMENT requires a string literal");
  d.tableCommentOrigin = current().range;
  d.tableComment = take().value;
  return true;
}

bool Parser::mysqlStorageOption(DdlSyntax &d) {
  const auto option = asciiUpper(current().value);
  if (current().kind != TokenKind::Word) return false;
  const bool oceanBase = context_.dialect == Dialect::OceanBase;
  const bool numeric = oceanBase && (option == "REPLICA_NUM" || option == "BLOCK_SIZE" ||
      option == "TABLET_SIZE" || option == "PCTFREE");
  const bool boolean = oceanBase && (option == "USE_BLOOM_FILTER" ||
      option == "ENABLE_MACRO_BLOCK_BLOOM_FILTER");
  const bool organization = oceanBase && option == "ORGANIZATION";
  if (!numeric && !boolean && !organization && option != "ROW_FORMAT" && option != "COMPRESSION")
    return false;
  take();
  if (!organization) eat("=");
  const auto token = current();
  const auto value = asciiUpper(token.value);
  bool valid = false;
  if (numeric)
    valid = token.kind == TokenKind::Number && token.value.find_first_not_of("0123456789") == std::string::npos;
  else if (option == "COMPRESSION")
    valid = token.kind == TokenKind::String || (oceanBase && token.kind == TokenKind::Word);
  else if (boolean)
    valid = token.kind == TokenKind::Word && (value == "TRUE" || value == "FALSE");
  else if (organization)
    valid = token.kind == TokenKind::Word && (value == "INDEX" || value == "HEAP");
  else
    valid = token.kind == TokenKind::Word && (value == "DEFAULT" || value == "DYNAMIC" ||
      value == "COMPRESSED" || value == "REDUNDANT" || value == "COMPACT" ||
      value == "FIXED" || value == "PAGED");
  if (!valid) fail("invalid value for table option " + option);
  take();
  if (token.kind == TokenKind::Word && option != "COMPRESSION")
    context_.ddlOptionKeywords.push_back(token.range);
  const bool duplicate = std::any_of(d.mysqlStorageOptions.begin(), d.mysqlStorageOptions.end(),
      [&](const auto &entry) { return entry.name == option; });
  if (duplicate) fail("duplicate table option " + option);
  d.mysqlStorageOptions.push_back({option, token.kind,
      token.kind == TokenKind::Word && option != "COMPRESSION" ? value : token.value});
  return true;
}

void Parser::tableOptions(DdlSyntax &d) {
  const auto g = ddlGrammar();
  bool afterComma = false;
  std::vector<SourceRange> options;
  while (true) {
    const auto begin = current().range.begin;
    if (customTableOption(d) || vendorTableOption(d) || distributionOption(d) || tiDbTtlOption(d)) {
      // The option was recorded with its source range.
    } else if (g.mysql && (mysqlEngineOrCommentOption(d) || mysqlStorageOption(d))) {
      // The storage engine or comment was recorded.
    } else if (g.mysql && (at("DEFAULT") || at("CHARACTER") || at("CHARSET") ||
                           at("COLLATE"))) {
      eat("DEFAULT");
      if (eat("COLLATE")) {
        eat("=");
        auto n = namePart();
        d.collation = context_.ast.identifier(n.identifier);
      } else {
        if (!eat("CHARSET")) {
          expect("CHARACTER");
          expect("SET");
        }
        eat("=");
        auto n = namePart();
        d.characterSet = context_.ast.identifier(n.identifier);
      }
    } else if ((g.oracle || g.postgres ||
                (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
                 d.object == ObjectKind::Table)) && eat("TABLESPACE")) {
      if (context_.dialect == Dialect::MySQL) {
        eat("=");
        if (completionNameAhead()) nameCompletionProbe_->mySqlTablespace = true;
      }
      auto n = namePart();
      d.tablespace = context_.ast.identifier(n.identifier);
    } else if ((g.oracle || g.postgres) && eat("ON")) {
      expect("COMMIT");
      if (eat("PRESERVE")) {
        expect("ROWS");
        d.onCommit = "PRESERVE ROWS";
      } else if (eat("DELETE")) {
        expect("ROWS");
        d.onCommit = "DELETE ROWS";
      } else {
        expect("DROP");
        if (!g.postgres)
          fail("ON COMMIT DROP is PostgreSQL-specific");
        d.onCommit = "DROP";
      }
    } else {
      noteTiDbTtlOptions(d);
      if (afterComma) fail("expected table option after ','");
      break;
    }
    afterComma = g.tidb && eat(",");
    options.push_back({begin, previous().range.end});
  }
  if (!options.empty()) context_.ddlOptionLists.push_back(std::move(options));
}
ExprId Parser::sequenceIntegerLiteral(bool allowSign) {
  std::optional<Token> sign;
  if (allowSign && (at("+") || at("-"))) sign = take();
  if (current().kind != TokenKind::Number || current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("sequence option requires an integer literal");
  const auto token = take();
  const auto value = node({ExprKind::Number, token.range, token.value, {}, {}});
  return sign ? node({ExprKind::Unary, {sign->range.begin, token.range.end}, sign->value, {}, {value}}) : value;
}

void Parser::defaultSequenceOptions(DdlSyntax &d, bool alter) {
  const auto g = ddlGrammar();
  const bool oceanBaseOracle = context_.options.extension == SqlExtension::OceanBaseOracle;
  const bool oceanBaseMySql = context_.dialect == Dialect::OceanBase;
  const bool compactOptions = g.oracle || oceanBaseMySql;
  if ((oceanBaseOracle || oceanBaseMySql) && d.name.size() > 2)
    fail("OceanBase sequence names allow at most one namespace qualifier");
  if (g.sqlite || (g.mysql && !oceanBaseMySql && context_.dialect != Dialect::MariaDB))
    fail("sequences are unavailable in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  if (g.sqlserver && featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
    fail("sequences require SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
  if (g.h2 && !alter && eat("AS"))
    d.h2SequenceType = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
  const bool nativePostgresSequence = g.postgres && usesCoreSqlGrammar(context_.options.extension);
  const bool legacyHighGo = context_.options.extension == SqlExtension::HighGo &&
      !context_.options.postgresAtLeast(10);
  using Option = SequenceOptionKind;
  const auto group = [](Option option) {
    if (option == Option::NoMinimum) return Option::Minimum;
    if (option == Option::NoMaximum) return Option::Maximum;
    if (option == Option::NoCache) return Option::Cache;
    if (option == Option::NoCycle) return Option::Cycle;
    if (option == Option::NoOrder) return Option::Order;
    return option;
  };
  const auto used = [&](Option kind) {
    return std::any_of(d.sequenceOptions.begin(), d.sequenceOptions.end(), [&](const auto &option) {
      return group(option.first) == group(kind);
    });
  };
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  std::vector<SourceRange> ranges;
  while (true) {
    const auto begin = current().range.begin;
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      if (nativePostgresSequence && !alter && !legacyHighGo && d.postgresSequenceType.empty())
        choices.emplace_back("AS");
      if (!used(Option::Start) && !(g.sqlserver && alter)) choices.emplace_back("START WITH");
      if (!used(Option::Increment)) choices.emplace_back("INCREMENT BY");
      if (!used(Option::Minimum))
        choices.insert(choices.end(), {"MINVALUE", compactOptions ? "NOMINVALUE" : "NO MINVALUE"});
      if (!used(Option::Maximum))
        choices.insert(choices.end(), {"MAXVALUE", compactOptions ? "NOMAXVALUE" : "NO MAXVALUE"});
      if (!used(Option::Cycle))
        choices.insert(choices.end(), {"CYCLE", compactOptions ? "NOCYCLE" : "NO CYCLE"});
      if (!used(Option::Cache)) {
        choices.emplace_back("CACHE");
        if (compactOptions || g.sqlserver) choices.emplace_back(compactOptions ? "NOCACHE" : "NO CACHE");
      }
      if (g.h2 && alter && !used(Option::Restart)) choices.emplace_back("RESTART");
      if (oceanBaseOracle) {
        if (!used(Option::Order)) choices.insert(choices.end(), {"ORDER", "NOORDER"});
        if (alter && !used(Option::Restart)) choices.emplace_back("RESTART");
      }
    }
    if (nativePostgresSequence && !alter && at("AS")) {
      if (legacyHighGo)
        fail("this HighGo compatibility version uses BIGINT sequences without an AS type clause",
             DiagnosticCode::UnsupportedVersion);
      take();
      if (!d.postgresSequenceType.empty()) fail("duplicate PostgreSQL sequence type");
      offer({"SMALLINT", "INTEGER", "BIGINT"});
      if (eat("SMALLINT") || eat("INT2")) d.postgresSequenceType = "SMALLINT";
      else if (eat("INTEGER") || eat("INT") || eat("INT4")) d.postgresSequenceType = "INTEGER";
      else if (eat("BIGINT") || eat("INT8")) d.postgresSequenceType = "BIGINT";
      else fail("PostgreSQL sequence type must be SMALLINT, INTEGER, or BIGINT");
      continue;
    }
    SequenceOptionKind kind;
    bool value = true;
    if (eat("START")) {
      if (g.sqlserver && alter) fail("ALTER SEQUENCE uses RESTART, not START");
      offer({"WITH"});
      if (g.sqlserver || g.h2 || oceanBaseOracle) expect("WITH"); else eat("WITH");
      kind = SequenceOptionKind::Start;
    } else if (eat("INCREMENT")) {
      offer({"BY"});
      if (g.sqlserver || g.h2 || oceanBaseOracle) expect("BY"); else eat("BY");
      kind = SequenceOptionKind::Increment;
    } else if (eat("MINVALUE"))
      kind = SequenceOptionKind::Minimum;
    else if (eat("MAXVALUE"))
      kind = SequenceOptionKind::Maximum;
    else if (eat("CACHE"))
      kind = SequenceOptionKind::Cache;
    else if (eat("CYCLE")) {
      kind = SequenceOptionKind::Cycle;
      value = false;
    } else if (eat("NO")) {
      if (compactOptions) fail("This sequence syntax uses the single-word NOMINVALUE, NOMAXVALUE, NOCYCLE and NOCACHE options");
      if (g.sqlserver) offer({"MINVALUE", "MAXVALUE", "CYCLE", "CACHE"});
      else offer({"MINVALUE", "MAXVALUE", "CYCLE"});
      value = false;
      if (eat("MINVALUE"))
        kind = SequenceOptionKind::NoMinimum;
      else if (eat("MAXVALUE"))
        kind = SequenceOptionKind::NoMaximum;
      else if ((g.sqlserver || g.h2) && eat("CACHE"))
        kind = SequenceOptionKind::NoCache;
      else {
        expect("CYCLE");
        kind = SequenceOptionKind::NoCycle;
      }
    } else if ((compactOptions || g.h2) && eat("NOCACHE")) {
      kind = SequenceOptionKind::NoCache;
      value = false;
    } else if ((compactOptions || g.h2) && eat("NOCYCLE")) {
      kind = SequenceOptionKind::NoCycle;
      value = false;
    } else if ((compactOptions || g.h2) && eat("NOMINVALUE")) {
      kind = SequenceOptionKind::NoMinimum;
      value = false;
    } else if ((compactOptions || g.h2) && eat("NOMAXVALUE")) {
      kind = SequenceOptionKind::NoMaximum;
      value = false;
    } else if (oceanBaseOracle && (at("ORDER") || at("NOORDER"))) {
      if (eat("ORDER")) kind = Option::Order;
      else { expect("NOORDER"); kind = Option::NoOrder; }
      value = false;
    } else if (g.h2 && eat("RESTART")) {
      if (!alter) fail("RESTART requires ALTER SEQUENCE");
      kind = SequenceOptionKind::Restart;
      value = eat("WITH");
    } else if (oceanBaseOracle && at("RESTART")) {
      if (!alter) fail("RESTART is only available in ALTER SEQUENCE");
      take();
      if (at("WITH")) fail("OceanBase Oracle uses RESTART START WITH to set a value");
      kind = Option::Restart;
      value = false;
    } else
      break;
    if ((g.sqlserver || g.postgres || compactOptions || g.h2) ? used(kind) :
        std::any_of(d.sequenceOptions.begin(), d.sequenceOptions.end(), [&](const auto &option) { return option.first == kind; }))
      fail("duplicate sequence option");
    if (g.sqlserver && kind==SequenceOptionKind::Cache &&
        current().kind!=TokenKind::Number && !at("+") && !at("-")) value=false;
    d.sequenceOptions.push_back({kind, value ? ((oceanBaseOracle || oceanBaseMySql) ? sequenceIntegerLiteral(true) : expression()) : 0});
    ranges.push_back({begin, previous().range.end});
  }
  if (!ranges.empty()) context_.ddlOptionLists.push_back(std::move(ranges));
  if ((oceanBaseOracle || oceanBaseMySql) && alter && !completionNameAhead()) {
    if (d.sequenceOptions.empty()) fail("ALTER SEQUENCE requires an option");
    if (used(Option::Start) && !used(Option::Restart)) fail("ALTER SEQUENCE START WITH requires RESTART");
  }
}
const char *mysqlViewAlgorithmName(MySqlViewAlgorithm algorithm) {
  switch (algorithm) {
  case MySqlViewAlgorithm::Undefined: return "UNDEFINED";
  case MySqlViewAlgorithm::Merge: return "MERGE";
  case MySqlViewAlgorithm::TempTable: return "TEMPTABLE";
  case MySqlViewAlgorithm::Unspecified: return "";
  }
  return "";
}
const char *mysqlViewSecurityName(MySqlViewSecurity security) {
  switch (security) {
  case MySqlViewSecurity::Definer: return "DEFINER";
  case MySqlViewSecurity::Invoker: return "INVOKER";
  case MySqlViewSecurity::Unspecified: return "";
  }
  return "";
}
const char *mysqlLoadableResultName(MySqlLoadableResult result) {
  switch (result) {
  case MySqlLoadableResult::String: return "STRING";
  case MySqlLoadableResult::Integer: return "INTEGER";
  case MySqlLoadableResult::Real: return "REAL";
  case MySqlLoadableResult::Decimal: return "DECIMAL";
  }
  return "";
}
bool mysqlLoadableFunctionAhead(const std::vector<Token> &tokens,std::size_t at) {
  const auto keyword=[&](std::size_t position,std::string_view value) {
    return position<tokens.size() && tokens[position].kind==TokenKind::Word &&
           asciiUpper(tokens[position].value)==value;
  };
  if (keyword(at,"AGGREGATE")) return true;
  if (!keyword(at++,"FUNCTION")) return false;
  if (keyword(at,"IF") && keyword(at+1,"NOT") && keyword(at+2,"EXISTS")) at+=3;
  return at<tokens.size() && (tokens[at].kind==TokenKind::Word || tokens[at].kind==TokenKind::Identifier) &&
         keyword(at+1,"RETURNS");
}
TriggerDefiner Parser::storedObjectDefiner() {
  expect("=");
  TriggerDefiner definer;
  if (eat("CURRENT_USER")) {
    definer.currentUser = true;
    if (eat("(")) expect(")");
  } else {
    const auto accountPart = [&] {
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier &&
          current().kind != TokenKind::String)
        fail("expected a MySQL account name or host");
      auto value = take().value;
      if (value.size() > 512)
        fail("account component is too long", DiagnosticCode::ResourceLimit);
      return value;
    };
    definer.user = accountPart();
    definer.host = eat("@") ? accountPart() : "%";
  }
  return definer;
}
ExprId Parser::postgresIndexExpression() {
  // Only simple names and windowless calls can omit the outer parentheses.
  if (eat("(")) {
    const auto id = expression();
    expect(")");
    return id;
  }
  const auto id = primary();
  const auto &value = context_.ast.expression(id);
  if ((value.kind == ExprKind::Name && value.name.size() == 1) ||
      value.kind == ExprKind::Call || value.kind == ExprKind::Cast || value.kind == ExprKind::Extract ||
      (context_.options.extension == SqlExtension::CockroachDb && value.kind == ExprKind::TypeAnnotation))
    return id;
  fail("PostgreSQL index expressions require parentheses");
}

std::vector<ConflictTarget<QualifiedName>::Option> Parser::postgresIndexOptions(bool storage, std::string_view vectorMethod) {
  std::vector<ConflictTarget<QualifiedName>::Option> options;
  expect("(");
  do {
    syntaxNode();
    if (!vectorMethod.empty() && completionNameAhead()) {
      const auto suggest = [&](const char *option) {
        const auto used = std::any_of(options.begin(), options.end(), [&](const auto &previous) {
          if (previous.name.size() != 1) return false;
          const auto &part = previous.name.front();
          return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted) == option;
        });
        if (!used) nameCompletionProbe_->postgresIndexChoices.emplace_back(option);
      };
      if (vectorMethod == "hnsw") {
        suggest("m");
        suggest("ef_construction");
      } else if (vectorMethod == "ivfflat") suggest("lists");
    }
    options.push_back(postgresIndexOption(storage));
  } while (eat(","));
  expect(")");
  return options;
}
ConflictTarget<QualifiedName>::Option Parser::postgresIndexOption(bool storage) {
    // PostgreSQL reloptions use ColLabel, including reserved identifiers.
    QualifiedName name;
    if (storage) {
      name.push_back(namePart(true));
      if (eat(".")) name.push_back(namePart(true));
    } else {
      name = qualifiedName();
      if (name.size() > 2) fail("operator class option names allow one qualifier");
    }
    Token argument{TokenKind::End, previous().range, {}};
    if (!storage || at("=")) {
      expect("=");
      const auto sign = at("-") || at("+") ? take().value : std::string{};
      const auto kind = current().kind;
      if ((!sign.empty() && kind != TokenKind::Number) ||
          (kind != TokenKind::Number && kind != TokenKind::String &&
           kind != TokenKind::Word && kind != TokenKind::Identifier))
        fail("index option requires a numeric value, string, or name");
      argument = take();
      if (kind == TokenKind::Word || kind == TokenKind::Identifier)
        context_.identifierRanges.push_back(argument.range);
      argument.value = sign + argument.value;
    }
    return {std::move(name), std::move(argument)};
}
const char *sqlServerViewAttributeName(SqlServerViewAttribute attribute) {
  switch (attribute) {
  case SqlServerViewAttribute::Encryption: return "ENCRYPTION";
  case SqlServerViewAttribute::SchemaBinding: return "SCHEMABINDING";
  case SqlServerViewAttribute::ViewMetadata: return "VIEW_METADATA";
  }
  return "";
}

void Parser::mysqlViewHeader(DdlSyntax &d, bool altering) {
  if ((context_.dialect != Dialect::MySQL && context_.dialect != Dialect::MariaDB) ||
      !(at("ALGORITHM") || at("DEFINER") || at("SQL"))) return;
  const auto words = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  auto &header = d.mysqlViewOptions.emplace();
  if (eat("ALGORITHM")) {
    expect("=");
    words({"UNDEFINED", "MERGE", "TEMPTABLE"});
    if (eat("UNDEFINED")) header.algorithm = MySqlViewAlgorithm::Undefined;
    else if (eat("MERGE")) header.algorithm = MySqlViewAlgorithm::Merge;
    else {
      expect("TEMPTABLE");
      header.algorithm = MySqlViewAlgorithm::TempTable;
    }
  }
  words({"DEFINER", "SQL SECURITY", "VIEW"});
  if (eat("DEFINER")) {
    header.definer = storedObjectDefiner();
    words({"SQL SECURITY", "VIEW"});
  }
  if (eat("SQL")) {
    words({"SECURITY"});
    expect("SECURITY");
    words({"DEFINER", "INVOKER"});
    if (eat("DEFINER")) header.security = MySqlViewSecurity::Definer;
    else {
      expect("INVOKER");
      header.security = MySqlViewSecurity::Invoker;
    }
  }
  words({"VIEW"});
  if (header.definer && header.algorithm == MySqlViewAlgorithm::Unspecified &&
      header.security == MySqlViewSecurity::Unspecified) {
    words({"EVENT"});
    if (!altering) words({"FUNCTION", "PROCEDURE", "TRIGGER"});
  }
  if (!at("VIEW")) fail("MySQL view options must be followed by VIEW");
}

void Parser::defaultMaterializedViewQueryTail(DdlSyntax &ddl) {
  if (!eat("WITH")) return;
  if (!ddlGrammar().postgres) fail("materialized WITH DATA is PostgreSQL-specific");
  ddl.withNoData = eat("NO");
  expect("DATA");
}


void Parser::defaultCreateTableQueryTail(DdlSyntax &ddl) {
  if (!ddlGrammar().postgres || !eat("WITH")) return;
  expect("NO");
  expect("DATA");
  ddl.withNoData = true;
}

void Parser::postgresViewOptions(DdlSyntax &ddl, bool altering) {
  const auto suggest = [&](std::initializer_list<std::string_view> words) {
    if (!completionNameAhead()) return;
    for (const auto word : words) nameCompletionProbe_->keywords.emplace_back(word);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  if (!altering) {
    suggest({"WITH ("});
    if (!at("WITH")) return;
  }
  auto options = std::make_shared<PgViewOptions>();
  options->origin.begin = current().range.begin;
  const bool reset = altering && eat("RESET");
  if (!altering) take();
  else if (!reset) {
    expect("SET");
    suggest({"SCHEMA", "("});
  }
  expect("(");
  using Key = PgViewOptionKey;
  const auto used = [&](Key key) {
    if (reset) return std::find(options->reset.begin(), options->reset.end(), key) != options->reset.end();
    if (key == Key::Barrier) return options->securityBarrier.has_value();
    if (key == Key::Invoker) return options->securityInvoker.has_value();
    return options->check.has_value();
  };
  do {
    if (!used(Key::Barrier)) suggest({"security_barrier"});
    if (!used(Key::Invoker) && context_.options.postgresAtLeast(15)) suggest({"security_invoker"});
    if (!ddl.postgresRecursiveView && !used(Key::Check)) suggest({"check_option"});
    const auto part = namePart();
    const auto key = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    if (key != "check_option" && key != "security_barrier" && key != "security_invoker")
      fail("不支持的 PostgreSQL 视图选项");
    const auto kind = key == "check_option" ? Key::Check : key == "security_barrier" ? Key::Barrier : Key::Invoker;
    if (kind == Key::Check && ddl.postgresRecursiveView)
      fail("递归视图不能指定 check_option", DiagnosticCode::InvalidQueryShape);
    if (kind == Key::Invoker && !context_.options.postgresAtLeast(15))
      fail("security_invoker 需要 PostgreSQL 15 或更高版本", DiagnosticCode::UnsupportedVersion);
    if (used(kind)) fail("重复的 PostgreSQL 视图选项", DiagnosticCode::InvalidQueryShape);
    if (reset) {
      options->reset.push_back(kind);
      if (at("=")) fail("RESET 视图选项只接受名称");
    } else if (kind == Key::Check) {
      suggest({"="});
      expect("=");
      suggest({"local", "cascaded"});
      if (current().kind != TokenKind::Word && current().kind != TokenKind::String &&
          current().kind != TokenKind::Identifier)
        fail("check_option 需要 local 或 cascaded");
      const auto mode = asciiUpper(current().value);
      if (mode == "LOCAL") options->check = PgViewCheck::Local;
      else if (mode == "CASCADED") options->check = PgViewCheck::Cascaded;
      else fail("check_option 需要 local 或 cascaded");
      take();
    } else {
      auto &option = kind == Key::Barrier ? options->securityBarrier : options->securityInvoker;
      suggest({"="});
      option = true;
      if (eat("=")) {
        suggest({"true", "false"});
        const auto &token = current();
        if (token.kind != TokenKind::Word && token.kind != TokenKind::String &&
            token.kind != TokenKind::Identifier && token.kind != TokenKind::Number)
          fail("视图安全选项需要布尔值");
        option = postgresBooleanOption(token.value);
        if (!option) fail("视图安全选项需要布尔值");
        take();
      }
    }
  } while (eat(","));
  expect(")");
  options->origin.end = previous().range.end;
  ddl.postgresViewOptions = std::move(options);
}

void Parser::postgresAlterView(DdlSyntax &ddl) {
  if (ddl.name.size() > 3) fail("PostgreSQL 视图名最多允许数据库、模式和对象名三部分");
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const bool columnRename = context_.options.postgresAtLeast(13);
  suggest({"ALTER COLUMN", "RENAME TO", "OWNER TO", "SET SCHEMA", "SET (", "RESET ("});
  if (columnRename && completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("RENAME COLUMN");
  if (eat("OWNER")) {
    suggest({"TO"});
    expect("TO");
    auto owner = postgresNamespaceOwner();
    if (owner.kind == PgRoleReferenceKind::CurrentRole && !context_.options.postgresAtLeast(14))
      fail("OWNER TO CURRENT_ROLE 需要 PostgreSQL 14 或更高版本", DiagnosticCode::UnsupportedVersion);
    ddl.postgresViewOwner = std::make_shared<const BasicPgRoleReference<NamePart>>(std::move(owner));
    return;
  }
  if (at("SET") && at("SCHEMA", 1)) {
    take();
    take();
    const auto schema = referencedName(NameCompletionKind::Schema);
    if (schema.size() != 1) fail("SET SCHEMA 需要未限定的模式名");
    ddl.postgresViewSchema = schema.front();
    return;
  }
  if (at("SET") || at("RESET")) {
    postgresViewOptions(ddl, true);
    return;
  }
  auto &action = ddl.actions.emplace_back();
  action.origin.begin = current().range.begin;
  if (eat("RENAME")) {
    if (columnRename) suggest({"TO", "COLUMN"});
    else suggest({"TO"});
    if (eat("TO")) {
      action.kind = AlterKind::RenameTable;
    } else {
      if (!columnRename)
        fail("ALTER VIEW RENAME COLUMN 需要 PostgreSQL 13 或更高版本", DiagnosticCode::UnsupportedVersion);
      eat("COLUMN");
      noteTableColumn(ddl.name);
      action.kind = AlterKind::RenameColumn;
      action.name = namePart();
      suggest({"TO"});
      expect("TO");
    }
    action.newName = namePart();
  } else {
    expect("ALTER");
    suggest({"COLUMN"});
    eat("COLUMN");
    noteTableColumn(ddl.name);
    action.name = namePart();
    suggest({"SET DEFAULT", "DROP DEFAULT"});
    const bool set = eat("SET");
    if (!set) expect("DROP");
    suggest({"DEFAULT"});
    expect("DEFAULT");
    action.kind = set ? AlterKind::SetDefault : AlterKind::DropDefault;
    if (set) action.value = expression();
  }
  action.origin.end = previous().range.end;
}

void Parser::viewDefinition(Statement &s, DdlSyntax &d) {
  if (d.object == ObjectKind::View && (context_.options.extension == SqlExtension::SpannerPostgres ||
                                        context_.options.extension == SqlExtension::Spanner)) {
    spannerViewDefinition(s, d);
    return;
  }
  const auto g = ddlGrammar();
  if (g.oracle && context_.options.extension == SqlExtension::None) {
    oracleViewDefinition(s, d);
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
  if (at("(") && !(materialized && context_.options.extension == SqlExtension::StarRocks))
    columnList(d.columns);
  if (materialized) materializedViewOptions(d);
  const auto words = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  if (d.object == ObjectKind::View && context_.dialect == Dialect::PostgreSQL &&
      context_.options.extension == SqlExtension::None) postgresViewOptions(d);
  if (g.sqlserver) {
    words({"WITH", "AS"});
    if (eat("WITH")) {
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
  if (context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None)
    words({"VALUES", "TABLE"});
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= current().range.begin &&
      std::find(d.sqlServerViewAttributes.begin(), d.sqlServerViewAttributes.end(),
                SqlServerViewAttribute::SchemaBinding) != d.sqlServerViewAttributes.end())
    nameCompletionProbe_->sqlServerSchemaBoundModule = true;
  auto source = select(false, true);
  if (g.sqlserver && !source.orderBy.empty() && source.limit.syntax==LimitSyntax::None)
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

void Parser::createDdl(Statement &s, DdlSyntax &d) {
  CstSpanGuard createGuard(*this, cst::SyntaxKind::CreateClause, previous().range.begin);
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
    const auto dialect=context_.dialect;
    if (dialect!=Dialect::MySQL && dialect!=Dialect::MariaDB)
      fail("loadable functions require MySQL or MariaDB",DiagnosticCode::UnsupportedSyntax);
    if (d.orReplace && dialect!=Dialect::MariaDB)
      fail("OR REPLACE for loadable functions is MariaDB-specific");
    d.object=ObjectKind::LoadableFunction;
    auto &function=d.mysqlLoadableFunction.emplace();
    function.aggregate=eat("AGGREGATE");
    expect("FUNCTION");
    ifNotExists(d);
    if (d.ifNotExists && d.orReplace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    d.name.push_back(namePart());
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
  if (g.oracle && context_.options.extension == SqlExtension::None) oracleViewHeader(d);
  if (!takeGlobalIndexPrefix(d) && eat("GLOBAL")) {
    expect("TEMPORARY");
    d.temporary = d.globalTemporary = true;
    if (!g.oracle && !g.postgres && !g.h2 && !allowsGlobalTemporaryTables())
      fail("GLOBAL TEMPORARY is unavailable in this dialect");
  } else if (eat("TEMPORARY") || eat("TEMP")) {
    d.temporary = true;
    if (g.sqlserver || g.oracle)
      fail("temporary object keyword is unavailable in this dialect baseline");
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
  if (g.mysql && !d.unique) d.mysqlSpecialIndex = mysqlSpecialIndex();
  const bool nativePostgres = context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension);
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
    auto index = std::make_shared<OracleIndexSyntax>();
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
  if (context_.dialect == Dialect::PostgreSQL &&
      ((usesCoreSqlGrammar(context_.options.extension) &&
        (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)) ||
       (context_.options.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database))) {
    postgresCreateNamespace(d);
    return;
  }
  if (g.postgres && d.object==ObjectKind::Index) {
    // IF NOT EXISTS requires a name; ordinary PostgreSQL indexes may let the
    // server choose it. CREATE INDEX names themselves are never qualified.
    if (d.ifNotExists || !at("ON")) d.name.push_back(namePart());
  } else
    d.name = (d.sqlServerCreateOrAlter || (nativePostgres && context_.options.extension == SqlExtension::None &&
              d.object == ObjectKind::View && d.orReplace)) ?
        referencedName(NameCompletionKind::View) : qualifiedName();
  if (nativePostgres && context_.options.extension == SqlExtension::None &&
      (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView) && d.name.size() > 3)
    fail("PostgreSQL 视图名最多允许数据库、模式和对象名三部分");
  if (g.sqlserver && (d.object==ObjectKind::Sequence || d.object==ObjectKind::View) && d.name.size()>2)
    fail("SQL Server sequence/view names permit at most a schema qualifier");
  if (g.sqlserver && d.object==ObjectKind::View &&
      context_.ast.identifier(d.name.back().identifier).find('#')==0)
    fail("SQL Server views cannot have temporary names");
  if (createDialectDdl(s, d)) return;
  if (d.ifNotExists && ((d.object == ObjectKind::View && !g.sqlite && !g.oracle) ||
                        (d.object == ObjectKind::Index && g.mysql && !isDorisGrammar(context_.options.extension) &&
                         context_.dialect != Dialect::MariaDB) ||
                        (d.object == ObjectKind::Database && g.postgres)))
    fail("IF NOT EXISTS is unavailable for this object in this dialect");
  if (d.orReplace && !allowsCreateOrReplace(d.object) && !(dameng && d.object == ObjectKind::Index) &&
      (d.object != ObjectKind::View || (!g.mysql && !g.oracle && !g.postgres)) &&
      !(context_.dialect == Dialect::MariaDB && d.object == ObjectKind::Sequence))
    fail("OR REPLACE is unsupported for this DDL object");
  if (d.unique && d.object != ObjectKind::Index)
    fail("UNIQUE prefix requires INDEX");
  const bool pgTemporaryView = d.object == ObjectKind::View && d.temporary && !d.globalTemporary &&
      context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None;
  if ((d.temporary || d.unlogged) && d.object != ObjectKind::Table && !pgTemporaryView &&
      !(g.sqlite && d.object == ObjectKind::View))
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
    const bool nativePg = context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension);
    const bool partitionChild = nativePg && at("PARTITION") && at("OF", 1);
    if (partitionChild) postgresPartitionLink(d, true);
    bool definitionList = false;
    if (!partitionChild && eat("LIKE")) {
      if (!g.mysql)
        fail("CREATE TABLE LIKE is MySQL-specific in this grammar");
      d.likeTable = referencedName(NameCompletionKind::Table);
      return;
    }
    if (!partitionChild && eat("(")) {
      const auto colListBegin = previous().range.begin;
      definitionList=true;
      if (at(")") && !g.postgres && context_.dialect != Dialect::IoTDbTable)
        fail("CREATE TABLE requires a column or constraint");
      if (!at(")")) do {
        const auto elemBegin = current().range.begin;
        bool elemIsConstraint = false;
        if (customInlineIndexAhead()) d.tableIndexes.push_back(customInlineIndex(d));
        else if (g.mysql && (at("INDEX") || at("KEY") || at("FULLTEXT") || at("SPATIAL") || mysqlUniqueIndexAhead() ||
                        (at("UNIQUE") && (at("INDEX",1) || at("KEY",1))))) {
          elemIsConstraint = true;
          d.tableIndexes.push_back(tableIndex(d));
        } else if (!customTableElement(d)) {
          if (constraintStart()) {
            elemIsConstraint = true;
            d.constraints.push_back(constraintSpec());
          } else {
            d.definitions.push_back(columnSpec());
          }
        }
        if (cstRecorder_ && previous().range.end > elemBegin) {
          cstRecorder_->recordSpan(elemIsConstraint ? cst::SyntaxKind::ConstraintDef
                                                    : cst::SyntaxKind::ColumnDef,
                                   {elemBegin, previous().range.end});
        }
      } while (eat(","));
      expect(")");
      if (cstRecorder_ && previous().range.end > colListBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::ColumnDefList,
                                 {colListBegin, previous().range.end});
      }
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
        postgresPartitionSpec(d);
      }
    }
    if (definitionList && context_.dialect == Dialect::SQLServer && context_.options.extension == SqlExtension::None) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
      if (at("ON")) sqlServerTablePlacement(d);
    }
    tableOptions(d);
    if (context_.dialect == Dialect::Oracle && definitionList) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARTITION BY"};
      if (completionNameAhead() && context_.options.extension == SqlExtension::OceanBaseOracle &&
          d.distribution.empty())
        nameCompletionProbe_->keywords.push_back("TABLEGROUP");
      if (at("PARTITION")) oraclePartitionSpec(d);
      if (context_.options.extension == SqlExtension::Dameng) {
        if (at("STORAGE")) customTableOption(d);
        if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("AUTO_INCREMENT");
        damengAutoIncrementOption(d);
        if (at("STORAGE")) customTableOption(d);
        if (d.damengAutoIncrementStart && at("PARTITION"))
          fail("Dameng AUTO_INCREMENT follows the partition layout");
      }
    }
    const bool versionedPartition = context_.dialect == Dialect::MySQL && eat("/*!50100");
    if (versionedPartition || ((context_.dialect == Dialect::MySQL || g.tidb || g.oceanbase) && at("PARTITION"))) {
      if (d.definitions.empty())
        fail("partitioned CREATE TABLE needs declared columns", DiagnosticCode::UnsupportedSyntax);
      mysqlPartition(d);
      if (versionedPartition) expect("*/");
    }
    if (partitionChild) return;
    if (g.postgres && definitionList && (at("AS") || at("SELECT") || at("WITH")))
      fail("PostgreSQL CREATE TABLE AS uses an optional name list, not typed column definitions");
    if (eat("AS") || at("SELECT") || at("WITH")) {
      if (g.sqlserver)
        fail("CREATE TABLE AS SELECT is unavailable in this SQL Server grammar",
             DiagnosticCode::UnsupportedSyntax);
      s.source = storeQuery(select(false, true));
      createTableQueryTail(d);
    } else if (d.definitions.empty() && d.constraints.empty() &&
               !((g.postgres || context_.dialect == Dialect::IoTDbTable) && definitionList))
      fail("CREATE TABLE requires a definition or SELECT");
    return;
  }
  if (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView) {
    viewDefinition(s, d);
    return;
  }
  if (d.object == ObjectKind::Index) {
    const bool yugabyte = context_.options.extension == SqlExtension::YugabyteDb;
    const bool nativeKey = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
                           !d.mysqlSpecialIndex;
    BasicTableIndex<NamePart> keyOptions;
    if ((g.tidb || nativeKey) && eat("USING")) tableIndexMethod(keyOptions);
    if (d.polarDbXIndex && eat("USING")) {
      BasicTableIndex<NamePart> method;
      tableIndexMethod(method);
      d.mysqlIndexMethod = method.method;
    }
    if (isDorisGrammar(context_.options.extension) && completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
    expect("ON");
    d.postgresIndexOnly = g.postgres && eat("ONLY");
    const bool wrapped = d.postgresIndexOnly && eat("(");
    d.indexedTable = referencedName(g.postgres ? NameCompletionKind::IndexRelation : NameCompletionKind::Table);
    if (wrapped) expect(")");
    d.postgresIndexDescendants = g.postgres && !d.postgresIndexOnly && eat("*");
    std::string vectorMethod;
    if (g.postgres && eat("USING")) {
      const bool native = context_.model.sourceProfile() == DialectProfile{Dialect::PostgreSQL};
      if (native && completionNameAhead())
        nameCompletionProbe_->postgresIndexChoices = {"btree", "hash", "gist", "spgist", "gin", "brin",
                                                       "hnsw", "ivfflat"};
      d.indexMethod.push_back(namePart());
      if (native) {
        const auto &part = d.indexMethod.front();
        const auto method = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
        if (method == "hnsw" || method == "ivfflat") vectorMethod = method;
      }
    }
    expect("(");
    bool hasArray = false;
    do {
      if (yugabyte && yugabyteHashIndexGroup(d)) continue;
      syntaxNode();
      StandaloneIndexElement<QualifiedName> key;
      if (g.mysql) {
        static_cast<IndexElement &>(key) = mysqlIndexKey(d, d.mysqlSpecialIndex.has_value(), false, hasArray);
        hasArray = hasArray || bool(key.mysqlArray);
        d.keys.push_back(std::move(key));
        continue;
      }
      if (g.sqlserver) {
        const auto column=namePart();
        key.expression=node({ExprKind::Name,column.range,"",{column},{}});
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
          key.collation = collationName();
          key.collationOrigin.end = previous().range.end;
        }
        if (!vectorMethod.empty() && completionNameAhead())
          for (const auto &candidate : postgresVectorClasses)
            if (vectorMethod == "hnsw" || candidate.ivfflat)
              nameCompletionProbe_->postgresIndexChoices.emplace_back(candidate.name);
        // These are ordering keywords even where they qualify as PG names.
        if (!at("ASC") && !at("DESC") && !at("NULLS") && !(yugabyte && at("HASH")) && nameToken()) {
          key.operatorClass = qualifiedName();
          if (key.operatorClass.size() > 2) fail("operator class allows only a schema qualifier");
          if (at("(")) key.operatorClassOptions = postgresIndexOptions(false);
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
      if (eat("NULLS")) {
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
      oracleIndexDdl(d, OracleIndexOperation::Create);
      return;
    }
    if (d.mysqlSpecialIndex) mysqlSpecialIndexOptions(*d.mysqlSpecialIndex);
    if (g.oceanbase && (at("LOCAL") || at("GLOBAL"))) {
      d.indexScope = eat("LOCAL") ? IndexScope::Local : IndexScope::Global;
      if (d.indexScope == IndexScope::Global) expect("GLOBAL");
    }
    if (g.mysql && !g.tidb && !nativeKey && !isOlapExtension(context_.options.extension))
      d.mysqlIndexVisibility = mysqlIndexVisibility(false, !d.mysqlSpecialIndex);
    if (g.oceanbase && !d.mysqlIndexVisibility && d.indexScope == IndexScope::Unspecified && completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      choices.insert(choices.end(), {"LOCAL", "GLOBAL"});
    }
    if ((g.sqlserver || g.postgres) && eat("INCLUDE")) {
      if (g.postgres && !context_.options.postgresAtLeast(11))
        fail("INCLUDE requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedSyntax);
      columnList(d.includeColumns);
    }
    if (g.postgres) {
      if (eat("NULLS")) {
        if (!context_.options.postgresAtLeast(15))
          fail("NULLS DISTINCT/NOT DISTINCT requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedSyntax);
        d.postgresIndexNullsDistinct = !eat("NOT");
        expect("DISTINCT");
      }
      if (eat("WITH")) d.postgresIndexStorage = postgresIndexOptions(true, vectorMethod);
      if (eat("TABLESPACE")) {
        auto tablespace = namePart();
        d.tablespace = canonicalIdentifier(context_.dialect, context_.ast.identifier(tablespace.identifier), tablespace.quoted);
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
    } else if (eat("WHERE")) {
      if (!g.postgres && !g.sqlserver && !g.sqlite)
        fail("partial indexes are unavailable in this dialect");
      d.predicate = expression();
      requireScalar(d.predicate);
      if (g.sqlserver && !validSqlServerIndexFilter(d.predicate,
          [&](ExprId id)->const Expr & {return context_.ast.expression(id);}))
        fail("SQL Server filtered indexes require column predicates joined by AND and literal comparison values with at most one CAST/CONVERT");
    }
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None)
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
void Parser::alterDdl(Statement &s, DdlSyntax &d) {
  const auto g = ddlGrammar();
  const bool hsql = context_.dialect == Dialect::HsqlDb;
  const bool maria = context_.dialect == Dialect::MariaDB;
  const bool indexAlter = hasFeatureGrammar({context_.dialect, context_.options.extension},
                                          SqlFeature::MySqlAlterIndex);
  const bool viewDefinitionSupported = g.sqlserver || g.oceanbase ||
      context_.dialect == Dialect::MySQL || maria;
  if (viewDefinitionSupported) mysqlViewHeader(d, true);
  if (viewDefinitionSupported && eat("VIEW")) {
    d.object = ObjectKind::View;
    d.name = referencedName(NameCompletionKind::View);
    if (d.name.size() > 2 || (g.sqlserver && context_.ast.identifier(d.name.back().identifier).find('#') == 0))
      fail("ALTER VIEW requires a non-temporary name with at most one qualifier");
    viewDefinition(s, d);
    return;
  }
  if (eat("TEMPORARY")) {
    if (!g.mysql)
      fail("DROP TEMPORARY is MySQL-specific");
    d.temporary = true;
  }
  const bool foreignTable = context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("FOREIGN") && at("TABLE", 1);
  if (foreignTable) {
    take();
    d.postgresForeignTable = std::make_shared<BasicPgForeignTable<NamePart, QualifiedName>>();
  }
  d.object = objectKind();
  if (context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None &&
      d.object == ObjectKind::Table && !foreignTable && at("ALL")) {
    postgresMoveAllTables(d);
    return;
  }
  alterDialectPrefix(d);
  ifExists(d);
  if ((g.sqlite &&
       (d.object == ObjectKind::Schema || d.object == ObjectKind::Database ||
        d.object == ObjectKind::Sequence)) ||
      (g.oracle && d.object == ObjectKind::Schema) ||
      (g.mysql && d.object == ObjectKind::Sequence &&
       context_.dialect != Dialect::MariaDB && context_.dialect != Dialect::OceanBase))
    fail("object kind is unavailable for ALTER in this dialect");
  if (d.ifExists && !g.postgres && !g.oracle &&
      !(g.h2 && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)) &&
      !(context_.dialect == Dialect::Trino && d.object == ObjectKind::MaterializedView) &&
      !(maria && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)))
    fail("ALTER IF EXISTS is unavailable for this object in this dialect");
  if (context_.dialect == Dialect::PostgreSQL &&
      ((usesCoreSqlGrammar(context_.options.extension) &&
        (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)) ||
       (context_.options.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database))) {
    postgresAlterNamespace(d);
    return;
  }
  if (g.sqlserver && d.object == ObjectKind::Index) {
    sqlServerAlterIndex(d);
    return;
  }
  const bool scopedAlter = context_.dialect == Dialect::PostgreSQL && d.object == ObjectKind::Table &&
                           usesCoreSqlGrammar(context_.options.extension);
  const bool only = scopedAlter && eat("ONLY");
  const bool wrapped = only && eat("(");
  const bool nativeOracleIndex = g.oracle && d.object == ObjectKind::Index &&
      context_.options.extension == SqlExtension::None;
  d.name = referencedName(nativeOracleIndex ? NameCompletionKind::OracleIndexName : ddlNameCompletionKind(d.object));
  if (alterDialectDdl(s, d)) return;
  if (d.object == ObjectKind::Type) {
    if (g.sqlserver)
      fail("SQL Server does not support ALTER TYPE");
    postgresAlterType(d);
    return;
  }
  if (foreignTable && d.name.size() > 2) fail("a foreign table allows at most one schema qualifier");
  if (nativeOracleIndex) {
    oracleIndexDdl(d, OracleIndexOperation::Attributes);
    return;
  }
  if (d.object == ObjectKind::TableGroup) {
    if (d.name.size() != 1) fail("TABLEGROUP names are unqualified");
    if (!at("SHARDING"))
      fail("the supported ALTER TABLEGROUP form requires SHARDING", DiagnosticCode::UnsupportedSyntax);
    tableGroupSharding(d);
    return;
  }
  if (g.oracle && context_.options.extension == SqlExtension::None &&
      (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView)) {
    oracleAlterView(d);
    return;
  }
  if (context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None &&
      d.object == ObjectKind::View) {
    postgresAlterView(d);
    return;
  }
  if (wrapped) expect(")");
  if (only) d.postgresAlterScope = PgAlterTableScope::Only;
  else if (scopedAlter && eat("*")) d.postgresAlterScope = PgAlterTableScope::Descendants;
  if (d.object == ObjectKind::Sequence) {
    if (g.sqlserver && d.name.size()>2)
      fail("SQL Server sequence names permit at most a schema qualifier");
    sequenceOptions(d,true);
    return;
  }
  if (d.object != ObjectKind::Table)
    fail("ALTER for this object is not implemented yet",
         DiagnosticCode::UnsupportedSyntax);
  if (scopedAlter && !foreignTable && (at("ATTACH") || at("DETACH"))) {
    postgresPartitionLink(d, false);
    return;
  }
  if (context_.dialect == Dialect::Oracle && oraclePartitionAlter(d)) return;
  if (distributionOption(d, true)) return;
  if (tiDbTtlOption(d, true)) {
    if (!d.tiDbTtl->remove) {
      while (tiDbTtlOption(d, true)) {}
      noteTiDbTtlOptions(d);
    }
    return;
  }
  const bool damengTableMaintenance = g.oracle && context_.options.extension == SqlExtension::Dameng;
  const bool oracleTableMaintenance = g.oracle && (context_.options.extension == SqlExtension::None ||
                                                  damengTableMaintenance);
  if (oracleTableMaintenance && completionNameAhead()) {
    auto &choices = nameCompletionProbe_->keywords;
    choices.insert(choices.end(), {"MODIFY", "MODIFY CONSTRAINT", "ENABLE CONSTRAINT", "DISABLE CONSTRAINT"});
    if (damengTableMaintenance) choices.emplace_back("ALTER COLUMN");
    else choices.insert(choices.end(), {"MODIFY PRIMARY KEY", "MODIFY UNIQUE"});
  }
  const bool postgresTableMaintenance = context_.dialect == Dialect::PostgreSQL &&
      context_.options.extension == SqlExtension::None;
  const bool sqlServerTableMaintenance = g.sqlserver && context_.options.extension == SqlExtension::None;
  const bool nativeMySql = context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None;
  if (sqlServerTableMaintenance && at("SWITCH")) {
    sqlServerTableSwitch(d);
    return;
  }
  const bool guardedAdd = at("WITH") && (at("CHECK", 1) || at("NOCHECK", 1)) && at("ADD", 2);
  if (sqlServerTableMaintenance && (guardedAdd || (at("ADD") && !at("COLUMN", 1)))) {
    bool validate = false;
    if (guardedAdd) {
      take();
      validate = eat("CHECK");
      if (!validate) expect("NOCHECK");
    }
    expect("ADD");
    do {
      syntaxNode();
      auto &added = d.actions.emplace_back();
      added.origin.begin = current().range.begin;
      if (guardedAdd) {
        auto &mode = added.tableConstraintMode.emplace();
        mode.enabled = true;
        mode.validateExisting = validate;
      }
      if (constraintStart()) {
        added.kind = AlterKind::AddConstraint;
        added.constraint = constraintSpec();
      } else {
        added.kind = AlterKind::AddColumn;
        added.column = columnSpec();
      }
      added.origin.end = previous().range.end;
    } while (eat(","));
    return;
  }
  if (sqlServerTableMaintenance && at("DROP") &&
      !at("INDEX", 1) && !at("PERIOD", 1) && !at("PRIMARY", 1)) {
    take();
    auto kind = AlterKind::DropConstraint;
    do {
      syntaxNode();
      auto &item = d.actions.emplace_back();
      item.origin.begin = current().range.begin;
      const bool column = eat("COLUMN");
      const bool constraint = !column && eat("CONSTRAINT");
      if (column) kind = AlterKind::DropColumn;
      else if (constraint) kind = AlterKind::DropConstraint;
      item.kind = kind;
      if (at("IF")) {
        if (!column && !constraint)
          fail("IF EXISTS requires an explicit COLUMN or CONSTRAINT");
        if (!context_.options.sqlServerAtLeast(13))
          fail("guarded ALTER TABLE DROP requires SQL Server 2016 or later", DiagnosticCode::UnsupportedVersion);
        take();
        expect("EXISTS");
        item.ifExists = true;
      }
      if (completionNameAhead() && kind == AlterKind::DropColumn) noteTableColumn(d.name);
      item.name = namePart();
      if (at(".")) fail("ALTER TABLE DROP names must be unqualified");
      item.origin.end = previous().range.end;
    } while (eat(","));
    return;
  }
  do {
    if (mysqlPartitionAlter(d, !d.actions.empty() || !d.mysqlAlterDirectives.empty())) return;
    syntaxNode();
    if (mysqlAlterDirective(d)) continue;
    if (g.mysql && at("COMMENT")) {
      if (d.tableComment) fail("duplicate ALTER TABLE comment");
      mysqlEngineOrCommentOption(d);
      continue;
    }
    if (alterDialectTableOption(d)) {
      while (alterDialectTableOption(d)) {}
      continue;
    }
    BasicAlterAction<NamePart, QualifiedName> action;
    action.origin.begin = current().range.begin;
    const bool rowSecurity = g.postgres && usesCoreSqlGrammar(context_.options.extension) &&
        (((at("ENABLE") || at("DISABLE") || at("FORCE")) && at("ROW", 1)) ||
         (at("NO") && at("FORCE", 1) && at("ROW", 2)));
    if (foreignTable && at("OPTIONS")) {
      action.kind = AlterKind::PostgresForeignOptions;
      action.postgresForeignOptions = postgresForeignOptions(true);
    } else if (rowSecurity) {
      if (eat("ENABLE")) action.kind = AlterKind::EnableRowSecurity;
      else if (eat("DISABLE")) action.kind = AlterKind::DisableRowSecurity;
      else if (eat("FORCE")) action.kind = AlterKind::ForceRowSecurity;
      else {
        expect("NO");
        expect("FORCE");
        action.kind = AlterKind::NoForceRowSecurity;
      }
      expect("ROW");
      expect("LEVEL");
      expect("SECURITY");
    } else if (alterDialectTableAction(d, action) || postgresTableControl(d, action)) {
      // The dialect owns the native action and has recorded its details.
    } else if (nativeMySql && mysqlTableMaintenance(action)) {
      // The MySQL frontend recorded a table-wide storage action.
    } else if (nativeMySql && (at("ALTER") || at("DROP")) && (at("CHECK", 1) || at("CONSTRAINT", 1))) {
      const bool generic = at("CONSTRAINT", 1);
      if (!context_.options.mySqlAtLeast(8, 0, generic ? 19 : 16))
        fail(generic ? "generic constraint maintenance requires MySQL 8.0.19 or later" :
                       "CHECK maintenance requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
      const bool setEnforcement = eat("ALTER");
      if (!setEnforcement) expect("DROP");
      expect(generic ? "CONSTRAINT" : "CHECK");
      if (generic) action.kind = setEnforcement ? AlterKind::MySqlSetConstraintEnforcement : AlterKind::DropConstraint;
      else action.kind = setEnforcement ? AlterKind::MySqlSetCheckEnforcement : AlterKind::MySqlDropCheck;
      action.name = namePart();
      if (setEnforcement) {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"ENFORCED", "NOT ENFORCED"};
        const bool enforced = !eat("NOT");
        expect("ENFORCED");
        action.checkEnforced = enforced;
      }
    } else if (oracleTableMaintenance && at("MODIFY") &&
               (at("CONSTRAINT", 1) || (!damengTableMaintenance && (at("PRIMARY", 1) || at("UNIQUE", 1))))) {
      oracleModifyConstraint(d, action);
      if (!d.actions.empty() || at(","))
        fail("MODIFY CONSTRAINT must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if ((oracleTableMaintenance || postgresTableMaintenance) && at("RENAME") && at("CONSTRAINT", 1)) {
      take();
      take();
      action.kind = AlterKind::RenameConstraint;
      action.name = namePart();
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect("TO");
      action.newName = namePart();
      if (!d.actions.empty() || at(","))
        fail("RENAME CONSTRAINT must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (sqlServerTableMaintenance &&
               (((at("CHECK") || at("NOCHECK")) && at("CONSTRAINT", 1)) ||
                (at("WITH") && (at("CHECK", 1) || at("NOCHECK", 1)) && !at("ADD", 2)))) {
      action.kind = AlterKind::TableConstraintMode;
      auto &mode = action.tableConstraintMode.emplace();
      if (eat("WITH")) {
        mode.validateExisting = eat("CHECK");
        if (!*mode.validateExisting) expect("NOCHECK");
      }
      mode.enabled = eat("CHECK");
      if (!mode.enabled) expect("NOCHECK");
      expect("CONSTRAINT");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ALL"};
      if (!eat("ALL")) do {
        syntaxNode();
        mode.names.push_back(namePart());
        if (at(".")) fail("ALTER TABLE constraint names must be unqualified");
      } while (eat(","));
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE constraint control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (oracleTableMaintenance && (at("ENABLE") || at("DISABLE")) &&
               (at("CONSTRAINT", 1) || at("VALIDATE", 1) || at("NOVALIDATE", 1))) {
      action.kind = AlterKind::TableConstraintMode;
      auto &mode = action.tableConstraintMode.emplace();
      const bool dameng = context_.options.extension == SqlExtension::Dameng;
      mode.enabled = eat("ENABLE");
      if (!mode.enabled) expect("DISABLE");
      const auto validation = [&]() -> std::optional<bool> {
        if (eat("VALIDATE")) return true;
        if (eat("NOVALIDATE")) return false;
        return {};
      };
      if (!dameng) mode.validateExisting = validation();
      expect("CONSTRAINT");
      mode.names.push_back(namePart());
      if (dameng) {
        mode.validateExisting = validation();
        if (!mode.enabled && mode.validateExisting == true)
          fail("Dameng does not support disabling a constraint with VALIDATE", DiagnosticCode::InvalidQueryShape);
      }
      if (!mode.enabled && eat("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (!mode.enabled && dameng && eat("RESTRICT")) action.dropBehavior = DropBehavior::Restrict;
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE constraint control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (nativeMySql && (at("ENABLE") || at("DISABLE")) && at("KEYS", 1)) {
      action.kind = AlterKind::MySqlIndexKeysMode;
      action.mysqlIndexKeysEnabled = eat("ENABLE");
      if (!*action.mysqlIndexKeysEnabled) expect("DISABLE");
      expect("KEYS");
    } else if ((at("ENABLE") || at("DISABLE")) &&
               ((oracleTableMaintenance && (at("ALL", 1) || at("TRIGGER", 1))) ||
                (sqlServerTableMaintenance && at("TRIGGER", 1)))) {
      action.kind = AlterKind::TableTriggerMode;
      auto &mode = action.tableTriggerMode.emplace();
      mode.enabled = eat("ENABLE");
      if (!mode.enabled) expect("DISABLE");
      if (g.oracle) {
        expect("ALL");
        expect("TRIGGERS");
      } else {
        expect("TRIGGER");
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"ALL"};
        if (!eat("ALL")) do {
          syntaxNode();
          mode.names.push_back(namePart());
          if (at(".")) fail("ALTER TABLE trigger names must be unqualified");
        } while (eat(","));
      }
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE trigger control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (g.mysql && !isOlapExtension(context_.options.extension) &&
               at("ADD") && (at("FULLTEXT", 1) || at("SPATIAL", 1))) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = tableIndex(d);
    } else if (at("ADD") && customInlineIndexAhead(1)) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = customInlineIndex(d);
      if (action.index->doris) action.ifNotExists = action.index->doris->ifNotExists;
    } else if (indexAlter && at("ADD") &&
        (at("INDEX", 1) || at("KEY", 1) || mysqlUniqueIndexAhead(1) ||
         (at("UNIQUE", 1) && (at("INDEX", 2) || at("KEY", 2))))) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = tableIndex(d, &action.ifNotExists);
    } else if ((indexAlter && (at("DROP") || at("RENAME") || at("ALTER")) &&
                (at("INDEX", 1) || at("KEY", 1))) ||
               (isOlapExtension(context_.options.extension) && at("DROP") && at("INDEX", 1))) {
      const bool rename = at("RENAME"), visibility = at("ALTER");
      take();
      if (visibility && !maria) expect("INDEX");
      else take();
      action.kind = visibility ? AlterKind::SetIndexVisibility :
                    rename ? AlterKind::RenameIndex : AlterKind::DropIndex;
      const bool guard = mysqlAlterIndexGuard(context_.dialect, action.kind) ||
          (isDorisGrammar(context_.options.extension) && action.kind == AlterKind::DropIndex);
      if (at("IF")) {
        if (!guard) fail("index IF EXISTS is unavailable for this ALTER TABLE action",
                         DiagnosticCode::UnsupportedSyntax);
        take();
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
        expect("EXISTS");
        action.ifExists = true;
      }
      if (completionNameAhead()) {
        noteTableColumn(d.name);
        nameCompletionProbe_->kind = NameCompletionKind::MySqlAlterIndexName;
        if (guard && !action.ifExists) nameCompletionProbe_->keywords = {"IF EXISTS"};
      }
      action.name = namePart();
      if (rename) {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
        expect("TO");
        action.newName = namePart();
      }
      if (visibility) action.indexVisibility = mysqlIndexVisibility(true);
    } else if (isDorisGrammar(context_.options.extension) && at("ORDER")) {
      action.kind = AlterKind::DorisColumnOrder;
    } else if (eat("ADD")) {
      const bool columnKeyword = eat("COLUMN");
      if (eat("IF")) {
        if (!g.postgres && !maria && !g.h2 && !damengTableMaintenance && !(g.tidb && columnKeyword))
          fail("ADD COLUMN IF NOT EXISTS is unavailable here in this dialect");
        expect("NOT");
        expect("EXISTS");
        action.ifNotExists = true;
      }
      if (eat("(")) {
        if (action.ifNotExists && !damengTableMaintenance)
          fail("guarded grouped ADD columns are not implemented",
               DiagnosticCode::UnsupportedSyntax);
        if (!g.oracle && !g.mysql)
          fail("grouped ADD columns are unavailable in this dialect");
        const auto groupStart = d.actions.size();
        do {
          syntaxNode();
          BasicAlterAction<NamePart, QualifiedName> grouped;
          grouped.origin.begin = current().range.begin;
          grouped.ifNotExists = action.ifNotExists;
          if (constraintStart()) {
            if (isDorisGrammar(context_.options.extension)) fail("Doris grouped ADD accepts only column definitions");
            if (grouped.ifNotExists) fail("guarded ADD only accepts column definitions");
            grouped.kind = AlterKind::AddConstraint;
            grouped.constraint = constraintSpec();
          } else {
            grouped.kind = AlterKind::AddColumn;
            grouped.column = columnSpec();
          }
          grouped.origin.end = previous().range.end;
          d.actions.push_back(std::move(grouped));
        } while (eat(","));
        expect(")");
        if (isDorisGrammar(context_.options.extension)) {
          auto &first = d.actions[groupStart];
          dorisColumnChange(d.name, first, SourceRange{first.origin.begin, d.actions.back().origin.end});
          // One shared suffix for the group, even for large PROPERTIES lists.
          for (auto i = groupStart + 1; i < d.actions.size(); ++i) d.actions[i].dorisChange = first.dorisChange;
        }
        continue;
      }
      if (constraintStart()) {
        if (action.ifNotExists)
          fail("ADD COLUMN IF NOT EXISTS requires a column declaration");
        action.kind = AlterKind::AddConstraint;
        action.constraint = constraintSpec();
        if (postgresTableMaintenance && at("NOT") && at("VALID", 1)) {
          const auto kind = action.constraint->kind;
          if (kind != ConstraintKind::Check && kind != ConstraintKind::ForeignKey)
            fail("NOT VALID requires a CHECK or FOREIGN KEY constraint", DiagnosticCode::InvalidQueryShape);
          if (!context_.options.postgresAtLeast(9))
            fail("NOT VALID requires PostgreSQL 9 or later", DiagnosticCode::UnsupportedVersion);
          const auto begin = take().range.begin;
          expect("VALID");
          action.postgresNotValid = SourceRange{begin, previous().range.end};
        }
      } else {
        action.kind = AlterKind::AddColumn;
        action.column = columnSpec(false, foreignTable);
      }
    } else if (eat("DROP")) {
      if (eat("CONSTRAINT")) {
        action.kind = AlterKind::DropConstraint;
        if ((postgresTableMaintenance || context_.options.extension == SqlExtension::AuroraDsql) && eat("IF")) {
          expect("EXISTS");
          action.ifExists = true;
        }
        action.name = namePart();
      } else if (at("PRIMARY") || (nativeMySql && at("FOREIGN")) ||
                 (oracleTableMaintenance && context_.options.extension == SqlExtension::None && at("UNIQUE"))) {
        action.kind = AlterKind::DropConstraint;
        auto &key = action.constraint.emplace();
        if (eat("PRIMARY")) {
          if (!g.mysql && !oracleTableMaintenance)
            fail("DROP PRIMARY KEY is unavailable in this dialect");
          expect("KEY");
          key.kind = ConstraintKind::PrimaryKey;
        } else if (eat("FOREIGN")) {
          expect("KEY");
          key.kind = ConstraintKind::ForeignKey;
          action.name = namePart();
        } else {
          expect("UNIQUE");
          key.kind = ConstraintKind::Unique;
          columnList(key.columns);
        }
      } else {
        eat("COLUMN");
        action.kind = AlterKind::DropColumn;
        if (eat("IF")) {
          expect("EXISTS");
          if (!g.postgres && !g.sqlserver && !maria && !g.tidb && !g.h2 && !damengTableMaintenance)
            fail("DROP COLUMN IF EXISTS is unavailable in this dialect");
          action.ifExists = true;
        }
        if (isDorisGrammar(context_.options.extension)) noteTableColumn(d.name);
        action.name = namePart();
      }
    } else if (eat("RENAME")) {
      if (g.sqlserver)
        fail("SQL Server uses sp_rename rather than ALTER TABLE RENAME",
             DiagnosticCode::UnsupportedSyntax);
      if (eat("COLUMN") || (g.postgres && !at("TO"))) {
        action.kind = AlterKind::RenameColumn;
        action.name = namePart();
        expect("TO");
        action.newName = namePart();
      } else {
        action.kind = AlterKind::RenameTable;
        expect("TO");
        action.newName = namePart();
      }
    } else if (eat("MODIFY")) {
      if (oracleTableMaintenance && completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        choices.emplace_back("CONSTRAINT");
        if (!damengTableMaintenance) choices.insert(choices.end(), {"PRIMARY KEY", "UNIQUE"});
      }
      if (!g.mysql && !g.oracle)
        fail("MODIFY COLUMN is unavailable in this dialect");
      eat("COLUMN");
      action.kind = AlterKind::ModifyColumn;
      action.ifExists = mysqlColumnReplacementGuard();
      if (eat("(")) {
        if (!g.oracle)
          fail("grouped MODIFY is Oracle-specific in this baseline");
        do {
          syntaxNode();
          BasicAlterAction<NamePart, QualifiedName> grouped;
          grouped.kind = AlterKind::ModifyColumn;
          grouped.origin.begin = current().range.begin;
          grouped.column = columnSpec(true);
          grouped.origin.end = previous().range.end;
          d.actions.push_back(std::move(grouped));
        } while (eat(","));
        expect(")");
        continue;
      }
      if (isDorisGrammar(context_.options.extension) ||
          hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlColumnPlacement)) noteTableColumn(d.name);
      action.column = columnSpec(g.oracle);
    } else if (eat("CHANGE")) {
      if (!g.mysql)
        fail("CHANGE COLUMN is MySQL-specific");
      eat("COLUMN");
      action.kind = AlterKind::ChangeColumn;
      action.ifExists = mysqlColumnReplacementGuard();
      if (hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlColumnPlacement)) noteTableColumn(d.name);
      action.name = namePart();
      action.column = columnSpec();
    } else if (eat("ALTER")) {
      eat("COLUMN");
      if (g.h2 && eat("IF")) {
        expect("EXISTS");
        action.ifExists = true;
      }
      if (foreignTable || damengTableMaintenance || g.h2 || hsql ||
          (g.mysql && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::InvisibleColumns)))
        noteTableColumn(d.name);
      action.name = namePart();
      if (foreignTable && completionNameAhead()) nameCompletionProbe_->keywords = {"OPTIONS", "TYPE", "SET", "DROP"};
      if (foreignTable && at("OPTIONS")) {
        action.kind = AlterKind::PostgresForeignOptions;
        action.postgresForeignOptions = postgresForeignOptions(true);
      } else if (g.sqlserver) {
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
        if (eat("NOT")) {
          expect("NULL");
          action.nullable = false;
        } else if (eat("NULL"))
          action.nullable = true;
      } else if (at("TYPE") || ((g.postgres || g.h2 || hsql) && at("SET") && at("DATA", 1))) {
        if (hsql && at("TYPE")) fail("HyperSQL uses SET DATA TYPE to change a column type");
        if (!g.postgres && !g.h2 && !hsql)
          fail("ALTER COLUMN TYPE is unavailable in this dialect");
        if (eat("SET"))
          expect("DATA");
        expect("TYPE");
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
        if (eat("USING")) {
          if (hsql) fail("HyperSQL SET DATA TYPE does not accept USING");
          action.value = expression();
        }
      } else if ((g.h2 || hsql || damengTableMaintenance) && eat("RENAME")) {
        action.kind = AlterKind::RenameColumn;
        expect("TO");
        action.newName = namePart();
      } else if (eat("SET")) {
        const bool setVisibility = g.mysql && context_.dialect != Dialect::MariaDB;
        if (setVisibility && completionNameAhead() &&
            featureStatus(context_.dialect, context_.options, SqlFeature::InvisibleColumns) == FeatureStatus::Available)
          nameCompletionProbe_->columnVisibility = true;
        if (damengTableMaintenance && completionNameAhead())
          nameCompletionProbe_->keywords = {"DEFAULT", "DEFAULT ON NULL", "NULL", "NOT NULL", "VISIBLE", "NOT VISIBLE"};
        if (alterColumnTypeOption(action)) {
          // The dialect has recorded its native ALTER COLUMN SET option.
        } else if (damengTableMaintenance && (at("VISIBLE") || (at("NOT") && at("VISIBLE", 1)))) {
          const auto begin = current().range.begin;
          const bool visible = !eat("NOT");
          expect("VISIBLE");
          action.kind = AlterKind::SetColumnVisibility;
          action.columnVisibility = ColumnVisibility{visible, {begin, previous().range.end}};
        } else if (setVisibility && (at("VISIBLE") || at("INVISIBLE"))) {
          action.kind = AlterKind::SetColumnVisibility;
          action.columnVisibility = columnVisibility();
        } else if (eat("DEFAULT")) {
          action.kind = AlterKind::SetDefault;
          if (damengTableMaintenance && completionNameAhead())
            nameCompletionProbe_->keywords = {"ON NULL"};
          if (damengTableMaintenance && eat("ON")) {
            expect("NULL");
            action.defaultOnNull = true;
          }
          action.defaultParenthesized = (context_.dialect == Dialect::MySQL || g.tidb) && eat("(");
          action.value = expression();
          if (action.defaultParenthesized) expect(")");
          if (g.tidb && !action.defaultParenthesized) {
            const auto &value=context_.ast.expression(action.value);
            const bool literal=value.kind==ExprKind::Number || value.kind==ExprKind::String ||
              value.kind==ExprKind::Null || value.kind==ExprKind::Boolean;
            const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
              (value.value=="+" || value.value=="-") && context_.ast.expression(value.operands.front()).kind==ExprKind::Number;
            if (!literal && !signedNumber)
              fail("TiDB ALTER COLUMN DEFAULT expressions require parentheses");
          }
        } else if (eat("EXPRESSION")) {
          const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresSetGenerationExpression);
          if (status == FeatureStatus::Unavailable)
            fail("SET EXPRESSION requires native PostgreSQL syntax", DiagnosticCode::UnsupportedSyntax);
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("SET EXPRESSION requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
          action.kind = AlterKind::SetGenerationExpression;
          expect("AS");
          expect("(");
          action.value = expression();
          requireScalar(action.value);
          expect(")");
        } else if ((g.h2 || damengTableMaintenance) && eat("NULL")) {
          action.kind = AlterKind::DropNotNull;
        } else {
          expect("NOT");
          expect("NULL");
          if (!g.postgres && !g.h2 && !hsql && !damengTableMaintenance)
            fail("SET NOT NULL is unavailable in this dialect");
          action.kind = AlterKind::SetNotNull;
        }
      } else if (eat("DROP")) {
        if (eat("DEFAULT"))
          action.kind = AlterKind::DropDefault;
        else if (eat("EXPRESSION")) {
          const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresDropGenerationExpression);
          if (status == FeatureStatus::Unavailable && !g.h2)
            fail("DROP EXPRESSION is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("DROP EXPRESSION requires PostgreSQL 13 or later", DiagnosticCode::UnsupportedVersion);
          action.kind = AlterKind::DropGenerationExpression;
          if (eat("IF")) {
            expect("EXISTS");
            action.ifExists = true;
          }
        } else {
          expect("NOT");
          expect("NULL");
          if (!g.postgres && !g.h2 && !hsql)
            fail("DROP NOT NULL is unavailable in this dialect");
          action.kind = AlterKind::DropNotNull;
        }
      } else if (g.h2 && typeNameToken()) {
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
      } else
        fail("expected ALTER COLUMN action");
    } else
      fail("unsupported ALTER TABLE action", DiagnosticCode::UnsupportedSyntax);
    if (isDorisGrammar(context_.options.extension))
      dorisColumnChange(d.name, action);
    else if (g.mysql)
      mysqlColumnPlacement(d.name, action);
    if (foreignTable) {
      switch (action.kind) {
      case AlterKind::AddColumn:
        if (action.column->identity != IdentityKind::None ||
            std::any_of(action.column->constraints.begin(), action.column->constraints.end(),
                        [](const auto &constraint) { return constraint.kind != ConstraintKind::Check; }))
          fail("this column constraint cannot be added to a PostgreSQL foreign table", DiagnosticCode::InvalidQueryShape);
        break;
      case AlterKind::AddConstraint:
        if (action.constraint->kind != ConstraintKind::Check)
          fail("only CHECK is modeled for adding a foreign table constraint", DiagnosticCode::UnsupportedSyntax);
        break;
      case AlterKind::AlterType:
        if (action.value) fail("ALTER FOREIGN TABLE type changes do not accept USING");
        break;
      case AlterKind::RenameColumn:
      case AlterKind::RenameTable:
        if (!d.actions.empty() || at(",")) fail("foreign table rename must be a separate statement");
        break;
      case AlterKind::DropColumn:
      case AlterKind::SetDefault:
      case AlterKind::DropDefault:
      case AlterKind::SetNotNull:
      case AlterKind::DropNotNull:
      case AlterKind::DropConstraint:
      case AlterKind::ValidateConstraint:
      case AlterKind::PostgresTriggerMode:
      case AlterKind::PostgresForeignOptions: break;
      default: fail("ALTER action is not supported for PostgreSQL foreign tables", DiagnosticCode::UnsupportedSyntax);
      }
    }
    if (oracleTableMaintenance && action.kind == AlterKind::DropConstraint) {
      const bool dameng = context_.options.extension == SqlExtension::Dameng;
      if (eat("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (at("RESTRICT")) {
        if (!dameng) fail("Oracle DROP CONSTRAINT does not accept RESTRICT");
        take();
        action.dropBehavior = DropBehavior::Restrict;
      }
      const bool hasIndexDisposition = at("KEEP") || (at("DROP") && at("INDEX", 1));
      if (hasIndexDisposition && (!dameng || action.name)) {
        if (action.dropBehavior == DropBehavior::Restrict)
          fail("RESTRICT cannot be combined with an index disposition", DiagnosticCode::InvalidQueryShape);
        action.constraintIndexDrop = eat("KEEP") ? ConstraintIndexDrop::Keep : ConstraintIndexDrop::Drop;
        if (action.constraintIndexDrop == ConstraintIndexDrop::Drop) expect("DROP");
        expect("INDEX");
      }
      if (!dameng && at("ONLINE")) {
        if (!context_.options.oracleAtLeast(12))
          fail("online constraint drops require Oracle Database 12c or later", DiagnosticCode::UnsupportedVersion);
        if (!d.actions.empty() || at(",", 1) || at("DROP", 1))
          fail("an online constraint drop must be a separate statement", DiagnosticCode::InvalidQueryShape);
        take();
        action.oracleConstraintDropOnline = true;
      }
    } else if (eat("CASCADE")) {
      if (!(g.postgres && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint)) &&
          !(damengTableMaintenance && action.kind == AlterKind::DropColumn))
        fail("CASCADE is unavailable for this ALTER action");
      action.dropBehavior = DropBehavior::Cascade;
    } else if (eat("RESTRICT")) {
      if (!(g.postgres && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint)) &&
          !(damengTableMaintenance && action.kind == AlterKind::DropColumn))
        fail("RESTRICT is unavailable for this ALTER action");
      action.dropBehavior = DropBehavior::Restrict;
    }
    action.origin.end = previous().range.end;
    d.actions.push_back(std::move(action));
    if (g.h2 && at(",")) fail("H2 ALTER TABLE requires separate statements for multiple actions");
  } while (eat(","));
  mysqlPartitionAlter(d);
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
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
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
    const auto start = cursor_;
    const bool mayHaveName = nameToken();
    noteType(argument.mode);
    argument.type = typeSpec();
    if (mayHaveName && !at(",") && !at(")") && !at("%")) {
      cursor_ = start;
      argument.name = namePart();
      if (argument.mode == RoutineIdentityMode::Implicit) argument.mode = mode();
      noteType(argument.mode);
      argument.type = typeSpec();
    }
    if (eat("%")) {
      const auto &anchor = argument.type.name;
      if (nameCompletionProbe_ && anchor.size() > 1 &&
          anchor.back().range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        nameCompletionProbe_->routineIdentity.reset();
        for (auto owner = anchor.begin(); owner != anchor.end() - 1; ++owner)
          nameCompletionProbe_->columnTable.push_back(spelling(*owner));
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
void Parser::dropDdl(DdlSyntax &d) {
  const auto g = ddlGrammar();
  if (isOlapExtension(context_.options.extension) && eat("MATERIALIZED")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"VIEW"};
    expect("VIEW");
    d.object = ObjectKind::MaterializedView;
    ifExists(d);
    d.name = referencedName(NameCompletionKind::MaterializedView);
    if (d.name.size() > 2 || at(","))
      fail("DROP MATERIALIZED VIEW accepts a single [database.]view");
    if (context_.options.extension == SqlExtension::StarRocks) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"FORCE"};
      if (eat("FORCE")) {
        auto view = std::make_shared<OlapViewOptions<NamePart>>();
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
    do {
      syntaxNode();
      auto name = referencedName(ddlNameCompletionKind(d.object));
      if (name.size() > (g.postgres ? 3U : 2U))
        fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      d.names.push_back(std::move(name));
      d.routineIdentities.push_back(g.postgres ? routineIdentity(d.names.back(), d.object) : std::nullopt);
      if (!g.postgres && !g.sqlserver && at(","))
        fail("this DROP statement accepts one routine");
    } while (eat(","));
    d.name = d.names.front();
    if (g.postgres) {
      if (eat("CASCADE")) d.dropBehavior = DropBehavior::Cascade;
      else if (eat("RESTRICT")) d.dropBehavior = DropBehavior::Restrict;
    }
    return;
  }
  if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("FOREIGN") && at("TABLE", 1)) {
    take();
    d.postgresForeignTable = std::make_shared<BasicPgForeignTable<NamePart, QualifiedName>>();
  }
  d.object = objectKind();
  if (dropDialectDdl(d)) return;
  if (context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None &&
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
    d.name = referencedName(NameCompletionKind::TypeObject);
    if (d.name.size() > 2) fail("DROP TYPE accepts at most one schema qualifier");
    if (at(",")) fail("SQL Server DROP TYPE accepts one target");
    d.names = {d.name};
    return;
  }
  if (context_.dialect == Dialect::Trino && d.object == ObjectKind::MaterializedView) {
    d.name = referencedName(NameCompletionKind::MaterializedView);
    if (d.temporary || d.name.size() > 3)
      fail("Trino DROP MATERIALIZED VIEW requires a single catalog.schema.view name");
    if (at("CASCADE") || at("RESTRICT")) fail("Trino DROP MATERIALIZED VIEW has no drop behavior clause");
    d.names = {d.name};
    return;
  }
  if (context_.dialect == Dialect::PostgreSQL && d.object == ObjectKind::Database &&
      (usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::OpenGauss)) {
    postgresDropDatabase(d);
    return;
  }
  if ((g.sqlite &&
       (d.object == ObjectKind::Schema || d.object == ObjectKind::Database ||
        d.object == ObjectKind::Sequence)) ||
      (g.oracle && d.object == ObjectKind::Schema) ||
      (g.mysql && d.object == ObjectKind::Sequence &&
       context_.dialect != Dialect::MariaDB && context_.dialect != Dialect::OceanBase))
    fail("object kind is unavailable for DROP in this dialect");
  if (d.object == ObjectKind::TableGroup) {
    if (d.temporary) fail("DROP TEMPORARY requires TABLE");
    d.name = referencedName(NameCompletionKind::OceanBaseTableGroup);
    if (d.name.size() != 1) fail("TABLEGROUP names are unqualified");
    d.names = {d.name};
    return;
  }
  if (g.oracle && d.object == ObjectKind::Index && context_.options.extension == SqlExtension::None) {
    d.name = referencedName(NameCompletionKind::OracleIndexName);
    d.names = {d.name};
    oracleIndexDdl(d, OracleIndexOperation::Drop);
    return;
  }
  do {
    syntaxNode();
    const bool postgresSchema = context_.dialect == Dialect::PostgreSQL &&
        usesCoreSqlGrammar(context_.options.extension) && d.object == ObjectKind::Schema;
    d.names.push_back(referencedName(postgresSchema ? NameCompletionKind::Schema : ddlNameCompletionKind(d.object)));
    if (postgresSchema && d.names.back().size() != 1) fail("PostgreSQL schema names are unqualified");
    if (d.postgresForeignTable && d.names.back().size() > 2)
      fail("a foreign table allows at most one schema qualifier");
    if ((g.oracle || g.sqlite) && at(","))
      fail("multiple DROP targets are unavailable in this dialect");
    if (d.postgresIndexConcurrently && at(","))
      fail("DROP INDEX CONCURRENTLY accepts one index", DiagnosticCode::InvalidQueryShape);
  } while (eat(","));
  d.name = d.names.front();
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
      auto view = std::make_shared<OracleViewSyntax>();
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
  if (context_.dialect == Dialect::MariaDB && d.object == ObjectKind::Sequence) {
    if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
      fail("sequences require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    for (const auto &name : d.names)
      if (name.size() > 2) fail("MariaDB sequence names accept at most one database qualifier");
  }
  if (d.temporary && d.object != ObjectKind::Table)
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
    d.indexedTable = referencedName(NameCompletionKind::Table);
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None) {
      if (d.names.front().size() != 1 || d.ifExists || d.indexedTable.size() > 2)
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
      expect("CONSTRAINTS");
      d.dropBehavior = DropBehavior::CascadeConstraints;
    } else
      d.dropBehavior = DropBehavior::Cascade;
  } else if (eat("RESTRICT"))
    d.dropBehavior = DropBehavior::Restrict;
  if (eat("PURGE")) {
    if (!g.oracle || d.object != ObjectKind::Table)
      fail("PURGE is Oracle DROP TABLE-specific");
    d.purge = true;
  }
}
void Parser::truncateDdl(DdlSyntax &d) {
  const auto g = ddlGrammar();
  if (g.sqlite)
    fail("SQLite has no TRUNCATE statement", DiagnosticCode::UnsupportedSyntax);
  if (g.sqlserver)
    expect("TABLE");
  else
    eat("TABLE");
  d.object = ObjectKind::Table;
  do {
    syntaxNode();
    BasicTruncateTarget<QualifiedName> target;
    if (eat("ONLY")) {
      if (!g.postgres)
        fail("ONLY is PostgreSQL-specific");
      target.only = true;
    }
    target.name = referencedName(NameCompletionKind::Table);
    if (eat("*")) {
      if (!g.postgres || target.only)
        fail("inheritance * requires a non-ONLY PostgreSQL target");
      target.descendants = true;
    }
    d.names.push_back(target.name);
    d.truncateTargets.push_back(std::move(target));
    if (!g.postgres && at(","))
      fail("multiple TRUNCATE targets are PostgreSQL-specific");
  } while (eat(","));
  d.truncateOnly = d.truncateTargets.front().only;
  d.truncateDescendants = d.truncateTargets.front().descendants;
  d.name = d.names.front();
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
  if (g.oracle) {
    if (eat("REUSE")) {
      expect("STORAGE");
      d.reuseStorage = true;
    } else if (eat("DROP")) {
      expect("STORAGE");
      d.reuseStorage = false;
    }
  }
}
void Parser::renameDdl(DdlSyntax &d) {
  const auto g = ddlGrammar();
  if (!g.mysql && !g.oracle)
    fail("this dialect uses ALTER ... RENAME or sp_rename",
         DiagnosticCode::UnsupportedSyntax);
  if (g.mysql)
    expect("TABLE");
  d.object = ObjectKind::Table;
  do {
    syntaxNode();
    auto oldName = referencedName(NameCompletionKind::Relation);
    expect("TO");
    auto newName = qualifiedName();
    d.renames.push_back({std::move(oldName), std::move(newName)});
    if (!g.mysql && at(","))
      fail("Oracle RENAME only accepts one object");
  } while (eat(","));
  d.name = d.renames.front().first;
}
Statement Parser::ddl() {
  syntaxNode();
  const auto grammar=ddlGrammar();
  if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
      (at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TABLESPACE", 1) || (at("UNDO", 1) && at("TABLESPACE", 2))))
    return mySqlInnoDbTablespace();
  if (context_.dialect == Dialect::SQLServer && context_.options.extension == SqlExtension::None &&
      (at("CREATE") || at("ALTER") || at("DROP")) && at("PARTITION", 1))
    return sqlServerPartitionDdl();
  if(grammar.oracle) {
    if (at("ALTER") && (at("FUNCTION", 1) || at("PROCEDURE", 1) || at("PACKAGE", 1) ||
        (at("TRIGGER", 1) && (context_.options.extension == SqlExtension::None ||
                              context_.options.extension == SqlExtension::Dameng))))
      return oracleRoutineAlter();
    if(at("DROP") && at("PACKAGE",1))return packageStatement();
    if(at("CREATE")) {
      std::size_t next=1;
      if(at("OR",next) && at("REPLACE",next+1))next+=2;
      if(at("EDITIONABLE",next) || at("NONEDITIONABLE",next))++next;
      if(at("PACKAGE",next))return packageStatement();
    }
  }
  if (context_.dialect == Dialect::PostgreSQL) {
    if (at("DROP") && at("TRIGGER", 1)) return triggerStatement();
    if (at("CREATE")) {
      std::size_t next = at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
      if (at("CONSTRAINT", next)) ++next;
      if (at("TRIGGER", next)) return triggerStatement();
    }
  }
  if(grammar.mysql) {
    if((at("DROP") || at("CREATE")) && at("TRIGGER",1))return triggerStatement();
    if(at("CREATE") && at("DEFINER",1))for(std::size_t look=4;look<=9;++look)
      if(at("TRIGGER",look))return triggerStatement();
  }
  if (grammar.sqlite && ((at("DROP") && at("TRIGGER", 1)) ||
      (at("CREATE") && (at("TRIGGER", 1) ||
       ((at("TEMP", 1) || at("TEMPORARY", 1)) && at("TRIGGER", 2))))))
    return triggerStatement();
  Statement s;
  DdlSyntax d;
  if (eat("CREATE")) {
    s.kind = StatementKind::Create;
    createDdl(s, d);
  } else if (eat("ALTER")) {
    const auto alterBegin = previous().range.begin;
    s.kind = StatementKind::Alter;
    alterDdl(s, d);
    if (cstRecorder_ && previous().range.end > alterBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::AlterClause,
                               {alterBegin, previous().range.end});
    }
  } else if (eat("DROP")) {
    const auto dropBegin = previous().range.begin;
    s.kind = StatementKind::Drop;
    dropDdl(d);
    if (cstRecorder_ && previous().range.end > dropBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::DropClause, {dropBegin, previous().range.end});
    }
  } else if (eat("TRUNCATE")) {
    s.kind = StatementKind::Truncate;
    truncateDdl(d);
  } else if (eat("RENAME")) {
    s.kind = StatementKind::Rename;
    renameDdl(d);
  } else {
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
      d.commentColumn = qualified.back();
      qualified.pop_back();
      if (completing) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        for (const auto &part : qualified)
          nameCompletionProbe_->columnTable.push_back(canonicalIdentifier(context_.dialect,
              context_.ast.identifier(part.identifier), part.quoted));
      }
      d.name = std::move(qualified);
    } else if (ddlGrammar().postgres && (at("FUNCTION") || at("PROCEDURE") || at("ROUTINE"))) {
      d.object = *routineDdlObject();
      d.name = referencedName(ddlNameCompletionKind(d.object));
      if (d.name.size() > 3) fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      d.routineIdentities.push_back(routineIdentity(d.name, d.object));
    } else {
      d.object = objectKind();
      d.name = referencedName(ddlNameCompletionKind(d.object));
    }
    commentDialectTarget(d);
    expect("IS");
    if (current().kind != TokenKind::String && !at("NULL"))
      fail("COMMENT requires a literal string or NULL");
    d.commentValue = primary();
  }
  s.ddl = std::move(d);
  return s;
}
} // namespace quesail::sql::compiler
