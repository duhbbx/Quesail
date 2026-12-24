#include "cassandra_tracing.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_context.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/sql.hpp"
#include <QUuid>
#include <QDateTime>
#include <QElapsedTimer>
#include <array>
namespace quesail {
namespace {
[[noreturn]] void fail(const QString &text) {
  throw std::runtime_error(text.toStdString());
}
QueryResult checked(Database &db, const QString &text, QueryLimits limits,
                    const Cancellation &cancel,PlanRequestTrace *trace,
                    const BoundQueryStatement* binding = nullptr) {
  if(trace){trace->issued=true;trace->commands.append(text);}
  auto result = binding ? db.executeBound(text, binding->values, limits, cancel) : db.execute(text, limits, cancel);
  if (result.cancelled)
    return result;
  if (!result.error.isEmpty())
    fail(result.error);
  return result;
}

// MariaDB can evaluate sequence expressions when EXPLAIN looks up a const
// table. Sequence advancement is outside the isolated session's transaction.
bool advancesMariaDbSequence(std::string_view statement, const sql::LexResult &lexed) {
  enum class Token { Other, Dot, Next, Value, AdvanceFunction };
  std::array<Token, 2> leading{Token::Other, Token::Other};
  const auto scan = [&](const auto &self, std::string_view source, const sql::LexResult &tokens,
                        bool executableComments) -> bool {
    for (const auto &token : tokens.tokens) {
      auto text = source.substr(token.begin, token.end - token.begin);
      if (token.kind == sql::TokenKind::Comment) {
        const auto prefix = text.substr(0, 4) == "/*M!" ? 4u : text.substr(0, 3) == "/*!" ? 3u : 0u;
        if (executableComments && prefix && text.size() >= prefix + 2 && text.substr(text.size() - 2) == "*/") {
          text = text.substr(prefix, text.size() - prefix - 2);
          while (!text.empty() && text.front() >= '0' && text.front() <= '9') text.remove_prefix(1);
          if (self(self, text, sql::lex(text, sql::Dialect::MySQL), false)) return true;
        }
        continue;
      }
      auto next = Token::Other;
      if (token.kind == sql::TokenKind::Word) {
        const auto word = QString::fromLatin1(text.data(), qsizetype(text.size())).toUpper();
        if (word == "FOR" && leading[0] == Token::Next && leading[1] == Token::Value) return true;
        if (word == "NEXT") next = Token::Next;
        else if (word == "VALUE") next = Token::Value;
        else if ((word == "NEXTVAL" || word == "SETVAL") && leading[1] != Token::Dot)
          next = Token::AdvanceFunction;
      } else if (token.kind == sql::TokenKind::Symbol) {
        if (text == "(" && leading[1] == Token::AdvanceFunction) return true;
        if (text == ".") next = Token::Dot;
      }
      leading = {leading[1], next};
    }
    return false;
  };
  return scan(scan, statement, lexed, true);
}
} // namespace
bool supportsExplainStatement(DatabaseKind kind, const QString &firstKeyword,
                              const QString &secondKeyword) {
  const QString first = firstKeyword.trimmed().toUpper();
  const QString second = secondKeyword.trimmed().toUpper();
  if (first.isEmpty())
    return false;
  if (kind == DatabaseKind::ClickHouse)
    return first == QLatin1String("SELECT") || first == QLatin1String("WITH") ||
           first == QLatin1String("INSERT");
  if (QStringList{"SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "REPLACE"}.contains(first))
    return true;
  if (kind == DatabaseKind::SQLite && first == QLatin1String("VALUES"))
    return true;
  if (first == QLatin1String("TABLE") || first == QLatin1String("VALUES")) {
    return usesNativePostgres(kind) || kind == DatabaseKind::OpenGauss ||
           isMySqlFamily(kind) || kind == DatabaseKind::DuckDb ||
           kind == DatabaseKind::H2 || isTrinoFamily(kind) ||
           kind == DatabaseKind::CockroachDb;
  }
  if (first == QLatin1String("UPSERT"))
    return kind == DatabaseKind::CockroachDb || kind == DatabaseKind::Phoenix;
  if (first == QLatin1String("CREATE") &&
      (second == QLatin1String("TABLE") || second == QLatin1String("MATERIALIZED"))) {
    return usesNativePostgres(kind) || kind == DatabaseKind::OpenGauss ||
           kind == DatabaseKind::DuckDb || kind == DatabaseKind::Oracle ||
           isTrinoFamily(kind);
  }
  if (first == QLatin1String("EXECUTE"))
    return usesNativePostgres(kind) || kind == DatabaseKind::OpenGauss;
  return false;
}

QueryResult readQueryPlan(const ConnectionProfile &profile, const QString &text,
                          QueryLimits limits, const Cancellation &cancel,
                          const std::function<void()> &connected,
                          const QString &schema,PlanRequestTrace *trace,
                          const BoundQueryStatement* binding) {
  QElapsedTimer elapsed;elapsed.start();
  if(trace){*trace={};trace->connectionName=profile.name;trace->database=profile.database;trace->schema=schema;trace->requestedAtUtc=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);}
  struct Finish {PlanRequestTrace *trace;QElapsedTimer &elapsed;~Finish(){if(trace)trace->elapsedMs=elapsed.elapsed();}} finishTrace{trace,elapsed};
  auto document=[&](QueryResult result){if(trace)trace->received=!result.cancelled && result.error.isEmpty() && !result.rows.isEmpty();return result;};
  // Plan documents are commonly larger than the ordinary cell preview cap.
  limits.maxBytes =
      qBound<qint64>(qint64(1024), limits.maxBytes, qint64(4 * 1024 * 1024));
  limits.maxCellBytes = int(qMin<qint64>(limits.maxBytes, 1024 * 1024));
  limits.maxRows = qBound(1, limits.maxRows, 10000);
  const auto k = profile.driver;
  if (k == DatabaseKind::MongoDb) {
    if (text.size() > 1024 * 1024) fail("执行计划输入超过 1 MiB 上限");
    const auto command = parseDocumentCommand(text);
    if (!command.error.isEmpty()) fail(command.error);
    if (!QStringList{"find", "aggregate", "count", "distinct"}.contains(command.name))
      fail("请选择 find、aggregate、count 或 distinct 命令查看执行计划");
    if (cancel->load()) {
      QueryResult result;
      result.cancelled = true;
      return result;
    }
    auto db = connectDatabase(profile);
    if (trace) trace->serverVersion = db->serverVersion().left(256);
    if (connected) connected();
    return document(checked(*db, "{\"explain\":" + text.trimmed() +
        ",\"verbosity\":\"queryPlanner\"}", limits, cancel, trace));
  }
  const auto dialect = connectionScriptDialect(profile);
  auto bytes = text.toUtf8();
  if(bytes.size()>1024*1024)fail("执行计划输入超过 1 MiB 上限");
  auto spans = sql::splitStatements(
      std::string_view(bytes.constData(), bytes.size()), dialect);
  if (spans.size() != 1 || spans.front().compound)
    fail("请选中一条查询 / 数据操作语句，再查看执行计划");
  auto span = spans.front();
  const auto original = sql::statementSource(
      std::string_view(bytes.constData(), bytes.size()), span, dialect);
  auto statement = QString::fromUtf8(original.data(), int(original.size()));
  auto tokens = sql::lex(original, dialect);
  if (k == DatabaseKind::MariaDB && advancesMariaDbSequence(original, tokens))
    fail("MariaDB 即使在估算计划时也可能推进序列，此语句无法安全获取估算计划");
  QString first, second;
  for (const auto &token : tokens.tokens) {
    const auto word = original.substr(token.begin, token.end - token.begin);
    if (token.kind == sql::TokenKind::Comment || word == "(")
      continue;
    const QString upper = QString::fromUtf8(word.data(), qsizetype(word.size())).toUpper();
    if (first.isEmpty()) {
      first = upper;
    } else {
      second = upper;
      break;
    }
  }
  if (!supportsExplainStatement(k, first, second)) {
    fail(k == DatabaseKind::ClickHouse
             ? QStringLiteral("ClickHouse 的执行计划视图支持 SELECT / WITH / INSERT 语句")
             : QStringLiteral("执行计划仅支持 SELECT / WITH / INSERT / UPDATE / DELETE / MERGE / VALUES 等语句"));
  }
  if (binding) {
    if (binding->index != 0 || binding->original != statement || binding->values.isEmpty() || binding->sql.isEmpty())
      fail("SQL 已变化，请重新绑定参数");
    statement = binding->sql;
  }
  if (cancel->load()) {
    QueryResult result;
    result.cancelled = true;
    return result;
  }
  auto db = connectDatabase(profile);
  if(trace)trace->serverVersion=db->serverVersion().left(256);
  if (connected)
    connected();
  applyQuerySchema(*db, profile, schema, cancel);
  if (isCqlFamily(k)) {
    if (trace) {
      trace->issued = true;
      trace->commands << (QStringLiteral("TRACING ON; ") + statement);
    }
    const auto traced = db->executeCqlTraced(statement, binding ? binding->values : QVector<QVariant>{}, limits, cancel);
    return document(encodeCassandraTracePlanResult(traced));
  }
  // Historical CockroachDB queries require an implicit statement transaction.
  if (k == DatabaseKind::CockroachDb)
    return document(checked(*db, "EXPLAIN (PLAN, VERBOSE) " + statement, limits, cancel, trace, binding));
  if (k == DatabaseKind::Trino)
    return document(checked(*db, "EXPLAIN (TYPE DISTRIBUTED, FORMAT JSON) " + statement,
                            limits, cancel, trace, binding));
  if (k == DatabaseKind::PrestoSql)
    return document(checked(*db, "EXPLAIN (TYPE DISTRIBUTED, FORMAT TEXT) " + statement,
                            limits, cancel, trace, binding));
  if (k == DatabaseKind::Firebird) {
    if (trace) {
      trace->issued = true;
      trace->genericParameters = binding != nullptr;
      trace->commands << statement << "Firebird isc_info_sql_explain_plan";
    }
    return document(db->readPreparedPlan(statement, limits, cancel));
  }
  db->setAutoCommit(false);
  if (k == DatabaseKind::Dameng) {
    // DM JDBC exposes zero bind slots on EXPLAIN. The native text plan can
    // still describe the original question marks without executing the DML.
    if (first == "MERGE" || binding) {
      if (trace) {
        trace->issued = true;
        trace->genericParameters = binding != nullptr;
        trace->commands << "EXPLAIN " + statement;
      }
      return document(db->readPreparedPlan(statement, limits, cancel));
    }
    return document(checked(*db, "EXPLAIN FOR " + statement, limits, cancel, trace, binding));
  }
  if (k == DatabaseKind::Oracle) {
    const auto id =
        "QUESAIL_" + QUuid::createUuid().toString(QUuid::Id128).left(16);
    auto planned = checked(
        *db, "EXPLAIN PLAN SET STATEMENT_ID = '" + id + "' FOR " + statement,
        limits, cancel,trace,binding);
    if (planned.cancelled)
      return planned;
    auto result =
        checked(*db,
                "SELECT ID, PARENT_ID, OPERATION, OPTIONS, OBJECT_OWNER, "
                "OBJECT_NAME, COST, CARDINALITY, BYTES, ACCESS_PREDICATES, "
                "FILTER_PREDICATES FROM PLAN_TABLE WHERE STATEMENT_ID = '" +
                    id + "' ORDER BY ID",
                limits, cancel,trace);
    // EXPLAIN PLAN writes only this isolated session's temporary plan table.
    // Discard its rows without committing or touching the query tab's
    // transaction.
    db->transaction(TransactionAction::Rollback, cancellation());
    return document(std::move(result));
  }
  if (k == DatabaseKind::SQLServer) {
    auto setup = checked(*db, "SET SHOWPLAN_XML ON", limits, cancel,trace);
    if (setup.cancelled)
      return setup;
    auto result = checked(*db, statement, limits, cancel,trace,binding);
    // The session is discarded on every path, including cancel/error, so that
    // SHOWPLAN can never leak into a subsequent user query.
    return document(std::move(result));
  }
  if (k == DatabaseKind::SQLite)
    return document(checked(*db, "EXPLAIN QUERY PLAN " + statement, limits, cancel,trace,binding));
  if (k == DatabaseKind::H2)
    return document(checked(*db, "EXPLAIN PLAN FOR " + statement, limits, cancel, trace, binding));
  if (k == DatabaseKind::DuckDb)
    return document(checked(*db, "EXPLAIN (FORMAT JSON) " + statement, limits, cancel, trace,binding));
  if (k == DatabaseKind::ClickHouse) {
    if (first != "SELECT" && first != "WITH")
      fail("ClickHouse 的执行计划视图支持查询语句");
    return document(checked(*db, "EXPLAIN PLAN json=1 " + statement, limits, cancel, trace));
  }
  if (isAnalyticalMySql(k))
    return document(checked(*db, "EXPLAIN " + statement, limits, cancel, trace,binding));
  if (usesNativePostgres(k) || k == DatabaseKind::OpenGauss)
    return document(checked(*db,
                   "EXPLAIN (FORMAT JSON, VERBOSE, COSTS, ANALYZE FALSE) " + statement,
                   limits, cancel,trace,binding));
  if (k == DatabaseKind::TiDB)
    return document(checked(*db, "EXPLAIN FORMAT='row' " + statement, limits, cancel, trace,binding));
  if (quesail::isMySqlFamily(k) || k==DatabaseKind::OceanBaseOracle)
    return document(checked(*db, "EXPLAIN FORMAT=JSON " + statement, limits, cancel,trace,binding));
  fail("当前数据库尚不支持执行计划");
}

TrinoExplainAnalyzeSummary parseTrinoExplainAnalyzeSummary(const QString &planText) {
  TrinoExplainAnalyzeSummary summary;
  const QString trimmed = planText.trimmed();
  if (trimmed.isEmpty())
    return summary;

  int fragments = 0;
  const QStringList lines = trimmed.split(QLatin1Char('\n'));
  for (const QString &rawLine : lines) {
    const QString line = rawLine.trimmed();
    if (line.isEmpty())
      continue;
    if (line.startsWith(QLatin1String("Fragment "), Qt::CaseInsensitive)) {
      ++fragments;
      summary.valid = true;
    }
    auto pickField = [&line](const QString &prefix) -> QString {
      const int idx = line.indexOf(prefix, 0, Qt::CaseInsensitive);
      if (idx < 0)
        return {};
      QString rest = line.mid(idx + prefix.size()).trimmed();
      const int comma = rest.indexOf(QLatin1Char(','));
      const int semi = rest.indexOf(QLatin1Char(';'));
      int stop = rest.size();
      if (comma >= 0) stop = qMin(stop, comma);
      if (semi >= 0) stop = qMin(stop, semi);
      return rest.left(stop).trimmed();
    };

    if (summary.cpuTime.isEmpty()) {
      const QString v = pickField(QStringLiteral("CPU:"));
      if (!v.isEmpty()) { summary.cpuTime = v; summary.valid = true; }
    }
    if (summary.wallTime.isEmpty()) {
      QString v = pickField(QStringLiteral("Elapsed:"));
      if (v.isEmpty())
        v = pickField(QStringLiteral("Wall:"));
      if (!v.isEmpty()) { summary.wallTime = v; summary.valid = true; }
    }
    if (summary.outputRows.isEmpty()) {
      QString v = pickField(QStringLiteral("Output:"));
      if (v.isEmpty())
        v = pickField(QStringLiteral("rows="));
      if (!v.isEmpty()) { summary.outputRows = v; summary.valid = true; }
    }
  }
  if (fragments > 0)
    summary.fragmentCount = QString::number(fragments);
  return summary;
}

QString buildDialectExplainSql(DatabaseKind kind,
                               const QString &sql,
                               bool analyze,
                               bool genericPlan,
                               int pgMajorVersion) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        return {};

    if (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
        isDistributedPostgres(kind)) {
        // PostgreSQL 16+ forbids combining ANALYZE with GENERIC_PLAN (error when executed)
        if (genericPlan && pgMajorVersion >= 16)
            return QStringLiteral("EXPLAIN (GENERIC_PLAN) ") + trimmed;
        if (analyze)
            return QStringLiteral("EXPLAIN (ANALYZE, BUFFERS) ") + trimmed;
        return QStringLiteral("EXPLAIN ") + trimmed;
    }
    if (kind == DatabaseKind::MariaDB) {
        return (analyze ? QStringLiteral("ANALYZE FORMAT=JSON ") : QStringLiteral("EXPLAIN FORMAT=JSON ")) + trimmed;
    }
    if (isMySqlFamily(kind)) {
        return (analyze ? QStringLiteral("EXPLAIN ANALYZE ") : QStringLiteral("EXPLAIN ")) + trimmed;
    }
    if (kind == DatabaseKind::SQLite || kind == DatabaseKind::Turso || kind == DatabaseKind::CloudflareD1)
        return (analyze ? QStringLiteral("EXPLAIN ") : QStringLiteral("EXPLAIN QUERY PLAN ")) + trimmed;
    if (kind == DatabaseKind::DuckDb)
        return (analyze ? QStringLiteral("EXPLAIN (ANALYZE, FORMAT JSON) ") : QStringLiteral("EXPLAIN (FORMAT JSON) ")) + trimmed;
    if (kind == DatabaseKind::Oracle)
        return QStringLiteral("EXPLAIN PLAN FOR ") + trimmed;
    if (kind == DatabaseKind::Dameng)
        return QStringLiteral("EXPLAIN ") + trimmed;
    return QStringLiteral("EXPLAIN ") + trimmed;
}

QJsonObject buildMongoExplainCommand(const QString &collection,
                                     const QJsonObject &filter,
                                     const QString &verbosity) {
    const QString coll = collection.trimmed();
    if (coll.isEmpty() || coll.contains(QChar::Null))
        return {};

    QString verb = verbosity.trimmed();
    if (verb != QLatin1String("queryPlanner") &&
        verb != QLatin1String("executionStats") &&
        verb != QLatin1String("allPlansExecution")) {
        verb = QStringLiteral("executionStats");
    }

    QJsonObject findCmd;
    findCmd.insert(QStringLiteral("find"), coll);
    findCmd.insert(QStringLiteral("filter"), filter);

    QJsonObject cmd;
    cmd.insert(QStringLiteral("explain"), findCmd);
    cmd.insert(QStringLiteral("verbosity"), verb);
    return cmd;
}

bool statementSupportsExecutionPlan(DatabaseKind kind, const QString &sql) {
    QString s = sql.trimmed();
    while (!s.isEmpty()) {
        if (s.startsWith(QStringLiteral("--"))) {
            const int nl = s.indexOf(QLatin1Char('\n'));
            s = (nl < 0) ? QString() : s.mid(nl + 1).trimmed();
        } else if (s.startsWith(QStringLiteral("/*"))) {
            const int end = s.indexOf(QStringLiteral("*/"), 2);
            s = (end < 0) ? QString() : s.mid(end + 2).trimmed();
        } else {
            break;
        }
    }
    if (s.isEmpty())
        return false;

    int sp = 0;
    while (sp < s.size() && (s.at(sp).isLetterOrNumber() || s.at(sp) == QLatin1Char('_')))
        ++sp;
    const QString first = s.left(sp).toUpper();
    if (first == QLatin1String("SELECT") || first == QLatin1String("WITH") ||
        first == QLatin1String("VALUES") || first == QLatin1String("TABLE")) {
        return true;
    }
    if (first == QLatin1String("INSERT") || first == QLatin1String("UPDATE") ||
        first == QLatin1String("DELETE") || first == QLatin1String("REPLACE")) {
        return isMySqlFamily(kind) || usesNativePostgres(kind) ||
               kind == DatabaseKind::Oracle || kind == DatabaseKind::SQLServer ||
               kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb ||
               kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Dameng ||
               kind == DatabaseKind::Kingbase || kind == DatabaseKind::GaussDb ||
               kind == DatabaseKind::OpenGauss;
    }
    return false;
}

QStringList extractTopLevelCteNamesFromExplainOrQuery(const QString &sql) {
    const int n = sql.size();
    int i = 0;

    auto skipWsAndComments = [&]() {
        while (i < n) {
            while (i < n && sql.at(i).isSpace())
                ++i;
            if (i + 1 < n && sql.at(i) == QLatin1Char('-') && sql.at(i + 1) == QLatin1Char('-')) {
                while (i < n && sql.at(i) != QLatin1Char('\n'))
                    ++i;
                continue;
            }
            if (i + 1 < n && sql.at(i) == QLatin1Char('/') && sql.at(i + 1) == QLatin1Char('*')) {
                const int end = sql.indexOf(QStringLiteral("*/"), i + 2);
                i = (end < 0) ? n : (end + 2);
                continue;
            }
            break;
        }
    };

    auto readWord = [&]() -> QString {
        skipWsAndComments();
        if (i >= n)
            return {};
        const int start = i;
        while (i < n && (sql.at(i).isLetterOrNumber() || sql.at(i) == QLatin1Char('_')))
            ++i;
        return sql.mid(start, i - start);
    };

    QString kw = readWord().toUpper();
    if (kw == QLatin1String("EXPLAIN") || kw == QLatin1String("ANALYZE")) {
        while (i < n) {
            skipWsAndComments();
            if (i < n && sql.at(i) == QLatin1Char('(')) {
                int depth = 1;
                ++i;
                while (i < n && depth > 0) {
                    if (sql.at(i) == QLatin1Char('(')) ++depth;
                    else if (sql.at(i) == QLatin1Char(')')) --depth;
                    ++i;
                }
                continue;
            }
            const int savedPos = i;
            const QString opt = readWord().toUpper();
            if (opt == QLatin1String("ANALYZE") || opt == QLatin1String("VERBOSE") ||
                opt == QLatin1String("COSTS") || opt == QLatin1String("BUFFERS") ||
                opt == QLatin1String("EXTENDED") || opt == QLatin1String("FORMAT") ||
                opt == QLatin1String("JSON") || opt == QLatin1String("TEXT") ||
                opt == QLatin1String("TREE") || opt == QLatin1String("QUERY") ||
                opt == QLatin1String("PLAN") || opt == QLatin1String("FOR")) {
                continue;
            }
            i = savedPos;
            break;
        }
        kw = readWord().toUpper();
    }

    if (kw != QLatin1String("WITH"))
        return {};

    const int beforeRec = i;
    if (readWord().toUpper() != QLatin1String("RECURSIVE"))
        i = beforeRec;

    QStringList cteNames;
    while (i < n) {
        skipWsAndComments();
        if (i >= n)
            break;

        QString name;
        if (sql.at(i) == QLatin1Char('"') || sql.at(i) == QLatin1Char('`')) {
            const QChar quote = sql.at(i++);
            const int start = i;
            while (i < n && sql.at(i) != quote)
                ++i;
            name = sql.mid(start, i - start);
            if (i < n) ++i;
        } else {
            name = readWord();
        }
        if (name.isEmpty())
            break;

        // Optional column list: (col1, col2)
        skipWsAndComments();
        if (i < n && sql.at(i) == QLatin1Char('(')) {
            int d = 1;
            ++i;
            while (i < n && d > 0) {
                if (sql.at(i) == QLatin1Char('(')) ++d;
                else if (sql.at(i) == QLatin1Char(')')) --d;
                ++i;
            }
        }

        const QString asKw = readWord().toUpper();
        if (asKw != QLatin1String("AS"))
            break;

        // Optional NOT MATERIALIZED / MATERIALIZED
        const int beforeMat = i;
        QString nextKw = readWord().toUpper();
        if (nextKw == QLatin1String("NOT"))
            nextKw = readWord().toUpper();
        if (nextKw != QLatin1String("MATERIALIZED"))
            i = beforeMat;

        skipWsAndComments();
        if (i >= n || sql.at(i) != QLatin1Char('('))
            break;

        cteNames.append(name);

        // Skip balanced CTE body respecting string literals
        int depth = 1;
        ++i;
        while (i < n && depth > 0) {
            const QChar c = sql.at(i);
            if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
                ++i;
                while (i < n && sql.at(i) != c) {
                    if (i + 1 < n && sql.at(i + 1) == c && sql.at(i) == c)
                        ++i;
                    ++i;
                }
                if (i < n) ++i;
                continue;
            }
            if (c == QLatin1Char('(')) ++depth;
            else if (c == QLatin1Char(')')) --depth;
            ++i;
        }

        skipWsAndComments();
        if (i < n && sql.at(i) == QLatin1Char(',')) {
            ++i;
            continue;
        }
        break;
    }

