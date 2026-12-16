#pragma once
#include "../parser.hpp"

namespace quesail::sql::compiler {
class MySQLParser : public Parser {
public:
  explicit MySQLParser(Compilation &c) : Parser(c) {
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const MySQLParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).privilegeStatement(); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).inspectionStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).triggerStatement(); };
    hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) { static_cast<MySQLParser &>(p).columnTypeOptions(a0); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<MySQLParser &>(p).lockingRead(a0); };
    caps_.fullJoin = false;
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const MySQLParser &>(p).precedence(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const MySQLParser &>(p).contextualIdentifier(a0); };
  }

protected:
  std::optional<Statement> dialectStatement() override;
  Statement olapMetadataRefresh();
  std::optional<Statement> olapNamespaceStatement();
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  Statement inspectionStatement();
  Statement triggerStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  void columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &);
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &);
  RowLockSyntax rowLockPrefix(bool forShare, bool tableTargets);
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
  bool contextualIdentifier(std::string_view word) const { return word=="QUICK"; }
};
// Common single-column index grammar, with dialect-specific USING and
// properties. Plain MySQL and the other MySQL derivatives never enter it.
class OlapParser : public MySQLParser {
public:
  explicit OlapParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const OlapParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const DdlSyntax & a0) -> BasicTableIndex<NamePart> { return static_cast<OlapParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.mysqlIndexKey = +[](Parser &p, const DdlSyntax & a0, bool a1, bool a2, bool a3) -> IndexElement { return static_cast<OlapParser &>(p).mysqlIndexKey(a0, a1, a2, a3); };
    hooks_.ddl.customIndexTail = +[](Parser &p, DdlSyntax & a0) { static_cast<OlapParser &>(p).customIndexTail(a0); };
  }

protected:
  void viewWords(std::initializer_list<std::string_view>);
  bool viewKeyword(std::string_view);
  void requireViewKeyword(std::string_view);
  void indexOptions(StarRocksIndexOptions &);

private:
  bool customInlineIndexAhead(std::size_t offset) const;
  bool customTableElement(DdlSyntax &) override;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &);
  IndexElement mysqlIndexKey(const DdlSyntax &, bool special, bool alter, bool);
  void customIndexTail(DdlSyntax &);
  void indexOptions(DorisIndexOptions &);
  template<class Options> std::shared_ptr<Options> readIndexOptions(SourceRange, SourceRange);
};
// Doris and SelectDB share the wire grammar with MySQL but use their own
// collection declarations. Do not enable angle types in plain MySQL.
class DorisParser final : public OlapParser {
public:
  explicit DorisParser(Compilation &c) : OlapParser(c) {
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<QualifiedName> & a0) { static_cast<DorisParser &>(p).typePrefix(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  Statement indexPolicy(bool drop);
  Statement indexBuild(bool cancel);
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  std::size_t collectionDepth_ = 0;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void typePrefix(BasicTypeSpec<QualifiedName> &) {
    if (completionNameAhead()) {
      nameCompletionProbe_->typeName = true;
      nameCompletionProbe_->dorisCollectionDepth = collectionDepth_;
    }
  }
};
class StarRocksParser final : public OlapParser {
public:
  explicit StarRocksParser(Compilation &c) : OlapParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, DdlSyntax & a0) { static_cast<StarRocksParser &>(p).materializedViewOptions(a0); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<StarRocksParser &>(p).inspectionStatement(); };
    hooks_.ddl.layoutKeyColumns = +[](Parser &p, const DdlSyntax & a0, std::vector<NamePart> & a1) { static_cast<StarRocksParser &>(p).layoutKeyColumns(a0, a1); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<QualifiedName> & a0) { static_cast<StarRocksParser &>(p).typePrefix(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  void materializedViewOptions(DdlSyntax &);
  Statement inspectionStatement();
  std::string viewString(SourceRange &);
  QualifiedName viewName();
  void refreshScheme(OlapViewOptions<NamePart> &);
  void layoutKeyColumns(const DdlSyntax &, std::vector<NamePart> &);
  void noteViewKey(const DdlSyntax &, const std::vector<NamePart> &);
  void partitionScheme(const DdlSyntax &, OlapViewOptions<NamePart> &);
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) override {
    return warehouseAngleTypeArguments(type);
  }
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void typePrefix(BasicTypeSpec<QualifiedName> &) {
    if (completionNameAhead()) nameCompletionProbe_->typeName = true;
  }
  void viewIndex(const DdlSyntax &, OlapViewOptions<NamePart> &);
  void manualRefresh(OlapViewOptions<NamePart> &);
};
class ClickHouseParser final : public MySQLParser {
public:
  explicit ClickHouseParser(Compilation &c) : MySQLParser(c) {
    hooks_.stmt.dialectInsertSourcePrefix = +[](Parser &p, Statement & a0) { static_cast<ClickHouseParser &>(p).dialectInsertSourcePrefix(a0); };
    hooks_.query.queryOutputTail = +[](Parser &p, Statement & a0) { static_cast<ClickHouseParser &>(p).queryOutputTail(a0); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<ClickHouseParser &>(p).limitValue(); };
    hooks_.expr.scalarWithAhead = +[](const Parser &p) -> bool { return static_cast<const ClickHouseParser &>(p).scalarWithAhead(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const ClickHouseParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<ClickHouseParser &>(p).dialectRowSource(); };
    hooks_.query.dialectJoinOperator = +[](Parser &p, Relation & a0) -> std::optional<JoinKind> { return static_cast<ClickHouseParser &>(p).dialectJoinOperator(a0); };
    hooks_.query.dialectJoinCondition = +[](Parser &p, Relation & a0) -> bool { return static_cast<ClickHouseParser &>(p).dialectJoinCondition(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  void dialectInsertSourcePrefix(Statement &);
  void queryOutputTail(Statement &);
  std::shared_ptr<const ClickHouseSettings> settingsClause(bool standalone);
  std::string settingName(SourceRange &);
  ClickHouseSettings::Value settingValue(bool parameter, std::size_t depth);
  ExprId specializedValue() override;
  ExprId limitValue();
  ExprId postfix(ExprId base) override;
  ExprId collectionExpression(ExprKind kind);
  friend std::optional<SqlType> parseClickHouseCatalogType(Compilation &);
  ExprId substitutionExpression(ClickHouseTypeSlot);
  NamePart substitutionName();
  ClickHouseSettings::Value settingParameterType(std::size_t depth,
      ClickHouseTypeSlot slot = ClickHouseTypeSlot::Regular);
  bool scalarWithAhead() const;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool customAliasBoundary() const override;
  bool modifiedJoinAhead() const;
  std::optional<JoinKind> dialectJoinOperator(Relation &);
  bool dialectJoinCondition(Relation &);
  void queryTail(SelectStatement &) override;
};
class VitessParser final : public MySQLParser {
public:
  explicit VitessParser(Compilation &c) : MySQLParser(c) {
    hooks_.query.specializedSelect = +[](Parser &p, SelectStatement & a0) -> bool { return static_cast<VitessParser &>(p).specializedSelect(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<VitessParser &>(p).dialectPredicate(a0, a1); };
    hooks_.stmt.dialectInsertValues = +[](Parser &p, Statement & a0) -> bool { return static_cast<VitessParser &>(p).dialectInsertValues(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool specializedSelect(SelectStatement &);
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  bool dialectInsertValues(Statement &);
  bool listBindAhead(std::size_t offset = 0) const;
  ExprId listBind();
  Statement useTarget();
  Statement alterVSchema();
  std::optional<Statement> vitessShow();
  Statement vitessExplain();
  QualifiedName vSchemaObject();
  void vindexOptions(VitessVSchemaSyntax &);
};
class MySqlNdbParser final : public MySQLParser {
public:
  explicit MySqlNdbParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.alterDialectTableOption = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<MySqlNdbParser &>(p).alterDialectTableOption(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<MySqlNdbParser &>(p).finishDialectStatement(a0); };
  }

private:
  MySqlNdbStorageSelection storageMedium(bool column);
  std::optional<Statement> dialectStatement() override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectTableOption(DdlSyntax &);
  void finishDialectStatement(Statement &);
};
class GoldenDbParser final : public MySQLParser {
public:
  explicit GoldenDbParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.takeGlobalIndexPrefix = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<GoldenDbParser &>(p).takeGlobalIndexPrefix(a0); };
  }

private:
  bool takeGlobalIndexPrefix(DdlSyntax &);
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
};
class ManticoreParser final : public MySQLParser {
public:
  explicit ManticoreParser(Compilation &c) : MySQLParser(c) {
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<ManticoreParser &>(p).inspectionStatement(); };
  }

private:
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  Statement inspectionStatement();
  void queryTail(SelectStatement &) override;
};
class SingleStoreParser final : public MySQLParser {
public:
  explicit SingleStoreParser(Compilation &c) : MySQLParser(c) {
    caps_.allowsGlobalTemporaryTables = true;
  }

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  BasicSingleStoreKey<NamePart> distributionKey(bool shard, std::size_t begin);
};
class TdSqlParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class PolarDbXParser final : public MySQLParser {
public:
  explicit PolarDbXParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.takeGlobalIndexPrefix = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<PolarDbXParser &>(p).takeGlobalIndexPrefix(a0); };
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const PolarDbXParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const DdlSyntax & a0) -> BasicTableIndex<NamePart> { return static_cast<PolarDbXParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.customIndexTail = +[](Parser &p, DdlSyntax & a0) { static_cast<PolarDbXParser &>(p).customIndexTail(a0); };
  }

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool takeGlobalIndexPrefix(DdlSyntax &);
  bool customInlineIndexAhead(std::size_t offset) const;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &);
  void customIndexTail(DdlSyntax &);
  std::shared_ptr<const BasicPolarDbXIndex<NamePart>> indexTail(PolarDbXIndexKind, SourceRange, bool temporary);
  std::optional<PolarDbXIndexKind> indexKind(std::size_t offset) const;
  bool databaseOption(DdlSyntax &);
  BasicDrdsLayout<NamePart> drdsPartition();
  BasicDrdsPartitionRule<NamePart> partitionRule(bool database);
};
class DoltParser final : public MySQLParser {
public:
  explicit DoltParser(Compilation &c) : MySQLParser(c) {
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<DoltParser &>(p).lockingRead(a0); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<DoltParser &>(p).tableRevision(a0, a1); };
  }

private:
  void lockingRead(SelectStatement &);
  void tableRevision(TableSource &, bool readable);
};
class PostgreSQLParser : public Parser {
public:
  explicit PostgreSQLParser(Compilation &c) : Parser(c) {
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<PostgreSQLParser &>(p).lockingRead(a0); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).sessionStatement(); };
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).typeNameToken(); };
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).bareProjectionAliasToken(); };
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).privilegeStatement(); };
    hooks_.stmt.vacuumStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).vacuumStatement(); };
    hooks_.stmt.postgresMaintenanceStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).postgresMaintenanceStatement(); };
    hooks_.stmt.postgresPublicationStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).postgresPublicationStatement(); };
    hooks_.stmt.postgresSubscriptionStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).postgresSubscriptionStatement(); };
    hooks_.stmt.copyStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).copyStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<PostgreSQLParser &>(p).triggerStatement(); };
    hooks_.expr.functionNameToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).functionNameToken(); };
    hooks_.ddl.materializedViewOptions = +[](Parser &p, DdlSyntax & a0) { static_cast<PostgreSQLParser &>(p).materializedViewOptions(a0); };
    caps_.nullOrdering = true;
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const PostgreSQLParser &>(p).precedence(a0); };
  }

