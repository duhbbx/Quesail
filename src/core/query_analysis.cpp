#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <algorithm>
#include <chrono>

namespace quesail {
namespace {
QString label(SqlAnalysisState state) {
  switch (state) {
  case SqlAnalysisState::Parsed:
    return quesail::trText(QStringLiteral("结构已识别"));
  case SqlAnalysisState::NotCovered:
    return quesail::trText(QStringLiteral("本地未能解析"));
  case SqlAnalysisState::LimitReached:
    return quesail::trText(QStringLiteral("超过本地分析上限"));
  case SqlAnalysisState::Stopped:
    return quesail::trText(QStringLiteral("本地分析已停止"));
  }
  return {};
}
// Keep name components intact. A dot inside a quoted identifier is not
// a qualifier, and the display list of referenced objects is truncated.
void addCatalogTarget(SqlStatementAnalysis &item, const std::vector<std::string> &name, bool server) {
  const std::size_t qualified = server ? 3 : 2;
  if (name.empty() || name.size() > qualified || name.back().empty()) return;
  if (server && name.back().front() == '#') return;
  if (name.size() == qualified)
    item.ddlDatabases.add(QString::fromStdString(name.front()));
  else
    item.ddlUsesSessionDatabase = true;
}

void collectCatalogTargets(DatabaseKind driver, sql::compiler::Dialect dialect,
                           const sql::compiler::ModelStatement &statement, SqlStatementAnalysis &item) {
  using namespace sql::compiler;
  const bool server = driver == DatabaseKind::SQLServer && dialect == Dialect::SQLServer;
  const bool mysql = isMySqlFamily(driver) && isMySqlDialect(dialect) &&
                     !statement.context.separateMySqlSchema && !statement.context.olapCatalogs;
  if (!server && !mysql) return;
  if (statement.kind == StatementKind::UseSchema && statement.useSchema) {
    if (statement.useSchema->size() <= 1024)
      item.useDatabase = QString::fromStdString(*statement.useSchema);
    return;
  }
  const auto target = [&](const auto &name) { addCatalogTarget(item, name, server); };
  if (mysql && statement.trigger && !statement.trigger->temporary) {
    target(statement.trigger->name);
    target(statement.trigger->target);
  }
  if (server) {
    if (statement.sqlServerCreateStatistics) target(statement.sqlServerCreateStatistics->table);
    for (const auto &statistics : statement.sqlServerDropStatistics) target(statistics.table);
  }
  if (!statement.ddl || statement.ddl->temporary) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::Database || (mysql && ddl.object == ObjectKind::Schema)) {
    if (ddl.name.size() == 1) item.ddlDatabases.add(QString::fromStdString(ddl.name.front()));
  } else if (ddl.object == ObjectKind::Index) {
    target(ddl.indexedTable);
  } else if (ddl.object == ObjectKind::Table || ddl.object == ObjectKind::View ||
             ddl.object == ObjectKind::Function || ddl.object == ObjectKind::Procedure ||
             ddl.object == ObjectKind::Sequence) {
    target(ddl.name);
    for (const auto &name : ddl.names) target(name);
    for (const auto &rename : ddl.renames) {
      target(rename.first);
      target(rename.second);
    }
  }
}
} // namespace
SqlExecutionAnalysis
analyzeQueryScript(const ConnectionProfile &profile, const QString &schema,
                   std::string_view source,
                   const std::vector<sql::StatementSpan> &statements,
                   const Cancellation &cancel) {
  SqlExecutionAnalysis report;
  report.totalStatements = static_cast<int>(statements.size());
  QElapsedTimer timer;
  timer.start();
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  constexpr std::size_t totalBytes = 2 * 1024 * 1024,
                        statementBytes = 1024 * 1024;
  if (source.size() > totalBytes) {
    report.truncated = true;
    return report;
  }
  report.sourceHash =
      QCryptographicHash::hash(QByteArray(source.data(), int(source.size())),
                               QCryptographicHash::Sha256);
  std::size_t astBytes = 0, generatedBytes = 0;
  qint64 catalogBytes = 0;
  const auto versions = compilerServerVersions(profile);
  const auto frontend = compilerProfileFor(profile.driver, versions);
  if (!frontend) {
    report.truncated = true;
    return report;
  }
  const auto dialect = frontend->dialect;
  std::unique_ptr<sql::compiler::ScriptContext> declarations;
  try {
    declarations = std::make_unique<sql::compiler::ScriptContext>(
        dialect, nullptr,
        sql::compiler::NameResolutionContext{profile.database.toStdString(),
                                             schema.toStdString(),
                                             dialect,
                                             {}});
  } catch (const std::exception &) {
    report.truncated = true;
    return report;
  }
  // One source index for global byte locations; no repeated prefix scans.
  sql::compiler::SourceBuffer positions{std::string(source)};
  for (std::size_t i = 0; i < statements.size(); ++i) {
    if (i >= 64 || timer.elapsed() >= 100) {
      report.truncated = true;
      break;
    }
    SqlStatementAnalysis item;
    item.index = static_cast<int>(i);
    const auto span = statements[i];
    if (span.begin > span.end || span.end > source.size()) {
      report.truncated = true;
      break;
    }
    item.sourceBegin = int(span.begin);
    auto pos = positions.position(span.begin);
    item.line = int(pos.line);
    item.byteColumn = int(pos.byteColumn);
    if (cancel && cancel->load()) {
      item.state = SqlAnalysisState::Stopped;
      report.statements << item;
      report.truncated = true;
      break;
    }
    if (span.end - span.begin > statementBytes) {
      item.state = SqlAnalysisState::LimitReached;
      report.statements << item;
      continue;
    }
    try {
      sql::compiler::LanguageOptions options;
      options.extension = frontend->extension;
      if (dialect == sql::compiler::Dialect::SQLServer)
        options.sqlServerResultAnalysis = sql::compiler::SqlServerResultAnalysis::EmbeddedBatches;
      if (profile.driver == DatabaseKind::SQLite) configureSqliteCompiler(options);
      options.setServerVersions(versions);
      options.limits.sourceBytes = statementBytes;
      options.limits.tokens = 40000;
      options.limits.nodes = 20000;
      options.limits.nesting = 64;
      options.limits.diagnostics = 1;
      options.shouldStop = [cancel, deadline] {
        return (cancel && cancel->load()) ||
               std::chrono::steady_clock::now() >= deadline;
      };
      sql::compiler::NameResolutionContext names{
          profile.database.toStdString(), schema.toStdString(), dialect, {}};
      if (dialect == sql::compiler::Dialect::SQLServer || sql::compiler::isMySqlDialect(dialect)) {
        // Use the same script-local database in routine and ordinary SQL
        // analysis. This is independent of the worker's actual USE result.
        names = declarations->namesAtStatement(std::move(names));
        declarations->applyLanguageOptions(options);
      }
      const auto original = sql::statementSource(
          source, span,
          scriptDialect(profile.driver));
      const bool mysqlTrigger=span.compound && isMySqlFamily(profile.driver) &&
          sql::isCreateTrigger(original,sql::Dialect::MySQL);
      const bool nativeMySqlTrigger = mysqlTrigger && dialect == sql::compiler::Dialect::MySQL &&
          options.extension == sql::compiler::SqlExtension::None;
      const bool postgresTrigger = span.compound && dialect == sql::compiler::Dialect::PostgreSQL &&
          sql::isCreateTrigger(original, sql::Dialect::PostgreSQL);
      const bool oraclePackage=span.compound && (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::HighGo) &&
          sql::isPackageSpecification(original,sql::Dialect::Oracle);
      const bool firebirdPackage = [&] {
        if (!span.compound || profile.driver != DatabaseKind::Firebird) return false;
        if (sql::isPackageSpecification(original, sql::Dialect::Firebird)) return true;
        const auto lx = sql::lex(original, sql::Dialect::Firebird);
        std::vector<std::string> w;
        for (const auto &tok : lx.tokens) {
          if (tok.kind == sql::TokenKind::Word) {
            w.push_back(QString::fromUtf8(original.data() + tok.begin, int(tok.end - tok.begin)).toUpper().toStdString());
            if (w.size() >= 4) break;
          }
        }
        return !w.empty() && ((w[0] == "CREATE" && ((w.size() >= 2 && w[1] == "PACKAGE") ||
                                                    (w.size() >= 4 && w[1] == "OR" && w[2] == "ALTER" && w[3] == "PACKAGE"))) ||
                              ((w[0] == "RECREATE" || w[0] == "ALTER") && w.size() >= 2 && w[1] == "PACKAGE"));
      }();
      if (span.compound && profile.driver != DatabaseKind::SQLite &&
          (!mysqlTrigger || nativeMySqlTrigger) && !postgresTrigger && !oraclePackage && !firebirdPackage) {
        const bool sqlServerControl = dialect == sql::compiler::Dialect::SQLServer &&
            !sql::isCompoundDefinition(original, sql::Dialect::SQLServer);
        auto routine = sqlServerControl
            ? sql::compiler::compileSqlServerBatch(std::string(original), options, declarations.get(), names)
            : sql::compiler::compileRoutine(dialect, std::string(original), options, declarations.get(), names);
        item.kind = sqlServerControl ? "T-SQL BATCH"
                  : routine.ast.oraclePackageBody ? "PACKAGE BODY"
                  : routine.ast.anonymousBlock ? (routine.ast.firebirdModule ? "EXECUTE BLOCK"
                      : routine.ast.dialect == sql::compiler::Dialect::PostgreSQL ? "DO" : "PL/SQL BLOCK")
                  : (routine.ast.mySqlTrigger || routine.ast.sqlServerTrigger) ? "TRIGGER"
                  : routine.ast.mysqlEvent ? "EVENT"
                  : routine.ast.function ? "FUNCTION" : "PROCEDURE";
        if (routine.ok() && !sqlServerControl) {
          if (auto error = declarations->observe(routine))
            routine.diagnostics.push_back(*error);
        }
        if (routine.ok()) {
          item.state = SqlAnalysisState::Parsed;
          // Creating a module writes its declaration, not the objects
          // referenced or modified by the body when it is invoked later.
          if (!sqlServerControl && !routine.ast.anonymousBlock) {
            if (profile.driver == DatabaseKind::SQLServer &&
                (!routine.ast.sqlServerTrigger ||
                 routine.ast.sqlServerTrigger->scope != sql::compiler::SqlServerTriggerScope::Server))
              addCatalogTarget(item, routine.ast.name, true);
            if (isMySqlFamily(profile.driver) && sql::compiler::isMySqlDialect(dialect) &&
                !names.separateMySqlSchema && !names.olapCatalogs) {
              addCatalogTarget(item, routine.ast.name, false);
              if (routine.ast.mySqlTrigger)
                addCatalogTarget(item, routine.ast.mySqlTrigger->header.target, false);
              if (routine.ast.mysqlEvent)
                addCatalogTarget(item, routine.ast.mysqlEvent->renameTo, false);
            }
          }
          try {
            const auto json = sql::compiler::dumpRoutineModel(
                routine, 2 * 1024 * 1024 - astBytes, options.shouldStop);
            item.unifiedAst = QJsonDocument::fromJson(
                                  QByteArray(json.data(), int(json.size())))
                                  .object();
            astBytes += json.size();
          } catch (const std::exception &) {
            item.astTruncated = true;
          }
          QStringList routineName;
          for (const auto &part : routine.ast.name)
            routineName << QString::fromStdString(part);
          if (!routineName.isEmpty()) item.objects << routineName.join('.').left(256);
          for (const auto &node : routine.model.nodes)
            for (const auto &query : node.code.queries) {
              ++item.queries;
              item.expressions += int(query.expressions.size()) - 1;
              for (const auto &table : query.tables)
                if (!table.query && !table.pseudo && !table.name.empty() &&
                    item.objects.size() < 32) {
                  QStringList parts;
                  for (const auto &part : table.name)
                    parts << QString::fromStdString(part);
                  auto name = parts.join('.').left(256);
                  if (!item.objects.contains(name))
                    item.objects << name;
                }
            }
          sql::compiler::ConversionOptions generation;
          generation.language = options;
          generation.language.sqlServerResultAnalysis = sql::compiler::SqlServerResultAnalysis::None;
          generation.generation.maxBytes = 2 * 1024 * 1024 - generatedBytes;
          generation.generation.shouldStop = options.shouldStop;
          generation.names = names;
          auto generated = sql::compiler::convertSql(
              dialect, dialect,
              std::string(original), generation);
          if (generated.ok()) {
            item.generatedSql = QString::fromStdString(generated.sql);
            generatedBytes += generated.sql.size();
          } else if (!generated.diagnostics.empty())
            item.generationDetail =
                QString::fromStdString(generated.diagnostics.front().message)
                    .left(512);
        } else {
          item.state = SqlAnalysisState::NotCovered;
          if (!routine.diagnostics.empty()) {
            const auto &diagnostic = routine.diagnostics.front();
            item.detail = QString::fromStdString(diagnostic.message).left(512);
            if (diagnostic.code == sql::compiler::DiagnosticCode::ResourceLimit)
              item.state = SqlAnalysisState::LimitReached;
            if (diagnostic.code == sql::compiler::DiagnosticCode::Stopped) {
              item.state = cancel && cancel->load()
                               ? SqlAnalysisState::Stopped
                               : SqlAnalysisState::LimitReached;
              report.truncated = true;
            }
            const auto position =
                positions.position(span.begin + diagnostic.range.begin);
            item.line = int(position.line);
            item.byteColumn = int(position.byteColumn);
          }
        }
        report.statements << std::move(item);
        continue;
      }
      auto result =
          sql::compiler::compile(dialect, std::string(original),
                                 options, declarations.get(), std::move(names));
      if (result->ok())
        for (auto root : result->model.roots)
          if (auto error = declarations->observe(result->model, root))
            result->diagnostics.push_back(*error);
      if (!result->ok())
        for (const auto &token : result->tokens)
          if (token.kind == sql::compiler::TokenKind::Word) {
            const auto word = QString::fromStdString(token.value).toUpper();
            if (QStringList{"SET", "USE", "BEGIN", "START", "COMMIT",
                            "ROLLBACK", "DISCARD", "DO"}
                    .contains(word))
              declarations->invalidate();
            break;
          }
      for (const auto &token : result->tokens)
        if (token.kind == sql::compiler::TokenKind::Word) {
          item.kind = QString::fromStdString(token.value).toUpper();
          break;
        }
      if (result->ok()) {
        item.state = SqlAnalysisState::Parsed;
        const auto &statement = result->model[result->model.roots.front() - 1];
        if (result->model.roots.size() == 1)
          collectCatalogTargets(profile.driver, dialect, statement, item);
        if (statement.source && ((statement.postgresExplain && statement.postgresExplain->analyze()) ||
                                 (statement.cockroachExplain && statement.cockroachExplain->analyze))) {
          const auto &planned = result->model.at(statement.source - 1);
          item.explainCreatesObject = planned.kind == sql::compiler::StatementKind::Create && bool(planned.ddl);
          item.explainCreatesTemporaryObject = item.explainCreatesObject && planned.ddl->temporary;
        }
        item.kind = QString::fromLatin1(statement.sqliteMaintenance
            ? sql::compiler::sqliteMaintenanceName(statement.sqliteMaintenance->action)
            : statement.sqlServerExecute ? "EXEC" : statement.sqlServerBulkInsert ? "BULK INSERT" : statement.tiDbRecovery
                ? sql::compiler::tiDbRecoveryName(statement.tiDbRecovery->action)
                : sql::compiler::statementKindName(statement.kind));
        try {
          const auto json =
              sql::compiler::dumpModel(*result, 2 * 1024 * 1024 - astBytes);
          item.unifiedAst =
              QJsonDocument::fromJson(QByteArray(json.data(), int(json.size())))
                  .object();
          astBytes += json.size();
        } catch (const std::exception &) {
          item.astTruncated = true;
        }
        sql::compiler::GenerationOptions generationOptions;
        generationOptions.maxBytes = 2 * 1024 * 1024 - generatedBytes;
        generationOptions.shouldStop = options.shouldStop;
        const auto outputProfile = statement.ddl && statement.ddl->object == sql::compiler::ObjectKind::TableGroup
            ? *frontend : sql::compiler::DialectProfile{dialect};
        auto generated = sql::compiler::generateSql(result->model, outputProfile, generationOptions);
        if (generated.ok()) {
          generatedBytes += generated.sql.size();
          item.generatedSql = QString::fromUtf8(generated.sql.data(),
                                                int(generated.sql.size()));
        } else if (!generated.diagnostics.empty())
          item.generationDetail =
              QString::fromStdString(generated.diagnostics.front().message)
                  .left(512);
        item.queries = int(result->model.size());
        for (const auto &query : result->model) {
          if (query.ddl && item.objects.size() < 32) {
            QStringList parts;
            for (const auto &name : query.ddl->name)
              parts << QString::fromStdString(name);
            if (!parts.isEmpty() && !item.objects.contains(parts.join('.')))
              item.objects << parts.join('.').left(256);
          }
          item.expressions += int(query.expressions.size()) - 1;
          for (const auto &table : query.tables)
            if (!table.query && !table.pseudo && !table.name.empty()) {
              if (item.objects.size() >= 32)
                break;
              QStringList parts;
              for (const auto &name : table.name)
                parts << QString::fromStdString(name);
              const auto name = parts.join('.');
              if (!item.objects.contains(name))
                item.objects << name.left(256);
              if (item.objects.size() >= 32)
                break;
            }
        }
      } else {
        item.state = SqlAnalysisState::NotCovered;
        if (!result->diagnostics.empty()) {
          const auto &diagnostic = result->diagnostics.front();
          item.detail = QString::fromStdString(diagnostic.message).left(512);
          if (diagnostic.code == sql::compiler::DiagnosticCode::ResourceLimit)
            item.state = SqlAnalysisState::LimitReached;
          if (diagnostic.code == sql::compiler::DiagnosticCode::Stopped) {
            item.state = cancel && cancel->load()
                             ? SqlAnalysisState::Stopped
                             : SqlAnalysisState::LimitReached;
            report.truncated = true;
          }
          pos = positions.position(span.begin + diagnostic.range.begin);
          item.line = int(pos.line);
          item.byteColumn = int(pos.byteColumn);
        }
      }
    } catch (const std::exception &) {
      item.state = SqlAnalysisState::NotCovered;
      item.detail = quesail::trText(QStringLiteral("本地分析未完成，请以数据库结果为准"));
    }
    report.statements << std::move(item);
  }
  for (const auto &statement : report.statements) {
    catalogBytes += 2 * statement.useDatabase.size();
    for (const auto &name : statement.ddlDatabases.names) catalogBytes += 2 * name.size();
  }
  report.elapsedMs = timer.elapsed();
  report.payloadBytes = qint64(astBytes + 2 * generatedBytes) + catalogBytes;
  return report;
}
QString queryAnalysisText(const QueryOutcome &outcome) {
  const auto &report = outcome.analysis;
  QString text = quesail::trText(QStringLiteral("本地解析 · %1 / %2 条 · %3 ms\n本地解析仅辅助检查，数据库负责最终校验。\n"))
                     .arg(report.statements.size())
                     .arg(report.totalStatements)
                     .arg(report.elapsedMs);
  for (const auto &item : report.statements) {
    QString execution;
    if (outcome.analyzedOnly)
      execution = quesail::trText(QStringLiteral("仅解析 · 未执行"));
    else if (outcome.explained)
      execution = quesail::trText(!outcome.result.error.isEmpty() || outcome.result.cancelled
                      ? QStringLiteral("执行计划未完成")
                      : QStringLiteral("执行计划已返回"));
    else if (item.index == outcome.failedStatement &&
             item.index < outcome.attemptedStatements)
      execution = quesail::trText(outcome.result.cancelled ? QStringLiteral("执行已停止")
                                                         : QStringLiteral("执行失败"));
    else if (item.index < outcome.attemptedStatements)
      execution = quesail::trText(QStringLiteral("执行成功"));
    else
      execution = quesail::trText(QStringLiteral("未执行"));
    text += quesail::trText(QString("\n第 %1 条 · %2 · %3 · %4\n"))
                .arg(item.index + 1)
                .arg(item.kind.isEmpty() ? "SQL" : item.kind, label(item.state),
                     execution);
    if (item.state == SqlAnalysisState::Parsed)
      text += quesail::trText(QStringLiteral("%1 个语句 / 子查询节点 · %2 个表达式；未进行数据库元数据与完整类型检查。\n"))
                  .arg(item.queries)
                  .arg(item.expressions);
    if (!item.objects.isEmpty())
      text += quesail::trText(QStringLiteral("对象（最多 32 项）：%1\n")).arg(item.objects.join(QStringLiteral(", ")));
    if (!item.detail.isEmpty())
      text += quesail::trText(QString("第 %1 行，字节列 %2：%3\n"))
                  .arg(item.line)
                  .arg(item.byteColumn)
                  .arg(item.detail);
  }
  if (report.truncated)
    text += quesail::trText(QStringLiteral("\n部分 SQL 超出本地分析数量、大小或时间上限；数据库执行结果仍以数据和消息页为准。\n"));
  return text;
}
} // namespace quesail
