#pragma once
#include <cstdint>
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
namespace quesail::sql::compiler {
class PinotParser final : public Parser {
public:
  explicit PinotParser(Compilation &c) : Parser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const PinotParser &>(p).typeNameToken(); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
  bool customAliasBoundary() const override;
  void queryTail(ModelStatement &) override;
  PinotQueryOption queryOption(bool legacy, bool tableOption = false);
  std::optional<ModelStatement> tableCommand();
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool typeNameToken() const;
  BasicColumnSpec<std::string, std::vector<std::string>> pinotColumn();
  PinotTableType pinotTableType();
  void requireTableDdlVersion() const;
};
class DruidParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool customAliasBoundary() const override;
  void pagination(ModelStatement &) override;
  ModelStatement ingestionStatement();
  void validateDialectStatement(const ModelStatement &) override;
  void partitionGranularity(DruidIngestion &);
};
class DrillParser final : public Parser {
public:
  explicit DrillParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DrillParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<DrillParser &>(p).dialectRowSource(); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(ModelStatement &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
  ExprId postfix(ExprId) override;
  bool dialectRowSourceAhead() const { return at("TABLE") && at("(", 1); }
  ModelTable dialectRowSource();
  void inlineFileSchema(DrillFileRead &, const DrillFileRead::Option &);
  bool customAliasBoundary() const override;
};
class TrinoParser : public Parser {
public:
  explicit TrinoParser(Compilation &c) : Parser(c) {
    hooks_.stmt.refreshMaterializedView = +[](Parser &p) -> ModelStatement { return static_cast<TrinoParser &>(p).refreshMaterializedView(); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement { return static_cast<TrinoParser &>(p).inspectionStatement(); };
    hooks_.stmt.dialectPreparedAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectPreparedAhead(); };
    hooks_.stmt.dialectPrepared = +[](Parser &p) -> ModelStatement { return static_cast<TrinoParser &>(p).dialectPrepared(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<TrinoParser &>(p).sessionStatement(); };
    caps_.nullOrdering = true;
    hooks_.query.customWildcardProjection = +[](Parser &p, ModelProjection & a0, std::size_t a1) -> bool { return static_cast<TrinoParser &>(p).customWildcardProjection(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<TrinoParser &>(p).dialectRowSource(); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<TrinoParser &>(p).dialectExplain(); };
  }
protected:
  std::optional<ModelStatement> dialectStatement() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  std::vector<BasicTrinoProperty<std::string>> trinoProperties(bool parenthesized);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;

private:
  ModelStatement refreshMaterializedView();
  ExprId specializedValue() override;
  ModelStatement inspectionStatement();
  bool dialectPreparedAhead() const;
  ModelStatement dialectPrepared();
  bool preparing_ = false;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(ModelStatement &) override;
  ExprId postfix(ExprId) override;
  bool customWildcardProjection(ModelProjection &, std::size_t);
  bool nameToken() const override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  ModelStatement dialectExplain();
};
class AthenaParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  std::optional<ModelStatement> dialectStatement() override;
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void validateDialectStatement(const ModelStatement &) override;
  void tableDefinition(ModelDdl &);
  ModelStatement repairTable();
  std::vector<AthenaTextProperty> textProperties();
  Token hiveText();
  std::uint32_t tableCount();
  bool hiveTypeSyntax_ = false;
};
class PrestoSqlParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  void validateDialectStatement(const ModelStatement &) override;
};
class WarehouseSqlParser : public Parser {
public:
  explicit WarehouseSqlParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void validateDialectStatement(const ModelStatement &) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  ExprId specializedValue() override;
};
class CqlParser final : public Parser {
public:
  explicit CqlParser(Compilation &c) : Parser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) -> bool { return static_cast<CqlParser &>(p).customConstraintColumns(a0); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) { static_cast<CqlParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.materializedViewQueryTail = +[](Parser &p, ModelDdl &a0) { static_cast<CqlParser &>(p).materializedViewQueryTail(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const CqlParser &>(p).requiredFromMessage(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CqlParser &>(p).dialectPredicate(a0, a1); };
    hooks_.stmt.update = +[](Parser &p) -> ModelStatement { return static_cast<CqlParser &>(p).cqlUpdate(); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement &a0) { static_cast<CqlParser &>(p).writeStatementTail(a0); };
  }
private:
  bool nameToken() const override { return at("VALUE") || Parser::nameToken(); }
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
  ModelStatement indexStatement(); ModelStatement functionStatement(); ModelStatement aggregateStatement();
  ModelStatement typeStatement(); ModelStatement batchStatement(); ModelStatement cqlUpdate(); ModelStatement cqlDelete();
  NamePart keyspaceName(NameCompletionKind); CqlKeyspaceSpec keyspaceOptions(bool create);
  std::vector<CqlOptionEntry> keyspaceProperties(); Token keyspaceScalar();
  DmlGrammar dmlGrammar() const override; DdlGrammar ddlGrammar() const override { return {}; }
  bool customAliasBoundary() const override; bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override; bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &); void materializedViewQueryTail(ModelDdl &);
  void pagination(ModelStatement &) override; ExprId specializedValue() override; ExprId postfix(ExprId) override;
  ExprId dialectPredicate(ExprId, int); bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  std::string_view requiredFromMessage() const { return "CQL SELECT requires one table"; }
  void parseCqlUsingOptions(CqlWriteOptions &); void writeStatementTail(ModelStatement &); ExprId integerOperand(bool signedValue);
};
class FlinkParser final : public WarehouseSqlParser {
public:
  explicit FlinkParser(Compilation &c) : WarehouseSqlParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<FlinkParser &>(p).customConstraintTail(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const FlinkParser &>(p).dialectRowSourceAhead(); }; hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<FlinkParser &>(p).dialectRowSource(); }; hooks_.query.tableRevision = +[](Parser &p, ModelTable &a0, bool a1) { static_cast<FlinkParser &>(p).tableRevision(a0, a1); }; hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<FlinkParser &>(p).dialectPredicate(a0, a1); };
  }
