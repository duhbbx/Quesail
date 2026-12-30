#include "http_json.hpp"
#include "collector.hpp"
#include "quesail/i18n.hpp"
#include <QEventLoop>
#include <QFile>
#include <QSslKey>
#include <QSslError>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>

namespace quesail::native {
namespace {
constexpr int responseLimit = 8 * 1024 * 1024;
}

QByteArray HttpResponse::header(const QByteArray &name) const {
    for (const auto &header : headers)
        if (header.first.compare(name, Qt::CaseInsensitive) == 0) return header.second;
    return {};
}

QSslSocket::PeerVerifyMode HttpJsonTransport::effectiveHttpPeerVerifyMode(SslVerification verification) {
    return verification == SslVerification::Encryption
        ? QSslSocket::VerifyNone
        : QSslSocket::VerifyPeer;
}

QString HttpJsonTransport::formatHttpRedirectError(int status, const QByteArray &locationHeader) {
    const QString location = QString::fromUtf8(locationHeader).trimmed();
    if (location.isEmpty())
        return quesail::trText(QStringLiteral("服务端返回 %1 重定向，请确认协议（HTTP/HTTPS）并直接填写服务端点")).arg(status);
    return quesail::trText(QStringLiteral("服务端返回 %1 重定向至 %2，请直接填写最终端点（如切换为 HTTPS 或补全完整路径）"))
        .arg(status)
        .arg(location.left(256));
}

HttpJsonTransport::HttpJsonTransport(const ConnectionProfile &profile) {
    if (profile.proxy.type == ConnectionProxyType::None) {
        network_.setProxy(QNetworkProxy::NoProxy);
    } else {
        validateConnectionProxy(profile);
        const QNetworkProxy::ProxyType proxyType =
            profile.proxy.type == ConnectionProxyType::Socks5
                ? QNetworkProxy::Socks5Proxy
                : QNetworkProxy::HttpProxy;
        network_.setProxy(QNetworkProxy(proxyType, profile.proxy.host.trimmed(),
                                        quint16(profile.proxy.port),
                                        profile.proxy.user, profile.proxy.password));
    }
    origin_.setScheme(profile.tls ? "https" : "http");
    auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
    if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1, host.size() - 2);
    origin_.setHost(host);
    origin_.setPort(profile.transportPort ? profile.transportPort : profile.port);
    if (!origin_.isValid() || origin_.host().isEmpty()) fail("服务端地址无效");

    QString originalHost = profile.host.trimmed();
    if (originalHost.startsWith('[') && originalHost.endsWith(']'))
        originalHost = originalHost.mid(1, originalHost.size() - 2);
    const bool tunneled = (!originalHost.isEmpty() && originalHost.compare(origin_.host(), Qt::CaseInsensitive) != 0) ||
                          (profile.transportPort > 0 && profile.port > 0 && profile.transportPort != profile.port);
    if (tunneled && !originalHost.isEmpty()) {
        const int defaultPort = profile.tls ? 443 : 80;
        const int logicalPort = profile.port > 0 ? profile.port : origin_.port();
        const QString formattedHost = originalHost.contains(':') ? QLatin1Char('[') + originalHost + QLatin1Char(']') : originalHost;
        virtualHostHeader_ = (logicalPort > 0 && logicalPort != defaultPort
            ? QStringLiteral("%1:%2").arg(formattedHost).arg(logicalPort)
            : formattedHost).toUtf8();
    }
    if (profile.tls) {
        if (!profile.ssl.serverName.trimmed().isEmpty())
            peerName_ = profile.ssl.serverName.trimmed();
        else if (!originalHost.isEmpty())
            peerName_ = originalHost;
        else
            peerName_ = origin_.host();
        if (peerName_.startsWith('[') && peerName_.endsWith(']')) peerName_ = peerName_.mid(1, peerName_.size() - 2);
        tls_ = QSslConfiguration::defaultConfiguration();
        const auto verifyMode = effectiveHttpPeerVerifyMode(profile.ssl.verification);
        verifyPeer_ = (verifyMode != QSslSocket::VerifyNone);
        tls_.setPeerVerifyMode(verifyMode);
        tls_.setProtocol(QSsl::TlsV1_2OrLater);
        if (!profile.ssl.certificateFile.isEmpty()) {
            const auto certificates = QSslCertificate::fromPath(profile.ssl.certificateFile, QSsl::Pem);
            QFile input(profile.ssl.keyFile);
            if (certificates.isEmpty() || !input.open(QIODevice::ReadOnly) || input.size() > 1024 * 1024)
                fail("无法读取客户端证书或私钥");
            auto bytes = input.readAll();
            QSslKey key(bytes, QSsl::Rsa, QSsl::Pem);
            if (key.isNull()) key = QSslKey(bytes, QSsl::Ec, QSsl::Pem);
            bytes.fill('\0');
            if (key.isNull()) fail("请选择 PEM 格式的 RSA 或 EC 客户端私钥");
            tls_.setLocalCertificateChain(certificates);
            tls_.setPrivateKey(key);
        }
        if (!profile.ssl.caFile.isEmpty()) {
            const auto certificates = QSslCertificate::fromPath(profile.ssl.caFile, QSsl::Pem);
            if (certificates.isEmpty()) fail("无法读取 CA 证书");
            tls_.setCaCertificates(certificates);
        }
    }
}

