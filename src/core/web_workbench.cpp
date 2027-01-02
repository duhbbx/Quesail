#include "quesail/web_workbench.hpp"
#include "quesail/web_workbench_projects.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/sql.hpp"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace quesail {
namespace {

constexpr int maxHeaderBytes = 16 * 1024;
constexpr qint64 maxBodyBytes = 1024 * 1024; // 1 MiB JSON body cap
constexpr int maxConcurrentSockets = 64;
constexpr int maxConcurrentQueries = 16;
constexpr int requestTimeoutMs = 30000;
constexpr int maxScriptStatements = 64;
constexpr int maxSchemaTables = 200;

bool constantTimeEquals(const QByteArray &candidate, const QByteArray &expected) {
    const qsizetype length = std::max(candidate.size(), expected.size());
    unsigned diff = static_cast<unsigned>(candidate.size() != expected.size());
    for (qsizetype i = 0; i < length; ++i) {
        const unsigned char a = i < candidate.size() ? static_cast<unsigned char>(candidate.at(i)) : 0u;
        const unsigned char b = i < expected.size() ? static_cast<unsigned char>(expected.at(i)) : 0u;
        diff |= static_cast<unsigned>(a ^ b);
    }
    return diff == 0u;
}

bool isAuthorizedRequest(const WebWorkbenchConfig &config,
                         const QByteArray &authorizationHeader,
                         QString *subjectOut = nullptr) {
    if (subjectOut)
        subjectOut->clear();
    constexpr int prefixLength = 7; // "Bearer "
    if (authorizationHeader.size() <= prefixLength)
        return false;
    if (authorizationHeader.left(prefixLength).compare("Bearer ", Qt::CaseInsensitive) != 0)
        return false;

    const QByteArray bearerBytes = authorizationHeader.mid(prefixLength);
    if (bearerBytes.trimmed().isEmpty())
        return false;

    const QByteArray staticToken = config.authToken.toUtf8();
    if (!staticToken.isEmpty() && constantTimeEquals(bearerBytes, staticToken)) {
        if (subjectOut)
            *subjectOut = QStringLiteral("static-token");
        return true;
    }

    if (config.externalTokenVerifier) {
        QString externalSubject;
        if (config.externalTokenVerifier(QString::fromUtf8(bearerBytes), &externalSubject)) {
            if (subjectOut)
                *subjectOut = externalSubject;
            return true;
        }
    }

    return false;
}

QByteArray httpReasonPhrase(int status) {
    switch (status) {
    case 200: return QByteArrayLiteral("OK");
    case 400: return QByteArrayLiteral("Bad Request");
    case 401: return QByteArrayLiteral("Unauthorized");
    case 404: return QByteArrayLiteral("Not Found");
    case 405: return QByteArrayLiteral("Method Not Allowed");
    case 408: return QByteArrayLiteral("Request Timeout");
    case 411: return QByteArrayLiteral("Length Required");
    case 413: return QByteArrayLiteral("Payload Too Large");
    case 431: return QByteArrayLiteral("Request Header Fields Too Large");
    case 500: return QByteArrayLiteral("Internal Server Error");
    case 503: return QByteArrayLiteral("Service Unavailable");
    default: return QByteArrayLiteral("Error");
    }
}

void writeHttpResponse(QTcpSocket *socket, int status, const QByteArray &contentType,
                       const QByteArray &body, const QByteArray &extraHeaders = {}) {
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray response;
    response.reserve(256 + extraHeaders.size() + body.size());
    response += "HTTP/1.1 " + QByteArray::number(status) + ' ' + httpReasonPhrase(status) + "\r\n";
    response += "Content-Type: " + contentType + "\r\n";
    response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    response += "Cache-Control: no-store\r\n";
    response += "Content-Security-Policy: default-src 'self' 'unsafe-inline'; object-src 'none'; frame-ancestors 'none'\r\n";
    response += "X-Content-Type-Options: nosniff\r\n";
    response += "X-Frame-Options: DENY\r\n";
    response += "Referrer-Policy: no-referrer\r\n";
    response += "Connection: close\r\n";
    if (status == 401)
        response += "WWW-Authenticate: Bearer\r\n";
    if (!extraHeaders.isEmpty())
        response += extraHeaders;
    response += "\r\n";
    response += body;
    socket->write(response);
    socket->disconnectFromHost();
}

void writeJsonResponse(QTcpSocket *socket, int status, const QJsonDocument &doc) {
    writeHttpResponse(socket, status, QByteArrayLiteral("application/json; charset=utf-8"),
                      doc.toJson(QJsonDocument::Compact));
}

void writeJsonError(QTcpSocket *socket, int status, const QString &message) {
    writeJsonResponse(socket, status, QJsonDocument(QJsonObject{{QStringLiteral("error"), message}}));
}

QJsonValue cellToJson(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::Bool:
        return QJsonValue(value.toBool());
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
        return QJsonValue(static_cast<qint64>(value.toLongLong()));
    case QMetaType::ULongLong: {
        const qulonglong raw = value.toULongLong();
        if (raw <= static_cast<qulonglong>(std::numeric_limits<qint64>::max()))
            return QJsonValue(static_cast<qint64>(raw));
        return QJsonValue(value.toString());
    }
    case QMetaType::Double:
    case QMetaType::Float: {
        const double number = value.toDouble();
        return std::isfinite(number) ? QJsonValue(number) : QJsonValue(value.toString());
    }
    case QMetaType::QByteArray:
        return QJsonValue(QString::fromLatin1(value.toByteArray().toBase64()));
    default:
        return QJsonValue::fromVariant(value);
    }
}

QJsonObject queryPayloadJson(const QStringList &columns, const QVector<QVector<QVariant>> &rows,
                             qint64 elapsedMs, qint64 affectedRows, bool truncated, const QString &error) {
    QJsonArray jsonRows;
    for (const auto &row : rows) {
        QJsonArray cells;
        for (const auto &cell : row)
            cells.append(cellToJson(cell));
        jsonRows.append(cells);
    }
    return QJsonObject{
        {QStringLiteral("columns"), QJsonArray::fromStringList(columns)},
        {QStringLiteral("rows"), jsonRows},
        {QStringLiteral("elapsedMs"), static_cast<qint64>(elapsedMs)},
        {QStringLiteral("affectedRows"), static_cast<qint64>(affectedRows)},
        {QStringLiteral("truncated"), truncated},
        {QStringLiteral("error"), error},
    };
}

