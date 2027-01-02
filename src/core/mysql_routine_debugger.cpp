#include "mysql_routine_debugger.hpp"
#include "quesail/debug_why_not.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <future>
#include <thread>

namespace quesail {
namespace {
namespace compiler = sql::compiler;
constexpr int maxSourceBytes = 256 * 1024;
constexpr int maxCompiledBytes = 1024 * 1024;
constexpr int maxPoints = 512;
constexpr int maxVariables = 48;
constexpr int maxValueBytes = 128;
constexpr int maxEventBytes = 16 * 1024;
constexpr int maxTraceSteps = 500;
constexpr qint64 maxTraceBytes = 4 * 1024 * 1024;
constexpr int maxPeekRows = 50;
constexpr int maxPeekSqlBytes = 4096;
constexpr int maxPeekOutputBytes = 32768;
constexpr int maxPeekWaitMs = 10000;
constexpr int maxRunMilliseconds = 60000;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString text(std::string_view s) {
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

QString quote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::MySQL);
}

QString valueSql(const QVariant &value) {
    if (!value.isValid())
        return "NULL";
    const auto bytes = value.toString().toUtf8();
    if (bytes.size() > 4096)
        fail("单个调试参数最多 4 KB。");
    return "CONVERT(X'" + QString::fromLatin1(bytes.toHex()) +
           "' USING utf8mb4)";
}

QueryResult run(Database &db, const QString &statement,
                const Cancellation &cancel,
                QueryLimits limits = {1, maxEventBytes + 1024, maxEventBytes}) {
    if (cancel->load())
        fail("调试操作已停止。");
    auto result = db.executeDefinition(statement, limits, cancel);
    if (result.cancelled)
        fail("调试操作已停止。");
    if (!result.error.isEmpty())
        fail(result.error);
    return result;
}

const QVector<QVariant> firstRow(const QueryResult &result) {
    if (result.rows.size() != 1 || result.truncated || result.cellTruncated)
        fail("测试库未返回完整的调试状态。");
    return result.rows.front();
}

struct Capture {
    DebugVariable variable;
    bool binary;
};

struct Point {
    int line;
    QVector<Capture> captures;
};

struct PendingCall {
    std::size_t offset = 0;
    QStringList values;
};

QString validateMySqlCondition(int lineNo, const QString &raw) {
    const QString cond = raw.trimmed();
    if (cond.isEmpty())
        return QStringLiteral("1");
    if (cond.toUtf8().size() > 1024)
        fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：条件超过 1 KB。")).arg(lineNo));
    static const QSet<QString> forbidden = {
        QStringLiteral("INTO"),   QStringLiteral("OUTFILE"), QStringLiteral("DUMPFILE"),
        QStringLiteral("SLEEP"),  QStringLiteral("CALL"),    QStringLiteral("DO"),
        QStringLiteral("SELECT"), QStringLiteral("INSERT"),  QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"), QStringLiteral("DROP"),    QStringLiteral("ALTER"),
        QStringLiteral("CREATE"), QStringLiteral("SET"),     QStringLiteral("LOCK"),
        QStringLiteral("SIGNAL")};
    const auto bytes = cond.toUtf8();
    const std::string text(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto lexed = sql::lex(text, sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty())
        fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：词法错误。")).arg(lineNo));
    for (const auto &tok : lexed.tokens) {
        const auto spelling =
            QString::fromUtf8(bytes.constData() + static_cast<int>(tok.begin),
                              static_cast<int>(tok.end - tok.begin));
        if (tok.kind == sql::TokenKind::Comment)
            fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：不允许包含注释。")).arg(lineNo));
        if (spelling == QLatin1String(";"))
            fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：不允许包含分号。")).arg(lineNo));
        if (spelling.toCaseFolded().startsWith(QLatin1String("@nd_dbg_")))
            fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：不允许访问保留前缀 @nd_dbg_。")).arg(lineNo));
        if (tok.kind == sql::TokenKind::Word && forbidden.contains(spelling.toUpper()))
            fail(quesail::trText(QStringLiteral("第 %1 行断点条件无效：不允许使用关键字 %2。")).arg(lineNo).arg(spelling));
    }
    return cond;
}


bool breakpointMatchesRoutine(const DebugBreakpoint &b, const QString &routine,
                              const QString &schema, const QString &sourceKey) {
    if (b.routine != routine)
        return false;
    if (b.schema == schema)
        return true;
    return (b.schema.isEmpty() || schema.isEmpty()) &&
           !sourceKey.isEmpty() && b.key == sourceKey;
}

QMap<int, DebugLineProfile> parseLineProfileJson(
    const QByteArray &jsonBytes, const QVector<Point> &points,
    int pendingPoint = 0, qint64 pendingMicros = 0) {
    QMap<int, DebugLineProfile> stats;
    const auto doc = QJsonDocument::fromJson(jsonBytes);
    if (doc.isObject()) {
        const auto obj = doc.object();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key();
            if (!k.startsWith(QLatin1Char('p')))
                continue;
            bool ok = false;
            const int pt = k.mid(1).toInt(&ok);
            if (!ok || pt < 1 || pt > int(points.size()))
                continue;
            const auto arr = it.value().toArray();
            if (arr.size() < 2)
                continue;
            const int lineNo = points.at(pt - 1).line;
            auto &entry = stats[lineNo];
            entry.hitCount += qMax(0, arr.at(0).toInt());
            entry.totalMicros += qMax<qint64>(0, quesail::jsonInteger(arr.at(1)));
        }
    }
    if (pendingPoint >= 1 && pendingPoint <= int(points.size())) {
        const int lineNo = points.at(pendingPoint - 1).line;
        auto &entry = stats[lineNo];
        entry.hitCount += 1;
        entry.totalMicros += qMax<qint64>(0, pendingMicros);
    }
    return stats;
}

struct Plan {
    QString definition;
    QVector<Point> points;
    int parameters = 0;
    bool function = false;
};

class Instrumentation {
  public:
    Instrumentation(const DebugStart &start, QString procedure, QString hook, DatabaseKind driver,
                    const Cancellation &cancel)
        : source_(start.definition.sql.toUtf8()),
          procedure_(std::move(procedure)), hook_(std::move(hook)) {
        if (source_.isEmpty() || source_.size() > maxSourceBytes)
            fail("请读取完整的例程定义（上限 256 KB）。");
        const auto modes = start.definition.sqlMode.split(',');
        compiler::LanguageOptions options;
        const bool maria = driver == DatabaseKind::MariaDB;
        if (maria && modes.contains("ORACLE"))
            fail("MariaDB 测试副本目前支持 SQL/PSM 例程。Oracle 模式可使用辅助调试。");
        options.mysqlAnsiQuotes = modes.contains("ANSI_QUOTES");
        options.mysqlNoBackslashEscapes =
            modes.contains("NO_BACKSLASH_ESCAPES");
        options.mysqlPipesAsConcat = modes.contains("PIPES_AS_CONCAT");
        if (maria && !start.definition.sqlMode.isEmpty())
            options.mariaDbStrictMode = modes.contains("STRICT_ALL_TABLES") || modes.contains("STRICT_TRANS_TABLES");
        options.mysqlIgnoreSpace = modes.contains("IGNORE_SPACE");
        options.shouldStop = [cancel] { return cancel->load(); };
        // The lightweight lexer is used only for detecting constructs whose
        // semantics are affected by instrumentation. Insertion offsets come
        // from the dialect compiler, never from splitting on semicolons.
        if (options.mysqlAnsiQuotes || options.mysqlNoBackslashEscapes)
            fail("测试副本暂不支持 ANSI_QUOTES 或 NO_BACKSLASH_ESCAPES 例程。");
        const std::string source(source_.constData(),
                                 static_cast<size_t>(source_.size()));
        for (const auto &token : sql::lex(source, sql::Dialect::MySQL).tokens) {
            const auto spelling = text(std::string_view(source).substr(
                token.begin, token.end - token.begin));
            if (token.kind == sql::TokenKind::Comment &&
                spelling.startsWith("/*!"))
                reject(token.begin, "MySQL 可执行注释");
            if (token.kind == sql::TokenKind::Word &&
                unsupportedFunctions().contains(spelling.toUpper()))
                reject(token.begin, spelling);
        }
        auto compiled =
            compiler::compileRoutine(maria ? compiler::Dialect::MariaDB : compiler::Dialect::MySQL, source, options);
        if (!compiled.ok()) {
            if (cancel->load())
                fail("调试操作已停止。");
            if (!compiled.diagnostics.empty()) {
                const auto &diagnostic = compiled.diagnostics.front();
                reject(diagnostic.range.begin, text(diagnostic.message));
            }
            fail("无法分析 MySQL 例程定义。");
        }
        model_ = compiler::extractMysqlDebugRoutinePlan(compiled, source);
        if (model_.isTriggerOrEvent || model_.parameterOrigins.size() > maxVariables ||
            model_.isFunction != (start.definition.node.kind == "function"))
            fail("测试副本支持最多 48 个参数的 MySQL 存储函数和存储过程。");
        if (model_.isFunction) {
            // Names must not shadow any local variable or source label.
            const auto folded = QString::fromUtf8(source_).toCaseFolded();
            for (int i = 0; i <= maxPoints; ++i) {
                returnValue_ = "nd_dbg_ret" + QString::number(i);
                returnBlock_ = "nd_dbg_end" + QString::number(i);
                if (!folded.contains(returnValue_) && !folded.contains(returnBlock_)) break;
                if (i == maxPoints) fail("无法分配例程测试副本的内部名称。");
            }
        }
    }

