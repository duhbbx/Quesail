#pragma once
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
namespace quesail::sql::compiler {
class CouchbaseSqlParser final : public Parser {
public:
  explicit CouchbaseSqlParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const CouchbaseSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<CouchbaseSqlParser &>(p).dialectRowSource(); };
    hooks_.query.dialectLateralJoin = +[](Parser &p) -> std::optional<ModelTable> { return static_cast<CouchbaseSqlParser &>(p).dialectLateralJoin(); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CouchbaseSqlParser &>(p).dialectPredicate(a0, a1); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const CouchbaseSqlParser &>(p).precedence(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, ModelStatement & a0, bool a1) { static_cast<CouchbaseSqlParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.query.afterSelectFrom = +[](Parser &p, ModelStatement & a0) { static_cast<CouchbaseSqlParser &>(p).afterSelectFrom(a0); };
    hooks_.query.dialectGroupingClause = +[](Parser &p, ModelStatement & a0) -> bool { return static_cast<CouchbaseSqlParser &>(p).dialectGroupingClause(a0); };
    hooks_.query.beforeSelectHaving = +[](Parser &p, ModelStatement & a0) { static_cast<CouchbaseSqlParser &>(p).beforeSelectHaving(a0); };
  }

private:
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  ModelTable keyspace(NameCompletionKind, bool allowAlias = true);
  std::optional<NamePart> namespaceName(bool systemAllowed);
  ModelStatement namespaceDdl();
  void requireStaticOption(ExprId);
  void useKeyspaceHint(ModelTable &);
  CouchbaseIndexEngine indexEngine();
  ModelStatement indexDdl();
  void createIndexKeys(ModelStatement &);
  void buildIndexList(ModelDdl &);
  std::optional<ModelTable> dialectLateralJoin();
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  ExprId dialectPredicate(ExprId, int precedence);
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view) const;
  void selectPrefix(ModelStatement &) override;
  void selectAfterProjections(ModelStatement &, bool);
  void afterSelectFrom(ModelStatement &);
  bool dialectGroupingClause(ModelStatement &);
  void beforeSelectHaving(ModelStatement &);
  void bindings(ModelStatement &, CouchbaseBindingKind);
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement insertDocuments();
  ModelStatement modifyDocuments(bool update);
  void documentUpdateTerms(ModelStatement &, bool set);
  void documentUpdateFor(ModelStatement &, CouchbaseUpdateTerm &);
  ExprId updatePath();
  ExprId expirationPath();
  void returningDocuments(ModelStatement &);
  std::optional<CouchbaseProjectionMode> projectionMode();
  void pagination(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
};

class CubridParser final : public Parser {
public:
  explicit CubridParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.query.selectAfterBody = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).selectAfterBody(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).writeStatementTail(a0); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).lockingRead(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CubridParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectAfterBody(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  void lockingRead(ModelStatement &);
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void collectionType(BasicTypeSpec<std::vector<std::string>> &, StructuredTypeKind);
  void indexHints(ModelStatement &);
  ExprId limitExpression(int precedence = 0, std::size_t nesting = 0);
  void limitClause(RowLimit &, bool allowOffset);
  void orderFilter(ModelStatement &);
  void serialOptions(ModelDdl &, bool alter);
  void validateDialectStatement(const ModelStatement &) override;
};
class KsqlDbParser final : public Parser {
public:
  explicit KsqlDbParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<KsqlDbParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const KsqlDbParser &>(p).contextualIdentifier(a0); };
    hooks_.query.afterSelectFrom = +[](Parser &p, ModelStatement & a0) { static_cast<KsqlDbParser &>(p).afterSelectFrom(a0); };
    hooks_.query.beforeSelectHaving = +[](Parser &p, ModelStatement & a0) { static_cast<KsqlDbParser &>(p).beforeSelectHaving(a0); };
    hooks_.query.beforeJoinCondition = +[](Parser &p, ModelRelation & a0) { static_cast<KsqlDbParser &>(p).beforeJoinCondition(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const KsqlDbParser &>(p).requiredFromMessage(); };
  }

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void selectBeforeQuantifier(ModelStatement &);
  bool contextualIdentifier(std::string_view) const;
  bool customAliasBoundary() const override;
  void afterSelectFrom(ModelStatement &);
  void beforeSelectHaving(ModelStatement &);
  void beforeJoinCondition(ModelRelation &);
  void queryTail(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
  std::string_view requiredFromMessage() const { return "ksqlDB SELECT requires FROM"; }

private:
  ModelStatement sourceStatement(bool drop);
  ModelStatement alterSource();
  BasicColumnSpec<std::string, std::vector<std::string>> sourceColumn();
  std::vector<KsqlProperty> sourceProperties();
  KsqlDuration duration();
};
class SqlAnywhereParser : public Parser {
public:
  explicit SqlAnywhereParser(Compilation &);

protected:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  bool customTableOption(ModelDdl &) override;
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const ModelStatement &) override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void beforeStatementParsed();
  void afterStatementParsed(const ModelStatement &);
  bool nameToken() const override;
  bool customAliasBoundary() const override;
  void selectPrefix(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  bool allowsCreateOrReplace(ObjectKind) const;
  void createTableQueryTail(ModelDdl &);
  ExprId paginationValue(std::size_t nesting = 0);
  ExprId paginationArithmetic(int precedence, std::size_t nesting);
  ExprId specializedValue() override;
  void cursorMode(ModelStatement &);
  ModelStatement sessionOption(std::size_t begin, bool temporary, bool option);
  ModelStatement variable(SqlAnywhereVariableAction);
  ModelStatement createVariable();
  bool quotedIdentifier_ = true;
  bool limitReserved_ = false, limitExcluded_ = false;
};
class SapIqParser final : public SqlAnywhereParser {
public:
  explicit SapIqParser(Compilation &c) : SqlAnywhereParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<SapIqParser &>(p).dmlTop(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<SapIqParser &>(p).writeStatementTail(a0); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<SapIqParser &>(p).typePrefix(a0); };
    hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<SapIqParser &>(p).customColumnGeneration(a0); };
  }

private:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void queryTail(ModelStatement &) override;
  void dmlTop(ModelStatement &) {}
  void writeStatementTail(ModelStatement &);
  void typePrefix(BasicTypeSpec<std::vector<std::string>> &);
  bool customTableOption(ModelDdl &) override;
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const ModelStatement &) override;
};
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
class YdbParser final : public Parser {
public:
  explicit YdbParser(Compilation &c) : Parser(c) {
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const YdbParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl & a0) -> BasicTableIndex<std::string> { return static_cast<YdbParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl & a0, BasicAlterAction<std::string, std::vector<std::string>> & a1) -> bool { return static_cast<YdbParser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<YdbParser &>(p).tableRevision(a0, a1); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const YdbParser &>(p).nativeUpsertMode(); };
  }

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customInlineIndexAhead(std::size_t offset) const;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void tableRevision(ModelTable &, bool rowSource);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(ModelStatement &) override;
  ExprId specializedValue() override;
  void tableSettings(ModelDdl &, SourceRange, bool reset);
  BasicYdbTtl<std::string, std::vector<std::string>> ttlPolicy();
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
};
class H2Parser final : public Parser {
public:
  explicit H2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).dmlTop(a0); };
    hooks_.ddl.dialectTableHints = +[](Parser &p) { static_cast<H2Parser &>(p).dialectTableHints(); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<H2Parser &>(p).limitValue(); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).lockingRead(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).writeStatementTail(a0); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl & a0, BasicAlterAction<std::string, std::vector<std::string>> & a1) -> bool { return static_cast<H2Parser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const H2Parser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl & a0) -> BasicTableIndex<std::string> { return static_cast<H2Parser &>(p).customInlineIndex(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<H2Parser &>(p).customConstraintColumns(a0); };
    hooks_.type.allowsNumericTypeModifier = +[](const Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0, std::string_view a1) -> bool { return static_cast<const H2Parser &>(p).allowsNumericTypeModifier(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const H2Parser &>(p).dialectRowSourceAhead(); }; hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<H2Parser &>(p).dialectRowSource(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<H2Parser &>(p).dialectPredicate(a0, a1); };
  }
private: bool dialectRowSourceAhead() const; ModelTable dialectRowSource(); ExprId dialectPredicate(ExprId left, int minimum);
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  bool nameToken() const override;
  ExprId postfix(ExprId) override;
  void selectPrefix(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  void dialectTableHints();
  void pagination(ModelStatement &) override;
  ExprId limitValue();
  void lockingRead(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  void isolationSuffix(ModelStatement &);
  ExprId specializedValue() override;
  std::optional<ModelStatement> dialectStatement() override;
  bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  bool customInlineIndexAhead(std::size_t) const;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool allowsNumericTypeModifier(const BasicTypeSpec<std::vector<std::string>> &, std::string_view) const;
  std::pair<std::string, int> binaryOperator() const override;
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
class HanaParser final : public Parser {
public:
  explicit HanaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const HanaParser &>(p).requiredFromMessage(); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const HanaParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, ModelStatement & a0) { static_cast<HanaParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::string_view requiredFromMessage() const { return "SAP HANA SELECT requires FROM"; }
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(ModelStatement &);
};
class PhoenixParser final : public Parser {
public:
  explicit PhoenixParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const PhoenixParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, ModelStatement & a0) { static_cast<PhoenixParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(ModelStatement &);
  void validateDialectStatement(const ModelStatement &) override;
};
class InformixParser : public Parser {
public:
  explicit InformixParser(Compilation &c) : Parser(c) {
    hooks_.query.namedTableReference = +[](Parser &p, ModelTable & a0, bool a1, NameCompletionKind a2) { static_cast<InformixParser &>(p).namedTableReference(a0, a1, a2); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<InformixParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool nameToken() const override;
  bool validInformixDatabaseName(std::string_view) const;
  bool informixLocationAhead() const;
  BasicInformixRelationLocation<NamePart> informixLocation();
  ExprId specializedValue() override;
  void namedTableReference(ModelTable &, bool, NameCompletionKind);
  void selectBeforeQuantifier(ModelStatement &);
  void pagination(ModelStatement &) override;

protected:
  bool customTableOption(ModelDdl &) override;
};
class GBase8sParser final : public InformixParser {
public:
  using InformixParser::InformixParser;

private:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  void fragmentation(BasicGBase8sLayout<std::string> &);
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
class VoltDbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool nameToken() const override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void pagination(ModelStatement &) override;
  ExprId specializedValue() override;
  ModelStatement streamStatement(bool drop);
  ModelStatement partitionStatement();
  void partitionColumn(BasicVoltTable<std::string> &);
  void tableDefinition(ModelDdl &, bool stream);
  BasicVoltRoute<std::string> route(bool stream);
  BasicVoltTtl<std::string> ttl();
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
class QuestDbParser final : public Parser {
public:
  explicit QuestDbParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectJoinOperator = +[](Parser &p, ModelRelation & a0) -> std::optional<JoinKind> { return static_cast<QuestDbParser &>(p).dialectJoinOperator(a0); };
    hooks_.query.dialectJoinCondition = +[](Parser &p, ModelRelation & a0) -> bool { return static_cast<QuestDbParser &>(p).dialectJoinCondition(a0); };
    hooks_.query.fromPrimarySuffix = +[](Parser &p, ModelTable & a0) { static_cast<QuestDbParser &>(p).fromPrimarySuffix(a0); };
    hooks_.query.beforeSelectOrder = +[](Parser &p, ModelStatement & a0) { static_cast<QuestDbParser &>(p).beforeSelectOrder(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::optional<JoinKind> dialectJoinOperator(ModelRelation &);
  bool dialectJoinCondition(ModelRelation &);
  bool nativeTimeJoinAhead() const;
  void fromPrimarySuffix(ModelTable &);
  bool customTableOption(ModelDdl &) override;
  void beforeSelectOrder(ModelStatement &);
  void pagination(ModelStatement &) override;
  ExprId nameExpression();
};
class DataFusionSqlParser : public Parser {
public:
  explicit DataFusionSqlParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void pagination(ModelStatement &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
};
class InfluxDb3Parser final : public DataFusionSqlParser {
public:
  using DataFusionSqlParser::DataFusionSqlParser;

private:
  void validateDialectStatement(const ModelStatement &) override;
};
class CnosDbParser final : public DataFusionSqlParser {
public:
  explicit CnosDbParser(Compilation &c) : DataFusionSqlParser(c) {
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement { return static_cast<CnosDbParser &>(p).inspectionStatement(); };
  }

private:
  ModelStatement inspectionStatement();
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  CnosDbDatabaseOption databaseOption(bool alter);
  CodecOption cnosDbCodec(bool requireKnown = false);
  void validateDialectStatement(const ModelStatement &) override;
};
class TdengineParser final : public Parser {
public:
  explicit TdengineParser(Compilation &c) : Parser(c) {
    hooks_.query.beforeSelectOrder = +[](Parser &p, ModelStatement & a0) { static_cast<TdengineParser &>(p).beforeSelectOrder(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void beforeSelectOrder(ModelStatement &);
  ExprId specializedValue() override;
  void pagination(ModelStatement &) override;
  TdengineDuration duration(bool positive);
};
class IoTDbTreeParser final : public Parser {
public:
  explicit IoTDbTreeParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const IoTDbTreeParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<IoTDbTreeParser &>(p).dialectRowSource(); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<IoTDbTreeParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const { return at("ROOT"); }
  ModelTable dialectRowSource();
  ExprId specializedValue() override;
  void selectBeforeQuantifier(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
  std::optional<ModelStatement> dialectStatement() override;
  BasicIoTDbPath<NamePart> path(bool allowWildcard, std::size_t minimumParts);
  std::uint64_t unsignedInteger();
  std::vector<std::pair<std::string, std::string>> properties();
  BasicIoTDbMeasurement<std::string> measurement(NamePart, bool aligned, std::size_t begin);
  ModelStatement createTreeObject();
  ModelStatement insertTreeData();
  ModelStatement treePathCommand();
};
class IoTDbTableParser final : public Parser {
public:
  explicit IoTDbTableParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<IoTDbTableParser &>(p).customColumnType(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::optional<IoTDbColumnRole> columnRole();
  bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  void pagination(ModelStatement &) override;
};
class IgniteParser : public Parser {
public:
  explicit IgniteParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const IgniteParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<IgniteParser &>(p).dialectExplain(); };
  }

protected:
  std::optional<ModelStatement> dialectStatement() override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  ModelStatement dialectExplain();
  void pagination(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
};
class Ignite2Parser final : public IgniteParser {
public:
  using IgniteParser::IgniteParser;

private:
  bool customTableOption(ModelDdl &) override;
  void selectPrefix(ModelStatement &) override;
};
class Ignite3Parser final : public IgniteParser {
public:
  explicit Ignite3Parser(Compilation &c) : IgniteParser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<Ignite3Parser &>(p).customConstraintColumns(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void zoneOptions(BasicIgniteZone<std::string> &, bool creating);
  void zoneOption(BasicIgniteZone<std::string> &);
};
class AccessParser final : public Parser {
public:
  explicit AccessParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<AccessParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
};
class InterSystemsParser final : public Parser {
public:
  explicit InterSystemsParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<InterSystemsParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class EmbeddedJavaParser : public Parser {
public:
  explicit EmbeddedJavaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    caps_.supportsGeneratedIdentity = true;
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<EmbeddedJavaParser &>(p).customIdentityOptions(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool ctasColumnListAhead() const;
};
class HsqlDbParser final : public EmbeddedJavaParser {
public:
  explicit HsqlDbParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const HsqlDbParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<HsqlDbParser &>(p).dialectExplain(); };
    hooks_.ddl.customGeneratedAs = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0, IdentityKind a1) -> bool { return static_cast<HsqlDbParser &>(p).customGeneratedAs(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevisionAfterAlias(a0, a1); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<HsqlDbParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  ModelStatement dialectExplain();
  void tableStorePrefix(ModelDdl &) override;
  bool customGeneratedAs(BasicColumnSpec<std::string, std::vector<std::string>> &, IdentityKind);
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void validateDialectStatement(const ModelStatement &) override;
  void tableRevision(ModelTable &, bool rowSource);
  void tableRevisionAfterAlias(ModelTable &, bool rowSource);
  ExprId postfix(ExprId base) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  std::vector<ExprId> periodBounds();
  BasicHsqlDbPeriod<std::string> period();
  void requireTemporalVersion(SourceRange);
  void offerTemporal(std::initializer_list<const char *>);
  bool temporalBound_ = false;
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class DerbyParser final : public EmbeddedJavaParser {
public:
  explicit DerbyParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DerbyParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<DerbyParser &>(p).dialectRowSource(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> ModelStatement { return static_cast<DerbyParser &>(p).triggerStatement(); };
  }

private:
  bool dialectRowSourceAhead() const { return at("TABLE") && at("(", 1); }
  ModelTable dialectRowSource();
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement triggerStatement();
  void validateDialectStatement(const ModelStatement &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void pagination(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class FirebirdParser final : public Parser {
public:
  explicit FirebirdParser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).sessionStatement(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<FirebirdParser &>(p).dialectRowSource(); };
    hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).callAhead(); };
    hooks_.stmt.callStatement = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).callStatement(); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<FirebirdParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.stmt.beforeWriteReturning = +[](Parser &p, ModelStatement & a0) { static_cast<FirebirdParser &>(p).beforeWriteReturning(a0); };
    hooks_.stmt.update = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).update(); };
    caps_.nullOrdering = true; caps_.allowsGlobalTemporaryTables = true; caps_.supportsGeneratedIdentity = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const FirebirdParser &>(p).requiredFromMessage(); }; hooks_.expr.dialectPredicate = +[](Parser &p, ExprId l, int m) -> ExprId { return static_cast<FirebirdParser &>(p).dialectPredicate(l, m); }; hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) -> bool { return static_cast<FirebirdParser &>(p).customColumnType(c); }; hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) { static_cast<FirebirdParser &>(p).columnTypeOptions(c); }; hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) -> bool { return static_cast<FirebirdParser &>(p).customColumnGeneration(c); }; hooks_.ddl.sequenceOptions = +[](Parser &p, ModelDdl &d, bool a) { static_cast<FirebirdParser &>(p).sequenceOptions(d, a); }; hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl &d, BasicAlterAction<std::string, std::vector<std::string>> &a) -> bool { return static_cast<FirebirdParser &>(p).alterDialectTableAction(d, a); };
  }

private:
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  std::shared_ptr<const FirebirdLiteralCharset> literalCharset();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool callAhead() const { return at("CALL") || (at("EXECUTE") && at("PROCEDURE", 1)); }
  ModelStatement callStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  bool nameToken() const override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void beforeWriteReturning(ModelStatement &);
  ModelStatement update();
  void rowsClause(ModelStatement &);
  bool firstSkipBoundAhead() const;
  ExprId firstSkipValue();
  std::string_view requiredFromMessage() const { return "Firebird SELECT requires FROM"; }
  std::pair<std::string, int> binaryOperator() const override; void queryTail(ModelStatement &) override; std::optional<ModelStatement> dialectStatement() override; ExprId dialectPredicate(ExprId, int); bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &); void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &); bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &); void sequenceOptions(ModelDdl &, bool); bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
};
class Db2Parser : public Parser {
public:
  explicit Db2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<Db2Parser &>(p).sessionStatement(); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<Db2Parser &>(p).dialectExplain(); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<Db2Parser &>(p).writeStatementTail(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const Db2Parser &>(p).requiredFromMessage(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &a0) { static_cast<Db2Parser &>(p).customIndexTail(a0); }; hooks_.stmt.dialectInsertValues = +[](Parser &p, ModelStatement &a0) -> bool { return static_cast<Db2Parser &>(p).dialectInsertValues(a0); }; hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).callAhead(); }; caps_.nullOrdering = true; caps_.supportsGeneratedIdentity = true;
  }

protected:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override; bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
private:
  bool sessionStatementAhead() const; ModelStatement sessionStatement();
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  ModelStatement dialectExplain();
  void writeStatementTail(ModelStatement &);
  void pagination(ModelStatement &) override;
  std::optional<Db2Isolation> isolationLevel(); void customIndexTail(ModelDdl &); bool dialectInsertValues(ModelStatement &); bool callAhead() const; ExprId postfix(ExprId) override;
  bool customTableElement(ModelDdl &) override;
  ModelStatement setIsolation(); ModelStatement setPath(); ModelStatement setLockTimeout();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::string_view requiredFromMessage() const;
  void queryTail(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2iParser final : public Db2Parser {
public:
  explicit Db2iParser(Compilation &c) : Db2Parser(c) {
    hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<Db2iParser &>(p).customColumnType(a0); };
    hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const Db2iParser &>(p).allowsCreateOrReplace(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement labelStatement();
  ExprId specializedValue() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool customTableOption(ModelDdl &) override;
  bool allowsCreateOrReplace(ObjectKind) const;
  Db2iPhysicalName physicalName();
};
class Db2zParser final : public Db2Parser {
public:
  using Db2Parser::Db2Parser;

private:
  std::optional<ModelStatement> dialectStatement() override;
  Db2zIdentifier storageName();
  Db2zEncodingClause encodingScheme();
  Db2zDatabaseOptions databaseOptions(bool create);
  Db2zStorageGroupOptions stogroupOptions(bool create);
  void tableSpaceCommand(Db2zStorageCommand &, StatementKind);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool db2zTableOption(ModelDdl &, bool create);
  Db2zTableLocation tableLocation();
  bool tableSpaceOption(Db2zTableSpaceOptions &, bool create);
  bool spaceTuningOption(Db2zSpaceTuning &, bool alter);
  Db2zSpacePartition spacePartition(bool alter);
  Db2zSpaceValue<std::uint64_t> spaceNumber();
  Db2zSpaceValue<std::int64_t> spaceSignedNumber();
  Db2zSpaceValue<bool> spaceYesNo();
  std::vector<Db2zIdentifier> storageVolumes();
};
class SQLiteParser : public Parser {
public:
  explicit SQLiteParser(Compilation &c) : Parser(c) {
    hooks_.stmt.pragmaStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLiteParser &>(p).pragmaStatement(); };
    hooks_.ddl.createVirtualTable = +[](Parser &p, ModelDdl & a0) { static_cast<SQLiteParser &>(p).createVirtualTable(a0); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLiteParser &>(p).triggerStatement(); };
    caps_.nullOrdering = true; hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLiteParser &>(p).precedence(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SQLiteParser &>(p).contextualIdentifier(a0); }; hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<SQLiteParser &>(p).dialectPredicate(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SQLiteParser &>(p).dialectRowSourceAhead(); }; hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SQLiteParser &>(p).dialectRowSource(); }; }

private:
  ModelStatement pragmaStatement(); void createVirtualTable(ModelDdl &); ModelStatement triggerStatement();
  bool contextualIdentifier(std::string_view word) const; ExprId dialectPredicate(ExprId left, int minimum);
  bool customTableOption(ModelDdl &) override; ExprId specializedValue() override; bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override; bool dialectRowSourceAhead() const; ModelTable dialectRowSource();
  DmlGrammar dmlGrammar() const override; DdlGrammar ddlGrammar() const override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class CloudflareD1Parser final : public SQLiteParser {
public:
  using SQLiteParser::SQLiteParser;

private:
  void validateDialectStatement(const ModelStatement &) override;
};
} // namespace quesail::sql::compiler