bool isReadOnlySqlStatement(const QString &sql, sql::Dialect dialect) {
    const QByteArray bytes = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), dialect);
    if (!lexed.diagnostics.empty())
        return false;

    static const QSet<QString> readHeads{
        QStringLiteral("SELECT"),   QStringLiteral("WITH"),   QStringLiteral("SHOW"),
        QStringLiteral("DESCRIBE"), QStringLiteral("DESC"),   QStringLiteral("EXPLAIN"),
        QStringLiteral("VALUES"),   QStringLiteral("TABLE"),
    };
    static const QSet<QString> forbiddenKeywords{
        QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),   QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),    QStringLiteral("UPSERT"),   QStringLiteral("REPLACE"),
        QStringLiteral("CREATE"),   QStringLiteral("ALTER"),    QStringLiteral("DROP"),
        QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"),   QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"),   QStringLiteral("CALL"),     QStringLiteral("EXEC"),
        QStringLiteral("EXECUTE"),  QStringLiteral("COPY"),     QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),   QStringLiteral("VACUUM"),   QStringLiteral("LOAD"),
        QStringLiteral("IMPORT"),   QStringLiteral("RESET"),    QStringLiteral("PURGE"),
        QStringLiteral("DISCARD"),  QStringLiteral("INTO"),     QStringLiteral("OUTFILE"),
        QStringLiteral("DUMPFILE"),
    };

    QString firstWord;
    bool hasEquals = false;
    for (const auto &token : lexed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(bytes.constData() + token.begin,
                                               static_cast<int>(token.end - token.begin));
        if (token.kind == sql::TokenKind::Symbol && text.contains(QLatin1Char('='))) {
            hasEquals = true;
            continue;
        }
        if (token.kind != sql::TokenKind::Word)
            continue;
        const QString upper = text.toUpper();
        if (firstWord.isEmpty())
            firstWord = upper;
        if (forbiddenKeywords.contains(upper))
            return false;
    }

    if (firstWord.isEmpty())
        return false;
    if (firstWord == QLatin1String("PRAGMA"))
        return !hasEquals;
    return readHeads.contains(firstWord);
}

std::optional<ConnectionProfile> findProfileById(const QVector<ConnectionProfile> &profiles, const QString &id) {
    for (const auto &profile : profiles) {
        if (profile.id == id)
            return profile;
    }
    return std::nullopt;
}

struct QueryExecutionOutcome {
    int httpStatus = 200;
    QJsonObject payload;
};

bool resolveEffectiveProfile(const WebWorkbenchConfig &config,
                             std::optional<ConnectionProfile> resolvedProfile,
                             const QString &connectionId,
                             const QString &requestedDatabase,
                             ConnectionProfile &profileOut,
                             int &httpStatusOut,
                             QString &errorOut) {
    if (!resolvedProfile.has_value() && !config.dataDirectory.isEmpty()) {
        try {
            const ProfileStore store(localStorePath(config.dataDirectory));
            resolvedProfile = findProfileById(store.load(), connectionId);
        } catch (const std::exception &error) {
            httpStatusOut = 500;
            errorOut = QString::fromUtf8(error.what());
            return false;
        }
    }

    if (!resolvedProfile.has_value()) {
        httpStatusOut = 404;
        errorOut = QStringLiteral("connection not found");
        return false;
    }

    ConnectionProfile profile = *resolvedProfile;
    if (config.readOnlyMode)
        profile.readOnly = true;

    const QString dbOverride = requestedDatabase.trimmed();
    if (!dbOverride.isEmpty()) {
        if (isFileDatabase(profile.driver)) {
            const QString fileName = QFileInfo(profile.database).fileName();
            if (dbOverride != profile.database && dbOverride != fileName) {
                httpStatusOut = 400;
                errorOut = QStringLiteral("cannot override file database path");
                return false;
            }
        } else {
            profile.database = dbOverride;
        }
    }

    profileOut = std::move(profile);
    return true;
}

QueryExecutionOutcome executeQueryTask(const WebWorkbenchConfig &config,
                                       std::optional<ConnectionProfile> resolvedProfile,
                                       const QString &connectionId,
                                       const QString &requestedDatabase,
                                       const QString &sql,
                                       const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();

    const auto failOutcome = [&](int status, const QString &message) -> QueryExecutionOutcome {
        return {status, queryPayloadJson({}, {}, timer.elapsed(), 0, false, message)};
    };

    if (cancel && cancel->load())
        return failOutcome(200, QStringLiteral("query cancelled"));

    ConnectionProfile profile;
    int resolveStatus = 200;
    QString resolveErr;
    if (!resolveEffectiveProfile(config, std::move(resolvedProfile), connectionId, requestedDatabase,
                                 profile, resolveStatus, resolveErr)) {
        return failOutcome(resolveStatus, resolveErr);
    }

    QueryLimits limits;
    limits.maxRows = std::clamp(config.maxResultRows, 1, 100000);
    limits.maxBytes = std::max<qint64>(config.maxResultBytes, 128);
    limits.maxCellBytes = 64 * 1024;

    try {
        if (isCommandDatabase(profile.driver)) {
            auto db = connectDatabase(profile);
            if (cancel && cancel->load())
                return failOutcome(200, QStringLiteral("query cancelled"));
            auto result = db->execute(sql, limits, cancel);
            const QString err = (result.cancelled && result.error.isEmpty())
                ? QStringLiteral("query cancelled")
                : result.error;
            return {200, queryPayloadJson(result.columns, result.rows, timer.elapsed(),
                                          result.affectedRows, result.truncated, err)};
        }

        const auto dialect = connectionScriptDialect(profile);
        const QByteArray sqlBytes = sql.toUtf8();
        const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
        const auto spans = sql::splitStatements(
            source, dialect, {static_cast<std::size_t>(maxBodyBytes), static_cast<std::size_t>(maxScriptStatements)});

        QVector<QPair<QString, bool>> statements;
        statements.reserve(static_cast<int>(spans.size()));
        for (const auto &span : spans) {
            const auto part = sql::statementSource(source, span, dialect);
            const QString text = QString::fromUtf8(part.data(), static_cast<int>(part.size())).trimmed();
            if (text.isEmpty())
                continue;
            const auto stmtDialect = sql::statementLexicalDialect(dialect, span);
            if (profile.readOnly && !isReadOnlySqlStatement(text, stmtDialect)) {
                return failOutcome(200, QStringLiteral("read-only mode rejects non-read SQL statements"));
            }
            statements.append({text, span.compound});
        }

        if (statements.isEmpty())
            return failOutcome(400, QStringLiteral("empty sql statement"));

        auto db = connectDatabase(profile);
        QueryResult lastResult;
        qint64 totalAffectedRows = 0;
        for (const auto &entry : std::as_const(statements)) {
            if (cancel && cancel->load())
                return failOutcome(200, QStringLiteral("query cancelled"));
            lastResult = entry.second
                ? db->executeDefinition(entry.first, limits, cancel)
                : db->execute(entry.first, limits, cancel);
            totalAffectedRows += lastResult.affectedRows;
            if (!lastResult.error.isEmpty() || lastResult.cancelled)
                break;
        }

        const QString err = (lastResult.cancelled && lastResult.error.isEmpty())
            ? QStringLiteral("query cancelled")
            : lastResult.error;
        return {200, queryPayloadJson(lastResult.columns, lastResult.rows, timer.elapsed(),
                                      totalAffectedRows, lastResult.truncated, err)};
    } catch (const std::exception &error) {
        return failOutcome(200, QString::fromUtf8(error.what()));
    }
}

