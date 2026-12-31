// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_columns.hpp"
#include "frontends/oracle_corpus_extensions.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_syntax.hpp"
#include "tidb_index.hpp"
#include <limits>
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
std::optional<BasicRoutineIdentity<std::string, std::vector<std::string>>> toModelRoutineId(Dialect d, const std::optional<BasicRoutineIdentity<NamePart, QualifiedName>> &sig) {
  if (!sig) return std::nullopt;
  BasicRoutineIdentity<std::string, std::vector<std::string>> out;
  for (const auto &a : sig->arguments) out.arguments.push_back({a.mode, a.name ? std::optional<std::string>(canonicalIdentifier(d, a.name->text, a.name->quoted)) : std::nullopt, a.type});
  return out;
}
} // namespace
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
    return canonicalIdentifier(context_.dialect, part.text, part.quoted);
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
    auto cp = makeCheckpoint();
    const bool mayHaveName = nameToken();
    noteType(argument.mode);
    argument.type = typeSpec();
    if (mayHaveName && !at(",") && !at(")") && !at("%")) {
      cp.restore();
      argument.name = namePart();
      if (argument.mode == RoutineIdentityMode::Implicit) argument.mode = mode();
      noteType(argument.mode);
      argument.type = typeSpec();
    } cp.commit();
    if (eat("%")) {
      const auto &anchor = argument.type.name;
      if (nameCompletionProbe_ && anchor.size() > 1 &&
          cursor_ >= 2 && tokens_[cursor_ - 2].range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        nameCompletionProbe_->routineIdentity.reset();
        for (auto owner = anchor.begin(); owner != anchor.end() - 1; ++owner)
          nameCompletionProbe_->columnTable.push_back(*owner);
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
void Parser::dropDdl(ModelDdl &d) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto g = ddlGrammar();
  if (isOlapExtension(context_.options.extension) && eat("MATERIALIZED")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"VIEW"};
    expect("VIEW");
    d.object = ObjectKind::MaterializedView;
    ifExists(d);
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::MaterializedView));
    if (d.name.size() > 2 || at(","))
      fail("DROP MATERIALIZED VIEW accepts a single [database.]view");
    if (context_.options.extension == SqlExtension::StarRocks) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"FORCE"};
      if (eat("FORCE")) {
        auto view = std::make_shared<OlapViewOptions<std::string>>();
        view->action = StarRocksViewAction::ForceDrop;
        view->actionOrigin = previous().range;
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
    QualifiedName firstName;
    do {
      syntaxNode();
      auto name = referencedName(ddlNameCompletionKind(d.object));
      if (name.size() > (g.postgres ? 3U : 2U))
        fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      if (firstName.empty()) firstName = name;
      d.names.push_back(canon(name));
      d.routineIdentities.push_back(g.postgres ? toModelRoutineId(context_.dialect, routineIdentity(name, d.object)) : std::nullopt);
      if (!g.postgres && !g.sqlserver && at(","))
        fail("this DROP statement accepts one routine");
    } while (eat(","));
    setDdlName(d, context_.dialect, firstName);
    if (g.postgres) {
      if (eat("CASCADE")) d.dropBehavior = DropBehavior::Cascade;
      else if (eat("RESTRICT")) d.dropBehavior = DropBehavior::Restrict;
    }
    return;
  }
  if (syn.isCorePostgres &&
      at("FOREIGN") && at("TABLE", 1)) {
    take();
    d.postgresForeignTable = std::make_shared<BasicPgForeignTable<std::string, std::vector<std::string>>>();
  }
  if (syn.supportsOpenGaussLargeSequence && at("LARGE") && at("SEQUENCE", 1)) {
    take();
    d.openGaussLargeSequence = true;
  }
  d.object = (g.mysql && eat("TABLES")) ? ObjectKind::Table : objectKind();
  if (dropDialectDdl(d)) return;
  if (syn.isNativePostgres &&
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
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::TypeObject));
    if (d.name.size() > 2) fail("DROP TYPE accepts at most one schema qualifier");
    if (at(",")) fail("SQL Server DROP TYPE accepts one target");
    d.names = {d.name};
    return;
  }
  if (syn.isTrino && d.object == ObjectKind::MaterializedView) {
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::MaterializedView));
    if (d.temporary || d.name.size() > 3)
      fail("Trino DROP MATERIALIZED VIEW requires a single catalog.schema.view name");
    if (at("CASCADE") || at("RESTRICT")) fail("Trino DROP MATERIALIZED VIEW has no drop behavior clause");
    d.names = {d.name};
    return;
  }
  if (syn.supportsPostgresDropDatabase && d.object == ObjectKind::Database) {
    postgresDropDatabase(d);
    return;
  }
  if ((g.sqlite &&
       (d.object == ObjectKind::Schema || d.object == ObjectKind::Database ||
        d.object == ObjectKind::Sequence)) ||
      (g.oracle && d.object == ObjectKind::Schema) ||
      (g.mysql && d.object == ObjectKind::Sequence &&
       !syn.isMariaDb && !syn.isOceanBase))
    fail("object kind is unavailable for DROP in this dialect");
  if (d.object == ObjectKind::TableGroup) { if (d.temporary) fail("DROP TEMPORARY requires TABLE"); setDdlName(d, context_.dialect, referencedName(NameCompletionKind::OceanBaseTableGroup)); if (d.name.size() != 1) fail("TABLEGROUP names are unqualified"); d.names = {d.name}; return; }
  if (g.oracle && context_.options.extension == SqlExtension::None && d.object == ObjectKind::Index) { setDdlName(d, context_.dialect, referencedName(NameCompletionKind::OracleIndexName)); d.names = {d.name}; oracleIndexDdl(d, OracleIndexOperation::Drop); return; }
  QualifiedName firstName;
  do {
    syntaxNode();
    const bool postgresSchema = syn.isCorePostgres && d.object == ObjectKind::Schema;
    const auto target = referencedName(postgresSchema ? NameCompletionKind::Schema : ddlNameCompletionKind(d.object));
    if (firstName.empty()) firstName = target;
    d.names.push_back(canon(target));
    if (postgresSchema && d.names.back().size() != 1) fail("PostgreSQL schema names are unqualified");
    if (d.postgresForeignTable && d.names.back().size() > 2)
      fail("a foreign table allows at most one schema qualifier");
    if ((g.oracle || g.sqlite) && at(","))
      fail("multiple DROP targets are unavailable in this dialect");
    if (d.postgresIndexConcurrently && at(","))
      fail("DROP INDEX CONCURRENTLY accepts one index", DiagnosticCode::InvalidQueryShape);
  } while (eat(","));
  setDdlName(d, context_.dialect, firstName);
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
      auto view = std::make_shared<ModelOracleView>();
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
  if (syn.isMariaDb && d.object == ObjectKind::Sequence) {
    if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
      fail("sequences require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
    for (const auto &name : d.names)
      if (name.size() > 2) fail("MariaDB sequence names accept at most one database qualifier");
  }
  if (d.temporary && d.object != ObjectKind::Table && !(syn.isMariaDb && d.object == ObjectKind::Sequence))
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
    setDdlIndexedTable(d, context_.dialect, referencedName(NameCompletionKind::Table));
    if (syn.isNativeMySql || syn.isMariaDb) {
      if (d.names.front().size() != 1 || (syn.isNativeMySql && d.ifExists) || d.indexedTable.size() > 2)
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
      if (!eat("CONSTRAINTS")) expect("CONSTRAINT");
      d.dropBehavior = DropBehavior::CascadeConstraints;
    } else
      d.dropBehavior = DropBehavior::Cascade;
  } else if (eat("RESTRICT"))
    d.dropBehavior = DropBehavior::Restrict;
  if (eat("PURGE")) {
    if ((!g.oracle && !lexerDialectTraits(context_.dialect).isSparkSql) || d.object != ObjectKind::Table)
      fail("PURGE is Oracle DROP TABLE-specific");
    d.purge = true;
  }
}
void Parser::truncateDdl(ModelDdl &d) {
  const auto g = ddlGrammar();
  if (g.sqlite) fail("SQLite has no TRUNCATE statement", DiagnosticCode::UnsupportedSyntax);
  if (g.sqlserver) expect("TABLE"); else eat("TABLE");
  d.object = ObjectKind::Table;
  QualifiedName firstName;
  do {
    syntaxNode();
    BasicTruncateTarget<std::vector<std::string>> target;
    if (eat("ONLY")) { if (!g.postgres) fail("ONLY is PostgreSQL-specific"); target.only = true; }
    const auto tName = referencedName(NameCompletionKind::Table);
    if (firstName.empty()) firstName = tName;
    target.name = canon(tName);
    if (eat("*")) { if (!g.postgres || target.only) fail("inheritance * requires a non-ONLY PostgreSQL target"); target.descendants = true; }
    d.names.push_back(target.name);
    d.truncateTargets.push_back(std::move(target));
    if (!g.postgres && at(",")) fail("multiple TRUNCATE targets are PostgreSQL-specific");
  } while (eat(","));
  d.truncateOnly = d.truncateTargets.front().only;
  d.truncateDescendants = d.truncateTargets.front().descendants;
  setDdlName(d, context_.dialect, firstName);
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
  if (dialectParserTraits(context_.dialect).hasMariaDbParserRules) { if (eat("NOWAIT")) {} else if (eat("WAIT") && current().kind == TokenKind::Number) { take(); } }
  if (g.oracle || context_.options.extension == SqlExtension::MariaDbOracle) {
    if (eat("REUSE")) {
      expect("STORAGE");
      d.reuseStorage = true;
    } else if (eat("DROP")) {
      expect("STORAGE");
      d.reuseStorage = false;
    }
  }
}
void Parser::renameDdl(ModelDdl &d) {
  const auto g = ddlGrammar();
  if (!g.mysql && !g.oracle)
    fail("this dialect uses ALTER ... RENAME or sp_rename",
         DiagnosticCode::UnsupportedSyntax);
  if (g.mysql && !eat("TABLES"))
    expect("TABLE");
  d.object = ObjectKind::Table;
  do {
    syntaxNode();
    auto oldName = referencedName(NameCompletionKind::Relation);
    expect("TO");
    auto newName = qualifiedName();
    if (d.renames.empty()) setDdlName(d, context_.dialect, oldName);
    d.renames.push_back({canon(oldName), canon(newName)});
    if (!g.mysql && at(","))
      fail("Oracle RENAME only accepts one object");
  } while (eat(","));
}
ModelStatement Parser::ddl() {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  syntaxNode();
  const auto grammar=ddlGrammar();
  if (syn.isNativeMySql &&
      (at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("TABLESPACE", 1) || (at("UNDO", 1) && at("TABLESPACE", 2))))
    return mySqlInnoDbTablespace();
  if (syn.isNativeSqlServer &&
      (at("CREATE") || at("ALTER") || at("DROP")) && at("PARTITION", 1))
    return sqlServerPartitionDdl();
  if(grammar.oracle) {
    if (at("ALTER") && (at("FUNCTION", 1) || at("PROCEDURE", 1) || at("PACKAGE", 1) ||
        (at("TRIGGER", 1) && (context_.options.extension == SqlExtension::None ||
                              context_.options.extension == SqlExtension::Dameng))))
      return oracleRoutineAlter();
    if(at("DROP") && at("PACKAGE",1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return packageStatement(); }
    if(at("CREATE")) {
      std::size_t next=1;
      if(at("OR",next) && at("REPLACE",next+1))next+=2;
      if(at("EDITIONABLE",next) || at("NONEDITIONABLE",next))++next;
      if(at("PACKAGE",next)) { CstSpanGuard pkgGuard(*this, at("BODY", next + 1) ? cst::SyntaxKind::PackageBody : cst::SyntaxKind::PackageSpec, current().range.begin); return packageStatement(); }
    }
  }
  if (syn.isPostgres) {
    if (at("DROP") && at("TRIGGER", 1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return triggerStatement(); }
    if (at("CREATE")) {
      std::size_t next = at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
      if (at("CONSTRAINT", next)) ++next;
      if (at("TRIGGER", next)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
    }
  }
  if(grammar.mysql) {
    if(at("DROP") && at("TRIGGER",1)) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, current().range.begin); return triggerStatement(); }
    if(at("CREATE") && at("TRIGGER",1)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
    if(at("CREATE") && at("DEFINER",1))for(std::size_t look=4;look<=9;++look)
      if(at("TRIGGER",look)) { CstSpanGuard trigGuard(*this, cst::SyntaxKind::TriggerClause, current().range.begin); return triggerStatement(); }
  }
  if (grammar.sqlite && ((at("DROP") && at("TRIGGER", 1)) ||
      (at("CREATE") && (at("TRIGGER", 1) ||
       ((at("TEMP", 1) || at("TEMPORARY", 1)) && at("TRIGGER", 2)))))) {
    CstSpanGuard trigGuard(*this, at("DROP") ? cst::SyntaxKind::DropClause : cst::SyntaxKind::TriggerClause, current().range.begin);
    return triggerStatement();
  }
  ModelStatement s;
  ModelDdl d;
  if (eat("CREATE")) { s.kind = StatementKind::Create; createDdl(s, d); }
  else if (eat("ALTER")) { CstSpanGuard alterGuard(*this, cst::SyntaxKind::AlterClause, previous().range.begin); s.kind = StatementKind::Alter; alterDdl(s, d); }
  else if (eat("DROP")) { CstSpanGuard dropGuard(*this, cst::SyntaxKind::DropClause, previous().range.begin); s.kind = StatementKind::Drop; dropDdl(d); }
  else if (eat("TRUNCATE")) { CstSpanGuard truncGuard(*this, cst::SyntaxKind::TruncateClause, previous().range.begin); s.kind = StatementKind::Truncate; truncateDdl(d); }
  else if (eat("RENAME")) { CstSpanGuard renameGuard(*this, cst::SyntaxKind::RenameStatement, previous().range.begin); s.kind = StatementKind::Rename; renameDdl(d); }
  else {
    CstSpanGuard commentGuard(*this, cst::SyntaxKind::CommentStatement, current().range.begin);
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
      d.commentColumn = canon(qualified.back()); d.parseOrigins.ensure().commentColumn = qualified.back().range;
      qualified.pop_back();
      if (completing) {
        nameCompletionProbe_->kind = NameCompletionKind::QualifiedRelationColumn;
        nameCompletionProbe_->columnTable = canon(qualified);
      }
      setDdlName(d, context_.dialect, qualified);
    } else if (ddlGrammar().postgres && (at("FUNCTION") || at("PROCEDURE") || at("ROUTINE"))) {
      d.object = *routineDdlObject();
      const auto rName = referencedName(ddlNameCompletionKind(d.object)); setDdlName(d, context_.dialect, rName);
      if (d.name.size() > 3) fail("routine name has too many qualifiers", DiagnosticCode::InvalidQueryShape);
      d.routineIdentities.push_back(toModelRoutineId(context_.dialect, routineIdentity(rName, d.object)));
    } else {
      d.object = objectKind();
      setDdlName(d, context_.dialect, referencedName(ddlNameCompletionKind(d.object)));
    }
    commentDialectTarget(d);
    expect("IS");
    if (current().kind != TokenKind::String && !at("NULL"))
      fail("COMMENT requires a literal string or NULL");
    d.commentValue = primary();
  }
  if (s.kind != StatementKind::DialectAdminDdl) s.ddl = std::move(d);
  return s;
}
} // namespace quesail::sql::compiler