protected:
  ExprId postfix(ExprId) override;
  std::optional<Statement> dialectStatement() override;
  std::pair<std::string, int> binaryOperator() const override;
  DmlGrammar dmlGrammar() const override;
  void lockingRead(SelectStatement &);
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool typeNameToken() const;
  bool bareProjectionAliasToken() const;

private:
  Statement searchPathStatement();
  Statement notificationStatement();
  PgSettingValue runtimeSettingValue(bool timeZone);
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  Statement vacuumStatement();
  Statement postgresMaintenanceStatement();
  Statement postgresPublicationStatement();
  void publicationMembers(PgPublicationSyntax &, bool allowAll);
  void publicationTableList(std::vector<PgPublicationSyntax::Member> &, bool excluded, bool removing);
  PgPublicationOptions publicationOptions();
  BasicPgRoleReference<NamePart> replicationOwner();
  Statement postgresSubscriptionStatement();
  void subscriptionPublications(PgSubscriptionSyntax &);
  void subscriptionSettings(PgSubscriptionSyntax &);
  Statement repackStatement();
  Statement reindexStatement();
  Statement walWaitStatement();
  bool maintenanceBoolean();
  Statement clusterStatement();
  std::string maintenanceOptionName();
  Token maintenanceValue();
  void maintenanceError(SourceRange, std::string);
  Statement copyStatement();
  Statement triggerStatement();
  int optionInteger(int max);
  bool optionBoolean();
  ExprId paginationValue(bool restricted=false);
  bool paginationPrimary(std::size_t begin,ExprId) const;
  bool nameToken() const override;
  bool functionNameToken() const;
  DdlGrammar ddlGrammar() const override;
  void materializedViewOptions(DdlSyntax &);
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  int precedence(std::string_view op) const;
};
class CouchbaseSqlParser final : public Parser {
public:
  explicit CouchbaseSqlParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const CouchbaseSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<CouchbaseSqlParser &>(p).dialectRowSource(); };
    hooks_.query.dialectLateralJoin = +[](Parser &p) -> std::optional<TableSource> { return static_cast<CouchbaseSqlParser &>(p).dialectLateralJoin(); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CouchbaseSqlParser &>(p).dialectPredicate(a0, a1); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const CouchbaseSqlParser &>(p).precedence(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<CouchbaseSqlParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.query.afterSelectFrom = +[](Parser &p, SelectStatement & a0) { static_cast<CouchbaseSqlParser &>(p).afterSelectFrom(a0); };
    hooks_.query.dialectGroupingClause = +[](Parser &p, SelectStatement & a0) -> bool { return static_cast<CouchbaseSqlParser &>(p).dialectGroupingClause(a0); };
    hooks_.query.beforeSelectHaving = +[](Parser &p, SelectStatement & a0) { static_cast<CouchbaseSqlParser &>(p).beforeSelectHaving(a0); };
  }

private:
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  TableSource keyspace(NameCompletionKind, bool allowAlias = true);
  std::optional<NamePart> namespaceName(bool systemAllowed);
  Statement namespaceDdl();
  void requireStaticOption(ExprId);
  void useKeyspaceHint(TableSource &);
  CouchbaseIndexEngine indexEngine();
  Statement indexDdl();
  void createIndexKeys(Statement &);
  void buildIndexList(DdlSyntax &);
  std::optional<TableSource> dialectLateralJoin();
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  ExprId dialectPredicate(ExprId, int precedence);
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view) const;
  void selectPrefix(SelectStatement &) override;
  void selectAfterProjections(SelectStatement &, bool);
  void afterSelectFrom(SelectStatement &);
  bool dialectGroupingClause(SelectStatement &);
  void beforeSelectHaving(SelectStatement &);
  void bindings(SelectStatement &, CouchbaseBindingKind);
  std::optional<Statement> dialectStatement() override;
  Statement insertDocuments();
  Statement modifyDocuments(bool update);
  void documentUpdateTerms(Statement &, bool set);
  void documentUpdateFor(Statement &, CouchbaseUpdateTerm &);
  ExprId updatePath();
  ExprId expirationPath();
  void returningDocuments(Statement &);
  std::optional<CouchbaseProjectionMode> projectionMode();
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};

class AuroraDsqlParser final : public PostgreSQLParser {
public:
  explicit AuroraDsqlParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createDialectNamespace = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).createDialectNamespace(a0); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<AuroraDsqlParser &>(p).lockingRead(a0); };
    hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) { static_cast<AuroraDsqlParser &>(p).columnTypeOptions(a0); };
    hooks_.ddl.sequenceOptions = +[](Parser &p, DdlSyntax & a0, bool a1) { static_cast<AuroraDsqlParser &>(p).sequenceOptions(a0, a1); };
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).customIdentityOptions(a0); };
    hooks_.ddl.alterDialectPrefix = +[](Parser &p, DdlSyntax & a0) { static_cast<AuroraDsqlParser &>(p).alterDialectPrefix(a0); };
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const DdlSyntax & a0, BasicAlterAction<NamePart, QualifiedName> & a1) -> bool { return static_cast<AuroraDsqlParser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.ddl.alterColumnTypeOption = +[](Parser &p, BasicAlterAction<NamePart, QualifiedName> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).alterColumnTypeOption(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).customConstraintColumns(a0); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<AuroraDsqlParser &>(p).customConstraintTail(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<AuroraDsqlParser &>(p).finishDialectStatement(a0); };
  }