struct JsonOutcome {
    int httpStatus = 200;
    QByteArray payload;
};

JsonOutcome executeSchemaTask(const WebWorkbenchConfig &config,
                              std::optional<ConnectionProfile> resolvedProfile,
                              const QString &connectionId,
                              const QString &requestedDatabase,
                              const Cancellation &cancel) {
    const auto failOutcome = [](int status, const QString &message) -> JsonOutcome {
        return {status, QJsonDocument(QJsonObject{{QStringLiteral("error"), message}}).toJson(QJsonDocument::Compact)};
    };

    if (cancel && cancel->load())
        return failOutcome(200, QStringLiteral("request cancelled"));

    ConnectionProfile profile;
    int resolveStatus = 200;
    QString resolveErr;
    if (!resolveEffectiveProfile(config, std::move(resolvedProfile), connectionId, requestedDatabase,
                                 profile, resolveStatus, resolveErr)) {
        return failOutcome(resolveStatus, resolveErr);
    }

    try {
        auto db = connectDatabase(profile);
        if (cancel && cancel->load())
            return failOutcome(200, QStringLiteral("request cancelled"));
        const QStringList allTables = db->tables();
        const bool truncated = allTables.size() > maxSchemaTables;
        const int count = static_cast<int>(std::min<qsizetype>(allTables.size(), maxSchemaTables));
        QJsonArray tablesJson;
        for (int i = 0; i < count; ++i)
            tablesJson.append(allTables.at(i));
        QJsonObject body;
        body.insert(QStringLiteral("tables"), tablesJson);
        body.insert(QStringLiteral("truncated"), truncated);
        return {200, QJsonDocument(body).toJson(QJsonDocument::Compact)};
    } catch (const std::exception &error) {
        return failOutcome(500, QString::fromUtf8(error.what()));
    }
}

struct ClientState {
    QByteArray buffer;
    int bodyOffset = -1;
    qint64 contentLength = 0;
    QByteArray method;
    QByteArray path;
    QByteArray queryString;
    QHash<QByteArray, QByteArray> headers;
    bool dispatched = false;
    bool failed = false;
    Cancellation cancel;
};

struct SharedState {
    std::mutex mutex;
    std::condition_variable cv;
    bool stopping = false;
    int activeWorkers = 0;
    QVector<Cancellation> activeCancellations;
};

} // namespace

struct WebWorkbenchServer::Impl {
    WebWorkbenchServer *owner = nullptr;
    WebWorkbenchConfig config;
    QTcpServer *tcpServer = nullptr;
    std::function<QVector<ConnectionProfile>()> profilesProvider;
    std::shared_ptr<SharedState> shared = std::make_shared<SharedState>();
    QSet<QTcpSocket *> openSockets;

    void onNewConnection();
    void handleReadyRead(QTcpSocket *socket, const std::shared_ptr<ClientState> &client);
    bool parseHeaders(QTcpSocket *socket, ClientState &client, int headerEnd);
    void dispatchRequest(QTcpSocket *socket, const std::shared_ptr<ClientState> &client, const QByteArray &body);
    void spawnQueryWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                          std::optional<ConnectionProfile> resolvedProfile,
                          const QString &connectionId, const QString &database, const QString &sql);
    void spawnSchemaWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                           std::optional<ConnectionProfile> resolvedProfile,
                           const QString &connectionId, const QString &database);
    void spawnConnectionsWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client, const QString &projectFilter);
    template <typename Fn>
    void spawnJsonWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                         const QByteArray &busyBody, Fn &&task);
};

WebWorkbenchServer::WebWorkbenchServer(WebWorkbenchConfig config, QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    impl_->owner = this;
    impl_->config = std::move(config);
    impl_->tcpServer = new QTcpServer(this);
    connect(impl_->tcpServer, &QTcpServer::newConnection, this, [this] {
        impl_->onNewConnection();
    });
}

WebWorkbenchServer::~WebWorkbenchServer() {
    stop();
}

bool WebWorkbenchServer::start(QString *error) {
    if (impl_->tcpServer->isListening())
        return true;

    {
        std::lock_guard<std::mutex> lock(impl_->shared->mutex);
        impl_->shared->stopping = false;
    }

    const QString bind = impl_->config.bindAddress.trimmed();
    QHostAddress address = bind.isEmpty() ? QHostAddress(QHostAddress::LocalHost) : QHostAddress(bind);
    if (address.isNull()) {
        if (error)
            *error = QStringLiteral("Invalid bind address: %1").arg(impl_->config.bindAddress);
        return false;
    }

    if (!impl_->tcpServer->listen(address, impl_->config.port)) {
        if (error)
            *error = impl_->tcpServer->errorString();
        return false;
    }
    return true;
}

void WebWorkbenchServer::stop() {
    if (!impl_)
        return;

    if (impl_->tcpServer->isListening())
        impl_->tcpServer->close();

    {
        std::lock_guard<std::mutex> lock(impl_->shared->mutex);
        impl_->shared->stopping = true;
        for (const auto &token : std::as_const(impl_->shared->activeCancellations)) {
            if (token)
                token->store(true);
        }
    }

    const auto sockets = impl_->openSockets.values();
    for (QTcpSocket *socket : sockets) {
        if (socket) {
            socket->abort();
            socket->deleteLater();
        }
    }
    impl_->openSockets.clear();

    std::unique_lock<std::mutex> lock(impl_->shared->mutex);
    impl_->shared->cv.wait(lock, [this] { return impl_->shared->activeWorkers == 0; });
}

bool WebWorkbenchServer::isListening() const {
    return impl_->tcpServer && impl_->tcpServer->isListening();
}

quint16 WebWorkbenchServer::serverPort() const {
    return impl_->tcpServer ? impl_->tcpServer->serverPort() : 0;
}