    Plan build(const QVector<DebugBreakpoint> &breakpoints = {},
               const QString &routine = {}, const QString &schema = {},
               const QString &sourceKey = {}) {
        using PointKind = compiler::MysqlDebugStatementPoint::Kind;
        for (const auto &st : model_.statements) {
            switch (st.kind) {
            case PointKind::RejectSessionVarSet:
                reject(st.origin.begin, "调试器保留 @nd_dbg_* 会话变量前缀");
                break;
            case PointKind::RejectInvalidReturn:
                reject(st.origin.begin, "无法确定函数返回表达式");
                break;
            case PointKind::RejectUnsupportedStmt:
                reject(st.origin.begin,
                       "该例程语句暂不支持（含游标、异常处理和诊断区操作）");
                break;
            case PointKind::Sql: {
                static const QRegularExpression allowed(
                    "^\\s*(SELECT|INSERT|UPDATE|DELETE|WITH|REPLACE|DO|CALL)\\b",
                    QRegularExpression::CaseInsensitiveOption);
                const auto statement = slice(st.origin);
                if (!allowed.match(statement).hasMatch())
                    reject(st.origin.begin,
                           "当前版本支持查询、常规 DML 和子过程调用，事务控制、DDL 和动态 SQL 暂不支持");
                static const QRegularExpression external(
                    "\\b(?:OUTFILE|DUMPFILE)\\b",
                    QRegularExpression::CaseInsensitiveOption);
                if (external.match(statement).hasMatch())
                    reject(st.origin.begin, "写入服务器文件");
                addPoint(st);
                break;
            }
            case PointKind::Return:
                addPoint(st);
                edits_.push_back({st.origin.begin, st.expression.end,
                    ("SET " + quote(returnValue_) + " = " + slice(st.expression) +
                        "; LEAVE " + quote(returnBlock_)).toUtf8()});
                break;
            case PointKind::Normal:
                addPoint(st);
                break;
            }
        }
        if (points_.isEmpty())
            fail("例程没有可设置断点的语句。");

        // Snap enabled breakpoints for this routine onto executable points for pushdown.
        QHash<int, QVector<DebugBreakpoint>> lineBps;
        for (auto b : breakpoints) {
            if (!b.enabled || !breakpointMatchesRoutine(b, routine, schema, sourceKey))
                continue;
            int snapped = -1;
            const bool exact = std::any_of(
                points_.cbegin(), points_.cend(),
                [&](const auto &p) { return p.line == b.line; });
            if (exact) {
                snapped = b.line;
            } else {
                for (const auto &p : points_) {
                    if (p.line >= b.line && (snapped < 0 || p.line < snapped))
                        snapped = p.line;
                }
            }
            if (snapped > 0)
                lineBps[snapped].push_back(std::move(b));
        }

        for (int i = 0; i < int(points_.size()); ++i) {
            const int ptNo = i + 1;
            const int ln = points_.at(i).line;
            const auto &matched = lineBps.value(ln);
            QString condExpr = QStringLiteral("1");
            int hitTarget = 0;
            int isLogpoint = 0;
            if (!matched.isEmpty()) {
                bool allCond = true;
                QStringList conds;
                bool allLog = true;
                for (const auto &b : matched) {
                    if (b.condition.trimmed().isEmpty()) {
                        allCond = false;
                    } else {
                        conds << QStringLiteral("(") + validateMySqlCondition(ln, b.condition) + QStringLiteral(")");
                    }
                    if (b.logMessage.trimmed().isEmpty())
                        allLog = false;
                }
                if (allCond && !conds.isEmpty())
                    condExpr = conds.join(QStringLiteral(" OR "));
                if (matched.size() == 1 && matched.front().hitCount > 0)
                    hitTarget = matched.front().hitCount;
                isLogpoint = allLog ? 1 : 0;
            }
            const auto call =
                "CALL " + hook_ + "(" + QString::number(ptNo) + ", JSON_ARRAY(" +
                pendingCalls_.at(i).values.join(",") + "), IF((" + condExpr +
                "), 1, 0), " + QString::number(hitTarget) + ", " +
                QString::number(isLogpoint) + "); ";
            edits_.push_back({pendingCalls_.at(i).offset,
                              pendingCalls_.at(i).offset, call.toUtf8()});
        }

        QStringList parameters;
        for (const auto &origin : model_.parameterOrigins)
            parameters << slice(origin).trimmed();
        if (model_.isFunction) {
            const auto type = slice(model_.resultTypeOrigin).trimmed();
            if (type.isEmpty() || type.contains(';')) fail("未能读取完整的函数返回类型。");
            parameters << "OUT " + quote(returnValue_) + " " + type;
        }
        auto body =
            source_.mid(static_cast<int>(model_.rootBodyOrigin.begin),
                        static_cast<int>(model_.rootBodyOrigin.end - model_.rootBodyOrigin.begin));
        std::stable_sort(edits_.begin(), edits_.end(), [](const auto& a, const auto& b) {
            if (a.begin != b.begin) return a.begin < b.begin;
            return a.end < b.end;
        });
        for (auto it = edits_.crbegin(); it != edits_.crend(); ++it)
            body.replace(static_cast<int>(it->begin - model_.rootBodyOrigin.begin),
                         static_cast<int>(it->end - it->begin), it->text);
        const auto rootText = slice(model_.rootBodyOrigin);
        // Single-statement procedures have a synthetic block in the AST.
        const bool compound =
            rootText.startsWith("BEGIN", Qt::CaseInsensitive) ||
            model_.rootScopeHasLabel;
        if (model_.isFunction)
            body = quote(returnBlock_).toUtf8() + ": BEGIN\n" + body +
                   (body.trimmed().endsWith(';') ? "\n" : ";\n") +
                   "SIGNAL SQLSTATE '2F005' SET MESSAGE_TEXT='Stored function ended without RETURN';\nEND " +
                   quote(returnBlock_).toUtf8();
        else if (!compound)
            body = "BEGIN\n" + body +
                   (body.trimmed().endsWith(';') ? "\nEND" : ";\nEND");
        auto definition = "CREATE PROCEDURE " + procedure_ + "(" +
                          parameters.join(", ") + ") SQL SECURITY INVOKER\n" +
                          QString::fromUtf8(body);
        if (definition.toUtf8().size() > maxCompiledBytes)
            fail("测试副本 SQL 超过 1 MB。");
        return {std::move(definition), std::move(points_),
                static_cast<int>(model_.parameterOrigins.size()), model_.isFunction};
    }