    return cteNames;
}

double computeExplainGraphZoomScale(double currentScale,
                                    double factor,
                                    double minScale,
                                    double maxScale) {
    const double lo = qMax(0.05, minScale);
    const double hi = qMax(lo, maxScale);
    const double safeFactor = (factor > 0.0) ? factor : 1.0;
    const double next = currentScale * safeFactor;
    return qBound(lo, next, hi);
}

namespace {

QString flattenPlanResultToText(const QueryResult &qr) {
    QStringList lines;
    lines.reserve(qr.rows.size());
    for (const auto &row : qr.rows) {
        if (row.size() == 1) {
            lines.append(row.first().toString());
        } else {
            QStringList cells;
            cells.reserve(row.size());
            for (const auto &cell : row) {
                if (cell.isNull()) continue;
                cells.append(cell.toString());
            }
            if (!cells.isEmpty())
                lines.append(cells.join(QStringLiteral(" | ")));
        }
    }
    return lines.join(QLatin1Char('\n')).trimmed();
}

bool isReadOnlyExplainKeyword(const QString &firstUpper) {
    return firstUpper == QLatin1String("SELECT") ||
           firstUpper == QLatin1String("WITH") ||
           firstUpper == QLatin1String("VALUES") ||
           firstUpper == QLatin1String("TABLE");
}

} // namespace