private:
  bool createDialectNamespace(DdlSyntax &);
  void lockingRead(SelectStatement &);
  void validateDialectStatement(const Statement &) override;
  void columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &);
  void sequenceOptions(DdlSyntax &, bool alter);
  bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &);
  void parseSequenceOptions(BasicAuroraDsqlSequence<QualifiedName> &, SequenceOptions &, bool alter, bool identity);
  void alterDialectPrefix(DdlSyntax &);
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &);
  bool alterColumnTypeOption(BasicAlterAction<NamePart, QualifiedName> &);
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  AuroraDsqlColumnStorage columnStorageMode();
  std::optional<Statement> dialectStatement() override;
  void finishDialectStatement(Statement &);
};
class YellowbrickParser final : public PostgreSQLParser {
public:
  explicit YellowbrickParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const YellowbrickParser &>(p).bareProjectionAliasToken(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<YellowbrickParser &>(p).customConstraintTail(a0); };
  }

private:
  bool bareProjectionAliasToken() const;
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  bool ctasColumnListAhead() const;
  void onCommit(DdlSyntax &);
  void tableLayout(BasicYellowbrickLayout<NamePart> &);
  void tablePartitions(BasicYellowbrickLayout<NamePart> &);
};
class DuckDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  std::pair<std::string, int> binaryOperator() const override;
};
class TimescaleDbParser final : public PostgreSQLParser {
public:
  explicit TimescaleDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, DdlSyntax & a0) { static_cast<TimescaleDbParser &>(p).materializedViewOptions(a0); };
  }

private:
  void materializedViewOptions(DdlSyntax &);
};
class FireboltParser final : public PostgreSQLParser {
public:
  explicit FireboltParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const FireboltParser &>(p).typeNameToken(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<FireboltParser &>(p).customConstraintTail(a0); };
  }

private:
  bool typeNameToken() const;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  bool customAliasBoundary() const override;
  void primaryIndex(BasicFireboltTable<NamePart> &, FireboltPrimaryIndexAction);
  void tableLayout(DdlSyntax &);
  ExprId storageParameter();
};
class CubridParser final : public Parser {
public:
  explicit CubridParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<CubridParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.query.selectAfterBody = +[](Parser &p, SelectStatement & a0) { static_cast<CubridParser &>(p).selectAfterBody(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, Statement & a0) { static_cast<CubridParser &>(p).writeStatementTail(a0); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<CubridParser &>(p).lockingRead(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CubridParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void selectBeforeQuantifier(SelectStatement &);
  void selectAfterBody(SelectStatement &);
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &);
  void lockingRead(SelectStatement &);
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void collectionType(BasicTypeSpec<QualifiedName> &, StructuredTypeKind);
  void indexHints(Statement &);
  ExprId limitExpression(int precedence = 0, std::size_t nesting = 0);
  void limitClause(RowLimit &, bool allowOffset);
  void orderFilter(Statement &);
  void serialOptions(DdlSyntax &, bool alter);
  void validateDialectStatement(const Statement &) override;
};
class KsqlDbParser final : public Parser {
public:
  explicit KsqlDbParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<KsqlDbParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const KsqlDbParser &>(p).contextualIdentifier(a0); };
    hooks_.query.afterSelectFrom = +[](Parser &p, SelectStatement & a0) { static_cast<KsqlDbParser &>(p).afterSelectFrom(a0); };
    hooks_.query.beforeSelectHaving = +[](Parser &p, SelectStatement & a0) { static_cast<KsqlDbParser &>(p).beforeSelectHaving(a0); };
    hooks_.query.beforeJoinCondition = +[](Parser &p, Relation & a0) { static_cast<KsqlDbParser &>(p).beforeJoinCondition(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const KsqlDbParser &>(p).requiredFromMessage(); };
  }

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void selectBeforeQuantifier(SelectStatement &);
  bool contextualIdentifier(std::string_view) const;
  bool customAliasBoundary() const override;
  void afterSelectFrom(SelectStatement &);
  void beforeSelectHaving(SelectStatement &);
  void beforeJoinCondition(Relation &);
  void queryTail(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
  std::string_view requiredFromMessage() const { return "ksqlDB SELECT requires FROM"; }

private:
  Statement sourceStatement(bool drop);
  Statement alterSource();
  BasicColumnSpec<NamePart, QualifiedName> sourceColumn();
  std::vector<KsqlProperty> sourceProperties();
  KsqlDuration duration();
};

class SqlAnywhereParser : public Parser {
public:
  explicit SqlAnywhereParser(Compilation &);

protected:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &);
  bool customTableOption(DdlSyntax &) override;
  bool customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &);
  void validateDialectStatement(const Statement &) override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void beforeStatementParsed();
  void afterStatementParsed(const Statement &);
  bool nameToken() const override;
  bool customAliasBoundary() const override;
  void selectPrefix(SelectStatement &) override;
  void dmlTop(Statement &);
  bool allowsCreateOrReplace(ObjectKind) const;
  void createTableQueryTail(DdlSyntax &);
  ExprId paginationValue(std::size_t nesting = 0);
  ExprId paginationArithmetic(int precedence, std::size_t nesting);
  ExprId specializedValue() override;
  void cursorMode(Statement &);
  Statement sessionOption(std::size_t begin, bool temporary, bool option);
  Statement variable(SqlAnywhereVariableAction);
  Statement createVariable();
  bool quotedIdentifier_ = true;
  bool limitReserved_ = false, limitExcluded_ = false;
};
class SapIqParser final : public SqlAnywhereParser {
public:
  explicit SapIqParser(Compilation &c) : SqlAnywhereParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<SapIqParser &>(p).dmlTop(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, Statement & a0) { static_cast<SapIqParser &>(p).writeStatementTail(a0); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<QualifiedName> & a0) { static_cast<SapIqParser &>(p).typePrefix(a0); };
    hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<SapIqParser &>(p).customColumnGeneration(a0); };
  }

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void queryTail(SelectStatement &) override;
  void dmlTop(Statement &) {}
  void writeStatementTail(Statement &);
  void typePrefix(BasicTypeSpec<QualifiedName> &);
  bool customTableOption(DdlSyntax &) override;
  bool customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &);
  void validateDialectStatement(const Statement &) override;
};
class PinotParser final : public Parser {
public:
  explicit PinotParser(Compilation &c) : Parser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const PinotParser &>(p).typeNameToken(); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  bool customAliasBoundary() const override;
  void queryTail(SelectStatement &) override;
  PinotQueryOption queryOption(bool legacy, bool tableOption = false);
  std::optional<Statement> tableCommand();
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool typeNameToken() const;
  BasicColumnSpec<NamePart, QualifiedName> pinotColumn();
  PinotTableType pinotTableType();
  void requireTableDdlVersion() const;
};
class DruidParser final : public Parser {
public:
  using Parser::Parser;

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool customAliasBoundary() const override;
  void pagination(SelectStatement &) override;
  Statement ingestionStatement();
  void validateDialectStatement(const Statement &) override;
  void partitionGranularity(DruidIngestion &);
};
class DrillParser final : public Parser {
public:
  explicit DrillParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DrillParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<DrillParser &>(p).dialectRowSource(); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(SelectStatement &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  ExprId postfix(ExprId) override;
  bool dialectRowSourceAhead() const { return at("TABLE") && at("(", 1); }
  TableSource dialectRowSource();
  void inlineFileSchema(DrillFileRead &, const DrillFileRead::Option &);
  bool customAliasBoundary() const override;
};
class AlloyDbParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  std::pair<std::string, int> binaryOperator() const override;
};
class CrateDbParser final : public PostgreSQLParser {
public:
  explicit CrateDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const CrateDbParser &>(p).typeNameToken(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const CrateDbParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<CrateDbParser &>(p).sessionStatement(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<CrateDbParser &>(p).customConstraintTail(a0); };
  }

private:
  bool typeNameToken() const;
  ExprId specializedValue() override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool objectKeySetting(std::size_t) const;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  std::optional<std::string> analyzer();
  BasicCrateColumnPath<NamePart> columnPath();
  std::vector<BasicCrateColumnPath<NamePart>> keyColumns();
  void settings(DdlSyntax &, SourceRange start, bool reset);
};
class YdbParser final : public Parser {
public:
  explicit YdbParser(Compilation &c) : Parser(c) {
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const YdbParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const DdlSyntax & a0) -> BasicTableIndex<NamePart> { return static_cast<YdbParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const DdlSyntax & a0, BasicAlterAction<NamePart, QualifiedName> & a1) -> bool { return static_cast<YdbParser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<YdbParser &>(p).tableRevision(a0, a1); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const YdbParser &>(p).nativeUpsertMode(); };
  }

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customInlineIndexAhead(std::size_t offset) const;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &);
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &);
  void tableRevision(TableSource &, bool rowSource);
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  void tableSettings(DdlSyntax &, SourceRange, bool reset);
  BasicYdbTtl<NamePart, QualifiedName> ttlPolicy();
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
};
class MonetDbParser final : public PostgreSQLParser {
public:
  explicit MonetDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createTableQueryTail = +[](Parser &p, DdlSyntax & a0) { static_cast<MonetDbParser &>(p).createTableQueryTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  ExprId postfix(ExprId) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  void createTableQueryTail(DdlSyntax &);
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
};
class HologresParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void tableProperties(DdlSyntax &, SourceRange);
};
class RedshiftParser final : public PostgreSQLParser {
public:
  explicit RedshiftParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<RedshiftParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const RedshiftParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<RedshiftParser &>(p).dialectRowSource(); };
    hooks_.query.implicitRowSource = +[](Parser &p, TableSource & a0, const std::unordered_set<std::string> & a1) { static_cast<RedshiftParser &>(p).implicitRowSource(a0, a1); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const RedshiftParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<RedshiftParser &>(p).sessionStatement(); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  void validateDialectStatement(const Statement &) override;
  void selectBeforeQuantifier(SelectStatement &);
  void queryTail(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool customTableOption(DdlSyntax &) override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  void implicitRowSource(TableSource &, const std::unordered_set<std::string> &);
  void superSourceAlias(TableSource &, BasicRedshiftSuperSource<NamePart> &, bool);
  bool sessionStatementAhead() const;
  Statement sessionStatement();
};
class OpenTenBaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class DoltgresParser final : public PostgreSQLParser {
public:
  explicit DoltgresParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const DoltgresParser &>(p).sessionStatementAhead(); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<DoltgresParser &>(p).tableRevision(a0, a1); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<DoltgresParser &>(p).inspectionStatement(); };
  }

