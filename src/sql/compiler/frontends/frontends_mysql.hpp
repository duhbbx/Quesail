#pragma once
#include "../parser.hpp"
#include "family_mixins.hpp"

namespace quesail::sql::compiler {
class MySQLParser : public Parser {
public:
  explicit MySQLParser(Compilation &c) : Parser(c) {
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const MySQLParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).privilegeStatement(); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).inspectionStatement(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const MySQLParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).sessionStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<MySQLParser &>(p).triggerStatement(); };
    hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) { static_cast<MySQLParser &>(p).columnTypeOptions(a0); };
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<MySQLParser &>(p).lockingRead(a0); };
    caps_.fullJoin = false;
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const MySQLParser &>(p).precedence(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const MySQLParser &>(p).contextualIdentifier(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) -> bool { return static_cast<MySQLParser &>(p).customConstraintColumns(a0); };
  }

protected:
  std::optional<Statement> dialectStatement() override;
  std::optional<Statement> extendedMySqlStatement();
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  ExprId specializedValue() override;
  Statement olapMetadataRefresh();
  std::optional<Statement> olapNamespaceStatement();
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  Statement inspectionStatement();
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  Statement triggerStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void pagination(SelectStatement &) override;
  void lockingRead(SelectStatement &);
  RowLockSyntax rowLockPrefix(bool forShare, bool tableTargets);
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  bool contextualIdentifier(std::string_view word) const { const auto u = asciiUpper(word); return u == "QUICK" || u == "ZONE" || u == "TIME" || u == "MAXVALUE" || u == "COMMENT" || u == "OPERATOR" || u == "AUTO_INCREMENT" || u == "ENGINE" || u == "TABLESPACE" || u == "CHARSET" || u == "START" || u == "VIEW" || u == "OFFSET" || u == "SEQUENCE" || u == "ONLY" || (u == "QUALIFY" && context_.options.extension == SqlExtension::None) || (u == "TYPE" && isDorisGrammar(context_.options.extension)); }
};
template <class Derived>
class MySqlFamilyMixin : public MySqlFamilyMixinBase<Derived, MySQLParser> {
public:
  using MySqlFamilyMixinBase<Derived, MySQLParser>::MySqlFamilyMixinBase;
};
// Common single-column index grammar, with dialect-specific USING and
// properties. Plain MySQL and the other MySQL derivatives never enter it.
class OlapParser : public MySQLParser {
public:
  explicit OlapParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const OlapParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl & a0) -> BasicTableIndex<std::string> { return static_cast<OlapParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.mysqlIndexKey = +[](Parser &p, const ModelDdl & a0, bool a1, bool a2, bool a3) -> IndexElement { return static_cast<OlapParser &>(p).mysqlIndexKey(a0, a1, a2, a3); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl & a0) { static_cast<OlapParser &>(p).customIndexTail(a0); };
  }

protected:
  void viewWords(std::initializer_list<std::string_view>);
  bool viewKeyword(std::string_view);
  void requireViewKeyword(std::string_view);
  void indexOptions(StarRocksIndexOptions &);