  private:
    QByteArray source_;
    QString procedure_, hook_, returnValue_, returnBlock_;
    compiler::MysqlDebugRoutinePlan model_;
    QVector<Point> points_;
    QVector<PendingCall> pendingCalls_;
    struct Edit { std::size_t begin, end; QByteArray text; };
    std::vector<Edit> edits_;

    static const QSet<QString> &unsupportedFunctions() {
        static const QSet<QString> functions = {
            "ROW_COUNT",     "FOUND_ROWS",        "SQL_CALC_FOUND_ROWS",
            "WARNING_COUNT", "ERROR_COUNT",       "GET_LOCK",
            "RELEASE_LOCK",  "RELEASE_ALL_LOCKS", "IS_FREE_LOCK",
            "IS_USED_LOCK"};
        return functions;
    }
    QString slice(compiler::SourceRange range) const {
        return QString::fromUtf8(source_.constData() + range.begin,
                                 static_cast<int>(range.end - range.begin));
    }
    int line(std::size_t offset) const {
        const auto end =
            source_.cbegin() +
            std::min(offset, static_cast<std::size_t>(source_.size()));
        return 1 + static_cast<int>(std::count(source_.cbegin(), end, '\n'));
    }
    [[noreturn]] void reject(std::size_t offset, const QString &reason) const {
        fail(quesail::trText(QString("第 %1 行暂不能生成测试副本：%2"))
                 .arg(line(offset))
                 .arg(reason));
    }