void WebWorkbenchServer::setProfilesProvider(std::function<QVector<ConnectionProfile>()> provider) {
    impl_->profilesProvider = std::move(provider);
}

void WebWorkbenchServer::Impl::onNewConnection() {
    while (tcpServer->hasPendingConnections()) {
        QTcpSocket *socket = tcpServer->nextPendingConnection();
        if (!socket)
            continue;

        if (openSockets.size() >= maxConcurrentSockets) {
            writeJsonError(socket, 503, QStringLiteral("server busy"));
            socket->deleteLater();
            continue;
        }

        openSockets.insert(socket);
        socket->setReadBufferSize(maxBodyBytes + maxHeaderBytes + 4096);
        const auto client = std::make_shared<ClientState>();

        QObject::connect(socket, &QTcpSocket::disconnected, owner, [this, socket, client] {
            if (client->cancel)
                client->cancel->store(true);
            openSockets.remove(socket);
            socket->deleteLater();
        });
        QObject::connect(socket, &QTcpSocket::readyRead, owner, [this, socket, client] {
            handleReadyRead(socket, client);
        });
        QTimer::singleShot(requestTimeoutMs, socket, [socket, client] {
            if (!client->dispatched && !client->failed && socket->state() == QAbstractSocket::ConnectedState) {
                client->failed = true;
                writeJsonError(socket, 408, QStringLiteral("request timeout"));
            }
        });

        if (socket->bytesAvailable() > 0)
            handleReadyRead(socket, client);
    }
}

void WebWorkbenchServer::Impl::handleReadyRead(QTcpSocket *socket, const std::shared_ptr<ClientState> &client) {
    if (client->dispatched || client->failed) {
        socket->readAll();
        return;
    }

    client->buffer += socket->readAll();
    if (client->bodyOffset < 0) {
        const int headerEnd = client->buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            if (client->buffer.size() > maxHeaderBytes) {
                client->failed = true;
                writeJsonError(socket, 431, QStringLiteral("headers too large"));
            }
            return;
        }
        if (headerEnd > maxHeaderBytes) {
            client->failed = true;
            writeJsonError(socket, 431, QStringLiteral("headers too large"));
            return;
        }
        if (!parseHeaders(socket, *client, headerEnd)) {
            client->failed = true;
            return;
        }
    }

    const qint64 availableBody = static_cast<qint64>(client->buffer.size()) - client->bodyOffset;
    if (availableBody < client->contentLength)
        return;

    const QByteArray body = client->buffer.mid(client->bodyOffset, static_cast<int>(client->contentLength));
    client->buffer.clear();
    client->dispatched = true;
    dispatchRequest(socket, client, body);
}

bool WebWorkbenchServer::Impl::parseHeaders(QTcpSocket *socket, ClientState &client, int headerEnd) {
    const QList<QByteArray> lines = client.buffer.left(headerEnd).split('\n');
    if (lines.isEmpty()) {
        writeJsonError(socket, 400, QStringLiteral("empty request"));
        return false;
    }

    const QList<QByteArray> requestLine = lines.at(0).trimmed().split(' ');
    if (requestLine.size() != 3 ||
        (requestLine.at(2) != "HTTP/1.1" && requestLine.at(2) != "HTTP/1.0")) {
        writeJsonError(socket, 400, QStringLiteral("malformed request line"));
        return false;
    }

    client.method = requestLine.at(0).toUpper();
    const QByteArray target = requestLine.at(1);
    const int queryIndex = target.indexOf('?');
    client.path = queryIndex >= 0 ? target.left(queryIndex) : target;
    client.queryString = queryIndex >= 0 ? target.mid(queryIndex + 1) : QByteArray();

    static const QSet<QByteArray> singletonHeaders{
        QByteArrayLiteral("content-length"),
        QByteArrayLiteral("transfer-encoding"),
        QByteArrayLiteral("authorization"),
        QByteArrayLiteral("host"),
    };

    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        const int colon = line.indexOf(':');
        if (colon <= 0) {
            writeJsonError(socket, 400, QStringLiteral("malformed header"));
            return false;
        }
        const QByteArray name = line.left(colon).trimmed().toLower();
        const QByteArray value = line.mid(colon + 1).trimmed();
        if (name.isEmpty()) {
            writeJsonError(socket, 400, QStringLiteral("malformed header"));
            return false;
        }
        if (singletonHeaders.contains(name) && client.headers.contains(name)) {
            writeJsonError(socket, 400, QStringLiteral("duplicate header"));
            return false;
        }
        client.headers.insert(name, value);
    }

    if (client.headers.contains(QByteArrayLiteral("transfer-encoding"))) {
        writeJsonError(socket, 400, QStringLiteral("transfer-encoding not supported"));
        return false;
    }

    if (client.headers.contains(QByteArrayLiteral("content-length"))) {
        const QByteArray rawLen = client.headers.value(QByteArrayLiteral("content-length"));
        bool ok = false;
        const qint64 len = rawLen.toLongLong(&ok);
        if (!ok || len < 0) {
            writeJsonError(socket, 400, QStringLiteral("invalid content-length"));
            return false;
        }
        if (len > maxBodyBytes) {
            writeJsonError(socket, 413, QStringLiteral("payload too large"));
            return false;
        }
        if (client.method == "GET" && len > 0) {
            writeJsonError(socket, 400, QStringLiteral("get request cannot contain a body"));
            return false;
        }
        client.contentLength = len;
    } else if (client.method == "POST") {
        writeJsonError(socket, 411, QStringLiteral("content-length required"));
        return false;
    }

    client.bodyOffset = headerEnd + 4;
    return true;
}

