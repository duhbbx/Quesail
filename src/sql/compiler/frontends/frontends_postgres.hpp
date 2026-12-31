#pragma once
#include "../parser/parser.hpp"
#include "family_mixins.hpp"

namespace quesail::sql::compiler {
class PostgreSQLParser : public Parser {
public:
  explicit PostgreSQLParser(Compilation &c) : Parser(c) {
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<PostgreSQLParser &>(p).lockingRead(a0); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).sessionStatement(); };
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).typeNameToken(); };
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).bareProjectionAliasToken(); };
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).privilegeStatement(); };
    hooks_.stmt.vacuumStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).vacuumStatement(); };
    hooks_.stmt.postgresMaintenanceStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).postgresMaintenanceStatement(); };
    hooks_.stmt.postgresPublicationStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).postgresPublicationStatement(); };
    hooks_.stmt.postgresSubscriptionStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).postgresSubscriptionStatement(); };
    hooks_.stmt.copyStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).copyStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> ModelStatement { return static_cast<PostgreSQLParser &>(p).triggerStatement(); };
    hooks_.expr.functionNameToken = +[](const Parser &p) -> bool { return static_cast<const PostgreSQLParser &>(p).functionNameToken(); };
    hooks_.ddl.materializedViewOptions = +[](Parser &p, ModelDdl & a0) { static_cast<PostgreSQLParser &>(p).materializedViewOptions(a0); };
    caps_.nullOrdering = true;
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const PostgreSQLParser &>(p).precedence(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<PostgreSQLParser &>(p).dialectPredicate(a0, a1); };
  }

protected:
  ExprId postfix(ExprId) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId left, int minimum);
  std::optional<ModelStatement> dialectStatement() override;
  std::optional<ModelStatement> extendedDdlStatement();
  bool extraCopyOption(std::string_view name, bool from, SourceRange optionRange);
  ModelTable xmlTableRowSource();
  std::pair<std::string, int> binaryOperator() const override;
  DmlGrammar dmlGrammar() const override;
  void lockingRead(ModelStatement &);
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  bool typeNameToken() const;
  bool bareProjectionAliasToken() const;
  bool customTableOption(ModelDdl &) override;

private:
  ModelStatement searchPathStatement();
  ModelStatement notificationStatement();
  PgSettingValue runtimeSettingValue(bool timeZone);
  bool privilegeStatementAhead() const;
  ModelStatement privilegeStatement();
  ModelStatement vacuumStatement();
  ModelStatement postgresMaintenanceStatement();
  ModelStatement postgresPublicationStatement();
  void publicationMembers(ModelPgPublication &, bool allowAll);
  void publicationTableList(std::vector<ModelPgPublication::Member> &, bool excluded, bool removing);
  PgPublicationOptions publicationOptions();
  BasicPgRoleReference<NamePart> replicationOwner();
  ModelStatement postgresSubscriptionStatement();
  void subscriptionPublications(ModelPgSubscription &);
  void subscriptionSettings(ModelPgSubscription &);
  ModelStatement repackStatement();
  ModelStatement reindexStatement();
  ModelStatement walWaitStatement();
  bool maintenanceBoolean();
  ModelStatement clusterStatement();
  std::string maintenanceOptionName();
  Token maintenanceValue();
  void maintenanceError(SourceRange, std::string);
  ModelStatement copyStatement();
  ModelStatement triggerStatement();
  int optionInteger(int max);
  bool optionBoolean();
  ExprId paginationValue(bool restricted=false);
  bool paginationPrimary(std::size_t begin,ExprId) const;
  bool nameToken() const override;
  bool functionNameToken() const;
  DdlGrammar ddlGrammar() const override;
  void materializedViewOptions(ModelDdl &);
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  int precedence(std::string_view op) const;
};
template <class Derived>
class PostgresFamilyMixin : public PostgresFamilyMixinBase<Derived, PostgreSQLParser> {
public:
  using PostgresFamilyMixinBase<Derived, PostgreSQLParser>::PostgresFamilyMixinBase;
};
class AuroraDsqlParser final : public PostgreSQLParser {
public:
  explicit AuroraDsqlParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createDialectNamespace = +[](Parser &p, ModelDdl & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).createDialectNamespace(a0); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<AuroraDsqlParser &>(p).lockingRead(a0); };
    hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) { static_cast<AuroraDsqlParser &>(p).columnTypeOptions(a0); };
    hooks_.ddl.sequenceOptions = +[](Parser &p, ModelDdl & a0, bool a1) { static_cast<AuroraDsqlParser &>(p).sequenceOptions(a0, a1); };
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).customIdentityOptions(a0); };
    hooks_.ddl.alterDialectPrefix = +[](Parser &p, ModelDdl & a0) { static_cast<AuroraDsqlParser &>(p).alterDialectPrefix(a0); };
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl & a0, BasicAlterAction<std::string, std::vector<std::string>> & a1) -> bool { return static_cast<AuroraDsqlParser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.ddl.alterColumnTypeOption = +[](Parser &p, BasicAlterAction<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).alterColumnTypeOption(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<AuroraDsqlParser &>(p).customConstraintColumns(a0); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<AuroraDsqlParser &>(p).customConstraintTail(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, ModelStatement & a0) { static_cast<AuroraDsqlParser &>(p).finishDialectStatement(a0); };
  }

private:
  bool createDialectNamespace(ModelDdl &);
  void lockingRead(ModelStatement &);
  void validateDialectStatement(const ModelStatement &) override;
  void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void sequenceOptions(ModelDdl &, bool alter);
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void parseSequenceOptions(BasicAuroraDsqlSequence<std::vector<std::string>> &, SequenceOptions &, bool alter, bool identity);
  void alterDialectPrefix(ModelDdl &);
  bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  bool alterColumnTypeOption(BasicAlterAction<std::string, std::vector<std::string>> &);
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  AuroraDsqlColumnStorage columnStorageMode();
  std::optional<ModelStatement> dialectStatement() override;
  void finishDialectStatement(ModelStatement &);
};
class YellowbrickParser final : public PostgreSQLParser {
public:
  explicit YellowbrickParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const YellowbrickParser &>(p).bareProjectionAliasToken(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<YellowbrickParser &>(p).customConstraintTail(a0); };
  }

