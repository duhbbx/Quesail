#include "doris_signature.hpp"
#include "olap_explain.hpp"
#include "frontends/frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include <algorithm>
#include <iterator>

namespace quesail::sql::compiler {
const char *inspectionKindName(InspectionKind kind) {
  switch (kind) {
  case InspectionKind::StarRocksMaterializedViews: return "MATERIALIZED VIEWS";
  case InspectionKind::DorisCatalog: return "CATALOG";
  case InspectionKind::DorisAnalyzers:
  case InspectionKind::DorisTokenizers:
  case InspectionKind::DorisTokenFilters:
  case InspectionKind::DorisCharFilters:
  case InspectionKind::DorisNormalizers:
    for (const auto &policy : detail::dorisIndexPolicies)
      if (policy.listing == kind) return policy.show;
    return "";
  case InspectionKind::DorisIndexBuildJobs: return "BUILD INDEX";
  case InspectionKind::DorisMaterializedViewJobs: return "ALTER TABLE MATERIALIZED VIEW";
  case InspectionKind::OlapPartitions: return "PARTITIONS";
  case InspectionKind::OlapTemporaryPartitions: return "TEMPORARY PARTITIONS";
  case InspectionKind::OlapColumnJobs: return "ALTER TABLE COLUMN";
  case InspectionKind::OlapRollupJobs: return "ALTER TABLE ROLLUP";
  case InspectionKind::StarRocksOptimizeJobs: return "ALTER TABLE OPTIMIZE";
  case InspectionKind::StarRocksMaterializedViewJobs: return "ALTER MATERIALIZED VIEW";
  case InspectionKind::OceanBaseRecycleBin: return "RECYCLEBIN";
  case InspectionKind::TableGroups: return "TABLEGROUPS";
  case InspectionKind::DdlStatus: return "ADMIN SHOW DDL";
  case InspectionKind::DdlJobs: return "ADMIN SHOW DDL JOBS";
  case InspectionKind::Databases: return "DATABASES";
  case InspectionKind::Tables: return "TABLES";
  case InspectionKind::Columns: return "COLUMNS";
  case InspectionKind::Indexes: return "INDEX";
  case InspectionKind::TableStatus: return "TABLE STATUS";
  case InspectionKind::Variables: return "VARIABLES";
  case InspectionKind::Status: return "STATUS";
  case InspectionKind::ProcessList: return "PROCESSLIST";
  case InspectionKind::Warnings: return "WARNINGS";
  case InspectionKind::CnosDbQueries: return "QUERIES";
  case InspectionKind::ManticoreMeta: return "META";
  case InspectionKind::ManticoreVersion: return "VERSION";
  case InspectionKind::Errors: return "ERRORS";
  case InspectionKind::CreateDefinition: return "CREATE";
  case InspectionKind::Describe: return "DESCRIBE";
  case InspectionKind::Catalogs: return "CATALOGS";
  case InspectionKind::Schemas: return "SCHEMAS";
  case InspectionKind::Functions: return "FUNCTIONS";
  case InspectionKind::SessionProperties: return "SESSION";
  case InspectionKind::TableStatistics: return "STATS";
  case InspectionKind::DuckDbSummarize: return "SUMMARIZE";
  case InspectionKind::Roles: return "ROLES";
  case InspectionKind::CurrentRoles: return "CURRENT ROLES";
  case InspectionKind::RoleGrants: return "ROLE GRANTS";
  case InspectionKind::Grants: return "GRANTS";
  case InspectionKind::ReplicaStatus: case InspectionKind::Replicas:
  case InspectionKind::BinaryLogStatus: case InspectionKind::BinaryLogs:
    return mysqlReplicationInspectionName(kind, false);
  }
  return "UNKNOWN";
}
const char *mysqlReplicationInspectionName(InspectionKind kind, bool legacy) {
  switch (kind) {
  case InspectionKind::ReplicaStatus: return legacy ? "SLAVE STATUS" : "REPLICA STATUS";
  case InspectionKind::Replicas: return legacy ? "SLAVE HOSTS" : "REPLICAS";
  case InspectionKind::BinaryLogStatus: return legacy ? "MASTER STATUS" : "BINARY LOG STATUS";
  case InspectionKind::BinaryLogs: return legacy ? "MASTER LOGS" : "BINARY LOGS";
  default: return nullptr;
  }
}
const char *inspectionObjectName(InspectionObject object) {
  switch (object) {
  case InspectionObject::Catalog: return "CATALOG";
  case InspectionObject::Table: return "TABLE";
  case InspectionObject::View: return "VIEW";
  case InspectionObject::Database: return "DATABASE";
  case InspectionObject::Function: return "FUNCTION";
  case InspectionObject::Procedure: return "PROCEDURE";
  case InspectionObject::Trigger: return "TRIGGER";
  case InspectionObject::Event: return "EVENT";
  case InspectionObject::TableGroup: return "TABLEGROUP";
  case InspectionObject::Sequence: return "SEQUENCE";
  case InspectionObject::Schema: return "SCHEMA";
  case InspectionObject::MaterializedView: return "MATERIALIZED VIEW";
  }
  return "UNKNOWN";
}
ModelStatement Parser::defaultInspectionStatement() {
  fail("inspection statement is not implemented for this dialect",
       DiagnosticCode::UnsupportedSyntax);
}

std::string_view mySqlExplainFormatName(MySqlExplainFormat format) {
  switch (format) {
  case MySqlExplainFormat::Traditional: return "TRADITIONAL";
  case MySqlExplainFormat::Json: return "JSON";
  case MySqlExplainFormat::Tree: return "TREE";
  }
  return {};
}

bool Parser::mysqlExplainAhead() const {
  if (!dialectPrinterTraits(context_.dialect).isMySqlEngine || (!at("EXPLAIN") && !at("DESC") && !at("DESCRIBE")))
    return false;
  const auto extension = context_.options.extension;
  if (isOlapExtension(extension)) {
    // DESC t [ALL] is metadata inspection. A mode-like identifier can
    // still be a table, so look through the bounded prefix for a query.
    if (at("EXPLAIN")) return true;
    std::size_t i = 1;
    for (const auto &option : detail::olapExplainOptions) {
      if (!option.available(extension) || !at(option.word, i)) continue;
      ++i;
      if (option.requiresPlan(extension) && at("PLAN", i)) ++i;
      if (option.acceptsProcess(extension) && at("PROCESS", i)) ++i;
      break;
    }
    return queryAhead(i) || at("INSERT", i) || at("UPDATE", i) || at("DELETE", i);
  }
  if (extension != SqlExtension::None) return false;
  return at("ANALYZE", 1) || at("FORMAT", 1) || at("INTO", 1) || at("FOR", 1) || at("WITH", 1) ||
         at("INSERT", 1) || at("REPLACE", 1) || at("UPDATE", 1) || at("DELETE", 1) ||
         queryAhead(1);
}

ModelStatement Parser::mysqlExplain() {
  using Format = MySqlExplainFormat;
  ModelStatement result;
  result.kind = StatementKind::Explain;
  auto &command = result.mysqlExplain.emplace();
  command.origin.begin = take().range.begin;
  const auto extension = context_.options.extension;
  if (isOlapExtension(extension)) {
    auto &plan = command.olap.emplace();
    const auto keyword = [&] { context_.ddlOptionKeywords.push_back(take().range); };
    if (at("FORMAT")) fail("当前方言不支持 MySQL EXPLAIN FORMAT，请使用原生计划选项",
                           DiagnosticCode::UnsupportedSyntax);
    if (current().kind == TokenKind::Word) {
      if (const auto *option = detail::olapExplainOption(asciiUpper(current().value), extension)) {
        plan.mode = option->mode;
        keyword();
        if (option->requiresPlan(extension)) {
          if (!at("PLAN")) fail("指定计划阶段后需要 PLAN");
          keyword();
        }
        if (option->acceptsProcess(extension) && at("PROCESS")) {
          plan.process = true;
          keyword();
        }
      }
    }
    plan.prefix = {command.origin.begin, previous().range.end};
    command.analyze = plan.mode == OlapExplainMode::Analyze;
    if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE"))
      fail("EXPLAIN 需要查询或数据操作语句");
    auto explained = statement();
    if (explained.replaceExisting || !detail::olapExplainSource(plan.mode, explained.kind))
      fail(command.analyze ? "StarRocks EXPLAIN ANALYZE 仅支持查询和 INSERT" :
                             "当前方言不支持该执行计划语句", DiagnosticCode::UnsupportedSyntax);
    result.source = storeQuery(std::move(explained));
    command.origin.end = previous().range.end;
    return result;
  }
  if (at("ANALYZE")) {
    if (!context_.options.mySqlAtLeast(8, 0, 18))
      fail("MySQL EXPLAIN ANALYZE requires MySQL 8.0.18 or later", DiagnosticCode::UnsupportedVersion);
    take();
    command.analyze = true;
  }
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywordPunctuation = true;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("FORMAT")) {
    offer({"="});
    expect("=");
    if (!command.analyze) offer({"TRADITIONAL", "JSON", "TREE"});
    else if (context_.options.mySqlAtLeast(8, 3)) offer({"TREE", "JSON"});
    else offer({"TREE"});
    const Format formats[] = {Format::Traditional, Format::Json, Format::Tree};
    const auto spelling = asciiUpper(current().value);
    const auto format = std::find_if(std::begin(formats), std::end(formats), [&](Format candidate) {
      return (current().kind == TokenKind::Word || current().kind == TokenKind::String) &&
             spelling == mySqlExplainFormatName(candidate);
    });
    if (format == std::end(formats))
      fail("MySQL EXPLAIN FORMAT requires TRADITIONAL, JSON, or TREE");
    if (*format == Format::Tree && !context_.options.mySqlAtLeast(8, 0, 16))
      fail("MySQL EXPLAIN FORMAT TREE requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
    if (command.analyze && *format == Format::Traditional)
      fail("MySQL EXPLAIN ANALYZE does not allow TRADITIONAL output", DiagnosticCode::InvalidQueryShape);
    if (command.analyze && *format == Format::Json && !context_.options.mySqlAtLeast(8, 3))
      fail("MySQL EXPLAIN ANALYZE FORMAT JSON requires MySQL 8.3 or later and JSON format version 2",
           DiagnosticCode::UnsupportedVersion);
    command.format = *format;
    take();
  }
  if (at("INTO")) {
    if (command.analyze) fail("EXPLAIN ANALYZE does not accept INTO");
    if (!context_.options.mySqlAtLeast(8, 1))
      fail("MySQL EXPLAIN INTO requires MySQL 8.1 or later", DiagnosticCode::UnsupportedVersion);
    if (command.format != Format::Json)
      fail("EXPLAIN INTO requires an explicit FORMAT=JSON", DiagnosticCode::InvalidQueryShape);
    take();
    if (current().kind != TokenKind::Variable || current().value.rfind("@@", 0) == 0)
      fail("EXPLAIN INTO requires a MySQL user variable");
    command.intoVariable = take().value;
  }
  if (at("FOR")) {
    take();
    if (at("SCHEMA") || at("DATABASE")) {
      if (!context_.options.mySqlAtLeast(8, 2))
        fail("MySQL EXPLAIN FOR SCHEMA requires MySQL 8.2 or later", DiagnosticCode::UnsupportedVersion);
      take();
      if (completionNameAhead()) nameCompletionProbe_->mySqlExplainDatabase = true;
      const auto schema = namePart();
      command.schema = schema.text;
    } else if (context_.options.mySqlAtLeast(8, 2)) {
      if (command.analyze || command.intoVariable) offer({"SCHEMA", "DATABASE"});
      else offer({"SCHEMA", "DATABASE", "CONNECTION"});
    } else if (!command.analyze && !command.intoVariable) offer({"CONNECTION"});
    if (!command.schema) {
      if (command.analyze || command.intoVariable)
        fail("FOR CONNECTION cannot be combined with EXPLAIN ANALYZE or INTO", DiagnosticCode::InvalidQueryShape);
      expect("CONNECTION");
      command.connection = ddlUnsignedInteger();
    }
  }
  if (!command.connection) {
    offer({"SELECT", "TABLE", "VALUES", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"});
    if (completionNameAhead() && !command.schema) {
      auto &words = nameCompletionProbe_->keywords;
      if (command.analyze && !command.format) words.emplace_back("FORMAT");
      if (!command.analyze && !command.intoVariable) words.emplace_back("FOR CONNECTION");
      if (context_.options.mySqlAtLeast(8, 2)) words.emplace_back("FOR SCHEMA");
      if (!command.analyze && command.format == Format::Json && !command.intoVariable && context_.options.mySqlAtLeast(8, 1))
        words.emplace_back("INTO");
    }
    if (!queryAhead() && !at("WITH") && !at("INSERT") && !at("REPLACE") && !at("UPDATE") && !at("DELETE"))
      fail("expected a query or a supported write statement after MySQL EXPLAIN");
    auto explained = statement();
    if (explained.kind != StatementKind::Select && explained.kind != StatementKind::Insert &&
        explained.kind != StatementKind::Update && explained.kind != StatementKind::Delete)
      fail("expected a query or a supported write statement after MySQL EXPLAIN");
    result.source = storeQuery(std::move(explained));
  }
  command.origin.end = previous().range.end;
  return result;
}

ModelStatement MySQLParser::inspectionStatement() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
  ModelStatement s;
  s.kind = StatementKind::Inspect;
  s.inspection.emplace();
  auto &out = *s.inspection;
  auto pattern = [&] {
    if (current().kind != TokenKind::String)
      fail("inspection LIKE requires a string pattern");
    auto t = take();
    out.pattern = node(ExprKind::String, t.range, std::move(t.value), {}, {});
  };
  auto target = [&](NameCompletionKind kind = NameCompletionKind::Relation) {
    const auto raw = referencedName(kind);
    out.target = canon(raw);
    out.targetOrigin = raw.empty() ? SourceRange{} : SourceRange{raw.front().range.begin, raw.back().range.end};
    const bool olapRelation = isOlapExtension(context_.options.extension) &&
        (out.object == InspectionObject::Table || out.object == InspectionObject::View ||
         (isDorisGrammar(context_.options.extension) &&
          (out.object == InspectionObject::MaterializedView || out.object == InspectionObject::Procedure)));
    if (out.target.size() > (olapRelation ? 3u : 2u))
      fail(olapRelation ? "对象名称最多包含目录、数据库和对象名" :
                          "MySQL inspection names accept at most database.object");
  };
  auto rejectModifiers = [&] {
    if (out.full) fail("FULL is only accepted for SHOW TABLES, COLUMNS and PROCESSLIST");
    if (out.extended) fail("EXTENDED is only accepted for SHOW TABLES, COLUMNS and INDEX");
    if (out.scope != InspectionScope::Default)
      fail("GLOBAL / SESSION is only accepted for SHOW VARIABLES and STATUS");
  };
  auto mySqlUserOrRole = [&] {
    if (eat("CURRENT_USER")) {
      if (eat("(")) expect(")");
      return;
    }
    if (current().kind == TokenKind::String || current().kind == TokenKind::Word ||
        current().kind == TokenKind::Identifier) {
      take();
      if (current().kind == TokenKind::Variable && !current().value.empty() &&
          current().value.front() == '@' && current().value.size() > 1) {
        take();
      } else if (eat("@")) {
        if (current().kind == TokenKind::String || current().kind == TokenKind::Identifier) {
          take();
        } else {
          const auto isHostSegment = [&](const Token &tok) {
            return tok.kind == TokenKind::Word || tok.kind == TokenKind::Number ||
                   (tok.kind == TokenKind::Symbol && tok.value == "%");
          };
          if (!isHostSegment(current()))
            fail("expected host name after '@' in MySQL user specification");
          take();
          while (current().range.begin == previous().range.end) {
            if (current().kind == TokenKind::Number && !current().value.empty() &&
                current().value.front() == '.') {
              take();
            } else if (at(".") || at("-")) {
              take();
              if (current().range.begin != previous().range.end || !isHostSegment(current()))
                fail("expected host name after '@' in MySQL user specification");
              take();
            } else {
              break;
            }
          }
        }
      }
      return;
    }
    fail("expected a MySQL user or role name");
  };
  if (eat("DESCRIBE") || eat("DESC") || eat("EXPLAIN")) {
    if (at("SELECT") || at("INSERT") || at("REPLACE") || at("UPDATE") ||
        at("DELETE") || at("WITH") || at("FORMAT") || at("ANALYZE") ||
        at("FOR") || at("TABLE") || at("VALUES") || at("(")) {
      if (dialectParserTraits(context_.dialect).hasMariaDbParserRules) {
        out.kind = InspectionKind::Tables;
        int depth = 0;
        while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
          if (at("(")) ++depth;
          else if (at(")") && depth > 0) --depth;
          take();
        }
        return s;
      }
      fail("EXPLAIN query-plan form is not implemented in the local parser",
           DiagnosticCode::UnsupportedSyntax);
    }
    out.kind = InspectionKind::Describe;
    target();
    if (isOlapExtension(context_.options.extension)) {
      // ALL selects the base and rollup indexes. It never names a column.
      if (eat("ALL")) {
        out.describeAll = true;
        context_.ddlOptionKeywords.push_back(previous().range);
      }
      return s;
    }
    noteTableColumn(out.target);
    if (current().kind == TokenKind::String)
      pattern();
    else if (nameToken())
      out.column = canon(namePart());
    return s;
  }
  expect("SHOW");
  const bool star = context_.options.extension == SqlExtension::StarRocks;
  const bool doris = isDorisGrammar(context_.options.extension);
  if (doris && at("CREATE") && (at("FUNCTION", 1) ||
      ((at("GLOBAL", 1) || at("LOCAL", 1) || at("SESSION", 1)) && at("FUNCTION", 2)))) {
    expect("CREATE");
    out.kind = InspectionKind::CreateDefinition;
    out.object = InspectionObject::Function;
    auto signature = std::make_shared<BasicDorisFunctionSignature<std::vector<std::string>>>();
    if (eat("GLOBAL")) signature->scope = DorisFunctionScope::Global;
    else if (eat("SESSION")) signature->scope = DorisFunctionScope::Session;
    else if (eat("LOCAL")) signature->scope = DorisFunctionScope::Local;
    if (signature->scope != DorisFunctionScope::Default)
      context_.ddlOptionKeywords.push_back(previous().range);
    expect("FUNCTION");
    target(NameCompletionKind::FunctionObject);
    signature->origin.begin = current().range.begin;
    expect("(");
    if (!at(")")) {
      do {
        if (completionNameAhead()) nameCompletionProbe_->typeName = true;
        if (at(".")) fail("当前不支持可变参数函数签名", DiagnosticCode::UnsupportedSyntax);
        auto parameter = typeSpec();
        // The dialect frontend checks each scalar leaf of nested collections.
        if (!parameter.structured && !parameter.arrayDimensions) {
          const auto token = asciiUpper(parameter.name.front());
          if (parameter.name.size() != 1 || parameter.isQuoted(0) ||
              !detail::dorisSignatureType(token))
            fail("不支持此 Doris 函数参数类型", DiagnosticCode::UnsupportedSyntax);
          if (!detail::validDorisSignatureType(token, parameter))
            fail("函数参数类型的长度、精度或修饰符不正确", DiagnosticCode::InvalidQueryShape);
        }
        signature->arguments.push_back(std::move(parameter));
      } while (eat(","));
    }
    expect(")");
    signature->origin.end = previous().range.end;
    if (eat("FROM") || eat("IN")) {
      const auto rawOwner = referencedName(NameCompletionKind::Database);
      signature->owner = canon(rawOwner);
      if (signature->owner.size() > 2) fail("函数所属数据库最多包含目录名和库名");
      if (out.target.size() == 2 &&
          out.target.front() != signature->owner.back())
        fail("函数名和所属数据库的限定名不一致", DiagnosticCode::InvalidQueryShape);
    }
    out.dorisFunction = std::move(signature);
    return s;
  }
  // BRIEF qualifies the generated table definition, never the usual SHOW
  // table listing. Keep it separate from the MySQL FULL/EXTENDED flags.
  if (doris && eat("BRIEF")) {
    out.dorisBrief = previous().range;
    context_.ddlOptionKeywords.push_back(*out.dorisBrief);
    expect("CREATE");
    expect("TABLE");
    out.kind = InspectionKind::CreateDefinition;
    target(NameCompletionKind::Table);
    return s;
  }
  if (doris && eat("CATALOG")) {
    context_.ddlOptionKeywords.push_back(previous().range);
    out.kind = InspectionKind::DorisCatalog;
    out.object = InspectionObject::Catalog;
    const auto rawCatalog = namePart();
    out.target.push_back(canon(rawCatalog));
    out.targetOrigin = rawCatalog.range;
    return s;
  }
  if (doris && at("INVERTED")) {
    context_.ddlOptionKeywords.push_back(take().range);
    expect("INDEX");
    context_.ddlOptionKeywords.push_back(previous().range);
    for (const auto &policy : detail::dorisIndexPolicies) {
      if (!at(policy.keyword)) continue;
      if (!detail::dorisPolicyAvailable(context_.options, policy.listing))
        fail("当前 Doris 版本不支持此倒排索引分析组件", DiagnosticCode::UnsupportedVersion);
      out.kind = policy.listing;
      context_.ddlOptionKeywords.push_back(take().range);
      return s;
    }
    fail("需要 ANALYZER、TOKENIZER、TOKEN_FILTER、CHAR_FILTER 或 NORMALIZER");
  }
  if (doris && at("BUILD")) {
    out.kind = InspectionKind::DorisIndexBuildJobs;
    context_.ddlOptionKeywords.push_back(take().range);
    expect("INDEX");
    context_.ddlOptionKeywords.push_back(previous().range);
    if (eat("FROM") || eat("IN")) {
      auto owner = referencedName(NameCompletionKind::Database);
      if (owner.size() != 1) fail("SHOW BUILD INDEX 只接受当前目录下的数据库名");
      out.database = canon(owner.front());
    }
    if (eat("WHERE")) s.where = expression();
    orderBy(s);
    limitOffset(s, true, false);
    return s;
  }
  if ((star || doris) && (at("PARTITIONS") || (at("TEMPORARY") && at("PARTITIONS", 1)))) {
    out.kind = eat("TEMPORARY") ? InspectionKind::OlapTemporaryPartitions : InspectionKind::OlapPartitions;
    context_.ddlOptionKeywords.push_back(take().range);
    expect("FROM");
    target();
    if (eat("WHERE")) s.where = expression();
    orderBy(s);
    limitOffset(s, true, false);
    return s;
  }
  if ((star || doris) &&
      (at("CATALOGS") || at("DATABASES") || at("SCHEMAS") || at("TABLES") || (at("FULL") && at("TABLES", 1)) ||
       (at("ALTER") && at("TABLE", 1)) ||
       (star && at("TABLE") && at("STATUS", 1)))) {
    out.full = eat("FULL");
    if (eat("ALTER")) {
      expect("TABLE");
      if (eat("COLUMN")) out.kind = InspectionKind::OlapColumnJobs;
      else if (eat("ROLLUP")) out.kind = InspectionKind::OlapRollupJobs;
      else if (star && eat("OPTIMIZE")) out.kind = InspectionKind::StarRocksOptimizeJobs;
      else if (doris && eat("MATERIALIZED")) {
        expect("VIEW");
        out.kind = InspectionKind::DorisMaterializedViewJobs;
      } else fail(star ? "SHOW ALTER TABLE 需要 COLUMN、ROLLUP 或 OPTIMIZE" :
                         "SHOW ALTER TABLE 需要 COLUMN、ROLLUP 或 MATERIALIZED VIEW");
      context_.ddlOptionKeywords.push_back(previous().range);
    } else if (eat("CATALOGS")) {
      out.kind = InspectionKind::Catalogs;
      context_.ddlOptionKeywords.push_back(previous().range);
    } else if (eat("DATABASES") || eat("SCHEMAS")) out.kind = InspectionKind::Databases;
    else if (eat("TABLES")) out.kind = InspectionKind::Tables;
    else {
      expect("TABLE");
      expect("STATUS");
      out.kind = InspectionKind::TableStatus;
    }
    if (out.kind != InspectionKind::Catalogs &&
        (eat("FROM") || ((star || out.kind != InspectionKind::Databases) && eat("IN")))) {
      auto owner = referencedName(NameCompletionKind::Database);
      if (out.kind == InspectionKind::Databases) {
        if (owner.size() != 1) fail("SHOW DATABASES FROM 需要一个目录名");
        out.target = canon(owner);
        out.targetOrigin = {owner.front().range.begin, owner.back().range.end};
      } else if (owner.size() == 1) out.database = canon(owner.front());
      else if (owner.size() == 2) {
        out.target = canon(owner);
        out.targetOrigin = {owner.front().range.begin, owner.back().range.end};
      } else fail("需要数据库名或目录名.数据库名");
    }
    if (!olapTableJobs(out.kind) && eat("LIKE")) pattern();
    if ((star || !out.pattern) && eat("WHERE")) s.where = expression();
    if (star || olapTableJobs(out.kind)) {
      orderBy(s);
      limitOffset(s, true, false);
    }
    return s;
  }
  if (dialectPrinterTraits(context_.dialect).isMySqlOrMariaDbEngine &&
      (at("COUNT") || at("WARNINGS") || at("ERRORS"))) {
    auto &diagnostics = out.diagnosticOptions.emplace();
    if (eat("COUNT")) {
      expect("(");
      expect("*");
      expect(")");
      diagnostics.countOnly = true;
    }
    if (eat("WARNINGS")) out.kind = InspectionKind::Warnings;
    else {
      expect("ERRORS");
      out.kind = InspectionKind::Errors;
    }
    if (eat("LIMIT")) {
      if (diagnostics.countOnly) fail("SHOW COUNT(*) diagnostics do not allow LIMIT");
      diagnostics.count = ddlUnsignedInteger();
      if (eat(",")) {
        diagnostics.offset = diagnostics.count;
        diagnostics.count = ddlUnsignedInteger();
      } else if (eat("OFFSET")) diagnostics.offset = ddlUnsignedInteger();
    }
    return s;
  }
  if ((star || doris) && at("EXTENDED"))
    fail("当前方言不支持 SHOW EXTENDED", DiagnosticCode::UnsupportedSyntax);
  out.extended = eat("EXTENDED");
  out.full = eat("FULL");
  if (eat("GLOBAL")) out.scope = InspectionScope::Global;
  else if (eat("SESSION")) out.scope = InspectionScope::Session;
  bool filter = false, like = true, database = false;
  if (eat("DATABASES") || eat("SCHEMAS")) {
    out.kind = InspectionKind::Databases; filter = true;
  } else if (eat("TABLES")) {
    out.kind = InspectionKind::Tables; filter = database = true;
  } else if (eat("COLUMNS") || eat("FIELDS")) {
    out.kind = InspectionKind::Columns; filter = database = true;
    if (!eat("FROM") && !eat("IN")) fail("expected FROM or IN before table name");
    target();
  } else if (eat("INDEX") || eat("INDEXES") || eat("KEYS") ||
             (isOlapExtension(context_.options.extension) && eat("KEY"))) {
    out.kind = InspectionKind::Indexes;
    filter = !detail::dorisIndexListingNoFilter(context_.options);
    database = true;
    like = false;
    if (!eat("FROM") && !eat("IN")) fail("expected FROM or IN before table name");
    target();
  } else if (eat("TABLE")) {
    if (dialectPrinterTraits(context_.dialect).isMariaDbEngine && eat("TYPES")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      return s;
    }
    expect("STATUS"); out.kind = InspectionKind::TableStatus; filter = database = true;
  } else if (eat("VARIABLES")) {
    out.kind = InspectionKind::Variables; filter = true;
  } else if (eat("STATUS")) {
    out.kind = InspectionKind::Status; filter = true;
  } else if (eat("PROCESSLIST")) {
    out.kind = InspectionKind::ProcessList;
  } else if (dialectPrinterTraits(DialectProfile{context_.dialect, context_.options.extension}).isExactMySqlProfile &&
             (at("REPLICA") || at("REPLICAS") || at("SLAVE") || at("MASTER") || at("BINARY"))) {
    const auto start = current().range.begin;
    out.legacyReplicationTerminology = at("SLAVE") || at("MASTER");
    if (eat("REPLICAS")) out.kind = InspectionKind::Replicas;
    else if (eat("REPLICA")) {
      expect("STATUS");
      out.kind = InspectionKind::ReplicaStatus;
    } else if (eat("SLAVE")) {
      if (eat("STATUS")) out.kind = InspectionKind::ReplicaStatus;
      else {
        expect("HOSTS");
        out.kind = InspectionKind::Replicas;
      }
    } else if (eat("MASTER")) {
      if (eat("STATUS")) out.kind = InspectionKind::BinaryLogStatus;
      else {
        expect("LOGS");
        out.kind = InspectionKind::BinaryLogs;
      }
    } else {
      expect("BINARY");
      if (eat("LOGS")) out.kind = InspectionKind::BinaryLogs;
      else {
        expect("LOG");
        expect("STATUS");
        out.kind = InspectionKind::BinaryLogStatus;
      }
    }
    const auto versionError = [&](const char *message) {
      if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::UnsupportedVersion, {start, previous().range.end}, message});
    };
    if (out.legacyReplicationTerminology && context_.options.mySqlVersion && context_.options.mySqlAtLeast(8, 4))
      versionError("MySQL 8.4 removed the legacy replication SHOW spelling");
    else if (!out.legacyReplicationTerminology) {
      if ((out.kind == InspectionKind::ReplicaStatus || out.kind == InspectionKind::Replicas) && !context_.options.mySqlAtLeast(8, 0, 22))
        versionError("SHOW REPLICA STATUS and SHOW REPLICAS require MySQL 8.0.22 or later");
      else if (out.kind == InspectionKind::BinaryLogStatus && !context_.options.mySqlAtLeast(8, 2))
        versionError("SHOW BINARY LOG STATUS requires MySQL 8.2 or later");
    }
    if (eat("FOR")) {
      if (out.kind != InspectionKind::ReplicaStatus) fail("FOR CHANNEL is only available for replica status");
      expect("CHANNEL");
      if (current().kind != TokenKind::String) fail("expected a quoted MySQL replication channel");
      out.replicationChannel = take().value;
    }
  } else if (eat("CREATE")) {
    out.kind = InspectionKind::CreateDefinition;
    if (eat("TABLE")) out.object = InspectionObject::Table;
    else if (eat("VIEW")) out.object = InspectionObject::View;
    else if (isOlapExtension(context_.options.extension) && eat("MATERIALIZED")) {
      expect("VIEW");
      out.object = InspectionObject::MaterializedView;
    }
    else if (isOlapExtension(context_.options.extension) && eat("CATALOG")) {
      context_.ddlOptionKeywords.push_back(previous().range);
      out.object = InspectionObject::Catalog;
    }
    else if (eat("DATABASE") || eat("SCHEMA")) out.object = InspectionObject::Database;
    else if (eat("FUNCTION")) out.object = InspectionObject::Function;
    else if (eat("PROCEDURE")) out.object = InspectionObject::Procedure;
    else if (eat("TRIGGER")) out.object = InspectionObject::Trigger;
    else if (eat("EVENT")) out.object = InspectionObject::Event;
    else if (dialectPrinterTraits(context_.dialect).isMariaDbEngine && eat("SEQUENCE")) {
      if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
        fail("SHOW CREATE SEQUENCE requires MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
      out.object = InspectionObject::Sequence;
    }
    else if (dialectPrinterTraits(context_.dialect).isMariaDbEngine && eat("PACKAGE")) {
      eat("BODY");
      out.object = InspectionObject::Procedure;
    }
    else if (dmlGrammar().mysql && !star && !doris && eat("USER")) {
      out.object = InspectionObject::Table;
      mySqlUserOrRole();
      return s;
    }
    else fail("this SHOW CREATE object is not implemented", DiagnosticCode::UnsupportedSyntax);
    if (out.object == InspectionObject::Database && !star && !doris && eat("IF")) {
      expect("NOT"); expect("EXISTS"); out.ifNotExists = true;
    }
    if (dialectPrinterTraits(context_.dialect).isTiDbEngine &&
        (out.object == InspectionObject::Function || out.object == InspectionObject::Procedure ||
         out.object == InspectionObject::Trigger || out.object == InspectionObject::Event))
      fail("TiDB has no such stored object type", DiagnosticCode::UnsupportedSyntax);
    const auto kind = out.object == InspectionObject::View ? NameCompletionKind::View
        : out.object == InspectionObject::MaterializedView ? NameCompletionKind::MaterializedView
        : out.object == InspectionObject::Function ? NameCompletionKind::FunctionObject
        : out.object == InspectionObject::Procedure ? NameCompletionKind::ProcedureObject
        : out.object == InspectionObject::Sequence ? NameCompletionKind::Sequence
        : out.object == InspectionObject::Table ? NameCompletionKind::Relation
        : NameCompletionKind::None;
    if (out.object == InspectionObject::Catalog && star && current().kind == TokenKind::String) {
      const auto literal = take();
      if (literal.value.find_first_not_of(" \t\n\r\f\v") == std::string::npos ||
          literal.value.find('\0') != std::string::npos) fail("目录名称无效");
      out.target.push_back(canonicalIdentifier(context_.dialect, literal.value, true));
      out.targetOrigin = literal.range;
      out.catalogLiteral = true;
    } else {
      if (isOlapExtension(context_.options.extension) &&
          (out.object == InspectionObject::Database || out.object == InspectionObject::Catalog) && at("IF"))
        fail("SHOW CREATE 需要对象名");
      target((star || doris) && out.object == InspectionObject::Database ? NameCompletionKind::Database : kind);
    }
    if (doris && out.object == InspectionObject::MaterializedView && at("ON")) {
      // A synchronous rollup belongs to one base table. A standalone
      // asynchronous MV, in contrast, is itself a qualified relation.
      if (out.target.size() != 1) fail("同步物化视图名不能带库名，请在 ON 后限定基表");
      context_.ddlOptionKeywords.push_back(take().range);
      out.dorisBaseTable = canon(referencedName(NameCompletionKind::Table));
      if (out.dorisBaseTable.size() > 3) fail("基表名最多包含目录、数据库和表名");
    }
    if (out.object == InspectionObject::Catalog && out.target.size() != 1)
      fail("SHOW CREATE CATALOG 需要一个目录名");
    if (out.object == InspectionObject::Database && out.target.size() != 1 && !doris)
      fail("SHOW CREATE DATABASE requires one database name");
  } else if (dmlGrammar().mysql && !star && !doris && current().kind == TokenKind::Word) {
    const auto showWord = asciiUpper(current().value);
    if (eat("ENGINE")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
        fail("expected storage engine name after SHOW ENGINE");
      const auto rawEngine = namePart(true);
      out.target.push_back(canon(rawEngine));
      out.targetOrigin = rawEngine.range;
      if (!eat("STATUS") && !eat("MUTEX") && !eat("LOGS"))
        fail("expected STATUS, MUTEX, or LOGS after SHOW ENGINE name");
      return s;
    }
    if (eat("ENGINES") || (eat("STORAGE") && (expect("ENGINES"), true))) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      return s;
    }
    if (eat("OPEN")) {
      rejectModifiers();
      expect("TABLES");
      out.kind = InspectionKind::SessionProperties;
      filter = database = true;
    } else if (eat("TRIGGERS") || eat("EVENTS")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      filter = database = true;
    } else if (eat("CHARSET") || (eat("CHARACTER") && (expect("SET"), true)) || eat("COLLATION")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      filter = true;
    } else if (eat("FUNCTION") || eat("PROCEDURE")) {
      const bool isFunc = showWord == "FUNCTION";
      rejectModifiers();
      out.kind = InspectionKind::Functions;
      if (eat("CODE")) {
        out.object = isFunc ? InspectionObject::Function : InspectionObject::Procedure;
        target(isFunc ? NameCompletionKind::FunctionObject : NameCompletionKind::ProcedureObject);
      } else {
        expect("STATUS");
        filter = true;
      }
    } else if (eat("PLUGINS")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      if (dialectPrinterTraits(context_.dialect).isMariaDbEngine && eat("SONAME")) {
        if (current().kind == TokenKind::String) {
          take();
          return s;
        }
        filter = true;
      } else {
        return s;
      }
    } else if (eat("PRIVILEGES") || eat("PROFILES")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      return s;
    } else if (eat("PROFILE")) {
      rejectModifiers();
      out.kind = InspectionKind::SessionProperties;
      auto isProfileType = [&]() -> bool {
        if (eat("ALL") || eat("CPU") || eat("IPC") || eat("MEMORY") || eat("SOURCE") || eat("SWAPS"))
          return true;
        if (eat("BLOCK")) { expect("IO"); return true; }
        if (eat("CONTEXT")) { expect("SWITCHES"); return true; }
        if (eat("PAGE")) { expect("FAULTS"); return true; }
        return false;
      };
      if (isProfileType()) {
        while (eat(",")) {
          if (!isProfileType()) fail("expected a valid MySQL SHOW PROFILE type");
        }
      } else if (current().kind != TokenKind::End && !at(";") && !at("FOR") && !at("LIMIT")) {
        fail("expected a valid MySQL SHOW PROFILE type");
      }
      if (eat("FOR")) {
        expect("QUERY");
        (void)ddlUnsignedInteger();
      }
      if (eat("LIMIT")) {
        (void)ddlUnsignedInteger();
        if (eat(",") || eat("OFFSET")) (void)ddlUnsignedInteger();
      }
      return s;
    } else if (at("BINLOG") || at("RELAYLOG")) {
      rejectModifiers();
      const bool relay = eat("RELAYLOG");
      if (!relay) take();
      if (!relay && dialectPrinterTraits(context_.dialect).isMariaDbEngine && eat("STATUS")) {
        out.kind = InspectionKind::SessionProperties;
        return s;
      }
      bool mariaConnectionName = false;
      if (relay && dialectPrinterTraits(context_.dialect).isMariaDbEngine && current().kind == TokenKind::String) {
        take();
        mariaConnectionName = true;
      }
      expect("EVENTS");
      out.kind = InspectionKind::SessionProperties;
      if (eat("IN")) {
        if (current().kind != TokenKind::String)
          fail("SHOW BINLOG/RELAYLOG EVENTS IN requires a string log file name");
        take();
      }
      if (eat("FROM")) (void)ddlUnsignedInteger();
      if (eat("LIMIT")) {
        (void)ddlUnsignedInteger();
        if (eat(",") || eat("OFFSET")) (void)ddlUnsignedInteger();
      }
      if (relay && !mariaConnectionName && eat("FOR")) {
        expect("CHANNEL");
        if (current().kind != TokenKind::String)
          fail("SHOW RELAYLOG EVENTS FOR CHANNEL requires a string channel name");
        take();
      }
      return s;
    } else if (eat("GRANTS")) {
      rejectModifiers();
      out.kind = InspectionKind::Grants;
      if (eat("FOR")) {
        mySqlUserOrRole();
        if (eat("USING")) {
          do { mySqlUserOrRole(); } while (eat(","));
        }
      }
      return s;
    } else {
      static const std::unordered_set<std::string> kLegacyShows = {
          "AUTHORS", "CONTRIBUTORS", "CLIENT_STATISTICS", "INDEX_STATISTICS",
          "TABLE_STATISTICS", "USER_STATISTICS", "WSREP_STATUS", "WSREP_MEMBERSHIP",
          "LOCALES", "EXPLAIN", "PACKAGE", "PACKAGES", "ALL", "INNODB", "MUTEX",
          "QUERY_RESPONSE_TIME", "PARSE_TREE"};
      const bool mariaRepl = dialectPrinterTraits(context_.dialect).isMariaDbEngine &&
          (showWord == "SLAVE" || showWord == "SLAVES" || showWord == "REPLICA" ||
           showWord == "REPLICAS" || showWord == "MASTER" || showWord == "BINARY");
      if (!kLegacyShows.count(showWord) && !mariaRepl)
        fail("this SHOW form is not implemented in the local parser", DiagnosticCode::UnsupportedSyntax);
      out.kind = InspectionKind::Tables;
      int depth = 0;
      while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
        if (at("(")) ++depth;
        else if (at(")") && depth > 0) --depth;
        take();
      }
      return s;
    }
  } else {
    fail("this SHOW form is not implemented in the local parser",
         DiagnosticCode::UnsupportedSyntax);
  }
  if (out.full && out.kind != InspectionKind::Tables && out.kind != InspectionKind::Columns &&
      out.kind != InspectionKind::ProcessList)
    fail("FULL is only accepted for SHOW TABLES, COLUMNS and PROCESSLIST");
  if (out.extended && out.kind != InspectionKind::Tables && out.kind != InspectionKind::Columns &&
      out.kind != InspectionKind::Indexes)
    fail("EXTENDED is only accepted for SHOW TABLES, COLUMNS and INDEX");
  if (out.scope != InspectionScope::Default && out.kind != InspectionKind::Variables &&
      out.kind != InspectionKind::Status)
    fail("GLOBAL / SESSION is only accepted for SHOW VARIABLES and STATUS");
  if (database && (eat("FROM") || eat("IN"))) {
    if ((star || doris) && (out.kind == InspectionKind::Columns || out.kind == InspectionKind::Indexes)) {
      auto owner = referencedName(NameCompletionKind::Database);
      if (owner.size() > 2) fail("需要数据库名或目录名.数据库名");
      if (owner.size() == 2) out.catalog = canon(owner.front());
      out.database = canon(owner.back());
    } else out.database = canon(namePart());
  }
  // These are alternative spellings for the same database qualifier. Reject
  // contradictory qualifiers rather than silently choosing one.
  if (out.database && out.target.size() == 3)
    fail("已指定完整对象名，不能再次指定数据库");
  if (out.database && out.target.size() == 2 &&
      *out.database != out.target[0])
    fail("conflicting database qualifiers in SHOW statement");
  if (filter && like && eat("LIKE")) pattern();
  const bool starRelation = star && (out.kind == InspectionKind::Columns || out.kind == InspectionKind::Indexes);
  if (filter && (!out.pattern || starRelation) && eat("WHERE")) s.where = expression();
  if (starRelation) {
    orderBy(s);
    limitOffset(s, true, false);
  }
  return s;
}

