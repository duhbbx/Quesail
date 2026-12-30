#pragma once
#include <cstdint>
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
namespace quesail::sql::compiler {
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
} // namespace quesail::sql::compiler