    void addPoint(const compiler::MysqlDebugStatementPoint &st) {
        if (points_.size() >= maxPoints)
            fail("测试副本最多支持 512 个可执行位置。");
        Point entry{line(st.origin.begin), {}};
        QSet<QString> captured;
        QStringList values;
        for (const auto &var : st.visibleVars) {
            auto name = text(var.name);
            if (captured.contains(name.toCaseFolded()))
                continue;
            captured.insert(name.toCaseFolded());
            if (entry.captures.size() >= maxVariables)
                reject(st.origin.begin, "当前作用域超过 48 个变量");
            DebugVariable variable;
            variable.name = name;
            variable.type = slice(var.typeOrigin);
            variable.parameter = var.isParameter;
            const auto type = variable.type.toUpper();
            const bool binary =
                type.contains("BINARY") || type.contains("BLOB") ||
                type.startsWith("BIT") || type.startsWith("GEOMETRY");
            entry.captures.push_back({std::move(variable), binary});
            const auto bytes =
                binary ? "CAST(" + quote(name) + " AS BINARY)"
                       : "CONVERT(" + quote(name) + " USING utf8mb4)";
            const auto encoded = "TO_BASE64(LEFT(CAST(" + bytes +
                                 " AS BINARY)," +
                                 QString::number(maxValueBytes) + "))";
            values << "JSON_ARRAY(" + encoded + ", OCTET_LENGTH(" + bytes +
                          ")>" + QString::number(maxValueBytes) + ")";
        }
        points_ << std::move(entry);
        pendingCalls_.push_back({st.origin.begin, std::move(values)});
    }
};

QString validateMySqlPeekSql(const QString &raw) {
    const QString sql = raw.trimmed();
    if (sql.isEmpty())
        fail("请输入只读 SELECT 查询语句。");
    if (sql.toUtf8().size() > maxPeekSqlBytes)
        fail("透视查询超过 4 KB 上限。");
    static const QSet<QString> forbidden = {
        QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
        QStringLiteral("REPLACE"), QStringLiteral("DROP"), QStringLiteral("ALTER"),
        QStringLiteral("CREATE"), QStringLiteral("TRUNCATE"), QStringLiteral("CALL"),
        QStringLiteral("DO"), QStringLiteral("SET"), QStringLiteral("INTO"),
        QStringLiteral("OUTFILE"), QStringLiteral("DUMPFILE"), QStringLiteral("LOCK"),
        QStringLiteral("SLEEP"), QStringLiteral("FOR")};
    const QByteArray bytes = sql.toUtf8();
    const std::string src(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto lexed = sql::lex(src, sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty() || lexed.tokens.empty())
        fail("透视查询词法无效。");
    bool checkedHead = false;
    for (const auto &tok : lexed.tokens) {
        const QString spelling =
            QString::fromUtf8(bytes.constData() + static_cast<int>(tok.begin),
                              static_cast<int>(tok.end - tok.begin));
        if (tok.kind == sql::TokenKind::Comment)
            fail("透视查询不允许包含注释。");
        if (spelling == QLatin1String(";"))
            fail("透视查询只允许单条语句，请勿包含分号。");
        if (spelling.toCaseFolded().startsWith(QLatin1String("@nd_dbg_")))
            fail("透视查询不允许访问保留前缀 @nd_dbg_。");
        const QString upper = spelling.toUpper();
        if (!checkedHead) {
            checkedHead = true;
            if (tok.kind != sql::TokenKind::Word ||
                (upper != QLatin1String("SELECT") && upper != QLatin1String("WITH"))) {
                fail("透视查询仅允许只读 SELECT 或 WITH 查询。");
            }
        }
        if (tok.kind == sql::TokenKind::Word && forbidden.contains(upper))
            fail(quesail::trText(QStringLiteral("透视查询不允许使用关键字 %1。")).arg(spelling));
    }
    return sql;
}

QString helperSql(const QString &name, const QString &mailbox) {
    // NOW() can be fixed for the duration of CALL. Counting quiet polls
    // against a heartbeat serial also works on servers with sysdate-is-now.
    return "CREATE PROCEDURE " + name +
           "(IN point_no INT, IN snapshot_bytes VARBINARY(16384), "
           "IN cond_ok TINYINT, IN hit_target INT, IN is_logpoint TINYINT) "
           "SQL SECURITY INVOKER\n"
           "hook_body: BEGIN\n"
           "  DECLARE seen BIGINT DEFAULT -1;\n"
           "  DECLARE pulse BIGINT;\n"
           "  DECLARE quiet_checks INT DEFAULT 0;\n"
           "  DECLARE released, end_run, in_step, want_peek, peek_failed BOOLEAN DEFAULT FALSE;\n"
           "  DECLARE p_seq BIGINT DEFAULT 0;\n"
           "  DECLARE p_sql VARBINARY(4096);\n"
           "  DECLARE peek_msg VARCHAR(1024) DEFAULT '';\n"
           "  DECLARE now_ts DATETIME(6) DEFAULT SYSDATE(6);\n"
           "  DECLARE cur_hits INT DEFAULT 0;\n"
           "  DECLARE prev_hits INT DEFAULT 0;\n"
           "  DECLARE prev_us BIGINT DEFAULT 0;\n"
           "  IF @nd_dbg_prev_pt > 0 AND @nd_dbg_prev_ts IS NOT NULL THEN\n"
           "    SET @nd_dbg_prof = COALESCE(@nd_dbg_prof, JSON_OBJECT());\n"
           "    SET prev_hits = COALESCE(CAST(JSON_UNQUOTE(JSON_EXTRACT(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt, '[0]'))) AS SIGNED), 0) + 1;\n"
           "    SET prev_us = COALESCE(CAST(JSON_UNQUOTE(JSON_EXTRACT(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt, '[1]'))) AS SIGNED), 0) + GREATEST(0, TIMESTAMPDIFF(MICROSECOND, @nd_dbg_prev_ts, now_ts));\n"
           "    SET @nd_dbg_prof = JSON_SET(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt), JSON_ARRAY(prev_hits, prev_us));\n"
           "  END IF;\n"
           "  SET @nd_dbg_hits = COALESCE(@nd_dbg_hits, JSON_OBJECT());\n"
           "  SET cur_hits = COALESCE(CAST(JSON_UNQUOTE(JSON_EXTRACT(@nd_dbg_hits, CONCAT('$.p', point_no))) AS SIGNED), 0) + 1;\n"
           "  SET @nd_dbg_hits = JSON_SET(@nd_dbg_hits, CONCAT('$.p', point_no), cur_hits);\n"
           "  SELECT step_mode INTO in_step FROM " + mailbox + ";\n"
           "  IF NOT in_step AND (cond_ok = 0 OR (hit_target > 0 AND cur_hits <> hit_target)) THEN\n"
           "    SET @nd_dbg_prev_pt = point_no, @nd_dbg_prev_ts = SYSDATE(6);\n"
           "    LEAVE hook_body;\n"
           "  END IF;\n"
           "  UPDATE " +
           mailbox +
           " SET event_id=event_id+1, point=point_no, payload=snapshot_bytes;\n"
           "  debug_wait: LOOP\n"
           "    SELECT heartbeat, acknowledged=event_id, stopped, peek_seq>peek_ack, peek_seq, peek_sql "
           "INTO pulse, released, end_run, want_peek, p_seq, p_sql FROM " +
           mailbox +
           ";\n"
           "    IF want_peek THEN\n"
           "      SET peek_failed = FALSE, peek_msg = '', @nd_dbg_peek_out = NULL;\n"
           "      BEGIN\n"
           "        DECLARE CONTINUE HANDLER FOR SQLEXCEPTION BEGIN\n"
           "          GET DIAGNOSTICS CONDITION 1 peek_msg = MESSAGE_TEXT;\n"
           "          SET peek_failed = TRUE;\n"
           "        END;\n"
           "        SET @nd_dbg_peek_sql = CONVERT(p_sql USING utf8mb4);\n"
           "        PREPARE nd_dbg_pk FROM @nd_dbg_peek_sql;\n"
           "        EXECUTE nd_dbg_pk;\n"
           "        DEALLOCATE PREPARE nd_dbg_pk;\n"
           "      END;\n"
           "      UPDATE " + mailbox +
           " SET peek_ack=p_seq, peek_out=IF(peek_failed, NULL, LEFT(CAST(@nd_dbg_peek_out AS BINARY), 32768)), "
           "peek_err=IF(peek_failed, LEFT(CAST(peek_msg AS BINARY), 1024), NULL);\n"
           "      SET quiet_checks = 0;\n"
           "    END IF;\n"
           "    IF released OR end_run OR quiet_checks>=2250 THEN LEAVE "
           "debug_wait; END IF;\n"
           "    SET quiet_checks=IF(pulse=seen, quiet_checks+1, 0), "
           "seen=pulse;\n"
           "    DO SLEEP(0.02);\n"
           "  END LOOP;\n"
           "  IF NOT released OR end_run THEN\n"
           "    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='Quesail test debug "
           "paused without a controller';\n"
           "  END IF;\n"
           "  SET @nd_dbg_prev_pt = point_no, @nd_dbg_prev_ts = SYSDATE(6);\n"
           "END";
}
QString recordHelperSql(const QString &name, const QString &mailbox) {
    return "CREATE PROCEDURE " + name +
           "(IN point_no INT, IN snapshot_bytes VARBINARY(16384), "
           "IN cond_ok TINYINT, IN hit_target INT, IN is_logpoint TINYINT) "
           "SQL SECURITY INVOKER\n"
           "BEGIN\n"
           "  DECLARE now_ts DATETIME(6) DEFAULT SYSDATE(6);\n"
           "  DECLARE prev_hits INT DEFAULT 0;\n"
           "  DECLARE prev_us BIGINT DEFAULT 0;\n"
           "  IF @nd_dbg_prev_pt > 0 AND @nd_dbg_prev_ts IS NOT NULL THEN\n"
           "    SET @nd_dbg_prof = COALESCE(@nd_dbg_prof, JSON_OBJECT());\n"
           "    SET prev_hits = COALESCE(CAST(JSON_UNQUOTE(JSON_EXTRACT(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt, '[0]'))) AS SIGNED), 0) + 1;\n"
           "    SET prev_us = COALESCE(CAST(JSON_UNQUOTE(JSON_EXTRACT(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt, '[1]'))) AS SIGNED), 0) + GREATEST(0, TIMESTAMPDIFF(MICROSECOND, @nd_dbg_prev_ts, now_ts));\n"
           "    SET @nd_dbg_prof = JSON_SET(@nd_dbg_prof, CONCAT('$.p', @nd_dbg_prev_pt), JSON_ARRAY(prev_hits, prev_us));\n"
           "  END IF;\n"
           "  IF (SELECT COUNT(*) FROM " + mailbox + ") < " +
           QString::number(maxTraceSteps) + " THEN\n"
           "    INSERT INTO " + mailbox +
           " (point, payload) VALUES (point_no, snapshot_bytes);\n"
           "  END IF;\n"
           "  SET @nd_dbg_prev_pt = point_no, @nd_dbg_prev_ts = SYSDATE(6);\n"
           "END";
}
} // namespace

struct MySqlRoutineDebugger::Impl {
    ConnectionProfile profile;
    DebugSession::Factory factory;
    std::unique_ptr<Database> control;
    DebugSnapshot snapshot;
    QVector<DebugBreakpoint> breakpoints;
    Plan plan;
    QString copy, hook, mailbox, serverUuid;
    bool ready = false, hasMailbox = false, hasHook = false, hasCopy = false;
    qlonglong event = 0;
    qlonglong peekSeq = 0;
    unsigned long long targetId = 0;
    Cancellation targetCancel;
    std::thread target;
    struct Execution {
        QString error, output;
        QByteArray profileJson;
        int pendingPoint = 0;
        qint64 pendingMicros = 0;
        QVector<QPair<int, QByteArray>> recordedTrace;
    };
    std::future<Execution> result;

    void stale() {
        for (auto &variable : snapshot.variables)
            variable.stale = true;
    }

