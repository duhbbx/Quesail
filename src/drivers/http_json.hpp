#pragma once
#include "quesail/types.hpp"
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QUrl>
#include <functional>

namespace quesail::native {
using HttpHeaders = QVector<QPair<QByteArray, QByteArray>>;
struct HttpResponse {
    int status = 0;
    QByteArray body;
    HttpHeaders headers;
    bool cancelled = false;
    QByteArray header(const QByteArray &name) const;
};

class HttpJsonTransport {
public:
    using Consume = std::function<bool(const QByteArray &)>;
    explicit HttpJsonTransport(const ConnectionProfile &);
    HttpResponse request(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                         const HttpHeaders &, const Cancellation &, int timeoutMs,
                         const Consume &consume = {});
    QNetworkRequest webSocketRequest(const QByteArray &target, const HttpHeaders &) const;
    QNetworkProxy proxy() const;
    QString peerVerifyName() const { return peerName_; }
    QByteArray hostHeader() const { return virtualHostHeader_; }
    bool verifiesPeer() const { return verifyPeer_; }
    static QSslSocket::PeerVerifyMode effectiveHttpPeerVerifyMode(SslVerification verification);
    static QString formatHttpRedirectError(int status, const QByteArray &locationHeader);
    static QByteArray basicAuth(const QString &user, const QString &password);
private:
    QNetworkAccessManager network_;
    QUrl origin_;
    QSslConfiguration tls_;
    bool verifyPeer_ = true;
    QString peerName_;
    QByteArray virtualHostHeader_;
};
}