private:
  bool sessionStatementAhead() const;
  void tableRevision(TableSource &, bool readable);
  Statement inspectionStatement();
  DoltTableRevision revision();
};
class IvorySqlParser final : public PostgreSQLParser {
public:
  explicit IvorySqlParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<IvorySqlParser &>(p).sessionStatement(); };
  }

private:
  Statement sessionStatement();
};
class GreenplumFamilyParser : public PostgreSQLParser {
public:
  explicit GreenplumFamilyParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<GreenplumFamilyParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.createTableQueryTail = +[](Parser &p, DdlSyntax & a0) { static_cast<GreenplumFamilyParser &>(p).createTableQueryTail(a0); };
  }

private:
  using Storage = BasicMppTableStorage<NamePart, QualifiedName>;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customAliasBoundary() const override;
  void createTableQueryTail(DdlSyntax &);
  bool distribution(DdlSyntax &);
  bool ctasColumnListAhead() const;
  void storageOptions(Storage &);
  MppColumnEncoding columnEncoding();
  bool encodingOption(MppColumnEncoding &, std::string_view, const Token &);
};
class CloudberryParser final : public GreenplumFamilyParser {
public:
  using GreenplumFamilyParser::GreenplumFamilyParser;
};
class GreenplumParser final : public GreenplumFamilyParser {
public:
  using GreenplumFamilyParser::GreenplumFamilyParser;
};

class RisingWaveParser final : public PostgreSQLParser {
public:
  explicit RisingWaveParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewQueryTail = +[](Parser &p, DdlSyntax & a0) { static_cast<RisingWaveParser &>(p).materializedViewQueryTail(a0); };
  }

private:
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customAliasBoundary() const override;
  void materializedViewQueryTail(DdlSyntax &);
};
class MaterializeParser final : public PostgreSQLParser {
public:
  explicit MaterializeParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, DdlSyntax & a0) { static_cast<MaterializeParser &>(p).materializedViewOptions(a0); };
    hooks_.ddl.materializedViewQueryTail = +[](Parser &p, DdlSyntax & a0) { static_cast<MaterializeParser &>(p).materializedViewQueryTail(a0); };
  }

private:
  void materializedViewOptions(DdlSyntax &);
  void materializedViewQueryTail(DdlSyntax &);
};
class KwDbParser final : public PostgreSQLParser {
public:
  explicit KwDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createDialectNamespace = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<KwDbParser &>(p).createDialectNamespace(a0); };
  }

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool createDialectNamespace(DdlSyntax &);
  KwDbRetention retention();
};
class SpannerPostgresParser final : public PostgreSQLParser {
public:
  explicit SpannerPostgresParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SpannerPostgresParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<SpannerPostgresParser &>(p).dialectRowSource(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, DdlSyntax & a0) { static_cast<SpannerPostgresParser &>(p).customIndexTail(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  DmlGrammar dmlGrammar() const override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void customIndexTail(DdlSyntax &);
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void ttl(DdlSyntax &, SpannerTtlAction, std::size_t begin);
};
class OpenGaussParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  DmlGrammar dmlGrammar() const override;
};
class VastbaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
};
class HighGoMySqlParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
};
class GBase8cParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void distribution(BasicMppTableLayout<NamePart> &);
  void distributionTarget(BasicMppTableLayout<NamePart> &);
  bool storageOption(DdlSyntax &);
};
class CockroachParser final : public PostgreSQLParser {
public:
  explicit CockroachParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.historicalReadAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).historicalReadAhead(); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<CockroachParser &>(p).lockingRead(a0); };
    hooks_.query.historicalReadClause = +[](Parser &p, SelectStatement & a0) { static_cast<CockroachParser &>(p).historicalReadClause(a0); };
    hooks_.stmt.setTransactionCharacteristicsAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).setTransactionCharacteristicsAhead(); };
    hooks_.stmt.dialectTransactionCharacteristic = +[](Parser &p, TransactionSyntax & a0) -> bool { return static_cast<CockroachParser &>(p).dialectTransactionCharacteristic(a0); };
    hooks_.stmt.noteTransactionOptions = +[](Parser &p, const TransactionSyntax & a0) { static_cast<CockroachParser &>(p).noteTransactionOptions(a0); };
    hooks_.query.namedTableReference = +[](Parser &p, TableSource & a0, bool a1, NameCompletionKind a2) { static_cast<CockroachParser &>(p).namedTableReference(a0, a1, a2); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<CockroachParser &>(p).tableRevision(a0, a1); };
    hooks_.ddl.commentDialectTarget = +[](Parser &p, DdlSyntax & a0) { static_cast<CockroachParser &>(p).commentDialectTarget(a0); };
    hooks_.ddl.dropDialectDdl = +[](Parser &p, DdlSyntax & a0) -> bool { return static_cast<CockroachParser &>(p).dropDialectDdl(a0); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<CockroachParser &>(p).dialectExplain(); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  bool historicalReadAhead() const;
  void lockingRead(SelectStatement &);
  void historicalReadClause(SelectStatement &);
  bool setTransactionCharacteristicsAhead() const;
  bool dialectTransactionCharacteristic(TransactionSyntax &);
  void noteTransactionOptions(const TransactionSyntax &);
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void namedTableReference(TableSource &, bool allowWildcard, NameCompletionKind);
  void tableRevision(TableSource &, bool rowSource);
  void indexFlags(TableSource &);
  void commentDialectTarget(DdlSyntax &);
  bool dropDialectDdl(DdlSyntax &);
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void indexVisibility(CockroachIndexSyntax &);
  void indexTarget(QualifiedName &, DdlSyntax &, CockroachIndexSyntax &);
  void indexStorage(DdlSyntax &, CockroachIndexSyntax &);
  ExprId typeAnnotation(ExprId input, std::size_t begin, bool functionForm);
  ExprId historicalTimestamp();
  bool dialectExplainAhead() const;
  Statement dialectExplain();
};
class YugabyteParser final : public PostgreSQLParser {
public:
  explicit YugabyteParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const YugabyteParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<YugabyteParser &>(p).dialectExplain(); };
  }