    void cleanup(bool abort) {
        auto bestEffort = [this](const QString &sql) {
            try {
                run(*control, sql, cancellation());
                return true;
            } catch (...) {
                return false;
            }
        };
        if (abort && target.joinable()) {
            if (control && control->healthy()) {
                bestEffort("UPDATE " + mailbox + " SET stopped=1");
                if (targetId)
                    bestEffort("KILL QUERY " + QString::number(targetId));
            }
            targetCancel->store(true);
        }
        if (target.joinable())
            target.join();
        targetId = 0;
        auto drop = [&](bool &created, const QString &sql) {
            if (created && control && bestEffort(sql))
                created = false;
        };
        if ((!control || !control->healthy()) &&
            (hasCopy || hasHook || hasMailbox)) {
            control.reset();
            try {
                auto next = factory(profile);
                const auto identity = firstRow(
                    run(*next, "SELECT " + mySqlServerIdentityExpression(profile.driver), cancellation()));
                if (identity.value(0).toString() == serverUuid) {
                    run(*next, "SET SESSION lock_wait_timeout=3",
                        cancellation());
                    control = std::move(next);
                }
            } catch (...) {
            }
        }
        drop(hasCopy, "DROP PROCEDURE IF EXISTS " + copy);
        drop(hasHook, "DROP PROCEDURE IF EXISTS " + hook);
        drop(hasMailbox, "DROP TABLE IF EXISTS " + mailbox);
        if (hasCopy || hasHook || hasMailbox) {
            snapshot.output = "清理测试副本失败，请在测试库清理以下对象：";
            if (hasCopy)
                snapshot.output += "\nDROP PROCEDURE IF EXISTS " + copy + ";";
            if (hasHook)
                snapshot.output += "\nDROP PROCEDURE IF EXISTS " + hook + ";";
            if (hasMailbox)
                snapshot.output += "\nDROP TABLE IF EXISTS " + mailbox + ";";
        } else {
            snapshot.output.clear();
        }
        control.reset();
        ready = false;
    }

    DebugSnapshot failure(const QString &error) {
        snapshot.state = DebugState::Error;
        snapshot.error = error;
        stale();
        cleanup(true);
        return snapshot;
    }

    void resume(const Cancellation &cancel, bool stepMode = false) {
        run(*control,
            "UPDATE " + mailbox + " SET acknowledged=" +
                QString::number(event) + ", step_mode=" +
                (stepMode ? "1" : "0") + ", heartbeat=heartbeat+1",
            cancel);
    }

    void capture(int point, const QByteArray &payload) {
        if (point < 1 || point > plan.points.size())
            fail("测试副本返回了无效的暂停位置。");
        const auto &where = plan.points[point - 1];
        const auto json = QJsonDocument::fromJson(payload);
        if (!json.isArray() || json.array().size() != where.captures.size())
            fail("测试副本返回了无效的变量快照。");
        const auto old = std::move(snapshot.variables);
        snapshot.variables.clear();
        for (int j = 0; j < where.captures.size(); ++j) {
            const auto &capture = where.captures[j];
            auto variable = capture.variable;
            const auto item = json.array().at(j).toArray();
            variable.isNull = item.at(0).isNull();
            if (!variable.isNull) {
                const auto bytes =
                    QByteArray::fromBase64(item.at(0).toString().toLatin1());
                variable.value = capture.binary
                                     ? "0x" + QString::fromLatin1(bytes.toHex())
                                     : QString::fromUtf8(bytes);
                if (item.at(1).toInt() != 0 || item.at(1).toBool())
                    variable.value += "…";
            }
            const auto prior =
                std::find_if(old.cbegin(), old.cend(), [&](const auto &before) {
                    return before.name == variable.name &&
                           before.type == variable.type;
                });
            variable.changed =
                prior != old.cend() && (prior->isNull != variable.isNull ||
                                        prior->value != variable.value);
            snapshot.variables << std::move(variable);
        }
        snapshot.line = where.line;
        snapshot.frames = {{0, where.line, snapshot.routine, snapshot.schema, snapshot.sourceKey, {}}};
        snapshot.state = DebugState::Paused;
    }

    bool matchesRoutine(const DebugBreakpoint &b) const {
        return breakpointMatchesRoutine(b, snapshot.routine, snapshot.schema,
                                        snapshot.sourceKey);
    }

    void normalizeBreakpoints(QVector<DebugBreakpoint> points) {
        if (!plan.points.isEmpty()) {
            for (auto &b : points) {
                if (!b.enabled || !matchesRoutine(b))
                    continue;
                const bool exact = std::any_of(
                    plan.points.cbegin(), plan.points.cend(),
                    [&](const auto &p) { return p.line == b.line; });
                if (exact)
                    continue;
                int snapped = -1;
                for (const auto &p : plan.points) {
                    if (p.line >= b.line && (snapped < 0 || p.line < snapped))
                        snapped = p.line;
                }
                b.line = snapped;
            }
        }
        QSet<QString> seenSnapped;
        QVector<DebugBreakpoint> deduped;
        for (const auto &b : points) {
            if (!plan.points.isEmpty() && b.enabled && matchesRoutine(b) &&
                b.line <= 0)
                continue;
            const QString key = QStringLiteral("%1:%2:%3:%4")
                                    .arg(b.schema, b.routine, b.key)
                                    .arg(b.line);
            if (!seenSnapped.contains(key)) {
                seenSnapped.insert(key);
                deduped.push_back(b);
            }
        }
        breakpoints = std::move(deduped);
    }

    void mergeExecutionProfile(const Execution &finished) {
        const auto parsed = parseLineProfileJson(
            finished.profileJson, plan.points, finished.pendingPoint,
            finished.pendingMicros);
        if (!parsed.isEmpty())
            snapshot.lineStats = parsed;
    }