LiveExplainResponse runLiveExplainForCalibration(
    const LiveExplainRequest &request,
    const Cancellation &cancel) {
    LiveExplainResponse resp;
    QElapsedTimer timer;
    timer.start();
    const auto finish = [&]() {
        resp.elapsedMs = timer.elapsed();
        return resp;
    };

    try {
        if (cancel && cancel->load()) {
            resp.cancelled = true;
            return finish();
        }
        const QString trimmedSql = request.sql.trimmed();
        if (trimmedSql.isEmpty()) {
            resp.error = QStringLiteral("SQL 语句为空，无法执行实库 EXPLAIN");
            return finish();
        }
        const QByteArray bytes = trimmedSql.toUtf8();
        if (bytes.size() > 1024 * 1024) {
            resp.error = QStringLiteral("执行计划输入超过 1 MiB 上限");
            return finish();
        }

        const auto dialect = connectionScriptDialect(request.profile);
        const auto spans = sql::splitStatements(
            std::string_view(bytes.constData(), std::size_t(bytes.size())), dialect);
        if (spans.size() != 1 || spans.front().compound) {
            resp.error = QStringLiteral("请选中单条查询语句执行实库 EXPLAIN 校准");
            return finish();
        }
        const auto original = sql::statementSource(
            std::string_view(bytes.constData(), std::size_t(bytes.size())), spans.front(), dialect);
        const QString statement = QString::fromUtf8(original.data(), int(original.size()));
        const auto tokens = sql::lex(original, dialect);
        QString firstKw;
        for (const auto &tok : tokens.tokens) {
            const auto word = original.substr(tok.begin, tok.end - tok.begin);
            if (tok.kind == sql::TokenKind::Comment || word == "(")
                continue;
            firstKw = QString::fromUtf8(word.data(), qsizetype(word.size())).toUpper();
            break;
        }

        const bool readOnlyQuery = isReadOnlyExplainKeyword(firstKw);
        const DatabaseKind k = request.profile.driver;
        const bool tryAnalyze = request.analyze && readOnlyQuery &&
            (usesNativePostgres(k) || k == DatabaseKind::OpenGauss || isMySqlFamily(k));

        QueryLimits limits = request.limits;
        limits.maxBytes = qBound(qint64{1024}, static_cast<qint64>(limits.maxBytes), qint64{4 * 1024 * 1024});
        limits.maxCellBytes = int(qMin<qint64>(limits.maxBytes, 1024 * 1024));
        limits.maxRows = qBound(1, limits.maxRows, 10000);

        auto runEstimated = [&]() -> LiveExplainResponse {
            PlanRequestTrace trace;
            const QueryResult qr = readQueryPlan(
                request.profile, statement, limits, cancel, {}, request.schema, &trace);
            if (qr.cancelled) {
                resp.cancelled = true;
                return finish();
            }
            if (!qr.error.isEmpty()) {
                resp.error = qr.error;
                return finish();
            }
            resp.planText = flattenPlanResultToText(qr);
            resp.issuedCommand = trace.commands.join(QStringLiteral("; "));
            resp.usedAnalyze = false;
            resp.ok = !resp.planText.isEmpty();
            if (!resp.ok)
                resp.error = QStringLiteral("实库返回了空的执行计划结果");
            return finish();
        };

        if (!tryAnalyze)
            return runEstimated();

        if (k == DatabaseKind::MariaDB && advancesMariaDbSequence(original, tokens)) {
            resp.error = QStringLiteral("MariaDB 即使在估算或 ANALYZE 计划时也可能推进序列，此语句无法安全获取执行计划");
            return finish();
        }
        const bool isPg = usesNativePostgres(k) || k == DatabaseKind::OpenGauss;
        const bool isMariaDb = (k == DatabaseKind::MariaDB);
        const QString cmd = isPg
            ? (QStringLiteral("EXPLAIN (ANALYZE, FORMAT JSON, VERBOSE, COSTS) ") + statement)
            : isMariaDb
                ? (QStringLiteral("ANALYZE FORMAT=JSON ") + statement)
                : (QStringLiteral("EXPLAIN ANALYZE ") + statement);

        std::unique_ptr<Database> db = connectDatabase(request.profile);
        struct RollbackGuard {
            Database *conn = nullptr;
            ~RollbackGuard() {
                if (conn) {
                    try {
                        conn->transaction(TransactionAction::Rollback, cancellation());
                    } catch (...) {
                    }
                }
            }
        } rollbackGuard;

        applyQuerySchema(*db, request.profile, request.schema, cancel);
        db->setAutoCommit(false);
        rollbackGuard.conn = db.get();

        QueryResult qr = db->execute(cmd, limits, cancel);
        QString effectiveCmd = cmd;
        if (qr.cancelled || (cancel && cancel->load())) {
            resp.cancelled = true;
            return finish();
        }
        if (!qr.error.isEmpty() && isMariaDb) {
            // Older MariaDB versions (< 10.1) may not support ANALYZE FORMAT=JSON; try tabular ANALYZE first.
            const QString fallbackCmd = QStringLiteral("ANALYZE ") + statement;
            const QueryResult qr2 = db->execute(fallbackCmd, limits, cancel);
            if (qr2.cancelled || (cancel && cancel->load())) {
                resp.cancelled = true;
                return finish();
            }
            if (qr2.error.isEmpty()) {
                qr = qr2;
                effectiveCmd = fallbackCmd;
            }
        }
        if (!qr.error.isEmpty()) {
            // Older MySQL / incompatible server builds may not support EXPLAIN ANALYZE;
            // safely downgrade to estimated EXPLAIN in an isolated session.
            if (!isPg)
                return runEstimated();
            resp.error = qr.error;
            return finish();
        }
        resp.planText = flattenPlanResultToText(qr);
        resp.issuedCommand = effectiveCmd;
        resp.usedAnalyze = true;
        resp.ok = !resp.planText.isEmpty();
        if (!resp.ok)
            resp.error = QStringLiteral("实库 EXPLAIN ANALYZE 返回为空");
        return finish();
    } catch (const std::exception &e) {
        if (cancel && cancel->load())
            resp.cancelled = true;
        else
            resp.error = QString::fromUtf8(e.what());
        return finish();
    } catch (...) {
        resp.error = QStringLiteral("执行实库 EXPLAIN 时发生未知异常");
        return finish();
    }
}
} // namespace quesail
