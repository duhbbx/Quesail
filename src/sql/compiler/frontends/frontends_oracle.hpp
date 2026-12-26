#pragma once
#include "../parser.hpp"
#include "family_mixins.hpp"
#include "oracle_corpus_extensions.hpp"

namespace quesail::sql::compiler {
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
    hooks_.ddl.customIndexTail = +[](Parser &p, DdlSyntax &d) { static_cast<OracleParser &>(p).customIndexTail(d); };
    hooks_.expr.dialectPredicate = &OracleCorpusExtensions::isJsonPredicate;
    caps_.nullOrdering = true;
  }

private:
  ExprId postfix(ExprId base) override;
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  bool dialectRowSourceAhead() const;
  TableSource dialectRowSource();
  bool customAliasBoundary() const override {
    return context_.options.extension == SqlExtension::None &&
           ((at("LOG") && at("ERRORS", 1)) ||
            (at("SAMPLE") && (at("(", 1) || (at("BLOCK", 1) && at("(", 2)))));
  }
  void hierarchyClause(SelectStatement &);
  Statement packageStatement();
  DdlGrammar ddlGrammar() const override;

protected:
  std::optional<Statement> dialectStatement() override;
  bool customTableOption(DdlSyntax &) override;
  void customIndexTail(DdlSyntax &);
  ExprId specializedValue() override;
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
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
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
  std::optional<Statement> dialectStatement() override;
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
    hooks_.ddl.customIndexTail = +[](Parser &p, DdlSyntax &a0) { static_cast<DamengParser &>(p).customIndexTail(a0); };
  }

private:
  bool callAhead() const;
  Statement callStatement();
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  bool customTableOption(DdlSyntax &) override;
  void customIndexTail(DdlSyntax &);
  bool damengStorageOption(DdlSyntax &);
  bool alterDialectDdl(Statement &, DdlSyntax &) override;
  std::optional<Statement> dialectStatement() override;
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
} // namespace quesail::sql::compiler