private:
  bool dialectExplainAhead() const;
  Statement dialectExplain();
};
class H2Parser final : public Parser {
public:
  explicit H2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<H2Parser &>(p).dmlTop(a0); };
    hooks_.ddl.dialectTableHints = +[](Parser &p) { static_cast<H2Parser &>(p).dialectTableHints(); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<H2Parser &>(p).limitValue(); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<H2Parser &>(p).lockingRead(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, Statement & a0) { static_cast<H2Parser &>(p).writeStatementTail(a0); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const DdlSyntax & a0, BasicAlterAction<NamePart, QualifiedName> & a1) -> bool { return static_cast<H2Parser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const H2Parser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const DdlSyntax & a0) -> BasicTableIndex<NamePart> { return static_cast<H2Parser &>(p).customInlineIndex(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) -> bool { return static_cast<H2Parser &>(p).customConstraintColumns(a0); };
    hooks_.type.allowsNumericTypeModifier = +[](const Parser &p, const BasicTypeSpec<QualifiedName> & a0, std::string_view a1) -> bool { return static_cast<const H2Parser &>(p).allowsNumericTypeModifier(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  bool nameToken() const override;
  ExprId postfix(ExprId) override;
  void selectPrefix(SelectStatement &) override;
  void dmlTop(Statement &);
  void dialectTableHints();
  void pagination(SelectStatement &) override;
  ExprId limitValue();
  void lockingRead(SelectStatement &);
  void queryTail(SelectStatement &) override;
  void writeStatementTail(Statement &);
  void isolationSuffix(Statement &);
  ExprId specializedValue() override;
  std::optional<Statement> dialectStatement() override;
  bool alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &);
  bool customInlineIndexAhead(std::size_t) const;
  BasicTableIndex<NamePart> customInlineIndex(const DdlSyntax &);
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool allowsNumericTypeModifier(const BasicTypeSpec<QualifiedName> &, std::string_view) const;
  std::pair<std::string, int> binaryOperator() const override;
};
class TrinoParser : public Parser {
public:
  explicit TrinoParser(Compilation &c) : Parser(c) {
    hooks_.stmt.refreshMaterializedView = +[](Parser &p) -> Statement { return static_cast<TrinoParser &>(p).refreshMaterializedView(); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<TrinoParser &>(p).inspectionStatement(); };
    hooks_.stmt.dialectPreparedAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectPreparedAhead(); };
    hooks_.stmt.dialectPrepared = +[](Parser &p) -> Statement { return static_cast<TrinoParser &>(p).dialectPrepared(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<TrinoParser &>(p).sessionStatement(); };
    caps_.nullOrdering = true;
    hooks_.query.customWildcardProjection = +[](Parser &p, Projection & a0, std::size_t a1) -> bool { return static_cast<TrinoParser &>(p).customWildcardProjection(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<TrinoParser &>(p).dialectRowSource(); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const TrinoParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<TrinoParser &>(p).dialectExplain(); };
  }

protected:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::vector<BasicTrinoProperty<NamePart>> trinoProperties(bool parenthesized);
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;

private:
  Statement refreshMaterializedView();
  ExprId specializedValue() override;
  Statement inspectionStatement();
  bool dialectPreparedAhead() const;
  Statement dialectPrepared();
  bool preparing_ = false;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool customWildcardProjection(Projection &, std::size_t);
  bool nameToken() const override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  Statement dialectExplain();
};
class AthenaParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  std::optional<Statement> dialectStatement() override;
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void validateDialectStatement(const Statement &) override;
  void tableDefinition(DdlSyntax &);
  Statement repairTable();
  std::vector<AthenaTextProperty> textProperties();
  Token hiveText();
  std::uint32_t tableCount();
  bool hiveTypeSyntax_ = false;
};
class PrestoSqlParser final : public TrinoParser {
public:
  using TrinoParser::TrinoParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class WarehouseSqlParser : public Parser {
public:
  explicit WarehouseSqlParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }

protected:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void validateDialectStatement(const Statement &) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  ExprId specializedValue() override;
};
class CqlParser final : public Parser {
public:
  explicit CqlParser(Compilation &c) : Parser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) -> bool { return static_cast<CqlParser &>(p).customConstraintColumns(a0); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<CqlParser &>(p).customConstraintTail(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const CqlParser &>(p).requiredFromMessage(); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, Statement & a0) { static_cast<CqlParser &>(p).writeStatementTail(a0); };
  }

private:
  bool nameToken() const override { return at("VALUE") || Parser::nameToken(); }
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  Statement indexStatement();
  NamePart keyspaceName(NameCompletionKind);
  CqlKeyspaceSpec keyspaceOptions(bool create);
  std::vector<CqlOptionEntry> keyspaceProperties();
  Token keyspaceScalar();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  std::string_view requiredFromMessage() const { return "CQL SELECT requires one table"; }
  void writeStatementTail(Statement &);
  ExprId integerOperand(bool signedValue);
};
class FlinkParser final : public WarehouseSqlParser {
public:
  explicit FlinkParser(Compilation &c) : WarehouseSqlParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<FlinkParser &>(p).customConstraintTail(a0); };
  }

private:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
};
class SparkSqlParser : public WarehouseSqlParser {
public:
  explicit SparkSqlParser(Compilation &c) : WarehouseSqlParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SparkSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<SparkSqlParser &>(p).dialectRowSource(); };
    hooks_.query.afterSelectFrom = +[](Parser &p, SelectStatement & a0) { static_cast<SparkSqlParser &>(p).afterSelectFrom(a0); };
  }