void WebWorkbenchServer::Impl::dispatchRequest(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                                               const QByteArray &body) {
    if (client->path == "/") {
        if (client->method != "GET") {
            writeJsonError(socket, 405, QStringLiteral("method not allowed"));
            return;
        }
        writeHttpResponse(socket, 200, QByteArrayLiteral("text/html; charset=utf-8"),
                          WebWorkbenchServer::renderWorkbenchHtml());
        return;
    }

    if (client->path == "/api/health") {
        if (client->method != "GET") {
            writeJsonError(socket, 405, QStringLiteral("method not allowed"));
            return;
        }
        writeJsonResponse(socket, 200, QJsonDocument(QJsonObject{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("readOnly"), config.readOnlyMode},
        }));
        return;
    }

    if (client->path == "/api/projects") {
        if (client->method != "GET") { writeJsonError(socket, 405, QStringLiteral("method not allowed")); return; }
        if (!isAuthorizedRequest(config, client->headers.value(QByteArrayLiteral("authorization")))) { writeJsonError(socket, 401, QStringLiteral("unauthorized")); return; }
        writeJsonResponse(socket, 200, QJsonDocument(serializeWebWorkbenchProjects(config.dataDirectory)));
        return;
    }
    if (client->path == "/api/connections") {
        if (client->method != "GET") { writeJsonError(socket, 405, QStringLiteral("method not allowed")); return; }
        if (!isAuthorizedRequest(config, client->headers.value(QByteArrayLiteral("authorization")))) { writeJsonError(socket, 401, QStringLiteral("unauthorized")); return; }
        const QString projFilter = QUrlQuery(QString::fromUtf8(client->queryString)).queryItemValue(QStringLiteral("project"), QUrl::FullyDecoded).trimmed();
        if (profilesProvider) {
            const auto profiles = profilesProvider();
            QVector<ConnectionProject> projects;
            if (!config.dataDirectory.trimmed().isEmpty()) projects = ProfileStore(localStorePath(config.dataDirectory)).loadProjects().projects;
            writeJsonResponse(socket, 200, QJsonDocument(serializeWebWorkbenchConnections(profiles, projects, projFilter, config.readOnlyMode)));
            return;
        }
        spawnConnectionsWorker(socket, client, projFilter);
        return;
    }

    if (client->path == "/api/schema") {
        if (client->method != "GET") {
            writeJsonError(socket, 405, QStringLiteral("method not allowed"));
            return;
        }
        if (!isAuthorizedRequest(config, client->headers.value(QByteArrayLiteral("authorization")))) {
            writeJsonError(socket, 401, QStringLiteral("unauthorized"));
            return;
        }
        const QUrlQuery query(QString::fromUtf8(client->queryString));
        const QString connectionId = query.queryItemValue(QStringLiteral("connectionId"), QUrl::FullyDecoded).trimmed();
        const QString database = query.queryItemValue(QStringLiteral("database"), QUrl::FullyDecoded);
        if (connectionId.isEmpty()) {
            writeJsonError(socket, 400, QStringLiteral("connectionId is required"));
            return;
        }

        std::optional<ConnectionProfile> resolvedProfile;
        if (profilesProvider) {
            resolvedProfile = findProfileById(profilesProvider(), connectionId);
            if (!resolvedProfile.has_value()) {
                writeJsonError(socket, 404, QStringLiteral("connection not found"));
                return;
            }
        } else if (config.dataDirectory.trimmed().isEmpty()) {
            writeJsonError(socket, 404, QStringLiteral("connection store unavailable"));
            return;
        }

        spawnSchemaWorker(socket, client, std::move(resolvedProfile), connectionId, database);
        return;
    }

    if (client->path == "/api/query") {
        if (client->method != "POST") {
            writeJsonError(socket, 405, QStringLiteral("method not allowed"));
            return;
        }
        if (!isAuthorizedRequest(config, client->headers.value(QByteArrayLiteral("authorization")))) {
            writeJsonError(socket, 401, QStringLiteral("unauthorized"));
            return;
        }
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            writeJsonResponse(socket, 400, QJsonDocument(queryPayloadJson(
                {}, {}, 0, 0, false, QStringLiteral("invalid json body"))));
            return;
        }
        const QJsonObject obj = doc.object();
        const QString connectionId = obj.value(QStringLiteral("connectionId")).toString().trimmed();
        const QString database = obj.value(QStringLiteral("database")).toString();
        const QString sql = obj.value(QStringLiteral("sql")).toString();
        if (connectionId.isEmpty() || sql.trimmed().isEmpty() || sql.contains(QChar::Null)) {
            writeJsonResponse(socket, 400, QJsonDocument(queryPayloadJson(
                {}, {}, 0, 0, false, QStringLiteral("connectionId and non-empty sql are required"))));
            return;
        }

        std::optional<ConnectionProfile> resolvedProfile;
        if (profilesProvider) {
            resolvedProfile = findProfileById(profilesProvider(), connectionId);
            if (!resolvedProfile.has_value()) {
                writeJsonResponse(socket, 404, QJsonDocument(queryPayloadJson(
                    {}, {}, 0, 0, false, QStringLiteral("connection not found"))));
                return;
            }
        } else if (config.dataDirectory.trimmed().isEmpty()) {
            writeJsonResponse(socket, 404, QJsonDocument(queryPayloadJson(
                {}, {}, 0, 0, false, QStringLiteral("connection store unavailable"))));
            return;
        }

        spawnQueryWorker(socket, client, std::move(resolvedProfile), connectionId, database, sql);
        return;
    }

    writeJsonError(socket, 404, QStringLiteral("not found"));
}

template <typename Fn>
void WebWorkbenchServer::Impl::spawnJsonWorker(QTcpSocket *socket,
                                             const std::shared_ptr<ClientState> &client,
                                             const QByteArray &busyBody,
                                             Fn &&task) {
    const Cancellation cancel = cancellation();
    client->cancel = cancel;

    {
        std::lock_guard<std::mutex> lock(shared->mutex);
        if (shared->stopping || shared->activeWorkers >= maxConcurrentQueries) {
            writeHttpResponse(socket, 503, QByteArrayLiteral("application/json; charset=utf-8"), busyBody);
            return;
        }
        ++shared->activeWorkers;
        shared->activeCancellations.append(cancel);
    }

    const QPointer<WebWorkbenchServer> ownerGuard(owner);
    const QPointer<QTcpSocket> socketGuard(socket);
    const std::shared_ptr<SharedState> state = shared;

    std::thread([ownerGuard, socketGuard, state, cancel, fn = std::forward<Fn>(task)]() mutable {
        const JsonOutcome outcome = fn(cancel);

        bool canReply = false;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            canReply = !state->stopping && !(cancel && cancel->load());
        }
        if (canReply && ownerGuard) {
            const QByteArray payload = outcome.payload;
            const int status = outcome.httpStatus;
            QMetaObject::invokeMethod(
                ownerGuard,
                [state, socketGuard, status, payload] {
                    {
                        std::lock_guard<std::mutex> lock(state->mutex);
                        if (state->stopping)
                            return;
                    }
                    if (socketGuard) {
                        writeHttpResponse(socketGuard, status,
                                          QByteArrayLiteral("application/json; charset=utf-8"), payload);
                    }
                },
                Qt::QueuedConnection);
        }

        std::lock_guard<std::mutex> lock(state->mutex);
        state->activeCancellations.removeOne(cancel);
        --state->activeWorkers;
        state->cv.notify_all();
    }).detach();
}

