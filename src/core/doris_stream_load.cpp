// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_stream_load.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace quesail {
namespace {

constexpr qint64 kMaxStreamLoadBytes = 512LL * 1024 * 1024;
constexpr int kMaxRedirects = 3;

QString shellSingleQuote(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + s + QLatin1Char('\'');
}

QByteArray headerSafeValue(QString s) {
    s.remove(QLatin1Char('\r'));
    s.remove(QLatin1Char('\n'));
    return s.toUtf8();
}

} // namespace

QUrl buildDorisStreamLoadUrl(const DorisStreamLoadRequest &req) {
    const QString host = req.host.trimmed();
    const QString db = req.database.trimmed();
    const QString tbl = req.table.trimmed();
    if (host.isEmpty() || db.isEmpty() || tbl.isEmpty() || req.httpPort < 1 || req.httpPort > 65535)
        return {};
    QUrl url;
    url.setScheme(req.useHttps ? QStringLiteral("https") : QStringLiteral("http"));
    url.setHost(host);
    url.setPort(req.httpPort);
    const QString encDb = QString::fromLatin1(QUrl::toPercentEncoding(db));
    const QString encTbl = QString::fromLatin1(QUrl::toPercentEncoding(tbl));
    url.setPath(QStringLiteral("/api/%1/%2/_stream_load").arg(encDb, encTbl), QUrl::StrictMode);
    return url;
}

QList<QPair<QByteArray, QByteArray>> buildDorisStreamLoadHeaders(const DorisStreamLoadRequest &req) {
    QList<QPair<QByteArray, QByteArray>> headers;
    headers.append(qMakePair(QByteArrayLiteral("Expect"), QByteArrayLiteral("100-continue")));
    if (!req.label.trimmed().isEmpty())
        headers.append(qMakePair(QByteArrayLiteral("label"), headerSafeValue(req.label.trimmed())));
    if (req.format == DorisStreamLoadFormat::Csv) {
        headers.append(qMakePair(QByteArrayLiteral("format"), QByteArrayLiteral("csv")));
        if (!req.columnSeparator.isEmpty())
            headers.append(qMakePair(QByteArrayLiteral("column_separator"), headerSafeValue(req.columnSeparator)));
        if (!req.lineDelimiter.isEmpty())
            headers.append(qMakePair(QByteArrayLiteral("line_delimiter"), headerSafeValue(req.lineDelimiter)));
    } else if (req.format == DorisStreamLoadFormat::Json) {
        headers.append(qMakePair(QByteArrayLiteral("format"), QByteArrayLiteral("json")));
        if (req.stripOuterArray)
            headers.append(qMakePair(QByteArrayLiteral("strip_outer_array"), QByteArrayLiteral("true")));
    } else {
        headers.append(qMakePair(QByteArrayLiteral("format"), QByteArrayLiteral("json")));
        headers.append(qMakePair(QByteArrayLiteral("read_json_by_line"), QByteArrayLiteral("true")));
    }
    if (!req.columnsMapping.trimmed().isEmpty())
        headers.append(qMakePair(QByteArrayLiteral("columns"), headerSafeValue(req.columnsMapping.trimmed())));
    if (req.strictMode)
        headers.append(qMakePair(QByteArrayLiteral("strict_mode"), QByteArrayLiteral("true")));
    if (req.maxFilterRatio > 0.0)
        headers.append(qMakePair(QByteArrayLiteral("max_filter_ratio"), QByteArray::number(req.maxFilterRatio, 'g', 6)));
    if (req.timeoutSeconds > 0)
        headers.append(qMakePair(QByteArrayLiteral("timeout"), QByteArray::number(req.timeoutSeconds)));
    return headers;
}

QString buildDorisStreamLoadCurlPreview(const DorisStreamLoadRequest &req, const QString &user) {
    const QUrl url = buildDorisStreamLoadUrl(req);
    if (!url.isValid())
        return {};
    const QString safeUser = user.trimmed().isEmpty() ? QStringLiteral("root") : user.trimmed();
    QStringList parts;
    parts.append(QStringLiteral("curl --location-trusted -u %1 -X PUT").arg(shellSingleQuote(safeUser + QStringLiteral(":***"))));
    const auto headers = buildDorisStreamLoadHeaders(req);
    for (int i = 0; i < int(headers.size()); ++i) {
        const auto &h = headers.at(i);
        parts.append(QStringLiteral("-H %1").arg(shellSingleQuote(QString::fromUtf8(h.first) + QStringLiteral(": ") + QString::fromUtf8(h.second))));
    }
    const QString fileHint = req.filePath.trimmed().isEmpty() ? QStringLiteral("/path/to/data.file") : req.filePath.trimmed();
    parts.append(QStringLiteral("-T %1").arg(shellSingleQuote(fileHint)));
    parts.append(shellSingleQuote(url.toString(QUrl::FullyEncoded)));
    return parts.join(QStringLiteral(" \\\n  "));
}