TableDefinition inspectionOutput(const ModelInspection &inspection,
                                 const NameResolutionContext &context,
                                 const LanguageOptions &options) {
  TableDefinition output;
  output.name = "__inspection_output";
  auto add = [&](std::string name, ValueType type = ValueType::String) {
    output.columns.push_back({std::move(name), type});
  };
  if (options.extension == SqlExtension::DuckDb) {
    if (inspection.kind == InspectionKind::DuckDbSummarize) {
      add("column_name"); add("column_type"); add("min"); add("max");
      add("approx_unique", ValueType::Integer);
      for (auto field : {"avg", "std", "q25", "q50", "q75"}) add(field);
      add("count", ValueType::Integer);
      add("null_percentage", ValueType::Decimal);
    } else if (inspection.kind == InspectionKind::Describe) {
      for (auto field : {"column_name", "column_type", "null", "key", "default", "extra"}) add(field);
    } else {
      output.complete = output.arityKnown = false;
    }
    return output;
  }
  if (dialectPrinterTraits(context.dialect).isTrinoEngine) {
    switch (inspection.kind) {
    case InspectionKind::Catalogs: add("Catalog"); break;
    case InspectionKind::Schemas: add("Schema"); break;
    case InspectionKind::Tables: add("Table"); break;
    case InspectionKind::Columns:
    case InspectionKind::Describe:
      add("Column"); add("Type"); add("Extra"); add("Comment");
      break;
    case InspectionKind::CreateDefinition:
      switch (inspection.object) {
      case InspectionObject::Table: add("Create Table"); break;
      case InspectionObject::Schema: add("Create Schema"); break;
      case InspectionObject::View: add("Create View"); break;
      case InspectionObject::MaterializedView: add("Create Materialized View"); break;
      case InspectionObject::Function: add("Create Function"); break;
      default: output.complete = output.arityKnown = false; break;
      }
      break;
    case InspectionKind::Functions:
      add("Function"); add("Return Type"); add("Argument Types"); add("Function Type");
      add("Deterministic", ValueType::Boolean); add("Description");
      break;
    case InspectionKind::SessionProperties:
      add("Name"); add("Value"); add("Default"); add("Type"); add("Description");
      break;
    case InspectionKind::TableStatistics:
      add("column_name");
      for (auto metric : {"data_size", "distinct_values_count", "nulls_fraction", "row_count"})
        add(metric, ValueType::Decimal);
      add("low_value"); add("high_value");
      break;
    case InspectionKind::Roles:
    case InspectionKind::CurrentRoles: add("Role"); break;
    case InspectionKind::RoleGrants: add("Role Grants"); break;
    case InspectionKind::Grants:
      for (auto column : {"Grantor", "Grantor Type", "Grantee", "Grantee Type", "Catalog", "Schema", "Table",
                          "Privilege", "Grantable", "With Hierarchy"}) add(column);
      break;
    default:
      output.complete = output.arityKnown = false;
    }
    return output;
  }
  if (dialectPrinterTraits(context.dialect).isCnosDbEngine) {
    switch (inspection.kind) {
    case InspectionKind::Tables: add("table_name"); break;
    case InspectionKind::Databases: add("database_name"); break;
    case InspectionKind::CnosDbQueries:
      add("query_id");
      for (auto name : {"query_type", "query_text", "user_name", "tenant_name", "database_name", "state"}) add(name);
      add("duration", ValueType::Decimal);
      break;
    case InspectionKind::Describe:
      if (inspection.object == InspectionObject::Database) {
        add("ttl"); add("shard", ValueType::Integer); add("vnode_duration");
        add("replica", ValueType::Integer); add("precision"); add("max_memcache_size");
        add("memcache_partitions", ValueType::Integer); add("wal_max_file_size");
        add("wal_sync", ValueType::Boolean); add("strict_write", ValueType::Boolean);
        add("max_cache_readers", ValueType::Integer);
      } else {
        add("column_name"); add("data_type"); add("column_type"); add("compression_codec");
      }
      break;
    default: output.complete = output.arityKnown = false; break;
    }
    return output;
  }
  if (isOlapExtension(options.extension) && inspection.kind == InspectionKind::Catalogs) {
    if (options.extension == SqlExtension::StarRocks) {
      add("Catalog"); add("Type"); add("Comment");
    } else {
      add("CatalogId", ValueType::Integer); add("CatalogName"); add("Type"); add("IsCurrent");
      add("CreateTime"); add("LastUpdateTime"); add("Comment");
      output.complete = output.arityKnown = false;
    }
    return output;
  }
  switch (inspection.kind) {
  case InspectionKind::StarRocksMaterializedViews:
    // The result grows as refresh metadata evolves. Bind known labels without
    // treating a missing label as an error against a newer server.
    for (const auto *column : {
             "id", "database_name", "name", "refresh_type", "is_active", "inactive_reason", "partition_type",
             "task_id", "task_name", "last_refresh_start_time", "last_refresh_finished_time",
             "last_refresh_duration", "last_refresh_state", "last_refresh_force_refresh",
             "last_refresh_start_partition", "last_refresh_end_partition", "last_refresh_base_refresh_partitions",
             "last_refresh_mv_refresh_partitions", "last_refresh_error_code", "last_refresh_error_message",
             "rows", "text", "extra_message", "query_rewrite_status", "creator", "last_refresh_process_time",
             "last_refresh_job_id", "last_refresh_time", "warehouse", "refresh_mode", "refresh_trigger",
             "refresh_policy", "resource_group", "query_rewrite_status_reason",
             "base_table_refresh_version_times", "last_freshness_confirmed_at"})
      add(column, ValueType::Unknown);
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::DorisCatalog:
    add("Key"); add("Value");
    break;
  case InspectionKind::OlapPartitions:
  case InspectionKind::OlapTemporaryPartitions:
    add("PartitionId", ValueType::Integer); add("PartitionName");
    for (const auto *column : {"VisibleVersion", "VisibleVersionTime", "State", "PartitionKey",
                               "Range", "DistributionKey", "Buckets", "ReplicationNum", "StorageMedium",
                               "CooldownTime", "LastConsistencyCheckTime", "DataSize", "IsInMemory", "RowCount"})
      add(column, ValueType::Unknown);
    // Keys differ between shared-data, shared-nothing and external tables.
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::DorisAnalyzers:
  case InspectionKind::DorisTokenizers:
  case InspectionKind::DorisTokenFilters:
  case InspectionKind::DorisCharFilters:
  case InspectionKind::DorisNormalizers:
    for (const auto *column : {"id", "name", "type", "properties"}) add(column);
    break;
  case InspectionKind::DorisIndexBuildJobs:
    // The build queue has a different result schema from schema changes
    // and rollups. In particular, the index description is not IndexName.
    add("JobId", ValueType::Integer);
    for (const auto *field : {"TableName", "PartitionName", "AlterInvertedIndexes", "CreateTime", "FinishTime"})
      add(field);
    add("TransactionId", ValueType::Integer);
    for (const auto *field : {"State", "Msg", "Progress"}) add(field);
    break;
  case InspectionKind::OlapColumnJobs:
  case InspectionKind::StarRocksOptimizeJobs:
    add("JobId", ValueType::Integer); add("TableName"); add("CreateTime"); add("FinishTime");
    if (inspection.kind == InspectionKind::StarRocksOptimizeJobs) add("Operation");
    else {
      add("IndexName"); add("IndexId", ValueType::Integer); add("OriginIndexId", ValueType::Integer);
      add("SchemaVersion");
    }
    for (const auto *column : {"TransactionId", "State", "Msg", "Progress", "Timeout"})
      add(column, ValueType::Unknown);
    // Additional output (e.g. Warehouse) depends on the deployment.
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::OlapRollupJobs:
  case InspectionKind::DorisMaterializedViewJobs:
  case InspectionKind::StarRocksMaterializedViewJobs:
    for (const auto *column : {"JobId", "TableName", "CreateTime",
                               isDorisGrammar(options.extension) ? "FinishTime" : "FinishedTime", "BaseIndexName",
                               "RollupIndexName", "RollupId", "TransactionId", "State", "Msg", "Progress", "Timeout"})
      add(column, ValueType::Unknown);
    // Older versions also accept FinishTime when filtering jobs.
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::Databases: add("Database"); break;
  case InspectionKind::Tables: {
    if (options.extension == SqlExtension::ManticoreSearch) {
      add("Table");
      add("Type");
      break;
    }
    const auto database = isOlapExtension(options.extension) && inspection.target.size() == 2
        ? inspection.target.back() : inspection.database.value_or(
            isOlapExtension(options.extension) && context.separateMySqlSchema ? context.schema : context.database);
    if (!database.empty()) output.columns.push_back({"Tables_in_" + database, ValueType::String});
    else output.complete = output.arityKnown = false; // Dynamic result label is unknown.
    if (inspection.full) add("Table_type");
    break;
  }
  case InspectionKind::Columns:
  case InspectionKind::Describe:
    if (inspection.describeAll) { add("IndexName"); add("IndexKeysType"); }
    add("Field"); add("Type");
    if (inspection.describeAll && isDorisGrammar(options.extension)) add("InternalType");
    if (inspection.full) add("Collation");
    add("Null"); add("Key"); add("Default"); add("Extra");
    if (inspection.full) { add("Privileges"); add("Comment"); }
    if (inspection.describeAll && isDorisGrammar(options.extension)) {
      add("Visible"); add("DefineExpr"); add("WhereClause");
      output.complete = output.arityKnown = false;
    }
    break;
  case InspectionKind::Indexes:
    add("Table"); add("Non_unique", ValueType::Integer); add("Key_name");
    add("Seq_in_index", ValueType::Integer); add("Column_name"); add("Collation");
    add("Cardinality", ValueType::Integer); add("Sub_part", ValueType::Integer);
    add("Packed"); add("Null"); add("Index_type"); add("Comment");
    if (isOlapExtension(options.extension)) {
      if (isDorisGrammar(options.extension)) add("Properties");
      output.complete = output.arityKnown = false;
    } else {
      add("Index_comment"); add("Visible"); add("Expression");
    }
    break;
  case InspectionKind::TableStatus:
    for (auto name : {"Name", "Engine", "Version", "Row_format", "Rows", "Avg_row_length",
                      "Data_length", "Max_data_length", "Index_length", "Data_free", "Auto_increment",
                      "Create_time", "Update_time", "Check_time", "Collation", "Checksum", "Create_options", "Comment"})
      add(name, ValueType::Unknown); // Version/product-dependent scalar types.
    break;
  case InspectionKind::Variables:
  case InspectionKind::ManticoreMeta:
  case InspectionKind::Status: add("Variable_name"); add("Value"); break;
  case InspectionKind::ManticoreVersion: add("Component"); add("Version"); break;
  case InspectionKind::Warnings:
  case InspectionKind::Errors:
    if (inspection.diagnosticOptions && inspection.diagnosticOptions->countOnly)
      add(inspection.kind == InspectionKind::Warnings ? "@@session.warning_count" : "@@session.error_count", ValueType::Integer);
    else {
      add("Level");
      add("Code", ValueType::Integer);
      add("Message");
    }
    break;
  case InspectionKind::ProcessList:
    for (auto name : {"Id", "User", "Host", "db", "Command", "Time", "State", "Info"}) add(name, ValueType::Unknown);
    break;
  case InspectionKind::OceanBaseRecycleBin:
    add("OBJECT_NAME"); add("ORIGINAL_NAME"); add("TYPE"); add("CREATETIME", ValueType::Unknown);
    break;
  case InspectionKind::TableGroups:
    add("Tablegroup_name"); add("Table_name"); add("Database_name"); add("Sharding");
    break;
  case InspectionKind::DdlStatus:
    add("SCHEMA_VER", ValueType::Integer); add("OWNER_ID"); add("OWNER_ADDRESS");
    add("RUNNING_JOBS"); add("SELF_ID"); add("QUERY");
    break;
  case InspectionKind::DdlJobs:
    for (auto name : {"JOB_ID", "SCHEMA_ID", "TABLE_ID", "ROW_COUNT"}) add(name, ValueType::Integer);
    for (auto name : {"DB_NAME", "TABLE_NAME", "JOB_TYPE", "SCHEMA_STATE", "STATE", "COMMENTS"}) add(name);
    for (auto name : {"CREATE_TIME", "START_TIME", "END_TIME"}) add(name, ValueType::Unknown);
    output.complete = false; // Job output gains columns across versions.
    break;
  case InspectionKind::ReplicaStatus:
    output.complete = output.arityKnown = false;
    break;
  case InspectionKind::Replicas:
    add("Server_id", ValueType::Integer); add("Host"); add("Port", ValueType::Integer);
    if (!inspection.legacyReplicationTerminology) {
      add("Source_id", ValueType::Integer); add("Replica_UUID");
    } else output.complete = output.arityKnown = false;
    break;
  case InspectionKind::BinaryLogStatus:
    add("File"); add("Position", ValueType::Integer); add("Binlog_Do_DB"); add("Binlog_Ignore_DB"); add("Executed_Gtid_Set");
    break;
  case InspectionKind::BinaryLogs:
    add("Log_name"); add("File_size", ValueType::Integer);
    if (options.mySqlVersion && options.mySqlAtLeast(8, 0, 14)) add("Encrypted");
    if (!options.mySqlVersion) output.complete = output.arityKnown = false;
    break;
  case InspectionKind::CreateDefinition:
    if (inspection.object == InspectionObject::Procedure && isDorisGrammar(options.extension)) {
      // Stored procedure metadata depends on the server's PL/SQL service.
      output.complete = output.arityKnown = false;
      break;
    }
    if (inspection.dorisFunction && isDorisGrammar(options.extension)) {
      add("Function Signature");
      add("Create Function");
      break;
    }
    if (inspection.object == InspectionObject::Catalog) {
      add("Catalog");
      add(isDorisGrammar(options.extension) ? "CreateCatalog" : "Create Catalog");
    } else if (isOlapExtension(options.extension) && inspection.object == InspectionObject::Database) {
      add("Database"); add("Create Database");
    } else if (isOlapExtension(options.extension) && inspection.object == InspectionObject::Table) {
      add("Table"); add("Create Table");
    } else if (isOlapExtension(options.extension) && inspection.object == InspectionObject::View) {
      add("View"); add("Create View");
      output.complete = output.arityKnown = false;
    } else if (inspection.object == InspectionObject::Sequence) {
      add("Table");
      add("Create Table");
    } else if (isDorisGrammar(options.extension) && !inspection.dorisBaseTable.empty()) {
      add("ViewName");
      add("CreateStmt");
    } else if (inspection.object == InspectionObject::MaterializedView) {
      add("Materialized View");
      add("Create Materialized View");
    }
    break;
  case InspectionKind::DuckDbSummarize:
  case InspectionKind::Catalogs: case InspectionKind::Schemas: case InspectionKind::Functions:
  case InspectionKind::SessionProperties: case InspectionKind::TableStatistics: case InspectionKind::Roles:
  case InspectionKind::CurrentRoles: case InspectionKind::RoleGrants: case InspectionKind::Grants:
  case InspectionKind::CnosDbQueries:
    output.complete = output.arityKnown = false;
    break;
  }
  return output;
}
} // namespace quesail::sql::compiler