private: bool nameToken() const override; std::optional<ModelStatement> dialectStatement() override; bool dialectRowSourceAhead() const; ModelTable dialectRowSource(); void tableRevision(ModelTable &, bool); ExprId specializedValue() override; ExprId postfix(ExprId) override; ExprId dialectPredicate(ExprId, int); std::pair<std::string, int> binaryOperator() const override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void pagination(ModelStatement &) override;
};
class SparkSqlParser : public WarehouseSqlParser {
public:
  explicit SparkSqlParser(Compilation &c);
private:
  std::optional<ModelStatement> dialectStatement() override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customAliasBoundary() const override { return (at("TABLESAMPLE") && at("(", 1)) || (at("ASOF") && at("JOIN", 1)) || (at("MATCH_CONDITION") && at("(", 1)); }
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  ExprId postfix(ExprId base) override;
  ExprId specializedValue() override;
  bool nameToken() const override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  void afterSelectFrom(ModelStatement &);
  void queryTail(ModelStatement &) override;
  ModelStatement inspectionStatement();
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  std::shared_ptr<BasicSparkGenerator<QualifiedName>> readGenerator(SparkGeneratorSite, std::size_t begin);
  std::pair<std::string, int> binaryOperator() const override;
};
class TranswarpParser final : public SparkSqlParser {
public:
  using SparkSqlParser::SparkSqlParser;

private:
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
};
class GoogleSqlParser : public WarehouseSqlParser {
public:
  explicit GoogleSqlParser(Compilation &c);
  void namedTableReference(ModelTable &, bool, NameCompletionKind);

private:
  bool nameToken() const override;
  void pagination(ModelStatement &) override;
  void tableRevision(ModelTable &, bool); void tableRevisionAfterAlias(ModelTable &, bool);
  void selectPrefix(ModelStatement &) override;
  ExprId specializedValue() override; ExprId postfix(ExprId) override;
protected: std::optional<ModelStatement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  void implicitRowSource(ModelTable &, const std::unordered_set<std::string> &);
  void unnestOffset(BasicGoogleSqlUnnest<NamePart> &);
};
class SpannerGoogleSqlParser final : public GoogleSqlParser {
public:
  explicit SpannerGoogleSqlParser(Compilation &c) : GoogleSqlParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SpannerGoogleSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SpannerGoogleSqlParser &>(p).dialectRowSource(); };
    hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const SpannerGoogleSqlParser &>(p).allowsCreateOrReplace(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<SpannerGoogleSqlParser &>(p).customConstraintColumns(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool allowsCreateOrReplace(ObjectKind kind) const { return kind == ObjectKind::View; }
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void rowDeletionPolicy(ModelDdl &, SpannerTtlAction, std::size_t begin);
};
class SnowflakeParser final : public Parser {
public:
  explicit SnowflakeParser(Compilation &c);

private:
  ModelStatement inspectionStatement();
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override { return ((at("PIVOT") || at("UNPIVOT")) && at("(", 1)) || at("TABLESAMPLE") || at("SAMPLE") || (at("USING") && cursor_ + 1 < tokens_.size() && !at(";", 1) && !at(",", 1) && !at(")", 1) && !at("FROM", 1) && tokens_[cursor_ + 1].kind != TokenKind::End); }
  ExprId specializedValue() override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void tableRevision(ModelTable &, bool rowSource);
  void tableRevisionAfterAlias(ModelTable &, bool rowSource);
  bool historicalReadAhead() const;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  SnowflakeTimeTravel timeTravel(bool clone);
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  ExprId postfix(ExprId) override;
  bool contextualIdentifier(std::string_view word) const;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void tableStorePrefix(ModelDdl &) override;
  std::optional<ModelStatement> dialectStatement() override;
  void dynamicTableOptions(ModelDdl &, BasicSnowflakeDynamicTable<std::string> &, bool create);
};
class ImpalaParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;
private:
  std::optional<ModelStatement> dialectStatement() override;
  DmlGrammar dmlGrammar() const override;
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override; std::pair<std::string, int> binaryOperator() const override;
};
class DremioParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;
private:
  DmlGrammar dmlGrammar() const override;
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override;
};
class DatabendParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;
private:
  DmlGrammar dmlGrammar() const override;
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override;
  ExprId postfix(ExprId) override;
};
class KylinParser final : public Parser {
public:
  explicit KylinParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }
private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
};
class VerticaParser final : public Parser {
public:
  explicit VerticaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override;
  ExprId postfix(ExprId) override;
  bool customAliasBoundary() const override;
  std::optional<ModelStatement> dialectStatement() override;
  void projectionRange(BasicVerticaProjection<std::string> &, bool includeOn);
  BasicVerticaProjection<std::string>::Column projectionColumn(std::size_t group);
  void projectionKeywords(std::initializer_list<const char *>);
  bool projectionQuery_ = false;
};
class NetezzaParser final : public Parser {
public:
  explicit NetezzaParser(Compilation &c) : Parser(c) {
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<NetezzaParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<NetezzaParser &>(p).tableRevisionAfterAlias(a0, a1); };
  }

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  void pagination(ModelStatement &) override;
  void tableRevision(ModelTable &, bool rowSource);
  void tableRevisionAfterAlias(ModelTable &, bool rowSource);
  ExprId postfix(ExprId) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
  void placement(ModelDdl &, bool distribution);
  NetezzaBackup backup();
  std::uint64_t retention(bool temporary);
  ModelStatement statistics();
  ModelStatement groom();
};
class TeradataParser final : public Parser {
public:
  explicit TeradataParser(Compilation &c) : Parser(c) {
    hooks_.query.selectAfterBody = +[](Parser &p, ModelStatement & a0) { static_cast<TeradataParser &>(p).selectAfterBody(a0); };
    caps_.allowsGlobalTemporaryTables = true;
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  ExprId postfix(ExprId) override; std::pair<std::string, int> binaryOperator() const override;
  void selectPrefix(ModelStatement &) override;
  void selectAfterBody(ModelStatement &);
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool ctasColumnListAhead() const;
  bool customTableOption(ModelDdl &) override;
  void sampleAmounts(TeradataSample::Group &);
  void sampleKeywords(std::initializer_list<const char *>);
};
class ExasolParser final : public Parser {
public:
  explicit ExasolParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.query.hierarchyClause = +[](Parser &p, ModelStatement & a0) { static_cast<ExasolParser &>(p).hierarchyClause(a0); };
    hooks_.query.rowPreferenceClause = +[](Parser &p, ModelStatement & a0) { static_cast<ExasolParser &>(p).rowPreferenceClause(a0); };
    hooks_.query.selectAfterBody = +[](Parser &p, ModelStatement & a0) { static_cast<ExasolParser &>(p).selectAfterBody(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void pagination(ModelStatement &) override;
  bool customTableElement(ModelDdl &) override;
  bool nameToken() const override;
  ExprId specializedValue() override; std::pair<std::string, int> binaryOperator() const override;
  bool customAliasBoundary() const override;
  bool hierarchyAhead() const;
  void hierarchyClause(ModelStatement &);
  bool allowsImplicitSelectSource() const;
  void rowPreferenceClause(ModelStatement &);
  void selectAfterBody(ModelStatement &);
  std::size_t preferenceTerm(ExasolSkyline &, unsigned precedence, std::size_t depth);
  bool preferenceGroup();
  std::vector<std::size_t> skylineParenEnds_;
};
} // namespace quesail::sql::compiler