void WebWorkbenchServer::Impl::spawnConnectionsWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client, const QString &projectFilter) {
    const QString dataDir = config.dataDirectory;
    const bool readOnlyMode = config.readOnlyMode;
    const QByteArray busyBody = QJsonDocument(QJsonObject{{QStringLiteral("error"), QStringLiteral("server busy")}}).toJson(QJsonDocument::Compact);
    spawnJsonWorker(socket, client, busyBody, [dataDir, readOnlyMode, projectFilter](const Cancellation &) -> JsonOutcome {
        try {
            WorkspaceProfiles ws;
            if (!dataDir.trimmed().isEmpty()) ws = ProfileStore(localStorePath(dataDir)).loadWorkspace();
            return {200, QJsonDocument(serializeWebWorkbenchConnections(ws.connections, ws.projects, projectFilter, readOnlyMode)).toJson(QJsonDocument::Compact)};
        } catch (const std::exception &error) {
            return {500, QJsonDocument(QJsonObject{{QStringLiteral("error"), QString::fromUtf8(error.what())}}).toJson(QJsonDocument::Compact)};
        }
    });
}

void WebWorkbenchServer::Impl::spawnSchemaWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                                               std::optional<ConnectionProfile> resolvedProfile,
                                               const QString &connectionId, const QString &database) {
    const WebWorkbenchConfig cfg = config;
    const QByteArray busyBody =
        QJsonDocument(QJsonObject{{QStringLiteral("error"), QStringLiteral("server busy")}}).toJson(QJsonDocument::Compact);

    spawnJsonWorker(socket, client, busyBody,
                    [cfg, resolvedProfile = std::move(resolvedProfile), connectionId, database](
                        const Cancellation &cancel) mutable -> JsonOutcome {
                        return executeSchemaTask(cfg, std::move(resolvedProfile), connectionId, database, cancel);
                    });
}

void WebWorkbenchServer::Impl::spawnQueryWorker(QTcpSocket *socket, const std::shared_ptr<ClientState> &client,
                                              std::optional<ConnectionProfile> resolvedProfile,
                                              const QString &connectionId, const QString &database,
                                              const QString &sql) {
    const WebWorkbenchConfig cfg = config;
    const QByteArray busyBody = QJsonDocument(queryPayloadJson(
        {}, {}, 0, 0, false, QStringLiteral("too many concurrent queries"))).toJson(QJsonDocument::Compact);

    spawnJsonWorker(socket, client, busyBody,
                    [cfg, resolvedProfile = std::move(resolvedProfile), connectionId, database, sql](
                        const Cancellation &cancel) mutable -> JsonOutcome {
                        const QueryExecutionOutcome outcome =
                            executeQueryTask(cfg, std::move(resolvedProfile), connectionId, database, sql, cancel);
                        return {outcome.httpStatus, QJsonDocument(outcome.payload).toJson(QJsonDocument::Compact)};
                    });
}