private:
  bool bareProjectionAliasToken() const;
  bool customAliasBoundary() const override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool ctasColumnListAhead() const;
  void onCommit(ModelDdl &);
  void tableLayout(BasicYellowbrickLayout<std::string> &);
  void tablePartitions(BasicYellowbrickLayout<std::string> &);
};
class DuckDbParser final : public PostgreSQLParser {
public:
  explicit DuckDbParser(Compilation &c);

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class TimescaleDbParser final : public PostgreSQLParser {
public:
  explicit TimescaleDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, ModelDdl & a0) { static_cast<TimescaleDbParser &>(p).materializedViewOptions(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  void materializedViewOptions(ModelDdl &);
};
class FireboltParser final : public PostgreSQLParser {
public:
  explicit FireboltParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const FireboltParser &>(p).typeNameToken(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<FireboltParser &>(p).customConstraintTail(a0); };
  }

private:
  bool typeNameToken() const;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool customAliasBoundary() const override;
  void primaryIndex(BasicFireboltTable<std::string> &, FireboltPrimaryIndexAction);
  void tableLayout(ModelDdl &);
  ExprId storageParameter();
};
class AlloyDbParser final : public PostgresFamilyMixin<AlloyDbParser> {
public:
  using PostgresFamilyMixin::PostgresFamilyMixin;

private:
  std::pair<std::string, int> binaryOperator() const override;
};
class CrateDbParser final : public PostgreSQLParser {
public:
  explicit CrateDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.expr.typeNameToken = +[](const Parser &p) -> bool { return static_cast<const CrateDbParser &>(p).typeNameToken(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const CrateDbParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<CrateDbParser &>(p).sessionStatement(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<CrateDbParser &>(p).customConstraintTail(a0); };
  }

private:
  bool typeNameToken() const;
  ExprId specializedValue() override;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  bool objectKeySetting(std::size_t) const;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool customAliasBoundary() const override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  std::optional<std::string> analyzer();
  BasicCrateColumnPath<std::string> columnPath();
  std::vector<BasicCrateColumnPath<std::string>> keyColumns();
  void settings(ModelDdl &, SourceRange start, bool reset);
};
class MonetDbParser final : public PostgreSQLParser {
public:
  explicit MonetDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createTableQueryTail = +[](Parser &p, ModelDdl & a0) { static_cast<MonetDbParser &>(p).createTableQueryTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  bool customAliasBoundary() const override;
  ExprId postfix(ExprId) override;
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  void createTableQueryTail(ModelDdl &);
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void validateDialectStatement(const ModelStatement &) override;
};
class HologresParser final : public PostgresFamilyMixin<HologresParser> {
public:
  using PostgresFamilyMixin::PostgresFamilyMixin;

private:
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void tableProperties(ModelDdl &, SourceRange);
};
class RedshiftParser final : public PostgreSQLParser {
public:
  explicit RedshiftParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<RedshiftParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const RedshiftParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<RedshiftParser &>(p).dialectRowSource(); };
    hooks_.query.implicitRowSource = +[](Parser &p, ModelTable & a0, const std::unordered_set<std::string> & a1) { static_cast<RedshiftParser &>(p).implicitRowSource(a0, a1); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const RedshiftParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<RedshiftParser &>(p).sessionStatement(); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  void validateDialectStatement(const ModelStatement &) override;
  void selectBeforeQuantifier(ModelStatement &);
  void queryTail(ModelStatement &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool customTableOption(ModelDdl &) override;
  std::optional<ModelStatement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  void implicitRowSource(ModelTable &, const std::unordered_set<std::string> &);
  void superSourceAlias(ModelTable &, BasicRedshiftSuperSource<NamePart> &, bool);
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
};
class OpenTenBaseParser final : public PostgresFamilyMixin<OpenTenBaseParser> {
public:
  using PostgresFamilyMixin::PostgresFamilyMixin;

private:
  bool customTableOption(ModelDdl &) override;
};
class DoltgresParser final : public PostgresFamilyMixin<DoltgresParser> {
public:
  explicit DoltgresParser(Compilation &c) : PostgresFamilyMixin(c) {
    bindSessionStatementAhead();
    bindTableRevision();
    bindInspectionStatement();
  }

protected:
  friend class PostgresFamilyMixinBase<DoltgresParser, PostgreSQLParser>;

private:
  bool sessionStatementAhead() const;
  void tableRevision(ModelTable &, bool readable);
  ModelStatement inspectionStatement();
  DoltTableRevision revision();
};
class IvorySqlParser final : public PostgresFamilyMixin<IvorySqlParser> {
public:
  explicit IvorySqlParser(Compilation &c) : PostgresFamilyMixin(c) {
    bindSessionStatement();
  }

protected:
  friend class PostgresFamilyMixinBase<IvorySqlParser, PostgreSQLParser>;

private:
  ModelStatement sessionStatement();
};
class GreenplumFamilyParser : public PostgreSQLParser {
public:
  explicit GreenplumFamilyParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<GreenplumFamilyParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.createTableQueryTail = +[](Parser &p, ModelDdl & a0) { static_cast<GreenplumFamilyParser &>(p).createTableQueryTail(a0); };
  }

private:
  using Storage = BasicMppTableStorage<std::string, std::vector<std::string>>;
  std::optional<ModelStatement> dialectStatement() override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customAliasBoundary() const override;
  void createTableQueryTail(ModelDdl &);
  bool distribution(ModelDdl &);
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

class RisingWaveParser final : public PostgresFamilyMixin<RisingWaveParser> {
public:
  explicit RisingWaveParser(Compilation &c) : PostgresFamilyMixin(c) {
    bindMaterializedViewQueryTail();
  }

protected:
  friend class PostgresFamilyMixinBase<RisingWaveParser, PostgreSQLParser>;

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool customAliasBoundary() const override;
  std::pair<std::string, int> binaryOperator() const override;
  void materializedViewQueryTail(ModelDdl &);
};
class MaterializeParser final : public PostgreSQLParser {
public:
  explicit MaterializeParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, ModelDdl & a0) { static_cast<MaterializeParser &>(p).materializedViewOptions(a0); };
    hooks_.ddl.materializedViewQueryTail = +[](Parser &p, ModelDdl & a0) { static_cast<MaterializeParser &>(p).materializedViewQueryTail(a0); };
  }

private:
  void materializedViewOptions(ModelDdl &);
  void materializedViewQueryTail(ModelDdl &);
};
class KwDbParser final : public PostgreSQLParser {
public:
  explicit KwDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.createDialectNamespace = +[](Parser &p, ModelDdl & a0) -> bool { return static_cast<KwDbParser &>(p).createDialectNamespace(a0); };
  }

private:
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool createDialectNamespace(ModelDdl &);
  KwDbRetention retention();
};
class SpannerPostgresParser final : public PostgreSQLParser {
public:
  explicit SpannerPostgresParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SpannerPostgresParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SpannerPostgresParser &>(p).dialectRowSource(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl & a0) { static_cast<SpannerPostgresParser &>(p).customIndexTail(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  DmlGrammar dmlGrammar() const override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  void customIndexTail(ModelDdl &);
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void validateDialectStatement(const ModelStatement &) override;
  void ttl(ModelDdl &, SpannerTtlAction, std::size_t begin);
};
class OpenGaussParser final : public PostgreSQLParser {
public:
  explicit OpenGaussParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) -> bool {
      return static_cast<OpenGaussParser &>(p).customConstraintColumns(a0);
    };
    hooks_.query.hierarchyClause = +[](Parser &p, ModelStatement &a0) {
      static_cast<OpenGaussParser &>(p).hierarchyClause(a0);
    };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  DmlGrammar dmlGrammar() const override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  bool customTableOption(ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  std::pair<std::string, int> binaryOperator() const override;
  bool customAliasBoundary() const override;
  void hierarchyClause(ModelStatement &);
  ExprId specializedValue() override;
};
class VastbaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
};
class GBase8cParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void distribution(BasicMppTableLayout<std::string> &);
  void distributionTarget(BasicMppTableLayout<std::string> &);
  bool storageOption(ModelDdl &);
};
class CockroachParser final : public PostgreSQLParser {
public:
  explicit CockroachParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.query.historicalReadAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).historicalReadAhead(); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<CockroachParser &>(p).lockingRead(a0); };
    hooks_.query.historicalReadClause = +[](Parser &p, ModelStatement & a0) { static_cast<CockroachParser &>(p).historicalReadClause(a0); };
    hooks_.stmt.setTransactionCharacteristicsAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).setTransactionCharacteristicsAhead(); };
    hooks_.stmt.dialectTransactionCharacteristic = +[](Parser &p, ModelTransaction & a0) -> bool { return static_cast<CockroachParser &>(p).dialectTransactionCharacteristic(a0); };
    hooks_.stmt.noteTransactionOptions = +[](Parser &p, const ModelTransaction & a0) { static_cast<CockroachParser &>(p).noteTransactionOptions(a0); };
    hooks_.query.namedTableReference = +[](Parser &p, ModelTable & a0, bool a1, NameCompletionKind a2) { static_cast<CockroachParser &>(p).namedTableReference(a0, a1, a2); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<CockroachParser &>(p).tableRevision(a0, a1); };
    hooks_.ddl.commentDialectTarget = +[](Parser &p, ModelDdl & a0) { static_cast<CockroachParser &>(p).commentDialectTarget(a0); };
    hooks_.ddl.dropDialectDdl = +[](Parser &p, ModelDdl & a0) -> bool { return static_cast<CockroachParser &>(p).dropDialectDdl(a0); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<CockroachParser &>(p).dialectExplain(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<CockroachParser &>(p).dialectRowSource(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CockroachParser &>(p).dialectPredicate(a0, a1); };
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<CockroachParser &>(p).customIdentityOptions(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  ExprId dialectPredicate(ExprId left, int minimum);
  std::pair<std::string, int> binaryOperator() const override;
  DmlGrammar dmlGrammar() const override;
  bool historicalReadAhead() const;
  void lockingRead(ModelStatement &);
  void historicalReadClause(ModelStatement &);
  bool setTransactionCharacteristicsAhead() const;
  bool dialectTransactionCharacteristic(ModelTransaction &);
  void noteTransactionOptions(const ModelTransaction &);
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void namedTableReference(ModelTable &, bool allowWildcard, NameCompletionKind);
  void tableRevision(ModelTable &, bool rowSource);
  void indexFlags(ModelTable &);
  void commentDialectTarget(ModelDdl &);
  bool dropDialectDdl(ModelDdl &);
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void indexVisibility(CockroachIndexSyntax &);
  void indexTarget(std::vector<std::string> &, SourceRange &, ModelDdl &, CockroachIndexSyntax &);
  void indexStorage(ModelDdl &, CockroachIndexSyntax &);
  ExprId typeAnnotation(ExprId input, std::size_t begin, bool functionForm);
  ExprId historicalTimestamp();
  bool dialectExplainAhead() const;
  ModelStatement dialectExplain();
};
class YugabyteParser final : public PostgreSQLParser {
public:
  explicit YugabyteParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const YugabyteParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<YugabyteParser &>(p).dialectExplain(); };
  }

private:
  bool dialectExplainAhead() const;
  ModelStatement dialectExplain();
  std::optional<ModelStatement> dialectStatement() override;
};
class EdbAdvancedServerParser final : public PostgreSQLParser {
public:
  explicit EdbAdvancedServerParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<EdbAdvancedServerParser &>(p).sessionStatement(); };
    hooks_.expr.bareProjectionAliasToken = +[](const Parser &p) -> bool { return static_cast<const EdbAdvancedServerParser &>(p).bareProjectionAliasToken(); };
    hooks_.query.hierarchyClause = +[](Parser &p, ModelStatement & a0) { static_cast<EdbAdvancedServerParser &>(p).hierarchyClause(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement synonymStatement();
  ModelStatement databaseLinkStatement();
  ModelStatement sessionStatement();
  bool customTableOption(ModelDdl &) override;
  ExprId specializedValue() override;
  bool bareProjectionAliasToken() const;
  std::pair<std::string, int> binaryOperator() const override;
  bool customAliasBoundary() const override;
  void hierarchyClause(ModelStatement &);
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
};
} // namespace quesail::sql::compiler
