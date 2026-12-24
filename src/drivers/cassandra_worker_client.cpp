#include "../core/cassandra_connection_options.hpp"
#include "../core/cassandra_tracing.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "collector.hpp"
#include "worker_transport.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>

namespace quesail {
namespace {
using native::WorkerProcessSession;
using native::fail;

bool isCqlSessionDirective(const QString &query) {
    static const QRegularExpression consistencyRe(
        QStringLiteral(R"(^\s*CONSISTENCY\s+[A-Za-z_]+\s*;?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tracingRe(
        QStringLiteral(R"(^\s*TRACING\s+(?:ON|OFF)\s*;?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    return consistencyRe.match(query).hasMatch() || tracingRe.match(query).hasMatch();
}

bool isSingleCqlBatchWorker(const QByteArray &text, sql::Dialect dialect) {
    if (!text.trimmed().startsWith("BEGIN BATCH ") || text.contains('\0'))
        return false;
    auto parsed = sql::lex(std::string_view(text.constData(), size_t(text.size())), dialect);
    if (!parsed.diagnostics.empty())
        return false;
    auto &tokens = parsed.tokens;
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(),
                                [](const sql::Token &t) { return t.kind == sql::TokenKind::Comment; }),
                 tokens.end());
    const auto word = [&](size_t index, const char *name) {
        const auto &token = tokens[index];
        return token.kind == sql::TokenKind::Word &&
               text.mid(qsizetype(token.begin), qsizetype(token.end - token.begin)).compare(name, Qt::CaseInsensitive) == 0;
    };
    const auto separator = [&](size_t index) {
        return tokens[index].kind == sql::TokenKind::Symbol && text.at(qsizetype(tokens[index].begin)) == ';';
    };
    if (tokens.size() < 6 || !word(0, "BEGIN") || !word(1, "BATCH"))
        return false;
    const auto end = tokens.size() - (separator(tokens.size() - 1) ? 3 : 2);
    if (!word(end, "APPLY") || !word(end + 1, "BATCH"))
        return false;
    bool atStart = true;
    for (size_t i = 2; i < end; ++i) {
        if (atStart && !word(i, "UPDATE") && !word(i, "DELETE") && !word(i, "INSERT"))
            return false;
        if (word(i, "APPLY"))
            return false;
        atStart = separator(i);
    }
    return true;
}

class CassandraWorkerDatabase final : public Database {
    WorkerProcessSession worker_{DriverPackage::CassandraWorker, QStringLiteral("Cassandra / ScyllaDB")};
    QString keyspace_;
    QString version_;
    QString consistencyOverride_;
    int readTimeoutMs_ = 30000;

    QueryResult executePaged(const QString &query, const QVector<QVariant> &params, QueryLimits limits,
                             const Cancellation &token, const QByteArray *firstState, QByteArray &nextState,
                             bool trace = false, CqlTraceResult *traceOut = nullptr) {
        native::Collector out(limits);
        if (token && token->load()) {
            out.result.cancelled = true;
            return out.result;
        }
        if (query.size() > 1024 * 1024 || params.size() > 65535)
            fail("CQL 语句或参数数量超出限制");
        const auto dialect = scriptDialect(DatabaseKind::Cassandra);
        const auto text = query.toUtf8();
        if (!isSingleCqlBatchWorker(text, dialect) && !isCqlSessionDirective(query))
            native::validate(query, dialect);

        QJsonArray encodedParams;
        for (const auto &v : params)
            encodedParams.append(WorkerProcessSession::encodeVariant(v));

        try {
            QJsonObject req{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("query"), query},
                {QStringLiteral("params"), encodedParams},
                {QStringLiteral("maxRows"), limits.maxRows},
                {QStringLiteral("maxCell"), limits.maxCellBytes},
                {QStringLiteral("maxBytes"), int(qMin<qint64>(limits.maxBytes, 16 * 1024 * 1024))},
            };
            if (!consistencyOverride_.isEmpty())
                req.insert(QStringLiteral("consistency"), consistencyOverride_);
            if (trace)
                req.insert(QStringLiteral("trace"), true);
            if (firstState) {
                req.insert(QStringLiteral("paged"), true);
                req.insert(QStringLiteral("pageState"), QString::fromLatin1(firstState->toBase64()));
            }
            const auto reply = worker_.request(req, token, readTimeoutMs_ + 3000,
                                               worker_.hasCapability(QStringLiteral("soft_cancel")));
            if (reply.value(QStringLiteral("cancelled")).toBool()) {
                out.result.cancelled = true;
                return out.result;
            }
            out.result.error = reply.value(QStringLiteral("error")).toString();
            if (!out.result.error.isEmpty())
                return out.result;
            const auto columns = reply.value(QStringLiteral("columns")).toArray();
            const auto types = reply.value(QStringLiteral("types")).toArray();
            if (columns.size() > 1024 || columns.size() != types.size())
                fail("CQL 客户端返回了无效的列");
            for (int i = 0; i < columns.size(); ++i) {
                out.result.columns << columns.at(i).toString();
                out.result.columnTypes << types.at(i).toString();
            }
            for (const auto &entry : reply.value(QStringLiteral("rows")).toArray()) {
                if (token && token->load()) {
                    out.result.cancelled = true;
                    return out.result;
                }
                const auto cells = entry.toArray();
                if (cells.size() != columns.size())
                    fail("CQL 客户端返回了无效的行");
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells)
                    row << WorkerProcessSession::decodeCell(cell, QStringLiteral("CQL"));
                if (!out.add(std::move(row)))
                    break;
            }
            out.result.truncated |= reply.value(QStringLiteral("truncated")).toBool();
            out.result.cellTruncated |= reply.value(QStringLiteral("cellTruncated")).toBool();
            if (trace && traceOut) {
                traceOut->traceId = reply.value(QStringLiteral("traceId")).toString();
                traceOut->session = reply.value(QStringLiteral("traceSession")).toObject();
                traceOut->events = reply.value(QStringLiteral("traceEvents")).toArray();
            }
            if (firstState) {
                const auto stateB64 = reply.value(QStringLiteral("nextState")).toString().toLatin1();
                if (!stateB64.isEmpty())
                    nextState = QByteArray::fromBase64(stateB64);
            }
        } catch (const std::exception &err) {
            if (token && token->load())
                out.result.cancelled = true;
            else
                out.result.error = QString::fromUtf8(err.what());
        }
        return out.result;
    }

public:
    explicit CassandraWorkerDatabase(const ConnectionProfile &p)
        : keyspace_(p.database),
          readTimeoutMs_(1000 * qBound(1, p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 30, 600)) {
        auto host = (p.transportHost.isEmpty() ? p.host : p.transportHost).trimmed();
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);
        const auto readPemFile = [](const QString &path, const char *errMsg) -> QByteArray {
            if (path.trimmed().isEmpty())
                return {};
            QFile file(path.trimmed());
            if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024)
                fail(errMsg);
            return file.readAll();
        };
        QByteArray ca, clientCert, clientKey;
        if (p.tls) {
            ca = readPemFile(p.ssl.caFile, "无法读取 Cassandra CA 文件");
            clientCert = readPemFile(p.ssl.certificateFile, "无法读取 Cassandra 客户端证书文件");
            clientKey = readPemFile(p.ssl.keyFile, "无法读取 Cassandra 客户端私钥文件");
        }
        const int connectMs = 1000 * qBound(1, p.advanced.connectTimeout, 120);
        const QStringList contactPoints = parseCassandraContactPoints(host, p.cassandraContactPoints);
        const QJsonObject openReq{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("host"), host},
            {QStringLiteral("contactPoints"), QJsonArray::fromStringList(contactPoints)},
            {QStringLiteral("localDc"), p.cassandraLocalDc.trimmed()},
            {QStringLiteral("port"), p.transportPort ? p.transportPort : p.port},
            {QStringLiteral("user"), p.user},
            {QStringLiteral("password"), p.password},
            {QStringLiteral("keyspace"), p.database},
            {QStringLiteral("consistency"), p.cassandraConsistency.isEmpty() ? QStringLiteral("LOCAL_ONE") : p.cassandraConsistency},
            {QStringLiteral("tls"), p.tls},
            {QStringLiteral("ca"), QString::fromUtf8(ca)},
            {QStringLiteral("clientCert"), QString::fromUtf8(clientCert)},
            {QStringLiteral("clientKey"), QString::fromUtf8(clientKey)},
            {QStringLiteral("serverName"), p.ssl.serverName.trimmed()},
            {QStringLiteral("secureBundle"), p.cassandraSecureBundle.trimmed()},
            {QStringLiteral("verifyPeer"), p.ssl.verification != SslVerification::Encryption},
            {QStringLiteral("scylla"), p.driver == DatabaseKind::ScyllaDb},
            {QStringLiteral("connectTimeoutMs"), connectMs},
            {QStringLiteral("readTimeoutMs"), readTimeoutMs_},
        };
        worker_.start(openReq, connectMs + 3000, &version_);
    }

    bool healthy() const override { return worker_.running(); }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QString serverVersion() override { return version_; }

    void setQuerySchema(const QString &schema, const Cancellation &token) override {
        const auto result = execute(QStringLiteral("USE ") + quoteIdentifier(schema, DatabaseKind::Cassandra), {}, token);
        if (result.cancelled)
            fail("CQL keyspace 切换已取消");
        if (!result.error.isEmpty())
            fail(result.error);
        keyspace_ = schema;
    }

    QStringList tables() override {
        if (keyspace_.isEmpty())
            return {};
        const auto result = executeBound(
            QStringLiteral("SELECT table_name FROM system_schema.tables WHERE keyspace_name=?"),
            {keyspace_}, {10000, 8 * 1024 * 1024, 1024}, cancellation());
        QStringList names;
        for (const auto &row : result.rows)
            names << row.value(0).toString();
        return names;
    }

    QueryResult execute(const QString &query, QueryLimits limits, const Cancellation &token) override {
        return executeBound(query, {}, limits, token);
    }

    QueryResult executeBound(const QString &query, const QVector<QVariant> &params,
                             QueryLimits limits, const Cancellation &token) override {
        QByteArray ignored;
        return executePaged(query, params, limits, token, nullptr, ignored);
    }

    CqlPage readCqlPage(const QString &query, const QVector<QVariant> &params, const QByteArray &state,
                        QueryLimits limits, const Cancellation &token) override {
        if (limits.maxRows < 1 || limits.maxRows > 1000 || state.size() > 65536)
            fail("CQL 分页参数超出限制");
        CqlPage page;
        page.result = executePaged(query, params, limits, token, &state, page.nextState);
        return page;
    }

    void setCqlConsistency(const QString &level, const Cancellation &) override {
        const QString trimmed = level.trimmed().toUpper();
        if (!isValidCassandraConsistency(trimmed))
            fail("Cassandra 一致性级别无效");
        consistencyOverride_ = trimmed;
    }

    CqlTraceResult executeCqlTraced(const QString &query, const QVector<QVariant> &params,
                                    QueryLimits limits, const Cancellation &token) override {
        if (!worker_.hasCapability(QStringLiteral("tracing")))
            fail("当前 Cassandra Worker 版本不支持原生追踪，请更新驱动组件。");
        CqlTraceResult traced;
        QByteArray ignored;
        traced.result = executePaged(query, params, limits, token, nullptr, ignored, true, &traced);
        return traced;
    }
};
} // namespace

std::unique_ptr<Database> connectCassandraWorker(const ConnectionProfile &profile) {
    return std::make_unique<CassandraWorkerDatabase>(profile);
}
} // namespace quesail