QByteArray WebWorkbenchServer::renderWorkbenchHtml() {
    return QByteArrayLiteral(R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Quesail Web Workbench</title>
<style>
:root {
  color-scheme: dark;
  --bg: #0f172a;
  --surface: #1e293b;
  --surface-2: #0b1220;
  --border: #334155;
  --text: #e2e8f0;
  --muted: #94a3b8;
  --accent: #38bdf8;
  --accent-strong: #0284c7;
  --ok: #22c55e;
  --warn: #f59e0b;
  --err: #ef4444;
}
* { box-sizing: border-box; }
body {
  margin: 0;
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
  background: var(--bg);
  color: var(--text);
  min-height: 100vh;
  display: flex;
  flex-direction: column;
}
header {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  padding: 12px 20px;
  background: var(--surface);
  border-bottom: 1px solid var(--border);
}
.brand {
  display: flex;
  align-items: center;
  gap: 10px;
  font-weight: 600;
  font-size: 16px;
}
.badge {
  display: inline-block;
  padding: 2px 8px;
  border-radius: 999px;
  font-size: 12px;
  font-weight: 600;
  background: rgba(56, 189, 248, 0.15);
  color: var(--accent);
  border: 1px solid rgba(56, 189, 248, 0.35);
}
.badge.warn {
  background: rgba(245, 158, 11, 0.15);
  color: var(--warn);
  border-color: rgba(245, 158, 11, 0.35);
}
main {
  flex: 1;
  display: flex;
  flex-direction: column;
  gap: 14px;
  padding: 16px 20px;
  max-width: 1400px;
  width: 100%;
  margin: 0 auto;
}
.card {
  background: var(--surface);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 14px;
}
.row {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 10px;
}
label {
  font-size: 13px;
  color: var(--muted);
}
input, select, textarea, button {
  font: inherit;
  border-radius: 7px;
  border: 1px solid var(--border);
  background: var(--surface-2);
  color: var(--text);
}
input, select {
  padding: 7px 10px;
  min-width: 180px;
}
input[type="password"] {
  min-width: 240px;
}
textarea {
  width: 100%;
  min-height: 140px;
  padding: 10px 12px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-size: 13px;
  line-height: 1.45;
  resize: vertical;
}
button {
  padding: 7px 14px;
  cursor: pointer;
  background: var(--surface);
  font-weight: 500;
}
button.primary {
  background: var(--accent-strong);
  border-color: var(--accent);
  color: #ffffff;
}
button:disabled {
  opacity: 0.55;
  cursor: not-allowed;
}
.status-line {
  font-size: 13px;
  color: var(--muted);
}
.error-box {
  display: none;
  padding: 10px 12px;
  border-radius: 8px;
  background: rgba(239, 68, 68, 0.14);
  border: 1px solid rgba(239, 68, 68, 0.45);
  color: #fecaca;
  font-size: 13px;
  white-space: pre-wrap;
}
.table-wrap {
  overflow: auto;
  max-height: 55vh;
  border: 1px solid var(--border);
  border-radius: 8px;
  background: var(--surface-2);
}
table {
  width: 100%;
  border-collapse: collapse;
  font-size: 13px;
}
th, td {
  padding: 7px 10px;
  border-bottom: 1px solid var(--border);
  border-right: 1px solid var(--border);
  text-align: left;
  vertical-align: top;
  white-space: pre-wrap;
  word-break: break-word;
  max-width: 420px;
}
th {
  position: sticky;
  top: 0;
  background: var(--surface);
  font-weight: 600;
}
.null-val {
  color: var(--muted);
  font-style: italic;
}
.workbench-grid {
  display: grid;
  grid-template-columns: 260px minmax(0, 1fr);
  gap: 14px;
  align-items: start;
}
@media (max-width: 900px) {
  .workbench-grid {
    grid-template-columns: 1fr;
  }
}
.workbench-main {
  display: flex;
  flex-direction: column;
  gap: 14px;
  min-width: 0;
}
.schema-header {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 8px;
  margin-bottom: 10px;
}
.schema-title {
  font-size: 14px;
  font-weight: 600;
}
.schema-list {
  list-style: none;
  margin: 8px 0 0;
  padding: 0;
  max-height: 55vh;
  overflow: auto;
  border: 1px solid var(--border);
  border-radius: 8px;
  background: var(--surface-2);
}
.schema-item {
  width: 100%;
  text-align: left;
  border: 0;
  border-bottom: 1px solid var(--border);
  border-radius: 0;
  background: transparent;
  padding: 7px 10px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-size: 12px;
}
.schema-item:hover {
  background: rgba(56, 189, 248, 0.12);
}
</style>
</head>
<body>
<header>
  <div class="brand">
    <span>Quesail Web Workbench</span>
    <span id="modeBadge" class="badge">Checking</span>
  </div>
  <div id="healthStatus" class="status-line">Connecting</div>
</header>
<main>
  <section class="card">
    <div class="row">
      <label for="tokenInput">Access Token</label>
      <input id="tokenInput" type="password" placeholder="Enter Bearer token" autocomplete="off">
      <button id="loginBtn" class="primary" type="button">Connect</button>
      <button id="clearTokenBtn" type="button">Clear</button>
      <span id="authStatus" class="status-line"></span>
    </div>
  </section>

  <div class="workbench-grid">
    <aside class="card">
      <div class="schema-header">
        <span class="schema-title">Schema</span>
        <button id="schemaBtn" type="button" disabled>Load Schema</button>
      </div>
      <div id="schemaStatus" class="status-line">Select a connection</div>
      <ul id="schemaList" class="schema-list"></ul>
    </aside>

    <div class="workbench-main">
      <section class="card">
        <div class="row" style="margin-bottom: 10px;">
          <label for="projectSelect">Project</label>
          <select id="projectSelect" disabled><option value="">All connections</option></select>
          <label for="connectionSelect">Connection</label>
          <select id="connectionSelect" disabled>
            <option value="">No connections loaded</option>
          </select>
          <label for="databaseInput">Database</label>
          <input id="databaseInput" type="text" placeholder="Optional database override" disabled>
          <button id="refreshBtn" type="button" disabled>Refresh</button>
        </div>
        <textarea id="sqlInput" placeholder="SELECT 1 + 1 AS value;" spellcheck="false"></textarea>
        <div class="row" style="margin-top: 10px; justify-content: space-between;">
          <div class="row">
            <button id="runBtn" class="primary" type="button" disabled>Run</button>
            <span class="status-line">Ctrl/Cmd + Enter to execute</span>
          </div>
          <span id="queryMeta" class="status-line"></span>
        </div>
      </section>

      <div id="errorBox" class="error-box"></div>

      <section class="card">
        <div class="table-wrap">
          <table id="resultsTable">
            <thead></thead>
            <tbody></tbody>
          </table>
        </div>
      </section>
    </div>
  </div>
</main>
<script>
(function () {
  const tokenInput = document.getElementById("tokenInput");
  const loginBtn = document.getElementById("loginBtn");
  const clearTokenBtn = document.getElementById("clearTokenBtn");
  const authStatus = document.getElementById("authStatus");
  const modeBadge = document.getElementById("modeBadge");
  const healthStatus = document.getElementById("healthStatus");
  const projectSelect = document.getElementById("projectSelect");
  const connectionSelect = document.getElementById("connectionSelect");
  const databaseInput = document.getElementById("databaseInput");
  const refreshBtn = document.getElementById("refreshBtn");
  const schemaBtn = document.getElementById("schemaBtn");
  const schemaStatus = document.getElementById("schemaStatus");
  const schemaList = document.getElementById("schemaList");
  const sqlInput = document.getElementById("sqlInput");
  const runBtn = document.getElementById("runBtn");
  const queryMeta = document.getElementById("queryMeta");
  const errorBox = document.getElementById("errorBox");
  const resultsHead = document.querySelector("#resultsTable thead");
  const resultsBody = document.querySelector("#resultsTable tbody");

  let authToken = sessionStorage.getItem("quesail_web_token") || "";
  if (authToken) tokenInput.value = authToken;

  function showError(msg) {
    if (!msg) {
      errorBox.style.display = "none";
      errorBox.textContent = "";
      return;
    }
    errorBox.style.display = "block";
    errorBox.textContent = msg;
  }

  function clearTable() {
    resultsHead.textContent = "";
    resultsBody.textContent = "";
  }

  function setControlsEnabled(enabled) {
    connectionSelect.disabled = !enabled;
    databaseInput.disabled = !enabled;
    refreshBtn.disabled = !enabled;
    schemaBtn.disabled = !enabled || !connectionSelect.value;
    runBtn.disabled = !enabled || !connectionSelect.value;
  }

  function clearSchema() {
    schemaList.textContent = "";
    schemaStatus.textContent = connectionSelect.value ? "Click Load Schema" : "Select a connection";
  }

  async function loadSchema() {
    const connectionId = connectionSelect.value;
    if (!authToken || !connectionId) {
      clearSchema();
      return;
    }
    schemaBtn.disabled = true;
    schemaStatus.textContent = "Loading schema";
    try {
      const url = "/api/schema?connectionId=" + encodeURIComponent(connectionId) +
                  "&database=" + encodeURIComponent(databaseInput.value);
      const res = await fetch(url, {
        headers: { "Authorization": "Bearer " + authToken }
      });
      const data = await res.json();
      if (res.status === 401) {
        authStatus.textContent = "Unauthorized";
        showError("Session unauthorized. Re-enter Bearer token.");
        schemaStatus.textContent = "Unauthorized";
        return;
      }
      if (!res.ok || data.error) {
        schemaStatus.textContent = data.error || "Schema load failed";
        return;
      }
      schemaList.textContent = "";
      const tables = Array.isArray(data.tables) ? data.tables : [];
      for (const tableName of tables) {
        const li = document.createElement("li");
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = "schema-item";
        btn.textContent = String(tableName);
        btn.addEventListener("click", () => {
          const quoted = String(tableName).replace(/"/g, "\"\"");
          sqlInput.value = 'SELECT * FROM "' + quoted + '" LIMIT 100;';
        });
        li.appendChild(btn);
        schemaList.appendChild(li);
      }
      schemaStatus.textContent = tables.length + " object" + (tables.length === 1 ? "" : "s") +
                                 (data.truncated ? " (truncated)" : "");
    } catch (err) {
      schemaStatus.textContent = "Failed to load schema";
    } finally {
      schemaBtn.disabled = !connectionSelect.value;
    }
  }

  async function checkHealth() {
    try {
      const res = await fetch("/api/health");
      const data = await res.json();
      healthStatus.textContent = res.ok && data.status === "ok" ? "Server Ready" : "Server Degraded";
      modeBadge.textContent = data.readOnly ? "Read-Only" : "Read-Write";
      modeBadge.className = data.readOnly ? "badge" : "badge warn";
    } catch (err) {
      healthStatus.textContent = "Server Unreachable";
    }
  }

  async function loadProjects() {
    if (!authToken || !projectSelect) return;
    try {
      const res = await fetch("/api/projects", { headers: { "Authorization": "Bearer " + authToken } });
      if (!res.ok) return;
      const data = await res.json();
      const prev = projectSelect.value;
      projectSelect.textContent = "";
      const addOpt = (v, t) => { const o = document.createElement("option"); o.value = v; o.textContent = t; projectSelect.appendChild(o); };
      addOpt("", "All connections"); addOpt("__global__", "Global only");
      for (const p of (data.projects || [])) addOpt(p.id, p.name + (p.defaultReadOnly ? " [RO]" : ""));
      projectSelect.value = prev || data.activeProjectId || "";
      projectSelect.disabled = false;
    } catch (_) {}
  }
  async function loadConnections() {
    showError("");
    if (!authToken) {
      authStatus.textContent = "Token required";
      setControlsEnabled(false);
      return;
    }
    try {
      const proj = projectSelect ? projectSelect.value : "";
      const url = proj ? "/api/connections?project=" + encodeURIComponent(proj) : "/api/connections";
      const res = await fetch(url, { headers: { "Authorization": "Bearer " + authToken } });
      if (res.status === 401) {
        authStatus.textContent = "Unauthorized";
        setControlsEnabled(false);
        showError("Invalid or missing Bearer token.");
        return;
      }
      const list = await res.json();
      if (!res.ok || !Array.isArray(list)) {
        showError((list && list.error) || "Failed to load connections.");
        return;
      }
      connectionSelect.textContent = "";
      if (list.length === 0) {
        const opt = document.createElement("option");
        opt.value = "";
        opt.textContent = "No connections configured";
        connectionSelect.appendChild(opt);
      } else {
        for (const item of list) {
          const opt = document.createElement("option");
          opt.value = item.id;
          const ro = item.readOnly ? " [RO]" : "";
          opt.textContent = item.name + " (" + item.driver + ")" + ro;
          connectionSelect.appendChild(opt);
        }
      }
      authStatus.textContent = "Connected (" + list.length + " profiles)";
      setControlsEnabled(true);
    } catch (err) {
      showError("Network error while loading connections.");
      setControlsEnabled(false);
    }
  }

  async function runQuery() {
    showError("");
    const connectionId = connectionSelect.value;
    const sql = sqlInput.value;
    if (!connectionId || !sql.trim()) {
      showError("Select a connection and enter a SQL statement.");
      return;
    }
    runBtn.disabled = true;
    queryMeta.textContent = "Running";
    try {
      const res = await fetch("/api/query", {
        method: "POST",
        headers: {
          "Authorization": "Bearer " + authToken,
          "Content-Type": "application/json"
        },
        body: JSON.stringify({
          connectionId: connectionId,
          database: databaseInput.value,
          sql: sql
        })
      });
      const data = await res.json();
      if (res.status === 401) {
        authStatus.textContent = "Unauthorized";
        showError("Session unauthorized. Re-enter Bearer token.");
        queryMeta.textContent = "";
        return;
      }
      clearTable();
      if (Array.isArray(data.columns) && data.columns.length > 0) {
        const tr = document.createElement("tr");
        for (const col of data.columns) {
          const th = document.createElement("th");
          th.textContent = String(col);
          tr.appendChild(th);
        }
        resultsHead.appendChild(tr);
      }
      if (Array.isArray(data.rows)) {
        for (const row of data.rows) {
          const tr = document.createElement("tr");
          for (const cell of row) {
            const td = document.createElement("td");
            if (cell === null || cell === undefined) {
              td.className = "null-val";
              td.textContent = "NULL";
            } else if (typeof cell === "object") {
              td.textContent = JSON.stringify(cell);
            } else {
              td.textContent = String(cell);
            }
            tr.appendChild(td);
          }
          resultsBody.appendChild(tr);
        }
      }
      const rowCount = Array.isArray(data.rows) ? data.rows.length : 0;
      const parts = [
        rowCount + " row" + (rowCount === 1 ? "" : "s"),
        (data.elapsedMs || 0) + " ms"
      ];
      if (data.affectedRows) parts.push("affected: " + data.affectedRows);
      if (data.truncated) parts.push("truncated");
      queryMeta.textContent = parts.join(" | ");
      if (data.error) showError(data.error);
    } catch (err) {
      showError("Query request failed.");
      queryMeta.textContent = "";
    } finally {
      runBtn.disabled = !connectionSelect.value;
    }
  }

  loginBtn.addEventListener("click", () => {
    authToken = tokenInput.value.trim();
    if (authToken) sessionStorage.setItem("quesail_web_token", authToken); else sessionStorage.removeItem("quesail_web_token");
    loadProjects().then(loadConnections);
  });
  if (projectSelect) projectSelect.addEventListener("change", loadConnections);

  clearTokenBtn.addEventListener("click", () => {
    authToken = "";
    tokenInput.value = "";
    sessionStorage.removeItem("quesail_web_token");
    connectionSelect.textContent = "";
    const opt = document.createElement("option");
    opt.value = "";
    opt.textContent = "No connections loaded";
    connectionSelect.appendChild(opt);
    authStatus.textContent = "Cleared";
    setControlsEnabled(false);
    clearSchema();
    clearTable();
    showError("");
  });

  refreshBtn.addEventListener("click", loadConnections);
  schemaBtn.addEventListener("click", loadSchema);
  connectionSelect.addEventListener("change", () => {
    const hasConn = Boolean(connectionSelect.value);
    runBtn.disabled = !hasConn;
    schemaBtn.disabled = !hasConn;
    clearSchema();
  });
  runBtn.addEventListener("click", runQuery);
  sqlInput.addEventListener("keydown", (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
      e.preventDefault();
      if (!runBtn.disabled) runQuery();
    }
  });

  checkHealth();
  if (authToken) loadProjects().then(loadConnections);
})();
</script>
</body>
</html>)HTML");
}

} // namespace quesail