DorisStreamLoadResult parseDorisStreamLoadResponse(const QByteArray &body, int httpStatus) {
    DorisStreamLoadResult out;
    out.httpStatus = httpStatus;
    out.rawResponse = QString::fromUtf8(body);
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        out.status = httpStatus >= 200 && httpStatus < 300 ? QStringLiteral("Unknown") : QStringLiteral("Fail");
        out.message = out.rawResponse.trimmed();
        if (out.message.isEmpty())
            out.message = quesail::trText(QStringLiteral("HTTP %1 无有效 JSON 响应")).arg(httpStatus);
        return out;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue txnVal = obj.value(QStringLiteral("TxnId"));
    if (!txnVal.isUndefined() && !txnVal.isNull())
        out.txnId = txnVal.isString() ? txnVal.toString() : QString::number(quesail::jsonInteger(txnVal));
    out.label = obj.value(QStringLiteral("Label")).toString();
    out.status = obj.value(QStringLiteral("Status")).toString();
    out.message = obj.value(QStringLiteral("Message")).toString();
    out.errorUrl = obj.value(QStringLiteral("ErrorURL")).toString();
    out.numberTotalRows = quesail::jsonInteger(obj.value(QStringLiteral("NumberTotalRows")));
    out.numberLoadedRows = quesail::jsonInteger(obj.value(QStringLiteral("NumberLoadedRows")));
    out.numberFilteredRows = quesail::jsonInteger(obj.value(QStringLiteral("NumberFilteredRows")));
    out.numberUnselectedRows = quesail::jsonInteger(obj.value(QStringLiteral("NumberUnselectedRows")));
    out.loadBytes = quesail::jsonInteger(obj.value(QStringLiteral("LoadBytes")));
    out.loadTimeMs = quesail::jsonInteger(obj.value(QStringLiteral("LoadTimeMs")));
    out.success = httpStatus >= 200 && httpStatus < 300 &&
                  (out.status.compare(QLatin1String("Success"), Qt::CaseInsensitive) == 0 ||
                   out.status.compare(QLatin1String("Publish Timeout"), Qt::CaseInsensitive) == 0);
    return out;
}

DorisStreamLoadResult executeDorisStreamLoad(const ConnectionProfile &profile,
                                             const DorisStreamLoadRequest &req,
                                             const Cancellation &cancel) {
    DorisStreamLoadResult out;
    DorisStreamLoadRequest effective = req;
    if (effective.host.trimmed().isEmpty())
        effective.host = profile.host.trimmed();
    const QUrl initialUrl = buildDorisStreamLoadUrl(effective);
    if (!initialUrl.isValid()) {
        out.status = QStringLiteral("Fail");
        out.message = quesail::trText(QStringLiteral("Stream Load URL 参数不完整（请填写主机、HTTP 端口、数据库与表名）。"));
        return out;
    }

    QByteArray body = effective.payload;
    if (body.isEmpty() && !effective.filePath.trimmed().isEmpty()) {
        QFile file(effective.filePath.trimmed());
        if (!file.open(QIODevice::ReadOnly)) {
            out.status = QStringLiteral("Fail");
            out.message = quesail::trText(QStringLiteral("无法读取导入文件：%1")).arg(effective.filePath.trimmed());
            return out;
        }
        if (file.size() > kMaxStreamLoadBytes) {
            out.status = QStringLiteral("Fail");
            out.message = quesail::trText(QStringLiteral("文件超过内置 HTTP 直传上限（512 MiB），请使用预览的 curl 命令在命令行上传。"));
            return out;
        }
        body = file.readAll();
    }

    const QByteArray authHeader = QByteArrayLiteral("Basic ") +
                                  (profile.user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
    const auto headers = buildDorisStreamLoadHeaders(effective);
    const int timeoutMs = (effective.timeoutSeconds > 0 ? effective.timeoutSeconds : 300) * 1000;

    QNetworkAccessManager manager;
    QUrl currentUrl = initialUrl;
    QElapsedTimer elapsed;
    elapsed.start();

    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            out.status = QStringLiteral("Cancelled");
            out.message = quesail::trText(QStringLiteral("操作已停止"));
            return out;
        }
        QNetworkRequest netReq(currentUrl);
        netReq.setRawHeader("Authorization", authHeader);
        for (int i = 0; i < int(headers.size()); ++i)
            netReq.setRawHeader(headers.at(i).first, headers.at(i).second);
        netReq.setRawHeader("Content-Length", QByteArray::number(int(body.size())));
        netReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

        QEventLoop loop;
        QTimer poll;
        poll.setInterval(100);
        bool timedOut = false;
        bool abortedByCancel = false;
        QNetworkReply *reply = manager.put(netReq, body);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (cancel && cancel->load()) {
                abortedByCancel = true;
                reply->abort();
            } else if (elapsed.elapsed() >= timeoutMs) {
                timedOut = true;
                reply->abort();
            }
        });
        poll.start();
        loop.exec();
        poll.stop();

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = reply->readAll();
        const QString location = reply->header(QNetworkRequest::LocationHeader).toString().trimmed();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (abortedByCancel) {
            out.cancelled = true;
            out.status = QStringLiteral("Cancelled");
            out.message = quesail::trText(QStringLiteral("操作已停止"));
            return out;
        }
        if (timedOut) {
            out.httpStatus = statusCode;
            out.status = QStringLiteral("Timeout");
            out.message = quesail::trText(QStringLiteral("Stream Load 请求超时。"));
            return out;
        }
        if ((statusCode == 307 || statusCode == 302 || statusCode == 303 || statusCode == 301) && !location.isEmpty()) {
            const QUrl nextUrl = currentUrl.resolved(QUrl(location));
            const QString scheme = nextUrl.scheme().toLower();
            if (!nextUrl.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
                out.httpStatus = statusCode;
                out.status = QStringLiteral("Fail");
                out.message = quesail::trText(QStringLiteral("非法的重定向地址：%1")).arg(location);
                return out;
            }
            currentUrl = nextUrl;
            continue;
        }
        if (netErr != QNetworkReply::NoError && responseBody.isEmpty()) {
            out.httpStatus = statusCode;
            out.status = QStringLiteral("Fail");
            out.message = errStr;
            return out;
        }
        return parseDorisStreamLoadResponse(responseBody, statusCode);
    }

    out.status = QStringLiteral("Fail");
    out.message = quesail::trText(QStringLiteral("Stream Load 重定向次数过多。"));
    return out;
}

} // namespace quesail