QNetworkRequest HttpJsonTransport::webSocketRequest(const QByteArray &target,const HttpHeaders &headers) const {
    static const QRegularExpression atelierDebug(R"(\A/api/atelier/v[1-9][0-9]{0,2}/%25SYS/debug\z)");
    const bool debugger=atelierDebug.match(QString::fromLatin1(target)).hasMatch();
    if ((!debugger && target!="/ws" && !target.startsWith("/ws/v2/")) ||
        target.contains('#') || target.contains('?') || target.size()>16384)
        fail("WebSocket 路径无效。");
    auto origin=origin_;
    const bool tls=origin.scheme()=="https";
    if (tls && origin.host().compare(peerName_,Qt::CaseInsensitive)!=0)
        fail(debugger ? "Atelier WebSocket 需要连接主机与 TLS 验证名称一致。经 SSH 可使用 Web Gateway 的内网 HTTP 端口。"
                      : "WebSocket 需要连接主机与 TLS 验证名称一致。");
    origin.setScheme(tls?"wss":"ws");
    const auto url=QUrl::fromEncoded(origin.toEncoded()+target,QUrl::StrictMode);
    if (!url.isValid()) fail("WebSocket 地址无效。");
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader,"Quesail");
    for (const auto &header:headers) request.setRawHeader(header.first,header.second);
    if (tls) request.setSslConfiguration(tls_);
    return request;
}

QNetworkProxy HttpJsonTransport::proxy() const {
    return network_.proxy();
}

QByteArray HttpJsonTransport::basicAuth(const QString &user, const QString &password) {
    auto clear = (user + ':' + password).toUtf8();
    const auto encoded = "Basic " + clear.toBase64();
    clear.fill('\0');
    return encoded;
}

HttpResponse HttpJsonTransport::request(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                                        const HttpHeaders &headers, const Cancellation &cancel, int timeoutMs,
                                        const Consume &consume) {
    HttpResponse out;
    if (cancel && cancel->load()) { out.cancelled = true; return out; }
    if (!target.startsWith('/') || target.startsWith("//") || target.contains('\\') || target.contains('#') ||
        target.contains('\r') || target.contains('\n') || target.size() > 16384)
        fail("服务端返回了无效的请求路径");
    if (body.size() > responseLimit || timeoutMs <= 0) fail("HTTP 请求超过大小或时间限制");
    auto url = QUrl::fromEncoded(origin_.toEncoded() + target, QUrl::StrictMode);
    if (!url.isValid()) fail("HTTP 请求路径无效");
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, "Quesail");
    request.setRawHeader("Accept", "application/json");
    bool hasHostHeader = false;
    for (const auto &header : headers) {
        if (header.first.compare("Host", Qt::CaseInsensitive) == 0)
            hasHostHeader = true;
        request.setRawHeader(header.first, header.second);
    }
    if (!virtualHostHeader_.isEmpty() && !hasHostHeader)
        request.setRawHeader("Host", virtualHostHeader_);
    if (origin_.scheme() == "https") {
        request.setSslConfiguration(tls_);
        request.setPeerVerifyName(peerName_);
    }
    std::unique_ptr<QNetworkReply> reply(method == "GET" ? network_.get(request) :
        method == "POST" ? network_.post(request, body) : network_.sendCustomRequest(request, method, body));
    if (origin_.scheme() == "https" && !verifyPeer_) {
        QObject::connect(reply.get(), &QNetworkReply::sslErrors, reply.get(),
                         [r = reply.get()](const QList<QSslError> &) { r->ignoreSslErrors(); });
    }
    reply->setReadBufferSize(64 * 1024);
    QEventLoop loop;
    QTimer poll, deadline;
    deadline.setSingleShot(true);
    bool oversized = false, stopped = false;
    std::exception_ptr callbackError;
    const auto read = [&] {
        if (oversized || stopped || callbackError || !reply->isOpen()) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (consume && status >= 200 && status < 300) {
            try { stopped = !consume(reply->readAll()); }
            catch (...) { callbackError = std::current_exception(); }
            if (stopped || callbackError) reply->abort();
        } else {
            out.body += reply->read(responseLimit + 1 - out.body.size());
            if (out.body.size() > responseLimit) {
                oversized = true;
                reply->abort();
            }
        }
    };
    QObject::connect(reply.get(), &QIODevice::readyRead, &loop, read);
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (cancel && cancel->load()) reply->abort(); });
    QObject::connect(&deadline, &QTimer::timeout, reply.get(), &QNetworkReply::abort);
    poll.start(20);
    deadline.start(timeoutMs);
    if (!reply->isFinished()) loop.exec();
    read();
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.headers = reply->rawHeaderPairs().toVector();
    out.cancelled = cancel && cancel->load();
    if (out.cancelled) return out;
    if (callbackError) std::rethrow_exception(callbackError);
    if (oversized) fail("HTTP 响应超过 8 MiB");
    if (!deadline.isActive()) fail("HTTP 请求超时");
    if (out.status >= 300 && out.status < 400)
        fail(formatHttpRedirectError(out.status, out.header("Location")));
    if (!stopped && reply->error() != QNetworkReply::NoError && out.status < 400)
        fail(quesail::trText(QStringLiteral("HTTP 请求失败：%1")).arg(reply->errorString()));
    return out;
}
}