    DebugSnapshot wait(bool singleStep, const Cancellation &cancel) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (!cancel->load() && elapsed.elapsed() < maxRunMilliseconds) {
            if (result.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
                const auto finished = result.get();
                mergeExecutionProfile(finished);
                snapshot.state =
                    finished.error.isEmpty() ? DebugState::Finished : DebugState::Error;
                snapshot.error = finished.error;
                stale();
                cleanup(false);
                if (!finished.output.isEmpty()) {
                    if (!snapshot.output.isEmpty()) snapshot.output += '\n';
                    snapshot.output += finished.output;
                }
                return snapshot;
            }
            const auto row = firstRow(
                run(*control, "SELECT event_id, point, payload FROM " + mailbox,
                    cancel));
            const auto next = row.value(0).toLongLong();
            if (next > event) {
                event = next;
                const auto point = row.value(1).toInt();
                if (point < 1 || point > plan.points.size())
                    fail("测试副本返回了无效的暂停位置。");
                snapshot.line = plan.points[point - 1].line;
                snapshot.lineStats[snapshot.line].hitCount += 1;
                QVector<DebugBreakpoint> matchedBps;
                for (const auto &b : breakpoints) {
                    if (b.enabled && b.line == snapshot.line && matchesRoutine(b))
                        matchedBps.push_back(b);
                }
                if (singleStep) {
                    capture(point, row.value(2).toByteArray());
                    return snapshot;
                }
                if (!matchedBps.isEmpty()) {
                    capture(point, row.value(2).toByteArray());
                    bool allLogpoints = true;
                    QStringList logLines;
                    for (const auto &b : matchedBps) {
                        if (b.logMessage.trimmed().isEmpty()) {
                            allLogpoints = false;
                        } else {
                            logLines << formatDebugLogpointLine(
                                snapshot.line, b.logMessage, snapshot.variables);
                        }
                    }
                    if (!logLines.isEmpty()) {
                        if (!snapshot.output.isEmpty()) snapshot.output += '\n';
                        snapshot.output += logLines.join(QLatin1Char('\n'));
                    }
                    if (!allLogpoints)
                        return snapshot;
                }
                resume(cancel, false);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        fail(cancel->load() ? "调试操作已停止。"
                            : "测试副本执行超过 60 秒，已停止。");
    }
};

MySqlRoutineDebugger::MySqlRoutineDebugger(ConnectionProfile profile,
                                           DebugSession::Factory factory)
    : impl_(std::make_unique<Impl>()) {
    profile.advanced.initialSql.clear();
    profile.advanced.readTimeout = 8;
    impl_->profile = std::move(profile);
    impl_->factory = std::move(factory);
}

MySqlRoutineDebugger::~MySqlRoutineDebugger() {
    try {
        impl_->cleanup(true);
    } catch (...) {
    }
}

DebugCapabilities MySqlRoutineDebugger::inspect(const CatalogNode &node,
                                                const Cancellation &cancel) {
    auto &d = *impl_;
    DebugCapabilities capabilities;
    capabilities.level = DebugLevel::Limited;
    capabilities.backend = DebugBackend::MySqlTestCopy;
    const bool maria = d.profile.driver == DatabaseKind::MariaDB;
    const bool oceanBase = d.profile.driver == DatabaseKind::OceanBase;
    const bool polarX = d.profile.driver == DatabaseKind::PolarDbX ||
                        d.profile.driver == DatabaseKind::PolarDbXStandard;
    const bool singleSessionReplay =
        mySqlCopyRequiresSingleSessionReplay(d.profile.driver);
    const QString product = databaseKindName(d.profile.driver);
    if (d.profile.database.trimmed().isEmpty() && !node.database.trimmed().isEmpty())
        d.profile.database = node.database.trimmed();
    capabilities.summary =
        singleSessionReplay
            ? quesail::trText(QStringLiteral("内置单会话插桩回放 · %1 · %2 / %3"))
                  .arg(product, d.profile.name, d.profile.database)
            : quesail::trText(QStringLiteral("内置插桩调试 · %1 · %2 / %3"))
                  .arg(product, d.profile.name, d.profile.database);
    const QSet<QString> systemDatabases = {"mysql", "sys", "information_schema",
                                           "performance_schema"};
    const bool eligible =
        !systemDatabases.contains(d.profile.database.toLower()) &&
        isRoutineObject(node.kind) && supportsMySqlTestCopy(d.profile.driver) &&
        !d.profile.database.trimmed().isEmpty() && !d.profile.readOnly &&
        !d.profile.http.enabled;
    capabilities.checks.push_back(
        {"调试连接",
         eligible ? (singleSessionReplay
                         ? quesail::trText(QStringLiteral("将在独立事务中自动创建并清理临时调试对象（单会话回放模式）。"))
                         : quesail::trText(QStringLiteral("将在独立事务中自动创建并清理临时调试对象。")))
                  : quesail::trText(QStringLiteral("当前连接只读、为 HTTP 或位于系统库，请切换可写的 %1 连接/测试库。")).arg(product),
         {},
         eligible});
    if (!eligible)
        return capabilities;
    try {
        d.control = d.factory(d.profile);
        const auto version = d.control->serverVersion();
        const auto major =
            QRegularExpression("^(\\d+)\\.").match(version).captured(1).toInt();
        if (maria) {
            const auto number = mariaDbVersionNumbers(version);
            if (!number || *number < std::make_pair(10,6))
                fail("测试副本需要 MariaDB 10.6 或更高版本。");
        } else if (oceanBase) {
            const QString obVer =
                distributedMySqlVersionNumber(DatabaseKind::OceanBase, version);
            const int obMajor =
                QRegularExpression("^(\\d+)\\.").match(obVer).captured(1).toInt();
            if (obMajor < 3)
                fail("插桩回放需要 OceanBase MySQL 模式 3.x 或更高版本。");
        } else if (polarX) {
            if (major < 5 || version.contains("TiDB", Qt::CaseInsensitive))
                fail("插桩回放需要 PolarDB-X 5.7 或更高版本。");
        } else if (major < 8 || version.contains("MariaDB", Qt::CaseInsensitive) ||
                   version.contains("TiDB", Qt::CaseInsensitive)) {
            fail("测试副本需要 MySQL 8.0 或更高版本。");
        }
        auto facts = firstRow(
            run(*d.control, "SELECT DATABASE(), " + mySqlServerIdentityExpression(d.profile.driver), cancel));
        if (facts.value(0).toString() != d.profile.database ||
            facts.value(1).toString().isEmpty())
            fail("连接未进入指定测试库。");
        d.serverUuid = facts.value(1).toString();
        d.ready = capabilities.ready = true;
        capabilities.checks.push_back(
            {"服务器版本和会话", quesail::trText(QStringLiteral("%1 · 已连接指定测试库。")).arg(version), {}, true});
        capabilities.checks.push_back(
            {"临时对象权限",
             "启动时需在测试库创建和删除调试表及过程。",
             {},
             true,
             false});
    } catch (const std::exception &e) {
        capabilities.checks.push_back(
            {"测试库环境", QString::fromUtf8(e.what()), {}, false});
    }
    return capabilities;
}

DebugSnapshot MySqlRoutineDebugger::start(const DebugStart &start,
                                          QVector<DebugBreakpoint> points,
                                          const Cancellation &cancel,
                                          const Cancellation &targetCancel) {
    auto &d = *impl_;
    if (!d.ready || !d.control || d.target.joinable() || d.hasCopy ||
        d.hasHook || d.hasMailbox)
        fail("请先重新检查测试库，确保上次测试副本已清理。");
    d.snapshot = {};
    d.snapshot.source = start.definition.sql;
    d.snapshot.routine = start.definition.node.object;
    d.snapshot.schema = start.definition.node.schema;
    d.snapshot.sourceKey = start.definition.node.key;
    d.breakpoints = start.coverageOnly ? QVector<DebugBreakpoint>() : std::move(points);
    d.targetCancel = targetCancel;
    d.event = 0;
    d.peekSeq = 0;
    try {
        if (start.inContext || !start.definition.exists || !isRoutineObject(start.definition.node.kind))
            fail("请选择已保存的 MySQL 例程进行测试副本调试。");
        const auto prefix = quote(d.profile.database) + ".";
        const auto unique =
            "nd_dbg_" + QUuid::createUuid().toString(QUuid::Id128);
        d.copy = prefix + quote(unique + "_copy");
        d.hook = prefix + quote(unique + "_hook");
        d.mailbox = prefix + quote(unique + "_state");
        d.plan = Instrumentation(start, d.copy, d.hook, d.profile.driver, cancel)
                     .build(d.breakpoints, d.snapshot.routine,
                            d.snapshot.schema, d.snapshot.sourceKey);
        for (const auto &point : d.plan.points)
            d.snapshot.executableLines.insert(point.line);
        if (d.plan.parameters != start.mysqlArguments.size())
            fail("参数数目与源码不一致，请重新读取例程。");
        d.normalizeBreakpoints(std::move(d.breakpoints));
        const bool hasEnabledBreakpoint = std::any_of(
            d.breakpoints.cbegin(), d.breakpoints.cend(),
            [&](const auto &b) {
                return b.enabled && d.matchesRoutine(b) && b.line > 0;
            });

        const auto mode = start.definition.sqlMode;
        if (!QRegularExpression("^[A-Z0-9_,]*$").match(mode).hasMatch())
            fail("无法复用原例程的 SQL 模式。");
        run(*d.control, "SET SESSION sql_mode='" + mode + "'", cancel);
        run(*d.control, "SET SESSION lock_wait_timeout=3", cancel);
        const bool singleSessionReplay =
            mySqlCopyRequiresSingleSessionReplay(d.profile.driver);
        const bool recordTrace =
            start.recordTrace || start.coverageOnly || singleSessionReplay;
        if (recordTrace) {
            run(*d.control,
                "CREATE TABLE " + d.mailbox +
                    " (event_id BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY, "
                    "point INT NOT NULL, payload VARBINARY(16384))" +
                    (singleSessionReplay ? QString{} : QStringLiteral(" ENGINE=MEMORY")),
                cancel);
            d.hasMailbox = true;
            run(*d.control, recordHelperSql(d.hook, d.mailbox), cancel);
        } else {
            run(*d.control,
                "CREATE TABLE " + d.mailbox +
                    " ("
                    "event_id BIGINT NOT NULL, acknowledged BIGINT NOT NULL, point "
                    "INT NOT NULL, "
                    "payload VARBINARY(16384), stopped TINYINT NOT NULL, heartbeat "
                    "BIGINT NOT NULL, step_mode TINYINT NOT NULL DEFAULT 0, "
                    "peek_seq BIGINT NOT NULL DEFAULT 0, peek_ack BIGINT NOT NULL DEFAULT 0, "
                    "peek_sql VARBINARY(4096), peek_out VARBINARY(32768), "
                    "peek_err VARBINARY(1024)"
                    ") ENGINE=MEMORY",
                cancel);
            d.hasMailbox = true;
            run(*d.control,
                QStringLiteral("INSERT INTO ") + d.mailbox +
                    QStringLiteral(" VALUES (0,0,0,NULL,0,0,") +
                    (hasEnabledBreakpoint ? QStringLiteral("0") : QStringLiteral("1")) +
                    QStringLiteral(",0,0,NULL,NULL,NULL)"),
                cancel);
            run(*d.control, helperSql(d.hook, d.mailbox), cancel);
        }
        d.hasHook = true;
        run(*d.control, d.plan.definition, cancel);
        d.hasCopy = true;

        QStringList args, setup;
        for (int i = 0; i < start.mysqlArguments.size(); ++i) {
            const auto name = "@nd_dbg_parameter_" + QString::number(i);
            args << name;
            setup << "SET " + name + "=" + valueSql(start.mysqlArguments.at(i));
        }
        const bool function = d.plan.function;
        if (function)
            args << "@nd_dbg_return";
        const auto invocation = "CALL " + d.copy + "(" + args.join(",") + ")";
        std::promise<unsigned long long> connected;
        auto id = connected.get_future();
        std::promise<Impl::Execution> finished;
        d.result = finished.get_future();
        auto targetProfile = d.profile;
        targetProfile.advanced.readTimeout = 0;
        d.target = std::thread([factory = d.factory, profile = targetProfile,
                                serverUuid = d.serverUuid, setup, invocation, function,
                                mailbox = d.mailbox, singleSessionReplay,
                                targetCancel, connected = std::move(connected),
                                finished = std::move(finished)]() mutable {
            bool announced = false;
            try {
                auto db = factory(profile);
                const auto info =
                    firstRow(run(*db, "SELECT CONNECTION_ID(), " + mySqlServerIdentityExpression(profile.driver),
                                 targetCancel));
                if (info.value(1).toString() != serverUuid)
                    fail("控制连接和目标连接被路由到不同实例。");
                const auto number = info.value(0).toULongLong();
                if (!number)
                    fail("无法取得测试连接 ID。");
                connected.set_value(number);
                announced = true;
                for (const auto &sql : setup)
                    run(*db, sql, targetCancel);
                // Reset profiler/hit state on the target session before running.
                try {
                    run(*db, "SET @nd_dbg_prof=NULL, @nd_dbg_hits=NULL, @nd_dbg_prev_pt=0, @nd_dbg_prev_ts=NULL", targetCancel);
                } catch (...) {
                }
                run(*db, "START TRANSACTION", targetCancel);
                run(*db, invocation, targetCancel, {60, 256 * 1024, 4096});
                QString output;
                if (function) {
                    const auto result = run(*db,"SELECT @nd_dbg_return",targetCancel,{1,8192,4096});
                    const auto value = result.rows.value(0).value(0);
                    output = quesail::trText(QStringLiteral("函数返回值 %1")).arg(
                        value.isNull() ? QStringLiteral("NULL") :
                        value.userType() == QMetaType::QByteArray ?
                            QStringLiteral("0x") + QString::fromLatin1(value.toByteArray().toHex()) : value.toString());
                    if (result.cellTruncated) output += "（已截断）";
                }
                QByteArray profileJson;
                int pendingPt = 0;
                qint64 pendingUs = 0;
                try {
                    const auto profRes = run(
                        *db,
                        "SELECT @nd_dbg_prof, @nd_dbg_prev_pt, "
                        "IF(@nd_dbg_prev_ts IS NULL, 0, GREATEST(0, TIMESTAMPDIFF(MICROSECOND, @nd_dbg_prev_ts, SYSDATE(6))))",
                        targetCancel, {1, 256 * 1024, 131072});
                    if (!profRes.rows.isEmpty()) {
                        const auto &prow = profRes.rows.front();
                        const auto rawJson = prow.value(0);
                        if (rawJson.isValid() && !rawJson.isNull())
                            profileJson = rawJson.userType() == QMetaType::QByteArray
                                              ? rawJson.toByteArray()
                                              : rawJson.toString().toUtf8();
                        pendingPt = prow.value(1).toInt();
                        pendingUs = prow.value(2).toLongLong();
                    }
                } catch (...) {
                }
                QVector<QPair<int, QByteArray>> recordedTrace;
                if (singleSessionReplay) {
                    const auto trRes = run(
                        *db,
                        "SELECT event_id, point, payload FROM " + mailbox +
                            " ORDER BY event_id ASC LIMIT " +
                            QString::number(maxTraceSteps),
                        targetCancel,
                        {maxTraceSteps, int(maxTraceBytes), maxEventBytes});
                    recordedTrace.reserve(int(trRes.rows.size()));
                    for (const auto &row : trRes.rows)
                        recordedTrace.push_back(
                            {row.value(1).toInt(), row.value(2).toByteArray()});
                }
                run(*db, "ROLLBACK", targetCancel);
                finished.set_value({{}, std::move(output), std::move(profileJson),
                                    pendingPt, pendingUs, std::move(recordedTrace)});
            } catch (const std::exception &e) {
                if (!announced)
                    connected.set_exception(std::current_exception());
                finished.set_value({QString::fromUtf8(e.what()), {}, {}, 0, 0, {}});
            }
        });
        d.targetId = id.get();
        if (recordTrace) {
            QElapsedTimer elapsed;
            elapsed.start();
            while (!cancel->load() && elapsed.elapsed() < maxRunMilliseconds) {
                if (d.result.wait_for(std::chrono::seconds(0)) ==
                    std::future_status::ready)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            if (d.result.wait_for(std::chrono::seconds(0)) !=
                std::future_status::ready) {
                fail(cancel->load() ? "调试操作已停止。"
                                    : "测试副本执行超过 60 秒，已停止。");
            }
            const auto finished = d.result.get();
            d.mergeExecutionProfile(finished);
            QVector<QPair<int, QByteArray>> traceRows;
            if (singleSessionReplay) {
                traceRows = finished.recordedTrace;
            } else {
                const auto traceResult = run(
                    *d.control,
                    "SELECT event_id, point, payload FROM " + d.mailbox +
                        " ORDER BY event_id ASC LIMIT " +
                        QString::number(maxTraceSteps),
                    cancel, {maxTraceSteps, int(maxTraceBytes), maxEventBytes});
                traceRows.reserve(int(traceResult.rows.size()));
                for (const auto &row : traceResult.rows)
                    traceRows.push_back(
                        {row.value(1).toInt(), row.value(2).toByteArray()});
            }
            QVector<DebugSnapshot> steps;
            QStringList logLines;
            const bool hadServerProfile = !d.snapshot.lineStats.isEmpty();
            qint64 totalBytes = 0;
            for (const auto &pair : traceRows) {
                const int point = pair.first;
                if (point < 1 || point > int(d.plan.points.size()))
                    continue;
                const QByteArray &payload = pair.second;
                totalBytes += payload.size();
                if (totalBytes > maxTraceBytes)
                    break;
                d.capture(point, payload);
                if (!hadServerProfile && d.snapshot.line > 0)
                    d.snapshot.lineStats[d.snapshot.line].hitCount += 1;
                for (const auto &b : d.breakpoints) {
                    if (b.enabled && b.line == d.snapshot.line &&
                        d.matchesRoutine(b) && !b.logMessage.trimmed().isEmpty()) {
                        logLines << formatDebugLogpointLine(
                            d.snapshot.line, b.logMessage, d.snapshot.variables);
                    }
                }
                if (start.coverageOnly && !start.recordTrace)
                    continue;
                auto step = d.snapshot;
                step.traceSteps.clear();
                step.error.clear();
                step.output.clear();
                steps.push_back(std::move(step));
            }
            d.snapshot.traceSteps = std::move(steps);
            d.snapshot.state =
                finished.error.isEmpty() ? DebugState::Finished : DebugState::Error;
            d.snapshot.error = finished.error;
            if (!finished.error.isEmpty())
                d.stale();
            d.cleanup(false);
            if (!logLines.isEmpty()) {
                if (!d.snapshot.output.isEmpty())
                    d.snapshot.output += '\n';
                d.snapshot.output += logLines.join(QLatin1Char('\n'));
            }
            if (!finished.output.isEmpty()) {
                if (!d.snapshot.output.isEmpty())
                    d.snapshot.output += '\n';
                d.snapshot.output += finished.output;
            }
            return d.snapshot;
        }
        return d.wait(!hasEnabledBreakpoint, cancel);
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}

DebugSnapshot MySqlRoutineDebugger::advance(DebugCommand command,
                                            const Cancellation &cancel) {
    auto &d = *impl_;
    if (d.snapshot.state != DebugState::Paused)
        fail("只有暂停中的测试副本可以继续。");
    if (command != DebugCommand::Continue &&
        command != DebugCommand::StepInto &&
        command != DebugCommand::StepOver)
        fail("测试副本支持继续、逐过程和逐语句。");
    try {
        const bool stepMode = command == DebugCommand::StepInto ||
                              command == DebugCommand::StepOver;
        d.resume(cancel, stepMode);
        return d.wait(stepMode, cancel);
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}

DebugSnapshot MySqlRoutineDebugger::refresh(QVector<DebugBreakpoint> points) {
    impl_->normalizeBreakpoints(std::move(points));
    return impl_->snapshot;
}

DebugSnapshot MySqlRoutineDebugger::stop() {
    auto &d = *impl_;
    d.snapshot.state = DebugState::Stopped;
    d.stale();
    d.cleanup(true);
    return d.snapshot;
}

DebugSnapshot MySqlRoutineDebugger::heartbeat() {
    auto &d = *impl_;
    if (d.snapshot.state != DebugState::Paused)
        return d.snapshot;
    try {
        if (d.result.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready)
            return d.wait(true, cancellation());
        run(*d.control, "UPDATE " + d.mailbox + " SET heartbeat=heartbeat+1",
            cancellation());
        return d.snapshot;
    } catch (const std::exception &e) {
        return d.failure(QString::fromUtf8(e.what()));
    }
}

QueryResult MySqlRoutineDebugger::peekQuery(const QString &sql,
                                            const Cancellation &cancel) {
    auto &d = *impl_;
    QueryResult out;
    if (d.snapshot.state != DebugState::Paused || !d.control || !d.hasMailbox) {
        out.error = quesail::trText(QStringLiteral("只有暂停中的 MySQL 调试会话支持透视未提交事务数据。"));
        return out;
    }
    try {
        const QString clean = validateMySqlPeekSql(sql);
        const QString substituted =
            substituteDebugVariablesInSql(clean, d.snapshot.variables, d.profile.driver);
        const auto meta = run(
            *d.control,
            QStringLiteral("SELECT * FROM (") + substituted + QStringLiteral(") _q_pk_meta LIMIT 0"),
            cancel, {1, 16384, 4096});
        if (meta.columns.isEmpty()) {
            out.error = quesail::trText(QStringLiteral("未能获取透视查询列信息。"));
            return out;
        }
        out.columns = meta.columns;
        QStringList exprs;
        for (const auto &col : meta.columns)
            exprs << QStringLiteral("CAST(") + quote(col) + QStringLiteral(" AS CHAR(512))");
        const QString packedSql =
            QStringLiteral("SELECT COALESCE(CAST(JSON_ARRAYAGG(JSON_ARRAY(") +
            exprs.join(QLatin1Char(',')) +
            QStringLiteral(")) AS CHAR(32768)), '[]') INTO @nd_dbg_peek_out FROM (SELECT * FROM (") +
            substituted + QStringLiteral(") _q_pk_in LIMIT ") +
            QString::number(maxPeekRows) + QStringLiteral(") _q_pk_lim");
        const QByteArray sqlBytes = packedSql.toUtf8();
        if (sqlBytes.size() > maxPeekSqlBytes)
            fail("生成的透视 SQL 超过 4 KB 上限，请减少查询列数。");

        const qlonglong seq = ++d.peekSeq;
        run(*d.control,
            QStringLiteral("UPDATE ") + d.mailbox +
                QStringLiteral(" SET peek_seq=") + QString::number(seq) +
                QStringLiteral(", peek_sql=X'") + QString::fromLatin1(sqlBytes.toHex()) +
                QStringLiteral("', heartbeat=heartbeat+1"),
            cancel);

        QElapsedTimer timer;
        timer.start();
        while (!cancel->load() && timer.elapsed() < maxPeekWaitMs) {
            const auto poll = run(
                *d.control,
                QStringLiteral("SELECT peek_ack, peek_out, peek_err FROM ") + d.mailbox,
                cancel, {1, maxPeekOutputBytes + 4096, maxPeekOutputBytes});
            const auto row = firstRow(poll);
            if (row.value(0).toLongLong() >= seq) {
                const QVariant errVar = row.value(2);
                if (errVar.isValid() && !errVar.isNull()) {
                    const QString errMsg = errVar.userType() == QMetaType::QByteArray
                                               ? QString::fromUtf8(errVar.toByteArray())
                                               : errVar.toString();
                    if (!errMsg.isEmpty()) {
                        out.error = errMsg;
                        return out;
                    }
                }
                const QVariant outVar = row.value(1);
                const QByteArray jsonBytes =
                    outVar.userType() == QMetaType::QByteArray
                        ? outVar.toByteArray()
                        : outVar.toString().toUtf8();
                const auto doc = QJsonDocument::fromJson(jsonBytes);
                if (doc.isArray()) {
                    for (const auto &rowVal : doc.array()) {
                        QVector<QVariant> rowCells;
                        for (const auto &cellVal : rowVal.toArray())
                            rowCells.push_back(cellVal.isNull() ? QVariant{} : cellVal.toVariant());
                        out.rows.push_back(std::move(rowCells));
                    }
                }
                return out;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        out.error = cancel->load()
                        ? quesail::trText(QStringLiteral("透视查询已取消。"))
                        : quesail::trText(QStringLiteral("透视查询等待目标会话响应超时。"));
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
    }
    return out;
}
} // namespace quesail