private:
  bool nameToken() const override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  void afterSelectFrom(SelectStatement &);
  void queryTail(SelectStatement &) override;
  std::shared_ptr<BasicSparkGenerator<QualifiedName>> readGenerator(SparkGeneratorSite, std::size_t begin);
  std::pair<std::string, int> binaryOperator() const override;
};
class TranswarpParser final : public SparkSqlParser {
public:
  using SparkSqlParser::SparkSqlParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
};
class GoogleSqlParser : public WarehouseSqlParser {
public:
  explicit GoogleSqlParser(Compilation &c) : WarehouseSqlParser(c) {
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<GoogleSqlParser &>(p).tableRevision(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const GoogleSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<GoogleSqlParser &>(p).dialectRowSource(); };
    hooks_.query.implicitRowSource = +[](Parser &p, TableSource & a0, const std::unordered_set<std::string> & a1) { static_cast<GoogleSqlParser &>(p).implicitRowSource(a0, a1); };
  }

private:
  bool nameToken() const override;
  void pagination(SelectStatement &) override;
  void tableRevision(TableSource &, bool);
  void selectPrefix(SelectStatement &) override;
protected:
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  void implicitRowSource(TableSource &, const std::unordered_set<std::string> &);
  void unnestOffset(BasicGoogleSqlUnnest<NamePart> &);
};
class SpannerGoogleSqlParser final : public GoogleSqlParser {
public:
  explicit SpannerGoogleSqlParser(Compilation &c) : GoogleSqlParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SpannerGoogleSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<SpannerGoogleSqlParser &>(p).dialectRowSource(); };
    hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const SpannerGoogleSqlParser &>(p).allowsCreateOrReplace(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) -> bool { return static_cast<SpannerGoogleSqlParser &>(p).customConstraintColumns(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool allowsCreateOrReplace(ObjectKind kind) const { return kind == ObjectKind::View; }
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  void rowDeletionPolicy(DdlSyntax &, SpannerTtlAction, std::size_t begin);
};
class SnowflakeParser final : public Parser {
public:
  explicit SnowflakeParser(Compilation &c) : Parser(c) {
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<SnowflakeParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, TableSource & a0, bool a1) { static_cast<SnowflakeParser &>(p).tableRevisionAfterAlias(a0, a1); };
    hooks_.query.historicalReadAhead = +[](const Parser &p) -> bool { return static_cast<const SnowflakeParser &>(p).historicalReadAhead(); };
    caps_.nullOrdering = true;
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SnowflakeParser &>(p).contextualIdentifier(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SnowflakeParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<SnowflakeParser &>(p).dialectRowSource(); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  void tableRevision(TableSource &, bool rowSource);
  void tableRevisionAfterAlias(TableSource &, bool rowSource);
  bool historicalReadAhead() const;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  SnowflakeTimeTravel timeTravel(bool clone);
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  ExprId postfix(ExprId) override;
  bool contextualIdentifier(std::string_view word) const;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  std::optional<Statement> dialectStatement() override;
  void dynamicTableOptions(DdlSyntax &, BasicSnowflakeDynamicTable<NamePart> &, bool create);
};
class ImpalaParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
};
class DremioParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
};
class DatabendParser final : public WarehouseSqlParser {
public:
  using WarehouseSqlParser::WarehouseSqlParser;

private:
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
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
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};
class HanaParser final : public Parser {
public:
  explicit HanaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const HanaParser &>(p).requiredFromMessage(); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const HanaParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, Statement & a0) { static_cast<HanaParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::string_view requiredFromMessage() const { return "SAP HANA SELECT requires FROM"; }
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(Statement &);
};
class PhoenixParser final : public Parser {
public:
  explicit PhoenixParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const PhoenixParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, Statement & a0) { static_cast<PhoenixParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(Statement &);
  void validateDialectStatement(const Statement &) override;
};
class InformixParser : public Parser {
public:
  explicit InformixParser(Compilation &c) : Parser(c) {
    hooks_.query.namedTableReference = +[](Parser &p, TableSource & a0, bool a1, NameCompletionKind a2) { static_cast<InformixParser &>(p).namedTableReference(a0, a1, a2); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<InformixParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool nameToken() const override;
  bool validInformixDatabaseName(std::string_view) const;
  bool informixLocationAhead() const;
  BasicInformixRelationLocation<NamePart> informixLocation();
  ExprId specializedValue() override;
  void namedTableReference(TableSource &, bool, NameCompletionKind);
  void selectBeforeQuantifier(SelectStatement &);
  void pagination(SelectStatement &) override;

protected:
  bool customTableOption(DdlSyntax &) override;
};
class GBase8aParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
};
class GBase8sParser final : public InformixParser {
public:
  using InformixParser::InformixParser;

private:
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  void fragmentation(BasicGBase8sLayout<NamePart> &);
};
class VerticaParser final : public Parser {
public:
  explicit VerticaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(SelectStatement &) override;
  bool customTableOption(DdlSyntax &) override;
  ExprId postfix(ExprId) override;
  bool customAliasBoundary() const override;
  std::optional<Statement> dialectStatement() override;
  void projectionRange(BasicVerticaProjection<NamePart> &, bool includeOn);
  BasicVerticaProjection<NamePart>::Column projectionColumn(std::size_t group);
  void projectionKeywords(std::initializer_list<const char *>);
  bool projectionQuery_ = false;
};
class VoltDbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  std::optional<Statement> dialectStatement() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool nameToken() const override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  Statement streamStatement(bool drop);
  Statement partitionStatement();
  void partitionColumn(BasicVoltTable<NamePart> &);
  void tableDefinition(DdlSyntax &, bool stream);
  BasicVoltRoute<NamePart> route(bool stream);
  BasicVoltTtl<NamePart> ttl();
};
class NetezzaParser final : public Parser {
public:
  explicit NetezzaParser(Compilation &c) : Parser(c) {
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<NetezzaParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, TableSource & a0, bool a1) { static_cast<NetezzaParser &>(p).tableRevisionAfterAlias(a0, a1); };
  }

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  void pagination(SelectStatement &) override;
  void tableRevision(TableSource &, bool rowSource);
  void tableRevisionAfterAlias(TableSource &, bool rowSource);
  ExprId postfix(ExprId) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
  void placement(DdlSyntax &, bool distribution);
  NetezzaBackup backup();
  std::uint64_t retention(bool temporary);
  Statement statistics();
  Statement groom();
};
class TeradataParser final : public Parser {
public:
  explicit TeradataParser(Compilation &c) : Parser(c) {
    hooks_.query.selectAfterBody = +[](Parser &p, SelectStatement & a0) { static_cast<TeradataParser &>(p).selectAfterBody(a0); };
    caps_.allowsGlobalTemporaryTables = true;
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectPrefix(SelectStatement &) override;
  void selectAfterBody(SelectStatement &);
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  void tableStorePrefix(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool ctasColumnListAhead() const;
  bool customTableOption(DdlSyntax &) override;
  void sampleAmounts(TeradataSample::Group &);
  void sampleKeywords(std::initializer_list<const char *>);
};
class ExasolParser final : public Parser {
public:
  explicit ExasolParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.query.hierarchyClause = +[](Parser &p, SelectStatement & a0) { static_cast<ExasolParser &>(p).hierarchyClause(a0); };
    hooks_.query.rowPreferenceClause = +[](Parser &p, Statement & a0) { static_cast<ExasolParser &>(p).rowPreferenceClause(a0); };
    hooks_.query.selectAfterBody = +[](Parser &p, SelectStatement & a0) { static_cast<ExasolParser &>(p).selectAfterBody(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(SelectStatement &) override;
  bool customTableElement(DdlSyntax &) override;
  bool nameToken() const override;
  ExprId specializedValue() override;
  bool customAliasBoundary() const override;
  bool hierarchyAhead() const;
  void hierarchyClause(SelectStatement &);
  bool allowsImplicitSelectSource() const;
  void rowPreferenceClause(Statement &);
  void selectAfterBody(SelectStatement &);
  std::size_t preferenceTerm(ExasolSkyline &, unsigned precedence, std::size_t depth);
  bool preferenceGroup();
  std::vector<std::size_t> skylineParenEnds_;
};
class QuestDbParser final : public Parser {
public:
  explicit QuestDbParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectJoinOperator = +[](Parser &p, Relation & a0) -> std::optional<JoinKind> { return static_cast<QuestDbParser &>(p).dialectJoinOperator(a0); };
    hooks_.query.dialectJoinCondition = +[](Parser &p, Relation & a0) -> bool { return static_cast<QuestDbParser &>(p).dialectJoinCondition(a0); };
    hooks_.query.fromPrimarySuffix = +[](Parser &p, TableSource & a0) { static_cast<QuestDbParser &>(p).fromPrimarySuffix(a0); };
    hooks_.query.beforeSelectOrder = +[](Parser &p, SelectStatement & a0) { static_cast<QuestDbParser &>(p).beforeSelectOrder(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::optional<JoinKind> dialectJoinOperator(Relation &);
  bool dialectJoinCondition(Relation &);
  bool nativeTimeJoinAhead() const;
  void fromPrimarySuffix(TableSource &);
  bool customTableOption(DdlSyntax &) override;
  void beforeSelectOrder(SelectStatement &);
  void pagination(SelectStatement &) override;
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
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
};
class InfluxDb3Parser final : public DataFusionSqlParser {
public:
  using DataFusionSqlParser::DataFusionSqlParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class CnosDbParser final : public DataFusionSqlParser {
public:
  explicit CnosDbParser(Compilation &c) : DataFusionSqlParser(c) {
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<CnosDbParser &>(p).inspectionStatement(); };
  }

private:
  Statement inspectionStatement();
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  CnosDbDatabaseOption databaseOption(bool alter);
  CodecOption cnosDbCodec(bool requireKnown = false);
  void validateDialectStatement(const Statement &) override;
};
class TdengineParser final : public Parser {
public:
  explicit TdengineParser(Compilation &c) : Parser(c) {
    hooks_.query.beforeSelectOrder = +[](Parser &p, SelectStatement & a0) { static_cast<TdengineParser &>(p).beforeSelectOrder(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void tableStorePrefix(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void beforeSelectOrder(SelectStatement &);
  ExprId specializedValue() override;
  void pagination(SelectStatement &) override;
  TdengineDuration duration(bool positive);
};
class IoTDbTreeParser final : public Parser {
public:
  explicit IoTDbTreeParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const IoTDbTreeParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<IoTDbTreeParser &>(p).dialectRowSource(); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<IoTDbTreeParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const { return at("ROOT"); }
  TableSource dialectRowSource();
  ExprId specializedValue() override;
  void selectBeforeQuantifier(SelectStatement &);
  void queryTail(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
  std::optional<Statement> dialectStatement() override;
  BasicIoTDbPath<NamePart> path(bool allowWildcard, std::size_t minimumParts);
  std::uint64_t unsignedInteger();
  std::vector<std::pair<std::string, std::string>> properties();
  BasicIoTDbMeasurement<NamePart> measurement(NamePart, bool aligned, std::size_t begin);
  Statement createTreeObject();
  Statement insertTreeData();
  Statement treePathCommand();
};
class IoTDbTableParser final : public Parser {
public:
  explicit IoTDbTableParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<IoTDbTableParser &>(p).customColumnType(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::optional<IoTDbColumnRole> columnRole();
  bool customColumnType(BasicColumnSpec<NamePart, QualifiedName> &);
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customTableOption(DdlSyntax &) override;
  void pagination(SelectStatement &) override;
};
class IgniteParser : public Parser {
public:
  explicit IgniteParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const IgniteParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<IgniteParser &>(p).dialectExplain(); };
  }

protected:
  std::optional<Statement> dialectStatement() override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  Statement dialectExplain();
  void pagination(SelectStatement &) override;
  void validateDialectStatement(const Statement &) override;
};
class Ignite2Parser final : public IgniteParser {
public:
  using IgniteParser::IgniteParser;

private:
  bool customTableOption(DdlSyntax &) override;
  void selectPrefix(SelectStatement &) override;
};
class Ignite3Parser final : public IgniteParser {
public:
  explicit Ignite3Parser(Compilation &c) : IgniteParser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) -> bool { return static_cast<Ignite3Parser &>(p).customConstraintColumns(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool customTableOption(DdlSyntax &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  void zoneOptions(BasicIgniteZone<NamePart> &, bool creating);
  void zoneOption(BasicIgniteZone<NamePart> &);
};
class AccessParser final : public Parser {
public:
  explicit AccessParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<AccessParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectBeforeQuantifier(SelectStatement &);
  void selectPrefix(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
};
class InterSystemsParser final : public Parser {
public:
  explicit InterSystemsParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<InterSystemsParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void selectBeforeQuantifier(SelectStatement &);
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class EmbeddedJavaParser : public Parser {
public:
  explicit EmbeddedJavaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    caps_.supportsGeneratedIdentity = true;
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<EmbeddedJavaParser &>(p).customIdentityOptions(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &);
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool ctasColumnListAhead() const;
};
class HsqlDbParser final : public EmbeddedJavaParser {
public:
  explicit HsqlDbParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const HsqlDbParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<HsqlDbParser &>(p).dialectExplain(); };
    hooks_.ddl.customGeneratedAs = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0, IdentityKind a1) -> bool { return static_cast<HsqlDbParser &>(p).customGeneratedAs(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, TableSource & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevisionAfterAlias(a0, a1); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<HsqlDbParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  Statement dialectExplain();
  void tableStorePrefix(DdlSyntax &) override;
  bool customGeneratedAs(BasicColumnSpec<NamePart, QualifiedName> &, IdentityKind);
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void tableRevision(TableSource &, bool rowSource);
  void tableRevisionAfterAlias(TableSource &, bool rowSource);
  ExprId postfix(ExprId base) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  std::vector<ExprId> periodBounds();
  BasicHsqlDbPeriod<NamePart> period();
  void requireTemporalVersion(SourceRange);
  void offerTemporal(std::initializer_list<const char *>);
  bool temporalBound_ = false;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class DerbyParser final : public EmbeddedJavaParser {
public:
  explicit DerbyParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DerbyParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<DerbyParser &>(p).dialectRowSource(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<DerbyParser &>(p).triggerStatement(); };
  }

private:
  bool dialectRowSourceAhead() const { return at("TABLE") && at("(", 1); }
  TableSource dialectRowSource();
  std::optional<Statement> dialectStatement() override;
  Statement triggerStatement();
  void validateDialectStatement(const Statement &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class FirebirdParser final : public Parser {
public:
  explicit FirebirdParser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<FirebirdParser &>(p).sessionStatement(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<FirebirdParser &>(p).dialectRowSource(); };
    hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).callAhead(); };
    hooks_.stmt.callStatement = +[](Parser &p) -> Statement { return static_cast<FirebirdParser &>(p).callStatement(); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<FirebirdParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.stmt.beforeWriteReturning = +[](Parser &p, Statement & a0) { static_cast<FirebirdParser &>(p).beforeWriteReturning(a0); };
    hooks_.stmt.update = +[](Parser &p) -> Statement { return static_cast<FirebirdParser &>(p).update(); };
    caps_.nullOrdering = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const FirebirdParser &>(p).requiredFromMessage(); };
  }

private:
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  std::shared_ptr<const FirebirdLiteralCharset> literalCharset();
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool callAhead() const { return at("CALL") || (at("EXECUTE") && at("PROCEDURE", 1)); }
  Statement callStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  bool nameToken() const override;
  void selectBeforeQuantifier(SelectStatement &);
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void beforeWriteReturning(Statement &);
  Statement update();
  void rowsClause(Statement &);
  bool firstSkipBoundAhead() const;
  ExprId firstSkipValue();
  std::string_view requiredFromMessage() const { return "Firebird SELECT requires FROM"; }
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2Parser : public Parser {
public:
  explicit Db2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<Db2Parser &>(p).sessionStatement(); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<Db2Parser &>(p).dialectExplain(); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, Statement & a0) { static_cast<Db2Parser &>(p).writeStatementTail(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const Db2Parser &>(p).requiredFromMessage(); };
    caps_.nullOrdering = true;
  }

private:
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  Statement dialectExplain();
  void writeStatementTail(Statement &);
  void pagination(SelectStatement &) override;
  std::optional<Db2Isolation> isolationLevel();
  bool customTableElement(DdlSyntax &) override;
  Statement setIsolation();
  Statement setPath();
  Statement setLockTimeout();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::string_view requiredFromMessage() const;
  void queryTail(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2iParser final : public Db2Parser {
public:
  explicit Db2iParser(Compilation &c) : Db2Parser(c) {
    hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<Db2iParser &>(p).customColumnType(a0); };
    hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const Db2iParser &>(p).allowsCreateOrReplace(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  Statement labelStatement();
  ExprId specializedValue() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool customColumnType(BasicColumnSpec<NamePart, QualifiedName> &);
  bool customTableOption(DdlSyntax &) override;
  bool allowsCreateOrReplace(ObjectKind) const;
  Db2iPhysicalName physicalName();
};
class Db2zParser final : public Db2Parser {
public:
  using Db2Parser::Db2Parser;

private:
  std::optional<Statement> dialectStatement() override;
  Db2zIdentifier storageName();
  Db2zEncodingClause encodingScheme();
  Db2zDatabaseOptions databaseOptions(bool create);
  Db2zStorageGroupOptions stogroupOptions(bool create);
  void tableSpaceCommand(Db2zStorageCommand &, StatementKind);
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool db2zTableOption(DdlSyntax &, bool create);
  Db2zTableLocation tableLocation();
  bool tableSpaceOption(Db2zTableSpaceOptions &, bool create);
  bool spaceTuningOption(Db2zSpaceTuning &, bool alter);
  Db2zSpacePartition spacePartition(bool alter);
  Db2zSpaceValue<std::uint64_t> spaceNumber();
  Db2zSpaceValue<std::int64_t> spaceSignedNumber();
  Db2zSpaceValue<bool> spaceYesNo();
  std::vector<Db2zIdentifier> storageVolumes();
};
class OracleParser : public Parser {
public:
  explicit OracleParser(Compilation &c) : Parser(c) {
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const OracleParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<OracleParser &>(p).privilegeStatement(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const OracleParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<OracleParser &>(p).dialectRowSource(); };
    hooks_.query.hierarchyClause = +[](Parser &p, SelectStatement & a0) { static_cast<OracleParser &>(p).hierarchyClause(a0); };
    hooks_.stmt.packageStatement = +[](Parser &p) -> Statement { return static_cast<OracleParser &>(p).packageStatement(); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<OracleParser &>(p).lockingRead(a0); };
    caps_.tableAliasWithAS = false;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const OracleParser &>(p).requiredFromMessage(); };
    caps_.nullOrdering = true;
  }

private:
  ExprId postfix(ExprId base) override;
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool customAliasBoundary() const override {
    return context_.options.extension == SqlExtension::None && at("LOG") && at("ERRORS", 1);
  }
  void hierarchyClause(SelectStatement &);
  Statement packageStatement();
  DdlGrammar ddlGrammar() const override;

protected:
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &);
  ExprId paginationExpression();
  std::string_view requiredFromMessage() const {
    return "FROM is required by the Oracle 12c/19c grammar baseline";
  }
  std::pair<std::string, int> binaryOperator() const override;
};
class TimesTenParser final : public OracleParser {
public:
  explicit TimesTenParser(Compilation &c) : OracleParser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, SelectStatement & a0) { static_cast<TimesTenParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  void selectBeforeQuantifier(SelectStatement &);
  void pagination(SelectStatement &) override {}
  bool customAliasBoundary() const override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  ExprId pageBound();
  TimesTenAgingPeriod period();
};
class SunDbParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  BasicSunDbShard<NamePart> shard(SunDbPlacement placement);
};
class OscarParser final : public OracleParser {
public:
  explicit OscarParser(Compilation &c) : OracleParser(c) {
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const OscarParser &>(p).requiredFromMessage(); };
  }

private:
  std::string_view requiredFromMessage() const { return {}; }
  std::optional<Statement> dialectStatement() override;
};
class XuguParser final : public OracleParser {
public:
  explicit XuguParser(Compilation &c) : OracleParser(c) {
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const XuguParser &>(p).requiredFromMessage(); };
    hooks_.query.tableRevision = +[](Parser &p, TableSource & a0, bool a1) { static_cast<XuguParser &>(p).tableRevision(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const { return {}; }
  bool customTableOption(DdlSyntax &) override;
  void tableRevision(TableSource &, bool rowSource);
  BasicXuguPartitionLevel<NamePart> partitionLevel(bool subpartition);
};
class OceanBaseOracleParser final : public OracleParser {
public:
  explicit OceanBaseOracleParser(Compilation &c) : OracleParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const OceanBaseOracleParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<OceanBaseOracleParser &>(p).dialectExplain(); };
  }

private:
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  DmlGrammar dmlGrammar() const override;
  bool dialectExplainAhead() const;
  Statement dialectExplain() { return oceanBaseExplain(); }
};
class YashanParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool tableLayout(DdlSyntax &, bool altering);
};
class DamengParser final : public OracleParser {
public:
  explicit DamengParser(Compilation &c) : OracleParser(c) {
    hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).callAhead(); };
    hooks_.stmt.callStatement = +[](Parser &p) -> Statement { return static_cast<DamengParser &>(p).callStatement(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<DamengParser &>(p).sessionStatement(); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const DamengParser &>(p).requiredFromMessage(); };
    caps_.tableAliasWithAS = true;
    hooks_.query.beforeSelectOrder = +[](Parser &p, SelectStatement & a0) { static_cast<DamengParser &>(p).beforeSelectOrder(a0); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<DamengParser &>(p).lockingRead(a0); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> Statement { return static_cast<DamengParser &>(p).dialectExplain(); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<DamengParser &>(p).limitValue(); };
  }

private:
  bool callAhead() const;
  Statement callStatement();
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const { return {}; }
  void beforeSelectOrder(SelectStatement &);
  void queryTail(SelectStatement &) override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &);
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  Statement dialectExplain();
  ExprId limitValue();
};
class SQLiteParser : public Parser {
public:
  explicit SQLiteParser(Compilation &c) : Parser(c) {
    hooks_.stmt.pragmaStatement = +[](Parser &p) -> Statement { return static_cast<SQLiteParser &>(p).pragmaStatement(); };
    hooks_.ddl.createVirtualTable = +[](Parser &p, DdlSyntax & a0) { static_cast<SQLiteParser &>(p).createVirtualTable(a0); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<SQLiteParser &>(p).triggerStatement(); };
    caps_.nullOrdering = true;
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLiteParser &>(p).precedence(a0); };
  }

private:
  Statement pragmaStatement();
  void createVirtualTable(DdlSyntax &);
  Statement triggerStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  void pagination(SelectStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class CloudflareD1Parser final : public SQLiteParser {
public:
  using SQLiteParser::SQLiteParser;

private:
  void validateDialectStatement(const Statement &) override;
};
class SQLServerParser : public Parser {
public:
  explicit SQLServerParser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<SQLServerParser &>(p).sessionStatement(); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<SQLServerParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<SQLServerParser &>(p).finishDialectStatement(a0); };
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<SQLServerParser &>(p).privilegeStatement(); };
    hooks_.expr.functionNameToken = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).functionNameToken(); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SQLServerParser &>(p).contextualIdentifier(a0); };
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<SQLServerParser &>(p).dmlTop(a0); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<SQLServerParser &>(p).limitValue(); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLServerParser &>(p).precedence(a0); };
  }

protected:
  std::optional<Statement> dialectStatement() override;
  bool nameToken() const override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;

  void selectAfterProjections(SelectStatement &, bool);
  void finishDialectStatement(Statement &);

private:
  Statement triggerModeStatement();
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  ExprId postfix(ExprId base) override;
  bool specializedTypeArguments(BasicTypeSpec<QualifiedName> &) override;
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  bool functionNameToken() const;
  bool contextualIdentifier(std::string_view) const;
  void selectPrefix(SelectStatement &) override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  virtual ExprId topExpression();
  virtual void validateTopPercent() const;
  void dmlTop(Statement &);
  RowLimit sqlServerTopLimit(bool select);
  ExprId limitValue();
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class BabelfishParser final : public SQLServerParser {
public:
  explicit BabelfishParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const BabelfishParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<BabelfishParser &>(p).sessionStatement(); };
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<BabelfishParser &>(p).dmlTop(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<BabelfishParser &>(p).finishDialectStatement(a0); };
  }

private:
  ExprId topExpression() override;
  void validateTopPercent() const override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void dmlTop(Statement &);
  void validateDialectStatement(const Statement &) override;
  void finishDialectStatement(Statement &);
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  bool rowversionType(const QualifiedName &) const;
  void reportSettingError(SourceRange, std::string);
};
class SapAseParser final : public SQLServerParser {
public:
  explicit SapAseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<SapAseParser &>(p).dmlTop(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<SapAseParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<QualifiedName> & a0) { static_cast<SapAseParser &>(p).typePrefix(a0); };
  }

private:
  bool nameToken() const override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void dmlTop(Statement &);
  bool customTableOption(DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void validateDialectStatement(const Statement &) override;
  void selectAfterProjections(SelectStatement &, bool);
  void typePrefix(BasicTypeSpec<QualifiedName> &);
  ExprId unsignedCount(std::string_view clause);
  ExprId pageCount();
};
class SynapseParser final : public SQLServerParser {
public:
  explicit SynapseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<SynapseParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<QualifiedName> & a0) { static_cast<SynapseParser &>(p).validateColumnType(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  void validateColumnType(const BasicTypeSpec<QualifiedName> &);
  void layoutOptions(BasicSynapseTable<NamePart> &);
};
class EdbAdvancedServerParser final : public PostgreSQLParser {
public:
  explicit EdbAdvancedServerParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<EdbAdvancedServerParser &>(p).sessionStatement(); };
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const EdbAdvancedServerParser &>(p).bareProjectionAliasToken(); };
    hooks_.query.hierarchyClause = +[](Parser &p, SelectStatement & a0) { static_cast<EdbAdvancedServerParser &>(p).hierarchyClause(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  Statement synonymStatement();
  Statement databaseLinkStatement();
  Statement sessionStatement();
  bool customTableOption(DdlSyntax &) override;
  ExprId specializedValue() override;
  bool bareProjectionAliasToken() const;
  std::pair<std::string, int> binaryOperator() const override;
  bool customAliasBoundary() const override;
  void hierarchyClause(SelectStatement &);
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
};
class FabricWarehouseParser final : public SQLServerParser {
public:
  explicit FabricWarehouseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<FabricWarehouseParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<QualifiedName> & a0) { static_cast<FabricWarehouseParser &>(p).validateColumnType(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<FabricWarehouseParser &>(p).selectAfterProjections(a0, a1); };
  }

private:
  bool createDialectDdl(Statement &, DdlSyntax &) override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  void validateDialectStatement(const Statement &) override;
  void validateColumnType(const BasicTypeSpec<QualifiedName> &);
  void validateColumn(const BasicColumnSpec<NamePart, QualifiedName> &, bool adding);
  void selectAfterProjections(SelectStatement &, bool embedded);
  std::optional<Statement> dialectStatement() override;
  void queryTail(SelectStatement &) override;
};
// Distinct product frontends share the supported MySQL-compatible grammar.
class MariaDBParser : public MySQLParser {
public:
  explicit MariaDBParser(Compilation &);
protected:
  ExprId specializedValue() override;
  void sequenceOptions(DdlSyntax &, bool alter);
  DmlGrammar dmlGrammar() const override;
  int precedence(std::string_view op) const;
};
class MariaDbOracleParser final : public MariaDBParser {
public:
  explicit MariaDbOracleParser(Compilation &c) : MariaDBParser(c) {
    hooks_.query.afterSelectFrom = +[](Parser &p, SelectStatement & a0) { static_cast<MariaDbOracleParser &>(p).afterSelectFrom(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  std::pair<std::string, int> binaryOperator() const override;
  ExprId specializedValue() override;
  void applyDialectTypeRules(BasicTypeSpec<QualifiedName> &) override;
  void afterSelectFrom(SelectStatement &);
};
class OceanBaseParser final : public MySQLParser {
public:
  explicit OceanBaseParser(Compilation &);

private:
  DdlGrammar ddlGrammar() const override;
  Statement inspectionStatement();
  bool dialectExplainAhead() const;
  Statement dialectExplain() { return oceanBaseExplain(); }
};
class TiDBParser final : public MySQLParser {
public:
  explicit TiDBParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<QualifiedName> & a0) { static_cast<TiDBParser &>(p).validateColumnType(a0); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<TiDBParser &>(p).inspectionStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<TiDBParser &>(p).triggerStatement(); };
  }

private:
  bool nameToken() const override;
  void validateColumnType(const BasicTypeSpec<QualifiedName> &);
  DdlGrammar ddlGrammar() const override;
  Statement inspectionStatement();
  Statement triggerStatement();
};
} // namespace quesail::sql::compiler