private:
  bool customInlineIndexAhead(std::size_t offset) const;
  bool customTableElement(ModelDdl &) override;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  IndexElement mysqlIndexKey(const ModelDdl &, bool special, bool alter, bool);
  void customIndexTail(ModelDdl &);
  void indexOptions(DorisIndexOptions &);
  template<class Options> std::shared_ptr<Options> readIndexOptions(SourceRange, SourceRange);
};
// Doris and SelectDB share the wire grammar with MySQL but use their own
// collection declarations. Do not enable angle types in plain MySQL.
class DorisParser final : public OlapParser {
public:
  explicit DorisParser(Compilation &c) : OlapParser(c) {
    caps_.nullOrdering = true;
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<DorisParser &>(p).typePrefix(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DorisParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<DorisParser &>(p).dialectRowSource(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<DorisParser &>(p).dialectPredicate(a0, a1); };
    hooks_.query.queryOutputTail = +[](Parser &p, Statement &a0) { static_cast<DorisParser &>(p).queryOutputTail(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  std::optional<Statement> dorisExtendedStatement();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  ExprId dialectPredicate(ExprId, int);
  ExprId dorisExtendedValue();
  void queryOutputTail(Statement &);
  Statement indexPolicy(bool drop);
  Statement indexBuild(bool cancel);
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  std::size_t collectionDepth_ = 0;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void typePrefix(BasicTypeSpec<std::vector<std::string>> &) {
    if (completionNameAhead()) {
      nameCompletionProbe_->typeName = true;
      nameCompletionProbe_->dorisCollectionDepth = collectionDepth_;
    }
  }
};
class StarRocksParser final : public OlapParser {
public:
  explicit StarRocksParser(Compilation &c) : OlapParser(c) {
    hooks_.ddl.materializedViewOptions = +[](Parser &p, ModelDdl & a0) { static_cast<StarRocksParser &>(p).materializedViewOptions(a0); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<StarRocksParser &>(p).inspectionStatement(); };
    hooks_.ddl.layoutKeyColumns = +[](Parser &p, const ModelDdl & a0, std::vector<std::string> & a1) { static_cast<StarRocksParser &>(p).layoutKeyColumns(a0, a1); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<StarRocksParser &>(p).typePrefix(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const StarRocksParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<StarRocksParser &>(p).dialectRowSource(); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  std::optional<Statement> starRocksExtendedStatement();
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  std::pair<std::string, int> binaryOperator() const override;
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  void materializedViewOptions(ModelDdl &);
  Statement inspectionStatement();
  std::string viewString(SourceRange &);
  QualifiedName viewName();
  void refreshScheme(OlapViewOptions<std::string> &);
  void layoutKeyColumns(const ModelDdl &, std::vector<std::string> &);
  void noteViewKey(const ModelDdl &, const std::vector<std::string> &);
  void partitionScheme(const ModelDdl &, OlapViewOptions<std::string> &);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) override {
    return warehouseAngleTypeArguments(type);
  }
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void typePrefix(BasicTypeSpec<std::vector<std::string>> &) {
    if (completionNameAhead()) nameCompletionProbe_->typeName = true;
  }
  void viewIndex(const ModelDdl &, OlapViewOptions<std::string> &);
  void manualRefresh(OlapViewOptions<std::string> &);
};
class ClickHouseParser final : public MySQLParser {
public:
  explicit ClickHouseParser(Compilation &c) : MySQLParser(c) {
    hooks_.stmt.dialectInsertSourcePrefix = +[](Parser &p, Statement & a0) { static_cast<ClickHouseParser &>(p).dialectInsertSourcePrefix(a0); };
    hooks_.query.queryOutputTail = +[](Parser &p, Statement & a0) { static_cast<ClickHouseParser &>(p).queryOutputTail(a0); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<ClickHouseParser &>(p).limitValue(); };
    hooks_.expr.scalarWithAhead = +[](const Parser &p) -> bool { return static_cast<const ClickHouseParser &>(p).scalarWithAhead(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const ClickHouseParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<ClickHouseParser &>(p).dialectRowSource(); };
    hooks_.query.dialectJoinOperator = +[](Parser &p, Relation & a0) -> std::optional<JoinKind> { return static_cast<ClickHouseParser &>(p).dialectJoinOperator(a0); };
    hooks_.query.dialectJoinCondition = +[](Parser &p, Relation & a0) -> bool { return static_cast<ClickHouseParser &>(p).dialectJoinCondition(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<ClickHouseParser &>(p).dialectPredicate(a0, a1); };
    hooks_.query.afterSelectFrom = +[](Parser &p, SelectStatement &a0) { static_cast<ClickHouseParser &>(p).afterSelectFrom(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const ClickHouseParser &>(p).contextualIdentifier(a0); };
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
  ModelTable dialectRowSource();
  bool customAliasBoundary() const override;
  bool contextualIdentifier(std::string_view) const;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool createDialectDdl(Statement &, ModelDdl &) override;
  ExprId dialectPredicate(ExprId left, int minimum);
  std::pair<std::string, int> binaryOperator() const override;
  bool modifiedJoinAhead() const;
  std::optional<JoinKind> dialectJoinOperator(Relation &);
  bool dialectJoinCondition(Relation &);
  void afterSelectFrom(SelectStatement &);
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
class MySqlNdbParser final : public MySqlFamilyMixin<MySqlNdbParser> {
public:
  explicit MySqlNdbParser(Compilation &c) : MySqlFamilyMixin(c) {
    bindAlterDialectTableOption();
    bindFinishDialectStatement();
  }

protected:
  friend class MySqlFamilyMixinBase<MySqlNdbParser, MySQLParser>;

private:
  MySqlNdbStorageSelection storageMedium(bool column);
  std::optional<Statement> dialectStatement() override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  bool alterDialectTableOption(ModelDdl &);
  void finishDialectStatement(Statement &);
};
class GoldenDbParser final : public MySqlFamilyMixin<GoldenDbParser> {
public:
  explicit GoldenDbParser(Compilation &c) : MySqlFamilyMixin(c) {
    bindGlobalIndexPrefix();
  }

protected:
  friend class MySqlFamilyMixinBase<GoldenDbParser, MySQLParser>;

private:
  bool takeGlobalIndexPrefix(ModelDdl &);
  bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
};
class ManticoreParser final : public MySQLParser {
public:
  explicit ManticoreParser(Compilation &c) : MySQLParser(c) {
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<ManticoreParser &>(p).inspectionStatement(); };
  }

private:
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  Statement inspectionStatement();
  void queryTail(SelectStatement &) override;
};
class SingleStoreParser final : public MySqlFamilyMixin<SingleStoreParser> {
public:
  explicit SingleStoreParser(Compilation &c) : MySqlFamilyMixin(c) {
    caps_.allowsGlobalTemporaryTables = true;
  }

private:
  void tableStorePrefix(ModelDdl &) override;
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  BasicSingleStoreKey<std::string> distributionKey(bool shard, std::size_t begin);
};
class TdSqlParser final : public MySqlFamilyMixin<TdSqlParser> {
public:
  using MySqlFamilyMixin::MySqlFamilyMixin;

private:
  bool customTableOption(ModelDdl &) override;
};
class PolarDbXParser final : public MySqlFamilyMixin<PolarDbXParser> {
public:
  explicit PolarDbXParser(Compilation &c) : MySqlFamilyMixin(c) {
    bindGlobalIndexPrefix();
    bindInlineIndexHooks();
  }

protected:
  friend class MySqlFamilyMixinBase<PolarDbXParser, MySQLParser>;

private:
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool takeGlobalIndexPrefix(ModelDdl &);
  bool customInlineIndexAhead(std::size_t offset) const;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  void customIndexTail(ModelDdl &);
  std::shared_ptr<const BasicPolarDbXIndex<std::string>> indexTail(PolarDbXIndexKind, SourceRange, bool temporary);
  std::optional<PolarDbXIndexKind> indexKind(std::size_t offset) const;
  bool databaseOption(ModelDdl &);
  BasicDrdsLayout<std::string> drdsPartition();
  BasicDrdsPartitionRule<std::string> partitionRule(bool database);
};
class DoltParser final : public MySQLParser {
public:
  explicit DoltParser(Compilation &c) : MySQLParser(c) {
    hooks_.query.lockingRead = +[](Parser &p, SelectStatement & a0) { static_cast<DoltParser &>(p).lockingRead(a0); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<DoltParser &>(p).tableRevision(a0, a1); };
  }

private:
  void lockingRead(SelectStatement &);
  void tableRevision(ModelTable &, bool readable);
};
class HighGoMySqlParser final : public MySqlFamilyMixin<HighGoMySqlParser> {
public:
  using MySqlFamilyMixin::MySqlFamilyMixin;

private:
  std::optional<Statement> dialectStatement() override;
  void validateDialectStatement(const Statement &) override;
};
class GBase8aParser final : public MySQLParser {
public:
  using MySQLParser::MySQLParser;

private:
  bool customTableOption(ModelDdl &) override;
};
// Distinct product frontends share the supported MySQL-compatible grammar.
class MariaDBParser : public MySQLParser {
public:
  explicit MariaDBParser(Compilation &);
protected:
  std::optional<Statement> dialectStatement() override;
  ExprId specializedValue() override;
  void sequenceOptions(ModelDdl &, bool alter);
  void tableRevision(ModelTable &, bool rowSource);
  DmlGrammar dmlGrammar() const override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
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
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void afterSelectFrom(SelectStatement &);
};
class OceanBaseParser final : public MySQLParser {
public:
  explicit OceanBaseParser(Compilation &);

private:
  DdlGrammar ddlGrammar() const override;
  std::optional<Statement> dialectStatement() override;
  Statement inspectionStatement();
  bool dialectExplainAhead() const;
  Statement dialectExplain() { return oceanBaseExplain(); }
};
class TiDBParser final : public MySQLParser {
public:
  explicit TiDBParser(Compilation &c) : MySQLParser(c) {
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<TiDBParser &>(p).validateColumnType(a0); };
    hooks_.stmt.inspectionStatement = +[](Parser &p) -> Statement { return static_cast<TiDBParser &>(p).inspectionStatement(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> Statement { return static_cast<TiDBParser &>(p).triggerStatement(); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const TiDBParser &>(p).contextualIdentifier(a0); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &a0) { static_cast<TiDBParser &>(p).customIndexTail(a0); };
  }

private:
  bool nameToken() const override;
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> &);
  DdlGrammar ddlGrammar() const override;
  std::optional<Statement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override;
  bool customAliasBoundary() const override;
  void pagination(SelectStatement &) override;
  ExprId specializedValue() override;
  bool contextualIdentifier(std::string_view word) const;
  void customIndexTail(ModelDdl &);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  Statement inspectionStatement();
  Statement triggerStatement();
};
} // namespace quesail::sql::compiler
