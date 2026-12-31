// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/session_reconnect.hpp"

#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/redis_commands.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {

bool isHardSqlOrAuthError(const QString &lower) {
    if (lower.isEmpty())
        return false;
    static const QStringList kHardErrors{
        QStringLiteral("syntax error"),
        QStringLiteral("access denied"),
        QStringLiteral("permission denied"),
        QStringLiteral("authentication failed"),
        QStringLiteral("invalid password"),
        QStringLiteral("password authentication failed"),
        QStringLiteral("duplicate key"),
        QStringLiteral("unique constraint"),
        QStringLiteral("does not exist"),
        QStringLiteral("unknown column"),
        QStringLiteral("division by zero"),
        QStringLiteral("invalid input syntax"),
        QStringLiteral("canceling statement due to statement timeout"),
        QStringLiteral("query execution was interrupted"),
        QStringLiteral("lock wait timeout"),
        QStringLiteral("deadlock detected"),
    };
    for (const auto &hard : kHardErrors) {
        if (lower.contains(hard))
            return true;
    }
    return false;
}

bool containsAnySignal(const QString &lower, const QStringList &signalsList) {
    for (const auto &sig : signalsList) {
        if (lower.contains(sig, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

} // namespace

bool isSessionDisconnectError(const QString &errorMessage) {
    const QString lower = errorMessage.trimmed().toLower();
    if (lower.isEmpty() || isHardSqlOrAuthError(lower))
        return false;
    if (isTransientDisconnectError(errorMessage) ||
        isOracleUncleanShutdownError(errorMessage) ||
        isReadOnlyDemotionError(errorMessage)) {
        return true;
    }
    static const QStringList kDisconnectSignals{
        QStringLiteral("connection is closed"),
        QStringLiteral("this connection has been closed"),
        QStringLiteral("connection has been closed"),
        QStringLiteral("session has been closed"),
        QStringLiteral("connection was closed"),
        QStringLiteral("closed connection"),
        QStringLiteral("server closed the connection"),
        QStringLiteral("terminating connection due to"),
        QStringLiteral("fatal: terminating connection"),
        QStringLiteral("mysql server has gone away"),
        QStringLiteral("lost connection to"),
        QStringLiteral("communications link failure"),
        QStringLiteral("communication link failure"),
        QStringLiteral("no operations allowed after connection closed"),
        QStringLiteral("the last packet successfully received from the server"),
        QStringLiteral("broken pipe"),
        QStringLiteral("sending urgent packet failed"),
        QStringLiteral("an i/o error occured while sending"),
        QStringLiteral("an i/o error occurred while sending"),
        QStringLiteral("socket is not closed"),
        QStringLiteral("connection reset"),
        QStringLiteral("unexpected eof"),
        QStringLiteral("eof on connection"),
        QStringLiteral("socket closed"),
        QStringLiteral("socket write error"),
        QStringLiteral("error reading data from the connection"),
        QStringLiteral("error writing data to the connection"),
        QStringLiteral("transport-level error"),
        QStringLiteral("an existing connection was forcibly closed"),
        QStringLiteral("ora-03113"),
        QStringLiteral("ora-03114"),
        QStringLiteral("ora-03135"),
        QStringLiteral("ora-02396"),
        QStringLiteral("ora-12571"),
        QStringLiteral("ora-12537"),
        QStringLiteral("ora-17008"),
        QStringLiteral("io error: broken pipe"),
        QStringLiteral("io error: connection reset"),
        QStringLiteral("thrift transport"),
        QStringLiteral("thrift.transport"),
        QStringLiteral("ttransportexception"),
        QStringLiteral("remote host closed the connection"),
        QStringLiteral("connection aborted"),
        QStringLiteral("connection dropped"),
        QStringLiteral("Redis 写入超时或连接已关闭"),
        QStringLiteral("Redis 读取超时或连接已关闭"),
        QStringLiteral("Redis 写入失败"),
        QStringLiteral("Redis 无法读取响应"),
        QStringLiteral("连接已关闭"),
    };
    return containsAnySignal(lower, kDisconnectSignals);
}

bool isPreSendWriteDisconnectError(const QString &errorMessage) {
    if (!isSessionDisconnectError(errorMessage))
        return false;
    const QString lower = errorMessage.trimmed().toLower();
    static const QStringList kPreSendSignals{
        QStringLiteral("broken pipe"),
        QStringLiteral("sending urgent packet failed"),
        QStringLiteral("an i/o error occured while sending"),
        QStringLiteral("an i/o error occurred while sending"),
        QStringLiteral("connection is closed"),
        QStringLiteral("this connection has been closed"),
        QStringLiteral("connection has been closed"),
        QStringLiteral("session has been closed"),
        QStringLiteral("closed connection"),
        QStringLiteral("no operations allowed after connection closed"),
        QStringLiteral("mysql server has gone away"),
        QStringLiteral("Redis 写入失败"),
        QStringLiteral("ora-17008"),
        QStringLiteral("ora-02396"),
    };
    return containsAnySignal(lower, kPreSendSignals);
}

bool shouldEvictSessionOnError(bool sessionHealthy, const QString &errorMessage) {
    return !sessionHealthy || isSessionDisconnectError(errorMessage);
}

bool canTransparentlyRetryAfterDisconnect(const SessionRetryContext &ctx) {
    if (!ctx.reusedSession || ctx.alreadyRetried || ctx.cancelled ||
        ctx.inActiveTransaction || ctx.atomicScript ||
        ctx.protectedSessionContext || ctx.hadPartialOutput ||
        ctx.executedStatements > 0) {
        return false;
    }
    const QString trimmed = ctx.errorMessage.trimmed();
    const bool isDisconnect = !trimmed.isEmpty()
        ? isSessionDisconnectError(ctx.errorMessage)
        : !ctx.sessionHealthy;
    if (!isDisconnect)
        return false;
    return ctx.readOnlyOperation || isPreSendWriteDisconnectError(ctx.errorMessage);
}

bool isReadOnlySqlStatement(const QString &sql, sql::Dialect dialect, bool compound) {
    if (compound)
        return false;
    const QByteArray utf = sql.toUtf8();
    const auto words = sql::lex(std::string_view(utf.constData(), size_t(utf.size())), dialect).tokens;
    QByteArray first;
    static const QSet<QByteArray> kReadOnlyFirst{
        "SELECT", "SHOW", "EXPLAIN", "DESCRIBE", "DESC", "VALUES", "TABLE", "WITH",
    };
    static const QSet<QByteArray> kMutatingWords{
        "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER", "DROP",
        "TRUNCATE", "GRANT", "REVOKE", "CALL", "EXEC", "EXECUTE", "SET_CONFIG",
    };
    for (const auto &token : words) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        if (first.isEmpty()) {
            if (token.kind != sql::TokenKind::Word)
                return false;
            first = utf.mid(int(token.begin), int(token.end - token.begin)).toUpper();
            if (!kReadOnlyFirst.contains(first))
                return false;
            continue;
        }
        if (token.kind != sql::TokenKind::Word)
            continue;
        const QByteArray word = utf.mid(int(token.begin), int(token.end - token.begin)).toUpper();
        if (kMutatingWords.contains(word))
            return false;
        if (first == "EXPLAIN" && (word == "ANALYZE" || word == "ANALYSE"))
            return false;
    }
    return !first.isEmpty();
}

bool isReadOnlyRedisCommand(const QString &line) {
    const auto parsed = parseRedisCommand(line);
    if (!parsed.error.isEmpty() || parsed.arguments.isEmpty())
        return false;
    const QString verb = parsed.arguments.front().toUpper();
    static const QSet<QString> kReadOnlyVerbs{
        QStringLiteral("GET"), QStringLiteral("MGET"), QStringLiteral("STRLEN"),
        QStringLiteral("GETRANGE"), QStringLiteral("SUBSTR"), QStringLiteral("EXISTS"),
        QStringLiteral("TYPE"), QStringLiteral("TTL"), QStringLiteral("PTTL"),
        QStringLiteral("EXPIRETIME"), QStringLiteral("PEXPIRETIME"), QStringLiteral("KEYS"),
        QStringLiteral("SCAN"), QStringLiteral("HGET"), QStringLiteral("HMGET"),
        QStringLiteral("HGETALL"), QStringLiteral("HKEYS"), QStringLiteral("HVALS"),
        QStringLiteral("HLEN"), QStringLiteral("HEXISTS"), QStringLiteral("HSCAN"),
        QStringLiteral("LRANGE"), QStringLiteral("LLEN"), QStringLiteral("LINDEX"),
        QStringLiteral("LPOS"), QStringLiteral("SMEMBERS"), QStringLiteral("SCARD"),
        QStringLiteral("SISMEMBER"), QStringLiteral("SMISMEMBER"), QStringLiteral("SSCAN"),
        QStringLiteral("ZRANGE"), QStringLiteral("ZREVRANGE"), QStringLiteral("ZRANGEBYSCORE"),
        QStringLiteral("ZREVRANGEBYSCORE"), QStringLiteral("ZCARD"), QStringLiteral("ZCOUNT"),
        QStringLiteral("ZSCORE"), QStringLiteral("ZRANK"), QStringLiteral("ZREVRANK"),
        QStringLiteral("ZSCAN"), QStringLiteral("XLEN"), QStringLiteral("XRANGE"),
        QStringLiteral("XREVRANGE"), QStringLiteral("XINFO"), QStringLiteral("INFO"),
        QStringLiteral("PING"), QStringLiteral("ECHO"), QStringLiteral("DBSIZE"),
        QStringLiteral("TIME"), QStringLiteral("ROLE"), QStringLiteral("OBJECT"),
        QStringLiteral("COMMAND"),
    };
    if (kReadOnlyVerbs.contains(verb))
        return true;
    if (parsed.arguments.size() < 2)
        return false;
    const QString sub = parsed.arguments.at(1).toUpper();
    if (verb == QLatin1String("CLUSTER"))
        return QStringList{QStringLiteral("INFO"), QStringLiteral("NODES"), QStringLiteral("SLOTS"), QStringLiteral("SHARDS")}.contains(sub);
    if (verb == QLatin1String("CONFIG"))
        return sub == QLatin1String("GET");
    if (verb == QLatin1String("CLIENT"))
        return QStringList{QStringLiteral("LIST"), QStringLiteral("ID"), QStringLiteral("INFO"), QStringLiteral("GETNAME")}.contains(sub);
    if (verb == QLatin1String("MEMORY"))
        return sub == QLatin1String("USAGE") || sub == QLatin1String("STATS");
    if (verb == QLatin1String("SLOWLOG"))
        return sub == QLatin1String("GET") || sub == QLatin1String("LEN");
    if (verb == QLatin1String("MODULE"))
        return sub == QLatin1String("LIST");
    if (verb == QLatin1String("ACL"))
        return QStringList{QStringLiteral("LIST"), QStringLiteral("USERS"), QStringLiteral("WHOAMI"), QStringLiteral("CAT")}.contains(sub);
    return false;
}

bool isReadOnlyCommandScript(DatabaseKind kind, const QString &script) {
    if (isMongoFamily(kind)) {
        const auto parsed = parseDocumentCommand(script);
        if (!parsed.error.isEmpty())
            return false;
        const QString cmd = parsed.name;
        static const QSet<QString> kMongoReadOnly{
            QStringLiteral("find"), QStringLiteral("aggregate"), QStringLiteral("count"),
            QStringLiteral("countDocuments"), QStringLiteral("distinct"),
            QStringLiteral("listCollections"), QStringLiteral("listDatabases"),
            QStringLiteral("listIndexes"), QStringLiteral("collStats"),
            QStringLiteral("dbStats"), QStringLiteral("serverStatus"),
            QStringLiteral("ping"), QStringLiteral("buildInfo"),
            QStringLiteral("hostInfo"), QStringLiteral("explain"),
        };
        if (!kMongoReadOnly.contains(cmd))
            return false;
        if (cmd == QLatin1String("aggregate")) {
            static const QRegularExpression kWriteStage(QStringLiteral("\"\\$(?:out|merge)\"|\\$(?:out|merge)\\s*:"));
            if (kWriteStage.match(script).hasMatch())
                return false;
        }
        return true;
    }
    if (kind == DatabaseKind::Neo4j || kind == DatabaseKind::Memgraph) {
        const QString trimmed = script.trimmed();
        if (trimmed.isEmpty())
            return false;
        static const QRegularExpression kStart(
            QStringLiteral("^(?:MATCH|OPTIONAL|RETURN|SHOW|EXPLAIN|PROFILE)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression kWrite(
            QStringLiteral("\\b(?:CREATE|MERGE|DELETE|DETACH|SET|REMOVE|DROP|CALL)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        return kStart.match(trimmed).hasMatch() && !kWrite.match(trimmed).hasMatch();
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(script.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const QJsonObject obj = doc.object();
    const QString method = obj.value(QStringLiteral("method")).toString().trimmed().toUpper();
    if (method == QLatin1String("GET") || method == QLatin1String("HEAD"))
        return true;
    const QString op = obj.value(QStringLiteral("operation")).toString().trimmed();
    static const QSet<QString> kJsonReadOnlyOps{
        QStringLiteral("search"), QStringLiteral("get"), QStringLiteral("count"),
        QStringLiteral("list"), QStringLiteral("listIndices"), QStringLiteral("listCollections"),
        QStringLiteral("listTables"), QStringLiteral("describeTable"), QStringLiteral("query"),
        QStringLiteral("scan"), QStringLiteral("stats"), QStringLiteral("health"),
        QStringLiteral("info"), QStringLiteral("status"), QStringLiteral("mapping"),
        QStringLiteral("settings"), QStringLiteral("cat"), QStringLiteral("ls"),
        QStringLiteral("children"), QStringLiteral("stat"), QStringLiteral("keys"),
        QStringLiteral("range"), QStringLiteral("getConfig"), QStringLiteral("listConfigs"),
        QStringLiteral("listNamespaces"), QStringLiteral("listServices"), QStringLiteral("listInstances"),
    };
    return kJsonReadOnlyOps.contains(op);
}

void applyJdbcKeepAliveProperties(DatabaseKind kind,
                                  const ConnectionProfile &profile,
                                  QMap<QString, QString> &properties,
                                  const QString &jdbcUrl) {
    if (!profile.advanced.keepAlive)
        return;
    const auto hasProperty = [&](const QString &key) {
        for (auto it = properties.cbegin(); it != properties.cend(); ++it) {
            if (it.key().compare(key, Qt::CaseInsensitive) == 0)
                return true;
        }
        return jdbcUrl.contains(key + QLatin1Char('='), Qt::CaseInsensitive);
    };
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::Redshift ||
        isMySqlFamily(kind) || kind == DatabaseKind::OceanBaseOracle) {
        if (!hasProperty(QStringLiteral("tcpKeepAlive")))
            properties.insert(QStringLiteral("tcpKeepAlive"), QStringLiteral("true"));
    } else if (kind == DatabaseKind::Oracle) {
        if (!hasProperty(QStringLiteral("oracle.net.keepAlive")))
            properties.insert(QStringLiteral("oracle.net.keepAlive"), QStringLiteral("true"));
    }
}

} // namespace quesail
