#pragma once
#include "../parser.hpp"
#include "family_mixins.hpp"

namespace quesail::sql::compiler {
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
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<PostgreSQLParser &>(p).dialectPredicate(a0, a1); };
  }

protected:
  ExprId postfix(ExprId) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId left, int minimum);
  std::optional<Statement> dialectStatement() override;
  std::optional<Statement> extendedDdlStatement();
  bool extraCopyOption(std::string_view name, bool from, SourceRange optionRange);
  TableSource xmlTableRowSource();
  std::pair<std::string, int> binaryOperator() const override;
  DmlGrammar dmlGrammar() const override;
  void lockingRead(SelectStatement &);
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool typeNameToken() const;
  bool bareProjectionAliasToken() const;
  bool customTableOption(DdlSyntax &) override;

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
template <class Derived>
class PostgresFamilyMixin : public PostgresFamilyMixinBase<Derived, PostgreSQLParser> {
public:
  using PostgresFamilyMixinBase<Derived, PostgreSQLParser>::PostgresFamilyMixinBase;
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
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<NamePart, QualifiedName> &);
  bool ctasColumnListAhead() const;
  void onCommit(DdlSyntax &);
  void tableLayout(BasicYellowbrickLayout<NamePart> &);
  void tablePartitions(BasicYellowbrickLayout<NamePart> &);
};
class DuckDbParser final : public PostgreSQLParser {
public:
  explicit DuckDbParser(Compilation &c);

private:
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class TimescaleDbParser final : public PostgreSQLParser {
public:
  explicit TimescaleDbParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, DdlSyntax & a0) { static_cast<TimescaleDbParser &>(p).materializedViewOptions(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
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
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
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
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<CrateDbParser &>(p).sessionStatement(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> & a0) { static_cast<CrateDbParser &>(p).customConstraintTail(a0); };
  }

private:
  bool typeNameToken() const;
  ExprId specializedValue() override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool objectKeySetting(std::size_t) const;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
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
class HologresParser final : public PostgresFamilyMixin<HologresParser> {
public:
  using PostgresFamilyMixin::PostgresFamilyMixin;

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
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  bool customTableOption(DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  void implicitRowSource(TableSource &, const std::unordered_set<std::string> &);
  void superSourceAlias(TableSource &, BasicRedshiftSuperSource<NamePart> &, bool);
  bool sessionStatementAhead() const;
  Statement sessionStatement();
};
class OpenTenBaseParser final : public PostgresFamilyMixin<OpenTenBaseParser> {
public:
  using PostgresFamilyMixin::PostgresFamilyMixin;

private:
  bool customTableOption(DdlSyntax &) override;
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
  void tableRevision(TableSource &, bool readable);
  Statement inspectionStatement();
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
  std::optional<Statement> dialectStatement() override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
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

class RisingWaveParser final : public PostgresFamilyMixin<RisingWaveParser> {
public:
  explicit RisingWaveParser(Compilation &c) : PostgresFamilyMixin(c) {
    bindMaterializedViewQueryTail();
  }

protected:
  friend class PostgresFamilyMixinBase<RisingWaveParser, PostgreSQLParser>;

private:
  std::optional<Statement> dialectStatement() override;
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customAliasBoundary() const override;
  std::pair<std::string, int> binaryOperator() const override;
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
  explicit OpenGaussParser(Compilation &c) : PostgreSQLParser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<NamePart, QualifiedName> &a0) -> bool {
      return static_cast<OpenGaussParser &>(p).customConstraintColumns(a0);
    };
  }

private:
  std::optional<Statement> dialectStatement() override;
  DmlGrammar dmlGrammar() const override;
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &);
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  std::pair<std::string, int> binaryOperator() const override;
  ExprId specializedValue() override;
};
class VastbaseParser final : public PostgreSQLParser {
public:
  using PostgreSQLParser::PostgreSQLParser;

private:
  bool customTableOption(DdlSyntax &) override;
  bool customTableElement(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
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
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const CockroachParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> TableSource { return static_cast<CockroachParser &>(p).dialectRowSource(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CockroachParser &>(p).dialectPredicate(a0, a1); };
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<NamePart, QualifiedName> & a0) -> bool { return static_cast<CockroachParser &>(p).customIdentityOptions(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool customTableElement(DdlSyntax &) override;
  bool customTableOption(DdlSyntax &) override;
  bool customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) override;
  bool customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  ExprId dialectPredicate(ExprId left, int minimum);
  std::pair<std::string, int> binaryOperator() const override;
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
  std::optional<Statement> dialectStatement() override;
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
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
};
} // namespace quesail::sql::compiler
